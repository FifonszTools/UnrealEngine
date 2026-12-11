// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "ChaosUnifiedDeformableSolver/ChaosDeformableCrossAssetConstraints.h"

#if CHAOS_DEBUG_DRAW
#include "Chaos/ChaosDebugDrawInterface.h"
#include "Chaos/Deformable/DeformableDebugDraw.h"
#include "ChaosUnifiedDeformableSolver/ChaosDeformableDebugDraw.h"
#endif
#include "Chaos/CollectionEmbeddedSpringConstraintFacade.h"
#include "Chaos/SoftsSpring.h"
#include "Chaos/XPBDEmbeddedSpringConstraints.h"
#include "ChaosUnifiedDeformableSolver/GaussSeidelRepulsionSpringConstraints.h"

DEFINE_LOG_CATEGORY_STATIC(LogChaosDeformableCrossAsset, Log, All);

namespace Chaos {

namespace Private
{
	// Group of the constraint sets written before the springs adopted the embedded spring layout
	static const FName LegacyConstraintSetGroupName("DeformablePositionTargets");
}

FDeformableCrossAssetConstraints::FDeformableCrossAssetConstraints()
	: FDeformableConstraintsBase()
{
}

void FDeformableCrossAssetConstraints::Initialize(
	Softs::FDeformableEvolution* InEvolution,
	TConstArrayView<TArray<TSharedRef<const FManagedArrayCollection>>> PerAssetDeformableCollections,
	const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
	TConstArrayView<TMap<FGuid, TArray<int32>>> PerAssetGuidToLODSoftBodyIdMaps,
	const TMap<int32, TSharedPtr<FDeformableSoftBodyConstraints>>& InDeformableConstraints)
{
	Evolution = InEvolution;
	DeformableConstraints = InDeformableConstraints;
	bUseGSRules = GetUseGSRules(DeformableCollectionProperties);
	AddRules(PerAssetDeformableCollections, DeformableCollectionProperties, PerAssetGuidToLODSoftBodyIdMaps);
}

void FDeformableCrossAssetConstraints::AddRules(
	TConstArrayView<TArray<TSharedRef<const FManagedArrayCollection>>> PerAssetDeformableCollections,
	const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
	TConstArrayView<TMap<FGuid, TArray<int32>>> PerAssetGuidToLODSoftBodyIdMaps)
{
	// One initialization per solver by design; a second call would double-register rules
	ensure(WeakConstraintsSoftBodyIds.IsEmpty());
	// Each asset's authored constraint sets resolve against its own guid map: piece guids are only unique within one asset
	check(PerAssetDeformableCollections.Num() == PerAssetGuidToLODSoftBodyIdMaps.Num());
	for (int32 AssetIndex = 0; AssetIndex < PerAssetDeformableCollections.Num(); ++AssetIndex)
	{
		CreateWeakConstraints(PerAssetDeformableCollections[AssetIndex], DeformableCollectionProperties, PerAssetGuidToLODSoftBodyIdMaps[AssetIndex]);
	}

	// Commit rules to solver
	if (Evolution)
	{
		if (bUseGSRules)
		{
			CreateGSRules(DeformableCollectionProperties);
		}
		else
		{
			CreatePBDRules();
		}
	}
}

// LOD switch handling: drop the contacts (they reference the outgoing LOD) and re-detect; the static same-LOD springs need no rebuild
void FDeformableCrossAssetConstraints::DropDynamicConstraints()
{
	if (!Evolution)
	{
		return;
	}
	ClearDynamicConstraintRules();
	GSDynamicRepulsionWeakConstraintsPool.Empty();
	Evolution->RequireCollisionDetection();
}

void FDeformableCrossAssetConstraints::ClearDynamicConstraintRules()
{
	if (Evolution)
	{
		if (bUseGSRules)
		{
			TSet<int32> InvolvedSoftBodyIds;
			for (const TPair<int32, int32>& SoftBodyIds : GSDynamicRepulsionWeakConstraintsSoftBodyIds)
			{
				InvolvedSoftBodyIds.Add(SoftBodyIds.Key);
				InvolvedSoftBodyIds.Add(SoftBodyIds.Value);
			}
			for (int32 SoftBodyId : InvolvedSoftBodyIds)
			{
				TSharedPtr<FDeformableSoftBodyConstraints>* const DeformableConstraint = DeformableConstraints.Find(SoftBodyId);
				if (DeformableConstraint)
				{
					const TSharedPtr<Softs::FGaussSeidelMainConstraints> SoftBodyGSMainConstraint = (*DeformableConstraint)->GetGSMainConstraint();
					if (SoftBodyGSMainConstraint)
					{
						SoftBodyGSMainConstraint->ResetTransientConstraintsAndRules();
						// Re-seed the body's own transient contributors (e.g. sphere repulsion) so contact batches stay rule-aligned; callers recolor
						(*DeformableConstraint)->ReseedTransientConstraints();
					}
				}
			}
			for (int32 ConstraintIdx = 0; ConstraintIdx < GSDynamicRepulsionWeakConstraints.Num(); ++ConstraintIdx)
			{
				GSDynamicRepulsionWeakConstraintsPool.Add(GSDynamicRepulsionWeakConstraintsSoftBodyIds[ConstraintIdx], GSDynamicRepulsionWeakConstraints[ConstraintIdx]);
			}
			GSDynamicRepulsionWeakConstraints.Reset();
			GSDynamicRepulsionWeakConstraintsSoftBodyIds.Reset();
		}
		else
		{
			Evolution->ClearPerIterationPBDCrossAssetDynamicConstraintRules();
			DynamicRepulsionWeakConstraints.Empty();
			DynamicRepulsionWeakConstraintsSoftBodyIds.Empty();
		}
	}
}

void FDeformableCrossAssetConstraints::AddPostInitialGuessCrossAssetInitRule(Softs::FDeformableEvolution::CrossAssetInitFunc&& Rule)
{
	if (Evolution)
	{
		Evolution->AddPostInitialGuessCrossAssetInit(MoveTemp(Rule));
	}
}

void FDeformableCrossAssetConstraints::AddPerIterationPBDCrossAssetDynamicConstraintRule(int32 SourceSoftBodyId, int32 TargetSoftBodyId, Softs::FDeformableEvolution::PBDCrossAssetConstraintRuleFunc&& Rule)
{
	if (Evolution)
	{
		Evolution->AddPerIterationPBDCrossAssetDynamicConstraintRule(SourceSoftBodyId, TargetSoftBodyId, MoveTemp(Rule));
	}
}

void FDeformableCrossAssetConstraints::AddDynamicRepulsionConstraint(
	int32 SourceSoftBodyId,
	int32 TargetSoftBodyId,
	const TArray<TArray<int32>>& SpringIndices,
	const TArray<TArray<FSolverReal>>& SpringWeights,
	const TArray<TArray<int32>>& SpringSecondIndices,
	const TArray<TArray<FSolverReal>>& SpringSecondWeights,
	const TArray<FSolverReal>& SpringStiffness,
	FSolverReal DetectRadius)
{
	using namespace Softs;
	TArray<FSolverReal> RepulsionRadius;
	RepulsionRadius.Init(DetectRadius, SpringIndices.Num());

	if (bUseGSRules)
	{
		if (HasGSMainConstraints(SourceSoftBodyId, TargetSoftBodyId))
		{
			AddGSDynamicRepulsionConstraint(SourceSoftBodyId, TargetSoftBodyId, MakeShared<Softs::FGaussSeidelRepulsionSpringConstraints>(
				Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId),
				Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId),
				SpringIndices, SpringWeights, SpringStiffness, SpringSecondIndices,
				SpringSecondWeights, RepulsionRadius));
		}
	}
	else
	{
		TSharedRef<Softs::FXPBDWeightedRepulsionSpringConstraints> DynamicRepulsionWeakConstraint = MakeShared<Softs::FXPBDWeightedRepulsionSpringConstraints>(
			Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId),
			Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId),
			SpringIndices, SpringWeights, SpringStiffness, SpringSecondIndices,
			SpringSecondWeights, RepulsionRadius);
		DynamicRepulsionWeakConstraints.Add(DynamicRepulsionWeakConstraint);
		DynamicRepulsionWeakConstraintsSoftBodyIds.Add(TPair<int32, int32>(SourceSoftBodyId, TargetSoftBodyId));
		AddPerIterationPBDCrossAssetDynamicConstraintRule(SourceSoftBodyId, TargetSoftBodyId,
			[DynamicRepulsionWeakConstraint](Softs::FSolverParticlesRange& Particles, Softs::FSolverParticlesRange& SecondParticles, const Softs::FSolverReal Dt)
			{
				DynamicRepulsionWeakConstraint->ApplyInParallel(Particles, SecondParticles, Dt);
			});
	}
}

void FDeformableCrossAssetConstraints::AddDynamicRepulsionConstraint(
	int32 SourceSoftBodyId,
	int32 TargetSoftBodyId,
	TConstArrayView<Softs::FPointTriangleRepulsionContact> Contacts,
	FSolverReal RepulsionRadius)
{
	using namespace Softs;
	if (bUseGSRules)
	{
		if (HasGSMainConstraints(SourceSoftBodyId, TargetSoftBodyId))
		{
			const FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId);
			const FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId);
			TSharedPtr<FGaussSeidelRepulsionSpringConstraints> GSDynamicRepulsionWeakConstraint;
			if (GSDynamicRepulsionWeakConstraintsPool.RemoveAndCopyValue(TPair<int32, int32>(SourceSoftBodyId, TargetSoftBodyId), GSDynamicRepulsionWeakConstraint))
			{
				GSDynamicRepulsionWeakConstraint->SetContacts(SourceParticles, TargetParticles, Contacts, RepulsionRadius);
			}
			else
			{
				GSDynamicRepulsionWeakConstraint = MakeShared<FGaussSeidelRepulsionSpringConstraints>(SourceParticles, TargetParticles, Contacts, RepulsionRadius);
			}
			AddGSDynamicRepulsionConstraint(SourceSoftBodyId, TargetSoftBodyId, GSDynamicRepulsionWeakConstraint.ToSharedRef());
		}
		return;
	}

	TArray<TArray<int32>> SpringIndices, SpringSecondIndices;
	TArray<TArray<FSolverReal>> SpringWeights, SpringSecondWeights;
	TArray<FSolverReal> SpringStiffness;
	SpringIndices.Reserve(Contacts.Num());
	SpringSecondIndices.Reserve(Contacts.Num());
	SpringWeights.Reserve(Contacts.Num());
	SpringSecondWeights.Reserve(Contacts.Num());
	SpringStiffness.Reserve(Contacts.Num());
	for (const FPointTriangleRepulsionContact& Contact : Contacts)
	{
		SpringIndices.Add({ Contact.TriangleIndices[0], Contact.TriangleIndices[1], Contact.TriangleIndices[2] });
		SpringSecondIndices.Add({ Contact.ParticleIndex });
		SpringWeights.Add({ Contact.Bary[0], Contact.Bary[1], Contact.Bary[2] });
		SpringSecondWeights.Add({ (FSolverReal)1. });
		SpringStiffness.Add(Contact.Stiffness);
	}
	AddDynamicRepulsionConstraint(SourceSoftBodyId, TargetSoftBodyId, SpringIndices, SpringWeights, SpringSecondIndices, SpringSecondWeights, SpringStiffness, RepulsionRadius);
}

bool FDeformableCrossAssetConstraints::HasGSMainConstraints(int32 SourceSoftBodyId, int32 TargetSoftBodyId) const
{
	const TSharedPtr<FDeformableSoftBodyConstraints>* const SourceDeformableConstraint = DeformableConstraints.Find(SourceSoftBodyId);
	const TSharedPtr<FDeformableSoftBodyConstraints>* const TargetDeformableConstraint = DeformableConstraints.Find(TargetSoftBodyId);
	return SourceDeformableConstraint && TargetDeformableConstraint
		&& (*SourceDeformableConstraint)->GetGSMainConstraint() && (*TargetDeformableConstraint)->GetGSMainConstraint();
}

void FDeformableCrossAssetConstraints::AddGSDynamicRepulsionConstraint(int32 SourceSoftBodyId, int32 TargetSoftBodyId, const TSharedRef<Softs::FGaussSeidelRepulsionSpringConstraints>& GSDynamicRepulsionWeakConstraint)
{
	using namespace Softs;
	const TSharedPtr<FGaussSeidelMainConstraints> SourceGSMainConstraint = DeformableConstraints.FindChecked(SourceSoftBodyId)->GetGSMainConstraint();
	const TSharedPtr<FGaussSeidelMainConstraints> TargetGSMainConstraint = DeformableConstraints.FindChecked(TargetSoftBodyId)->GetGSMainConstraint();
	GSDynamicRepulsionWeakConstraints.Add(GSDynamicRepulsionWeakConstraint);
	GSDynamicRepulsionWeakConstraintsSoftBodyIds.Add(TPair<int32, int32>(SourceSoftBodyId, TargetSoftBodyId));

	const int32 SourceDynamicIndex = SourceGSMainConstraint->AddTransientConstraintResidualAndHessianRange(1);
	SourceGSMainConstraint->TransientConstraintResidualAndHessian()[SourceDynamicIndex] = [GSDynamicRepulsionWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](const FSolverParticlesRange& Particles, const int32 ConstraintIndex, const int32 ConstraintIndexLocal, const FSolverReal Dt, TVec3<FSolverReal>& ParticleResidual, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
		{
			GSDynamicRepulsionWeakConstraint->AddSourceWCResidual(Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId), Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId), ConstraintIndex, ConstraintIndexLocal, Dt, ParticleResidual);
		};

	const int32 SourcePerNodeIndex = SourceGSMainConstraint->AddTransientPerNodeHessianRange(1);
	SourceGSMainConstraint->TransientPerNodeHessian()[SourcePerNodeIndex] = [GSDynamicRepulsionWeakConstraint](const int32 p, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
		{
			GSDynamicRepulsionWeakConstraint->AddSourceWCHessian(p, Dt, ParticleHessian);
		};

	const int32 TargetDynamicIndex = TargetGSMainConstraint->AddTransientConstraintResidualAndHessianRange(1);
	TargetGSMainConstraint->TransientConstraintResidualAndHessian()[TargetDynamicIndex] = [GSDynamicRepulsionWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](const FSolverParticlesRange& Particles, const int32 ConstraintIndex, const int32 ConstraintIndexLocal, const FSolverReal Dt, TVec3<FSolverReal>& ParticleResidual, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
		{
			GSDynamicRepulsionWeakConstraint->AddTargetWCResidual(Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId), Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId), ConstraintIndex, ConstraintIndexLocal, Dt, ParticleResidual);
		};

	const int32 TargetPerNodeIndex = TargetGSMainConstraint->AddTransientPerNodeHessianRange(1);
	TargetGSMainConstraint->TransientPerNodeHessian()[TargetPerNodeIndex] = [GSDynamicRepulsionWeakConstraint](const int32 p, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
		{
			GSDynamicRepulsionWeakConstraint->AddTargetWCHessian(p, Dt, ParticleHessian);
		};
	// Init GS transient constraint
	// Note: all static constraints for repulsion springs are considered transient
	const TArray<TArray<int32>>* SourceStaticIncidentElements = nullptr;
	const TArray<TArray<int32>>* SourceStaticIncidentElementsLocal = nullptr;
	const TArray<TArray<int32>>& SourceStaticConstraints = GSDynamicRepulsionWeakConstraint->GetSourceStaticConstraintArrays(SourceStaticIncidentElements, SourceStaticIncidentElementsLocal);
	SourceGSMainConstraint->AddTransientConstraints(SourceStaticConstraints, *SourceStaticIncidentElements, *SourceStaticIncidentElementsLocal);
	const TArray<TArray<int32>>* TargetStaticIncidentElements = nullptr;
	const TArray<TArray<int32>>* TargetStaticIncidentElementsLocal = nullptr;
	const TArray<TArray<int32>>& TargetStaticConstraints = GSDynamicRepulsionWeakConstraint->GetTargetStaticConstraintArrays(TargetStaticIncidentElements, TargetStaticIncidentElementsLocal);
	TargetGSMainConstraint->AddTransientConstraints(TargetStaticConstraints, *TargetStaticIncidentElements, *TargetStaticIncidentElementsLocal);
}

void FDeformableCrossAssetConstraints::InitializeGSTransientColor()
{
	if (bUseGSRules)
	{
		for (const TPair<int32, TSharedPtr<FDeformableSoftBodyConstraints>>& DeformableConstraintPair : DeformableConstraints)
		{
			if (TSharedPtr<FDeformableSoftBodyConstraints> DeformableConstraint = DeformableConstraintPair.Value)
			{
				if (TSharedPtr<Softs::FGaussSeidelMainConstraints> SoftBodyGSMainConstraint = DeformableConstraint->GetGSMainConstraint())
				{
					SoftBodyGSMainConstraint->InitTransientColor(Evolution->GetSoftBodyParticlesRange(DeformableConstraintPair.Key));
				}
			}
		}
	}
}

// GSMain::Init wipes transient topology; re-seed it so topology offsets line up with the
// surviving residual/hessian lambdas before PBD iterations run.
void FDeformableCrossAssetConstraints::ReAddDynamicTransientConstraints()
{
	using namespace Softs;
	if (!bUseGSRules || !Evolution)
	{
		return;
	}

	check(GSDynamicRepulsionWeakConstraints.Num() == GSDynamicRepulsionWeakConstraintsSoftBodyIds.Num());

	// Iterate in the same order as the pre-initial-guess AddDynamicRepulsionConstraint calls.
	TSet<int32> InvolvedSoftBodyIds;
	for (int32 ConstraintIdx = 0; ConstraintIdx < GSDynamicRepulsionWeakConstraints.Num(); ++ConstraintIdx)
	{
		const TSharedRef<FGaussSeidelRepulsionSpringConstraints>& GSDynamicRepulsionWeakConstraint = GSDynamicRepulsionWeakConstraints[ConstraintIdx];
		const TPair<int32, int32>& SoftBodyIds = GSDynamicRepulsionWeakConstraintsSoftBodyIds[ConstraintIdx];
		const int32 SourceSoftBodyId = SoftBodyIds.Key;
		const int32 TargetSoftBodyId = SoftBodyIds.Value;

		TSharedPtr<FDeformableSoftBodyConstraints>* const SourceDeformableConstraint = DeformableConstraints.Find(SourceSoftBodyId);
		TSharedPtr<FDeformableSoftBodyConstraints>* const TargetDeformableConstraint = DeformableConstraints.Find(TargetSoftBodyId);
		if (!SourceDeformableConstraint || !TargetDeformableConstraint)
		{
			continue;
		}
		const TSharedPtr<FGaussSeidelMainConstraints> SourceGSMainConstraint = (*SourceDeformableConstraint)->GetGSMainConstraint();
		const TSharedPtr<FGaussSeidelMainConstraints> TargetGSMainConstraint = (*TargetDeformableConstraint)->GetGSMainConstraint();
		if (!SourceGSMainConstraint || !TargetGSMainConstraint)
		{
			continue;
		}

		const TArray<TArray<int32>>* SourceStaticIncidentElements = nullptr;
		const TArray<TArray<int32>>* SourceStaticIncidentElementsLocal = nullptr;
		const TArray<TArray<int32>>& SourceStaticConstraints = GSDynamicRepulsionWeakConstraint->GetSourceStaticConstraintArrays(SourceStaticIncidentElements, SourceStaticIncidentElementsLocal);
		SourceGSMainConstraint->AddTransientConstraints(SourceStaticConstraints, *SourceStaticIncidentElements, *SourceStaticIncidentElementsLocal);

		const TArray<TArray<int32>>* TargetStaticIncidentElements = nullptr;
		const TArray<TArray<int32>>* TargetStaticIncidentElementsLocal = nullptr;
		const TArray<TArray<int32>>& TargetStaticConstraints = GSDynamicRepulsionWeakConstraint->GetTargetStaticConstraintArrays(TargetStaticIncidentElements, TargetStaticIncidentElementsLocal);
		TargetGSMainConstraint->AddTransientConstraints(TargetStaticConstraints, *TargetStaticIncidentElements, *TargetStaticIncidentElementsLocal);

		InvolvedSoftBodyIds.Add(SourceSoftBodyId);
		InvolvedSoftBodyIds.Add(TargetSoftBodyId);
	}

	for (const int32 SoftBodyId : InvolvedSoftBodyIds)
	{
		if (TSharedPtr<FDeformableSoftBodyConstraints>* const DeformableConstraint = DeformableConstraints.Find(SoftBodyId))
		{
			if (const TSharedPtr<Softs::FGaussSeidelMainConstraints> SoftBodyGSMainConstraint = (*DeformableConstraint)->GetGSMainConstraint())
			{
				SoftBodyGSMainConstraint->InitTransientColor(Evolution->GetSoftBodyParticlesRange(SoftBodyId));
			}
		}
	}
}

void FDeformableCrossAssetConstraints::CreateWeakConstraints(
	TConstArrayView<TSharedRef<const FManagedArrayCollection>> DeformableCollections,
	const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties,
	const TMap<FGuid, TArray<int32>>& AssetGuidToLODSoftBodyIdMap)
{
	// A spring set's LOD is the index of the per-LOD collection holding it
	for (int32 LOD = 0; LOD < DeformableCollections.Num(); ++LOD)
	{
		CreateWeakConstraintsFromSprings(DeformableCollections[LOD], LOD, AssetGuidToLODSoftBodyIdMap);
	}
}

void FDeformableCrossAssetConstraints::CreateWeakConstraintsFromSprings(
	const TSharedRef<const FManagedArrayCollection>& SpringCollection,
	int32 LOD,
	const TMap<FGuid, TArray<int32>>& AssetGuidToLODSoftBodyIdMap)
{
	using namespace Softs;

	UE_CLOGF(SpringCollection->HasGroup(Private::LegacyConstraintSetGroupName), LogChaosDeformableCrossAsset, Warning,
		"Deformable cross asset springs use the legacy layout and are ignored, re-evaluate the asset's Dataflow to rebuild them.");

	const FEmbeddedSpringCrossCollectionFacade Springs(*SpringCollection, NAME_None);
	if (!Springs.IsValid())
	{
		return;
	}
	const FCollectionPropertyConstFacade SpringProperties(SpringCollection.ToSharedPtr());

	for (int32 SetIndex = 0; SetIndex < Springs.GetNumSpringConstraints(); ++SetIndex)
	{
		const FEmbeddedSpringCrossCollectionConstraintFacade SpringSet = Springs.GetSpringConstraintConst(SetIndex);
		const FString& SetName = SpringSet.GetConstraintName();
		const bool bIsVertexSet = FEmbeddedSpringBaseFacade::IsConstraintSetOfType(SetName, FXPBDVertexConstraints::ConstraintNameBase);
		const bool bIsVertexFaceSet = !bIsVertexSet && FEmbeddedSpringBaseFacade::IsConstraintSetOfType(SetName, FXPBDVertexFaceConstraints::ConstraintNameBase);
		if (!bIsVertexSet && !bIsVertexFaceSet)
		{
			// Repulsion sets (outfit one-sided repulsion) and unknown types aren't supported by the deformable solver yet
			UE_LOGF(LogChaosDeformableCrossAsset, Warning, "Cross asset spring set [%ls] (LOD %d) is skipped: only vertex and vertex-face spring sets are supported by the deformable solver.", *SetName, LOD);
			continue;
		}

		const TArray<int32>* const SourceSoftBodyIdPtr = AssetGuidToLODSoftBodyIdMap.Find(SpringSet.GetSourceCollectionGuid());
		const TArray<int32>* const TargetSoftBodyIdPtr = AssetGuidToLODSoftBodyIdMap.Find(SpringSet.GetTargetCollectionGuid());
		// Same-LOD pairs only (authoring-enforced): both sides activate together, so LOD switches never rebuild springs
		// Empty (zero-particle) LODs store INDEX_NONE as their soft body id; skip spring sets that reference one.
		if (!SourceSoftBodyIdPtr || !TargetSoftBodyIdPtr || !SourceSoftBodyIdPtr->IsValidIndex(LOD) || !TargetSoftBodyIdPtr->IsValidIndex(LOD)
			|| (*SourceSoftBodyIdPtr)[LOD] == INDEX_NONE || (*TargetSoftBodyIdPtr)[LOD] == INDEX_NONE)
		{
			continue;
		}
		const int32 SourceId = (*SourceSoftBodyIdPtr)[LOD];
		const int32 TargetId = (*TargetSoftBodyIdPtr)[LOD];
		const FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SourceId);
		const FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(TargetId);

		// Cloth spring convention: a (Low, High) property per set, keyed like the cloth spring properties plus the set name suffix, scaled per spring by its weight map
		const FString& ConstraintNameBase = bIsVertexSet ? FXPBDVertexConstraints::ConstraintNameBase : FXPBDVertexFaceConstraints::ConstraintNameBase;
		const FString& ExtensionStiffnessName = bIsVertexSet ? FXPBDVertexConstraints::ExtensionStiffnessPropertyName : FXPBDVertexFaceConstraints::ExtensionStiffnessPropertyName;
		const FString SetNameSuffix = FEmbeddedSpringBaseFacade::GetConstraintSetNameSuffix(SetName, ConstraintNameBase);
		const FVector2f ExtensionStiffness = SpringProperties.GetWeightedFloatValue(FName(ExtensionStiffnessName + SetNameSuffix));
		const TConstArrayView<float> SpringStiffnessScales = SpringSet.GetExtensionStiffnessScaleConst();
		const bool bIsAnisotropic = SpringProperties.GetValue<bool>(FName(IsAnisotropicPropertyName + SetNameSuffix), false);
		const TConstArrayView<TArray<int32>> SourceIndices = SpringSet.GetSourceIndexConst();
		const TConstArrayView<TArray<float>> SourceWeights = SpringSet.GetSourceWeightsConst();
		const TConstArrayView<TArray<int32>> TargetIndices = SpringSet.GetTargetIndexConst();
		const TConstArrayView<TArray<float>> TargetWeights = SpringSet.GetTargetWeightsConst();
		const TConstArrayView<float> SpringLengths = SpringSet.GetSpringLengthConst();
		const int32 NumSprings = SpringSet.GetNumSprings();

		TArray<Spring::FWeightedSpringRow> Rows;
		Rows.Reserve(NumSprings);
		for (int32 SpringIdx = 0; SpringIdx < NumSprings; ++SpringIdx)
		{
			Spring::FWeightedSpringRow& Row = Rows.AddDefaulted_GetRef();
			Row.Indices = SourceIndices[SpringIdx];
			Row.Weights = TArray<FSolverReal>(SourceWeights[SpringIdx]);
			Row.SecondIndices = TargetIndices[SpringIdx];
			Row.SecondWeights = TArray<FSolverReal>(TargetWeights[SpringIdx]);
			Row.RestLength = SpringLengths.IsValidIndex(SpringIdx) ? (FSolverReal)SpringLengths[SpringIdx] : (FSolverReal)0.;
			// Absolute stiffness like the cloth XPBD springs, not scaled by mass
			const float Scale = SpringStiffnessScales.IsValidIndex(SpringIdx) ? SpringStiffnessScales[SpringIdx] : 1.f;
			Row.Stiffness = (FSolverReal)FMath::Lerp(ExtensionStiffness[0], ExtensionStiffness[1], Scale);
		}
		if (Rows.IsEmpty())
		{
			continue;
		}

		if (bUseGSRules)
		{
			if (DeformableConstraints.Contains(SourceId) && DeformableConstraints.Contains(TargetId))
			{
				TArray<bool> IsAnisotropic;
				IsAnisotropic.Init(bIsAnisotropic, Rows.Num());
				GSWeakConstraints.Add(MakeShared<FGaussSeidelCrossAssetSpringConstraints>(SourceParticles, TargetParticles, Rows, IsAnisotropic));
				WeakConstraintsSoftBodyIds.Add(TPair<int32, int32>(SourceId, TargetId));
			}
		}
		else
		{
			// The XPBD weighted springs only support zero rest lengths
			const bool bHasRestLengths = Rows.ContainsByPredicate([](const Spring::FWeightedSpringRow& Row) { return Row.RestLength != (FSolverReal)0.; });
			UE_CLOGF(bHasRestLengths || bIsAnisotropic, LogChaosDeformableCrossAsset, Warning,
				"Cross asset spring set [%ls] (LOD %d): the XPBD solver ignores its %ls, the springs pull to zero length. Enable \"Use Gauss Seidel Solver\" on the solver config to simulate them.",
				*SetName, LOD, bHasRestLengths && bIsAnisotropic ? TEXT("rest lengths and sliding") : bHasRestLengths ? TEXT("rest lengths") : TEXT("sliding"));
			TArray<TArray<int32>> Indices, SecondIndices;
			TArray<TArray<FSolverReal>> Weights, SecondWeights;
			TArray<FSolverReal> Stiffness;
			Indices.Reserve(Rows.Num());
			Weights.Reserve(Rows.Num());
			SecondIndices.Reserve(Rows.Num());
			SecondWeights.Reserve(Rows.Num());
			Stiffness.Reserve(Rows.Num());
			for (Spring::FWeightedSpringRow& Row : Rows)  // The rows aren't used after this
			{
				Indices.Add(MoveTemp(Row.Indices));
				Weights.Add(MoveTemp(Row.Weights));
				SecondIndices.Add(MoveTemp(Row.SecondIndices));
				SecondWeights.Add(MoveTemp(Row.SecondWeights));
				Stiffness.Add(Row.Stiffness);
			}
			WeakConstraints.Add(MakeShared<FXPBDWeightedSpringConstraints>(SourceParticles, TargetParticles, Indices, Weights, Stiffness, SecondIndices, SecondWeights));
			WeakConstraintsSoftBodyIds.Add(TPair<int32, int32>(SourceId, TargetId));
		}
	}
}

void FDeformableCrossAssetConstraints::CreatePBDRules()
{
	check(WeakConstraints.Num() == WeakConstraintsSoftBodyIds.Num());
	for (int32 WeakConstraintIdx = 0; WeakConstraintIdx < WeakConstraints.Num(); ++WeakConstraintIdx)
	{
		TSharedRef<Softs::FXPBDWeightedSpringConstraints> WeakConstraint = WeakConstraints[WeakConstraintIdx];
		const TPair<int32, int32> SoftBodyIds = WeakConstraintsSoftBodyIds[WeakConstraintIdx];
		const int32 SourceSoftBodyId = SoftBodyIds.Key;
		const int32 TargetSoftBodyId = SoftBodyIds.Value;
		Evolution->AddPerIterationPBDCrossAssetConstraintRule(SourceSoftBodyId, TargetSoftBodyId,
			[Constraint = WeakConstraint.Get()](Softs::FSolverParticlesRange& Particles, Softs::FSolverParticlesRange& SecondParticles, const Softs::FSolverReal Dt)
			{
				Constraint.ApplyInParallel(Particles, SecondParticles, Dt);
			});
	}
}

void FDeformableCrossAssetConstraints::CreateGSRules(const Softs::FCollectionPropertyConstFacade& DeformableCollectionProperties)
{
	using namespace Softs;
	if (!ensure(GSWeakConstraints.Num() == WeakConstraintsSoftBodyIds.Num()))
	{
		return;
	}

	// Static bucket springs for every same-LOD pair; the activity gates are belt-and-braces for legacy cross-LOD content
	for (int32 WeakConstraintIdx = 0; WeakConstraintIdx < GSWeakConstraints.Num(); ++WeakConstraintIdx)
	{
		TSharedRef<FGaussSeidelCrossAssetSpringConstraints> GSWeakConstraint = GSWeakConstraints[WeakConstraintIdx];
		const TPair<int32, int32> SoftBodyIds = WeakConstraintsSoftBodyIds[WeakConstraintIdx];
		const int32 SourceSoftBodyId = SoftBodyIds.Key;
		const int32 TargetSoftBodyId = SoftBodyIds.Value;
		TSharedPtr<FDeformableSoftBodyConstraints>* const SourceDeformableConstraint = DeformableConstraints.Find(SourceSoftBodyId);
		TSharedPtr<FDeformableSoftBodyConstraints>* const TargetDeformableConstraint = DeformableConstraints.Find(TargetSoftBodyId);
		if (!SourceDeformableConstraint || !TargetDeformableConstraint)
		{
			continue;
		}
		const TSharedPtr<FGaussSeidelMainConstraints> SourceGSMainConstraint = (*SourceDeformableConstraint)->GetGSMainConstraint();
		const TSharedPtr<FGaussSeidelMainConstraints> TargetGSMainConstraint = (*TargetDeformableConstraint)->GetGSMainConstraint();
		if (!SourceGSMainConstraint || !TargetGSMainConstraint)
		{
			continue;
		}
		// Init GSWeak and vis
		AddPostInitialGuessCrossAssetInitRule(
			[GSWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](const TArray<FSolverParticlesRange>& Particles, const FSolverReal Dt)
			{
				if (!Evolution->IsSoftBodyActive(SourceSoftBodyId) || !Evolution->IsSoftBodyActive(TargetSoftBodyId))
				{
					return;
				}
				GSWeakConstraint->Init(Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId), Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId));
			});

		// Spring Source
		const TArray<TArray<int32>>* SourceStaticIncidentElements = nullptr;
		const TArray<TArray<int32>>* SourceStaticIncidentElementsLocal = nullptr;
		const TArray<TArray<int32>>& SourceStaticConstraints = GSWeakConstraint->GetSourceStaticConstraintArrays(SourceStaticIncidentElements, SourceStaticIncidentElementsLocal);

		SourceGSMainConstraint->AddStaticConstraints(SourceStaticConstraints, *SourceStaticIncidentElements, *SourceStaticIncidentElementsLocal);
		const int32 SourceStaticIndex = SourceGSMainConstraint->AddStaticConstraintResidualAndHessianRange(1);
		SourceGSMainConstraint->StaticConstraintResidualAndHessian()[SourceStaticIndex] = [GSWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](
			const FSolverParticlesRange& Particles, const int32 ConstraintIndex, const int32 ConstraintIndexLocal,
			const FSolverReal Dt, TVec3<FSolverReal>& ParticleResidual, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
			{
				if (!Evolution->IsSoftBodyActive(SourceSoftBodyId) || !Evolution->IsSoftBodyActive(TargetSoftBodyId))
				{
					return;
				}
				GSWeakConstraint->AddSourceWCResidual(Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId), Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId), ConstraintIndex, ConstraintIndexLocal, Dt, ParticleResidual);
			};

		const int32 SourcePerNodeIndex = SourceGSMainConstraint->AddPerNodeHessianRange(1);
		SourceGSMainConstraint->PerNodeHessian()[SourcePerNodeIndex] = [GSWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](const int32 p, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
			{
				if (!Evolution->IsSoftBodyActive(SourceSoftBodyId) || !Evolution->IsSoftBodyActive(TargetSoftBodyId))
				{
					return;
				}
				GSWeakConstraint->AddSourceWCHessian(p, Dt, ParticleHessian);
			};
		// No need to init GSMain because SourceGSMainConstraint is already initialized with Init and Rule

		// Spring Target
		const TArray<TArray<int32>>* TargetStaticIncidentElements = nullptr;
		const TArray<TArray<int32>>* TargetStaticIncidentElementsLocal = nullptr;
		const TArray<TArray<int32>>& TargetStaticConstraints = GSWeakConstraint->GetTargetStaticConstraintArrays(TargetStaticIncidentElements, TargetStaticIncidentElementsLocal);
		TargetGSMainConstraint->AddStaticConstraints(TargetStaticConstraints, *TargetStaticIncidentElements, *TargetStaticIncidentElementsLocal);
		const int32 TargetStaticIndex = TargetGSMainConstraint->AddStaticConstraintResidualAndHessianRange(1);
		TargetGSMainConstraint->StaticConstraintResidualAndHessian()[TargetStaticIndex] = [GSWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](
			const FSolverParticlesRange& Particles, const int32 ConstraintIndex, const int32 ConstraintIndexLocal,
			const FSolverReal Dt, TVec3<FSolverReal>& ParticleResidual, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
			{
				if (!Evolution->IsSoftBodyActive(SourceSoftBodyId) || !Evolution->IsSoftBodyActive(TargetSoftBodyId))
				{
					return;
				}
				GSWeakConstraint->AddTargetWCResidual(Evolution->GetSoftBodyParticlesRange(SourceSoftBodyId), Evolution->GetSoftBodyParticlesRange(TargetSoftBodyId), ConstraintIndex, ConstraintIndexLocal, Dt, ParticleResidual);
			};

		const int32 TargetPerNodeIndex = TargetGSMainConstraint->AddPerNodeHessianRange(1);
		TargetGSMainConstraint->PerNodeHessian()[TargetPerNodeIndex] = [GSWeakConstraint, Evolution = this->Evolution, SourceSoftBodyId, TargetSoftBodyId](const int32 p, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian)
			{
				if (!Evolution->IsSoftBodyActive(SourceSoftBodyId) || !Evolution->IsSoftBodyActive(TargetSoftBodyId))
				{
					return;
				}
				GSWeakConstraint->AddTargetWCHessian(p, Dt, ParticleHessian);
			};
	}
}

#if CHAOS_DEBUG_DRAW
void FDeformableCrossAssetConstraints::DebugDraw(EDeformableDebugDraw DebugDrawType, const Chaos::FDebugDrawHandle& Handle, const FUnifiedDeformableDebugDrawParams& Params,
	TFunctionRef<const TSet<int32>*(int32)> ResolveVertexSet) const
{
	Chaos::IDebugDrawInterface& Draw = Handle.GetInterface();
	if (!Evolution)
	{
		return;
	}

	// Helper: skip constraints where neither soft body matches the filter
	auto ShouldDrawConstraint = [&Params](int32 SourceSoftBodyId, int32 TargetSoftBodyId)
	{
		return Params.Filter.SoftBodyIndex == INDEX_NONE
			|| Params.Filter.SoftBodyIndex == SourceSoftBodyId
			|| Params.Filter.SoftBodyIndex == TargetSoftBodyId;
	};

	// Build per-side resolved filters. Returns false if a non-empty VertexSet is set but
	// neither source nor target softbody has it -- caller should skip.
	auto BuildPerSideFilters = [&Params, &ResolveVertexSet](int32 SourceId, int32 TargetId,
		FDeformableDebugDrawFilter& OutSourceFilter, FDeformableDebugDrawFilter& OutTargetFilter) -> bool
	{
		OutSourceFilter = Params.Filter;
		OutTargetFilter = Params.Filter;

		// Per-side ParticleIndex: only applies to whichever softbody SoftBodyIndex names.
		if (Params.Filter.SoftBodyIndex != INDEX_NONE)
		{
			OutSourceFilter.ParticleIndex = (Params.Filter.SoftBodyIndex == SourceId) ? Params.Filter.ParticleIndex : INDEX_NONE;
			OutTargetFilter.ParticleIndex = (Params.Filter.SoftBodyIndex == TargetId) ? Params.Filter.ParticleIndex : INDEX_NONE;
		}

		// Resolve VertexSet per side. Different softbodies may have different (or no) sets with the same name.
		if (!Params.Filter.VertexSet.IsNone())
		{
			OutSourceFilter.VertexSetData = ResolveVertexSet(SourceId);
			OutTargetFilter.VertexSetData = ResolveVertexSet(TargetId);
			if (!OutSourceFilter.VertexSetData && !OutTargetFilter.VertexSetData)
			{
				return false;  // Name doesn't exist on either side
			}
		}
		return true;
	};

	switch (DebugDrawType)
	{
	case EDeformableDebugDraw::CollisionSprings:
		if (bUseGSRules)
		{
			for (int32 ConstraintIdx = 0; ConstraintIdx < GSDynamicRepulsionWeakConstraints.Num(); ++ConstraintIdx)
			{
				const TPair<int32, int32>& SoftBodyIds = GSDynamicRepulsionWeakConstraintsSoftBodyIds[ConstraintIdx];
				if (!ShouldDrawConstraint(SoftBodyIds.Key, SoftBodyIds.Value))
				{
					continue;
				}
				FDeformableDebugDrawFilter SourceFilter, TargetFilter;
				if (!BuildPerSideFilters(SoftBodyIds.Key, SoftBodyIds.Value, SourceFilter, TargetFilter))
				{
					continue;
				}
				Softs::FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Key);
				Softs::FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Value);
				FUnifiedDeformableDebugDrawParams ResolvedParams = Params;
				ResolvedParams.Filter = SourceFilter;
				GSDynamicRepulsionWeakConstraints[ConstraintIdx]->DebugDrawCollision(SourceParticles, TargetParticles, Handle, ResolvedParams, TargetFilter);
			}
		}
		else
		{
			for (int32 ConstraintIdx = 0; ConstraintIdx < DynamicRepulsionWeakConstraints.Num(); ++ConstraintIdx)
			{
				const TPair<int32, int32>& SoftBodyIds = DynamicRepulsionWeakConstraintsSoftBodyIds[ConstraintIdx];
				if (!ShouldDrawConstraint(SoftBodyIds.Key, SoftBodyIds.Value))
				{
					continue;
				}
				FDeformableDebugDrawFilter SourceFilter, TargetFilter;
				if (!BuildPerSideFilters(SoftBodyIds.Key, SoftBodyIds.Value, SourceFilter, TargetFilter))
				{
					continue;
				}
				Softs::FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Key);
				Softs::FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Value);
				FUnifiedDeformableDebugDrawParams ResolvedParams = Params;
				ResolvedParams.Filter = SourceFilter;
				DynamicRepulsionWeakConstraints[ConstraintIdx]->DebugDraw(SourceParticles, TargetParticles, Handle, ResolvedParams, TargetFilter);
			}
		}
		break;

	case EDeformableDebugDraw::StaticSprings:
		if (bUseGSRules)
		{
			for (int32 ConstraintIdx = 0; ConstraintIdx < GSWeakConstraints.Num(); ++ConstraintIdx)
			{
				const TPair<int32, int32>& SoftBodyIds = WeakConstraintsSoftBodyIds[ConstraintIdx];
				if (!ShouldDrawConstraint(SoftBodyIds.Key, SoftBodyIds.Value))
				{
					continue;
				}
				FDeformableDebugDrawFilter SourceFilter, TargetFilter;
				if (!BuildPerSideFilters(SoftBodyIds.Key, SoftBodyIds.Value, SourceFilter, TargetFilter))
				{
					continue;
				}
				Softs::FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Key);
				Softs::FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Value);
				FUnifiedDeformableDebugDrawParams ResolvedParams = Params;
				ResolvedParams.Filter = SourceFilter;
				GSWeakConstraints[ConstraintIdx]->DebugDrawStatic(SourceParticles, TargetParticles, Handle, ResolvedParams, TargetFilter);
			}
		}
		else
		{
			for (int32 WeakConstraintIdx = 0; WeakConstraintIdx < WeakConstraints.Num(); ++WeakConstraintIdx)
			{
				const TPair<int32, int32>& SoftBodyIds = WeakConstraintsSoftBodyIds[WeakConstraintIdx];
				if (!ShouldDrawConstraint(SoftBodyIds.Key, SoftBodyIds.Value))
				{
					continue;
				}
				FDeformableDebugDrawFilter SourceFilter, TargetFilter;
				if (!BuildPerSideFilters(SoftBodyIds.Key, SoftBodyIds.Value, SourceFilter, TargetFilter))
				{
					continue;
				}
				Softs::FSolverParticlesRange SourceParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Key);
				Softs::FSolverParticlesRange TargetParticles = Evolution->GetSoftBodyParticlesRange(SoftBodyIds.Value);
				FUnifiedDeformableDebugDrawParams ResolvedParams = Params;
				ResolvedParams.Filter = SourceFilter;
				WeakConstraints[WeakConstraintIdx]->DebugDraw(SourceParticles, TargetParticles, Handle, ResolvedParams, TargetFilter);
			}
		}
		break;

	default:
		break;
	}
}
#endif // CHAOS_DEBUG_DRAW

}  // End namespace Chaos