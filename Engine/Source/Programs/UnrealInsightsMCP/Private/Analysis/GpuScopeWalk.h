// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Tuple.h"

#include "GpuSessionRecords.h"

/**
 * Reading the breadcrumb scopes of a GPU queue over a range of GPU frames, for the GPU pass tools.
 */

/**
 * Walks the breadcrumb records of one queue whose GPU frame is in [FrameBegin, FrameEnd), in begin order, and the
 * subtrees of these records. The visitor gets each record with the state it returned for the parent, and returns
 * the state of the record:
 *   StateType Visit(int32 Index, const FGpuBreadcrumb& Record, int32 FrameIndex, const StateType* ParentState)
 * FrameIndex is the FGpuFrames::Frames index of the record's GPU frame, or INDEX_NONE when that frame is not in the
 * range: such records are visited too when they are between or under records of the range, so a visitor can count
 * the children of a scope in any frame. ParentState is nullptr for a root.
 */
template <typename StateType, typename VisitorType>
void WalkGpuScopes(const FGpuData& GpuData, uint32 QueueId, int32 FrameBegin, int32 FrameEnd, VisitorType&& Visit)
{
	const FGpuBreadcrumbRecords* Records = GpuData.Breadcrumbs.Find(QueueId);
	const TArray<FGpuBreadcrumbFrame>* Runs = GpuData.BreadcrumbFrames.Find(QueueId);
	if (!Records || !Runs || FrameBegin >= FrameEnd)
	{
		return;
	}

	// The frame index of each run, and the records from the first to the last run in the range.
	TArray<int32> RunFrames;
	RunFrames.Reserve(Runs->Num());
	int32 First = INDEX_NONE;
	int32 Last = INDEX_NONE;
	for (int32 RunIndex = 0; RunIndex < Runs->Num(); ++RunIndex)
	{
		const int32 FrameIndex = GpuData.FrameList.FindFrame((*Runs)[RunIndex].Frame);
		const bool bIn = FrameIndex >= FrameBegin && FrameIndex < FrameEnd;
		RunFrames.Add(bIn ? FrameIndex : INDEX_NONE);
		First = (bIn && First == INDEX_NONE) ? RunIndex : First;
		Last = bIn ? RunIndex : Last;
	}
	if (First == INDEX_NONE)
	{
		return;
	}
	const int32 BeginRecord = (*Runs)[First].FirstRecord;
	const int32 EndRecord = Last + 1 < Runs->Num() ? (*Runs)[Last + 1].FirstRecord : Records->Num();

	// The stack starts with the ancestors of the first record. They began in earlier frames, so they are visited as
	// records outside the frames of the walk, from the root down.
	TArray<int32> Ancestors;
	for (int32 Parent = (*Records)[BeginRecord].ParentIndex; Parent != INDEX_NONE; Parent = (*Records)[Parent].ParentIndex)
	{
		Ancestors.Add(Parent);
	}
	TArray<TPair<int32, StateType>> Stack;
	for (int32 AncestorIndex = Ancestors.Num() - 1; AncestorIndex >= 0; --AncestorIndex)
	{
		const int32 Index = Ancestors[AncestorIndex];
		const StateType* ParentState = Stack.IsEmpty() ? nullptr : &Stack.Last().Value;
		Stack.Push({ Index, Visit(Index, (*Records)[Index], INDEX_NONE, ParentState) });
	}

	int32 Run = First;
	for (int32 Index = BeginRecord; Index < Records->Num(); ++Index)
	{
		const FGpuBreadcrumb& Record = (*Records)[Index];
		while (!Stack.IsEmpty() && Stack.Last().Key != Record.ParentIndex)
		{
			Stack.Pop(EAllowShrinking::No);
		}
		// After the last run, only the subtrees of records that began in the range are left.
		if (Index >= EndRecord && (Stack.IsEmpty() || Stack.Last().Key < BeginRecord))
		{
			break;
		}
		while (Run + 1 < Runs->Num() && (*Runs)[Run + 1].FirstRecord <= Index)
		{
			++Run;
		}
		const StateType* ParentState = Stack.IsEmpty() ? nullptr : &Stack.Last().Value;
		Stack.Push({ Index, Visit(Index, Record, RunFrames[Run], ParentState) });
	}
}

// Sums the GpuWork and GpuWait time inside scopes of one queue, for scopes given in start order.
class FGpuIntervalCursor
{
public:
	// InIntervals: the work intervals of the queue, in start order, or nullptr.
	explicit FGpuIntervalCursor(const TArray<FGpuWorkInterval>* InIntervals)
		: Intervals(InIntervals)
	{
	}

	void AddOverlap(double StartTime, double EndTime, double& InOutBusySeconds, double& InOutWaitSeconds)
	{
		if (!Intervals)
		{
			return;
		}
		while (Next < Intervals->Num() && (*Intervals)[Next].EndTime <= StartTime)
		{
			++Next;
		}
		for (int32 Index = Next; Index < Intervals->Num() && (*Intervals)[Index].StartTime < EndTime; ++Index)
		{
			const FGpuWorkInterval& Interval = (*Intervals)[Index];
			const double Overlap = FMath::Min(EndTime, Interval.EndTime) - FMath::Max(StartTime, Interval.StartTime);
			(Interval.bIsWait ? InOutWaitSeconds : InOutBusySeconds) += FMath::Max(0.0, Overlap);
		}
	}

private:
	const TArray<FGpuWorkInterval>* Intervals;
	int32 Next = 0;
};

// The time per frame of a row: the number of frames, and the smallest and largest time in one frame. The time of a
// frame is the sum of the row's instances in it.
struct FGpuTimePerFrame
{
	int32 NumFrames = 0;
	double MinSeconds = 0.0; // the smallest time in one frame
	double MaxSeconds = 0.0; // the largest time in one frame

	// Adds an instance. The frame index must not go down between calls.
	void Add(int32 FrameIndex, double Seconds)
	{
		ensure(FrameIndex >= CurrentFrame);
		if (FrameIndex != CurrentFrame)
		{
			CloseFrame();
			CurrentFrame = FrameIndex;
			CurrentSeconds = 0.0;
		}
		CurrentSeconds += Seconds;
	}

	// Counts the last frame. Call once, after the walk.
	void CloseFrame()
	{
		if (CurrentFrame != INDEX_NONE)
		{
			MinSeconds = NumFrames == 0 ? CurrentSeconds : FMath::Min(MinSeconds, CurrentSeconds);
			MaxSeconds = FMath::Max(MaxSeconds, CurrentSeconds);
			++NumFrames;
			CurrentFrame = INDEX_NONE;
		}
	}

private:
	int32 CurrentFrame = INDEX_NONE;
	double CurrentSeconds = 0.0;
};

// One row of a queue, a pass or a scope outside the pass parents: the instances with one display name
struct FGpuPassRow
{
	uint32 DisplayId = 0; // index into FGpuScopeNames::DisplayNames
	double TotalSeconds = 0.0;
	double BusySeconds = 0.0; // overlap with the GpuWork of the queue
	double WaitSeconds = 0.0; // overlap with the GpuWait of the queue
	uint64 DrawCount = 0;     // draws under the instances, in any frame
	FGpuTimePerFrame TimePerFrame;
};

// The passes of one queue over a range of GPU frames, for trace_gpu_pass_summary
struct FGpuPassQueueSummary
{
	TArray<FGpuPassRow> Rows;        // the rows that match the filter, sorted by time, then by name
	TArray<FGpuPassRow> OutsideRows; // the same for the scopes outside the pass parents
	bool bHasScopes = false;         // a breadcrumb in the frames of the range
};

// The passes of the queue whose GPU frame is in [FrameBegin, FrameEnd), FGpuFrames::Frames indexes. A pass is a child of
// the queue's pass parent (FGpuQueueInfo::PassParentTimerIds), seen through the wrappers: scopes with a timer name
// that starts with ParallelDraw, and RDGEvent scopes with a pass inside. A scope outside the pass parents is the
// highest scope that is not under a pass parent and has none inside; a Frame breadcrumb is never one. A draw is
// never a pass or a scope outside. Filter: only the rows whose display name holds this text, with no case
// difference; empty for all.
FGpuPassQueueSummary ComputePassSummary(const FGpuData& GpuData, int32 QueueIndex, int32 FrameBegin, int32 FrameEnd, const FString& Filter);
