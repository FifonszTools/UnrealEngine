// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "ChaosDeformableBase/CollisionSources.h"

// ChaosCloth is required only for the physics asset and aggregate geometry collision extraction, shared here to avoid duplicating the extraction code.
#include "ChaosCloth/ChaosClothingSimulationCollider.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/EnvironmentalCollisions.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "StaticMeshEngineData.h"

namespace UE::Chaos::Deformable::Private
{
	// Bake a component scale into the shapes, radii and lengths assume uniform scale like the cloth environmental collisions
	static void ScaleCollisionData(FClothCollisionData& CollisionData, const FVector& Scale3D)
	{
		const float UniformScale = (float)FMath::Abs(Scale3D.X);
		for (FClothCollisionPrim_Sphere& Sphere : CollisionData.Spheres)
		{
			Sphere.LocalPosition *= Scale3D;
			Sphere.Radius *= UniformScale;
		}
		for (FClothCollisionPrim_Box& Box : CollisionData.Boxes)
		{
			Box.LocalPosition *= Scale3D;
			Box.HalfExtents *= Scale3D.GetAbs();
		}
		const bool bCanScaleNormals = Scale3D.GetAbsMin() > UE_SMALL_NUMBER;
		for (FClothCollisionPrim_Convex& Convex : CollisionData.Convexes)
		{
			for (FVector& SurfacePoint : Convex.SurfacePoints)
			{
				SurfacePoint *= Scale3D;
			}
			for (FClothCollisionPrim_ConvexFace& Face : Convex.Faces)
			{
				if (bCanScaleNormals && Face.Indices.Num() && Convex.SurfacePoints.IsValidIndex(Face.Indices[0]))
				{
					// Normals transform with the inverse scale
					Face.Plane = FPlane(Convex.SurfacePoints[Face.Indices[0]], (FVector(Face.Plane) / Scale3D).GetSafeNormal());
				}
			}
		}
		for (FClothCollisionPrim_ExtrudedTaperedCapsule& ExtrudedTaperedCapsule : CollisionData.ExtrudedTaperedCapsules)
		{
			ExtrudedTaperedCapsule.LocalPosition *= Scale3D;
			ExtrudedTaperedCapsule.Length *= UniformScale;
			ExtrudedTaperedCapsule.Width *= UniformScale;
			ExtrudedTaperedCapsule.Radius1 *= UniformScale;
			ExtrudedTaperedCapsule.Radius2 *= UniformScale;
		}
	}
}

namespace UE::Chaos::Deformable
{
	FCollisionSources::FCollisionSources(USkinnedMeshComponent* InOwnerComponent, bool bInCollideWithEnvironment)
		: OwnerComponent(InOwnerComponent)
		, bCollideWithEnvironment(bInCollideWithEnvironment)
	{}

	FCollisionSources::~FCollisionSources() = default;

	void FCollisionSources::Add(USkinnedMeshComponent* SourceComponent, const UPhysicsAsset* SourcePhysicsAsset, bool bUseSphylsOnly)
	{
		if (OwnerComponent.IsValid() && SourceComponent && SourcePhysicsAsset)
		{
			FCollisionSource* const FoundCollisionSource = CollisionSources.FindByPredicate(
				[SourceComponent, SourcePhysicsAsset](const FCollisionSource& CollisionSource)
				{
					return CollisionSource.SourceComponent == SourceComponent && CollisionSource.SourcePhysicsAsset == SourcePhysicsAsset;
				}
			);

			if (!FoundCollisionSource)
			{
				// Add the new collision source
				CollisionSources.Emplace(SourceComponent, SourcePhysicsAsset, bUseSphylsOnly);

				// Add prerequisite so we don't end up with a frame delay
				OwnerComponent->PrimaryComponentTick.AddPrerequisite(SourceComponent, SourceComponent->PrimaryComponentTick);

				// Mark the collision sources as changed
				++Version;
			}
		}
	}

	void FCollisionSources::Remove(const USkinnedMeshComponent* SourceComponent)
	{
		if (SourceComponent)
		{
			// Note: Stale prerequises are removed when in the QueueTickFunction once the source object has been destroyed.
			const int32 NumRemoved = CollisionSources.RemoveAll([SourceComponent](const FCollisionSource& CollisionSource)
				{
					return !CollisionSource.SourceComponent.IsValid() || CollisionSource.SourceComponent == SourceComponent;
				});
		
			// Mark the collision sources as changed
			if (NumRemoved > 0)
			{
				++Version;
			}
		}
	}

	void FCollisionSources::Remove(const USkinnedMeshComponent* SourceComponent, const UPhysicsAsset* SourcePhysicsAsset)
	{
		if (SourceComponent)
		{
			// Note: Stale prerequises are removed when in the QueueTickFunction once the source object has been destroyed.
			const int32 NumRemoved = CollisionSources.RemoveAll([SourceComponent, SourcePhysicsAsset](const FCollisionSource& CollisionSource)
				{
					return !CollisionSource.SourceComponent.IsValid() ||
						(CollisionSource.SourceComponent == SourceComponent && CollisionSource.SourcePhysicsAsset == SourcePhysicsAsset);
				});

			// Mark the collision sources as changed
			if (NumRemoved > 0)
			{
				++Version;
			}
		}
	}

	void FCollisionSources::Add(UStaticMeshComponent* SourceComponent)
	{
		if (OwnerComponent.IsValid() && SourceComponent)
		{
			const bool bIsFound = StaticMeshCollisionSources.ContainsByPredicate([SourceComponent](const FStaticMeshCollisionSource& CollisionSource)
				{
					return CollisionSource.SourceComponent == SourceComponent;
				});

			if (!bIsFound)
			{
				StaticMeshCollisionSources.Emplace(SourceComponent);
			}
		}
	}

	void FCollisionSources::Remove(const UStaticMeshComponent* SourceComponent)
	{
		if (SourceComponent)
		{
			StaticMeshCollisionSources.RemoveAll([SourceComponent](const FStaticMeshCollisionSource& CollisionSource)
				{
					return !CollisionSource.SourceComponent.IsValid() || CollisionSource.SourceComponent == SourceComponent;
				});
		}
	}

	void FCollisionSources::AddExternalCollisions(const FClothCollisionData& InExternalCollisions)
	{
		ExternalCollisions.Append(InExternalCollisions);
	}

	void FCollisionSources::ClearExternalCollisions()
	{
		ExternalCollisions.Reset();
	}

	void FCollisionSources::Reset()
	{
		CollisionSources.Reset();
		StaticMeshCollisionSources.Reset();
		++Version;
	}

	void FCollisionSources::SetOwnerComponent(USkinnedMeshComponent* InOwnerComponent)
	{
		OwnerComponent = MakeWeakObjectPtr(InOwnerComponent);
	}

	void FCollisionSources::ExtractSkinnedMeshCollisionData(FClothCollisionData& CollisionData)
	{
		CollisionData.Reset();
		if (OwnerComponent.IsValid())
		{
			for (FCollisionSource& CollisionSource : CollisionSources)
			{
				CollisionSource.ExtractCollisionData(*OwnerComponent, CollisionData);
			}

		}
	}

	void FCollisionSources::ExtractStaticMeshCollisionData(FClothCollisionData& CollisionData)
	{
		CollisionData.Reset();
		if (OwnerComponent.IsValid())
		{
			for (FStaticMeshCollisionSource& CollisionSource : StaticMeshCollisionSources)
			{
				CollisionSource.ExtractCollisionData(*OwnerComponent, CollisionData);
			}
		}
	}

	void FCollisionSources::ResolveWeakComponentPtrs()
	{
		for (FCollisionSource& CollisionSource : CollisionSources)
		{
			CollisionSource.ResolvedSourceComponent = CollisionSource.SourceComponent.Get();
		}
		for (FStaticMeshCollisionSource& CollisionSource : StaticMeshCollisionSources)
		{
			CollisionSource.ResolvedSourceComponent = CollisionSource.SourceComponent.Get();
		}
	}

	void FCollisionSources::ExtractEnvironmentalCollisionData(FClothCollisionData& CollisionData)
	{
		CollisionData.Reset();
		if (OwnerComponent.IsValid())
		{
			if (bCollideWithEnvironment)
			{
				FEnvironmentalCollisions::AppendCollisionDataFromEnvironment(OwnerComponent.Get(), CollisionData);
			}
		}
	}

	void FCollisionSources::ExtractExternalCollisionData(FClothCollisionData& CollisionData)
	{
		CollisionData = ExternalCollisions;
	}

	bool FCollisionSourcesProxy::IsCollisionDataUpToDate() const
	{
		if (Version != CollisionSources.Version || ObservedBoneRevisions.Num() != CollisionSources.CollisionSources.Num())
		{
			return false;
		}

		for (int32 SourceIndex = 0; SourceIndex < ObservedBoneRevisions.Num(); ++SourceIndex)
		{
			const FCollisionSources::FCollisionSource& CollisionSource = CollisionSources.CollisionSources[SourceIndex];
			// An expired source resolves to revision 0 so that its removal from the aggregate registers as stale.
			const uint32 BoneTransformRevisionNumber = CollisionSource.ResolvedSourceComponent ? CollisionSource.ResolvedSourceComponent->GetBoneTransformRevisionNumber() : 0;
			if (ObservedBoneRevisions[SourceIndex] != BoneTransformRevisionNumber)
			{
				return false;
			}
		}

		return true;
	}

	void FCollisionSourcesProxy::MarkCollisionDataUpToDate()
	{
		Version = CollisionSources.Version;

		ObservedBoneRevisions.SetNum(CollisionSources.CollisionSources.Num());
		for (int32 SourceIndex = 0; SourceIndex < ObservedBoneRevisions.Num(); ++SourceIndex)
		{
			const FCollisionSources::FCollisionSource& CollisionSource = CollisionSources.CollisionSources[SourceIndex];
			ObservedBoneRevisions[SourceIndex] = CollisionSource.ResolvedSourceComponent ? CollisionSource.ResolvedSourceComponent->GetBoneTransformRevisionNumber() : 0;
		}
	}

	void FCollisionSourcesProxy::ExtractCollisionData()
	{
		bool bCollisionDataChanged = false;

		CollisionSources.ResolveWeakComponentPtrs();

		if (!IsCollisionDataUpToDate())
		{
			CollisionSources.ExtractSkinnedMeshCollisionData(SkinnedMeshCollisionData);
			MarkCollisionDataUpToDate();
			bCollisionDataChanged = true;
		}

		// StaticMeshCollisionData changes every frame, so if we had some before, it's now stale.
		bCollisionDataChanged |= !StaticMeshCollisionData.IsEmpty();

		CollisionSources.ExtractStaticMeshCollisionData(StaticMeshCollisionData);
		bCollisionDataChanged |= !StaticMeshCollisionData.IsEmpty();

		// EnvironmentalCollisionData changes every frame, so if we had some before, it's now stale.
		bCollisionDataChanged |= !EnvironmentalCollisionData.IsEmpty();

		CollisionSources.ExtractEnvironmentalCollisionData(EnvironmentalCollisionData);
		bCollisionDataChanged |= !EnvironmentalCollisionData.IsEmpty();

		// ExternalCollisionData changes every frame, so if we had some before, it's now stale.
		bCollisionDataChanged |= !ExternalCollisionData.IsEmpty();

		CollisionSources.ExtractExternalCollisionData(ExternalCollisionData);
		bCollisionDataChanged |= !ExternalCollisionData.IsEmpty();

		if (bCollisionDataChanged)
		{
			CollisionData = SkinnedMeshCollisionData;
			CollisionData.Append(StaticMeshCollisionData);
			CollisionData.Append(EnvironmentalCollisionData);
			CollisionData.Append(ExternalCollisionData);
		}
	}

	FCollisionSources::FCollisionSource::FCollisionSource(
		USkinnedMeshComponent* InSourceComponent,
		const UPhysicsAsset* InSourcePhysicsAsset,
		bool bInUseSphylsOnly)
		: SourceComponent(InSourceComponent)
		, SourcePhysicsAsset(InSourcePhysicsAsset)
		, bUseSphylsOnly(bInUseSphylsOnly)
	{}

	void FCollisionSources::FCollisionSource::ExtractCollisionData(const USkinnedMeshComponent& InOwnerComponent, FClothCollisionData& CollisionData)
	{
		if (ResolvedSourceComponent)
		{
			const USkinnedAsset* SkinnedAsset = ResolvedSourceComponent->GetSkinnedAsset();

			// Extract the collision data if not already cached
			if (CachedSkinnedAsset != SkinnedAsset)
			{
				CachedSkinnedAsset = SkinnedAsset;
				CachedCollisionData.Reset();
				CachedUsedBoneIndices.Reset();

				const UPhysicsAsset* const PhysicsAsset = SourcePhysicsAsset.Get();

				if (SkinnedAsset && PhysicsAsset)
				{
					// Extract collisions
					// Currently not handling extended collision data
					::Chaos::FClothCollisionDataExtended ExtendedData;
					TArray<int32> UsedSubBoneIndices;

					// Extract collisions
					constexpr bool bSkipMissingBones = true;
					::Chaos::FSimulationColliderBase::ExtractPhysicsAssetCollision(
						PhysicsAsset,
						&SkinnedAsset->GetRefSkeleton(),
						CachedCollisionData,
						ExtendedData,
						CachedUsedBoneIndices,
						UsedSubBoneIndices,
						bUseSphylsOnly,
						bSkipMissingBones);
				}
			}

			// Transform and add the cached collisions
			if (CachedUsedBoneIndices.Num())
			{
				// Calculate the component to component transform
				FTransform ComponentToComponentTransform;
				if (SourceComponent != &InOwnerComponent)
				{
					FTransform DestClothComponentTransform = InOwnerComponent.GetComponentTransform();
					DestClothComponentTransform.RemoveScaling();  // The collision source doesn't need the scale of the cloth skeletal mesh applied to it (but it does need the source scale from the component transform)
					ComponentToComponentTransform = SourceComponent->GetComponentTransform() * DestClothComponentTransform.Inverse();
				}

				// Retrieve the bone transforms
				TArray<FTransform> BoneTransforms;
				BoneTransforms.Reserve(CachedUsedBoneIndices.Num());
				for (const int32 UsedBoneIndex : CachedUsedBoneIndices)
				{
					BoneTransforms.Emplace(SourceComponent->GetBoneTransform(UsedBoneIndex, ComponentToComponentTransform));
				}

				// Append the transformed collision elements
				CollisionData.AppendTransformed(CachedCollisionData, BoneTransforms);
			}
		}
	}

	FCollisionSources::FStaticMeshCollisionSource::FStaticMeshCollisionSource(UStaticMeshComponent* InSourceComponent)
		: SourceComponent(InSourceComponent)
	{}

	void FCollisionSources::FStaticMeshCollisionSource::ExtractCollisionData(const USkinnedMeshComponent& InOwnerComponent, FClothCollisionData& CollisionData)
	{
		if (!ResolvedSourceComponent)
		{
			return;
		}

		// Convert the simple collision shapes only when the mesh or its scale changes
		const UStaticMesh* const StaticMesh = ResolvedSourceComponent->GetStaticMesh();
		FTransform SourceComponentTransform = ResolvedSourceComponent->GetComponentTransform();
		const FVector Scale3D = SourceComponentTransform.GetScale3D();
		if (CachedStaticMesh != StaticMesh || !CachedScale3D.Equals(Scale3D))
		{
			CachedStaticMesh = StaticMesh;
			CachedScale3D = Scale3D;
			CachedCollisionData.Reset();
			if (const UBodySetup* const BodySetup = StaticMesh ? StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr)
			{
				// External collisions don't carry extended data
				::Chaos::FClothCollisionDataExtended ExtendedData;
				TArray<int32> UsedSubBoneIndices;
				::Chaos::FSimulationColliderBase::ExtractAggregateGeomCollision(
					BodySetup->AggGeom, /*MappedBoneIndex =*/ 0, /*ReferenceSkeleton =*/ nullptr, CachedCollisionData, ExtendedData, UsedSubBoneIndices);
				Private::ScaleCollisionData(CachedCollisionData, Scale3D);
			}
		}

		if (!CachedCollisionData.IsEmpty())
		{
			FTransform OwnerComponentTransform = InOwnerComponent.GetComponentTransform();
			OwnerComponentTransform.RemoveScaling();
			SourceComponentTransform.RemoveScaling();  // Already baked into the cached shapes
			CollisionData.AppendTransformed(CachedCollisionData, { SourceComponentTransform * OwnerComponentTransform.Inverse() });
		}
	}
}  // End namespace UE::Chaos::Deformable
