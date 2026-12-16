// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SpanAllocatorStatsRegistry.h"
#include "SpanAllocatorStatsRegistration.h"

#if SPAN_ALLOCATOR_STATS

#include "Misc/ScopeLock.h"

FSpanAllocatorStatsRegistry& FSpanAllocatorStatsRegistry::Get()
{
	static FSpanAllocatorStatsRegistry Registry;
	return Registry;
}

void FSpanAllocatorStatsRegistry::Register(const void* Owner, TFunction<FSpanAllocatorStats()> StatsGetter, FName Name, uint32 BytesPerElement, FName Context, bool bIsPrimary)
{
	if (Owner == nullptr)
	{
		return;
	}

	FScopeLock Lock(&CriticalSection);

	// Re-registration just refreshes the metadata for the existing owner.
	for (FEntry& Entry : Entries)
	{
		if (Entry.Owner == Owner)
		{
			Entry.StatsGetter = MoveTemp(StatsGetter);
			Entry.Name = Name;
			Entry.Context = Context;
			Entry.BytesPerElement = BytesPerElement;
			Entry.bIsPrimary = bIsPrimary;
			return;
		}
	}

	FEntry& NewEntry = Entries.AddDefaulted_GetRef();
	NewEntry.Owner = Owner;
	NewEntry.StatsGetter = MoveTemp(StatsGetter);
	NewEntry.Name = Name;
	NewEntry.Context = Context;
	NewEntry.BytesPerElement = BytesPerElement;
	NewEntry.bIsPrimary = bIsPrimary;
}

void FSpanAllocatorStatsRegistry::Unregister(const void* Owner)
{
	FScopeLock Lock(&CriticalSection);
	Entries.RemoveAllSwap([Owner](const FEntry& Entry) { return Entry.Owner == Owner; });
}

namespace UE::SpanAllocatorStats
{
	void Register(const void* Owner, TFunction<FSpanAllocatorStats()> StatsGetter, FName DebugName, uint32 BytesPerElement, FName Context, bool bIsPrimary)
	{
		FSpanAllocatorStatsRegistry::Get().Register(Owner, MoveTemp(StatsGetter), DebugName, BytesPerElement, Context, bIsPrimary);
	}

	void Unregister(const void* Owner)
	{
		FSpanAllocatorStatsRegistry::Get().Unregister(Owner);
	}
}

void FSpanAllocatorStatsRegistry::CaptureStats()
{
	FScopeLock Lock(&CriticalSection);
	for (FEntry& Entry : Entries)
	{
		Entry.Stats = Entry.StatsGetter();
		Entry.Stats.BytesPerElement = Entry.BytesPerElement;
	}
}

void FSpanAllocatorStatsRegistry::GetSnapshot(const FString& NameFilter, bool bPrimaryOnly, TArray<FEntry>& OutEntries) const
{
	FScopeLock Lock(&CriticalSection);
	OutEntries.Reset(Entries.Num());
	for (const FEntry& Entry : Entries)
	{
		if (bPrimaryOnly && !Entry.bIsPrimary)
		{
			continue;
		}
		if (NameFilter.IsEmpty() || Entry.Name.ToString().Contains(NameFilter, ESearchCase::IgnoreCase))
		{
			OutEntries.Add(Entry);
		}
	}
}

int32 FSpanAllocatorStatsRegistry::Num() const
{
	FScopeLock Lock(&CriticalSection);
	return Entries.Num();
}

#endif // SPAN_ALLOCATOR_STATS
