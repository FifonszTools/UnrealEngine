// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandleIndex.h"
#include "QueryEngine/QueryHash.h"
#include "QueryEngine/QueryIndex.h"
#include "QueryEngine/QueryList.h"
#include "QueryEngine/QuerySession.h"

#include "Containers/ChunkedArray.h"
#include "Containers/Map.h"
#include "HAL/Platform.h"

struct FHandleEntry
{
	FQueryHash Identity;

	// Finalized once the handle is bound: to a value, to nothing, or to a forward.
	// Whether it can be read is the state at the end of the forwarding chain, see GetDataItemState.
	EDataItemState State = EDataItemState::Pending;

	// See DemandHandle. What it is forwarded to is then asked for too.
	bool bDemanded = false;

	FHandleIndex ForwardedTo; // Handle that has the value instead of this one. Not valid if not forwarded.
	FQueryIndex ProducingQuery;
	FQueryHash ContentHash; // zero until finalized

	const FDataItemType* Type = nullptr;
	FQueryHash SchemaHash; // Of Type when the content was saved. Zero if Type is null.
	void* Object = nullptr; // Live object, a cache: loaded from the content when first read. Null if Type is packed, as the content is read in place.

	// The first of the queries that have a result in which they opened the handle, see FOpenerLink
	FOpenerLink* FirstOpener = nullptr;

	// Queued and checked queries that go no further until the handle is bound. Only a pending handle that is not forwarded has any.
	TQueryList<FExecutionRecord> Waiting;
};

// The entry of every handle of a session. An entry keeps its index and its address.
class FHandleTable
{
public:
	FHandleTable();

	// Not valid if the handle has no entry
	FHandleIndex Find(const FQueryHash& Identity) const;

	// Asserts that the handle has an entry
	FHandleIndex FindChecked(const FQueryHash& Identity) const;

	// Makes a pending entry for the handle, and one for its metadata at the index after it
	FHandleIndex Add(const FQueryHash& Identity, FQueryIndex ProducingQuery);

	static FHandleIndex GetMetadataIndex(FHandleIndex Index) { return FHandleIndex{Index.Value + 1}; }

	FHandleEntry& operator[](FHandleIndex Index) { return Entries[static_cast<int32>(Index.Value)]; }
	const FHandleEntry& operator[](FHandleIndex Index) const { return Entries[static_cast<int32>(Index.Value)]; }

	// One more than the value of the last index. The first entry is at value 1.
	uint32 Num() const { return static_cast<uint32>(Entries.Num()); }

	// Bytes of the entries and of what finds them
	uint64 GetAllocatedSize() const;

private:
	// Only the list of chunks grows
	TChunkedArray<FHandleEntry, 1 << 20> Entries;

	TMap<FQueryHash, FHandleIndex> Indices;
};
