// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "HarmonixMetasound/MusicClock/MusicClockState.h"
#include "HarmonixMetasound/MusicClock/MusicClockTriggers.h"
#include "HarmonixMetasound/Analysis/MidiClockSongPos.h"
#include "HarmonixMetasound/MusicSource/MusicSource.h"
#include "HarmonixMetasound/MusicSource/MetasoundMusicSource.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMidi/MusicTimeInterval.h"
#include "HarmonixMidi/SongMaps.h"

#include "MusicClock.generated.h"

#define UE_API HARMONIXMETASOUND_API

/**
 * A read-only view into a music source's time.
 *
 * UMusicClock does not own or control playback. It observes an IMusicSource
 * and provides:
 *   - Current/previous musical position (FMidiSongPos)
 *   - Tempo, time signature, BPM queries
 *   - Beat/bar/section event broadcasting
 *   - Song map delegation for time conversions
 *
 * A single UMusicClock represents a single time stream. Calibrated streams
 * (experienced, video render) are separate clocks on the same source, each
 * with its own offset.
 */
UCLASS(MinimalAPI, BlueprintType)
class UMusicClock : public UObject
{
	GENERATED_BODY()

public:
	UE_API UMusicClock();
	UE_API virtual void BeginDestroy() override;

	/**
	 * Bind this clock to a music source, which resets it. The clock becomes a read-only view into that source.
	 * @param OffsetMs Real-time (wall-clock) milliseconds this clock's view sits from the source's time. Positive = ahead, negative = behind.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void SetSource(const TScriptInterface<IMusicSource>& InSource, float OffsetMs = 0.f);

	/** Get the source this clock is bound to. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API TScriptInterface<IMusicSource> GetSource() const;

	/** The real-time offset in milliseconds set with the source. Positive = ahead, negative = behind. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetOffsetMs() const;

	/**
	 * Update the clock for the current game frame.
	 * Called by the update subsystem. Pulls position from the source and computes deltas
	 */
	UE_API void UpdateForGameFrame();

	/**
	 * Fire everything this clock owes for the frame: timers, beat/bar/section changes, play
	 * state changes, and discontinuities.
	 */
	UE_API void BroadcastEventsForGameFrame();

	// ---- Triggers ----

	/**
	 * Add a trigger that fires each time this clock passes a position on Interval's grid. The grid stays on the song's
	 * bars through loops and seeks, restarting only where the time signature changes, and triggers with the same interval
	 * share it.
	 * The interval can't be None, its multiplier must be 1 to 255 and the offset multiplier -128 to 127. A pattern outside
	 * those ranges may be better suited to timestamp triggers at each position it needs.
	 *
	 * @param Interval   The grid's spacing and offset.
	 * @param bRepeating Whether the trigger stays after it fires. If false, it fires once.
	 * @param Delegate   Called with this clock's position, at most once a frame.
	 * @return A handle for RemoveSubdivisionTrigger, or an invalid handle, with an error logged, if Interval breaks these rules.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock|Triggers", meta = (DisplayName = "Add Subdivision Trigger"))
	UE_API FMusicSubdivisionTriggerHandle BP_AddSubdivisionTrigger(const FMusicTimeInterval& Interval, bool bRepeating, FOnMusicTrigger Delegate);

	/** Native equivalent of BP_AddSubdivisionTrigger. */
	UE_API FMusicSubdivisionTriggerHandle AddSubdivisionTrigger(const FMusicTimeInterval& Interval, bool bRepeating, FOnMusicTriggerNative Delegate);

	UFUNCTION(BlueprintCallable, Category = "MusicClock|Triggers")
	UE_API void RemoveSubdivisionTrigger(const FMusicSubdivisionTriggerHandle& Handle);

	/**
	 * Add a trigger that fires when this clock reaches Timestamp.
	 *
	 * @param Timestamp          The musical time to fire at.
	 * @param Quantization       Snaps Timestamp to a subdivision before it is compared.
	 * @param bTriggerDuringSeek Also fire when the clock seeks forward over Timestamp. Starting the clock counts as a seek.
	 * @param bRepeating         Whether the trigger stays after it fires, to fire again when the clock next reaches Timestamp.
	 * @param Delegate           Called with this clock's position.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock|Triggers", meta = (DisplayName = "Add Timestamp Trigger"))
	UE_API FMusicTimestampTriggerHandle BP_AddTimestampTrigger(
		const FMusicTimestamp& Timestamp,
		EMidiClockSubdivisionQuantization Quantization,
		bool bTriggerDuringSeek,
		bool bRepeating,
		FOnMusicTrigger Delegate);

	/** Native equivalent of BP_AddTimestampTrigger. */
	UE_API FMusicTimestampTriggerHandle AddTimestampTrigger(
		const FMusicTimestamp& Timestamp,
		EMidiClockSubdivisionQuantization Quantization,
		bool bTriggerDuringSeek,
		bool bRepeating,
		FOnMusicTriggerNative Delegate);

	UFUNCTION(BlueprintCallable, Category = "MusicClock|Triggers")
	UE_API void RemoveTimestampTrigger(const FMusicTimestampTriggerHandle& Handle);

	/**
	 * Snap a musical time to the nearest subdivision boundary.
	 * Returns Time unchanged when the source has no song maps to quantize against.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock|Triggers")
	UE_API FMusicTimestamp Quantize(const FMusicTimestamp& Time, EMidiClockSubdivisionQuantization QuantizationInterval, EMidiFileQuantizeDirection InDirection) const;

	// ---- State ----

	/** Get the current clock state (Stopped, Paused, Running). */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API EMusicClockState GetState() const;

	// ---- Position ----

	/** Get the current musical position for this frame. Unset until the source has one. */
	UE_API const TOptional<FMidiSongPos>& TryGetCurrentSongPos() const;

	/** Get the previous frame's musical position. Unset when there was none. */
	UE_API const TOptional<FMidiSongPos>& TryGetPreviousSongPos() const;

	/** The song position. Is Valid is false until the song has started and a position is known; unknown positions are empty, all zero. */
	//~ Blueprint only; C++ calls TryGetCurrentSongPos.
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API FMidiSongPos GetCurrentSongPos(bool& bIsValid) const;

	/** The song position on the previous frame. Is Valid is false when no position was known then, such as before the song started; unknown positions are empty, all zero. */
	//~ Blueprint only; C++ calls TryGetPreviousSongPos.
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API FMidiSongPos GetPreviousSongPos(bool& bIsValid) const;

	// ---- Deltas ----

	/** Fractional bars advanced this frame. 0 until two positions are known, and while not running. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetDeltaBar() const;

	/** Fractional beats advanced this frame. 0 until two positions are known, and while not running. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetDeltaBeat() const;

	// ---- Discontinuities ----

	/** Whether the source crossed a loop boundary this frame. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API bool LoopedThisFrame() const;

	/** Whether the source performed a non-contiguous time jump this frame. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API bool SeekedThisFrame() const;

	// ---- Loop Region ----

	/**
	 * The loop range the source is currently enforcing, as musical time. Whether the source can
	 * be told to loop is not asked here: the clock only observes, so set it on the source.
	 * Not Blueprint-exposed: that needs a noexport mirror for TRange, and nothing needs one yet.
	 * @return unset if the source does not have a loop region set.
	 */
	UE_API TOptional<Harmonix::FMusicTimeRange> GetLoopRegion() const;

	// ---- Song Map Delegation ----

	/** Get the song maps from the bound source, for time<->beat conversions. */
	UE_API const ISongMapEvaluator* GetSongMaps() const;

	// ---- Song Data ----

	/** Total length of the song in milliseconds. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetSongLengthMs() const;

	/** Remaining time until the end of the song in milliseconds. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetSongRemainingMs() const;

	// ---- Spatial ----

	/** Get the world-space location of the audio source, if available. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API TOptional<FVector> TryGetAudioSourceLocation() const;

	// ---- Events ----

	// The beat, bar and section events pass the clock's position on the frame it enters a new one.
	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent BeatEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent BarEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent SectionEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockPlayStateEvent PlayStateEvent;
	
	/** Broadcast on a seek or loop with the position before the jump (PreviousPos) and after it (NewPos). */
	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockTimeDiscontinuityEvent MusicTimeDiscontinuityEvent;

#if !UE_BUILD_SHIPPING
	UE_API FString GetDisplayName() const;
#endif

protected:

	FMusicClockTriggers Triggers;

	/** Fire the triggers this clock passed this frame. */
	UE_API void UpdateTriggers();

	/** Broadcast the discontinuity event if the position jumped this frame. */
	UE_API void BroadcastTimeDiscontinuities();

	/** Weak reference to the source UObject. Does not prevent GC. */
	TWeakObjectPtr<UObject> SourceObject;

	/** Cached interface pointer — valid only when SourceObject is valid. */
	IMusicSource* SourceInterfaceCache = nullptr;

	/** Get the source if still alive, or nullptr. */
	IMusicSource* GetValidSource() const;
	TOptional<FMidiSongPos> CurrentPos;
	TOptional<FMidiSongPos> PrevPos;

	// Event broadcasting state
	// The bar and beat last broadcast. Unset until the first broadcast, and after a reset.
	struct FBroadcastBarBeat
	{
		int32 Bar = 0;
		int32 Beat = 0;
	};
	TOptional<FBroadcastBarBeat> LastBroadcastBarBeat;
	FSongSection LastBroadcastSection;

	uint64 LastUpdateFrame = 0;
	uint64 LastBroadcastFrame = 0;

	EMusicClockState CachedClockState = EMusicClockState::Stopped;

	bool bPlayStateChangedThisFrame = false;
	bool bLoopedThisFrame = false;
	bool bSeekedThisFrame = false;

	// ---- Calibration Offset ----

	// Real (wall-clock) milliseconds, not song time.
	float RealTimeOffsetMs = 0.f;

	/**
	 * Whether the source has looped at least once since binding (reset on seek).
	 * Gates negative-offset loop wrapping: on the first pass a negative offset
	 * stays before the song start instead of wrapping to the loop end.
	 */
	bool bSourceHasLooped = false;

	// An anchored offset clock's jumps at its last lookup, so it flags a seek or loop when its own position reaches one.
	TOptional<FMetasoundMusicSourceJumps> LastOffsetJumps;

	/** Take the source's current position, offset arithmetically, and the seek or loop it reports. Unanchored clocks only. */
	UE_API void FollowSourcePosition(const IMusicSource& Source, Harmonix::ESourceJump Jump);

	/**
	 * The song position RealTimeOffsetMs of real time from the source's current position, ParentPos, with loop wrapping.
	 * The real-time offset is added as song time, which is exact only at speed 1. Unanchored clocks only.
	 * Sets bOutLooped if the offset position crossed a loop boundary this frame.
	 */
	UE_API TOptional<FMidiSongPos> ComputeSongPosAtRealTimeOffset(const IMusicSource* Source, const FMidiSongPos& ParentPos,
		bool& bOutLooped) const;

	/** Clear position, playback speed, and loop/seek tracking to what a stopped clock reports. */
	UE_API void ResetPlayback();

	/** Broadcast beat, bar, and section events if thresholds were crossed this frame. */
	UE_API void BroadcastSongPosChanges();
};

#undef UE_API
