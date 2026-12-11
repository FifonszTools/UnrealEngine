// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosUnifiedDeformableSolver/GaussSeidelCrossAssetWeakConstraints.h"
#include "Chaos/SoftsSpring.h"

namespace Chaos::Softs
{
	using Chaos::TVec3;

	// -------------------------------------------------------------------
	// Constructor
	// -------------------------------------------------------------------

	FGaussSeidelCrossAssetSpringConstraints::FGaussSeidelCrossAssetSpringConstraints(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		const TArray<TArray<int32>>& InIndices,
		const TArray<TArray<FSolverReal>>& InWeights,
		const TArray<FSolverReal>& InStiffness,
		const TArray<TArray<int32>>& InSecondIndices,
		const TArray<TArray<FSolverReal>>& InSecondWeights,
		const TArray<bool>& InIsAnisotropic,
		const TArray<bool>& InZeroRestLength,
		bool bRunComputeInitialWCData
	) : Base(
		InIndices,
		InWeights,
		InStiffness,
		InSecondIndices,
		InSecondWeights,
		InIsAnisotropic,
		InZeroRestLength)
	{
		if (bRunComputeInitialWCData)
		{
			ComputeInitialWCData(SourceParticles, TargetParticles);
		}
	}

	FGaussSeidelCrossAssetSpringConstraints::FGaussSeidelCrossAssetSpringConstraints(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		const TArray<TArray<int32>>& InIndices,
		const TArray<TArray<FSolverReal>>& InWeights,
		const TArray<FSolverReal>& InStiffness,
		const TArray<TArray<int32>>& InSecondIndices,
		const TArray<TArray<FSolverReal>>& InSecondWeights,
		bool bIsAnisotropic,
		bool bIsZeroRestLength,
		bool bRunComputeInitialWCData
	) : Base(
		InIndices,
		InWeights,
		InStiffness,
		InSecondIndices,
		InSecondWeights,
		FDeformableXPBDWeightedSpringConstraintParams(),
		bIsAnisotropic,
		bIsZeroRestLength)
	{
		if (bRunComputeInitialWCData)
		{
			ComputeInitialWCData(SourceParticles, TargetParticles);
		}
	}

	FGaussSeidelCrossAssetSpringConstraints::FGaussSeidelCrossAssetSpringConstraints(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		const TArray<Spring::FWeightedSpringRow>& InRows,
		const TArray<bool>& InIsAnisotropic,
		bool bRunComputeInitialWCData
	) : Base(InRows)
	{
		check(InIsAnisotropic.Num() == InRows.Num());
		for (int32 SpringIdx = 0; SpringIdx < InRows.Num(); ++SpringIdx)
		{
			ConstraintsData.SetIsAnisotropic(SpringIdx, InIsAnisotropic[SpringIdx]);
		}
		if (bRunComputeInitialWCData)
		{
			ComputeInitialWCData(SourceParticles, TargetParticles);  // Keeps the explicit rest lengths except the sliding springs' signed normal offsets, after the anisotropy is set above
		}
	}

	// -------------------------------------------------------------------
	// Init
	// -------------------------------------------------------------------

	void FGaussSeidelCrossAssetSpringConstraints::Init(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles)
	{
		UpdateTriangleNormalAndNodalWeight(SourceParticles, TargetParticles, /*bUseParticleX =*/ false);
	}

	// -------------------------------------------------------------------
	// Residual methods
	// -------------------------------------------------------------------

	void FGaussSeidelCrossAssetSpringConstraints::AddSourceWCResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
		const int32 ConstraintIndex, const int32 LocalIndex, const FSolverReal Dt,
		TVec3<FSolverReal>& ParticleResidual) const
	{
		const FSolverReal Weight = ConstraintsData.GetWeights(ConstraintIndex)[LocalIndex];
		AddResidual(SourceParticles, TargetParticles, ConstraintIndex, Weight, Dt, ParticleResidual);
	}

	void FGaussSeidelCrossAssetSpringConstraints::AddTargetWCResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
		const int32 ConstraintIndex, const int32 LocalIndex, const FSolverReal Dt,
		TVec3<FSolverReal>& ParticleResidual) const
	{
		const FSolverReal Weight = -ConstraintsData.GetSecondWeights(ConstraintIndex)[LocalIndex];
		AddResidual(SourceParticles, TargetParticles, ConstraintIndex, Weight, Dt, ParticleResidual);
	}

	// -------------------------------------------------------------------
	// ComputeInitialWCData (protected)
	// -------------------------------------------------------------------

	void FGaussSeidelCrossAssetSpringConstraints::ComputeInitialWCData(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles)
	{
		ComputeIncidentElements();
		//Update rest state normal and nodal weights
		UpdateTriangleNormalAndNodalWeight(SourceParticles, TargetParticles, /*bUseParticleX = */true);
		SetNoCollisionData();
		SetConstraintsRestLength(SourceParticles, TargetParticles);
	}

	// -------------------------------------------------------------------
	// Virtual overrides (private)
	// -------------------------------------------------------------------

	void FGaussSeidelCrossAssetSpringConstraints::ComputeIncidentElements()
	{
		// source and target have to be separate unlike the base class
		// Rows are refilled in place, so pooled repulsion constraints keep their allocations between collision detections
		NoCollisionConstraints.SetNum(ConstraintsData.Size());
		NoCollisionSecondConstraints.SetNum(ConstraintsData.Size());
		for (int32 ConstraintIdx = 0; ConstraintIdx < ConstraintsData.Size(); ++ConstraintIdx)
		{
			NoCollisionConstraints[ConstraintIdx] = ConstraintsData.GetIndices(ConstraintIdx);
			NoCollisionSecondConstraints[ConstraintIdx] = ConstraintsData.GetSecondIndices(ConstraintIdx);
		}
		Chaos::Utilities::ComputeIncidentElements(NoCollisionConstraints, WCIncidentElements, &WCIncidentElementsLocal);
		Chaos::Utilities::ComputeIncidentElements(NoCollisionSecondConstraints, WCSecondIncidentElements, &WCSecondIncidentElementsLocal);
	}

	void FGaussSeidelCrossAssetSpringConstraints::UpdateNodalWeight(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles, bool bUseParticleX)
	{
		ComputeNodalWeights</*bComputeSource = */true>(SourceParticles, NodalWeights);
		ComputeNodalWeights</*bComputeSource = */false>(TargetParticles, SecondNodalWeights);
	}

	// -------------------------------------------------------------------
	// AddHessian / AddResidual
	// -------------------------------------------------------------------

	void FGaussSeidelCrossAssetSpringConstraints::AddHessian(const int32 Vdx, const FSolverReal Dt, const TArray<TArray<FSolverReal>>& InNodalWeights, Chaos::PMatrix<FSolverReal, 3, 3>& OutParticleHessian) const
	{
		if (InNodalWeights[Vdx].Num() > 0)
		{
			for (int32 Dim = 0; Dim < 3; Dim++)
			{
				OutParticleHessian.SetAt(Dim, Dim, OutParticleHessian.GetAt(Dim, Dim) + Dt * Dt * InNodalWeights[Vdx][Dim]);
			}
			OutParticleHessian.SetAt(0, 1, OutParticleHessian.GetAt(0, 1) + Dt * Dt * InNodalWeights[Vdx][3]);
			OutParticleHessian.SetAt(0, 2, OutParticleHessian.GetAt(0, 2) + Dt * Dt * InNodalWeights[Vdx][4]);
			OutParticleHessian.SetAt(1, 2, OutParticleHessian.GetAt(1, 2) + Dt * Dt * InNodalWeights[Vdx][5]);
			OutParticleHessian.SetAt(1, 0, OutParticleHessian.GetAt(1, 0) + Dt * Dt * InNodalWeights[Vdx][3]);
			OutParticleHessian.SetAt(2, 0, OutParticleHessian.GetAt(2, 0) + Dt * Dt * InNodalWeights[Vdx][4]);
			OutParticleHessian.SetAt(2, 1, OutParticleHessian.GetAt(2, 1) + Dt * Dt * InNodalWeights[Vdx][5]);
		}
	}

	void FGaussSeidelCrossAssetSpringConstraints::AddResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
		const int32 ConstraintIndex, const FSolverReal Weight, const FSolverReal Dt,
		TVec3<FSolverReal>& ParticleResidual) const
	{
		const FGaussSeidelSpringConstraintSingleDataRef SingleData = ConstraintsData.GetSingleConstraintDataRef(ConstraintIndex);
		const TVec3<FSolverReal> SpringEdge = ComputeSpringEdge(SourceParticles, TargetParticles, SingleData.SingleIndices,
			SingleData.SingleSecondIndices, SingleData.SingleWeights, SingleData.SingleSecondWeights, /*bUseParticleX =*/false); //use P instead of X
		TVec3<FSolverReal> Projection;
		if (SingleData.bIsAnisotropic)
		{
			const FSolverReal LengthDiff = TVec3<FSolverReal>::DotProduct(SpringEdge, SingleData.SingleNormal) - SingleData.RestLength;
			Projection = SingleData.SingleNormal * LengthDiff;
		}
		else
		{
			Projection = SpringEdge;
			if (!SingleData.bIsZeroRestLength) // if not zero rest-length, apply repulsion force
			{
				Projection -= SingleData.RestLength * SpringEdge.GetSafeNormal();
			}
		}
		for (int32 Dim = 0; Dim < 3; ++Dim)
		{
			ParticleResidual[Dim] += Dt * Dt * SingleData.SingleStiffness * Projection[Dim] * Weight;
		}
	}

} // End namespace Chaos::Softs
