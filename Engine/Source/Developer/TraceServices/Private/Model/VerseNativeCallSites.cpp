// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Model/VerseNativeCallSites.h"

namespace TraceServices
{

uint32 FVerseNativeCallSites::FindOrAdd(const FVerseNativeCallSite& CallSite)
{
	const FKey Key(CallSite.NativeTimerId, CallSite.CallerTimerId, CallSite.Line);
	if (const uint32* Id = CallSiteIds.Find(Key))
	{
		return *Id;
	}

	const uint32 Id = static_cast<uint32>(CallSites.Add(CallSite));
	CallSiteIds.Add(Key, Id);
	return Id;
}

void FVerseNativeCallSites::CountSamples(const TPagedArray<FVerseSamplePoint>& SamplePoints, double StartTime, double EndTime, TArray<uint32>& OutCounts) const
{
	OutCounts.Reset();
	OutCounts.SetNumZeroed(CallSites.Num());
	if (StartTime >= EndTime)
	{
		return;
	}

	const uint64 FirstIndex = PagedArrayAlgo::UpperBoundBy(SamplePoints, StartTime, &FVerseSamplePoint::Time);
	if (FirstIndex >= SamplePoints.Num())
	{
		return;
	}

	for (auto It = SamplePoints.GetIteratorFromItem(FirstIndex); It; ++It)
	{
		const FVerseSamplePoint& SamplePoint = *It.GetCurrentItem();
		if (SamplePoint.Time > EndTime)
		{
			break;
		}
		if (SamplePoint.NativeCallSiteId < static_cast<uint32>(OutCounts.Num()))
		{
			++OutCounts[SamplePoint.NativeCallSiteId];
		}
	}
}

void FVerseNativeCallSites::SetCallSiteOfMetadata(uint32 MetadataTimerId, uint32 InLeafTimerId, uint32 CallSiteId)
{
	// The butterfly finds the leaves by this one timer.
	ensure(!LeafTimerId.IsSet() || *LeafTimerId == InLeafTimerId);
	LeafTimerId = InLeafTimerId;
	CallSiteIdsByMetadata.Add(MetadataTimerId, CallSiteId);
}

template <typename AllocatorType>
void FVerseNativeCallSiteCounts::AddSamples(TArray<FVerseNativeCallSiteSampleCount, AllocatorType>& Counts, uint32 CallSiteId, uint32 SampleCount)
{
	for (FVerseNativeCallSiteSampleCount& Count : Counts)
	{
		if (Count.CallSiteId == CallSiteId)
		{
			Count.SampleCount += SampleCount;
			return;
		}
	}
	Counts.Add(FVerseNativeCallSiteSampleCount{ .CallSiteId = CallSiteId, .SampleCount = SampleCount });
}

void FVerseNativeCallSiteCounts::AddLeafSample(const FTimingProfilerButterflyNode* Leaf, uint32 CallSiteId)
{
	AddSamples(LeafCounts.FindOrAdd(Leaf), CallSiteId, 1);
}

void FVerseNativeCallSiteCounts::MergeLeafIntoRow(const FTimingProfilerButterflyNode* Leaf, const FTimingProfilerButterflyNode* Row)
{
	if (Leaf->Timer != LeafTimer)
	{
		return;
	}

	if (const TArray<FVerseNativeCallSiteSampleCount, TInlineAllocator<1>>* Counts = LeafCounts.Find(Leaf))
	{
		TArray<FVerseNativeCallSiteSampleCount>& Merged = RowCounts.FindOrAdd(Row);
		for (const FVerseNativeCallSiteSampleCount& Count : *Counts)
		{
			AddSamples(Merged, Count.CallSiteId, Count.SampleCount);
		}
	}
}

TConstArrayView<FVerseNativeCallSiteSampleCount> FVerseNativeCallSiteCounts::GetRowCounts(const FTimingProfilerButterflyNode& Row) const
{
	const TArray<FVerseNativeCallSiteSampleCount>* Counts = RowCounts.Find(&Row);
	return Counts ? TConstArrayView<FVerseNativeCallSiteSampleCount>(*Counts) : TConstArrayView<FVerseNativeCallSiteSampleCount>();
}

} // namespace TraceServices
