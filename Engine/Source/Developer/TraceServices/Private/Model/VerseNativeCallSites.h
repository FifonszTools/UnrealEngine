// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Misc/Optional.h"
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

	/** Sets the call site of the ">native" leaves that carry this metadata timer id; LeafTimerId is the ">native" timer. */
	void SetCallSiteOfMetadata(uint32 MetadataTimerId, uint32 LeafTimerId, uint32 CallSiteId);

	/** The call site id of a ">native" leaf's metadata timer id, or FVerseSamplePoint::InvalidNativeCallSiteId. */
	uint32 FindCallSiteIdOfMetadata(uint32 MetadataTimerId) const
	{
		const uint32* CallSiteId = CallSiteIdsByMetadata.Find(MetadataTimerId);
		return CallSiteId ? *CallSiteId : FVerseSamplePoint::InvalidNativeCallSiteId;
	}

	/** The ">native" timer whose leaves have call sites; unset until a leaf's metadata is recorded. */
	TOptional<uint32> GetLeafTimerId() const
	{
		return LeafTimerId;
	}

private:
	using FKey = TTuple<uint32, uint32, uint32>; // native timer, caller timer, line

	TArray<FVerseNativeCallSite> CallSites;
	TMap<FKey, uint32> CallSiteIds;
	TMap<uint32, uint32> CallSiteIdsByMetadata;
	TOptional<uint32> LeafTimerId;
};

/**
 * A butterfly's Verse native samples by call site: counted on its ">native" leaf callstack nodes, and merged into the tree rows of
 * their natives (see ITimingProfilerButterfly::GetVerseNativeCallSiteCounts).
 */
class FVerseNativeCallSiteCounts
{
public:
	/** Leaf nodes are the nodes of this ">native" timer; null when no leaf has a call site. */
	explicit FVerseNativeCallSiteCounts(const FTimingProfilerTimer* InLeafTimer = nullptr)
		: LeafTimer(InLeafTimer)
	{
	}

	void AddLeafSample(const FTimingProfilerButterflyNode* Leaf, uint32 CallSiteId);

	/** Adds a leaf node's samples to a tree row. Nothing for other nodes, so tree generation can call it for every node. */
	void MergeLeafIntoRow(const FTimingProfilerButterflyNode* Leaf, const FTimingProfilerButterflyNode* Row);

	/** Valid as long as these counts: a row's counts live on the heap and don't change once its tree is generated. */
	TConstArrayView<FVerseNativeCallSiteSampleCount> GetRowCounts(const FTimingProfilerButterflyNode& Row) const;

private:
	template <typename AllocatorType>
	static void AddSamples(TArray<FVerseNativeCallSiteSampleCount, AllocatorType>& Counts, uint32 CallSiteId, uint32 SampleCount);

	const FTimingProfilerTimer* LeafTimer;
	// A leaf's path fixes its native and caller, so a leaf mostly has one call site.
	TMap<const FTimingProfilerButterflyNode*, TArray<FVerseNativeCallSiteSampleCount, TInlineAllocator<1>>> LeafCounts;
	TMap<const FTimingProfilerButterflyNode*, TArray<FVerseNativeCallSiteSampleCount>> RowCounts;
};

} // namespace TraceServices
