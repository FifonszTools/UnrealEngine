// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryTraceModel.h"

#include "Algo/BinarySearch.h"
#include "Math/UnrealMathUtility.h"

double FQueryExecution::GetActiveTime() const
{
	double ActiveTime = 0.0;
	for (const FQueryActiveSpan& Span : ActiveSpans)
	{
		ActiveTime += Span.EndTime - Span.StartTime;
	}
	return ActiveTime;
}

void FQueryTraceModel::SeeTime(double Time)
{
	if (!bSeenTime)
	{
		bSeenTime = true;
		StartTime = Time;
		EndTime = Time;
	}
	StartTime = FMath::Min(StartTime, Time);
	EndTime = FMath::Max(EndTime, Time);
}

void FQueryCountSeries::Add(double Time, int32 Delta)
{
	const int32 Count = (Samples.IsEmpty() ? 0 : Samples.Last().Count) + Delta;
	if (!Samples.IsEmpty() && Samples.Last().Time == Time)
	{
		Samples.Last().Count = Count;
	}
	else
	{
		Samples.Add(FQueryCountSample{Time, Count});
	}
	MaxCount = FMath::Max(MaxCount, Count);
}

int32 FQueryCountSeries::GetCountAt(double Time) const
{
	const int32 Index = Algo::UpperBoundBy(Samples, Time, &FQueryCountSample::Time);
	return Index > 0 ? Samples[Index - 1].Count : 0;
}

void FQueryTraceModel::SetReady(double Time, uint64 ExecutionId, bool bReady)
{
	if (bReady != ReadyExecutions.Contains(ExecutionId))
	{
		if (bReady)
		{
			ReadyExecutions.Add(ExecutionId);
		}
		else
		{
			ReadyExecutions.Remove(ExecutionId);
		}
		ReadyCounts.Add(Time, bReady ? 1 : -1);
	}
}

FQueryExecution* FQueryTraceModel::FindLive(uint64 ExecutionId)
{
	const int32* Index = LiveExecutions.Find(ExecutionId);
	return Index != nullptr ? &Executions[*Index] : nullptr;
}

void FQueryTraceModel::StartExecution(double Time, uint64 ExecutionId, FAnsiStringView QueryName)
{
	SeeTime(Time);

	// A trace that lost the end of an execution can give its id to the next
	EndExecution(Time, ExecutionId);

	const FString Name(QueryName);
	int32 NameIndex;
	if (const int32* Found = NameIndices.Find(Name))
	{
		NameIndex = *Found;
	}
	else
	{
		NameIndex = QueryNames.Add(Name);
		NameIndices.Add(Name, NameIndex);
	}

	QueuedExecutions.Add(ExecutionId, FQueuedExecution{NameIndex, Time});
	ExecutionCounts.Add(Time, 1);
	SetReady(Time, ExecutionId, true);
}

void FQueryTraceModel::ResumeExecution(double Time, uint64 ExecutionId)
{
	SeeTime(Time);

	FQueuedExecution Queued;
	if (QueuedExecutions.RemoveAndCopyValue(ExecutionId, Queued))
	{
		int32 Row = RowsInUse.Find(false);
		if (Row == INDEX_NONE)
		{
			Row = RowsInUse.Add(false);
			Rows.AddDefaulted();
		}
		RowsInUse[Row] = true;

		const int32 ExecutionIndex = Executions.AddDefaulted();
		FQueryExecution& Execution = Executions[ExecutionIndex];
		Execution.NameIndex = Queued.NameIndex;
		Execution.Row = Row;
		Execution.QueuedTime = Queued.Time;
		Execution.StartTime = Time;
		Execution.EndTime = Time;

		Rows[Row].Add(ExecutionIndex);
		LiveExecutions.Add(ExecutionId, ExecutionIndex);
	}

	if (FQueryExecution* Execution = FindLive(ExecutionId))
	{
		CloseSpan(*Execution, ExecutionId, Time);
		OpenSpans.Add(ExecutionId, Time);
	}
}

void FQueryTraceModel::SuspendExecution(double Time, uint64 ExecutionId)
{
	SeeTime(Time);
	if (FQueryExecution* Execution = FindLive(ExecutionId))
	{
		CloseSpan(*Execution, ExecutionId, Time);
		SetReady(Time, ExecutionId, false);
	}
}

void FQueryTraceModel::WakeExecution(double Time, uint64 ExecutionId)
{
	SeeTime(Time);
	if (FindLive(ExecutionId) != nullptr)
	{
		SetReady(Time, ExecutionId, true);
	}
}

void FQueryTraceModel::CloseSpan(FQueryExecution& Execution, uint64 ExecutionId, double Time)
{
	double SpanStart;
	if (OpenSpans.RemoveAndCopyValue(ExecutionId, SpanStart))
	{
		Execution.ActiveSpans.Add(FQueryActiveSpan{SpanStart, Time});
	}
}

void FQueryTraceModel::EndExecution(double Time, uint64 ExecutionId)
{
	SeeTime(Time);
	SetReady(Time, ExecutionId, false);
	if (QueuedExecutions.Remove(ExecutionId) > 0)
	{
		ExecutionCounts.Add(Time, -1);
	}
	if (FQueryExecution* Execution = FindLive(ExecutionId))
	{
		ExecutionCounts.Add(Time, -1);
		CloseSpan(*Execution, ExecutionId, Time);
		Execution->EndTime = Time;
		RowsInUse[Execution->Row] = false;
		LiveExecutions.Remove(ExecutionId);
	}
}

void FQueryTraceModel::Finish()
{
	TArray<uint64> LiveIds;
	LiveExecutions.GetKeys(LiveIds);
	for (const uint64 ExecutionId : LiveIds)
	{
		EndExecution(EndTime, ExecutionId);
	}
}
