// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Templates/Tuple.h"

// TraceServices
#include "Common/PagedArray.h"
#include "TraceServices/Model/TimingProfiler.h"

namespace TraceServices
{

/** The distinct native call sites of a session; sample points refer to them by id. */
class FVerseNativeCallSites
{
public:
	uint32 FindOrAdd(const FVerseNativeCallSite& CallSite);

	uint32 Num() const
	{
		return static_cast<uint32>(CallSites.Num());
	}

	const FVerseNativeCallSite* Find(uint32 CallSiteId) const
	{
		return CallSiteId < Num() ? &CallSites[CallSiteId] : nullptr;
	}

	/** See ITimingProfilerProvider::CountVerseNativeCallSamples. SamplePoints are sorted by time. */
	void CountSamples(const TPagedArray<FVerseSamplePoint>& SamplePoints, double StartTime, double EndTime, TArray<uint32>& OutCounts) const;

private:
	using FKey = TTuple<uint32, uint32, uint32>; // native timer, caller timer, line

	TArray<FVerseNativeCallSite> CallSites;
	TMap<FKey, uint32> CallSiteIds;
};

} // namespace TraceServices
