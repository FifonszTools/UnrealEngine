// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Components/ActorComponent.h"
#include "Evaluation/IMovieSceneCustomClockSource.h"
#include "Harmonix/MusicalTimebase.h"
#include "HarmonixMetasound/MusicClock/MusicClockState.h"
#include "HarmonixMetasound/MusicClock/MusicClockTriggers.h"
#include "HarmonixMetasound/MusicSource/MusicSource.h"
#include "HarmonixMidi/MidiSongPos.h"
#include "HarmonixMidi/MusicTimeInterval.h"
#include "HarmonixMidi/SongMaps.h"
#include "MusicEnvironmentClockSource.h"
#include "MusicClockTypes.h"
#include "StructUtils/InstancedStruct.h"

#include "MusicClockComponent.generated.h"

#define UE_API HARMONIXMETASOUND_API

DECLARE_LOG_CATEGORY_EXTERN(LogMusicClock, Log, All)

namespace Metasound { class FMetasoundGenerator; }
struct FMusicalTimeSpan;
class UAudioComponent;
class UMusicClock;

UENUM(BlueprintType)
enum class EMusicClockDriveMethod : uint8
{
	WallClock,
	MetaSound,
	Custom
};


DECLARE_DYNAMIC_MULTICAST_DELEGATE(FMusicClockConnected);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FMusicClockDisconnected);

UCLASS(MinimalAPI, ClassGroup = (MetaSoundMusic), PrioritizeCategories = "MusicClock", meta = (BlueprintSpawnableComponent, DisplayName = "Music Clock", ScriptName = MusicClockComponent))
class UMusicClockComponent : public UActorComponent, public IMusicEnvironmentClockSource
{
	GENERATED_BODY()

public:
	// Sets default values for this component's properties
	UE_API UMusicClockComponent();

	/**
	 * Start this clock ticking and start tracking music time
	 * Same as "Start()"
	 *
	 * Setting bReset to true will restart (trigger "Stop" and then "Start") the clock is already Running
	 */
	UE_API void Activate(bool bReset) override;

	/**
	 * Stop this clock ticking and stop tracking music time
	 * Same as "Stop()"
	 */
	UE_API void Deactivate() override;
	
	UE_API void BeginPlay() override;
	UE_API void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	UE_API void BeginDestroy() override;
	
	UPROPERTY(EditAnywhere, Category = "MusicClock")
	EMusicClockDriveMethod DriveMethod = EMusicClockDriveMethod::MetaSound;

	UPROPERTY(EditAnywhere, Category = "MusicClock", meta = (EditCondition = "DriveMethod == EMusicClockDriveMethod::MetaSound", EditConditionHides))
	FName MetasoundOutputName = "MIDI Clock";

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "MusicClock", meta = (EditCondition = "DriveMethod == EMusicClockDriveMethod::MetaSound", EditConditionHides))
	TObjectPtr<UAudioComponent> MetasoundsAudioComponent;

	UPROPERTY(EditAnywhere, Category = "MusicClock", meta = (EditCondition = "DriveMethod == EMusicClockDriveMethod::WallClock", EditConditionHides))
	TObjectPtr<UMidiFile> TempoMap;

	UPROPERTY(EditAnywhere, Category = "MusicClock", meta = (EditCondition = "DriveMethod == EMusicClockDriveMethod::WallClock", EditConditionHides))
	float StartPositionSeconds = 0.0f;

	UPROPERTY(EditAnywhere, Category = "MusicClock", NoClear, meta = (EditCondition = "DriveMethod == EMusicClockDriveMethod::Custom"))
	TInstancedStruct<FMusicClockSettingsBase> MusicClockSettings = TInstancedStruct<FMetasoundMusicClockSettings>::Make();

	/**
	 * Start the clock ticking and tracking music time
	 * Same as "Activate"
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void Start();

	/**
	 * Pause the clock at the current running time
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void Pause();

	/**
	 * Continue the clock from paused
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void Continue();

	/**
	 * Stop this clock ticking and no longer track music time
	 * Same as "Deactivate"
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void Stop();

	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API EMusicClockState GetState() const;
	
	// Set the tempo map when running off of wall clock
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void SetTempoMapForWallClock(UMidiFile* InTempoMap);

	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void SetRunPastMusicEnd(bool bRunPastMusicEnd);

	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API bool GetRunPastMusicEnd() const;

	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API const TArray<FSongSection>& GetSongSections() const;

	/** Fractional bars advanced this frame. 0 until two positions are known, and while not running. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetDeltaBar(ECalibratedMusicTimebase Timebase) const;

	/** Fractional beats advanced this frame. 0 until two positions are known, and while not running. */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetDeltaBeat(ECalibratedMusicTimebase Timebase) const;

	/** The song position for the timebase. Is Valid is false until the song has started and a position is known; unknown positions are empty, all zero. */
	//~ Blueprint only; C++ calls TryGetSongPos.
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API FMidiSongPos GetSongPos(bool& bIsValid, ECalibratedMusicTimebase Timebase) const;

	/** The song position for the timebase on the previous frame. Is Valid is false when no position was known then, such as before the song started; unknown positions are empty, all zero. */
	//~ Blueprint only; C++ calls TryGetPreviousSongPos.
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API FMidiSongPos GetPreviousSongPos(bool& bIsValid, ECalibratedMusicTimebase Timebase) const;

	/** Unset until the clock has a position. */
	UE_API const TOptional<FMidiSongPos>& TryGetSongPos(ECalibratedMusicTimebase Timebase) const;

	/** Unset when there was none. */
	UE_API const TOptional<FMidiSongPos>& TryGetPreviousSongPos(ECalibratedMusicTimebase Timebase) const;

	/** Returns the remaining time until the end of the MIDI in milliseconds based on the timestamp corresponding to the passed Timebase */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float GetSongRemainingMs(ECalibratedMusicTimebase Timebase) const;

	/** Returns true if there was a seek in the specified timebase */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API bool SeekedThisFrame(ECalibratedMusicTimebase Timebase) const;

	/** Returns true if there was a seek in the specified timebase */
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API bool LoopedThisFrame(ECalibratedMusicTimebase Timebase) const;

	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API TOptional<FVector> TryGetAudioSourceLocation() const;

	UFUNCTION(BlueprintPure, Category = "Count In")
	UE_API float GetCountInSeconds() const;

	UFUNCTION(BlueprintPure, Category = "Tick")
	UE_API float TickToMs(float Tick) const;

	/* Convert zero indexed fractional beat to Ms */ 
	UFUNCTION(BlueprintPure, Category = "Beat")
	UE_API float BeatToMs(float Beat) const;

	/* Convert Ms to zero indexed fractional beat */
	UFUNCTION(BlueprintPure, Category = "Beat")
	UE_API float MsToBeat(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Beat")
	UE_API float GetMsPerBeatAtMs(float Ms) const;

	/* Beats in the bar */
	UFUNCTION(BlueprintPure, Category = "Beat")
	UE_API float GetNumBeatsInBarAtMs(float Ms) const;

	/* One indexed fractional beat in the bar */
	UFUNCTION(BlueprintPure, Category = "Beat")
	UE_API float GetBeatInBarAtMs(float Ms) const;
	
	/* Convert zero indexed fractional bar, including count-in, to Ms */
	UFUNCTION(BlueprintPure, Category = "Bar")
	UE_API float BarToMs(float Bar) const;

	UFUNCTION(BlueprintPure, Category = "Bar")
	UE_API float GetMsPerBarAtMs(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Section")
	UE_API FString GetSectionNameAtMs(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Section")
	UE_API float GetSectionLengthMsAtMs(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Section")
	UE_API float GetSectionStartMsAtMs(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Section")
	UE_API float GetSectionEndMsAtMs(float Ms) const;

	UFUNCTION(BlueprintPure, Category = "Section")
	UE_API int32 GetNumSections() const;

	UFUNCTION(BlueprintPure, Category = "Song Data")
	UE_API float GetSongLengthMs() const;

	UFUNCTION(BlueprintPure, Category = "Song Data")
	UE_API float GetSongLengthBeats() const;

	UFUNCTION(BlueprintPure, Category = "Song Data")
	UE_API float GetSongLengthBars() const;

	UE_API const ISongMapEvaluator& GetSongMaps() const;

	/**
	 * Add a trigger that fires each time the clock passes a position on Interval's grid in Timebase. The grid stays on
	 * the song's bars through loops and seeks, restarting only where the time signature changes, and triggers with the
	 * same interval and timebase share it.
	 * The interval can't be None, its multiplier must be 1 to 255 and the offset multiplier -128 to 127. A pattern outside
	 * those ranges may be better suited to timestamp triggers at each position it needs.
	 *
	 * @param Interval   The grid's spacing and offset.
	 * @param Timebase   The timebase whose position is tested.
	 * @param bRepeating Whether the trigger stays after it fires. If false, it fires once.
	 * @param Delegate   Called with the clock's position in Timebase, at most once a frame.
	 * @return A handle for RemoveSubdivisionTrigger, or an invalid handle, with an error logged, if Interval breaks these rules.
	 */
	UFUNCTION(BlueprintCallable, Category = "Music|Triggers", meta = (DisplayName = "Add Subdivision Trigger"))
	UE_API FMusicSubdivisionTriggerHandle BP_AddSubdivisionTrigger(const FMusicTimeInterval& Interval, ECalibratedMusicTimebase Timebase, bool bRepeating, FOnMusicTrigger Delegate);

	/** Native equivalent of BP_AddSubdivisionTrigger. */
	UE_API FMusicSubdivisionTriggerHandle AddSubdivisionTrigger(const FMusicTimeInterval& Interval, ECalibratedMusicTimebase Timebase, bool bRepeating, FOnMusicTriggerNative Delegate);

	UFUNCTION(BlueprintCallable, Category = "Music|Triggers")
	UE_API void RemoveSubdivisionTrigger(const FMusicSubdivisionTriggerHandle& Handle);

	/**
	 * Add a trigger that fires when the clock reaches Timestamp in Timebase.
	 *
	 * @param Timestamp          The musical time to fire at.
	 * @param Timebase           The timebase whose position is tested.
	 * @param Quantization       Snaps Timestamp to a subdivision before it is compared.
	 * @param bTriggerDuringSeek Also fire when the clock seeks forward over Timestamp. Starting the clock counts as a seek.
	 * @param bRepeating         Whether the trigger stays after it fires, to fire again when the clock next reaches Timestamp.
	 * @param Delegate           Called with the clock's position in Timebase.
	 */
	UFUNCTION(BlueprintCallable, Category = "Music|Triggers", meta = (DisplayName = "Add Timestamp Trigger"))
	UE_API FMusicTimestampTriggerHandle BP_AddTimestampTrigger(
		const FMusicTimestamp& Timestamp,
		ECalibratedMusicTimebase Timebase,
		EMidiClockSubdivisionQuantization Quantization,
		bool bTriggerDuringSeek,
		bool bRepeating,
		FOnMusicTrigger Delegate);

	/** Native equivalent of BP_AddTimestampTrigger. */
	UE_API FMusicTimestampTriggerHandle AddTimestampTrigger(
		const FMusicTimestamp& Timestamp,
		ECalibratedMusicTimebase Timebase,
		EMidiClockSubdivisionQuantization Quantization,
		bool bTriggerDuringSeek,
		bool bRepeating,
		FOnMusicTriggerNative Delegate);

	UFUNCTION(BlueprintCallable, Category = "Music|Triggers")
	UE_API void RemoveTimestampTrigger(const FMusicTimestampTriggerHandle& Handle);

	UFUNCTION(BlueprintCallable, Category = "Music|Triggers")
	UE_API FMusicTimestamp Quantize(const FMusicTimestamp& Time, EMidiClockSubdivisionQuantization QuantizationInterval, EMidiFileQuantizeDirection InDirection) const;

#if !UE_BUILD_SHIPPING
	// A short string description of the clock, for debugging, like song name or animation name or whatever is driving it.
	UE_API FString GetDisplayName() const;

	// Sets the DisplayName. Will be used by GetDisplayName if set, otherwise falls back to the music source.
	UE_API void SetDisplayName(FString Name);
#endif

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MusicClock")
	ECalibratedMusicTimebase TimebaseForBarAndBeatEvents = ECalibratedMusicTimebase::VideoRenderTime;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockPlayStateEvent PlayStateEvent;

	// The beat, bar and section events pass the clock's position on the frame it enters a new one.
	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent BeatEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent BarEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMidiSongPosEvent SectionEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockConnected MusicClockConnectedEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockDisconnected MusicClockDisconnectedEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockTimeDiscontinuityEvent AudioRenderMusicTimeDiscontinuityEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockTimeDiscontinuityEvent PlayerExperienceMusicTimeDiscontinuityEvent;

	UPROPERTY(BlueprintAssignable, Category = "MusicClock")
	FMusicClockTimeDiscontinuityEvent VideoRenderMusicTimeDiscontinuityEvent;

	// Set the default tempo, only call when there's no tempo map.
	UE_API void SetDefaultTempo(float TempoBpm);
	// Set the default time signature numerator, only call when there's no tempo map.
	UE_API void SetDefaultTimeSignatureNum(int Num);
	// Set the default time signature denominator, only call when there's no tempo map.
	UE_API void SetDefaultTimeSignatureDenom(int Denom);

protected:

	/**
	 * Default Tempo (BPM)
	 * used for Wall clock with no tempo map
	 *
	 * NOT THE CURRENT RUNNING TEMPO
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MusicClock|Defaults")
	float DefaultTempo = 120.0f;

	/**
	 * Default Time Signature (Numerator)
	 * used for the Wall Clock with no tempo map
	 *
	 * NOT THE CURRENT RUNNING TIME SIG
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MusicClock|Defaults")
	int DefaultTimeSignatureNum = 4;

	/**
	 * Default Time Signature (Denominator) 
	 * used for the Wall clock with no tempo map
	 *
	 * NOT THE CURRENT RUNNING TIME SIG
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MusicClock|Defaults")
	int DefaultTimeSignatureDenom = 4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MusicClock")
	bool RunPastMusicEnd = false;

public:
	UFUNCTION(BlueprintPure, Category = "MusicClock")
	UE_API float MeasureSpanProgress(const FMusicalTimeSpan& Span, ECalibratedMusicTimebase Timebase) const;

	UFUNCTION(BlueprintCallable, Category = "Audio|MusicClock", meta = (WorldContext = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
	static UE_API UMusicClockComponent* CreateMetasoundDrivenMusicClock(UObject* WorldContextObject, UAudioComponent* InAudioComponent, FName MetasoundOuputPinName = "MIDI Clock", bool Start = true, bool bPersistAcrossLevelTransition = false);

	UFUNCTION(BlueprintCallable, Category = "Audio|MusicClock", meta = (WorldContext = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
	static UE_API UMusicClockComponent* CreateWallClockDrivenMusicClock(UObject* WorldContextObject, UMidiFile* WithTempoMap, bool Start = true, bool bPersistAcrossLevelTransition = false);

	static UE_API UMusicClockComponent* CreateMusicClockWithSettings(UObject* WorldContextObject, TInstancedStruct<FMusicClockSettingsBase> MusicClockSettings, bool Start = true, bool bPersistAcrossLevelTransition = false);

	template<typename MusicClockSettingsType = FMusicClockSettingsBase>
	static UMusicClockComponent* CreateMusicClockWithSettings(UObject* WorldContextObject, const MusicClockSettingsType& InMusicClockSettings, bool Start = true, bool bPersistAcrossLevelTransition = false)
	{
		return CreateMusicClockWithSettings(WorldContextObject, TInstancedStruct<FMusicClockSettingsBase>::Make(InMusicClockSettings), Start, bPersistAcrossLevelTransition);
	}

	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API bool ConnectToMetasoundOnAudioComponent(UAudioComponent* InAudioComponent);

	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void ConnectToWallClockForMidi(UMidiFile* InTempoMap);
	UE_API void ConnectToWallClockForMidi(UMidiFile* InTempoMap, float InStartPositionSeconds);

	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void ConnectToCustomClockWithSettings(TInstancedStruct<FMusicClockSettingsBase> InMusicClockSettings);
	
	template<typename MusicClockSettingsType = FMusicClockSettingsBase>
	void ConnectToCustomClockWithSettings(const MusicClockSettingsType& InMusicClockSettings)
	{
		ConnectToCustomClockWithSettings(TInstancedStruct<FMusicClockSettingsBase>::Make(InMusicClockSettings));
	}

	/**
	 * Observe a source that the caller owns and keeps tracked with the update subsystem. Start, Pause, Continue
	 * and Stop are forwarded to it, and it stays assigned across Stop and Start until another source or
	 * Connect call replaces it. Null detaches it. Positions are unset from Stop until the next Start.
	 *
	 * @param InSource              The source to observe.
	 * @param SourceStreamTimebase  The timebase the source reports positions in. Calibration offsets are taken from it.
	 */
	UFUNCTION(BlueprintCallable, Category = "MusicClock")
	UE_API void SetMusicSource(TScriptInterface<IMusicSource> InSource, ECalibratedMusicTimebase SourceStreamTimebase = ECalibratedMusicTimebase::AudioRenderTime);

	/** The position SongTimeOffsetMs of song time (tempo-map time, not wall-clock time) past the current one. */
	UE_DEPRECATED(6.0, "The offset is song time, not wall-clock time, and callers misread it. Use TryGetSongPos.")
	UE_API FMidiSongPos CalculateSongPosWithOffset(float SongTimeOffsetMs, ECalibratedMusicTimebase Timebase) const;

	// vvv BEGIN  IMusicEnvironmentClockSource Implementation vvv
	// Positions are in the VideoRenderTime timebase.
	UE_API virtual float GetPositionSeconds() const override;
	UE_API virtual FMusicalTime GetPositionMusicalTime() const override;
	UE_API virtual FMusicalTime GetPositionMusicalTime(const FMusicalTime& SourceSpaceOffset) const override;
	UE_API virtual int32 GetPositionAbsoluteTick() const override;
	UE_API virtual int32 GetPositionAbsoluteTick(const FMusicalTime& SourceSpaceOffset) const override;
	UE_API virtual FMusicalTime Quantize(const FMusicalTime& MusicalTime, int32 QuantizationInterval, UFrameBasedMusicMap::EQuantizeDirection Direction = UFrameBasedMusicMap::EQuantizeDirection::Nearest) const override;
	virtual bool CanAuditionInEditor() const override { return false; }
	// ^^^ END IMusicEnvironmentClockSource Implementation ^^^
	
	bool HasMusicSource() const { return MusicSource.GetObject() != nullptr; }

	/** The source this clock observes, whether built from settings or assigned with SetMusicSource. */
	UE_API TScriptInterface<IMusicSource> GetMusicSource() const;

private:
	friend class  UMidiClockUpdateSubsystem;

	/** Not duplicated: bMusicSourceIsExternal isn't either, so a copy would release a source its owner still uses. */
	UPROPERTY(Transient, DuplicateTransient)
	TScriptInterface<IMusicSource> MusicSource;

	/** Whether MusicSource came from SetMusicSource, so its owner, not this component, controls its lifetime. */
	bool bMusicSourceIsExternal = false;

	/** The timebase MusicSource reports in, kept to reattach the clocks to a source held across Stop. */
	ECalibratedMusicTimebase MusicSourceStreamTimebase = ECalibratedMusicTimebase::AudioRenderTime;

	/**
	 * One read-only clock per calibrated timebase, each observing MusicSource with the calibration
	 * offset for its timebase. Default subobjects that outlive any one source, so triggers added to
	 * them survive a reconnect. While disconnected they have no source and report Stopped.
	 *
	 * Instanced, so a component made from a template keeps its own clocks instead of copying the
	 * template's.
	 */
	UPROPERTY(Transient, Instanced)
	TArray<TObjectPtr<UMusicClock>> Clocks;

	FSongMaps DefaultMaps;

#if !UE_BUILD_SHIPPING
	// Holds a name for display, ideally shows the original source for the clock.
	FString DisplayName;
#endif

	static TNotNull<UMusicClockComponent*> CreateMusicClockShared(UObject* WorldContextObject, bool bPersistAcrossLevelTransition);
	
	UE_API void CreateBackend();
	UE_API void MakeDefaultSongMap();

	/**
	 * The settings describing how this component is configured, whether they came from
	 * MusicClockSettings or from the drive-method-specific properties. The one place the inline
	 * MetaSound and wall clock properties are translated into a settings struct.
	 */
	UE_API TInstancedStruct<FMusicClockSettingsBase> MakeEffectiveClockSettings() const;

	UE_API TInstancedStruct<FMusicClockSettingsBase> MakeWallClockSettings() const;

	/** Build MusicSource from ClockSettings and point the clocks at it. */
	UE_API bool ConnectToMusicSource(const TInstancedStruct<FMusicClockSettingsBase>& ClockSettings);

	/** Make Source, already detached from any previous one, the MusicSource, attach the clocks, and start it if this component is active. */
	UE_API void AttachMusicSource(const TScriptInterface<IMusicSource>& Source, ECalibratedMusicTimebase SourceStreamTimebase);

	/**
	 * Stop MusicSource. A settings-built source is torn down; an external one stays assigned, with the
	 * clocks detached from it until Activate reattaches them.
	 */
	UE_API void StopMusicSource();

	/** Whether the clocks observe MusicSource. False while an external source is held across Stop. */
	UE_API bool AreClocksAttached() const;

	/** Point every clock at MusicSource and forward their delegates. */
	UE_API void AttachClocks();

	/**
	 * Detach every clock from its source and stop forwarding their delegates. Returns whether the
	 * clock was playing, so the caller owes listeners a Stopped.
	 */
	[[nodiscard]] UE_API bool DetachClocks();

	/** Drop MusicSource, untracking it unless it is external. Leaves the clocks alone. */
	UE_API void ReleaseMusicSource();

	/**
	 * Tear down MusicSource and detach the clocks from it, then broadcast Stopped if the clock was
	 * playing. Safe to call when nothing is connected.
	 */
	UE_API void DisconnectFromMusicSource();

	/**
	 * DisconnectFromMusicSource without the Stopped broadcast. Returns whether the clock was playing,
	 * so the caller owes listeners a Stopped once it has finished changing the component.
	 */
	[[nodiscard]] UE_API bool DetachFromMusicSource();

	/**
	 * The clock observing the requested timebase, connected or not. A timebase without its own clock
	 * resolves to the AudioRenderTime clock: RawAudioRenderTime, because the raw stream is read
	 * straight off the source rather than through a clock, and any out-of-range value.
	 */
	UE_API UMusicClock& GetMusicClock(ECalibratedMusicTimebase Timebase) const;

	// ---- Music source event forwarding ----
	// The clocks' delegates are dynamic, so forwarding needs UFUNCTION handlers. Bar/beat/section
	// come from one clock (TimebaseForBarAndBeatEvents); discontinuities need one handler per
	// timebase, because the delegate signature carries no clock identity.

	UFUNCTION()
	UE_API void HandleClockBeat(const FMidiSongPos& SongPos);

	UFUNCTION()
	UE_API void HandleClockBar(const FMidiSongPos& SongPos);

	UFUNCTION()
	UE_API void HandleClockSection(const FMidiSongPos& SongPos);

	UFUNCTION()
	UE_API void HandleClockPlayState(EMusicClockState State);

	UFUNCTION()
	UE_API void HandleAudioRenderDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos);

	UFUNCTION()
	UE_API void HandleExperiencedDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos);

	UFUNCTION()
	UE_API void HandleVideoRenderDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos);

	UE_API void UpdateClock();
};

#undef UE_API
