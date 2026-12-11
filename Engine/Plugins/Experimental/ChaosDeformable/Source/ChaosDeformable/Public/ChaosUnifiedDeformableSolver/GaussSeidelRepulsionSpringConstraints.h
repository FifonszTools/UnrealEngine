// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "ChaosUnifiedDeformableSolver/GaussSeidelCrossAssetWeakConstraints.h"

namespace Chaos::Softs
{
	/** A source soft body triangle repelling a target soft body particle. */
	struct FPointTriangleRepulsionContact
	{
		TVec3<int32> TriangleIndices;
		FSolverVec3 Bary;
		int32 ParticleIndex;
		FSolverReal Stiffness;
	};

	/**
	 * Two-stage barrier/activation function E(d):
	 *
	 * Combines a quadratic stage (near rest distance) and a log-barrier stage
	 * (close contact), stitched at tau = r/2 for C^2 continuity.
	 *
	 *         { k_c/2 * (r - d)^2          if tau <= d <= r
	 * E(d)  = {
	 *         { -k'_c * log(d) + b         if 0 < d < tau
	 *
	 * where:
	 *   tau   = r / 2
	 *   k'_c  = tau * k_c * (r - tau)      (C^1 continuity at d = tau)
	 *   b     = k_c/2 * (r - tau)^2 + k'_c * log(tau)   (C^0 continuity)
	 */
	struct FTwoStageBarrier
	{
		FSolverReal Kc;      // stiffness
		FSolverReal R;       // activation radius
		FSolverReal Tau;     // stitch point (R / 2)
		FSolverReal KcPrime; // log-stage stiffness (derived)

		FTwoStageBarrier() = delete;

		FTwoStageBarrier(const FSolverReal InKc, const FSolverReal InR)
			: Kc(InKc)
			, R(InR)
		{
			check(InKc > (FSolverReal)0.);
			check(InR  > (FSolverReal)0.);

			Tau      = R * (FSolverReal)0.5;
			KcPrime  = Tau * Kc * (R - Tau);
		}

		FORCEINLINE FSolverReal Gradient(const FSolverReal D) const
		{
			if (D < UE_SMALL_NUMBER || D > R)
			{
				return (FSolverReal)0.;
			}
			if (D >= Tau)
			{
				return -Kc * (R - D);
			}
			else
			{
				return -KcPrime / D;
			}
		}

		FORCEINLINE FSolverReal Hessian(const FSolverReal D) const
		{
			if (D < UE_SMALL_NUMBER || D > R)
			{
				return (FSolverReal)0.;
			}
			if (D >= Tau)
			{
				return Kc;
			}
			else
			{
				return KcPrime / (D * D);
			}
		}
	};

	// Builds weighted spring constraints between two arbitrary groups of vertices
	// with two-stage barrier energy for repulsion (quadratic + log-barrier)
	class FGaussSeidelRepulsionSpringConstraints: public FGaussSeidelCrossAssetSpringConstraints
	{
	public:
		FGaussSeidelRepulsionSpringConstraints(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			const TArray<TArray<int32>>& InIndices,
			const TArray<TArray<FSolverReal>>& InWeights,
			const TArray<FSolverReal>& InStiffness,
			const TArray<TArray<int32>>& InSecondIndices,
			const TArray<TArray<FSolverReal>>& InSecondWeights,
			const TArray<float>& InRepulsionRadius
		);

		// Same constraints as the array overload with the triangle as source and the particle as target, without the intermediate per-spring arrays
		FGaussSeidelRepulsionSpringConstraints(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			TConstArrayView<FPointTriangleRepulsionContact> Contacts,
			FSolverReal RepulsionRadius
		);

		/** Replaces all constraints with the given contacts like the contacts constructor, reusing the allocations. */
		void SetContacts(
			const FSolverParticlesRange& SourceParticles,
			const FSolverParticlesRange& TargetParticles,
			TConstArrayView<FPointTriangleRepulsionContact> Contacts,
			FSolverReal RepulsionRadius);

#if CHAOS_DEBUG_DRAW
		/** Repulsion constraints are semantically collision regardless of the base class's InitialWCSize partitioning. */
		virtual void DebugDrawStatic(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const Chaos::FDebugDrawHandle& Handle, const FDeformableDebugDrawParams& Params, const FDeformableDebugDrawFilter& TargetFilter) const override {}

		virtual void DebugDrawCollision(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const Chaos::FDebugDrawHandle& Handle, const FDeformableDebugDrawParams& Params, const FDeformableDebugDrawFilter& TargetFilter) const override;
#endif

	private:
		virtual void SetConstraintsRestLengthInternal(const FSolverParticlesRange& InParticles, const FSolverParticlesRange& InSecondParticles) override;

		virtual void AddResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
			const int32 ConstraintIndex, const FSolverReal Weight, const FSolverReal Dt,
			TVec3<FSolverReal>& ParticleResidual) const override;

		virtual void UpdateNodalWeight(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles, bool bUseParticleX) override;

		TArray<FTwoStageBarrier> Barriers;
	};

}  // End namespace Chaos::Softs
