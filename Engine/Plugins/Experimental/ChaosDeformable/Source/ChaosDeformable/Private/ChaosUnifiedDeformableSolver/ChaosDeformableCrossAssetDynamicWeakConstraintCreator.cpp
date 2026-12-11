// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosUnifiedDeformableSolver/ChaosDeformableCrossAssetDynamicWeakConstraintCreator.h"
#include "Chaos/CollectionPropertyFacade.h"
#include "ChaosUnifiedDeformableSolver/ChaosDeformableCrossAssetConstraints.h"
#include "Chaos/Plane.h"
#include "Chaos/AABB.h"
#include "Chaos/Framework/Parallel.h"

namespace Chaos::Softs
{
	static TAutoConsoleVariable<bool> CVarDeformableOffsetGeometricContactParallelDetection(TEXT("p.Chaos.Deformable.OGC.ParallelDetection"), true, TEXT("Run the Offset Geometric Contact point-triangle queries in parallel. Results match the serial path. [def: true]"));

	static constexpr int32 OffsetGeometricContactParallelDetectionMinBatchSize = 128;

	bool bUseOffsetGeometricContact = true;
	FAutoConsoleVariableRef CVarDeformableUseOffsetGeometricContact(TEXT("p.Chaos.Deformable.UseOffsetGeometricContact"), bUseOffsetGeometricContact, TEXT("Enable/disable Offset Geometric Contact method for collision. [def: true]"));

	bool bUseOffsetGeometricContactEdgeEdge = false;
	FAutoConsoleVariableRef CVarDeformableUseOffsetGeometricContactEdgeEdge(TEXT("p.Chaos.Deformable.UseOffsetGeometricContactEdgeEdge"), bUseOffsetGeometricContactEdgeEdge, TEXT("Enable/disable edge-edge collison for Offset Geometric Contact method. [def: false]"));


	FCrossAssetDynamicSpringConstraintCreator::FCrossAssetDynamicSpringConstraintCreator()
		: Evolution(nullptr)
		, DeformableCrossAssetConstraints(MakeShared<FDeformableCrossAssetConstraints>())
	{}

	void FCrossAssetDynamicSpringConstraintCreator::Initialize(Softs::FDeformableEvolution* InEvolution,
		const TSharedRef<const FManagedArrayCollection>& InManagedArrayCollection,
		const TArray<const ::Chaos::FTriangleMesh*>& InTriangleMeshes,
		const TArray<int32>& NumParticles,
		TSharedRef<FDeformableCrossAssetConstraints> InDeformableCrossAssetConstraints)
	{
		Evolution = InEvolution;
		DeformableCrossAssetConstraints = InDeformableCrossAssetConstraints;
		const Softs::FCollectionPropertyConstFacade Property = Softs::FCollectionPropertyConstFacade(InManagedArrayCollection);
		if (GetUseAssetCollisions(Property, false))
		{
			SetTriangleMesh(InTriangleMeshes, NumParticles);
			SpringStiffnessMultiplier = GetAssetCollisionStiffness(Property, 0.f);
			DetectRadius = GetAssetCollisionSearchRadius(Property, 0.f);
			RepulsionRadius = GetAssetCollisionRepulsionRadius(Property, 0.f);
			if (bUseOffsetGeometricContact)
			{
				AddOffsetGeometricContactCollisionDetectionInitRule();
				// Runs after PostInitialGuessParallelInits (GSMain::Init wipes transient topology).
				Evolution->AddPostInitialGuessCrossAssetInit(
					[CrossAssetConstraints = DeformableCrossAssetConstraints](const TArray<Softs::FSolverParticlesRange>& /*SoftBodyParticles*/, const Softs::FSolverReal /*Dt*/)
					{
						CrossAssetConstraints->ReAddDynamicTransientConstraints();
					});
			}
		}
	}

	void FCrossAssetDynamicSpringConstraintCreator::SetTriangleMesh(const TArray<const ::Chaos::FTriangleMesh*>& InTriangleMeshes, const TArray<int32>& NumParticles)
	{
		check(InTriangleMeshes.Num() == NumParticles.Num());
		TriangleMeshes = InTriangleMeshes;
		TriangleSpatialHashes.Reset();
		TriangleSpatialHashes.SetNum(InTriangleMeshes.Num());
	}

	bool FCrossAssetDynamicSpringConstraintCreator::IsCollidable(int32 SoftBodyId) const
	{
		return TriangleMeshes.IsValidIndex(SoftBodyId) && TriangleMeshes[SoftBodyId] && Evolution && Evolution->IsSoftBodyActive(SoftBodyId);
	}

	void FCrossAssetDynamicSpringConstraintCreator::AddOffsetGeometricContactCollisionDetectionInitRule()
	{
		Evolution->AddOffsetGeometricContactCollisionDetectionInit(
			[this](const TArray<Softs::FSolverParticlesRange>& SoftBodyParticles,
				const TArray<FSolverAABB3>& SoftBodyBounds,
				TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
				TArray<TArrayView<bool>>& IsParticleInContact,
				FSolverReal InParticleConservativeBoundRatio)
			{
				if (ValidateParticles(SoftBodyParticles))
				{
					InitializeBounds(ParticleConservativeBounds);
					DeformableCrossAssetConstraints->ClearDynamicConstraintRules();
					BroadPhaseAABBTest(SoftBodyBounds);
					if (!this->PointTriangleCollisionDetectionSpatialHashOffsetGeometricContact(SoftBodyParticles, ParticleConservativeBounds, InParticleConservativeBoundRatio))
					{
						return false;
					}
					if (bUseOffsetGeometricContactEdgeEdge)
					{
						this->EdgeEdgeCollisionDetectionSpatialHashOffsetGeometricContact(SoftBodyParticles, ParticleConservativeBounds, InParticleConservativeBoundRatio);
					}
					InitializeGSTransientColor();
					HandleParticleConservativeBounds(SoftBodyParticles, ParticleConservativeBounds, IsParticleInContact, InParticleConservativeBoundRatio);
					return true;
				}
				return false;
			});
	}

	bool FCrossAssetDynamicSpringConstraintCreator::ValidateParticles(const TArray<FSolverParticlesRange>& SoftBodyParticles)
	{
		for (int32 MeshIdx = 0; MeshIdx < SoftBodyParticles.Num(); ++MeshIdx)
		{
			//NaN check
			for (int32 ParticleIdx = 0; ParticleIdx < SoftBodyParticles[MeshIdx].Size(); ++ParticleIdx)
			{
				if (!FMath::IsFinite(SoftBodyParticles[MeshIdx].GetP(ParticleIdx).SizeSquared()))
				{
					return false;
				}
			}
		}
		return true;
	}

	void FCrossAssetDynamicSpringConstraintCreator::InitializeBounds(TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds)
	{
		for (int32 MeshIdx = 0; MeshIdx < ParticleConservativeBounds.Num(); ++MeshIdx)
		{
			for (int32 ParticleIdx = 0; ParticleIdx < ParticleConservativeBounds[MeshIdx].Num(); ++ParticleIdx)
			{
				ParticleConservativeBounds[MeshIdx][ParticleIdx] = TNumericLimits<FSolverReal>::Max();
			}
		}
	}

	void FCrossAssetDynamicSpringConstraintCreator::BroadPhaseAABBTest(const TArray<FSolverAABB3>& InSoftBodyBounds)
	{
		const FSolverReal HalfRadius = DetectRadius / 2;
		TArray<FSolverAABB3> SoftBodyBounds = InSoftBodyBounds;
		SoftBodyContactMap.Empty();
		SoftBodyContactMap.SetNum(SoftBodyBounds.Num());
		for (int32 SoftBodyIdx = 0; SoftBodyIdx < SoftBodyBounds.Num(); ++SoftBodyIdx)
		{
			SoftBodyBounds[SoftBodyIdx].Thicken(HalfRadius);
		}
		for (int32 SoftBodyIdx = 0; SoftBodyIdx < SoftBodyBounds.Num(); ++SoftBodyIdx)
		{
			if (!IsCollidable(SoftBodyIdx))
			{
				continue;
			}
			// TODO: add self collision within soft body
			for (int32 OtherSoftBodyIdx = SoftBodyIdx + 1; OtherSoftBodyIdx < SoftBodyBounds.Num(); ++OtherSoftBodyIdx)
			{
				if (IsCollidable(OtherSoftBodyIdx) && SoftBodyBounds[SoftBodyIdx].Intersects(SoftBodyBounds[OtherSoftBodyIdx]))
				{
					SoftBodyContactMap[SoftBodyIdx].Add(OtherSoftBodyIdx);
					SoftBodyContactMap[OtherSoftBodyIdx].Add(SoftBodyIdx);
				}
			}
		}
	}

	bool FCrossAssetDynamicSpringConstraintCreator::PointTriangleCollisionDetectionSpatialHashOffsetGeometricContact(
		const TArray<FSolverParticlesRange>& SoftBodyParticles, 
		TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
		FSolverReal ParticleConservativeBoundRatio)
	{
		check(SoftBodyParticles.Num() == TriangleSpatialHashes.Num());
		check(SoftBodyParticles.Num() == ParticleConservativeBounds.Num());
		check(SoftBodyParticles.Num() == SoftBodyContactMap.Num());
		// Also rejects NaN, which would never end the growing search below
		if (!(DetectRadius > (FSolverReal)0.))
		{
			return true;
		}
		// Update ParticleConservativeBounds if within DetectRadius
		// but only add repulsion constraint if within RepulsionRadius
		const FSolverReal DetectRadiusSquared = DetectRadius * DetectRadius;
		// Most contacts that matter are within the repulsion radius
		const FSolverReal InitialSearchRadius = FMath::Min(DetectRadius, FMath::Max(RepulsionRadius, (FSolverReal)0.25 * DetectRadius));
		// Cells about the size of the first query box keep the entries scanned per query low
		const FSolverReal MinSpatialLodSize = (FSolverReal)2. * InitialSearchRadius;

		for (int32 MeshIdx = 0; MeshIdx < TriangleSpatialHashes.Num(); ++MeshIdx)
		{
			if (SoftBodyContactMap[MeshIdx].Num() == 0)
			{
				continue; // failed broad phase AABB collision, don't build SpatialHash
			}
			// The hash is built from the positions it is queried with, since detection also reruns inside the iteration loop
			const FSolverParticlesRange& Particles = SoftBodyParticles[MeshIdx];
			HashPositions.SetNumUninitialized(Particles.Size(), EAllowShrinking::No);
			// prevent particle positions overflow
			constexpr FSolverReal Huge = (FSolverReal)UE_FLOAT_NON_FRACTIONAL;
			for (int32 ParticleIdx = 0; ParticleIdx < Particles.Size(); ++ParticleIdx)
			{
				const FSolverVec3& Pos = Particles.GetP(ParticleIdx);
				if (FMath::Abs(Pos.X) > Huge || FMath::Abs(Pos.Y) > Huge || FMath::Abs(Pos.Z) > Huge)
				{
					return false;
				}
				HashPositions[ParticleIdx] = Pos;
			}
			TriangleMeshes[MeshIdx]->BuildSpatialHash(TConstArrayView<FSolverVec3>(HashPositions), TriangleSpatialHashes[MeshIdx], MinSpatialLodSize);
		}

		for (int32 ParticleMeshIdx = 0; ParticleMeshIdx < SoftBodyContactMap.Num(); ++ParticleMeshIdx)
		{
			check(ParticleConservativeBounds[ParticleMeshIdx].Num() == SoftBodyParticles[ParticleMeshIdx].Size());
			for (int32 MeshIdx: SoftBodyContactMap[ParticleMeshIdx])
			{
				RepulsionContacts.Reset();
				const FSolverParticlesRange& QueryParticles = SoftBodyParticles[ParticleMeshIdx];
				const FSolverParticlesRange& TriangleMeshParticle = SoftBodyParticles[MeshIdx];
				const FTriangleMesh& TriangleMesh = *TriangleMeshes[MeshIdx];
				const FTriangleMesh::TSpatialHashType<FSolverReal>& SpatialHash = TriangleSpatialHashes[MeshIdx];
				const int32 NumQueryParticles = QueryParticles.Size();

				// Queries only read the hash, mesh and positions; contacts are assembled below in particle order so the result matches a serial run.
				ClosestTriangles.SetNumUninitialized(NumQueryParticles, EAllowShrinking::No);
				PhysicsParallelForRange(NumQueryParticles,
					[&QueryParticles, &TriangleMeshParticle, &TriangleMesh, &SpatialHash, DetectRadiusSquared, InitialSearchRadius, this](int32 StartIdx, int32 EndIdx)
					{
						const TArray<TVec3<int32>>& Elements = TriangleMesh.GetElements();
						for (int32 ParticleIdx = StartIdx; ParticleIdx < EndIdx; ++ParticleIdx)
						{
							FClosestTriangle& Closest = ClosestTriangles[ParticleIdx];
							Closest.TriangleIndex = INDEX_NONE;
							const FSolverVec3& Point = QueryParticles.GetP(ParticleIdx);
							FSolverReal MinDistanceSquared = DetectRadiusSquared;
							// Only the closest triangle is needed: a hit within a small radius is the global closest, since any closer
							// triangle's bounds overlap the same box. Grow the box only when it holds no hit, to keep the candidate count low.
							for (FSolverReal SearchRadius = InitialSearchRadius; ; SearchRadius = FMath::Min((FSolverReal)2. * SearchRadius, DetectRadius))
							{
								TAABB<FSolverReal, 3> QueryBounds(Point, Point);
								QueryBounds.Thicken(SearchRadius);
								MinDistanceSquared = SearchRadius < DetectRadius ? SearchRadius * SearchRadius : DetectRadiusSquared;
								//TODO: add broad phase test
								SpatialHash.ForEachIntersection(QueryBounds, [&](const int32 TriangleIndex)
								{
									const TVec3<int32>& Elem = Elements[TriangleIndex];
									FSolverVec3 Bary;
									const FSolverVec3 ClosestPoint = FindClosestPointAndBaryOnTriangle(
										TriangleMeshParticle.GetP(Elem[0]), TriangleMeshParticle.GetP(Elem[1]), TriangleMeshParticle.GetP(Elem[2]), Point, Bary);
									const FSolverReal DistanceSquared = (Point - ClosestPoint).SizeSquared();
									// Hash candidates come in a thread-dependent order, so ties go to the lowest triangle index to keep the result deterministic
									if (DistanceSquared < MinDistanceSquared
										|| (DistanceSquared == MinDistanceSquared && Closest.TriangleIndex != INDEX_NONE && TriangleIndex < Closest.TriangleIndex))
									{
										MinDistanceSquared = DistanceSquared;
										Closest.TriangleIndex = TriangleIndex;
										Closest.Bary = Bary;
									}
								});
								if (Closest.TriangleIndex != INDEX_NONE || SearchRadius >= DetectRadius)
								{
									break;
								}
							}
							if (Closest.TriangleIndex != INDEX_NONE)
							{
								Closest.Distance = FMath::Sqrt(MinDistanceSquared);
							}
						}
					}, OffsetGeometricContactParallelDetectionMinBatchSize, /*bForceSingleThreaded =*/ !CVarDeformableOffsetGeometricContactParallelDetection.GetValueOnAnyThread());

				for (int32 ParticleIdx = 0; ParticleIdx < NumQueryParticles; ++ParticleIdx)
				{
					const FClosestTriangle& Closest = ClosestTriangles[ParticleIdx];
					if (Closest.TriangleIndex == INDEX_NONE)
					{
						continue;
					}
					const FSolverReal Distance = Closest.Distance;
					ParticleConservativeBounds[ParticleMeshIdx][ParticleIdx] = FMath::Min(ParticleConservativeBounds[ParticleMeshIdx][ParticleIdx], Distance);
					const TVector<int32, 3>& Elem = TriangleMesh.GetElements()[Closest.TriangleIndex];
					for (int32 TriVdx = 0; TriVdx < 3; ++TriVdx)
					{
						ParticleConservativeBounds[MeshIdx][Elem[TriVdx]] = FMath::Min(ParticleConservativeBounds[MeshIdx][Elem[TriVdx]], Distance);
					}
					if (Distance < RepulsionRadius)
					{
						FSolverReal SpringStiffness = 0.f;
						for (int32 k = 0; k < 3; k++)
						{
							SpringStiffness += Closest.Bary[k] * SpringStiffnessMultiplier * TriangleMeshParticle.M(Elem[k]);
						}
						SpringStiffness += SpringStiffnessMultiplier * QueryParticles.M(ParticleIdx);
						RepulsionContacts.Add({ Elem, Closest.Bary, ParticleIdx, SpringStiffness });
					}
				}
				if (RepulsionContacts.Num())
				{
					DeformableCrossAssetConstraints->AddDynamicRepulsionConstraint(MeshIdx, ParticleMeshIdx, RepulsionContacts, RepulsionRadius);
				}
			}
		}
		return true;
	}

	void FCrossAssetDynamicSpringConstraintCreator::EdgeEdgeCollisionDetectionSpatialHashOffsetGeometricContact(
		const TArray<FSolverParticlesRange>& SoftBodyParticles,
		TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
		FSolverReal ParticleConservativeBoundRatio)
	{
		check(SoftBodyParticles.Num() == TriangleMeshes.Num());
		check(SoftBodyParticles.Num() == ParticleConservativeBounds.Num());
		check(SoftBodyParticles.Num() == SoftBodyContactMap.Num());
		auto IsFeasibleRegion = [](const TVec2<FSolverReal>& BaryX, const TVec2<FSolverReal>& BaryY)
			{
				// Contact point is in the middle but not on a vertex
				return UE_SMALL_NUMBER < BaryX[0] && UE_SMALL_NUMBER < BaryX[1] && UE_SMALL_NUMBER < BaryY[0] && UE_SMALL_NUMBER < BaryY[1];
			};
		// Use BVH for radius-varied edge spheres (Spatial hash only supports uniform radius)
		// TODO: change BVH to FDynamicAabbTree and use Overlap()
		// TODO: only update positions instead of rebuilding it every time
		TArray<TUniquePtr<FSphere>> VertexSphereUniquePtrs;
		TArray<TArray<FSphere*>> VertexSpherePtrs;
		TArray<TBoundingVolumeHierarchy<TArray<FSphere*>, TArray<int32>, FReal, 3>> EdgeBVHs;
		VertexSpherePtrs.SetNum(TriangleMeshes.Num());
		EdgeBVHs.SetNum(TriangleMeshes.Num());
		for (int32 MeshIdx = 0; MeshIdx < TriangleMeshes.Num(); ++MeshIdx)
		{
			if (SoftBodyContactMap[MeshIdx].Num() == 0)
			{
				continue; // failed broad phase AABB collision, don't build BVH
			}
			const FSegmentMesh& SegmentMesh = TriangleMeshes[MeshIdx]->GetSegmentMesh();
			const TArray<TVec2<int32>>& Elements = SegmentMesh.GetElements();
			VertexSpherePtrs[MeshIdx].Reserve(Elements.Num());
			for (int32 EdgeIdx = 0; EdgeIdx < Elements.Num(); ++EdgeIdx)
			{
				const int32 Vertex0 = Elements[EdgeIdx][0];
				const int32 Vertex1 = Elements[EdgeIdx][1];
				const TVec3<FSolverReal> EdgeCenter = (SoftBodyParticles[MeshIdx].P(Vertex0) + SoftBodyParticles[MeshIdx].P(Vertex1)) / 2;
				const FSolverReal EdgeLength = (SoftBodyParticles[MeshIdx].P(Vertex0) - SoftBodyParticles[MeshIdx].P(Vertex1)).Size();
				VertexSphereUniquePtrs.Add(MakeUnique<FSphere>(EdgeCenter, DetectRadius + EdgeLength / 2));
				VertexSpherePtrs[MeshIdx].Add(VertexSphereUniquePtrs.Last().Get());
			}
			EdgeBVHs[MeshIdx] = TBoundingVolumeHierarchy<TArray<FSphere*>, TArray<int32>, FReal, 3>(VertexSpherePtrs[MeshIdx]);
		}

		for (int32 BVHMeshIdx = 0; BVHMeshIdx < SoftBodyParticles.Num(); ++BVHMeshIdx)
		{
			if (SoftBodyContactMap[BVHMeshIdx].Num() == 0)
			{
				continue;
			}
			const TArray<TVec2<int32>>& BVHElements = TriangleMeshes[BVHMeshIdx]->GetSegmentMesh().GetElements();
			for (int32 EdgeCenterMeshIdx : SoftBodyContactMap[BVHMeshIdx])
			{
				if (EdgeCenterMeshIdx <= BVHMeshIdx)
				{
					// Edge-edge collision only checks each pair once
					// TODO: add self collision within soft body
					continue;
				}
				const TArray<TVec2<int32>>& EdgeCenterMeshElements = TriangleMeshes[EdgeCenterMeshIdx]->GetSegmentMesh().GetElements();
				TArray<TArray<int32>> PositionTargetIndices;
				TArray<TArray<FSolverReal>> PositionTargetWeights;
				TArray<TArray<int32>> PositionTargetSecondIndices;
				TArray<TArray<FSolverReal>> PositionTargetSecondWeights;
				TArray<FSolverReal> PositionTargetStiffness;
				for (int32 EdgeIdx = 0; EdgeIdx < VertexSpherePtrs[EdgeCenterMeshIdx].Num(); ++EdgeIdx)
				{
					FSolverReal MinDistance = TNumericLimits<FSolverReal>::Max();
					TVec2<FSolverReal> MinDBaryX(0);
					TVec2<FSolverReal> MinDBaryY(0);
					int32 MinDX0Idx = 0;
					int32 MinDX1Idx = 0;
					const int32 Y0Idx = EdgeCenterMeshElements[EdgeIdx][0];
					const int32 Y1Idx = EdgeCenterMeshElements[EdgeIdx][1];
					for (int32 CollisionEdgeIdx : EdgeBVHs[BVHMeshIdx].FindAllIntersections(VertexSpherePtrs[EdgeCenterMeshIdx][EdgeIdx]->GetCenterf()))
					{
						const int32 X0Idx = BVHElements[CollisionEdgeIdx][0];
						const int32 X1Idx = BVHElements[CollisionEdgeIdx][1];
						const TVec3<FSolverReal> X0 = SoftBodyParticles[BVHMeshIdx].P(X0Idx);
						const TVec3<FSolverReal> X1 = SoftBodyParticles[BVHMeshIdx].P(X1Idx);
						const TVec3<FSolverReal> Y0 = SoftBodyParticles[EdgeCenterMeshIdx].P(Y0Idx);
						const TVec3<FSolverReal> Y1 = SoftBodyParticles[EdgeCenterMeshIdx].P(Y1Idx);
						TVec2<FSolverReal> BaryX, BaryY;
						const FSolverReal Distance = Chaos::FindClosestPointAndBaryBetweenEdges(X0, X1, Y0, Y1, BaryX, BaryY);
						ParticleConservativeBounds[BVHMeshIdx][X0Idx] = FMath::Min(ParticleConservativeBounds[BVHMeshIdx][X0Idx], Distance);
						ParticleConservativeBounds[BVHMeshIdx][X1Idx] = FMath::Min(ParticleConservativeBounds[BVHMeshIdx][X1Idx], Distance);
						ParticleConservativeBounds[EdgeCenterMeshIdx][Y0Idx] = FMath::Min(ParticleConservativeBounds[EdgeCenterMeshIdx][Y0Idx], Distance);
						ParticleConservativeBounds[EdgeCenterMeshIdx][Y1Idx] = FMath::Min(ParticleConservativeBounds[EdgeCenterMeshIdx][Y1Idx], Distance);
						if (Distance < RepulsionRadius && IsFeasibleRegion(BaryX, BaryY))
						{
							MinDistance = Distance;
							MinDBaryX = BaryX;
							MinDBaryY = BaryY;
							MinDX0Idx = X0Idx;
							MinDX1Idx = X1Idx;
						}
					}
					if (MinDistance < DetectRadius)
					{
						PositionTargetIndices.Add({ MinDX0Idx, MinDX1Idx });
						PositionTargetSecondIndices.Add({ Y0Idx, Y1Idx });
						PositionTargetWeights.Add({ MinDBaryX[0], MinDBaryX[1] });
						PositionTargetSecondWeights.Add({ MinDBaryY[0], MinDBaryY[1] });
						const FSolverReal WeightedMass =
							MinDBaryX[0] * SoftBodyParticles[BVHMeshIdx].M(MinDX0Idx) +
							MinDBaryX[1] * SoftBodyParticles[BVHMeshIdx].M(MinDX1Idx) +
							MinDBaryY[0] * SoftBodyParticles[EdgeCenterMeshIdx].M(Y0Idx) +
							MinDBaryY[1] * SoftBodyParticles[EdgeCenterMeshIdx].M(Y1Idx);
						PositionTargetStiffness.Add(SpringStiffnessMultiplier * WeightedMass);
					}
				}
				if (PositionTargetIndices.Num())
				{
					DeformableCrossAssetConstraints->AddDynamicRepulsionConstraint(
						BVHMeshIdx, EdgeCenterMeshIdx,
						PositionTargetIndices,
						PositionTargetWeights,
						PositionTargetSecondIndices,
						PositionTargetSecondWeights,
						PositionTargetStiffness,
						RepulsionRadius);
				}
			}
		}
	}

	void FCrossAssetDynamicSpringConstraintCreator::InitializeGSTransientColor()
	{
		DeformableCrossAssetConstraints->InitializeGSTransientColor();
	}

	void FCrossAssetDynamicSpringConstraintCreator::HandleParticleConservativeBounds(
		const TArray<FSolverParticlesRange>& SoftBodyParticles,
		TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
		TArray<TArrayView<bool>>& IsParticleInContact,
		FSolverReal ParticleConservativeBoundRatio)
	{
		for (int32 ParticleMeshIdx = 0; ParticleMeshIdx < SoftBodyParticles.Num(); ++ParticleMeshIdx)
		{
			for (int32 ParticleIdx = 0; ParticleIdx < SoftBodyParticles[ParticleMeshIdx].Size(); ++ParticleIdx)
			{
				if (ParticleConservativeBounds[ParticleMeshIdx][ParticleIdx] < DetectRadius)
				{
					IsParticleInContact[ParticleMeshIdx][ParticleIdx] = true;
					ParticleConservativeBounds[ParticleMeshIdx][ParticleIdx] *= ParticleConservativeBoundRatio;
				}
			}
		}
	}
}// End namespace Chaos::Softs
