// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ContainersFwd.h"
#include "Templates/SharedPointer.h"
#include "Chaos/PBDSoftsEvolutionFwd.h"
#include "Chaos/XPBDWeakConstraints.h"
#include "ChaosUnifiedDeformableSolver/XPBDRepulsionSpringConstraints.h"
#include "Chaos/CollectionPropertyFacade.h"
#include "ChaosUnifiedDeformableSolver/ChaosDeformableConstraintsBase.h"
#include "ChaosUnifiedDeformableSolver/ChaosDeformableSoftBodyConstraints.h"
#include "ChaosUnifiedDeformableSolver/DeformableEvolution.h"
#include "ChaosUnifiedDeformableSolver/GaussSeidelRepulsionSpringConstraints.h"

struct FManagedArrayCollection;

namespace Chaos::Softs { class FCrossAssetDynamicSpringConstraintCreator; }

namespace Chaos
{
	class FDeformableCrossAssetConstraints: public FDeformableConstraintsBase
	{
	public:
		FDeformableCrossAssetConstraints();

		inline static Softs::EDeformableType Type = Softs::EDeformableType::CrossAsset;

		/** Spring set property enabling sliding (anisotropic) springs in the Gauss-Seidel solve, keyed like the cloth spring properties plus the "_SetName" suffix. */
		inline static const FString IsAnisotropicPropertyName = TEXT("IsAnisotropic");

		// ---- Solver interface ----
		void Initialize(Softs::FDeformableEvolution* InEvolution,
			TConstArrayView<TArray<TSharedRef<const FManagedArrayCollection>>> PerAssetDeformableCollections,
			const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
			TConstArrayView<TMap<FGuid, TArray<int32>>> PerAssetGuidToLODSoftBodyIdMaps,
			const TMap<int32, TSharedPtr<FDeformableSoftBodyConstraints>>& InDeformableConstraints);

		virtual Softs::EDeformableType GetDeformableType() const override { return Type; };
		bool UsesGSRules() const { return bUseGSRules; }
		// ---- End of Solver interface ----

		// ---- Deformable interface ----
		void AddRules(TConstArrayView<TArray<TSharedRef<const FManagedArrayCollection>>> PerAssetDeformableCollections,
			const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
			TConstArrayView<TMap<FGuid, TArray<int32>>> PerAssetGuidToLODSoftBodyIdMaps);

		void Update(
			const Softs::FCollectionPropertyConstFacade& ConfigProperties,
			const TMap<FString, TConstArrayView<FRealSingle>>& WeightMaps,
			const TMap<FString, const TSet<int32>*>& VertexSets,
			const TMap<FString, const TSet<int32>*>& FaceSets,
			const TMap<FString, TConstArrayView<int32>>& FaceIntMaps,
			FSolverReal MeshScale,
			FSolverReal MaxDistancesScale = (FSolverReal)1.,
			const FRotation3& LocalSpaceRotation = FRotation3::Identity,
			const FRotation3& ReferenceSpaceRotation = FRotation3::Identity) {};

		// ---- End of Deformable interface ----

		void AddDynamicRepulsionConstraint(
			int32 SourceSoftBodyId,
			int32 TargetSoftBodyId,
			const TArray<TArray<int32>>& SpringIndices,
			const TArray<TArray<FSolverReal>>& SpringWeights,
			const TArray<TArray<int32>>& SpringSecondIndices,
			const TArray<TArray<FSolverReal>>& SpringSecondWeights,
			const TArray<FSolverReal>& SpringStiffness,
			FSolverReal DetectRadius);

		void AddDynamicRepulsionConstraint(
			int32 SourceSoftBodyId,
			int32 TargetSoftBodyId,
			TConstArrayView<Softs::FPointTriangleRepulsionContact> Contacts,
			FSolverReal RepulsionRadius);

		void InitializeGSTransientColor();

		// GSMain::Init wipes transient topology; lambdas + tracking survive. Re-seed topology
		// and coloring here after Init, before PBD iterations run.
		void ReAddDynamicTransientConstraints();

		// Drops the contacts and forces a re-detection on LOD switch; the static same-LOD springs need no rebuild
		void DropDynamicConstraints();

		// ---- Debug functions ----
#if CHAOS_DEBUG_DRAW
		/** ResolveVertexSet: lambda (soft body id) -> resolved TSet pointer for Params.Filter.VertexSet, or nullptr. */
		void DebugDraw(EDeformableDebugDraw DebugDrawType, const Chaos::FDebugDrawHandle& Handle, const FUnifiedDeformableDebugDrawParams& Params,
			TFunctionRef<const TSet<int32>*(int32)> ResolveVertexSet) const;
#endif
		const TArray<TSharedRef<Softs::FXPBDWeightedSpringConstraints>>& GetWeakConstraints() const { return WeakConstraints; }
		// ---- End of debug functions ----

	private:
		friend class Softs::FCrossAssetDynamicSpringConstraintCreator;

		void ClearDynamicConstraintRules();
		bool HasGSMainConstraints(int32 SourceSoftBodyId, int32 TargetSoftBodyId) const;
		void AddGSDynamicRepulsionConstraint(int32 SourceSoftBodyId, int32 TargetSoftBodyId, const TSharedRef<Softs::FGaussSeidelRepulsionSpringConstraints>& GSDynamicRepulsionWeakConstraint);
		void AddPostInitialGuessCrossAssetInitRule(Softs::FDeformableEvolution::CrossAssetInitFunc&& Rule);
		void AddPerIterationPBDCrossAssetDynamicConstraintRule(int32 SourceSoftBodyId, int32 TargetSoftBodyId, Softs::FDeformableEvolution::PBDCrossAssetConstraintRuleFunc&& Rule);

		void CreateWeakConstraints(
			TConstArrayView<TSharedRef<const FManagedArrayCollection>> DeformableCollections,
			const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
			const TMap<FGuid, TArray<int32>>& AssetGuidToLODSoftBodyIdMap);

		/** Create the static springs of one collection's embedded spring sets (deformable and outfit layouts) at the given LOD. */
		void CreateWeakConstraintsFromSprings(
			const TSharedRef<const FManagedArrayCollection>& SpringCollection,
			int32 LOD,
			const TMap<FGuid, TArray<int32>>& AssetGuidToLODSoftBodyIdMap);

		virtual void CreatePBDRules() override;
		virtual void CreateGSRules(const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties) override;

		TMap<int32, TSharedPtr<FDeformableSoftBodyConstraints>> DeformableConstraints;

		TArray<TSharedRef<Softs::FXPBDWeightedSpringConstraints>> WeakConstraints; // static spring constraints
		TArray<TPair<int32, int32>> WeakConstraintsSoftBodyIds;
		TArray<TSharedRef<Softs::FGaussSeidelCrossAssetSpringConstraints>> GSWeakConstraints;
		TArray<TSharedRef<Softs::FXPBDWeightedRepulsionSpringConstraints>> DynamicRepulsionWeakConstraints; // collision constraints
		TArray<TPair<int32, int32>> DynamicRepulsionWeakConstraintsSoftBodyIds;
		TArray<TSharedRef<Softs::FGaussSeidelRepulsionSpringConstraints>> GSDynamicRepulsionWeakConstraints; // collision constraints
		TArray<TPair<int32, int32>> GSDynamicRepulsionWeakConstraintsSoftBodyIds;
		// Cleared collision constraints per (source, target) soft body pair, refilled at the next detection to reuse their allocations
		TMap<TPair<int32, int32>, TSharedPtr<Softs::FGaussSeidelRepulsionSpringConstraints>> GSDynamicRepulsionWeakConstraintsPool;
		bool bUseGSRules = false;
	};
} // namespace Chaos
