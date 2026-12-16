// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// An entity stream's rows of 'stat statestream': a snapshot the producer builds on its thread, drawn by the game thread.

#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Entity/EntityComponentUtils.h"

#include <atomic>

namespace UE::StateStream
{
	class IStateStreamDebugRenderer;
}

namespace UE::StateStream::Private
{
	/** What an entity stream's stat rows draw, built on the producer thread, the only one allowed to walk the tick chain */
	struct FEntityStreamSnapshot
	{
		/** One component's row */
		struct FComponentRow
		{
			/** The component type's name */
			FString Name;

			/** The component type's id */
			uint32 ComponentTypeId = 0;

			/** Bytes of a value */
			int32 ByteSize = 0;

			/** Bytes of the component's value blocks, wherever they are held */
			uint64 ValuesMemory = 0;

			/** Bytes the producer holds for the component, its value blocks included */
			uint64 ProducerMemory = 0;

			/** Live entities holding a value */
			int32 NumValid = 0;

			/** Written since the last draw */
			int32 NumDirty = 0;
		};

		/** Newest closed tick the snapshot was built at, 0 before the first one */
		uint32 TickIndex = 0;

		/** Entities live */
		int32 NumLiveEntities = 0;

		/** Entities removed but not freed yet */
		int32 NumRemovedEntities = 0;

		/** Component types the stream holds */
		int32 NumComponents = 0;

		/** Bytes the producer holds */
		FStreamMemoryStats ProducerMemory;

		/** Filled only while the stream's details are expanded */
		TArray<FComponentRow> ComponentRows;
	};

	/** The snapshot the producer of an entity stream builds for the stat's draws: one rebuild per draw, none once the overlay
	 *  closes */
	class FEntityStreamStats
	{
	public:
		/** Whether a draw asked for a snapshot since the last one was built: the request stays. Any thread. */
		bool HasSnapshotRequest() const
		{
			return bSnapshotRequested.load(std::memory_order_relaxed);
		}

		/** Whether a draw asked for a snapshot since the last one was built. Producer thread. */
		FORCEINLINE bool TakeSnapshotRequest()
		{
			// The plain load keeps the closed-overlay case free of a locked exchange on every tick close
			return bSnapshotRequested.load(std::memory_order_relaxed) && bSnapshotRequested.exchange(false, std::memory_order_acquire);
		}

		/** Whether the last draw showed the component rows */
		bool AreRowsRequested() const
		{
			return bRowsRequested.load(std::memory_order_relaxed);
		}

		/** Newest tick the last draw drew, so the next snapshot accumulates Dirty over the ticks after it */
		uint32 GetDrawnTickIndex() const
		{
			return DrawnTickIndex.load(std::memory_order_relaxed);
		}

		/** The snapshot just built. Producer thread. */
		STATESTREAM_API void PublishSnapshot(FEntityStreamSnapshot&& Snapshot);

		/** The last snapshot built, asking for the next one, with the component rows when bWithRows. Drawing thread. */
		STATESTREAM_API FEntityStreamSnapshot ReadSnapshot(const bool bWithRows);

	private:
		/** The last snapshot built */
		FEntityStreamSnapshot Snapshot;

		/** Guards Snapshot */
		UE::FMutex SnapshotLock;

		/** Set by each draw, consumed by the next rebuild. Set after DrawnTickIndex, so the rebuild that consumes it reads
		 *  that draw's index. */
		std::atomic<bool> bSnapshotRequested = false;

		/** See AreRowsRequested */
		std::atomic<bool> bRowsRequested = false;

		/** See GetDrawnTickIndex */
		std::atomic<uint32> DrawnTickIndex = 0;
	};

	/** Draw an entity stream's rows: a summary line, then its component rows while expanded. NumTicks: the closed ticks not
	 *  reclaimed yet, live. StreamMemory: the producer's and the consumers' bytes. ConsumerRowMemory: per component row, the
	 *  consumers' bytes of the component. */
	STATESTREAM_API void DrawEntityStreamStats(IStateStreamDebugRenderer& Renderer, const TCHAR* StreamName, const bool bExpanded,
		const FEntityStreamSnapshot& Snapshot, const int32 NumTicks, const FStreamMemoryStats& StreamMemory, TConstArrayView<uint64> ConsumerRowMemory);
}
