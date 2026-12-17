// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHash.h"

#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"

// Events of the VerseQuery trace channel, which VerseQueryTraceView reads.
// An execution is one run of a query on a fiber. Its id is unique among the executions that have not ended.
namespace QueryTrace
{
	// The id of the execution of a query: a query has one execution at a time
	inline uint64 GetExecutionId(const FQueryHash& QueryIdentity)
	{
		uint64 ExecutionId;
		FMemory::Memcpy(&ExecutionId, QueryIdentity.GetBytes(), sizeof(ExecutionId));
		return ExecutionId;
	}

	// The execution exists and is ready for its first turn
	void Start(uint64 ExecutionId, const ANSICHAR* QueryName);

	// The execution's fiber is given a turn
	void Resume(uint64 ExecutionId);

	// The fiber came back with the query waiting on a handle
	void Suspend(uint64 ExecutionId);

	// The handle the execution waited on is filled, so it is ready for a turn
	void Wake(uint64 ExecutionId);

	// The fiber came back with the query finished
	void End(uint64 ExecutionId);
}
