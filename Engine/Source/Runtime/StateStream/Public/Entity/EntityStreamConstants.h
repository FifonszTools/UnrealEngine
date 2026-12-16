// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Internal to the entity state stream: include "EntityStateStream.h" rather than this header directly.
// The entity stream's limits and tuning: each value independent of the others, defined once. What follows from them is derived
// where it is used. And ParallelForWork, which shares a pass out from MinParallelWork.

#include "Async/ParallelFor.h"
#include "Async/TaskGraphInterfaces.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#include <type_traits>

namespace UE::StateStream::Private
{
	//~ Limits

	/** Component types an entity stream holds at most: the tables indexed by component type id are this size */
	inline constexpr int32 MaxTickComponentTypes = 256;

	/** Retained ticks from which a stream is checked at each close (see FStateStreamManager::CheckRetainedTicks): not a cap, a
	 *  stalled consumer is warned about and its ticks kept. A consumer running every frame retains single digits. */
	inline constexpr int32 RetainedTicksWarning = 200;

	//~ Entity tables

	/** Bits per word of bits, as a shift: words of page bits (pages written, pages held), of free chunks */
	inline constexpr int32 WordShift = 6;
	inline constexpr int32 WordBits = 1 << WordShift;

	//~ Values (see ValuePageSnapshot.h and ProducerComponentState.h)

	/** Entities per value page, as a shift: 64 entities, one word of entity bits, so a page's entities are one uint64 mask */
	inline constexpr int32 ValuePageShift = WordShift;
	inline constexpr int32 ValuePageSize = 1 << ValuePageShift;
	static_assert(ValuePageShift == 6, "A value page's entities are one 64-bit mask");

	/** Every entity of a value page */
	inline constexpr uint64 AllPageEntities = ~0ull;

	/** The slot of an entity among the entities of EntityMask, in entity order */
	FORCEINLINE int32 GetMaskRank(const uint64 EntityMask, const int32 LocalEntity)
	{
		return static_cast<int32>(FMath::CountBits64(EntityMask & ((1ull << LocalEntity) - 1)));
	}

	/** Entities of a page a tick writes at most for their values to move to a dense block of their own as it closes: above it,
	 *  the page keeps the sparse block it was written in, and no value moves. A quarter of a page: a kept block holds less than
	 *  four slots per value written. Measured on 2,048 movers at 16 per page: an eighth of a page closes 0.010 ms faster for
	 *  0.7 MB more, half a page 0.015 ms slower for 0.4 MB less. A type keeping its values' memory (CKeepsValueMemory) always
	 *  keeps the sparse block, whose values come back with their memory. */
	inline constexpr int32 MaxDenseEntities = (1 << ValuePageShift) / 4;

	/** A component type opting out of its values' destruction as their use ends: one declaring
	 *  `static constexpr bool bKeepsValues = true;`, whose values hold memory (a bone array). The stream's arrays keep such
	 *  values constructed from one use to the next, a value written over keeping its memory, and destroy them only as they
	 *  free the memory. Any other type's values are destroyed as their use ends. A kept type whose values hold references too
	 *  (a display list's pins) declares `void ReleaseKeptValue();` (see CReleasesKeptValues). */
	template<typename ValueType>
	concept CKeepsValueMemory = requires { requires ValueType::bKeepsValues; };

	/** A kept type releasing its values' references as their use ends, where any other type's value is destroyed: its
	 *  ReleaseKeptValue lets go of the references and keeps the memory, which an overwrite then hands back. Its destructor
	 *  releases them too, as the arrays free a kept value's memory by destroying it, so it is never trivially destructible:
	 *  a value is then always constructed, unwritten values included. */
	template<typename ValueType>
	concept CReleasesKeptValues = CKeepsValueMemory<ValueType> && requires(ValueType& Value) { Value.ReleaseKeptValue(); };

	/** A component type whose values hold more than their bytes, which must go as a value's use ends (a shared pointer, a
	 *  display list's pins): any type with a destructor, but a kept type releasing nothing, whose values only hold memory. A
	 *  block left holding such a value no entity reads anymore, its entity written again or deleted, is replaced as its page
	 *  closes: the values still read are copied to a block of their own, and the unread one goes with the ticks still showing
	 *  it. Any other type's unread values stay in their block until its other entities are written: a kept type holding
	 *  memory only is left out on purpose (measured on bone arrays, another entity of eight left unwritten each tick: copying
	 *  the read ones out makes the close 20 times slower, and frees nothing, as kept values keep their memory). */
	template<typename ValueType>
	concept CReleasesUnreadValues = !std::is_trivially_destructible_v<ValueType> && (!CKeepsValueMemory<ValueType> || CReleasesKeptValues<ValueType>);

	/** The NumValues values from Values released as their use ends (see CReleasesKeptValues): nothing for any other type */
	template<typename ValueType>
	FORCEINLINE void ReleaseKeptValues(ValueType* Values, const int32 NumValues)
	{
		if constexpr (CReleasesKeptValues<ValueType>)
		{
			static_assert(!std::is_trivially_destructible_v<ValueType>,
				"A kept type with ReleaseKeptValue releases its references in its destructor too: the arrays destroy the values they free");
			for (int32 ValueIndex = 0; ValueIndex < NumValues; ++ValueIndex)
			{
				Values[ValueIndex].ReleaseKeptValue();
			}
		}
	}

	/** Frames over which a consumer's blend keeps the values it holds, and how many times what the busiest of those frames
	 *  blended it keeps at most: a one-off spike (the frame that moved the world) does not pin its peak for good */
	inline constexpr int32 IdleTrimCycles = 8;
	inline constexpr int32 MaxTrimmedSlack = 4;

	//~ Prefetch and work sharing

	/** Writes a batch of entity ids looks up ahead: their ids prefetched, so the cache misses overlap */
	inline constexpr int32 WritePrefetchDistance = 16;

	/** Pages a close looks up ahead of the one it closes: a block written on another thread comes from that thread's cache,
	 *  and asking for the next ones early overlaps the waits */
	inline constexpr int32 ClosePrefetchDistance = 8;

	/** Work (values) from which a pass is shared out between workers: below it, waking them costs more than they save */
	inline constexpr int32 MinParallelWork = 16 * 1024;

	/** Function(int32 Index) for Num items, apart from one another on workers given enough Work (values) to share out: below
	 *  it, waking the workers costs more than they save */
	template<typename FunctionType>
	void ParallelForWork(const int32 Num, const int32 Work, const FunctionType& Function)
	{
		if (Num > 1 && Work >= MinParallelWork && FTaskGraphInterface::IsRunning() && FApp::ShouldUseThreadingForPerformance())
		{
			ParallelFor(Num, Function);
		}
		else
		{
			for (int32 Index = 0; Index < Num; ++Index)
			{
				Function(Index);
			}
		}
	}
}
