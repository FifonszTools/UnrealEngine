// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "HarmonixMetasound/MusicSource/MusicSource.h"
#include "HarmonixMetasound/MusicClock/TimeSource.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMidi/SongMaps.h"
#include "HarmonixMidi/MidiFile.h"
#include "HarmonixMidi/MusicTimeRange.h"

#include "RuntimeMusicSource.generated.h"

#define UE_API HARMONIXMETASOUND_API

/**
 * A music source that combines an ITimeSource (providing raw time in seconds)
 * with an ISongMapEvaluator (providing time-to-musical-position mapping).
 *
 * This is the "simple" music source for non-Metasound use cases:
 * wall clock, animation-driven, media-driven, etc. The specific time
 * behavior is determined by which ITimeSource implementation is provided.
 *
 * Transport controls delegate to the ITimeSource if it supports them
 * (e.g., FWorldTimeSourceController has Start/Stop/Pause/Continue).
 */
UCLASS(MinimalAPI, BlueprintType)
class URuntimeMusicSource : public UObject, public IMusicSource
{
	GENERATED_BODY()

public:

	UE_API virtual void BeginDestroy() override;

	/**
	 * Initialize this source with a time source and song maps.
	 *
	 * @param InTimeSource   Provides raw elapsed time in seconds.
	 * @param InSongMaps     Provides time<->musical position mapping. Can be null for default maps.
	 */
	UE_API void Initialize(TSharedPtr<Harmonix::ITimeSource> InTimeSource, const ISongMapEvaluator* InSongMaps);

	/**
	 * Initialize from a MIDI file's song maps.
	 */
	UE_API void InitializeWithMidi(TSharedPtr<Harmonix::ITimeSource> InTimeSource, UMidiFile* InMidiFile);

	/** Get the underlying time source. */
	TSharedPtr<Harmonix::ITimeSource> GetTimeSource() const { return TimeSource; }

	/**
	 * Where Start() begins, in seconds from the beginning of the content. Applied on every Start,
	 * not just the first, so a restarted source returns to the same position.
	 */
	void SetStartPositionSeconds(float InStartPositionSeconds) { StartPositionSeconds = InStartPositionSeconds; }
	float GetStartPositionSeconds() const { return StartPositionSeconds; }

	// ---- IMusicSource ----

	virtual void Start() override;
	virtual void Pause() override;
	virtual void Continue() override;
	virtual void Stop() override;

	virtual Harmonix::ESourceState GetSourceState() const override;
	virtual Harmonix::FSourceTransition GetLatestTransition() const override;

	virtual const TOptional<FMidiSongPos>& TryGetCurrentSongPos() const override;
	virtual const TOptional<FMidiSongPos>& TryGetPreviousSongPos() const override;
	virtual const ISongMapEvaluator* GetCurrentSongMapEvaluator() const override;
	virtual float GetCurrentSpeed() const override;

	virtual TOptional<Harmonix::FMusicTimeRange> GetLoopRegion() const override;

	UE_API virtual void SetLoopRegion(int32 StartBar, int32 NumBars) override;
	UE_API virtual void ClearLoopRegion() override;

	virtual void Seek(const FMusicTimestamp& Timestamp) override;
	virtual void SetTempo(float BPM) override;
	virtual void SetTimeSignature(int32 Numerator, int32 Denominator) override;
	virtual void SetSpeed(float Speed) override;

	virtual TOptional<FVector> TryGetAudioSourceLocation() const override;

	virtual void Update() override;

#if !UE_BUILD_SHIPPING
	virtual FString GetDisplayName() const override;
#endif

private:

	TSharedPtr<Harmonix::ITimeSource> TimeSource;

	/** Seconds into the content that Start() begins from. */
	float StartPositionSeconds = 0.f;

	/** External song maps (from MIDI file). */
	TWeakObjectPtr<UMidiFile> MidiFile;

	/** Default maps used when no external maps are provided. */
	FSongMaps DefaultMaps;

	TOptional<FMidiSongPos> CurrentPos;
	TOptional<FMidiSongPos> PrevPos;

	/** The requested loop region, as musical time. */
	TOptional<Harmonix::FMusicTimeRange> LoopRange = {};

	void ApplyLoopRegionToTimeSource();

	/** Get the active song map evaluator (MIDI file maps or DefaultMaps). */
	const ISongMapEvaluator* GetMaps() const;
};

#undef UE_API
