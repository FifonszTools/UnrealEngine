// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/Interface.h"
#include "HarmonixMetasound/MusicClock/TimeSource.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMidi/MusicTimeRange.h"
#include "HarmonixMidi/SongMaps.h"

#include "MusicSource.generated.h"

#define UE_API HARMONIXMETASOUND_API

UINTERFACE(MinimalAPI, BlueprintType, meta = (CannotImplementInterfaceInBlueprint))
class UMusicSource : public UInterface
{
	GENERATED_BODY()
};

/**
 * Interface for objects that produce musical time.
 *
 * An IMusicSource is the owner of a music playback stream. It provides:
 *   - Transport controls (Start/Stop/Pause/Continue)
 *   - Current musical position (FMidiSongPos)
 *   - Song map access for time<->beat conversions
 *   - Discontinuity detection (loop/seek)
 *
 * A single IMusicSource produces one uncalibrated time stream.
 */
class IMusicSource
{
	GENERATED_BODY()

public:

	// ---- Transport Controls ----
	// The source owns playback. Consumers (UMusicClock) are read-only views.

	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void Start() = 0;

	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void Pause() = 0;

	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void Continue() = 0;

	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void Stop() = 0;

	/**
	 * Seek to a musical position.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void Seek(const FMusicTimestamp& Timestamp) {}

	// ---- Source State ----

	/** Get the current transport state of the source (Stopped, Preparing, Paused, Running). */
	virtual Harmonix::ESourceState GetSourceState() const = 0;

	/** How the source changed over its last Update: its state before and after, and whether its position jumped. */
	virtual Harmonix::FSourceTransition GetLatestTransition() const = 0;

	/** Whether the source is currently producing musical time. */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual bool IsPlaying() const { return GetSourceState() == Harmonix::ESourceState::Running; }

	/** Whether the source is stopped (not producing time, position at zero). */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual bool IsStopped() const { return GetSourceState() == Harmonix::ESourceState::Stopped; }

	/** Whether the source intends to run but is waiting for data (e.g., Metasound not yet connected). */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual bool IsPreparing() const { return GetSourceState() == Harmonix::ESourceState::Preparing; }

	// ---- Time Production ----

	/** The current musical position, updated once per frame via Update(). Unset until the source has one. */
	virtual const TOptional<FMidiSongPos>& TryGetCurrentSongPos() const = 0;

	/**
	 * The audio renderer's jittery position, before it becomes the stable current position.
	 * Prefer TryGetCurrentSongPos unless you know you need the raw audio render time.
	 */
	virtual const TOptional<FMidiSongPos>& TryGetCurrentRawSongPos() const { return TryGetCurrentSongPos(); }

	/** The previous frame's musical position. Unset when there was none. */
	virtual const TOptional<FMidiSongPos>& TryGetPreviousSongPos() const = 0;

	/** The song maps used to convert between time and musical position. */
	virtual const ISongMapEvaluator* GetCurrentSongMapEvaluator() const = 0;

	/** The current playback speed multiplier. */
	virtual float GetCurrentSpeed() const = 0;

	// ---- Loop Region ----
	
	/**
	 * The loop range currently applied to the music source
	 * @return unset if no loop is active, or if this source cannot loop.
	 */
	virtual TOptional<Harmonix::FMusicTimeRange> GetLoopRegion() const { return {}; }

	/**
	 * Request a loop of NumBars whole bars starting at StartBar. Bars are 1-BASED
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void SetLoopRegion(int32 StartBar, int32 NumBars) {}

	/** Clear any active loop range. */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void ClearLoopRegion() {}

	// ---- Tempo & Time Signature Control ----

	/**
	 * Set the tempo in BPM.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void SetTempo(float BPM) {}

	/**
	 * Set the time signature.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void SetTimeSignature(int32 Numerator, int32 Denominator) {}

	/**
	 * Set the playback speed multiplier (1.0 = normal speed).
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicSource")
	virtual void SetSpeed(float Speed) {}

	// ---- Spatial ----

	/** Get the world-space location of the audio source, if available. */
	virtual TOptional<FVector> TryGetAudioSourceLocation() const = 0;

	// ---- Update ----

	/**
	 * Called once per frame by the update subsystem.
	 * Implementations should refresh their internal position state.
	 */
	virtual void Update() = 0;

	// ---- Debug ----

#if !UE_BUILD_SHIPPING
	virtual FString GetDisplayName() const = 0;
#endif
};

#undef UE_API
