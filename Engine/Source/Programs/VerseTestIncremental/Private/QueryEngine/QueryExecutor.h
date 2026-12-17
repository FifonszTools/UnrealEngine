// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/Fiber.h"
#include "QueryEngine/QueryHash.h"
#include "QueryEngine/QueryList.h"
#include "QueryEngine/QuerySession.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "HAL/Platform.h"
#include "Templates/UniquePtr.h"

struct FDataItemType;
struct FExecutingQuery;
class FQueryRegistration;

// What a turn of a query's fiber came back with
struct FQueryRunOutcome
{
	FQueryHash QueryIdentity;

	// False if the query suspended on a handle
	bool bFinished = false;

	// Of a query that finished: the handles it made, in order, its output first
	TArray<FQueryHash> CreatedHandles;

	// Of a query that finished: the handles it read, each once, in the order it first read them
	TArray<FOpenedHandle> OpenedHandles;

	// Of a query that finished: the types it read handles as, each once
	TArray<const FDataItemType*> OpenedTypes;
};

/**
 * Runs the queries, each on a fiber, and has which of them are ready for a turn and which wait on a handle.
 * The session tells it of each query that can start and of each handle that is bound, and is told what each turn came back with.
 */
class FQueryExecutor
{
public:
	explicit FQueryExecutor(IQuerySession& InSession);
	~FQueryExecutor();

	FQueryExecutor(const FQueryExecutor&) = delete;
	FQueryExecutor& operator=(const FQueryExecutor&) = delete;

	// Makes the execution of the query, ready for its first turn. Request must live until the query finishes.
	void Start(const FQueryRequest& Request, const FQueryRegistration& Registration);

	// The handle was finalized or forwarded. The queries that wait on it are ready for a turn, unless it was forwarded
	// to a handle that is pending, which they then wait on.
	void NotifyHandleBound(const FQueryHash& Identity);

	bool HasReadyQuery() const { return !Ready.IsEmpty(); }

	// Gives a turn to the query that has been ready the longest. The execution of a query that finished is destroyed.
	FQueryRunOutcome RunNextQuery();

	int32 GetNumWaitingQueries() const { return NumWaiting; }

private:
	// The handle at the end of the forwards from the given one
	FQueryHash ResolveForwards(const FQueryHash& Identity) const;

	IQuerySession& Session;

	// Before the executions that run on its fibers, so that it outlives them
	FFiberPool FiberPool;

	// By query identity: each query that started and has not finished
	TMap<FQueryHash, TUniquePtr<FExecutingQuery>> Executions;

	TQueryList<FExecutingQuery> Ready;

	// By the identity of a pending handle that no forward leaves: the queries suspended until it is bound
	TMap<FQueryHash, TQueryList<FExecutingQuery>> Waiting;

	// Number of executions in the lists of Waiting
	int32 NumWaiting = 0;
};
