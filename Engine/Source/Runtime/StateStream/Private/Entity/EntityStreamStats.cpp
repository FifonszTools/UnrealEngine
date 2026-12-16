// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Entity/EntityStreamStats.h"
#include "Async/UniqueLock.h"
#include "Misc/StringBuilder.h"
#include "StateStreamDebugRenderer.h"

namespace UE::StateStream::Private
{
	void FEntityStreamStats::PublishSnapshot(FEntityStreamSnapshot&& NewSnapshot)
	{
		UE::TUniqueLock Lock(SnapshotLock);
		Snapshot = MoveTemp(NewSnapshot);
	}

	FEntityStreamSnapshot FEntityStreamStats::ReadSnapshot(const bool bWithRows)
	{
		bRowsRequested.store(bWithRows, std::memory_order_relaxed);
		FEntityStreamSnapshot LastSnapshot;
		{
			UE::TUniqueLock Lock(SnapshotLock);
			LastSnapshot = Snapshot;
		}
		DrawnTickIndex.store(LastSnapshot.TickIndex, std::memory_order_relaxed);
		bSnapshotRequested.store(true, std::memory_order_release);
		return LastSnapshot;
	}

	void DrawEntityStreamStats(IStateStreamDebugRenderer& Renderer, const TCHAR* StreamName, const bool bExpanded, const FEntityStreamSnapshot& Snapshot,
		const int32 NumTicks, const FStreamMemoryStats& StreamMemory, const TConstArrayView<uint64> ConsumerRowMemory)
	{
		// Ticks comes from the live counter, the rest from the snapshot, at most one producer tick old. The component rows' Memory
		// adds up to Components.
		TStringBuilder<256> EntityLine;
		EntityLine.Appendf(TEXT("%s [%s]  Entities: %d (+%d removed)  |  Components: %d  |  Ticks: %d  |  Memory: Entities = %s  |  Components = %s  |  Overhead = %s  |  Total = %s"),
			bExpanded ? TEXT("-") : TEXT("+"),
			StreamName,
			Snapshot.NumLiveEntities,
			Snapshot.NumRemovedEntities,
			Snapshot.NumComponents,
			NumTicks,
			*IStateStreamDebugRenderer::FormatMemorySize(StreamMemory.EntityBytes),
			*IStateStreamDebugRenderer::FormatMemorySize(StreamMemory.ComponentBytes),
			*IStateStreamDebugRenderer::FormatMemorySize(StreamMemory.OverheadBytes),
			*IStateStreamDebugRenderer::FormatMemorySize(StreamMemory.GetTotalBytes()));

		if (!bExpanded)
		{
			Renderer.DrawText(*EntityLine, FColor::Yellow);
			return;
		}

		// Column headers first, then entity info, then component rows
		const FStringView ColumnNames[] = {
			FStringView(TEXT("Component")), FStringView(TEXT("Count")), FStringView(TEXT("Size (B)")),
			FStringView(TEXT("Values")), FStringView(TEXT("Memory")), FStringView(TEXT("Valid")), FStringView(TEXT("Dirty"))
		};
		Renderer.DrawHeader(ColumnNames, FColor(255, 51, 0));
		Renderer.DrawText(*EntityLine, FColor::Yellow);

		const int32 MaxItems = IStateStreamDebugRenderer::GetMaxItemsPerGroup();
		for (int32 RowIndex = 0; RowIndex < Snapshot.ComponentRows.Num(); ++RowIndex)
		{
			if (RowIndex >= MaxItems)
			{
				Renderer.DrawMoreItemsMessage(Snapshot.ComponentRows.Num() - MaxItems);
				break;
			}

			// Memory: the component's whole cost, its value blocks, the producer's lists and ticks for it, and the consumers' stores
			const FEntityStreamSnapshot::FComponentRow& Row = Snapshot.ComponentRows[RowIndex];
			const FString RowValues[] = {
				Row.Name,
				FString::Printf(TEXT("%d"), Row.NumValid),
				FString::Printf(TEXT("%d"), Row.ByteSize),
				IStateStreamDebugRenderer::FormatMemorySize(Row.ValuesMemory),
				IStateStreamDebugRenderer::FormatMemorySize(Row.ProducerMemory + (ConsumerRowMemory.IsValidIndex(RowIndex) ? ConsumerRowMemory[RowIndex] : 0)),
				FString::Printf(TEXT("%d"), Row.NumValid),
				FString::Printf(TEXT("%d"), Row.NumDirty)
			};
			Renderer.DrawRowValues(RowValues, FColor::Green);
		}
	}
}
