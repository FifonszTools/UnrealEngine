// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuSessionRecords.h"

#include "Algo/BinarySearch.h"
#include "Algo/IsSorted.h"
#include "Algo/Sort.h"
#include "Containers/Set.h"
#include "Misc/AssertionMacros.h"

// The queues with a count above 0, with the count: "GPU0-Graphics0: 12, GPU0-Compute0: 3".
template <typename CountType>
static FString FormatGpuQueueCounts(const FGpuData& GpuData, CountType FGpuDataErrors::* Count)
{
	TArray<FString> Parts;
	for (const FGpuQueueInfo& Queue : GpuData.Queues)
	{
		if (Queue.Errors.*Count > 0)
		{
			Parts.Add(FString::Printf(TEXT("%s: %llu"), *Queue.GetDisplayName(), uint64(Queue.Errors.*Count)));
		}
	}
	return FString::Join(Parts, TEXT(", "));
}

FString FGpuQueueInfo::GetDisplayName() const
{
	return FString::Printf(TEXT("GPU%u-%s%u"), uint32(Gpu), *Name, uint32(Index));
}

EGpuScopeKind FGpuScopeNames::GetKind(uint32 NameId) const
{
	const EGpuScopeKind* Kind = KindByTimerId.Find(Names[NameId].TimerId);
	return Kind ? *Kind : EGpuScopeKind::Normal;
}

bool FGpuScopeNames::IsSceneScope(uint32 NameId) const
{
	return SceneScopeTimerIds.Contains(Names[NameId].TimerId);
}

TArray<FString> FGpuData::MakeLoadWarnings() const
{
	TArray<FString> Warnings;
	// First: a gap is the likely cause of the warnings that follow.
	if (FrameList.FrameRanges.Num() > 1)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: the GPU data is in %d regions with gaps between them (the gpu trace channel was probably turned off during the capture); the incomplete frame next to each gap is left out; trace_gpu_overview lists the regions. Use time windows inside one region: a window across a gap counts the gap as idle time."),
			FrameList.FrameRanges.Num()));
	}
	// The limit of the pass tools.
	if (FrameList.FrameRanges.Num() > 1 && NumBreadcrumbs > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: trace_gpu_pass_summary and trace_gpu_pass_breakdown use only the first region, up to %.3f s: the breadcrumbs after a gap are not reliable, as the scopes that are open at a gap lose their end."),
			FrameList.FrameRanges[0].EndTime));
	}
	if (Errors.NumFrameDecodeFailures > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u work intervals were dropped: no frame number (%s)."),
			Errors.NumFrameDecodeFailures, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumFrameDecodeFailures)));
	}
	if (Errors.NumEndsWithNoOpenScope > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u work end events were dropped: no work interval was open; the queue was declared after its first work, or the begin was not traced (the gpu trace channel was off) (%s)."),
			Errors.NumEndsWithNoOpenScope, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumEndsWithNoOpenScope)));
	}
	if (Errors.NumScopesWithNoMetadata > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u work intervals were dropped: no metadata (%s)."),
			Errors.NumScopesWithNoMetadata, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumScopesWithNoMetadata)));
	}
	if (Errors.NumDroppedOpenScopes > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u work intervals were dropped: the next work interval on the queue began while they were open (%s)."),
			Errors.NumDroppedOpenScopes, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumDroppedOpenScopes)));
	}
	if (Errors.NumOpenAtEnd > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u work intervals were still open at the end of the trace: the frames they belong to are left out, with all their work (%s)."),
			Errors.NumOpenAtEnd, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumOpenAtEnd)));
	}
	if (Errors.NumUnnamedBreadcrumbs > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %llu breadcrumb events have no name: their breadcrumb spec is not in the trace (%s)."),
			Errors.NumUnnamedBreadcrumbs, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumUnnamedBreadcrumbs)));
	}
	if (Errors.NumUndecodedScopeNames > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %llu breadcrumbs have metadata that could not be decoded or stored (%s). They keep their timer name when it is known, or have the name \"(unknown)\". The draw events (MaterialDrawEvent) among them have no material and no mesh: trace_gpu_pass_breakdown puts them in the \"(unknown)\" group."),
			Errors.NumUndecodedScopeNames, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumUndecodedScopeNames)));
	}
	if (Errors.NumRedeclarations > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %u queue declarations with another name were ignored: the first name is kept (%s)."),
			Errors.NumRedeclarations, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumRedeclarations)));
	}
	if (Errors.NumEventsBeforeQueueSpec > 0)
	{
		Warnings.Add(FString::Printf(TEXT("GPU: %llu work, wait and breadcrumb begin and end events were dropped: they came before their queue was declared (%s)."),
			Errors.NumEventsBeforeQueueSpec, *FormatGpuQueueCounts(*this, &FGpuDataErrors::NumEventsBeforeQueueSpec)));
	}
	if (!NumEventsByUndeclaredQueue.IsEmpty())
	{
		TArray<uint32> QueueIds;
		NumEventsByUndeclaredQueue.GetKeys(QueueIds);
		QueueIds.Sort();
		uint64 NumEvents = 0;
		TArray<FString> Parts;
		for (uint32 QueueId : QueueIds)
		{
			const uint64 Count = NumEventsByUndeclaredQueue[QueueId];
			NumEvents += Count;
			Parts.Add(FString::Printf(TEXT("queue id %u: %llu"), QueueId, Count));
		}
		Warnings.Add(FString::Printf(TEXT("GPU: %llu work, wait and breadcrumb begin and end events were dropped: their queue is not declared in the trace (%s)."),
			NumEvents, *FString::Join(Parts, TEXT(", "))));
	}
	// Last: it can refer to the warnings before it.
	FString NoKeptIntervals = MakeNoKeptIntervalsWarning();
	if (!NoKeptIntervals.IsEmpty())
	{
		Warnings.Add(MoveTemp(NoKeptIntervals));
	}
	return Warnings;
}

bool FGpuData::HasGpuWork() const
{
	return NumWorkIntervals > 0;
}

bool FGpuData::HasGpuWait() const
{
	return NumWaitIntervals > 0;
}

bool FGpuData::HasNoGpuScopes() const
{
	return !Queues.IsEmpty() && NumWorkEvents == 0 && NumBreadcrumbs == 0 && Errors.NumEventsBeforeQueueSpec == 0
		&& NumEventsByUndeclaredQueue.IsEmpty();
}

bool FGpuData::HasDroppedGpuEvents() const
{
	return Errors.NumFrameDecodeFailures > 0 || Errors.NumScopesWithNoMetadata > 0 || Errors.NumEndsWithNoOpenScope > 0
		|| Errors.NumEventsBeforeQueueSpec > 0 || !NumEventsByUndeclaredQueue.IsEmpty();
}

FString FGpuData::MakeNoKeptIntervalsWarning() const
{
	const bool bDroppedEvents = HasDroppedGpuEvents();
	if (NumWorkIntervals > 0 || NumWaitIntervals > 0 || (NumFrameZeroIntervals == 0 && !bDroppedEvents))
	{
		return FString();
	}
	const TCHAR* const FrameZeroText = TEXT("Frame 0 is the work before the queue's first frame boundary, or before its second when the trace starts with the engine.");
	if (!bDroppedEvents)
	{
		return FString::Printf(TEXT("GPU: the trace has no GPU times: all its %llu work and wait intervals are in GPU frame 0, which the GPU tools leave out, as it is not one whole frame. %s"),
			NumFrameZeroIntervals, FrameZeroText);
	}
	if (NumFrameZeroIntervals == 0)
	{
		return TEXT("GPU: the trace has no GPU times: no GPU work or wait interval was kept, and GPU events were dropped while loading, as the GPU warnings before this one say.");
	}
	return FString::Printf(TEXT("GPU: the trace has no GPU times: no GPU work or wait interval was kept. %llu work and wait intervals are in GPU frame 0, which the GPU tools leave out, as it is not one whole frame, and GPU events were dropped while loading, as the GPU warnings before this one say. %s"),
		NumFrameZeroIntervals, FrameZeroText);
}

void FGpuData::GetTimeSpan(double& OutStart, double& OutEnd) const
{
	const bool bHasIntervals = NumWorkIntervals + NumWaitIntervals > 0;
	OutStart = bHasIntervals ? EarliestStartTime : 0.0;
	OutEnd = bHasIntervals ? LatestEndTime : 0.0;
}

TArray<FGpuQueueWindowStats> FGpuData::ComputeQueueWindowStats(double StartTime, double EndTime) const
{
	TArray<FGpuQueueWindowStats> Result;
	Result.Reserve(Queues.Num());
	for (const FGpuQueueInfo& Queue : Queues)
	{
		FGpuQueueWindowStats& Stats = Result.AddDefaulted_GetRef();
		const TArray<FGpuWorkInterval>* Intervals = WorkIntervals.Find(Queue.QueueId);
		if (Intervals == nullptr)
		{
			continue;
		}

		TSet<uint32> FramesWithWork;
		for (const FGpuWorkInterval& Interval : *Intervals)
		{
			if (Interval.StartTime < StartTime || Interval.StartTime >= EndTime)
			{
				continue;
			}

			const bool bZeroLength = Interval.EndTime == Interval.StartTime;
			const double Seconds = Interval.EndTime - Interval.StartTime;
			if (Interval.bIsWait)
			{
				Stats.WaitSeconds += Seconds;
				continue;
			}
			++Stats.WorkCount;
			Stats.ZeroLengthWorkCount += bZeroLength ? 1 : 0;
			Stats.BusySeconds += Seconds;
			FramesWithWork.Add(Interval.Frame);
		}
		Stats.NumFramesWithWork = FramesWithWork.Num();
	}
	return Result;
}

void FGpuData::BuildFrames(const TSet<uint32>& InIncompleteFrames)
{
	FrameList.Reset();
	TArray<FGpuFrame>& Frames = FrameList.Frames;
	TArray<FGpuFrameRange>& FrameRanges = FrameList.FrameRanges;
	TArray<FGpuFrameQueueValues>& FrameQueues = FrameList.FrameQueues;

	// The GpuWork and GpuWait intervals of all queues, sorted by frame then start: each frame is one run.
	struct FFrameItem
	{
		uint32 Frame;
		bool bIsWait;
		bool bIsGraphics;
		bool bIsStartQueue;
		uint8 Gpu;
		double StartTime;
		double EndTime;
	};
	TArray64<FFrameItem> Items;
	Items.Reserve(static_cast<int64>(NumWorkIntervals + NumWaitIntervals));
	int32 NumGpus = 0;
	for (const FGpuQueueInfo& Queue : Queues)
	{
		NumGpus = FMath::Max(NumGpus, Queue.Gpu + 1);
		if (const TArray<FGpuWorkInterval>* Intervals = WorkIntervals.Find(Queue.QueueId))
		{
			for (const FGpuWorkInterval& Interval : *Intervals)
			{
				Items.Add({ Interval.Frame, Interval.bIsWait, Queue.IsGraphics(), Queue.IsFrameStartQueue(), Queue.Gpu, Interval.StartTime, Interval.EndTime });
			}
		}
	}
	Algo::Sort(Items, [](const FFrameItem& A, const FFrameItem& B)
	{
		return A.Frame != B.Frame ? A.Frame < B.Frame : A.StartTime < B.StartTime;
	});

	// One frame per run. On each GPU, the GPU time starts from its first Graphics GpuWork, to make the GPU frame time
	// consistent with the engine. On a GPU with no Graphics GpuWork in the frame, all its work counts, as the engine
	// computes it.
	constexpr double NoStart = FGpuFrameStarts::NoStart;
	TArray<double> GpuStarts;              // per GPU index
	TArray<TPair<double, double>> Counted; // the run's GpuWork after the cut
	for (int64 RunStart = 0; RunStart < Items.Num();)
	{
		int64 RunEnd = RunStart + 1;
		while (RunEnd < Items.Num() && Items[RunEnd].Frame == Items[RunStart].Frame)
		{
			++RunEnd;
		}

		FGpuFrame& Frame = Frames.AddDefaulted_GetRef();
		Frame.Frame = Items[RunStart].Frame;
		Frame.LastWorkEnd = std::numeric_limits<double>::lowest();
		double LastWaitEnd = std::numeric_limits<double>::lowest();
		FGpuFrameStarts Starts;
		GpuStarts.Init(NoStart, NumGpus);
		for (int64 Index = RunStart; Index < RunEnd; ++Index)
		{
			const FFrameItem& Item = Items[Index];
			Starts.Add(Item.StartTime, Item.bIsWait, Item.bIsStartQueue);
			if (Item.bIsWait)
			{
				LastWaitEnd = FMath::Max(LastWaitEnd, Item.EndTime);
			}
			else
			{
				Frame.LastWorkEnd = FMath::Max(Frame.LastWorkEnd, Item.EndTime);
				if (Item.bIsGraphics && GpuStarts[Item.Gpu] == NoStart)
				{
					GpuStarts[Item.Gpu] = Item.StartTime;
				}
			}
		}
		// A frame with only GpuWait intervals ends at its last wait.
		if (Frame.LastWorkEnd == std::numeric_limits<double>::lowest())
		{
			Frame.LastWorkEnd = LastWaitEnd;
		}
		Frame.StartTime = Starts.GetStart();
		Frame.FirstItemStart = Starts.FirstStart;

		Counted.Reset();
		for (int64 Index = RunStart; Index < RunEnd; ++Index)
		{
			const FFrameItem& Item = Items[Index];
			const double Cut = GpuStarts[Item.Gpu];
			if (Item.bIsWait || (!Item.bIsGraphics && Cut != NoStart && Item.EndTime <= Cut))
			{
				continue;
			}
			const double Start = Item.bIsGraphics || Cut == NoStart ? Item.StartTime : FMath::Max(Item.StartTime, Cut);
			Counted.Emplace(Start, Item.EndTime);
		}
		// With one cut time the starts keep their order; with a cut per GPU they can lose it.
		if (!Algo::IsSortedBy(Counted, &TPair<double, double>::Key))
		{
			Algo::SortBy(Counted, &TPair<double, double>::Key);
		}
		// Counted is empty with only GpuWait intervals: the union is 0.
		if (!Counted.IsEmpty())
		{
			double MergeStart = Counted[0].Key;
			double MergeEnd = Counted[0].Value;
			for (int32 Index = 1; Index < Counted.Num(); ++Index)
			{
				if (Counted[Index].Key > MergeEnd)
				{
					Frame.UnionSeconds += MergeEnd - MergeStart;
					MergeStart = Counted[Index].Key;
				}
				MergeEnd = FMath::Max(MergeEnd, Counted[Index].Value);
			}
			Frame.UnionSeconds += MergeEnd - MergeStart;
		}
		RunStart = RunEnd;
	}
	Items.Empty();

	// A frame that lost all its intervals is not in Frames: it is added for the jumps in the frame numbers, then removed.
	TArray<FGpuFrame> LostFrames;
	for (const uint32 Lost : InIncompleteFrames)
	{
		// Frames is in frame number order here.
		if (Algo::BinarySearchBy(Frames, Lost, &FGpuFrame::Frame) == INDEX_NONE)
		{
			LostFrames.AddDefaulted_GetRef().Frame = Lost;
		}
	}
	if (!LostFrames.IsEmpty())
	{
		Frames.Append(LostFrames);
		Algo::SortBy(Frames, &FGpuFrame::Frame);
	}

	// Incomplete frames lost work, so they are removed with all their intervals: the frame before each jump in the frame
	// numbers, the last frame, and the frames that lost a scope while loading. Their intervals are removed after the idle
	// time.
	TSet<uint32> IncompleteFrameNumbers;
	if (!Frames.IsEmpty())
	{
		for (int32 FrameIndex = 1; FrameIndex < Frames.Num(); ++FrameIndex)
		{
			const uint32 FrameBefore = Frames[FrameIndex - 1].Frame;
			if (Frames[FrameIndex].Frame - FrameBefore > 1)
			{
				IncompleteFrameNumbers.Add(FrameBefore);
			}
		}
		IncompleteFrameNumbers.Add(Frames.Last().Frame);
		IncompleteFrameNumbers.Append(InIncompleteFrames);
		NumIncompleteFrames = Frames.RemoveAll([&IncompleteFrameNumbers](const FGpuFrame& Frame)
		{
			return IncompleteFrameNumbers.Contains(Frame.Frame);
		});
	}

	// The starts on one queue follow the frame numbers. A frame with no item on the frame start queue starts when the frame
	// before it ends (with no frame number just before it: at its earliest item), but not after the next start: its span
	// can be 0. The Max keeps the starts in frame number order, also for a start queue whose times go back.
	double PreviousStart = std::numeric_limits<double>::lowest();
	int32 NextWithStart = 0; // the next frame with a start from the frame start queue
	for (int32 FrameIndex = 0; FrameIndex < Frames.Num(); ++FrameIndex)
	{
		FGpuFrame& Frame = Frames[FrameIndex];
		if (Frame.StartTime == NoStart)
		{
			NextWithStart = FMath::Max(NextWithStart, FrameIndex + 1);
			while (NextWithStart < Frames.Num() && Frames[NextWithStart].StartTime == NoStart)
			{
				++NextWithStart;
			}
			const double NextStart = NextWithStart < Frames.Num() ? Frames[NextWithStart].StartTime : NoStart;
			const bool bAfterFrameBefore = FrameIndex > 0 && Frames[FrameIndex - 1].Frame + 1 == Frame.Frame;
			const double PreviousEnd = bAfterFrameBefore ? Frames[FrameIndex - 1].LastWorkEnd : Frame.FirstItemStart;
			Frame.StartTime = FMath::Min(PreviousEnd, NextStart);
		}
		Frame.StartTime = FMath::Max(Frame.StartTime, PreviousStart);
		PreviousStart = Frame.StartTime;
	}

	// A span ends at the next frame's start. The last frame of a range ends at its last work end, but not before its start,
	// which can come from the frame before it, and not after the next frame's start.
	for (int32 FrameIndex = 0; FrameIndex < Frames.Num(); ++FrameIndex)
	{
		FGpuFrame& Frame = Frames[FrameIndex];
		const bool bIsLast = FrameIndex + 1 == Frames.Num();
		const double NextStart = bIsLast ? std::numeric_limits<double>::max() : Frames[FrameIndex + 1].StartTime;
		const bool bHasNext = !bIsLast && Frames[FrameIndex + 1].Frame == Frame.Frame + 1;
		Frame.SpanEnd = bHasNext ? NextStart : FMath::Max(Frame.StartTime, FMath::Min(Frame.LastWorkEnd, NextStart));
	}

	// Idle time: the span minus the time when any queue runs GpuWork, of any frame. A frame's work can run in the next
	// frame's span (async compute), so this is not the span minus the frame's own union. The frames are in start order and
	// the busy runs come in time order, so one pass over both is enough. It runs before the intervals of the incomplete
	// frames are removed: their work ran, so it is not idle time in the frames around them.
	for (int32 FrameIndex = 0; FrameIndex < Frames.Num(); ++FrameIndex)
	{
		Frames[FrameIndex].IdleSeconds = FrameList.GetFrameSpanSeconds(FrameIndex);
	}
	int32 FirstOpenFrame = 0;
	auto RemoveBusyTime = [&Frames, &FirstOpenFrame](double BusyStart, double BusyEnd)
	{
		while (FirstOpenFrame < Frames.Num() && Frames[FirstOpenFrame].SpanEnd <= BusyStart)
		{
			++FirstOpenFrame;
		}
		for (int32 FrameIndex = FirstOpenFrame; FrameIndex < Frames.Num() && Frames[FrameIndex].StartTime < BusyEnd; ++FrameIndex)
		{
			const double OverlapStart = FMath::Max(BusyStart, Frames[FrameIndex].StartTime);
			const double OverlapEnd = FMath::Min(BusyEnd, Frames[FrameIndex].SpanEnd);
			Frames[FrameIndex].IdleSeconds -= FMath::Max(0.0, OverlapEnd - OverlapStart);
		}
	};

	// The busy runs: the GpuWork of all queues merged in start order. A queue's intervals are stored when they end,
	// which is their start order when the queue has no nested work. The order is checked, not assumed: a queue out of
	// order is sorted.
	TArray<TConstArrayView<FGpuWorkInterval>> QueueIntervals;
	for (const FGpuQueueInfo& Queue : Queues)
	{
		if (TArray<FGpuWorkInterval>* Intervals = WorkIntervals.Find(Queue.QueueId))
		{
			if (!Algo::IsSortedBy(*Intervals, &FGpuWorkInterval::StartTime))
			{
				Algo::SortBy(*Intervals, &FGpuWorkInterval::StartTime);
			}
			QueueIntervals.Add(*Intervals);
		}
	}
	TArray<int32> NextIndexes;
	NextIndexes.SetNumZeroed(QueueIntervals.Num());
	bool bHasBusy = false;
	double BusyStart = 0.0;
	double BusyEnd = 0.0;
	for (;;)
	{
		// The GpuWork interval with the earliest start among the next ones of each queue
		const FGpuWorkInterval* Item = nullptr;
		int32 ItemQueue = INDEX_NONE;
		for (int32 QueueIndex = 0; QueueIndex < QueueIntervals.Num(); ++QueueIndex)
		{
			const TConstArrayView<FGpuWorkInterval> Intervals = QueueIntervals[QueueIndex];
			int32& Next = NextIndexes[QueueIndex];
			while (Next < Intervals.Num() && Intervals[Next].bIsWait)
			{
				++Next;
			}
			if (Next < Intervals.Num() && (!Item || Intervals[Next].StartTime < Item->StartTime))
			{
				Item = &Intervals[Next];
				ItemQueue = QueueIndex;
			}
		}
		if (!Item)
		{
			break;
		}
		++NextIndexes[ItemQueue];

		if (bHasBusy && Item->StartTime <= BusyEnd)
		{
			BusyEnd = FMath::Max(BusyEnd, Item->EndTime);
			continue;
		}
		if (bHasBusy)
		{
			RemoveBusyTime(BusyStart, BusyEnd);
		}
		bHasBusy = true;
		BusyStart = Item->StartTime;
		BusyEnd = Item->EndTime;
	}
	if (bHasBusy)
	{
		RemoveBusyTime(BusyStart, BusyEnd);
	}

	if (!IncompleteFrameNumbers.IsEmpty())
	{
		// The whole-trace values describe the intervals kept: they are counted again, as the earliest start and the latest
		// end cannot be updated by removing intervals.
		NumWorkIntervals = 0;
		NumWaitIntervals = 0;
		NumIncompleteFrameIntervals = 0;
		EarliestStartTime = std::numeric_limits<double>::max();
		LatestEndTime = std::numeric_limits<double>::lowest();
		for (TPair<uint32, TArray<FGpuWorkInterval>>& Pair : WorkIntervals)
		{
			NumIncompleteFrameIntervals += Pair.Value.RemoveAll([&IncompleteFrameNumbers](const FGpuWorkInterval& Interval)
			{
				return IncompleteFrameNumbers.Contains(Interval.Frame);
			});
			for (const FGpuWorkInterval& Interval : Pair.Value)
			{
				NumWorkIntervals += Interval.bIsWait ? 0 : 1;
				NumWaitIntervals += Interval.bIsWait ? 1 : 0;
				EarliestStartTime = FMath::Min(EarliestStartTime, Interval.StartTime);
				LatestEndTime = FMath::Max(LatestEndTime, Interval.EndTime);
			}
		}
	}

	// The frame ranges: the runs of consecutive numbers of the frames kept.
	for (int32 FrameIndex = 0; FrameIndex < Frames.Num(); ++FrameIndex)
	{
		const FGpuFrame& Frame = Frames[FrameIndex];
		if (!FrameRanges.IsEmpty() && Frame.Frame == FrameRanges.Last().StartFrame + uint32(FrameRanges.Last().NumFrames))
		{
			FGpuFrameRange& Range = FrameRanges.Last();
			Range.EndTime = Frame.SpanEnd;
			++Range.NumFrames;
		}
		else
		{
			FrameRanges.Add({ Frame.StartTime, Frame.SpanEnd, Frame.Frame, 1, FrameIndex });
		}
	}

	// The per-queue values, in the Frames order.
	FrameList.NumQueues = Queues.Num();
	FrameQueues.SetNum(Frames.Num() * FrameList.NumQueues);
	for (int32 QueueIndex = 0; QueueIndex < FrameList.NumQueues; ++QueueIndex)
	{
		if (const TArray<FGpuWorkInterval>* Intervals = WorkIntervals.Find(Queues[QueueIndex].QueueId))
		{
			for (const FGpuWorkInterval& Interval : *Intervals)
			{
				const int32 FrameIndex = FrameList.FindFrame(Interval.Frame);
				if (!ensure(FrameIndex != INDEX_NONE))
				{
					continue;
				}
				FGpuFrameQueueValues& Values = FrameQueues[FrameIndex * FrameList.NumQueues + QueueIndex];
				const double Seconds = Interval.EndTime - Interval.StartTime;
				if (Interval.bIsWait)
				{
					Values.WaitSeconds += Seconds;
				}
				else
				{
					Values.BusySeconds += Seconds;
					Values.bHasWork = true;
				}
			}
		}
	}
}

void FGpuFrames::Reset()
{
	Frames.Reset();
	FrameRanges.Reset();
	FrameQueues.Reset();
	NumQueues = 0;
}

int32 FGpuFrames::FindFrame(uint32 FrameNumber) const
{
	// The last range that starts at or before the frame number
	const int32 RangeIndex = Algo::UpperBoundBy(FrameRanges, FrameNumber, &FGpuFrameRange::StartFrame) - 1;
	if (RangeIndex < 0)
	{
		return INDEX_NONE;
	}
	const FGpuFrameRange& Range = FrameRanges[RangeIndex];
	const uint32 Offset = FrameNumber - Range.StartFrame;
	return Offset < uint32(Range.NumFrames) ? Range.FirstIndex + int32(Offset) : INDEX_NONE;
}

const FGpuFrameQueueValues& FGpuFrames::GetFrameQueue(int32 FrameIndex, int32 QueueIndex) const
{
	return FrameQueues[FrameIndex * NumQueues + QueueIndex];
}

double FGpuFrames::GetFrameSpanSeconds(int32 FrameIndex) const
{
	const FGpuFrame& Frame = Frames[FrameIndex];
	return Frame.SpanEnd - Frame.StartTime;
}

double FGpuFrames::GetFrameMaxQueueBusySeconds(int32 FrameIndex) const
{
	double MaxBusySeconds = 0.0;
	for (int32 QueueIndex = 0; QueueIndex < NumQueues; ++QueueIndex)
	{
		MaxBusySeconds = FMath::Max(MaxBusySeconds, GetFrameQueue(FrameIndex, QueueIndex).BusySeconds);
	}
	return MaxBusySeconds;
}

void FGpuFrames::GetFrameIndexRange(double StartTime, double EndTime, int32& OutBegin, int32& OutEnd) const
{
	// Frames is in StartTime order too, so the frames in the range are next to each other.
	OutBegin = StartTime >= 0.0 ? Algo::LowerBoundBy(Frames, StartTime, &FGpuFrame::StartTime) : 0;
	OutEnd = EndTime >= 0.0 ? Algo::LowerBoundBy(Frames, EndTime, &FGpuFrame::StartTime) : Frames.Num();
	OutEnd = FMath::Max(OutBegin, OutEnd);
}

FGpuFrameSummary FGpuFrames::ComputeFrameSummary(double StartTime, double EndTime, double BudgetMs, int32 TopN) const
{
	int32 FirstFrame = 0;
	int32 EndFrame = 0;
	GetFrameIndexRange(StartTime, EndTime, FirstFrame, EndFrame);

	FGpuFrameSummary Summary;
	Summary.FirstFrame = FirstFrame;
	Summary.NumFrames = EndFrame - FirstFrame;
	Summary.GpuTimeMs.Reserve(Summary.NumFrames);
	Summary.MaxQueueBusyMs.Reserve(Summary.NumFrames);
	Summary.IdleMs.Reserve(Summary.NumFrames);
	Summary.WorstFrames.Reserve(Summary.NumFrames);
	Summary.Queues.SetNum(NumQueues);
	for (FGpuFrameSummary::FQueue& Queue : Summary.Queues)
	{
		Queue.BusyMs.Reserve(Summary.NumFrames);
		Queue.WaitMs.Reserve(Summary.NumFrames);
	}

	for (int32 FrameIndex = FirstFrame; FrameIndex < FirstFrame + Summary.NumFrames; ++FrameIndex)
	{
		const FGpuFrame& Frame = Frames[FrameIndex];
		const double GpuTimeMs = Frame.UnionSeconds * 1000.0;
		const double MaxQueueBusyMs = GetFrameMaxQueueBusySeconds(FrameIndex) * 1000.0;
		Summary.GpuTimeMs.Add(GpuTimeMs);
		Summary.MaxQueueBusyMs.Add(MaxQueueBusyMs);
		// The subtractions of the busy times can leave a tiny negative rest.
		Summary.IdleMs.Add(FMath::Max(0.0, Frame.IdleSeconds) * 1000.0);
		Summary.OverBudgetCount += GpuTimeMs > BudgetMs ? 1 : 0;
		Summary.MaxQueueOverBudgetCount += MaxQueueBusyMs > BudgetMs ? 1 : 0;
		Summary.WorstFrames.Add(FrameIndex);

		for (int32 QueueIndex = 0; QueueIndex < NumQueues; ++QueueIndex)
		{
			const FGpuFrameQueueValues& Values = GetFrameQueue(FrameIndex, QueueIndex);
			FGpuFrameSummary::FQueue& Queue = Summary.Queues[QueueIndex];
			Queue.BusyMs.Add(Values.BusySeconds * 1000.0);
			Queue.WaitMs.Add(Values.WaitSeconds * 1000.0);
			Queue.NumFramesWithWork += Values.bHasWork ? 1 : 0;
		}
	}

	Summary.GpuTimeMs.Sort();
	Summary.MaxQueueBusyMs.Sort();
	Summary.IdleMs.Sort();
	for (FGpuFrameSummary::FQueue& Queue : Summary.Queues)
	{
		Queue.BusyMs.Sort();
		Queue.WaitMs.Sort();
	}

	Algo::Sort(Summary.WorstFrames, [this](int32 A, int32 B)
	{
		const FGpuFrame& FrameA = Frames[A];
		const FGpuFrame& FrameB = Frames[B];
		return FrameA.UnionSeconds != FrameB.UnionSeconds ? FrameA.UnionSeconds > FrameB.UnionSeconds : FrameA.Frame < FrameB.Frame;
	});
	Summary.WorstFrames.SetNum(FMath::Clamp(TopN, 0, Summary.WorstFrames.Num()));

	return Summary;
}
