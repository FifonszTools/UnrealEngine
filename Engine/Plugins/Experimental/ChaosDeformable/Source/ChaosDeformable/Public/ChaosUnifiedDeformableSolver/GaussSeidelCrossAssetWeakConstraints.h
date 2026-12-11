// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/Deformable/GaussSeidelWeakConstraints.h"

namespace Chaos::Softs
{
	// Spring constraint for position-based nonlinear Gauss Seidel solver between soft bodies [Chen et al., 2024]
	class FGaussSeidelCrossAssetSpringConstraints : public FGaussSeidelSpringConstraints
	{
		using Base = FGaussSeidelSpringConstraints;
	public:
		FGaussSeidelCrossAssetSpringConstraints(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			const TArray<TArray<int32>>& InIndices,
			const TArray<TArray<FSolverReal>>& InWeights,
			const TArray<FSolverReal>& InStiffness,
			const TArray<TArray<int32>>& InSecondIndices,
			const TArray<TArray<FSolverReal>>& InSecondWeights,
			const TArray<bool>& InIsAnisotropic,
			const TArray<bool>& InZeroRestLength,
			bool bRunComputeInitialWCData = true
		);

		// Scalar-bool overload: applies the same bIsAnisotropic and bIsZeroRestLength to all constraints
		FGaussSeidelCrossAssetSpringConstraints(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			const TArray<TArray<int32>>& InIndices,
			const TArray<TArray<FSolverReal>>& InWeights,
			const TArray<FSolverReal>& InStiffness,
			const TArray<TArray<int32>>& InSecondIndices,
			const TArray<TArray<FSolverReal>>& InSecondWeights,
			bool bIsAnisotropic,
			bool bIsZeroRestLength,
			bool bRunComputeInitialWCData = true
		);

		// Rows overload: the rows' rest lengths are kept as authored (a zero rest length makes a zero rest-length spring)
		FGaussSeidelCrossAssetSpringConstraints(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			const TArray<Spring::FWeightedSpringRow>& InRows,
			const TArray<bool>& InIsAnisotropic,
			bool bRunComputeInitialWCData = true
		);

		void Init(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles);

		const TArray<TArray<int32>>& GetSourceStaticConstraintArrays(const TArray<TArray<int32>>*& OutIncidentElements, const TArray<TArray<int32>>*& OutIncidentElementsLocal) const
		{
			return Base::GetStaticConstraintArrays(OutIncidentElements, OutIncidentElementsLocal);
		}

		const TArray<TArray<int32>>& GetTargetStaticConstraintArrays(const TArray<TArray<int32>>*& OutIncidentElements, const TArray<TArray<int32>>*& OutIncidentElementsLocal) const
		{
			// No collision constraints are ever added to the cross asset springs, so the live arrays are the static ones
			OutIncidentElements = &WCSecondIncidentElements;
			OutIncidentElementsLocal = &WCSecondIncidentElementsLocal;
			return NoCollisionSecondConstraints;
		}

		virtual void AddSourceWCHessian(const int32 Vdx, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian) const
		{
			AddHessian(Vdx, Dt, NodalWeights, ParticleHessian);
		}

		virtual void AddTargetWCHessian(const int32 Vdx, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian) const
		{
			AddHessian(Vdx, Dt, SecondNodalWeights, ParticleHessian);
		}

		void AddSourceWCResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const int32 ConstraintIndex, const int32 LocalIndex, const FSolverReal Dt,
			TVec3<FSolverReal>& ParticleResidual) const;

		void AddTargetWCResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const int32 ConstraintIndex, const int32 LocalIndex, const FSolverReal Dt,
			TVec3<FSolverReal>& ParticleResidual) const;

		// Not supported. Use the source/target specific versions instead.
		void AddWCHessian(const int32 p, const FSolverReal Dt, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian) const = delete;
		void AddWCResidual(const FSolverParticlesRange& InParticles, const int32 ConstraintIndex, const int32 LocalIndex, const FSolverReal Dt, TVec3<FSolverReal>& ParticleResidual, Chaos::PMatrix<FSolverReal, 3, 3>& ParticleHessian) const = delete;

	protected:
		void ComputeInitialWCData(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles);

	private:
		virtual void ComputeIncidentElements() override;

		template<bool bComputeSource>
		void ComputeNodalWeights(const FSolverParticlesRange& Particles, TArray<TArray<FSolverReal>>& OutNodalWeights)
		{
			const TArray<TArray<int32>>& InWCIncidentElements = bComputeSource ? WCIncidentElements : WCSecondIncidentElements;
			const TArray<TArray<int32>>& InWCIncidentElementsLocal = bComputeSource ? WCIncidentElementsLocal : WCSecondIncidentElementsLocal;

			// Rewritten in place to keep the row allocations, since the nodal weights are recomputed at every init and collision detection
			OutNodalWeights.SetNum(Particles.Size());
			for (int32 Vdx = 0; Vdx < OutNodalWeights.Num(); ++Vdx)
			{
				OutNodalWeights[Vdx].Reset();
				if (InWCIncidentElements.IsValidIndex(Vdx) && InWCIncidentElements[Vdx].Num() > 0)
				{
					OutNodalWeights[Vdx].AddZeroed(6);
					for (int32 LocalIdx = 0; LocalIdx < InWCIncidentElements[Vdx].Num(); LocalIdx++)
					{
						const int32 ConstraintIndex = InWCIncidentElements[Vdx][LocalIdx];
						const int32 LocalIndex = InWCIncidentElementsLocal[Vdx][LocalIdx];
						const FSolverReal Weight = bComputeSource ? ConstraintsData.GetWeights(ConstraintIndex)[LocalIndex] : ConstraintsData.GetSecondWeights(ConstraintIndex)[LocalIndex];
						const FSolverReal WeightedStiffness = Weight * Weight * ConstraintsData.GetStiffness(ConstraintIndex);
						if (ConstraintsData.GetIsAnisotropic(ConstraintIndex))
						{
							const TVec3<FSolverReal>& Normal = ConstraintsData.GetNormal(ConstraintIndex);
							for (int32 Alpha = 0; Alpha < 3; Alpha++)
							{
								OutNodalWeights[Vdx][Alpha] += Normal[Alpha] * Normal[Alpha] * WeightedStiffness;
							}
							OutNodalWeights[Vdx][3] += Normal[0] * Normal[1] * WeightedStiffness;
							OutNodalWeights[Vdx][4] += Normal[0] * Normal[2] * WeightedStiffness;
							OutNodalWeights[Vdx][5] += Normal[1] * Normal[2] * WeightedStiffness;
						}
						else
						{
							for (int32 Alpha = 0; Alpha < 3; Alpha++)
							{
								OutNodalWeights[Vdx][Alpha] += WeightedStiffness;
							}
						}
					}
				}
			}
		}

		void AddHessian(const int32 Vdx, const FSolverReal Dt, const TArray<TArray<FSolverReal>>& InNodalWeights, Chaos::PMatrix<FSolverReal, 3, 3>& OutParticleHessian) const;

		virtual void AddResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const int32 ConstraintIndex, const FSolverReal Weight, const FSolverReal Dt,
			TVec3<FSolverReal>& ParticleResidual) const;

	protected:
		virtual void UpdateNodalWeight(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles, bool bUseParticleX) override;


		TArray<TArray<FSolverReal>> SecondNodalWeights;
		TArray<TArray<int32>> WCSecondIncidentElements;
		TArray<TArray<int32>> WCSecondIncidentElementsLocal;

		TArray<TArray<int32>> NoCollisionSecondConstraints;
	};
}// End namespace Chaos::Softs

