// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ProcessingTypes.h"
#if WITH_MASSENTITY_DEBUG
#include "Containers/ArrayView.h"
#include "Mass/EntityQuery.h"
#include "Misc/MTAccessDetector.h"

#define UE_API MASSCORE_API


struct FMassEntityManager;

/** With mass.debug.TrackRequirementsAccess on, feeds each running query's requirements to a per-type FRWAccessDetector that asserts on conflicts. */
struct FMassRequirementAccessDetector
{
#if ENABLE_MT_DETECTOR
	UE_API void Initialize();
	UE_API void RequireAccess(const FMassEntityQuery& Query);
	UE_API void ReleaseAccess(const FMassEntityQuery& Query);

private:
	using FDetectorMethod = bool (FRWAccessDetector::*)() const;
	template<typename TBitSet>
	void Operation(const TBitSet& BitSet, FDetectorMethod Op)
	{
		TArray<const UStruct*> Types;
		BitSet.ExportTypes(Types);
		for (const UStruct* Type : Types)
		{
			if (TSharedRef<FRWAccessDetector>* Detector = Detectors.Find(Type))
			{
				FRWAccessDetector& DetectorRef = Detector->Get();
				(DetectorRef.*Op)();
			}
		}
	}

	void Acquire(TConstArrayView<FMassFragmentRequirementDescription> Requirements)
	{
		for (const FMassFragmentRequirementDescription& Req : Requirements)
		{
			if (Req.Presence != EMassFragmentPresence::None)
			{
				if (Req.AccessMode == EMassFragmentAccess::ReadWrite)
				{
					Detectors.Find(Req.StructType)->Get().AcquireWriteAccess();
				}
				else if (Req.AccessMode == EMassFragmentAccess::ReadOnly)
				{
					Detectors.Find(Req.StructType)->Get().AcquireReadAccess();
				}
			}
		}
	}

	void Release(TConstArrayView<FMassFragmentRequirementDescription> Requirements)
	{
		for (const FMassFragmentRequirementDescription& Req : Requirements)
		{
			if (Req.Presence != EMassFragmentPresence::None)
			{
				if (Req.AccessMode == EMassFragmentAccess::ReadWrite)
				{
					Detectors.Find(Req.StructType)->Get().ReleaseWriteAccess();
				}
				else if (Req.AccessMode == EMassFragmentAccess::ReadOnly)
				{
					Detectors.Find(Req.StructType)->Get().ReleaseReadAccess();
				}
			}
		}
	}

	/** @Note the function is not thread-safe and meant to be only called internally on game thread (see FMassRequirementAccessDetector::Initialize) */
	void AddDetectors(const FStructTracker& StructTracker);

	TMap<const UStruct*, TSharedRef<FRWAccessDetector>> Detectors;
#else
	// no FRWAccessDetector without ENABLE_MT_DETECTOR: nothing is tracked, mass.debug.TrackRequirementsAccess is not registered
	void Initialize()
	{
	}

	void RequireAccess(const FMassEntityQuery&)
	{
	}

	void ReleaseAccess(const FMassEntityQuery&)
	{
	}
#endif // ENABLE_MT_DETECTOR
};

#else
struct FMassEntityQuery;
#endif // WITH_MASSENTITY_DEBUG

namespace UE::Mass::Debug
{
	struct FScopedRequirementAccessDetector
	{
#if WITH_MASSENTITY_DEBUG
		UE_API FScopedRequirementAccessDetector(const FMassEntityQuery& InQuery);
		UE_API ~FScopedRequirementAccessDetector();

		TSharedPtr<FMassEntityManager> EntityManager;
		const FMassEntityQuery& Query;
#else
		FScopedRequirementAccessDetector(const FMassEntityQuery&)
		{
		}
#endif // WITH_MASSENTITY_DEBUG
	};
} // namespace UE::Mass::Debug

#undef UE_API
