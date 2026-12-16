// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"

// A turn of an execution on its fiber
struct FQueryActiveSpan
{
	double StartTime = 0.0;
	double EndTime = 0.0;
};

// A count from a time on, until the next sample
struct FQueryCountSample
{
	double Time = 0.0;
	int32 Count = 0;
};

// A count of executions over the trace
struct FQueryCountSeries
{
	void Add(double Time, int32 Delta);

	int32 GetCountAt(double Time) const;

	// In time order
	TArray<FQueryCountSample> Samples;
	int32 MaxCount = 0;
};

// One run of a query. Times are seconds from the start of the trace.
struct FQueryExecution
{
	int32 NameIndex = INDEX_NONE;
	int32 Row = INDEX_NONE;

	// When the session made the execution. It waits in the session's queue until StartTime.
	double QueuedTime = 0.0;

	// Its first turn, and the end of its last
	double StartTime = 0.0;
	double EndTime = 0.0;

	// In time order. The execution is suspended between them.
	TArray<FQueryActiveSpan> ActiveSpans;

	double GetActiveTime() const;
};

// The executions of a trace, each on a row. An execution takes the first row with no execution in it at its first
// turn, and keeps it until it ends, so the number of rows in use at a time is the number of executions that are
// running or suspended. One that waits for its first turn has no row.
class FQueryTraceModel
{
public:
	void StartExecution(double Time, uint64 ExecutionId, FAnsiStringView QueryName);
	void ResumeExecution(double Time, uint64 ExecutionId);
	void SuspendExecution(double Time, uint64 ExecutionId);
	void WakeExecution(double Time, uint64 ExecutionId);
	void EndExecution(double Time, uint64 ExecutionId);

	// Ends what the trace left open, at the time of its last event
	void Finish();

	TArray<FString> QueryNames;
	TArray<FQueryExecution> Executions;

	// By row: indices into Executions, in time order. No two overlap.
	TArray<TArray<int32>> Rows;

	// The executions the session holds: those that wait for their first turn and those that had one
	FQueryCountSeries ExecutionCounts;

	// Those of them that are ready for a turn or in one: not waiting on a handle
	FQueryCountSeries ReadyCounts;

	double StartTime = 0.0;
	double EndTime = 0.0;

private:
	void SeeTime(double Time);
	void SetReady(double Time, uint64 ExecutionId, bool bReady);
	FQueryExecution* FindLive(uint64 ExecutionId);

	// Closes the turn that is open, if one is
	void CloseSpan(FQueryExecution& Execution, uint64 ExecutionId, double Time);

	struct FQueuedExecution
	{
		int32 NameIndex = INDEX_NONE;
		double Time = 0.0;
	};

	TMap<FString, int32> NameIndices;

	// By execution id: one that has not had its first turn
	TMap<uint64, FQueuedExecution> QueuedExecutions;

	// By execution id: index into Executions of one that had a turn and has not ended
	TMap<uint64, int32> LiveExecutions;

	// By execution id: start of the turn it is in
	TMap<uint64, double> OpenSpans;

	// By execution id: those counted in ReadyCounts
	TSet<uint64> ReadyExecutions;

	TBitArray<> RowsInUse;

	bool bSeenTime = false;
};
