// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/RequirementAccessDetector.h"
#if WITH_MASSENTITY_DEBUG
#include "Mass/EntityQuery.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityManager.h"

#if ENABLE_MT_DETECTOR
namespace UE::Mass::Private
{
	bool bTrackRequirementsAccess = false;

	FAutoConsoleVariableRef CVarTrackRequirementsAccess(TEXT("mass.debug.TrackRequirementsAccess"), bTrackRequirementsAccess
		, TEXT("Enables Mass processing debugging mode where we monitor thread-safety of query requirements access."));
} // namespace UE::Mass::Private

void FMassRequirementAccessDetector::Initialize()
{
	check(IsInGameThread());
	AddDetectors(FMassSystemBitSet::FStructTrackerWrapper::StructTracker);
}

void FMassRequirementAccessDetector::AddDetectors(const FStructTracker& StructTracker)
{
	TConstArrayView<TWeakObjectPtr<const UStruct>> Types = StructTracker.DebugGetAllStructTypes<UStruct>();
	for (TWeakObjectPtr<const UStruct> Type : Types)
	{
		if (Type.Get())
		{
			Detectors.Add(Type.Get(), MakeShareable(new FRWAccessDetector()));
		}
	}
}

void FMassRequirementAccessDetector::RequireAccess(const FMassEntityQuery& Query)
{
	if (UE::Mass::Private::bTrackRequirementsAccess)
	{
		Operation(Query.RequiredConstSystems, &FRWAccessDetector::AcquireReadAccess);
		Operation(Query.RequiredMutableSystems, &FRWAccessDetector::AcquireWriteAccess);

		Acquire(Query.FragmentRequirements);
		Acquire(Query.ChunkFragmentRequirements);
		Acquire(Query.ConstSharedFragmentRequirements);
		Acquire(Query.SharedFragmentRequirements);
	}
}

void FMassRequirementAccessDetector::ReleaseAccess(const FMassEntityQuery& Query)
{
	if (UE::Mass::Private::bTrackRequirementsAccess)
	{
		Operation(Query.RequiredConstSystems, &FRWAccessDetector::ReleaseReadAccess);
		Operation(Query.RequiredMutableSystems, &FRWAccessDetector::ReleaseWriteAccess);

		Release(Query.FragmentRequirements);
		Release(Query.ChunkFragmentRequirements);
		Release(Query.ConstSharedFragmentRequirements);
		Release(Query.SharedFragmentRequirements);
	}
}
#endif // ENABLE_MT_DETECTOR

namespace UE::Mass::Debug
{
	//-----------------------------------------------------------------------------
	// FScopedRequirementAccessDetector
	//-----------------------------------------------------------------------------
	FScopedRequirementAccessDetector::FScopedRequirementAccessDetector(const FMassEntityQuery& InQuery)
		: EntityManager(InQuery.GetEntityManager())
		, Query(InQuery)
	{
		EntityManager->GetRequirementAccessDetector().RequireAccess(InQuery);
	}

	FScopedRequirementAccessDetector::~FScopedRequirementAccessDetector()
	{
		EntityManager->GetRequirementAccessDetector().ReleaseAccess(Query);
	}
} // namespace UE::Mass::Debug

#endif // WITH_MASSENTITY_DEBUG
