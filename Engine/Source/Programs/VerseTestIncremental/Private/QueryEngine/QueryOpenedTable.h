// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandleIndex.h"
#include "QueryEngine/QueryIndex.h"
#include "QueryEngine/QueryOpenedIndex.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ChunkedArray.h"
#include "Containers/Map.h"
#include "HAL/Platform.h"

class FHandleTable;
struct FOpenedHandle;

// A handle that the result of a query says it opened, linked with the entries of the other queries that opened the handle.
// Metadata that has no handle entry is linked with those that opened its handle.
struct FOpenedEntry
{
	// As FOpenedHandle::Handle
	FHandleIndexAndFlags Handle;

	FQueryIndex Opener;

	FOpenedIndex Next;

	// Not valid of the first, which the handle points to
	FOpenedIndex Previous;
};

// The handles that every result of a session says its query opened. Those of one result are at consecutive indices.
class FOpenedHandleTable
{
public:
	FOpenedHandleTable();

	// Makes an entry for each handle, in order, and links it as the first of its handle.
	// Gives the index of the first entry, not valid if there is none.
	FOpenedIndex Add(FQueryIndex Opener, TConstArrayView<FOpenedHandle> Opened, FHandleTable& Handles);

	// Unlinks the Num entries from First on. Their indices are given out again.
	void Remove(FOpenedIndex First, uint32 Num, FHandleTable& Handles);

	// Metadata that had no entry got one: moves the entries of those that opened it there, from where its handle has them
	void MoveToMetadataEntry(FHandleIndex MetadataIndex, FHandleTable& Handles);

	const FOpenedEntry& operator[](FOpenedIndex Index) const { return Entries[static_cast<int32>(Index.Value)]; }

	uint64 GetAllocatedSize() const;

private:
	// Only the list of chunks grows
	TChunkedArray<FOpenedEntry, 1 << 20> Entries;

	// By their number of entries, the first index of each run of entries that was removed
	TMap<uint32, TArray<FOpenedIndex>> RemovedRuns;
};
