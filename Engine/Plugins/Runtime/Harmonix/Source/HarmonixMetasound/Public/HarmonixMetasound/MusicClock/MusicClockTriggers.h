// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "HarmonixMetasound/MusicClock/MusicClockState.h"
#include "HarmonixMidi/BarMap.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMidi/MusicTimeInterval.h"
#include "HarmonixMidi/MusicTimeRange.h"
#include "HarmonixMidi/SongMaps.h"
#include "Misc/Optional.h"
#include "Misc/TVariant.h"

#include "MusicClockTriggers.generated.h"

#define UE_API HARMONIXMETASOUND_API

/** Called with the clock's song position on the frame the trigger fires. */
DECLARE_DELEGATE_OneParam(FOnMusicTriggerNative, const FMidiSongPos& /*SongPos*/);
/** Called with the clock's song position on the frame the trigger fires. */
DECLARE_DYNAMIC_DELEGATE_OneParam(FOnMusicTrigger, const FMidiSongPos&, SongPos);

/** Identifies a subdivision trigger, so it can be removed. Unique across every clock. */
USTRUCT(BlueprintType)
struct FMusicSubdivisionTriggerHandle
{
	GENERATED_BODY()

	FMusicSubdivisionTriggerHandle() = default;
	UE_API explicit FMusicSubdivisionTriggerHandle(uint64 InId);

	UE_API bool IsValid() const;
	UE_API void Invalidate();
	UE_API uint64 GetId() const;

	UE_API bool operator==(const FMusicSubdivisionTriggerHandle& Other) const;
	UE_API friend uint32 GetTypeHash(const FMusicSubdivisionTriggerHandle& Handle);

private:
	UPROPERTY(Transient)
	uint64 Id = 0;
};

/** Identifies a timestamp trigger, so it can be removed. Unique across every clock. */
USTRUCT(BlueprintType)
struct FMusicTimestampTriggerHandle
{
	GENERATED_BODY()

	FMusicTimestampTriggerHandle() = default;
	UE_API explicit FMusicTimestampTriggerHandle(uint64 InId);

	UE_API bool IsValid() const;
	UE_API void Invalidate();
	UE_API uint64 GetId() const;

	UE_API bool operator==(const FMusicTimestampTriggerHandle& Other) const;
	UE_API friend uint32 GetTypeHash(const FMusicTimestampTriggerHandle& Handle);

private:
	UPROPERTY(Transient)
	uint64 Id = 0;
};

/** A clock's state on one frame, for updating its triggers. */
struct FMusicClockTriggerState
{
	/** The song maps the position is in. Null when there are none. */
	const ISongMapEvaluator* Maps = nullptr;

	/** The clock's position. Unset while the clock has none. */
	TOptional<FMidiSongPos> CurrentPos;

	/** The loop range the clock enforces. Unset when it does not loop. */
	TOptional<Harmonix::FMusicTimeRange> LoopRegion;

	/** The clock's state. Triggers only fire while advancing, but seeks can happen at any time including while paused. */
	EMusicClockState ClockState = EMusicClockState::Stopped;

	bool bSeeked = false;
	bool bLooped = false;
};

/**
 * Subdivision and timestamp triggers on one clock, fired on the game thread.
 *
 * A subdivision trigger fires on a grid that stays on the song's bars through loops and seeks, with no start time of its
 * own, like the MIDI Clock Subdivision Trigger node. Triggers with the same interval share one grid.
 * A timestamp trigger fires when the clock reaches a musical time, like the MIDI Clock Timestamp Trigger node.
 *
 * Each fires at most once a frame. Repeating triggers stay after they fire once, otherwise they are removed.
 */
class FMusicClockTriggers
{
public:
	/**
	 * Add a trigger that fires each time the clock crosses a position on the interval's grid.
	 * Safe to call from a trigger's delegate; a trigger added during an update first fires on a later one.
	 * A pattern outside the multiplier ranges may be better suited to timestamp triggers, added with AddTimestampTrigger
	 * at each position it needs.
	 *
	 * @param Interval   The grid's spacing and offset from the bar. Must be valid, as FMusicTimeInterval::IsValid says.
	 * @param bRepeating Keep firing on each grid position the clock crosses. Otherwise the trigger is removed after it fires once.
	 * @param Delegate   Called on the game thread with the clock's position on the frame the trigger fires.
	 * @return A handle for RemoveSubdivisionTrigger, or an invalid handle, with an error logged, if the interval isn't valid.
	 */
	UE_API FMusicSubdivisionTriggerHandle AddSubdivisionTrigger(const FMusicTimeInterval& Interval, bool bRepeating, FOnMusicTriggerNative Delegate);

	/**
	 * Remove a subdivision trigger, so it doesn't fire again, even later in the update that is running.
	 * Safe to call from a delegate, including the trigger's own. Does nothing for an invalid handle or one that is already removed.
	 */
	UE_API void RemoveSubdivisionTrigger(const FMusicSubdivisionTriggerHandle& Handle);

	/**
	 * Add a trigger that fires when the clock reaches Timestamp.
	 * Safe to call from a trigger's delegate; a trigger added during an update first fires on a later one.
	 *
	 * @param Timestamp          The musical time to fire at. Its tick is found again each update, so it follows changes to the song maps.
	 * @param Quantization       Snaps Timestamp to a subdivision before it is compared.
	 * @param bTriggerDuringSeek Also fire when the clock seeks forward over Timestamp. Starting the clock counts as a seek.
	 * @param bRepeating         Fire again each time the clock reaches Timestamp, such as after a loop or a seek back. Otherwise the
	 *                           trigger is removed after it fires once.
	 * @param Delegate           Called on the game thread with the clock's position on the frame the trigger fires.
	 * @return A handle for RemoveTimestampTrigger.
	 */
	UE_API FMusicTimestampTriggerHandle AddTimestampTrigger(
		const FMusicTimestamp& Timestamp,
		EMidiClockSubdivisionQuantization Quantization,
		bool bTriggerDuringSeek,
		bool bRepeating,
		FOnMusicTriggerNative Delegate);

	/**
	 * Remove a timestamp trigger, so it doesn't fire again, even later in the update that is running.
	 * Safe to call from a delegate, including the trigger's own. Does nothing for an invalid handle or one that is already removed.
	 */
	UE_API void RemoveTimestampTrigger(const FMusicTimestampTriggerHandle& Handle);

	/**
	 * Fire every trigger the clock passed since the last update. Call once a frame.
	 * Which triggers fire depends only on State, so a delegate that changes the clock doesn't change which of the others fire.
	 * State.Maps is only read before the first delegate runs.
	 */
	UE_API void Update(const FMusicClockTriggerState& State);

	/** Forget the clock's position, so the next update counts as a start. Call when the clock is bound to another source. */
	UE_API void ResetPosition();

private:
	// The clock's movement since the last update, in the terms the MIDI clock uses. Ticks are inclusive.
	struct FAdvance
	{
		int32 FirstTick = 0;
		int32 LastTick = 0;
	};
	struct FLoop
	{
		int32 FirstTickInLoop = 0;
	};
	struct FSeek
	{
		int32 LastTickBeforeSeek = 0;
		int32 NewTick = 0;
	};
	struct FTimeSignatureChange
	{
		int32 Tick = 0;
	};
	using FElapsedEvent = TVariant<FAdvance, FLoop, FSeek, FTimeSignatureChange>;
	using FElapsedEvents = TArray<FElapsedEvent, TInlineAllocator<8>>;

	struct FSubdivisionTrigger
	{
		FMusicSubdivisionTriggerHandle Handle;
		FOnMusicTriggerNative Delegate;
		bool bRepeating = false;
	};

	struct FTimestampTrigger
	{
		FMusicTimestampTriggerHandle Handle;
		FOnMusicTriggerNative Delegate;
		FMusicTimestamp Timestamp;
		EMidiClockSubdivisionQuantization Quantization = EMidiClockSubdivisionQuantization::None;
		bool bRepeating = false;
		bool bTriggerDuringSeek = false;
	};

	struct FSubdivisionTriggerBatch
	{
		FMusicTimeInterval Interval;
		// The next grid position. Unset until the batch first sees the clock move.
		TOptional<FMusicTimestamp> NextPulse;
		TArray<FSubdivisionTrigger> Triggers;
	};

	void PruneTriggers();

	// LastTickReached starts a seek, and advancing continues from PreviousTick, which is one short of a seek made while
	// the clock wasn't advancing.
	static void ResolveElapsedEvents(
		const ISongMapEvaluator& Maps,
		const FMusicClockTriggerState& State,
		TOptional<int32> LastTickReached,
		TOptional<int32> PreviousTick,
		int32 CurrentTick,
		TOptional<FTimeSignature>& InOutTimeSignature,
		FElapsedEvents& OutEvents);

	template <typename TTrigger>
	static void FireTrigger(TTrigger& Trigger, const FMidiSongPos& SongPos);

	static void AppendAdvance(
		const ISongMapEvaluator& Maps,
		int32 FirstTick,
		int32 LastTick,
		TOptional<FTimeSignature>& InOutTimeSignature,
		FElapsedEvents& OutEvents);
	static void AppendTimeSignatureChange(int32 Tick, const FTimeSignature& TimeSignature, TOptional<FTimeSignature>& InOutTimeSignature, FElapsedEvents& OutEvents);

	// Moves the batch's grid over the events. Returns whether a grid position fell in an advance.
	static bool AdvanceSubdivisionGrid(FSubdivisionTriggerBatch& Batch, const ISongMapEvaluator& Maps, TConstArrayView<FElapsedEvent> Events);
	// Moves the batch's grid to its first pulse at or after Tick, or clears it when there is no grid.
	static void AlignSubdivisionGrid(FSubdivisionTriggerBatch& Batch, const ISongMapEvaluator& Maps, int32 Tick);

	static bool IsTimestampTriggerDue(const FTimestampTrigger& Trigger, const ISongMapEvaluator& Maps, TConstArrayView<FElapsedEvent> Events);

	TArray<FSubdivisionTriggerBatch> SubdivisionBatches;
	TArray<FTimestampTrigger> TimestampTriggers;

	// The last tick the triggers were tested against. Unset while the clock has no position.
	TOptional<int32> LastUpdateTick;

	// Where a seek landed while the clock wasn't advancing. As for the MIDI clock, the next advance starts there, while
	// a further seek still starts from LastUpdateTick.
	TOptional<int32> PendingSeekTick;

	// The meter the triggers were last tested in, which the MIDI clock reports a change from. Unset while there are no
	// triggers, and after a seek, which lines the grids up to the meter it lands in.
	TOptional<FTimeSignature> LastTimeSignature;
};

#undef UE_API
