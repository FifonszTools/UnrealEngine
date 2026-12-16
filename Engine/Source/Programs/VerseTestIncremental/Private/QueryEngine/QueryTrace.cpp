// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryTrace.h"

#include "HAL/PlatformTime.h"
#include "Trace/Trace.inl"

UE_TRACE_CHANNEL(VerseQueryChannel, "Executions of the queries of the Verse incremental compiler: start, resume, suspend, wake and end.")

UE_TRACE_EVENT_BEGIN(VerseQuery, ExecutionStart)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ExecutionId)
	UE_TRACE_EVENT_FIELD(UE::Trace::AnsiString, QueryName)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(VerseQuery, ExecutionResume)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ExecutionId)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(VerseQuery, ExecutionSuspend)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ExecutionId)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(VerseQuery, ExecutionWake)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ExecutionId)
UE_TRACE_EVENT_END()

UE_TRACE_EVENT_BEGIN(VerseQuery, ExecutionEnd)
	UE_TRACE_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_EVENT_FIELD(uint64, ExecutionId)
UE_TRACE_EVENT_END()

void QueryTrace::Start(uint64 ExecutionId, const ANSICHAR* QueryName)
{
	UE_TRACE_LOG(VerseQuery, ExecutionStart, VerseQueryChannel)
		<< ExecutionStart.Cycle(FPlatformTime::Cycles64())
		<< ExecutionStart.ExecutionId(ExecutionId)
		<< ExecutionStart.QueryName(QueryName);
}

void QueryTrace::Resume(uint64 ExecutionId)
{
	UE_TRACE_LOG(VerseQuery, ExecutionResume, VerseQueryChannel)
		<< ExecutionResume.Cycle(FPlatformTime::Cycles64())
		<< ExecutionResume.ExecutionId(ExecutionId);
}

void QueryTrace::Suspend(uint64 ExecutionId)
{
	UE_TRACE_LOG(VerseQuery, ExecutionSuspend, VerseQueryChannel)
		<< ExecutionSuspend.Cycle(FPlatformTime::Cycles64())
		<< ExecutionSuspend.ExecutionId(ExecutionId);
}

void QueryTrace::Wake(uint64 ExecutionId)
{
	UE_TRACE_LOG(VerseQuery, ExecutionWake, VerseQueryChannel)
		<< ExecutionWake.Cycle(FPlatformTime::Cycles64())
		<< ExecutionWake.ExecutionId(ExecutionId);
}

void QueryTrace::End(uint64 ExecutionId)
{
	UE_TRACE_LOG(VerseQuery, ExecutionEnd, VerseQueryChannel)
		<< ExecutionEnd.Cycle(FPlatformTime::Cycles64())
		<< ExecutionEnd.ExecutionId(ExecutionId);
}
