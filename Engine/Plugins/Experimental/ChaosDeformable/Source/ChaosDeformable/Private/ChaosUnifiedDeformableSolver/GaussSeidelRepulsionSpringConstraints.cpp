// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "ChaosUnifiedDeformableSolver/GaussSeidelRepulsionSpringConstraints.h"

#if CHAOS_DEBUG_DRAW
#include "Chaos/ChaosDebugDrawInterface.h"
#endif

namespace Chaos::Softs
{
	using Chaos::TVec3;

	FGaussSeidelRepulsionSpringConstraints::FGaussSeidelRepulsionSpringConstraints(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		const TArray<TArray<int32>>& InIndices,
		const TArray<TArray<FSolverReal>>& InWeights,
		const TArray<FSolverReal>& InStiffness,
		const TArray<TArray<int32>>& InSecondIndices,
		const TArray<TArray<FSolverReal>>& InSecondWeights,
		const TArray<float>& InRepulsionRadius
	) : FGaussSeidelCrossAssetSpringConstraints(
		SourceParticles, TargetParticles, InIndices, InWeights, InStiffness, InSecondIndices, InSecondWeights,
		/*bIsAnisotropic = */false,
		/*bIsZeroRestLength = */false,
		/*bRunComputeInitialWCData = */false)
	{
		Barriers.Reserve(InStiffness.Num());
		for (int32 Idx = 0; Idx < InStiffness.Num(); ++Idx)
		{
			Barriers.Emplace(FTwoStageBarrier(InStiffness[Idx], (FSolverReal)InRepulsionRadius[Idx]));
		}
		ComputeInitialWCData(SourceParticles, TargetParticles);
	}

	FGaussSeidelRepulsionSpringConstraints::FGaussSeidelRepulsionSpringConstraints(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		TConstArrayView<FPointTriangleRepulsionContact> Contacts,
		const FSolverReal RepulsionRadius
	) : FGaussSeidelCrossAssetSpringConstraints(
		SourceParticles, TargetParticles, TArray<TArray<int32>>(), TArray<TArray<FSolverReal>>(), TArray<FSolverReal>(), TArray<TArray<int32>>(), TArray<TArray<FSolverReal>>(),
		/*bIsAnisotropic = */false,
		/*bIsZeroRestLength = */false,
		/*bRunComputeInitialWCData = */false)
	{
		SetContacts(SourceParticles, TargetParticles, Contacts, RepulsionRadius);
	}

	void FGaussSeidelRepulsionSpringConstraints::SetContacts(
		const FSolverParticlesRange& SourceParticles,
		const FSolverParticlesRange& TargetParticles,
		TConstArrayView<FPointTriangleRepulsionContact> Contacts,
		const FSolverReal RepulsionRadius)
	{
		const int32 NumContacts = Contacts.Num();
		ConstraintsData.Resize(NumContacts);
		Barriers.Reset(NumContacts);
		TArray<int32> TriangleIndices;
		TriangleIndices.SetNumUninitialized(3);
		TArray<FSolverReal> TriangleWeights;
		TriangleWeights.SetNumUninitialized(3);
		TArray<int32> ParticleIndices;
		ParticleIndices.SetNumUninitialized(1);
		const TArray<FSolverReal> ParticleWeights = { (FSolverReal)1. };
		for (int32 ContactIdx = 0; ContactIdx < NumContacts; ++ContactIdx)
		{
			const FPointTriangleRepulsionContact& Contact = Contacts[ContactIdx];
			ParticleIndices[0] = Contact.ParticleIndex;
			for (int32 LocalIdx = 0; LocalIdx < 3; ++LocalIdx)
			{
				TriangleIndices[LocalIdx] = Contact.TriangleIndices[LocalIdx];
				TriangleWeights[LocalIdx] = Contact.Bary[LocalIdx];
			}
			ConstraintsData.SetIndices(ContactIdx, TriangleIndices);
			ConstraintsData.SetSecondIndices(ContactIdx, ParticleIndices);
			ConstraintsData.SetWeights(ContactIdx, TriangleWeights);
			ConstraintsData.SetSecondWeights(ContactIdx, ParticleWeights);
			ConstraintsData.SetStiffness(ContactIdx, Contact.Stiffness);
			ConstraintsData.SetIsAnisotropic(ContactIdx, false);
			ConstraintsData.SetNormal(ContactIdx, TVec3<FSolverReal>((FSolverReal)0.));
			ConstraintsData.SetIsZeroRestLength(ContactIdx, false);
			ConstraintsData.SetRestLength(ContactIdx, (FSolverReal)0.);
			Barriers.Emplace(FTwoStageBarrier(Contact.Stiffness, RepulsionRadius));
		}

		ComputeInitialWCData(SourceParticles, TargetParticles);
	}

	void FGaussSeidelRepulsionSpringConstraints::SetConstraintsRestLengthInternal(const FSolverParticlesRange& InParticles, const FSolverParticlesRange& InSecondParticles)
	{
		for (int32 ConstraintIdx = 0; ConstraintIdx < ConstraintsData.Size(); ++ConstraintIdx)
		{
			ConstraintsData.SetRestLength(ConstraintIdx, Barriers[ConstraintIdx].R);
		}
	}

	void FGaussSeidelRepulsionSpringConstraints::AddResidual(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
		const int32 ConstraintIndex, const FSolverReal Weight, const FSolverReal Dt,
		TVec3<FSolverReal>& ParticleResidual) const
	{
		const FGaussSeidelSpringConstraintSingleDataRef SingleData = ConstraintsData.GetSingleConstraintDataRef(ConstraintIndex);
		const TVec3<FSolverReal> SpringEdge = ComputeSpringEdge(SourceParticles, TargetParticles, SingleData.SingleIndices,
			SingleData.SingleSecondIndices, SingleData.SingleWeights, SingleData.SingleSecondWeights, /*bUseParticleX =*/false);

		const FTwoStageBarrier& Barrier = Barriers[ConstraintIndex];
		const FSolverReal DistanceSq = SpringEdge.SizeSquared();
		if (DistanceSq > Barrier.R * Barrier.R)
		{
			return;
		}

		const FSolverReal Distance = FMath::Sqrt(DistanceSq);

		// 3D gradient = dE/dd * (SpringEdge / d)
		const FSolverReal GradientScalar = Barrier.Gradient(Distance);
		const TVec3<FSolverReal> Projection = GradientScalar * SpringEdge.GetSafeNormal();

		for (int32 Dim = 0; Dim < 3; ++Dim)
		{
			ParticleResidual[Dim] += Dt * Dt * Projection[Dim] * Weight;
		}
	}

	void FGaussSeidelRepulsionSpringConstraints::UpdateNodalWeight(const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles, bool bUseParticleX)
	{
		// Update ConstraintsData stiffness with distance-dependent barrier hessian
		for (int32 ConstraintIdx = 0; ConstraintIdx < ConstraintsData.Size(); ++ConstraintIdx)
		{
			const FGaussSeidelSpringConstraintSingleDataRef SingleData = ConstraintsData.GetSingleConstraintDataRef(ConstraintIdx);
			const TVec3<FSolverReal> SpringEdge = ComputeSpringEdge(SourceParticles, TargetParticles, SingleData.SingleIndices,
				SingleData.SingleSecondIndices, SingleData.SingleWeights, SingleData.SingleSecondWeights, bUseParticleX);
			const FSolverReal Distance = SpringEdge.Size();
			ConstraintsData.SetStiffness(ConstraintIdx, Barriers[ConstraintIdx].Hessian(Distance));
		}

		FGaussSeidelCrossAssetSpringConstraints::UpdateNodalWeight(SourceParticles, TargetParticles, bUseParticleX);
	}

#if CHAOS_DEBUG_DRAW
	void FGaussSeidelRepulsionSpringConstraints::DebugDrawCollision(
		const FSolverParticlesRange& SourceParticles, const FSolverParticlesRange& TargetParticles,
		const Chaos::FDebugDrawHandle& Handle, const FDeformableDebugDrawParams& Params, const FDeformableDebugDrawFilter& TargetFilter) const
	{
		DebugDrawRange(SourceParticles, TargetParticles, 0, ConstraintsData.Size(),
			FLinearColor(FColor::Orange), FLinearColor(FColor::Yellow), FLinearColor(FColor::Yellow),
			Handle, Params, TargetFilter);
	}
#endif

}  // End namespace Chaos::Softs
