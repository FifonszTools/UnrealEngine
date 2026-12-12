// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataflowRendering/DataflowSkeletonOutputVisualizer.h"

#include "Algo/StableSort.h"
#include "Animation/Skeleton.h"
#include "Containers/Set.h"
#include "Dataflow/DataflowDebugDrawInterface.h"
#include "Dataflow/DataflowInputOutput.h"
#include "Dataflow/DataflowMesh.h"
#include "Dataflow/DataflowRenderingViewMode.h"
#include "Dataflow/DataflowSkeletalMeshNodes.h"
#include "Dataflow/DataflowSkeleton.h"
#include "Dataflow/DataflowTypePolicy.h"
#include "Dataflow/DataflowEditorOptions.h"
#include "DataflowRendering/DataflowSkeletonSourceRegistry.h"
#include "DynamicMesh/DynamicBoneAttribute.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Engine/SkeletalMesh.h"
#include "GeometryCollection/Facades/CollectionTransformFacade.h"
#include "GeometryCollection/Facades/CollectionVertexBoneWeightsFacade.h"
#include "GeometryCollection/GeometryCollection.h"
#include "GeometryCollection/ManagedArrayCollection.h"
#include "ReferenceSkeleton.h"
#include "Templates/Casts.h"
#include "UObject/ObjectPtr.h"
#include "UObject/UnrealType.h"

UE_DATAFLOW_POLICY_DECLARE_TYPENAME(TObjectPtr<USkeletalMesh>)
UE_DATAFLOW_POLICY_DECLARE_TYPENAME(TObjectPtr<USkeleton>)
UE_DATAFLOW_POLICY_DECLARE_TYPENAME(TObjectPtr<UDataflowMesh>)
UE_DATAFLOW_POLICY_DECLARE_TYPENAME(FManagedArrayCollection)
UE_DATAFLOW_POLICY_DECLARE_TYPENAME(FDataflowSkeleton)

namespace UE::Dataflow::Private
{
	namespace
	{
		const FName SkeletalMeshSourceName("SkeletalMesh");
		const FName SkeletonSourceName("Skeleton");
		const FName DataflowMeshSourceName("DataflowMesh");
		const FName GeometryCollectionSourceName("GeometryCollection");
		const FName DataflowSkeletonSourceName("DataflowSkeleton");

		template<typename T>
		const T* ReadObjectOutput(const FDataflowOutput& Output, FContext& Context)
		{
			constexpr TObjectPtr<UObject> DefaultObject = nullptr;
			return Cast<T>(Output.ReadValue<TObjectPtr<UObject>>(Context, DefaultObject).Get());
		}

		bool HasUniqueBoneNames(const TArray<FName>& BoneNames)
		{
			TSet<FName> UniqueBoneNames;
			UniqueBoneNames.Reserve(BoneNames.Num());
			for (const FName& BoneName : BoneNames)
			{
				bool bIsAlreadyInSet = false;
				UniqueBoneNames.Add(BoneName, &bIsAlreadyInSet);
				if (bIsAlreadyInSet || BoneName == NAME_None)
				{
					return false;
				}
			}
			return true;
		}

		bool AreBoneParentsSorted(const TArray<int32>& BoneParentIndices)
		{
			for (int32 BoneIndex = 0; BoneIndex < BoneParentIndices.Num(); ++BoneIndex)
			{
				const int32 ParentIndex = BoneParentIndices[BoneIndex];
				if (ParentIndex != INDEX_NONE && (ParentIndex < 0 || ParentIndex >= BoneIndex))
				{
					return false;
				}
			}
			return true;
		}

		/**
		 * Compute a bone order where parents come before their children, as the reference skeleton absolute transform computations assume.
		 * Graph data, such as collection transforms, doesn't guarantee that order: the source order is kept when valid, otherwise the bones
		 * are ordered by depth. Returns false on out of range parent indices or cycles.
		 */
		bool ComputeParentFirstBoneOrder(const TArray<int32>& BoneParentIndices, TArray<int32>& OutBoneOrder)
		{
			const int32 NumBones = BoneParentIndices.Num();
			OutBoneOrder.SetNumUninitialized(NumBones);
			for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
			{
				OutBoneOrder[BoneIndex] = BoneIndex;
			}

			if (AreBoneParentsSorted(BoneParentIndices))
			{
				return true;
			}

			TArray<int32> BoneDepths;
			BoneDepths.SetNumUninitialized(NumBones);
			for (int32 BoneIndex = 0; BoneIndex < NumBones; ++BoneIndex)
			{
				int32 Depth = 0;
				int32 ParentIndex = BoneParentIndices[BoneIndex];
				while (ParentIndex != INDEX_NONE)
				{
					// A chain deeper than the number of bones can only be a cycle
					if (!BoneParentIndices.IsValidIndex(ParentIndex) || ++Depth >= NumBones)
					{
						return false;
					}
					ParentIndex = BoneParentIndices[ParentIndex];
				}
				BoneDepths[BoneIndex] = Depth;
			}

			Algo::StableSortBy(OutBoneOrder, [&BoneDepths](const int32 BoneIndex)
			{
				return BoneDepths[BoneIndex];
			});
			return true;
		}

		/**
		 * Returns false when the bone data can't form a valid reference skeleton: FReferenceSkeleton::Add asserts on duplicate bone names,
		 * and its parent ordering check is disabled when multiple roots are allowed. The bones are reordered parent first when needed.
		 */
		[[nodiscard]] bool MakeReferenceSkeleton(const TArray<FName>& BoneNames, const TArray<int32>& BoneParentIndices,
			const TArray<FTransform>& BoneLocalTransforms, FReferenceSkeleton& OutReferenceSkeleton)
		{
			TArray<int32> BoneOrder;
			if (BoneParentIndices.Num() != BoneNames.Num() ||
				BoneLocalTransforms.Num() != BoneNames.Num() ||
				!HasUniqueBoneNames(BoneNames) ||
				!ComputeParentFirstBoneOrder(BoneParentIndices, BoneOrder))
			{
				return false;
			}

			TArray<int32> SourceToSortedBoneIndices;
			SourceToSortedBoneIndices.SetNumUninitialized(BoneOrder.Num());
			for (int32 SortedBoneIndex = 0; SortedBoneIndex < BoneOrder.Num(); ++SortedBoneIndex)
			{
				SourceToSortedBoneIndices[BoneOrder[SortedBoneIndex]] = SortedBoneIndex;
			}

			FReferenceSkeleton ReferenceSkeleton;
			{
				constexpr bool bAllowMultipleRoots = true;
				FReferenceSkeletonModifier ReferenceSkeletonModifier(ReferenceSkeleton, nullptr);
				for (const int32 SourceBoneIndex : BoneOrder)
				{
					const int32 SourceParentIndex = BoneParentIndices[SourceBoneIndex];
					const int32 SortedParentIndex = (SourceParentIndex == INDEX_NONE) ? INDEX_NONE : SourceToSortedBoneIndices[SourceParentIndex];
					ReferenceSkeletonModifier.Add(
						FMeshBoneInfo(BoneNames[SourceBoneIndex], BoneNames[SourceBoneIndex].ToString(), SortedParentIndex),
						BoneLocalTransforms[SourceBoneIndex],
						bAllowMultipleRoots);
				}
			}
			OutReferenceSkeleton = MoveTemp(ReferenceSkeleton);
			return true;
		}

		const Geometry::FDynamicMeshAttributeSet* FindDataflowMeshBoneAttributes(const FDataflowOutput& Output, FContext& Context)
		{
			if (const UDataflowMesh* const DataflowMesh = ReadObjectOutput<UDataflowMesh>(Output, Context))
			{
				if (const Geometry::FDynamicMesh3* DynamicMesh = DataflowMesh->GetDynamicMesh();
					DynamicMesh && DynamicMesh->HasAttributes() && DynamicMesh->Attributes()->HasBones())
				{
					return DynamicMesh->Attributes();
				}
			}
			return nullptr;
		}

		bool HasDataflowMeshReferenceSkeleton(const FDataflowOutput& Output, FContext& Context)
		{
			return FindDataflowMeshBoneAttributes(Output, Context) != nullptr;
		}

		bool ReadDataflowMeshReferenceSkeleton(const FDataflowOutput& Output, FContext& Context, FReferenceSkeleton& OutReferenceSkeleton)
		{
			if (const Geometry::FDynamicMeshAttributeSet* const Attributes = FindDataflowMeshBoneAttributes(Output, Context))
			{
				return MakeReferenceSkeleton(
					Attributes->GetBoneNames()->GetAttribValues(),
					Attributes->GetBoneParentIndices()->GetAttribValues(),
					Attributes->GetBonePoses()->GetAttribValues(),
					OutReferenceSkeleton);
			}
			return false;
		}

		bool HasSkeletalMeshReferenceSkeleton(const FDataflowOutput& Output, FContext& Context)
		{
			return ReadObjectOutput<USkeletalMesh>(Output, Context) != nullptr;
		}

		bool ReadSkeletalMeshReferenceSkeleton(const FDataflowOutput& Output, FContext& Context, FReferenceSkeleton& OutReferenceSkeleton)
		{
			if (const USkeletalMesh* const SkeletalMesh = ReadObjectOutput<USkeletalMesh>(Output, Context))
			{
				OutReferenceSkeleton = SkeletalMesh->GetRefSkeleton();
				return true;
			}
			return false;
		}

		bool HasSkeletonReferenceSkeleton(const FDataflowOutput& Output, FContext& Context)
		{
			return ReadObjectOutput<USkeleton>(Output, Context) != nullptr;
		}

		bool ReadSkeletonReferenceSkeleton(const FDataflowOutput& Output, FContext& Context, FReferenceSkeleton& OutReferenceSkeleton)
		{
			if (const USkeleton* const Skeleton = ReadObjectOutput<USkeleton>(Output, Context))
			{
				OutReferenceSkeleton = Skeleton->GetReferenceSkeleton();
				return true;
			}
			return false;
		}

		const FDataflowSkeleton& ReadDataflowSkeletonOutput(const FDataflowOutput& Output, FContext& Context)
		{
			static const FDataflowSkeleton EmptySkeleton;
			return Output.ReadValue<FDataflowSkeleton>(Context, EmptySkeleton);
		}

		bool HasDataflowSkeletonReferenceSkeleton(const FDataflowOutput& Output, FContext& Context)
		{
			return ReadDataflowSkeletonOutput(Output, Context).GetRefSkeleton().GetNum() > 0;
		}

		bool ReadDataflowSkeletonReferenceSkeleton(const FDataflowOutput& Output, FContext& Context, FReferenceSkeleton& OutReferenceSkeleton)
		{
			const FReferenceSkeleton& ReferenceSkeleton = ReadDataflowSkeletonOutput(Output, Context).GetRefSkeleton();
			if (ReferenceSkeleton.GetNum() > 0)
			{
				OutReferenceSkeleton = ReferenceSkeleton;
				return true;
			}
			return false;
		}

		const FManagedArrayCollection& ReadCollectionOutput(const FDataflowOutput& Output, FContext& Context)
		{
			static const FManagedArrayCollection EmptyCollection;
			return Output.ReadValue<FManagedArrayCollection>(Context, EmptyCollection);
		}

		const TManagedArray<int32>* FindTransformToGeometryIndices(const FManagedArrayCollection& Collection)
		{
			return Collection.FindAttributeTyped<int32>(FGeometryCollection::TransformToGeometryIndexAttribute, FGeometryCollection::TransformGroup);
		}

		bool IsBoneTransform(const TManagedArray<int32>* TransformToGeometryIndices, const int32 TransformIndex)
		{
			return !TransformToGeometryIndices || (*TransformToGeometryIndices)[TransformIndex] == INDEX_NONE;
		}

		/** Only skinned collections expose a skeleton, made of the bone names, parents and transforms of their transform group. */
		bool IsSkinnedCollection(const FManagedArrayCollection& Collection)
		{
			const GeometryCollection::Facades::FVertexBoneWeightsFacade BoneWeights(Collection);
			const GeometryCollection::Facades::FCollectionTransformFacade TransformFacade(Collection);
			if (!BoneWeights.HasValidBoneIndicesAndWeights() ||
				!TransformFacade.FindBoneNames() ||
				!TransformFacade.GetParents() ||
				!TransformFacade.FindTransforms())
			{
				return false;
			}

			const int32 NumTransforms = Collection.NumElements(FGeometryCollection::TransformGroup);
			const TManagedArray<int32>* const TransformToGeometryIndices = FindTransformToGeometryIndices(Collection);
			for (int32 TransformIndex = 0; TransformIndex < NumTransforms; ++TransformIndex)
			{
				if (IsBoneTransform(TransformToGeometryIndices, TransformIndex))
				{
					return true;
				}
			}
			return false;
		}

		bool HasCollectionReferenceSkeleton(const FDataflowOutput& Output, FContext& Context)
		{
			return IsSkinnedCollection(ReadCollectionOutput(Output, Context));
		}

		bool ReadCollectionReferenceSkeleton(const FDataflowOutput& Output, FContext& Context, FReferenceSkeleton& OutReferenceSkeleton)
		{
			const FManagedArrayCollection& Collection = ReadCollectionOutput(Output, Context);
			if (!IsSkinnedCollection(Collection))
			{
				return false;
			}

			const GeometryCollection::Facades::FCollectionTransformFacade TransformFacade(Collection);
			const TManagedArray<FString>* const CollectionBoneNames = TransformFacade.FindBoneNames();
			const TManagedArray<int32>* const CollectionBoneParentIndices = TransformFacade.GetParents();
			const TManagedArray<FTransform3f>* const CollectionBoneLocalTransforms = TransformFacade.FindTransforms();

			const int32 NumTransforms = CollectionBoneNames->Num();
			if (CollectionBoneParentIndices->Num() != NumTransforms || CollectionBoneLocalTransforms->Num() != NumTransforms)
			{
				return false;
			}

			const TManagedArray<int32>* const TransformToGeometryIndices = FindTransformToGeometryIndices(Collection);
			if (TransformToGeometryIndices && TransformToGeometryIndices->Num() != NumTransforms)
			{
				return false;
			}

			TArray<int32> TransformToBoneIndices;
			TransformToBoneIndices.Init(INDEX_NONE, NumTransforms);
			int32 NumBones = 0;
			for (int32 TransformIndex = 0; TransformIndex < NumTransforms; ++TransformIndex)
			{
				if (IsBoneTransform(TransformToGeometryIndices, TransformIndex))
				{
					TransformToBoneIndices[TransformIndex] = NumBones++;
				}
			}

			TArray<FName> BoneNames;
			TArray<int32> BoneParentIndices;
			TArray<FTransform> BoneLocalTransforms;
			BoneNames.Reserve(NumBones);
			BoneParentIndices.Reserve(NumBones);
			BoneLocalTransforms.Reserve(NumBones);
			for (int32 TransformIndex = 0; TransformIndex < NumTransforms; ++TransformIndex)
			{
				if (!IsBoneTransform(TransformToGeometryIndices, TransformIndex))
				{
					continue;
				}

				// Re-parent to the closest bone ancestor, folding the skipped transforms into the local transform
				FTransform BoneLocalTransform((*CollectionBoneLocalTransforms)[TransformIndex]);
				int32 ParentIndex = (*CollectionBoneParentIndices)[TransformIndex];
				for (int32 Depth = 0; ParentIndex != INDEX_NONE; ++Depth)
				{
					// A chain deeper than the number of transforms can only be a cycle
					if (!CollectionBoneParentIndices->IsValidIndex(ParentIndex) || Depth >= NumTransforms)
					{
						return false;
					}
					if (IsBoneTransform(TransformToGeometryIndices, ParentIndex))
					{
						break;
					}
					BoneLocalTransform = BoneLocalTransform * FTransform((*CollectionBoneLocalTransforms)[ParentIndex]);
					ParentIndex = (*CollectionBoneParentIndices)[ParentIndex];
				}

				BoneNames.Emplace((*CollectionBoneNames)[TransformIndex]);
				BoneParentIndices.Add(ParentIndex == INDEX_NONE ? INDEX_NONE : TransformToBoneIndices[ParentIndex]);
				BoneLocalTransforms.Emplace(BoneLocalTransform);
			}

			return MakeReferenceSkeleton(BoneNames, BoneParentIndices, BoneLocalTransforms, OutReferenceSkeleton);
		}

		void DrawSkeleton(IDataflowDebugDrawInterface& DebugDrawInterface, const FReferenceSkeleton& ReferenceSkeleton)
		{
			TRefCountPtr<FDataflowDebugDrawSkeletonObject> SkeletonObject = MakeDebugDrawObject<FDataflowDebugDrawSkeletonObject>(
				DebugDrawInterface.ModifyDataflowElements(), ReferenceSkeleton, GetDefault<UDataflowEditorOptions>()->GetBoneDrawConfig());
			DebugDrawInterface.DrawObject(TRefCountPtr<IDataflowDebugDrawObject>(SkeletonObject));
		}

		bool IsVisualizedOutput(const FDataflowOutput* Output)
		{
			const FProperty* const Property = Output ? Output->GetProperty() : nullptr;
			return Output && !(Property && Property->HasMetaData(FDataflowSkeletonOutputVisualizer::SkipVisualizationMetaData));
		}
	}

	void RegisterBuiltInSkeletonSources()
	{
		FSkeletonSourceRegistry& Registry = FSkeletonSourceRegistry::GetInstance();
		Registry.Register<TObjectPtr<USkeletalMesh>>(SkeletalMeshSourceName, &HasSkeletalMeshReferenceSkeleton, &ReadSkeletalMeshReferenceSkeleton);
		Registry.Register<TObjectPtr<USkeleton>>(SkeletonSourceName, &HasSkeletonReferenceSkeleton, &ReadSkeletonReferenceSkeleton);
		Registry.Register<TObjectPtr<UDataflowMesh>>(DataflowMeshSourceName, &HasDataflowMeshReferenceSkeleton, &ReadDataflowMeshReferenceSkeleton);
		Registry.Register<FManagedArrayCollection>(GeometryCollectionSourceName, &HasCollectionReferenceSkeleton, &ReadCollectionReferenceSkeleton);
		Registry.Register<FDataflowSkeleton>(DataflowSkeletonSourceName, &HasDataflowSkeletonReferenceSkeleton, &ReadDataflowSkeletonReferenceSkeleton);
	}

	void UnregisterBuiltInSkeletonSources()
	{
		FSkeletonSourceRegistry& Registry = FSkeletonSourceRegistry::GetInstance();
		Registry.Unregister<TObjectPtr<USkeletalMesh>>(SkeletalMeshSourceName);
		Registry.Unregister<TObjectPtr<USkeleton>>(SkeletonSourceName);
		Registry.Unregister<TObjectPtr<UDataflowMesh>>(DataflowMeshSourceName);
		Registry.Unregister<FManagedArrayCollection>(GeometryCollectionSourceName);
		Registry.Unregister<FDataflowSkeleton>(DataflowSkeletonSourceName);
	}

	const FName FDataflowSkeletonOutputVisualizer::SkipVisualizationMetaData = TEXT("DataflowSkipVisualization");

	bool FDataflowSkeletonOutputVisualizer::CanVisualize(FContext& Context, const FDataflowNode& Node, const FName& ViewModeName)
	{
		if (ViewModeName == FDataflowConstruction3DViewMode::Name)
		{
			const FSkeletonSourceRegistry& Registry = FSkeletonSourceRegistry::GetInstance();
			return Node.GetOutputs().ContainsByPredicate([&Context, &Registry](const FDataflowOutput* Output)
			{
				return IsVisualizedOutput(Output) && Registry.HasReferenceSkeleton(*Output, Context);
			});
		}
		return false;
	}

	void FDataflowSkeletonOutputVisualizer::Draw(FContext& Context, const FDataflowNode& Node, IDataflowDebugDrawInterface& DebugDrawInterface)
	{
		const FSkeletonSourceRegistry& Registry = FSkeletonSourceRegistry::GetInstance();
		for (const FDataflowOutput* Output : Node.GetOutputs())
		{
			if (FReferenceSkeleton ReferenceSkeleton; IsVisualizedOutput(Output) && Registry.ReadReferenceSkeleton(*Output, Context, ReferenceSkeleton))
			{
				DrawSkeleton(DebugDrawInterface, ReferenceSkeleton);
			}
		}
	}
}
