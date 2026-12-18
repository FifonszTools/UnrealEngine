// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityMetaDataProxies.h"

#include "DetachedPackedMeshPresentation.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityCommonFragments.h"
#include "EntityMassHelper.h"
#include "EntityMetaDataProxiesLog.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "MassEntitySubsystem.h"
#include "Materials/MaterialInterface.h"
#include "Math/NumericLimits.h"
#include "MeshBodyInstance.h"
#include "MeshEntityComponent.h"
#include "MeshMassPresentation.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "PackedMesh.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "StaticMeshEngineData.h"
#include "TransformEntityComponent.h"

DEFINE_LOG_CATEGORY(LogEntityMetaDataProxies);

namespace UE::EntityMetaData
{
	using Read::FResolvedEntityId;

	namespace ProxiesPrivate
	{
		static bool AreEqual(const FEntityMetaDataMeshComponentValues& A, const FEntityMetaDataMeshComponentValues& B)
		{
			return FEntityMetaDataMeshComponentValues::StaticStruct()->CompareScriptStruct(&A, &B, PPF_None);
		}

		static bool AreEqual(const FEntityMetaDataMeshComponentMaterials& A, const FEntityMetaDataMeshComponentMaterials& B)
		{
			return FEntityMetaDataMeshComponentMaterials::StaticStruct()->CompareScriptStruct(&A, &B, PPF_None);
		}

		static bool AreEqual(const FEntityMetaDataMeshComponentCollision& A, const FEntityMetaDataMeshComponentCollision& B)
		{
			return A.CollidableInternal == B.CollidableInternal && A.QueryableInternal == B.QueryableInternal && A.CanAffectNavigationInternal == B.CanAffectNavigationInternal;
		}

		/**
		 * Mirrors UE::SceneGraph::PackedMesh::ComputeEffectiveDescriptorComponentInputs from recorded metadata values,
		 * comparing each property against the component class's CDO defaults so untouched fields let each batch descriptor win.
		 */
		static void BuildEffectiveDescriptorComponentInputs(
			const FEntityMetaDataMeshComponentValues& Values,
			const FTopLevelAssetPath& MeshClassPath,
			UE::SceneGraph::PackedMesh::FEffectiveDescriptorComponentInputs& OutInputs)
		{
			OutInputs = UE::SceneGraph::PackedMesh::FEffectiveDescriptorComponentInputs();

			const UClass* MeshClass = MeshClassPath.IsValid() ? FindObject<UClass>(MeshClassPath) : nullptr;
			if (MeshClass == nullptr || !MeshClass->IsChildOf(verse::mesh_component::StaticClass()))
			{
				MeshClass = verse::mesh_component::StaticClass();
			}
			const verse::mesh_component* ClassDefaults = Cast<verse::mesh_component>(MeshClass->GetDefaultObject());
			FEntityMetaDataMeshComponentValues Defaults;
			if (ClassDefaults != nullptr)
			{
				Read::ReadLiveMeshComponentValues(*ClassDefaults, Defaults);
			}

			OutInputs.bVisible = Values.VisibleInternal;
			OutInputs.bHiddenInGame = Values.HiddenInGame;

			if (Values.CastShadow != Defaults.CastShadow) { OutInputs.CastShadow = Values.CastShadow; }
			if (Values.CastShadowAsTwoSided != Defaults.CastShadowAsTwoSided) { OutInputs.CastShadowAsTwoSided = Values.CastShadowAsTwoSided; }
			if (Values.CastHiddenShadow != Defaults.CastHiddenShadow) { OutInputs.CastHiddenShadow = Values.CastHiddenShadow; }
			if (Values.CastFarShadow != Defaults.CastFarShadow) { OutInputs.CastFarShadow = Values.CastFarShadow; }
			if (Values.CastInsetShadow != Defaults.CastInsetShadow) { OutInputs.CastInsetShadow = Values.CastInsetShadow; }
			if (Values.CastContactShadow != Defaults.CastContactShadow) { OutInputs.CastContactShadow = Values.CastContactShadow; }
			if (Values.AffectDynamicIndirectLighting != Defaults.AffectDynamicIndirectLighting) { OutInputs.AffectDynamicIndirectLighting = Values.AffectDynamicIndirectLighting; }
			if (Values.AffectIndirectLightingWhileHidden != Defaults.AffectIndirectLightingWhileHidden) { OutInputs.AffectDynamicIndirectLightingWhileHidden = Values.AffectIndirectLightingWhileHidden; }
			if (Values.ReceivesDecals != Defaults.ReceivesDecals) { OutInputs.ReceivesDecals = Values.ReceivesDecals; }
			if (Values.RenderCustomDepth != Defaults.RenderCustomDepth) { OutInputs.RenderCustomDepth = Values.RenderCustomDepth; }
			if (Values.CustomDepthStencilValue != Defaults.CustomDepthStencilValue) { OutInputs.CustomDepthStencilValue = static_cast<int32>(Values.CustomDepthStencilValue); }
			if (Values.TranslucencySortPriority != Defaults.TranslucencySortPriority) { OutInputs.TranslucencySortPriority = static_cast<int32>(Values.TranslucencySortPriority); }
			if (Values.VisibleInReflections != Defaults.VisibleInReflections) { OutInputs.VisibleInReflections = Values.VisibleInReflections; }
			if (Values.VisibleInRayTracing != Defaults.VisibleInRayTracing) { OutInputs.VisibleInRayTracing = Values.VisibleInRayTracing; }
			if (Values.EvaluateWorldPositionOffset != Defaults.EvaluateWorldPositionOffset) { OutInputs.EvaluateWorldPositionOffset = Values.EvaluateWorldPositionOffset; }

			const bool bChannelsAtDefault = Values.AffectedByLightingChannel0 == Defaults.AffectedByLightingChannel0
				&& Values.AffectedByLightingChannel1 == Defaults.AffectedByLightingChannel1
				&& Values.AffectedByLightingChannel2 == Defaults.AffectedByLightingChannel2;
			if (!bChannelsAtDefault)
			{
				OutInputs.LightingChannels = Values.GetLightingChannels();
			}

			if (Values.DetailMode != Defaults.DetailMode)
			{
				OutInputs.DetailMode = Values.DetailMode;
			}

			const float MaxDrawDistance = Values.GetMaxDrawDistance();
			if (MaxDrawDistance > 0.0f)
			{
				OutInputs.MaxInstanceEndCullDistance = static_cast<int32>(FMath::CeilToDouble(FMath::Min(static_cast<double>(MaxDrawDistance), static_cast<double>(MAX_int32))));
			}

			OutInputs.bNeverDistanceCull = Values.NeverDistanceCull != Defaults.NeverDistanceCull && Values.NeverDistanceCull;
		}
	}

	/** The default FRequestProxyAssets (EntityMetaDataProxyAssets.cpp). */
	TUniquePtr<IProxyAssetRequest> RequestProxyAssetLoad(TConstArrayView<FSoftObjectPath> AssetPaths, TFunction<void()> OnLoaded);

	/** A node that needs a proxy, with the values it is presented with, copied out of the tree's readers. */
	struct FEntityMetaDataProxies::FPendingProxy
	{
		FResolvedEntityId Node;
		FTopLevelAssetPath MeshClass;
		FEntityMetaDataMeshComponentValues Values;
		FEntityMetaDataMeshComponentMaterials Materials;
		FEntityMetaDataMeshComponentCollision Collision;
	};

	struct FEntityMetaDataProxies::FBatch
	{
		TArray<FPendingProxy> Pending;
		TUniquePtr<IProxyAssetRequest> Request;

		/** Set by the request's completion; the proxies are created by a later Tick. */
		bool bLoaded = false;

		/** The assets of the batch, kept in memory between the completion of the request and the creation of the proxies. */
		TArray<TObjectPtr<UObject>> Assets;
	};

	/** See FindOrMakePresentation. */
	struct FEntityMetaDataProxies::FPresentation
	{
		/** What it was made from, to find it again. */
		FTopLevelAssetPath MeshClass;
		FEntityMetaDataMeshComponentValues Values;
		FEntityMetaDataMeshComponentMaterials Materials;
		FEntityMetaDataMeshComponentCollision Collision;

		/** Set for UStaticMesh presentations (presented through detached Mass entities). */
		TSharedPtr<const UE::SceneGraphAPI::Mass::FDetachedMassEntitySharedDesc> Desc;

		/** Set for UPackedMesh presentations (presented through detached instanced batch primitives & static bodies). */
		TOptional<UE::SceneGraph::PackedMesh::FDetachedPackedMeshDesc> PackedMeshDesc;

		/** The collision mode of the bodies of its proxies: NoCollision for none. */
		ECollisionEnabled::Type CollisionEnabled = ECollisionEnabled::NoCollision;

		/** The mesh and the override materials, material instances included, which the fragments reference weakly. */
		TArray<TObjectPtr<UObject>> Assets;
	};

	FEntityMetaDataProxies::FEntityMetaDataProxies(UWorld& InWorld, Read::FResolvedEntityTree& InTree, FRequestProxyAssets InRequestAssets)
		: World(&InWorld)
		, Tree(InTree)
		, RequestAssetsFunction(MoveTemp(InRequestAssets))
	{
		if (!RequestAssetsFunction)
		{
			RequestAssetsFunction = &RequestProxyAssetLoad;
		}

		ChangedHandle = Tree.OnChanged().AddRaw(this, &FEntityMetaDataProxies::OnTreeChanged);
		RebuiltHandle = Tree.OnRebuilt().AddRaw(this, &FEntityMetaDataProxies::OnTreeRebuilt);

		Rebuild();
	}

	FEntityMetaDataProxies::~FEntityMetaDataProxies()
	{
		// The tree is not read here: the destructor runs from OnTreeRemoving too
		Tree.OnChanged().Remove(ChangedHandle);
		Tree.OnRebuilt().Remove(RebuiltHandle);

		for (FProxy& Proxy : Proxies)
		{
			ReleaseProxy(Proxy, EProxyState::None);
		}
		FlushDestroyedMassEntities();

		// Nothing keeps the assets of the proxies in memory after this: their Mass entities are destroyed now rather than by Mass's next
		// flush. Not while Mass processes, which no collection interrupts
		UWorld* WorldPtr = World.Get();
		UMassEntitySubsystem* EntitySubsystem = WorldPtr ? WorldPtr->GetSubsystem<UMassEntitySubsystem>() : nullptr;
		if (EntitySubsystem && !DestroyingMassEntities.IsEmpty() && !EntitySubsystem->GetEntityManager().IsProcessing())
		{
			EntitySubsystem->GetMutableEntityManager().FlushCommands();
		}
	}

	void FEntityMetaDataProxies::Rebuild()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::Rebuild);

		for (FProxy& Proxy : Proxies)
		{
			ReleaseProxy(Proxy, EProxyState::None);
		}
		FlushDestroyedMassEntities();

		// Requests in flight are given up on: their completions find no batch
		Batches.Reset();
		Proxies.Reset();
		Presentations.Reset();
		DirtyTransforms.Reset();
		LiveAncestors.Reset();
		LoadedEntityCache.Reset();
		ReportedMissingAssets.Reset();

		RebuildSeconds = FPlatformTime::Seconds();

		// Listed first: the nodes are read once the tree is done visiting
		TArray<FResolvedEntityId> Nodes;
		Nodes.Reserve(Tree.Num());
		Tree.ForEachDepthFirst([&Nodes](FResolvedEntityId Node, int32 /*Depth*/)
		{
			Nodes.Add(Node);
		});

		TArray<FPendingProxy> Pending;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::EvaluateEntities);
			for (const FResolvedEntityId Node : Nodes)
			{
				Evaluate(Node, Pending);
			}
		}
		const int32 NumToPresent = Pending.Num();
		RequestAssets(MoveTemp(Pending));

		UE_LOGF(LogEntityMetaDataProxies, Verbose, "Entity metadata proxies of '%ls': %d of %d entities to present", *GetNameSafe(World.Get()), NumToPresent, Nodes.Num());
	}

	void FEntityMetaDataProxies::Tick()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::Tick);

		LoadedEntityCache.Reset();

		ReleaseDestroyedPresentations();
		FlushAddedMassEntities();
		FlushDestroyedMassEntities();
		BuildLoadedBatches();
		MarkMovedLiveAncestorsDirty();
		FlushDirtyTransforms();
	}

	void FEntityMetaDataProxies::NotifyEntityAddedToScene(const UObject* Entity)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::NotifyEntityAddedToScene);

		const FResolvedEntityId Node = Entity ? Tree.FindByPath(FSoftObjectPath(Entity)) : FResolvedEntityId();
		if (!Tree.IsValid(Node))
		{
			return;
		}

		FProxy& Proxy = GetOrAddProxy(Node);
		if (Proxy.State != EProxyState::Loaded)
		{
			// Its Mass entity is destroyed by FlushDestroyedMassEntities, not here: Mass may be creating the entity's own
			ReleaseProxy(Proxy, EProxyState::Loaded);

			// What is under it is now relative to where it is, not to where it was saved
			MarkSubtreeTransformDirty(Node);
		}
	}

	void FEntityMetaDataProxies::NotifyMassEntitiesAddedToScene(TConstArrayView<FMassEntityHandle> MassEntities)
	{
		AddedMassEntities.Append(MassEntities);
	}

	void FEntityMetaDataProxies::FlushAddedMassEntities()
	{
		if (AddedMassEntities.IsEmpty())
		{
			return;
		}

		UWorld* WorldPtr = World.Get();
		UMassEntitySubsystem* EntitySubsystem = WorldPtr ? WorldPtr->GetSubsystem<UMassEntitySubsystem>() : nullptr;
		if (EntitySubsystem)
		{
			// Fragments are not read while the processors run
			FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
			if (EntityManager.IsProcessing())
			{
				return;
			}

			TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::FlushAddedMassEntities);

			for (const FMassEntityHandle MassEntity : AddedMassEntities)
			{
				// Gone since, or the build was refused
				if (!MassEntity.IsSet() || !EntityManager.IsEntityValid(MassEntity) || !EntityManager.IsEntityBuilt(MassEntity))
				{
					continue;
				}

				const FVerseEntityFragment* VerseEntityFragment = EntityManager.GetFragmentDataPtr<FVerseEntityFragment>(MassEntity);
				if (const UObject* Entity = VerseEntityFragment ? VerseEntityFragment->Entity.Get() : nullptr)
				{
					NotifyEntityAddedToScene(Entity);
				}
			}
		}
		AddedMassEntities.Reset();
	}

	FEntityMetaDataProxies::EProxyState FEntityMetaDataProxies::GetProxyState(FResolvedEntityId Node) const
	{
		const FProxy* Proxy = FindProxy(Node);
		return Proxy ? Proxy->State : EProxyState::None;
	}

	FMassEntityHandle FEntityMetaDataProxies::GetProxyMassEntity(FResolvedEntityId Node) const
	{
		const FProxy* Proxy = FindProxy(Node);
		return Proxy && Proxy->State == EProxyState::Built ? Proxy->MassEntity : FMassEntityHandle();
	}

	const FBodyInstance* FEntityMetaDataProxies::GetProxyBodyInstance(FResolvedEntityId Node) const
	{
		const FProxy* Proxy = FindProxy(Node);
		return Proxy && Proxy->State == EProxyState::Built ? Proxy->BodyInstance.Get() : nullptr;
	}

	const UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance* FEntityMetaDataProxies::GetProxyPackedMesh(FResolvedEntityId Node) const
	{
		const FProxy* Proxy = FindProxy(Node);
		return Proxy && Proxy->State == EProxyState::Built ? Proxy->PackedMeshInstance.Get() : nullptr;
	}

	int32 FEntityMetaDataProxies::NumBodies() const
	{
		int32 Num = 0;
		for (const FProxy& Proxy : Proxies)
		{
			if (Proxy.Serial != 0 && Proxy.State == EProxyState::Built)
			{
				if (Proxy.BodyInstance || (Proxy.PackedMeshInstance && Proxy.PackedMeshInstance->GetNumPhysicsBodies() > 0))
				{
					++Num;
				}
			}
		}
		return Num;
	}

	int32 FEntityMetaDataProxies::Num(EProxyState State) const
	{
		int32 Num = 0;
		for (const FProxy& Proxy : Proxies)
		{
			Num += Proxy.Serial != 0 && Proxy.State == State ? 1 : 0;
		}
		return Num;
	}

	void FEntityMetaDataProxies::AddReferencedObjects(FReferenceCollector& Collector)
	{
		// Once per presentation rather than once per proxy
		for (auto It = Presentations.CreateIterator(); It; ++It)
		{
			if (const TSharedPtr<FPresentation> Presentation = It.Value().Pin())
			{
				Collector.AddReferencedObjects(Presentation->Assets);
			}
			else
			{
				It.RemoveCurrent();
			}
		}

		for (const TSharedRef<FBatch>& Batch : Batches)
		{
			Collector.AddReferencedObjects(Batch->Assets);
		}

		// Not all in Presentations: Rebuild empties it
		for (const TSharedPtr<FPresentation>& Presentation : ReleasedPresentations)
		{
			Collector.AddReferencedObjects(Presentation->Assets);
		}

		// What the bodies reference (their body setup, for one), like FVerseRigidBody does for the body of a loaded entity
		for (FProxy& Proxy : Proxies)
		{
			if (FBodyInstance* BodyInstance = Proxy.BodyInstance.Get())
			{
				Collector.AddPropertyReferences(FBodyInstance::StaticStruct(), BodyInstance);
			}
		}
	}

	FString FEntityMetaDataProxies::GetReferencerName() const
	{
		return TEXT("UE::EntityMetaData::FEntityMetaDataProxies");
	}

	void FEntityMetaDataProxies::OnTreeRebuilt(const Read::FResolvedEntityTree& /*InTree*/, const Read::FResolvedEntityTreeChanges& /*Changes*/)
	{
		// Every value may have changed, and the entities seen loaded may have been unloaded or deleted since
		Rebuild();
	}

	void FEntityMetaDataProxies::OnTreeChanged(const Read::FResolvedEntityTree& /*InTree*/, const Read::FResolvedEntityTreeChanges& Changes)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::OnTreeChanged);

		LoadedEntityCache.Reset();

		for (const Read::FResolvedEntityRemoved& Removed : Changes.Removed)
		{
			if (FProxy* Proxy = FindProxy(Removed.Id))
			{
				ReleaseProxy(*Proxy, EProxyState::None);
				Proxy->Serial = 0;
			}
		}

		TArray<FPendingProxy> Pending;
		for (const FResolvedEntityId Node : Changes.Added)
		{
			Evaluate(Node, Pending);
		}

		// Listed first: the nodes are read once the tree is done visiting
		TArray<FResolvedEntityId> UpdatedNodes;
		for (const Read::FResolvedEntityUpdated& Updated : Changes.Updated)
		{
			if (Updated.bSubtree)
			{
				Tree.ForEachInSubtree(Updated.Id, [&UpdatedNodes](FResolvedEntityId Descendant)
				{
					UpdatedNodes.Add(Descendant);
				});
			}
			else
			{
				UpdatedNodes.Add(Updated.Id);
			}
		}
		for (const FResolvedEntityId Node : UpdatedNodes)
		{
			UpdateNode(Node, Pending);
		}

		FlushDestroyedMassEntities();
		RequestAssets(MoveTemp(Pending));
	}

	FEntityMetaDataProxies::FProxy* FEntityMetaDataProxies::FindProxy(FResolvedEntityId Node)
	{
		return Proxies.IsValidIndex(Node.Index) && Node.Serial != 0 && Proxies[Node.Index].Serial == Node.Serial ? &Proxies[Node.Index] : nullptr;
	}

	const FEntityMetaDataProxies::FProxy* FEntityMetaDataProxies::FindProxy(FResolvedEntityId Node) const
	{
		return Proxies.IsValidIndex(Node.Index) && Node.Serial != 0 && Proxies[Node.Index].Serial == Node.Serial ? &Proxies[Node.Index] : nullptr;
	}

	FEntityMetaDataProxies::FProxy& FEntityMetaDataProxies::GetOrAddProxy(FResolvedEntityId Node)
	{
		check(Tree.IsValid(Node));

		if (!Proxies.IsValidIndex(Node.Index))
		{
			Proxies.SetNum(Node.Index + 1);
		}

		FProxy& Proxy = Proxies[Node.Index];
		if (Proxy.Serial != Node.Serial)
		{
			// What the slot's previous node left behind
			ReleaseProxy(Proxy, EProxyState::None);
			Proxy.Serial = Node.Serial;
		}
		return Proxy;
	}

	bool FEntityMetaDataProxies::ReadPendingProxy(FResolvedEntityId Node, FPendingProxy& OutPending) const
	{
		// A value that does not read is not guessed: the node gets no proxy. A stale value is presented, as the nearest thing known
		OutPending.Node = Node;
		if (!Read::ReadComponentValues(Tree, Node, OutPending.Values).HasOutput()
			|| !UE::SceneGraphMass::IsMeshInWorld(OutPending.Values)
			|| OutPending.Values.MeshAsset.IsNull())
		{
			return false;
		}

		// Record the mesh component class so packed mesh presentations can compare component properties against class defaults.
		// Plain verse::mesh_component is supported because Mesh is recorded in the metadata.
		if (!Read::GetMeshComponentClass(Tree, Node, OutPending.MeshClass).HasOutput())
		{
			return false;
		}

		if (!Read::ReadComponentValues(Tree, Node, OutPending.Materials).HasOutput())
		{
			return false;
		}

		// A collision that does not read still leaves a mesh to draw: no body then, rather than one the entity may not have
		if (!Read::ReadComponentValues(Tree, Node, OutPending.Collision).HasOutput())
		{
			OutPending.Collision.CollidableInternal = false;
			OutPending.Collision.QueryableInternal = false;
		}
		return true;
	}

	void FEntityMetaDataProxies::Evaluate(FResolvedEntityId Node, TArray<FPendingProxy>& OutPending)
	{
		if (!Tree.IsValid(Node))
		{
			return;
		}

		FProxy& Proxy = GetOrAddProxy(Node);

		// An entity that was seen in memory presents itself, and still does if it left the scene since: the metadata cannot tell an
		// unloaded entity from a deleted one, so it gets no proxy until the tree is rebuilt
		if (Proxy.State == EProxyState::Loaded)
		{
			return;
		}

		// Not through the cache: every node is looked at once here, and a rebuild looks at them all
		if (Tree.GetPath(Node).ResolveObject())
		{
			ReleaseProxy(Proxy, EProxyState::Loaded);
			return;
		}

		ReleaseProxy(Proxy, EProxyState::None);

		FPendingProxy Pending;
		if (ReadPendingProxy(Node, Pending))
		{
			OutPending.Add(MoveTemp(Pending));
		}
	}

	void FEntityMetaDataProxies::UpdateNode(FResolvedEntityId Node, TArray<FPendingProxy>& OutPending)
	{
		FProxy* Proxy = FindProxy(Node);
		if (!Proxy || Proxy->State != EProxyState::Built || !Proxy->Presentation)
		{
			Evaluate(Node, OutPending);
			return;
		}

		// An update of a presented entity is most often a move: presented with the same values, its proxy only has to move
		FPendingProxy Pending;
		const bool bPresented = ReadPendingProxy(Node, Pending);
		if (bPresented && Pending.MeshClass == Proxy->Presentation->MeshClass
			&& ProxiesPrivate::AreEqual(Pending.Values, Proxy->Presentation->Values) && ProxiesPrivate::AreEqual(Pending.Materials, Proxy->Presentation->Materials)
			&& ProxiesPrivate::AreEqual(Pending.Collision, Proxy->Presentation->Collision))
		{
			DirtyTransforms.Add(Node.Index);
			return;
		}

		ReleaseProxy(*Proxy, EProxyState::None);
		if (bPresented)
		{
			OutPending.Add(MoveTemp(Pending));
		}
	}

	void FEntityMetaDataProxies::RequestAssets(TArray<FPendingProxy>&& Pending)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::RequestAssets);

		if (Pending.IsEmpty())
		{
			return;
		}

		// One batch, so one asset request and one creation: measured faster on a whole map than batches created over several ticks.
		// Registered first: the completion can run before the request returns, and can add batches
		const TSharedRef<FBatch> Batch = MakeShared<FBatch>();
		Batches.Add(Batch);

		TSet<FSoftObjectPath> AssetPaths;
		for (FPendingProxy& PendingProxy : Pending)
		{
			FProxy* Proxy = FindProxy(PendingProxy.Node);
			if (!Proxy || Proxy->State != EProxyState::None)
			{
				continue;
			}

			Proxy->State = EProxyState::WaitingForAssets;
			Proxy->Batch = &Batch.Get();

			// The textures too: BuildMaterialInstances would load them synchronously
			AssetPaths.Add(PendingProxy.Values.MeshAsset);
			for (const FEntityMetaDataMeshMaterialSlot& Slot : PendingProxy.Materials.Slots)
			{
				if (!Slot.Material.IsNull())
				{
					AssetPaths.Add(Slot.Material);
				}
				for (const TPair<FName, FSoftObjectPath>& TextureParameter : Slot.TextureParameters)
				{
					if (!TextureParameter.Value.IsNull())
					{
						AssetPaths.Add(TextureParameter.Value);
					}
				}
			}

			Batch->Pending.Add(MoveTemp(PendingProxy));
		}

		// A batch that is gone, with these proxies or before them, does not hear its completion
		Batch->Request = RequestAssetsFunction(AssetPaths.Array(),
			[this, WeakBatch = Batch.ToWeakPtr(), LoadedPaths = AssetPaths.Array()]()
			{
				if (const TSharedPtr<FBatch> LoadedBatch = WeakBatch.Pin())
				{
					// The proxies are created by the next Tick; who loaded the assets only keeps them until this returns
					for (const FSoftObjectPath& AssetPath : LoadedPaths)
					{
						if (UObject* Asset = AssetPath.ResolveObject())
						{
							LoadedBatch->Assets.Add(Asset);
						}
					}
					OnBatchLoaded(*LoadedBatch);
				}
			});
	}

	void FEntityMetaDataProxies::OnBatchLoaded(FBatch& Batch)
	{
		Batch.bLoaded = true;
	}

	bool FEntityMetaDataProxies::BuildLoadedBatches()
	{
		bool bAnyLoaded = false;
		for (const TSharedRef<FBatch>& Batch : Batches)
		{
			bAnyLoaded |= Batch->bLoaded;
		}

		UWorld* WorldPtr = World.Get();
		if (!WorldPtr || !bAnyLoaded)
		{
			return true;
		}

		// Asked first: nothing is prepared for a creation Mass would refuse, while it processes or for good when it is disabled.
		// The batches stay loaded, and their proxies waiting
		if (!UE::SceneGraphAPI::Mass::CanCreateDetachedMassEntities(WorldPtr))
		{
			return false;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::BuildLoadedBatches);

		// Building the material instances can load, which can change the metadata: what that defers runs once the proxies are built
		const FMetaDataUseScope UseScope;

		// The loaded batches in one call: static mesh proxies are grouped by presentation for Mass; packed mesh proxies build
		// detached instanced batch primitives directly.
		TArray<UE::SceneGraphAPI::Mass::FDetachedMassEntityDesc> Descs;
		TArray<FResolvedEntityId> DescNodes;
		TArray<FTransform> DescTransforms;
		TArray<TSharedPtr<FPresentation>> DescPresentations;

		struct FPackedMeshToBuild
		{
			FResolvedEntityId Node;
			FTransform WorldTransform;
			TSharedPtr<FPresentation> Presentation;
		};
		TArray<FPackedMeshToBuild> PackedMeshesToBuild;

		TArray<int32> BuiltBatchIndices;
		for (int32 BatchIndex = 0; BatchIndex < Batches.Num(); ++BatchIndex)
		{
			const FBatch& Batch = *Batches[BatchIndex];
			if (!Batch.bLoaded)
			{
				continue;
			}
			BuiltBatchIndices.Add(BatchIndex);

			for (const FPendingProxy& Pending : Batch.Pending)
			{
				// Still the node the batch was made for, and still waiting for it
				FProxy* Proxy = FindProxy(Pending.Node);
				if (!Proxy || Proxy->State != EProxyState::WaitingForAssets || Proxy->Batch != &Batch)
				{
					continue;
				}

				UE::SceneGraphAPI::Mass::FDetachedMassEntityDesc Desc;
				FTransform WorldTransform;
				if (Tree.IsValid(Pending.Node) && MakeProxyDesc(Pending, Desc, *Proxy, WorldTransform))
				{
					if (Proxy->Presentation && Proxy->Presentation->PackedMeshDesc.IsSet())
					{
						PackedMeshesToBuild.Add({ Pending.Node, WorldTransform, Proxy->Presentation });
					}
					else
					{
						Descs.Add(MoveTemp(Desc));
						DescNodes.Add(Pending.Node);
						DescTransforms.Add(WorldTransform);
						DescPresentations.Add(Proxy->Presentation);
					}
				}
				else
				{
					ReleaseProxy(*Proxy, EProxyState::None);
				}
			}
		}

		TArray<FMassEntityHandle> MassEntities;
		if (!Descs.IsEmpty())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::CreateProxies);
			if (!UE::SceneGraphAPI::Mass::CreateDetachedMassEntities(WorldPtr, Descs, MassEntities))
			{
				// Mass is processing, or gone: the batches stay loaded, and their proxies waiting, for the next Tick
				return false;
			}
		}

		for (int32 DescIndex = 0; DescIndex < DescNodes.Num(); ++DescIndex)
		{
			FProxy* Proxy = FindProxy(DescNodes[DescIndex]);
			if (!Proxy || Proxy->State != EProxyState::WaitingForAssets)
			{
				// The creation observers took it away
				if (MassEntities[DescIndex].IsSet())
				{
					DestroyedMassEntities.Add(MassEntities[DescIndex]);
					ReleasedPresentations.Add(DescPresentations[DescIndex]);
				}
				continue;
			}

			if (!MassEntities[DescIndex].IsSet())
			{
				ReleaseProxy(*Proxy, EProxyState::None);
				continue;
			}

			Proxy->State = EProxyState::Built;
			Proxy->Batch = nullptr;
			Proxy->MassEntity = MassEntities[DescIndex];

			CreateBody(*Proxy, DescTransforms[DescIndex]);
		}

		for (const FPackedMeshToBuild& PackedItem : PackedMeshesToBuild)
		{
			FProxy* Proxy = FindProxy(PackedItem.Node);
			if (!Proxy || Proxy->State != EProxyState::WaitingForAssets || !PackedItem.Presentation || !PackedItem.Presentation->PackedMeshDesc.IsSet())
			{
				continue;
			}

			Proxy->PackedMeshInstance = MakeUnique<UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance>(*WorldPtr, *PackedItem.Presentation->PackedMeshDesc, PackedItem.WorldTransform);
			Proxy->PackedMeshInstance->AddToWorld();
			Proxy->State = EProxyState::Built;
			Proxy->Batch = nullptr;
		}

		// The batches still loading stay. Last to first, so the indices stay good
		for (int32 Index = BuiltBatchIndices.Num() - 1; Index >= 0; --Index)
		{
			Batches.RemoveAt(BuiltBatchIndices[Index]);
		}
		FlushDestroyedMassEntities();

		if (Batches.IsEmpty())
		{
			UE_LOGF(LogEntityMetaDataProxies, Log, "Entity metadata proxies of '%ls': all presented, %d entities, %d of them with a body, %.1f s after the tree was read",
				*GetNameSafe(WorldPtr), Num(EProxyState::Built), NumBodies(), FPlatformTime::Seconds() - RebuildSeconds);
		}
		return true;
	}

	TSharedPtr<FEntityMetaDataProxies::FPresentation> FEntityMetaDataProxies::FindOrMakePresentation(const FPendingProxy& Pending)
	{
		// Enough of the values to tell most of them apart: the rest is compared
		uint32 Hash = HashCombine(GetTypeHash(Pending.Values.MeshAsset), GetTypeHash(Pending.Materials.Slots.Num()));
		for (const FEntityMetaDataMeshMaterialSlot& Slot : Pending.Materials.Slots)
		{
			Hash = HashCombine(Hash, GetTypeHash(Slot.Material));
		}

		for (auto It = Presentations.CreateKeyIterator(Hash); It; ++It)
		{
			const TSharedPtr<FPresentation> Presentation = It.Value().Pin();
			if (!Presentation)
			{
				It.RemoveCurrent();
			}
			else if (Presentation->MeshClass == Pending.MeshClass
				&& ProxiesPrivate::AreEqual(Presentation->Values, Pending.Values) && ProxiesPrivate::AreEqual(Presentation->Materials, Pending.Materials)
				&& ProxiesPrivate::AreEqual(Presentation->Collision, Pending.Collision))
			{
				return Presentation;
			}
		}

		UObject* MeshAsset = Pending.Values.MeshAsset.ResolveObject();
		if (!MeshAsset)
		{
			const FName MeshPackageName = Pending.Values.MeshAsset.GetLongPackageFName();
			if (!ReportedMissingAssets.Contains(MeshPackageName))
			{
				ReportedMissingAssets.Add(MeshPackageName);
				UE_LOGF(LogEntityMetaDataProxies, Warning, "Mesh '%ls' could not be loaded: the entities using it, '%ls' for one, are not presented until they are loaded",
					*Pending.Values.MeshAsset.ToString(), *Tree.GetPath(Pending.Node).ToString());
			}
			return nullptr;
		}

		if (UPackedMesh* PackedMesh = Cast<UPackedMesh>(MeshAsset))
		{
			TArray<TObjectPtr<UMaterialInterface>> OverrideMaterials;
			if (!Read::BuildMaterialInstances(Pending.Materials, *PackedMesh, /*InMIDOuter*/ nullptr, OverrideMaterials))
			{
				OverrideMaterials.Reset();
			}

			UE::SceneGraph::PackedMesh::FDetachedPackedMeshDesc PackedMeshDesc;
			PackedMeshDesc.PackedMesh = PackedMesh;
			ProxiesPrivate::BuildEffectiveDescriptorComponentInputs(Pending.Values, Pending.MeshClass, PackedMeshDesc.ComponentInputs);
			PackedMeshDesc.ComponentOverrideMaterials = OverrideMaterials;
			PackedMeshDesc.bCollidable = Pending.Collision.IsCollidable();
			PackedMeshDesc.bQueryable = Pending.Collision.IsQueryable();

			const TSharedRef<FPresentation> Presentation = MakeShared<FPresentation>();
			Presentation->MeshClass = Pending.MeshClass;
			Presentation->Values = Pending.Values;
			Presentation->Materials = Pending.Materials;
			Presentation->Collision = Pending.Collision;
			Presentation->PackedMeshDesc = MoveTemp(PackedMeshDesc);
			Presentation->Assets.Add(PackedMesh);
			for (const TObjectPtr<UMaterialInterface>& Material : OverrideMaterials)
			{
				if (Material)
				{
					Presentation->Assets.Add(Material);
				}
			}

			Presentations.Add(Hash, Presentation);
			return Presentation;
		}

		// Static meshes are presented through Mass, for loaded entities as well
		UStaticMesh* StaticMesh = Cast<UStaticMesh>(MeshAsset);
		if (!StaticMesh)
		{
			return nullptr;
		}

		// The slots' materials as the runtime builds them from the live wrappers. The instances are kept alive by the presentation
		TArray<TObjectPtr<UMaterialInterface>> OverrideMaterials;
		if (!Read::BuildMaterialInstances(Pending.Materials, *StaticMesh, /*InMIDOuter*/ nullptr, OverrideMaterials))
		{
			OverrideMaterials.Reset();
		}

		// What the loaded mesh component stages on its own Mass entity, derived from the same values by the same rules
		const TSharedRef<UE::SceneGraphAPI::Mass::FDetachedMassEntitySharedDesc> Desc = MakeShared<UE::SceneGraphAPI::Mass::FDetachedMassEntitySharedDesc>();
		UE::SceneGraphMass::AddMeshToDetachedEntity(Pending.Values, Pending.Collision, *StaticMesh, OverrideMaterials, *Desc);

		// Like a loaded entity's, the Mass entity of a mesh that collides with something carries the collision settings of its body,
		// which is set up as FVerseRigidBody sets up a loaded entity's: from the mesh's body setup and the component's Collidable and Queryable
		const ECollisionEnabled::Type CollisionEnabled = StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup()
			? verse::MakeCollisionEnabled(Pending.Collision.IsCollidable(), Pending.Collision.IsQueryable()) : ECollisionEnabled::NoCollision;
		if (CollisionEnabled != ECollisionEnabled::NoCollision)
		{
			FBodyInstance BodyInstance;
			UE::SceneGraphPhysics::ConfigureMeshBodyInstance(BodyInstance, StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup());

			FMassPhysicsCollisionSettingsFragment CollisionSettingsFragment;
			UE::SceneGraphPhysics::BuildMeshCollisionSettingsFragment(BodyInstance.GetResponseToChannels(), CollisionEnabled, Pending.Collision.CanAffectNavigation(), CollisionSettingsFragment);
			Desc->ConstSharedFragments.Add(FInstancedStruct::Make(CollisionSettingsFragment));
		}

		const TSharedRef<FPresentation> Presentation = MakeShared<FPresentation>();
		Presentation->MeshClass = Pending.MeshClass;
		Presentation->Values = Pending.Values;
		Presentation->Materials = Pending.Materials;
		Presentation->Collision = Pending.Collision;
		Presentation->Desc = Desc;
		Presentation->CollisionEnabled = CollisionEnabled;
		Presentation->Assets.Add(StaticMesh);
		for (const TObjectPtr<UMaterialInterface>& Material : OverrideMaterials)
		{
			if (Material)
			{
				Presentation->Assets.Add(Material);
			}
		}

		Presentations.Add(Hash, Presentation);
		return Presentation;
	}

	bool FEntityMetaDataProxies::MakeProxyDesc(const FPendingProxy& Pending, UE::SceneGraphAPI::Mass::FDetachedMassEntityDesc& OutDesc, FProxy& InOutProxy, FTransform& OutWorldTransform)
	{
		// Where the transform component of a loaded entity would put it
		if (!ComputeProxyWorldTransform(Pending.Node, &InOutProxy, OutWorldTransform))
		{
			return false;
		}

		const TSharedPtr<FPresentation> Presentation = FindOrMakePresentation(Pending);
		if (!Presentation)
		{
			return false;
		}

		if (!Presentation->PackedMeshDesc.IsSet())
		{
			OutDesc.Shared = Presentation->Desc;
			OutDesc.Fragments.Add(FInstancedStruct::Make(FTransformFragment(OutWorldTransform)));
		}

		// The fragments / packed mesh instance reference the mesh and the materials weakly: the proxy keeps them in memory through its presentation
		InOutProxy.Presentation = Presentation;
		return true;
	}

	bool FEntityMetaDataProxies::ComputeProxyWorldTransform(FResolvedEntityId Node, FProxy* InOutProxy, FTransform& OutWorldTransform)
	{
		// Where the node was saved. Unavailable for one, a transform with an origin the record does not hold
		FTransform SavedWorldTransform;
		if (!Read::BuildWorldTransform(Tree, Node, SavedWorldTransform).HasOutput())
		{
			return false;
		}

		OutWorldTransform = SavedWorldTransform;
		const UObject* LiveAncestor = nullptr;

		// The tree only knows what was saved: under a loaded ancestor, the node is where it was saved relative to that ancestor, from
		// where the ancestor is now. The node itself is not loaded, or it would have no proxy
		for (FResolvedEntityId Ancestor = Tree.GetParent(Node); Ancestor.IsSet(); Ancestor = Tree.GetParent(Ancestor))
		{
			const verse::entity* LoadedEntity = Cast<verse::entity>(FindLoadedEntity(Ancestor));
			FTransform SavedAncestorWorldTransform;
			if (!LoadedEntity || !Read::BuildWorldTransform(Tree, Ancestor, SavedAncestorWorldTransform).HasOutput())
			{
				continue;
			}

			// Where it is now, saved or not. The stored value only: reevaluating the transform would write it
			const verse::transform_component* TransformComponent = UE::SceneGraphAPI::GetRelevantTransformComponent(LoadedEntity);
			const FTransform LiveWorldTransform = TransformComponent ? TransformComponent->GetGlobalFTransformDirect() : FTransform::Identity;
			OutWorldTransform = SavedWorldTransform.GetRelativeTransform(SavedAncestorWorldTransform) * LiveWorldTransform;

			// Followed from now on. Its transform is only recorded the first time: a proxy computed with a newer one than the
			// others' must not hide from them that it moved
			LiveAncestor = LoadedEntity;
			LiveAncestors.FindOrAdd(LoadedEntity, LiveWorldTransform);
			break;
		}

		if (InOutProxy)
		{
			InOutProxy->LiveAncestor = LiveAncestor;
		}
		return true;
	}

	const UObject* FEntityMetaDataProxies::FindLoadedEntity(FResolvedEntityId Node)
	{
		if (const TWeakObjectPtr<const UObject>* Cached = LoadedEntityCache.Find(Node))
		{
			return Cached->Get();
		}

		// @todo_sg_metadata the path is the saved one: an instanced world, whose package has another name, needs it remapped
		const UObject* LoadedEntity = Tree.GetPath(Node).ResolveObject();
		LoadedEntityCache.Add(Node, LoadedEntity);
		return LoadedEntity;
	}

	void FEntityMetaDataProxies::MarkSubtreeTransformDirty(FResolvedEntityId Node)
	{
		Tree.ForEachInSubtree(Node, [this](FResolvedEntityId Descendant)
		{
			const FProxy* Proxy = FindProxy(Descendant);
			if (Proxy && Proxy->State == EProxyState::Built)
			{
				DirtyTransforms.Add(Descendant.Index);
			}
		});
	}

	void FEntityMetaDataProxies::MarkMovedLiveAncestorsDirty()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::MarkMovedLiveAncestorsDirty);

		// The ancestors first: a few entities, however many proxies are relative to them
		TSet<TWeakObjectPtr<const UObject>> ChangedAncestors;
		for (auto It = LiveAncestors.CreateIterator(); It; ++It)
		{
			// Gone: its proxies fall back on the metadata, or on another ancestor
			const verse::entity* LiveAncestor = Cast<verse::entity>(It.Key().Get());
			if (!LiveAncestor)
			{
				ChangedAncestors.Add(It.Key());
				It.RemoveCurrent();
				continue;
			}

			const verse::transform_component* TransformComponent = UE::SceneGraphAPI::GetRelevantTransformComponent(LiveAncestor);
			const FTransform CurrentTransform = TransformComponent ? TransformComponent->GetGlobalFTransformDirect() : FTransform::Identity;
			if (!CurrentTransform.Equals(It.Value()))
			{
				ChangedAncestors.Add(It.Key());
				It.Value() = CurrentTransform;
			}
		}

		if (ChangedAncestors.IsEmpty())
		{
			return;
		}

		// One moved or went away: the proxies relative to it are found by looking at them all
		for (int32 Slot = 0; Slot < Proxies.Num(); ++Slot)
		{
			const FProxy& Proxy = Proxies[Slot];
			if (Proxy.State == EProxyState::Built && !Proxy.LiveAncestor.IsExplicitlyNull() && ChangedAncestors.Contains(Proxy.LiveAncestor))
			{
				DirtyTransforms.Add(Slot);
			}
		}
	}

	bool FEntityMetaDataProxies::FlushDirtyTransforms()
	{
		UWorld* WorldPtr = World.Get();
		if (DirtyTransforms.IsEmpty() || !WorldPtr)
		{
			return true;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(FEntityMetaDataProxies::FlushDirtyTransforms);

		TArray<TPair<FMassEntityHandle, FTransform>> Transforms;
		TArray<int32> Slots;
		TArray<TPair<int32, FTransform>> PackedMeshTransforms;
		Transforms.Reserve(DirtyTransforms.Num());
		Slots.Reserve(DirtyTransforms.Num());
		for (const int32 Slot : DirtyTransforms)
		{
			if (!Proxies.IsValidIndex(Slot) || Proxies[Slot].State != EProxyState::Built)
			{
				continue;
			}

			// A transform that does not read anymore leaves the proxy where it is
			const FResolvedEntityId Node{ Slot, Proxies[Slot].Serial };
			FTransform WorldTransform;
			if (Tree.IsValid(Node) && ComputeProxyWorldTransform(Node, &Proxies[Slot], WorldTransform))
			{
				if (Proxies[Slot].PackedMeshInstance)
				{
					PackedMeshTransforms.Emplace(Slot, WorldTransform);
				}
				else
				{
					Transforms.Emplace(Proxies[Slot].MassEntity, WorldTransform);
					Slots.Add(Slot);
				}
			}
		}

		if (!Transforms.IsEmpty() && !UE::SceneGraphAPI::Mass::SetDetachedMassEntityTransforms(WorldPtr, Transforms))
		{
			// Mass is processing: the transforms stay flagged for the next Tick
			return false;
		}

		for (int32 Index = 0; Index < Slots.Num(); ++Index)
		{
			MoveBody(Proxies[Slots[Index]], Transforms[Index].Value);
		}

		for (const TPair<int32, FTransform>& PackedMove : PackedMeshTransforms)
		{
			if (Proxies[PackedMove.Key].PackedMeshInstance)
			{
				Proxies[PackedMove.Key].PackedMeshInstance->UpdateTransform(PackedMove.Value);
			}
		}

		DirtyTransforms.Reset();
		return true;
	}

	void FEntityMetaDataProxies::ReleaseProxy(FProxy& Proxy, EProxyState NewState)
	{
		if (Proxy.State == EProxyState::Built && Proxy.MassEntity.IsSet())
		{
			DestroyedMassEntities.Add(Proxy.MassEntity);

			// The Mass entity references the assets weakly, and lives until Mass flushes its destruction
			if (Proxy.Presentation)
			{
				ReleasedPresentations.Add(Proxy.Presentation);
			}
		}
		if (Proxy.PackedMeshInstance)
		{
			Proxy.PackedMeshInstance->RemoveFromWorld();
			Proxy.PackedMeshInstance.Reset();
		}
		DestroyBody(Proxy);

		Proxy.State = NewState;
		Proxy.Batch = nullptr;
		Proxy.MassEntity.Reset();
		Proxy.Presentation.Reset();
		Proxy.LiveAncestor.Reset();
	}

	void FEntityMetaDataProxies::FlushDestroyedMassEntities()
	{
		if (DestroyedMassEntities.IsEmpty())
		{
			return;
		}

		if (UWorld* WorldPtr = World.Get())
		{
			UE::SceneGraphAPI::Mass::DestroyDetachedMassEntities(WorldPtr, DestroyedMassEntities);
			DestroyingMassEntities.Append(DestroyedMassEntities);
		}
		DestroyedMassEntities.Reset();
	}

	void FEntityMetaDataProxies::ReleaseDestroyedPresentations()
	{
		if (ReleasedPresentations.IsEmpty() && DestroyingMassEntities.IsEmpty())
		{
			return;
		}

		// The entities died with the entity manager when there is none
		UWorld* WorldPtr = World.Get();
		if (const UMassEntitySubsystem* EntitySubsystem = WorldPtr ? WorldPtr->GetSubsystem<UMassEntitySubsystem>() : nullptr)
		{
			const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();
			DestroyingMassEntities.RemoveAllSwap([&EntityManager](const FMassEntityHandle MassEntity)
			{
				return !EntityManager.IsEntityValid(MassEntity);
			}, EAllowShrinking::No);
		}
		else
		{
			DestroyingMassEntities.Reset();
		}

		// Together: Mass destroys what it was asked to in one flush
		if (DestroyingMassEntities.IsEmpty() && DestroyedMassEntities.IsEmpty())
		{
			ReleasedPresentations.Reset();
		}
	}

	void FEntityMetaDataProxies::CreateBody(FProxy& Proxy, const FTransform& WorldTransform)
	{
		const FPresentation* Presentation = Proxy.Presentation.Get();
		if (!Presentation || Presentation->CollisionEnabled == ECollisionEnabled::NoCollision)
		{
			return;
		}

		// In the physics scene the bodies of the loaded entities of the world are in. Nothing owns the body: a hit on it resolves to no entity
		UWorld* WorldPtr = World.Get();
		FPhysScene* PhysicsScene = WorldPtr ? WorldPtr->GetPhysicsScene() : nullptr;
		const UStaticMesh* StaticMesh = Presentation->Assets.IsEmpty() ? nullptr : Cast<UStaticMesh>(Presentation->Assets[0]);
		UBodySetup* BodySetup = StaticMesh ? StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr;
		if (!PhysicsScene || !BodySetup)
		{
			return;
		}

		Proxy.BodyInstance = MakeShared<FBodyInstance>();
		UE::SceneGraphPhysics::ConfigureMeshBodyInstance(*Proxy.BodyInstance, BodySetup);
		Proxy.BodyInstance->SetCollisionEnabled(Presentation->CollisionEnabled);
		UE::SceneGraphPhysics::InitMeshBodyInstance(*Proxy.BodyInstance, *BodySetup, WorldTransform, /*SourceObject*/ nullptr, *PhysicsScene, /*BodyInstanceOwner*/ nullptr);

		if (!Proxy.BodyInstance->IsValidBodyInstance())
		{
			Proxy.BodyInstance.Reset();
		}
	}

	void FEntityMetaDataProxies::MoveBody(FProxy& Proxy, const FTransform& WorldTransform)
	{
		if (Proxy.BodyInstance && Proxy.BodyInstance->IsValidBodyInstance())
		{
			Proxy.BodyInstance->SetBodyTransform(WorldTransform, ETeleportType::ResetPhysics);
			Proxy.BodyInstance->UpdateBodyScale(WorldTransform.GetScale3D());
		}
	}

	void FEntityMetaDataProxies::DestroyBody(FProxy& Proxy)
	{
		if (Proxy.BodyInstance && Proxy.BodyInstance->IsValidBodyInstance())
		{
			// A body whose physics scene went with the world cannot be terminated: its solver is gone
			const UWorld* WorldPtr = World.Get();
			if (WorldPtr && WorldPtr->GetPhysicsScene())
			{
				Proxy.BodyInstance->TermBody();
			}
		}
		Proxy.BodyInstance.Reset();
	}
}
