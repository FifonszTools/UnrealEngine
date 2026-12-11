// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "ChaosUnifiedDeformableSolver/ChaosDeformableCrossAssetConstraints.h"
#include "Chaos/HierarchicalSpatialHash.h"
#include "Chaos/TriangleMesh.h"

namespace Chaos
{
	class FDeformableCrossAssetConstraints;
}

namespace Chaos::Softs
{
	class FCrossAssetDynamicSpringConstraintCreator
	{
	public:
		FCrossAssetDynamicSpringConstraintCreator();

		virtual ~FCrossAssetDynamicSpringConstraintCreator() = default;

		void Initialize(FDeformableEvolution* InEvolution,
			const TSharedRef<const FManagedArrayCollection>& InManagedArrayCollection,
			const TArray<const ::Chaos::FTriangleMesh*>& InTriangleMeshes,
			const TArray<int32>& NumParticles,
			TSharedRef<FDeformableCrossAssetConstraints> InDeformableCrossAssetConstraints);

		// Arrays are indexed by soft body id (one per LOD per deformable); nullptr entries mark zero-particle LODs.
		void SetTriangleMesh(const TArray<const ::Chaos::FTriangleMesh*>& InTriangleMeshes, const TArray<int32>& NumParticles);

		void AddOffsetGeometricContactCollisionDetectionInitRule();

		//void CollisionDetectionSpatialHash(const TArray<FSolverParticlesRange>& SoftBodyParticles);
		//void PointTriangleConstraintInitOffsetGeometricContact(const TArray<FSolverParticlesRange>& SoftBodyParticles);
		//void EdgeEdgeConstraintInitOffsetGeometricContact(const TArray<FSolverParticlesRange>& SoftBodyParticles);
		bool PointTriangleCollisionDetectionSpatialHashOffsetGeometricContact(
			const TArray<FSolverParticlesRange>& SoftBodyParticles,
			TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
			FSolverReal ParticleConservativeBoundRatio);
		void EdgeEdgeCollisionDetectionSpatialHashOffsetGeometricContact(
			const TArray<FSolverParticlesRange>& SoftBodyParticles,
			TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
			FSolverReal ParticleConservativeBoundRatio);

	UE_CHAOS_DECLARE_INDEXLESS_PROPERTYCOLLECTION_NAME(UseAssetCollisions, bool);
	UE_CHAOS_DECLARE_INDEXLESS_PROPERTYCOLLECTION_NAME(AssetCollisionStiffness, float);
	UE_CHAOS_DECLARE_INDEXLESS_PROPERTYCOLLECTION_NAME(AssetCollisionSearchRadius, float);
	UE_CHAOS_DECLARE_INDEXLESS_PROPERTYCOLLECTION_NAME(AssetCollisionRepulsionRadius, float);

	private:
		// Helper functions
		static bool ValidateParticles(const TArray<Softs::FSolverParticlesRange>& SoftBodyParticles);
		static void InitializeBounds(TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds);
		void BroadPhaseAABBTest(const TArray<FSolverAABB3>& InSoftBodyBounds);
		// Only active soft bodies with collision meshes participate; inactive LODs have frozen particles and stale bounds.
		bool IsCollidable(int32 SoftBodyId) const;
		void InitializeGSTransientColor();
		void HandleParticleConservativeBounds(
			const TArray<FSolverParticlesRange>& SoftBodyParticles,
			TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds,
			TArray<TArrayView<bool>>& IsParticleInContact,
			FSolverReal ParticleConservativeBoundRatio);

		FDeformableEvolution* Evolution;
		TArray<const ::Chaos::FTriangleMesh*> TriangleMeshes; // Soft body triangle (boundary if volumetric) meshes for collision
		TArray<FTriangleMesh::TSpatialHashType<FSolverReal>> TriangleSpatialHashes; // Per soft body, built from P at each detection
		TArray<FSolverVec3> HashPositions; // Scratch for building a hash, kept to avoid reallocating every detection
		TSharedRef<FDeformableCrossAssetConstraints> DeformableCrossAssetConstraints;
		TArray<TArray<int32>> SoftBodyContactMap; // Records soft bodies that are in contact with each soft body
		static const bool bUseZeroRestLengthSpring = true; //Push-out type collision springs should be zero rest length
		FSolverReal SpringStiffnessMultiplier = (FSolverReal)0.f;
		FSolverReal DetectRadius = (FSolverReal)0.f;
		FSolverReal RepulsionRadius = (FSolverReal)0.f;

		struct FClosestTriangle
		{
			int32 TriangleIndex;
			FSolverReal Distance;
			FSolverVec3 Bary;
		};
		TArray<FClosestTriangle> ClosestTriangles; // Per query particle, kept across detections to avoid reallocating
		TArray<FPointTriangleRepulsionContact> RepulsionContacts; // Per soft body pair, kept across detections to avoid reallocating
	};
}// End namespace Chaos::Softs
