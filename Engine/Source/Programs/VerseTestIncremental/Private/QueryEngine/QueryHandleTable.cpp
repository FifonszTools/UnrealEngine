// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryHandleTable.h"

#include "QueryEngine/QueryHandleIdentity.h"

#include "Misc/AssertionMacros.h"

FHandleTable::FHandleTable()
{
	// Value zero is no handle
	Entries.Add();
}

FHandleIndex FHandleTable::Find(const FQueryHash& Identity) const
{
	const FHandleIndex* Index = Indices.Find(Identity);
	return Index != nullptr ? *Index : FHandleIndex();
}

FHandleIndex FHandleTable::FindChecked(const FQueryHash& Identity) const
{
	const FHandleIndex Index = Find(Identity);
	checkf(Index.IsValid(), TEXT("Handle %s does not exist."), *LexToString(Identity));
	return Index;
}

uint64 FHandleTable::GetAllocatedSize() const
{
	return static_cast<uint64>(Entries.Num()) * sizeof(FHandleEntry) + Indices.GetAllocatedSize();
}

FHandleIndex FHandleTable::Add(const FQueryHash& Identity, FQueryIndex ProducingQuery)
{
	check(!Identity.IsZero() && !Indices.Contains(Identity));

	const FHandleIndex Index{static_cast<uint32>(Entries.Add(2))};
	const TPair<FHandleIndex, FQueryHash> Slots[] = {{Index, Identity}, {GetMetadataIndex(Index), MakeMetadataIdentity(Identity)}};
	for (const TPair<FHandleIndex, FQueryHash>& Slot : Slots)
	{
		FHandleEntry& Entry = (*this)[Slot.Key];
		Entry.Identity = Slot.Value;
		Entry.ProducingQuery = ProducingQuery;
		Indices.Add(Slot.Value, Slot.Key);
	}
	return Index;
}
