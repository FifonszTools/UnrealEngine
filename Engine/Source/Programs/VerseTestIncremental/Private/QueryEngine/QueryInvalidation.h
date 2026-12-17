// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHash.h"

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Templates/UniquePtr.h"

struct FDataItemType;
struct FExecutionRecord;
struct FHandleEntry;
class FQueryRegistration;

// Links the query among the openers of each handle its result says it opened. It must not be linked.
void LinkOpenedHandles(FExecutionRecord& Record, TMap<FQueryHash, FHandleEntry>& Handles);

// Unlinks the query from the openers of the handles it opened, and empties its result
void DropQueryResult(FExecutionRecord& Record, TMap<FQueryHash, FHandleEntry>& Handles);

/**
 * The stale check, run at the start of a build. Runs no query.
 * Every completed query in ChangedExternalQueries becomes stale and loses its result.
 * So does every query whose result was stamped with a ReuseResult that its entry in Registrations, which is keyed
 * by base identity, does not have, or that has no entry.
 * So does every completed query that opened a handle as a type whose schema hash is not the one it recorded, or
 * that is not in SchemaTypes, which is keyed by Ness type name.
 * So does every completed query that produced a typed value saved with a schema hash its type no longer has.
 * Every completed query that opened a handle of a stale or suspect query becomes suspect, and keeps its result.
 * The handles of both are set back to pending with no content hash.
 *
 * Only the queries in ChangedExternalQueries and those that opened a handle of an invalidated query are looked at,
 * unless bCheckEveryQuery: pass it when a ReuseResult or a schema hash may not be what a result was made with.
 * With VerseIncremental.PedanticInvalidation, asserts that the states are those a check of every query gives.
 */
void InvalidateQueries(TMap<FQueryHash, TUniquePtr<FExecutionRecord>>& ExecutionRecords, TMap<FQueryHash, FHandleEntry>& Handles, const TMap<FString, const FDataItemType*>& SchemaTypes, const TMap<FQueryHash, TUniquePtr<FQueryRegistration>>& Registrations, TConstArrayView<FQueryHash> ChangedExternalQueries, bool bCheckEveryQuery);
