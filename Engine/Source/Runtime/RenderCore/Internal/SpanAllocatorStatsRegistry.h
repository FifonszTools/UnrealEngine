// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SpanAllocator.h"

#if SPAN_ALLOCATOR_STATS

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "Templates/Function.h"

/**
 * Registry of allocators that opted in for the SpanAllocator.Stats.* overlay. Allocator-type-agnostic: each
 * entry holds an identity key and a getter producing an FSpanAllocatorStats snapshot, so both FSpanAllocator
 * and the TLSF adapter can register. Entries live on the render thread, so CaptureStats() snapshots them there
 * and GetSnapshot() hands back a copy for the game-thread overlay. One critical section guards everything.
 * Compiled out of Shipping.
 */
class FSpanAllocatorStatsRegistry
{
public:
	struct FEntry
	{
		const void* Owner = nullptr;					// identity key (typically the allocator's `this`)
		TFunction<FSpanAllocatorStats()> StatsGetter;	// invoked by CaptureStats() on the render thread
		FName Name;
		FName Context;				// owning world ("Editor"/"PIE"/"Game"/"Preview"); None for globals
		uint32 BytesPerElement = 0;
		bool bIsPrimary = true;		// false for preview/thumbnail scenes
		FSpanAllocatorStats Stats;	// last CaptureStats() result
	};

	RENDERCORE_API static FSpanAllocatorStatsRegistry& Get();

	void Register(const void* Owner, TFunction<FSpanAllocatorStats()> StatsGetter, FName Name, uint32 BytesPerElement, FName Context, bool bIsPrimary);
	void Unregister(const void* Owner);

	// Snapshot every registered allocator. Call on the render thread, where they aren't being mutated.
	RENDERCORE_API void CaptureStats();

	// Copy snapshots matching NameFilter (case-insensitive; empty = all); bPrimaryOnly drops preview scenes.
	RENDERCORE_API void GetSnapshot(const FString& NameFilter, bool bPrimaryOnly, TArray<FEntry>& OutEntries) const;

	int32 Num() const;

private:
	mutable FCriticalSection CriticalSection;
	TArray<FEntry> Entries;
};

#endif // SPAN_ALLOCATOR_STATS
