// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Components/AudioComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Harmonix.h"
#include "HarmonixMetasound/Components/MusicClockComponent.h"
#include "HarmonixMetasound/MusicClock/MusicClock.h"
#include "HarmonixMetasound/MusicSource/MetasoundMusicSource.h"
#include "HarmonixMetasound/Subsystems/MidiClockUpdateSubsystem.h"
#include "HarmonixMidi/MusicTimeSpan.h"
#include "Misc/ScopeExit.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MusicClockComponent)

DEFINE_LOG_CATEGORY(LogMusicClock)

namespace MusicClockComponent
{
	struct FClockedTimebase
	{
		ECalibratedMusicTimebase Timebase;
		FName SubobjectName;
	};

	/** The timebases that get their own clock. RawAudioRenderTime shares the AudioRenderTime clock. */
	const FClockedTimebase ClockedTimebases[] =
	{
		{ ECalibratedMusicTimebase::AudioRenderTime, "AudioRenderClock" },
		{ ECalibratedMusicTimebase::ExperiencedTime, "ExperiencedClock" },
		{ ECalibratedMusicTimebase::VideoRenderTime, "VideoRenderClock" }
	};

	/** How far a timebase sits from the audio renderer, in ms. Negative is behind it. */
	float LatencyFromAudioRenderMs(ECalibratedMusicTimebase Timebase)
	{
		switch (Timebase)
		{
		case ECalibratedMusicTimebase::ExperiencedTime:
			return -FHarmonixModule::GetMeasuredUserExperienceAndReactionToAudioRenderOffsetMs();
		case ECalibratedMusicTimebase::VideoRenderTime:
			return -FHarmonixModule::GetMeasuredVideoToAudioRenderOffsetMs();
		default:
			return 0.0f;
		}
	}

	/**
	 * The offset a clock needs to view a stream that is already in SourceTimebase as TargetTimebase.
	 *
	 * A source in AudioRenderTime yields 0 / -UserExp / -Video, and a source in ExperiencedTime yields
	 * +UserExp / 0 / UserExp-Video.
	 */
	float CalibrationOffsetMs(ECalibratedMusicTimebase TargetTimebase, ECalibratedMusicTimebase SourceTimebase)
	{
		return LatencyFromAudioRenderMs(TargetTimebase) - LatencyFromAudioRenderMs(SourceTimebase);
	}
}

UMusicClockComponent::UMusicClockComponent()
{
	MakeDefaultSongMap();
	PrimaryComponentTick.bCanEverTick = false;
	bAutoActivate = false;

	// Create clocks for all desired timebases as subobjects. They will persist across activation and MusicSource changes.
	Clocks.SetNum(static_cast<int32>(ECalibratedMusicTimebase::Count));
	for (const MusicClockComponent::FClockedTimebase& Clocked : MusicClockComponent::ClockedTimebases)
	{
		const bool bTransient = true;
		Clocks[static_cast<int32>(Clocked.Timebase)] = CreateDefaultSubobject<UMusicClock>(Clocked.SubobjectName, bTransient);
	}
}

TNotNull<UMusicClockComponent*> UMusicClockComponent::CreateMusicClockShared(UObject* WorldContextObject, bool bPersistAcrossLevelTransition)
{
	// Mirroring UGameplayStatics::CreateSound2D / FAudioDevice::CreateComponent:
	// - If we have an owning actor, register with them, use them as the Outer
	// - If not, register with the world, use the transient package as the Outer
	// - But if we want to persist through level transitions, don't register at all

	AActor* OwningActor = nullptr;
	UWorld* World = nullptr;
	if (!bPersistAcrossLevelTransition && WorldContextObject)
	{
		OwningActor = Cast<AActor>(WorldContextObject);
		if (!OwningActor)
		{
			OwningActor = WorldContextObject->GetTypedOuter<AActor>();
		}

		World = WorldContextObject->GetWorld();
	}

	UObject* OuterToUse = OwningActor ? OwningActor : GetTransientPackageAsObject();
	TNotNull<UMusicClockComponent*> NewClock = NewObject<UMusicClockComponent>(OuterToUse);

	if (NewClock->GetOwner())
	{
		NewClock->RegisterComponent();
	}
	else if (World)
	{
		NewClock->RegisterComponentWithWorld(World);
	}

	return NewClock;
}

UMusicClockComponent* UMusicClockComponent::CreateMetasoundDrivenMusicClock(UObject* WorldContextObject, UAudioComponent* InAudioComponent, FName MetasoundOutputPinName, bool Start, bool bPersistAcrossLevelTransition)
{
	TNotNull<UMusicClockComponent*> NewClock = CreateMusicClockShared(WorldContextObject, bPersistAcrossLevelTransition);
	NewClock->DriveMethod = EMusicClockDriveMethod::MetaSound;
	NewClock->MetasoundOutputName = MetasoundOutputPinName;
	NewClock->ConnectToMetasoundOnAudioComponent(InAudioComponent);
	if (Start)
	{
		NewClock->Start();
	}
	return NewClock;
}

UMusicClockComponent* UMusicClockComponent::CreateWallClockDrivenMusicClock(UObject* WorldContextObject, UMidiFile* InTempoMap, bool Start, bool bPersistAcrossLevelTransition)
{
	TNotNull<UMusicClockComponent*> NewClock = CreateMusicClockShared(WorldContextObject, bPersistAcrossLevelTransition);
	NewClock->ConnectToWallClockForMidi(InTempoMap);
	if (Start)
	{
		NewClock->Start();
	}
	return NewClock;
}

UMusicClockComponent* UMusicClockComponent::CreateMusicClockWithSettings(UObject* WorldContextObject, TInstancedStruct<FMusicClockSettingsBase> MusicClockSettings, bool Start, bool bPersistAcrossLevelTransition)
{
	TNotNull<UMusicClockComponent*> NewClock = CreateMusicClockShared(WorldContextObject, bPersistAcrossLevelTransition);

	if (const FMetasoundMusicClockSettings* MetasoundClockSettings = MusicClockSettings.GetPtr<FMetasoundMusicClockSettings>())
	{
		NewClock->DriveMethod = EMusicClockDriveMethod::MetaSound;
		NewClock->DefaultTempo = MetasoundClockSettings->DefaultTempo;
		NewClock->DefaultTimeSignatureNum = MetasoundClockSettings->DefaultTimeSigNumerator;
		NewClock->DefaultTimeSignatureDenom = MetasoundClockSettings->DefaultTimeSigDenominator;
		NewClock->MetasoundOutputName = MetasoundClockSettings->MetasoundOutputName;
		NewClock->ConnectToMetasoundOnAudioComponent(MetasoundClockSettings->AudioComponent);
	}
	else if (const FWallClockMusicClockSettings* WallClockSettings = MusicClockSettings.GetPtr<FWallClockMusicClockSettings>())
	{
		NewClock->DriveMethod = EMusicClockDriveMethod::WallClock;
		NewClock->DefaultTempo = WallClockSettings->DefaultTempo;
		NewClock->DefaultTimeSignatureNum = WallClockSettings->DefaultTimeSigNumerator;
		NewClock->DefaultTimeSignatureDenom = WallClockSettings->DefaultTimeSigDenominator;
		NewClock->ConnectToWallClockForMidi(WallClockSettings->TempoMap);
	}
	else
	{
		NewClock->ConnectToCustomClockWithSettings(MusicClockSettings);
	}
	
	if (Start)
	{
		NewClock->Start();
	}
	return NewClock;
}


bool UMusicClockComponent::ConnectToMetasoundOnAudioComponent(UAudioComponent* InAudioComponent)
{
	DriveMethod = EMusicClockDriveMethod::MetaSound;
	MetasoundsAudioComponent = InAudioComponent;
	return ConnectToMusicSource(MakeEffectiveClockSettings());
}

void UMusicClockComponent::ConnectToWallClockForMidi(UMidiFile* InTempoMap)
{
	ConnectToWallClockForMidi(InTempoMap, 0.0f);
}

void UMusicClockComponent::ConnectToWallClockForMidi(UMidiFile* InTempoMap, float InStartPositionSeconds)
{
	DriveMethod = EMusicClockDriveMethod::WallClock;
	TempoMap = InTempoMap;
	StartPositionSeconds = InStartPositionSeconds;
	ConnectToMusicSource(MakeEffectiveClockSettings());
}

void UMusicClockComponent::ConnectToCustomClockWithSettings(TInstancedStruct<FMusicClockSettingsBase> InMusicClockSettings)
{
	DriveMethod = EMusicClockDriveMethod::Custom;
	MusicClockSettings = InMusicClockSettings;
	ConnectToMusicSource(MakeEffectiveClockSettings());
}

void UMusicClockComponent::SetDefaultTempo(float TempoBpm)
{
	// Defaults only used to make the tempo map, once before ever running.
	ensure(GetState() == EMusicClockState::Stopped);
	DefaultTempo = TempoBpm;
}

void UMusicClockComponent::SetDefaultTimeSignatureNum(int Num)
{
	ensure(GetState() == EMusicClockState::Stopped);
	DefaultTimeSignatureNum = Num;
}

void UMusicClockComponent::SetDefaultTimeSignatureDenom(int Denom)
{
	ensure(GetState() == EMusicClockState::Stopped);
	DefaultTimeSignatureDenom = Denom;
}

void UMusicClockComponent::UpdateClock()
{
	// Two passes, mirroring the update subsystem: every clock reaches its final position for the
	// frame before any of them broadcasts, so a listener never sees a half-updated set. Listeners
	// that stop or restarts the clock will prevent the later clocks from broadcasting, as all
	// clock positions are reset at once.
	for (TObjectPtr<UMusicClock>& Clock : Clocks)
	{
		if (Clock)
		{
			Clock->UpdateForGameFrame();
		}
	}

	for (UMusicClock* Clock : Clocks)
	{
		if (Clock)
		{
			Clock->BroadcastEventsForGameFrame();
		}
	}
}

void UMusicClockComponent::CreateBackend()
{
	if (ConnectToMusicSource(MakeEffectiveClockSettings()))
	{
		return;
	}

	UE_LOGF(LogMusicClock, Error, "Failed to create music source as configured for component '%ls', falling back to wall clock", *GetNameSafe(this));
	ConnectToMusicSource(MakeWallClockSettings());
}

TInstancedStruct<FMusicClockSettingsBase> UMusicClockComponent::MakeEffectiveClockSettings() const
{
	if (DriveMethod == EMusicClockDriveMethod::Custom)
	{
		return MusicClockSettings;
	}

	if (DriveMethod == EMusicClockDriveMethod::MetaSound)
	{
		TInstancedStruct<FMusicClockSettingsBase> Result = TInstancedStruct<FMusicClockSettingsBase>::Make<FMetasoundMusicClockSettings>();
		FMetasoundMusicClockSettings& Settings = Result.GetMutable<FMetasoundMusicClockSettings>();
		Settings.DefaultTempo = DefaultTempo;
		Settings.DefaultTimeSigNumerator = DefaultTimeSignatureNum;
		Settings.DefaultTimeSigDenominator = DefaultTimeSignatureDenom;
		Settings.MetasoundOutputName = MetasoundOutputName;
		Settings.AudioComponent = MetasoundsAudioComponent;
		return Result;
	}

	return MakeWallClockSettings();
}

TInstancedStruct<FMusicClockSettingsBase> UMusicClockComponent::MakeWallClockSettings() const
{
	TInstancedStruct<FMusicClockSettingsBase> Result = TInstancedStruct<FMusicClockSettingsBase>::Make<FWallClockMusicClockSettings>();
	FWallClockMusicClockSettings& Settings = Result.GetMutable<FWallClockMusicClockSettings>();
	Settings.DefaultTempo = DefaultTempo;
	Settings.DefaultTimeSigNumerator = DefaultTimeSignatureNum;
	Settings.DefaultTimeSigDenominator = DefaultTimeSignatureDenom;
	Settings.TempoMap = TempoMap;
	Settings.StartPositionSecs = StartPositionSeconds;
	return Result;
}

bool UMusicClockComponent::ConnectToMusicSource(const TInstancedStruct<FMusicClockSettingsBase>& ClockSettings)
{
	// Stopped goes out once the new source is in place, so a listener that reconnects from its
	// handler is not undone by the rest of this connect. It still precedes the new source's Running,
	// which only a later UpdateClock broadcasts.
	const bool bOwesStopped = DetachFromMusicSource();
	ON_SCOPE_EXIT
	{
		if (bOwesStopped)
		{
			PlayStateEvent.Broadcast(EMusicClockState::Stopped);
		}
	};

	const FMusicClockSettingsBase* Settings = ClockSettings.GetPtr<FMusicClockSettingsBase>();
	if (!Settings)
	{
		return false;
	}

	TScriptInterface<IMusicSource> NewSource = Settings->CreateSource(this);
	if (!NewSource)
	{
		return false;
	}

	AttachMusicSource(NewSource, Settings->SourceStreamTimebase);
	return true;
}

void UMusicClockComponent::SetMusicSource(TScriptInterface<IMusicSource> InSource, ECalibratedMusicTimebase SourceStreamTimebase)
{
	// Assigning it again would detach and restart a source that may be playing.
	if (bMusicSourceIsExternal && InSource == MusicSource && SourceStreamTimebase == MusicSourceStreamTimebase)
	{
		return;
	}

	// Same ordering as ConnectToMusicSource: Stopped goes out once the new source is in place.
	const bool bOwesStopped = DetachFromMusicSource();
	ON_SCOPE_EXIT
	{
		if (bOwesStopped)
		{
			PlayStateEvent.Broadcast(EMusicClockState::Stopped);
		}
	};

	if (!InSource)
	{
		return;
	}

	bMusicSourceIsExternal = true;
	AttachMusicSource(InSource, SourceStreamTimebase);
}

TScriptInterface<IMusicSource> UMusicClockComponent::GetMusicSource() const
{
	return MusicSource;
}

void UMusicClockComponent::AttachMusicSource(const TScriptInterface<IMusicSource>& Source, ECalibratedMusicTimebase SourceStreamTimebase)
{
	MusicSource = Source;
	MusicSourceStreamTimebase = SourceStreamTimebase;

	// Connect/disconnect is a Metasound concept: there is no generator to attach for a wall clock or
	// an anim montage.
	if (UMetasoundMusicSource* MetasoundSource = Cast<UMetasoundMusicSource>(MusicSource.GetObject()))
	{
		MetasoundSource->OnConnected.AddWeakLambda(this, [this]() { MusicClockConnectedEvent.Broadcast(); });
		MetasoundSource->OnDisconnected.AddWeakLambda(this, [this]() { MusicClockDisconnectedEvent.Broadcast(); });
	}

	AttachClocks();

	// Reconnecting while active replaces a started source, so start the new one.
	if (IsActive())
	{
		MusicSource->Start();
	}
}

void UMusicClockComponent::StopMusicSource()
{
	if (MusicSource)
	{
		MusicSource->Stop();
	}

	// The owner keeps an external source for the next Start. The clocks let go of it all the same, as
	// they would otherwise keep their last running state once the component stops updating them.
	if (!bMusicSourceIsExternal)
	{
		ReleaseMusicSource();
	}

	if (DetachClocks())
	{
		PlayStateEvent.Broadcast(EMusicClockState::Stopped);
	}
}

bool UMusicClockComponent::AreClocksAttached() const
{
	// The clocks attach and detach together, so one stands for all of them.
	return HasMusicSource() && GetMusicClock(ECalibratedMusicTimebase::AudioRenderTime).GetSource().GetObject() == MusicSource.GetObject();
}

void UMusicClockComponent::AttachClocks()
{
	// The clocks are not registered with the update subsystem. The component drives them from
	// UpdateClock so everything a caller can observe through the component lands in the same phase
	// of the frame.
	for (const MusicClockComponent::FClockedTimebase& Clocked : MusicClockComponent::ClockedTimebases)
	{
		// Offsets are measured from the timebase the source's stream is already in, so they have to
		// be taken against what the source actually emits.
		GetMusicClock(Clocked.Timebase).SetSource(MusicSource, MusicClockComponent::CalibrationOffsetMs(Clocked.Timebase, MusicSourceStreamTimebase));
	}

	UMusicClock& EventClock = GetMusicClock(TimebaseForBarAndBeatEvents);
	EventClock.BeatEvent.AddDynamic(this, &UMusicClockComponent::HandleClockBeat);
	EventClock.BarEvent.AddDynamic(this, &UMusicClockComponent::HandleClockBar);
	EventClock.SectionEvent.AddDynamic(this, &UMusicClockComponent::HandleClockSection);

	UMusicClock& AudioRenderClock = GetMusicClock(ECalibratedMusicTimebase::AudioRenderTime);
	AudioRenderClock.MusicTimeDiscontinuityEvent.AddDynamic(this, &UMusicClockComponent::HandleAudioRenderDiscontinuity);
	// Every clock takes its play state from the same source, so one binding covers them all.
	// This is the clock GetState reads.
	AudioRenderClock.PlayStateEvent.AddDynamic(this, &UMusicClockComponent::HandleClockPlayState);

	GetMusicClock(ECalibratedMusicTimebase::ExperiencedTime).MusicTimeDiscontinuityEvent.AddDynamic(this, &UMusicClockComponent::HandleExperiencedDiscontinuity);
	GetMusicClock(ECalibratedMusicTimebase::VideoRenderTime).MusicTimeDiscontinuityEvent.AddDynamic(this, &UMusicClockComponent::HandleVideoRenderDiscontinuity);
}

void UMusicClockComponent::HandleClockBeat(const FMidiSongPos& SongPos)
{
	BeatEvent.Broadcast(SongPos);
}

void UMusicClockComponent::HandleClockBar(const FMidiSongPos& SongPos)
{
	BarEvent.Broadcast(SongPos);
}

void UMusicClockComponent::HandleClockSection(const FMidiSongPos& SongPos)
{
	SectionEvent.Broadcast(SongPos);
}

void UMusicClockComponent::HandleClockPlayState(EMusicClockState State)
{
	PlayStateEvent.Broadcast(State);
}

void UMusicClockComponent::HandleAudioRenderDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos)
{
	AudioRenderMusicTimeDiscontinuityEvent.Broadcast(Type, PreviousPos, NewPos);
}

void UMusicClockComponent::HandleExperiencedDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos)
{
	PlayerExperienceMusicTimeDiscontinuityEvent.Broadcast(Type, PreviousPos, NewPos);
}

void UMusicClockComponent::HandleVideoRenderDiscontinuity(EMusicTimeDiscontinuityType Type, const FMidiSongPos& PreviousPos, const FMidiSongPos& NewPos)
{
	VideoRenderMusicTimeDiscontinuityEvent.Broadcast(Type, PreviousPos, NewPos);
}

void UMusicClockComponent::DisconnectFromMusicSource()
{
	// Last, so a listener hearing Stopped sees every clock detached, and can reconnect from its handler.
	if (DetachFromMusicSource())
	{
		PlayStateEvent.Broadcast(EMusicClockState::Stopped);
	}
}

bool UMusicClockComponent::DetachFromMusicSource()
{
	ReleaseMusicSource();
	return DetachClocks();
}

void UMusicClockComponent::ReleaseMusicSource()
{
	if (UObject* SourceObject = MusicSource.GetObject())
	{
		if (UMetasoundMusicSource* MetasoundSource = Cast<UMetasoundMusicSource>(SourceObject))
		{
			MetasoundSource->OnConnected.RemoveAll(this);
			MetasoundSource->OnDisconnected.RemoveAll(this);
		}

		if (!bMusicSourceIsExternal)
		{
			UMidiClockUpdateSubsystem::StopTrackingMusicSource(SourceObject);
		}
	}
	MusicSource = TScriptInterface<IMusicSource>();
	bMusicSourceIsExternal = false;
}

bool UMusicClockComponent::DetachClocks()
{
	// Read before detaching, which resets the clocks to Stopped.
	const bool bWasStopped = GetState() == EMusicClockState::Stopped;

	// Unbound before detaching, so the Stopped each clock broadcasts doesn't reach listeners while
	// later clocks are still attached.
	for (UMusicClock* Clock : Clocks)
	{
		if (Clock)
		{
			Clock->BeatEvent.RemoveAll(this);
			Clock->BarEvent.RemoveAll(this);
			Clock->SectionEvent.RemoveAll(this);
			Clock->MusicTimeDiscontinuityEvent.RemoveAll(this);
			Clock->PlayStateEvent.RemoveAll(this);
			Clock->SetSource(TScriptInterface<IMusicSource>());
		}
	}

	return !bWasStopped;
}

UMusicClock& UMusicClockComponent::GetMusicClock(ECalibratedMusicTimebase Timebase) const
{
	// Nothing observes the raw stream through a clock, so deltas and discontinuities asked for on the
	// raw timebase come from the audio render clock. Positions do not: see TryGetSongPos.
	int32 Index = static_cast<int32>(Timebase);
	if (!Clocks.IsValidIndex(Index) || !Clocks[Index])
	{
		Index = static_cast<int32>(ECalibratedMusicTimebase::AudioRenderTime);
	}

	check(Clocks.IsValidIndex(Index) && Clocks[Index]);
	return *Clocks[Index];
}

// Deprecated.
FMidiSongPos UMusicClockComponent::CalculateSongPosWithOffset(float SongTimeOffsetMs, ECalibratedMusicTimebase Timebase) const
{
	FMidiSongPos Result;
	if (const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(Timebase))
	{
		Result.SetByMs((SongPos->SecondsIncludingCountIn * 1000.0f) + SongTimeOffsetMs, GetSongMaps(), SongPos->Speed);
		return Result;
	}

	// With no position, the offset counts from zero on our song maps copy.
	Result.SetByMs(SongTimeOffsetMs, DefaultMaps);
	return Result;
}

void UMusicClockComponent::Activate(bool bReset)
{
	// cache the value of ShouldActivate before calling the super
	bool bShouldActivate = bReset || ShouldActivate();
	Super::Activate(bReset);

	if (!bShouldActivate)
	{
		return;
	}

	// A music source still preparing reports Stopped, but has to be torn down all the same.
	if (bReset && (GetState() != EMusicClockState::Stopped || MusicSource))
	{
		StopMusicSource();
	}

	if (GetState() == EMusicClockState::Running)
	{
		return;
	}

	MakeDefaultSongMap();

	if (!MetasoundsAudioComponent && GetOwner())
	{
		MetasoundsAudioComponent = GetOwner()->FindComponentByClass<UAudioComponent>();
	}

	if (!MusicSource)
	{
		CreateBackend();
	}
	else if (!AreClocksAttached())
	{
		// An external source, which the last Stop detached the clocks from.
		AttachClocks();
	}

	if (ensure(MusicSource))
	{
		MusicSource->Start();
		// The clock broadcasts Running once the source is.
		UMidiClockUpdateSubsystem::TrackMusicClockComponent(this);
	}
}

void UMusicClockComponent::Deactivate()
{
	bool bShouldDeactivate = IsActive();
	Super::Deactivate();

	if (!bShouldDeactivate)
	{
		return;
	}

	// Before the early return, as clearing the source while active leaves the component tracked with nothing to stop.
	UMidiClockUpdateSubsystem::StopTrackingMusicClockComponent(this);

	// A music source still preparing reports Stopped, but has to be torn down all the same.
	if (GetState() == EMusicClockState::Stopped && !MusicSource)
	{
		return;
	}

	StopMusicSource();
}

void UMusicClockComponent::BeginPlay()
{
	Super::BeginPlay();
}

void UMusicClockComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Super::EndPlay(EndPlayReason);
	UMidiClockUpdateSubsystem::StopTrackingMusicClockComponent(this);
	DisconnectFromMusicSource();
}

void UMusicClockComponent::BeginDestroy()
{
	Super::BeginDestroy();
	// Too late to tell anyone it stopped.
	PlayStateEvent.Clear();
	UMidiClockUpdateSubsystem::StopTrackingMusicClockComponent(this);
	DisconnectFromMusicSource();
}

void UMusicClockComponent::SetTempoMapForWallClock(UMidiFile* InTempoMap)
{
	ensure(GetState() == EMusicClockState::Stopped);
	TempoMap = InTempoMap;
	if (MusicSource)
	{
		UE_LOGF(LogMusicClock, Log, "Tempo Maps have changed! Clock requires restart");
	}
}

void UMusicClockComponent::SetRunPastMusicEnd(bool bRunPastMusicEnd)
{
	RunPastMusicEnd = bRunPastMusicEnd;

	// Deprecated. The stored value is still reported by GetRunPastMusicEnd so readers keep working,
	// but nothing acts on it: a source that outlives its content should be its own IMusicSource
	// rather than a flag on the one that does not.
	UE_CLOGF(bRunPastMusicEnd, LogMusicClock, Warning,
		"RunPastMusicEnd has no effect; component '%ls' will stop at the end of its music.",
		*GetNameSafe(this));
}

bool UMusicClockComponent::GetRunPastMusicEnd() const
{
	return RunPastMusicEnd;
}

void UMusicClockComponent::Start()
{
	Activate(false);
}

void UMusicClockComponent::Pause()
{
	if (GetState() != EMusicClockState::Running)
	{
		return;
	}

	// The clock broadcasts Paused once the source is.
	MusicSource->Pause();
}

void UMusicClockComponent::Continue()
{
	if (GetState() != EMusicClockState::Paused)
	{
		return;
	}

	// The clock broadcasts Running once the source is.
	MusicSource->Continue();
}

void UMusicClockComponent::Stop()
{
	Deactivate();
}

EMusicClockState UMusicClockComponent::GetState() const
{
	// Note this reports Stopped, not Running, while a MetaSound source is still attaching its
	// generator: UMusicClock derives state from the source, which reports Preparing until then.
	return GetMusicClock(ECalibratedMusicTimebase::AudioRenderTime).GetState();
}

float UMusicClockComponent::GetDeltaBar(ECalibratedMusicTimebase Timebase) const
{
	return GetMusicClock(Timebase).GetDeltaBar();
}

float UMusicClockComponent::GetDeltaBeat(ECalibratedMusicTimebase Timebase) const
{
	return GetMusicClock(Timebase).GetDeltaBeat();
}

const TArray<FSongSection>& UMusicClockComponent::GetSongSections() const
{
	return GetSongMaps().GetSections();
}

float UMusicClockComponent::GetCountInSeconds() const
{
	return GetSongMaps().GetCountInSeconds();
}

float UMusicClockComponent::TickToMs(float Tick) const
{
	return GetSongMaps().TickToMs(Tick);
}

float UMusicClockComponent::BeatToMs(float Beat) const
{
	return GetSongMaps().BeatToMs(Beat);
}

float UMusicClockComponent::MsToBeat(float Ms) const
{
	return GetSongMaps().MsToBeat(Ms);
}

float UMusicClockComponent::GetMsPerBeatAtMs(float Ms) const
{
	return GetSongMaps().GetMsPerBeatAtMs(Ms);
}

float UMusicClockComponent::GetNumBeatsInBarAtMs(float Ms) const
{
	return GetSongMaps().GetNumBeatsInBarAtMs(Ms);
}

float UMusicClockComponent::GetBeatInBarAtMs(float Ms) const
{
	return GetSongMaps().GetBeatInBarAtMs(Ms);
}

float UMusicClockComponent::BarToMs(float Bar) const
{
	return GetSongMaps().BarToMs(Bar);
}

float UMusicClockComponent::GetMsPerBarAtMs(float Ms) const
{
	return GetSongMaps().GetMsPerBarAtMs(Ms);
}

FString UMusicClockComponent::GetSectionNameAtMs(float Ms) const
{
	return GetSongMaps().GetSectionNameAtMs(Ms);
}

float UMusicClockComponent::GetSectionLengthMsAtMs(float Ms) const
{
	return GetSongMaps().GetSectionLengthMsAtMs(Ms);
}

float UMusicClockComponent::GetSectionStartMsAtMs(float Ms) const
{
	return GetSongMaps().GetSectionStartMsAtMs(Ms);
}

float UMusicClockComponent::GetSectionEndMsAtMs(float Ms) const
{
	return GetSongMaps().GetSectionEndMsAtMs(Ms);
}

int32 UMusicClockComponent::GetNumSections() const
{
	return GetSongMaps().GetNumSections();
}

float UMusicClockComponent::GetSongLengthMs() const
{
	return GetSongMaps().GetSongLengthMs();
}

float UMusicClockComponent::GetSongLengthBeats() const
{
	return GetSongMaps().GetSongLengthBeats();
}

float UMusicClockComponent::GetSongLengthBars() const
{
	return GetSongMaps().GetSongLengthBars();
}

float UMusicClockComponent::GetSongRemainingMs(ECalibratedMusicTimebase Timebase) const
{
	const float SongLengthMs = GetSongMaps().GetSongLengthMs();
	if (SongLengthMs <= 0.f)
	{
		return 0.f;
	}
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(Timebase);
	return SongPos ? SongLengthMs - (SongPos->SecondsIncludingCountIn * 1000.0f) : SongLengthMs;
}

bool UMusicClockComponent::SeekedThisFrame(ECalibratedMusicTimebase Timebase) const
{
	return GetMusicClock(Timebase).SeekedThisFrame();
}

bool UMusicClockComponent::LoopedThisFrame(ECalibratedMusicTimebase Timebase) const
{
	return GetMusicClock(Timebase).LoopedThisFrame();
}

TOptional<FVector> UMusicClockComponent::TryGetAudioSourceLocation() const
{
	return MusicSource ? MusicSource->TryGetAudioSourceLocation() : TOptional<FVector>();
}

const ISongMapEvaluator& UMusicClockComponent::GetSongMaps() const
{
	const ISongMapEvaluator* SongMaps = MusicSource ? MusicSource->GetCurrentSongMapEvaluator() : nullptr;
	return SongMaps ? *SongMaps : DefaultMaps;
}

#if !UE_BUILD_SHIPPING
FString UMusicClockComponent::GetDisplayName() const
{
	if (!DisplayName.IsEmpty())
	{
		return DisplayName;
	}
	if (MusicSource)
	{
		return MusicSource->GetDisplayName();
	}
	return FString::Printf(TEXT("Driverless: %s %s"), *GetNameSafe(this), *GetNameSafe(GetOwner()));
}

void UMusicClockComponent::SetDisplayName(FString Name)
{
	DisplayName = Name;
}
#endif

FMusicSubdivisionTriggerHandle UMusicClockComponent::BP_AddSubdivisionTrigger(const FMusicTimeInterval& Interval, ECalibratedMusicTimebase Timebase, bool bRepeating, FOnMusicTrigger Delegate)
{
	return AddSubdivisionTrigger(Interval, Timebase, bRepeating, FOnMusicTriggerNative::CreateLambda([Delegate](const FMidiSongPos& SongPos)
	{
		Delegate.ExecuteIfBound(SongPos);
	}));
}

FMusicSubdivisionTriggerHandle UMusicClockComponent::AddSubdivisionTrigger(const FMusicTimeInterval& Interval, ECalibratedMusicTimebase Timebase, bool bRepeating, FOnMusicTriggerNative Delegate)
{
	// The clock owns the trigger, so the timebase picks the clock.
	return GetMusicClock(Timebase).AddSubdivisionTrigger(Interval, bRepeating, MoveTemp(Delegate));
}

void UMusicClockComponent::RemoveSubdivisionTrigger(const FMusicSubdivisionTriggerHandle& Handle)
{
	// A handle does not say which clock owns it, but handles are unique across clocks, so asking all of them is safe.
	for (TObjectPtr<UMusicClock>& Clock : Clocks)
	{
		if (Clock)
		{
			Clock->RemoveSubdivisionTrigger(Handle);
		}
	}
}

FMusicTimestampTriggerHandle UMusicClockComponent::BP_AddTimestampTrigger(
	const FMusicTimestamp& Timestamp,
	ECalibratedMusicTimebase Timebase,
	EMidiClockSubdivisionQuantization Quantization,
	bool bTriggerDuringSeek,
	bool bRepeating,
	FOnMusicTrigger Delegate)
{
	return AddTimestampTrigger(Timestamp, Timebase, Quantization, bTriggerDuringSeek, bRepeating, FOnMusicTriggerNative::CreateLambda([Delegate](const FMidiSongPos& SongPos)
	{
		Delegate.ExecuteIfBound(SongPos);
	}));
}

FMusicTimestampTriggerHandle UMusicClockComponent::AddTimestampTrigger(
	const FMusicTimestamp& Timestamp,
	ECalibratedMusicTimebase Timebase,
	EMidiClockSubdivisionQuantization Quantization,
	bool bTriggerDuringSeek,
	bool bRepeating,
	FOnMusicTriggerNative Delegate)
{
	return GetMusicClock(Timebase).AddTimestampTrigger(Timestamp, Quantization, bTriggerDuringSeek, bRepeating, MoveTemp(Delegate));
}

void UMusicClockComponent::RemoveTimestampTrigger(const FMusicTimestampTriggerHandle& Handle)
{
	// As RemoveSubdivisionTrigger does.
	for (TObjectPtr<UMusicClock>& Clock : Clocks)
	{
		if (Clock)
		{
			Clock->RemoveTimestampTrigger(Handle);
		}
	}
}

FMusicTimestamp UMusicClockComponent::Quantize(const FMusicTimestamp& Time, EMidiClockSubdivisionQuantization QuantizationInterval, EMidiFileQuantizeDirection InDirection) const
{
	const ISongMapEvaluator& MapEvaluator = GetSongMaps();
	float Tick = MapEvaluator.MusicTimestampToTick(Time);
	int32 QuantizedTick = MapEvaluator.QuantizeTickToNearestSubdivision(FMath::FloorToInt32(Tick), InDirection, QuantizationInterval);
	return MapEvaluator.TickToMusicTimestamp(QuantizedTick);
}

// Blueprint only; C++ calls TryGetSongPos.
FMidiSongPos UMusicClockComponent::GetSongPos(bool& bIsValid, ECalibratedMusicTimebase Timebase) const
{
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(Timebase);
	bIsValid = SongPos.IsSet();
	return SongPos.Get(FMidiSongPos::NoSongPos);
}

// Blueprint only; C++ calls TryGetPreviousSongPos.
FMidiSongPos UMusicClockComponent::GetPreviousSongPos(bool& bIsValid, ECalibratedMusicTimebase Timebase) const
{
	const TOptional<FMidiSongPos>& SongPos = TryGetPreviousSongPos(Timebase);
	bIsValid = SongPos.IsSet();
	return SongPos.Get(FMidiSongPos::NoSongPos);
}

float UMusicClockComponent::MeasureSpanProgress(const FMusicalTimeSpan& Span, ECalibratedMusicTimebase Timebase) const
{
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(Timebase);
	return SongPos ? Span.CalcPositionInSpan(*SongPos, GetSongMaps()) : 0.0f;
}

void UMusicClockComponent::MakeDefaultSongMap()
{
	DefaultMaps.EmptyAllMaps();
	DefaultMaps.Init(Harmonix::Midi::Constants::GTicksPerQuarterNoteInt);
	DefaultMaps.GetTempoMap().AddTempoInfoPoint(Harmonix::Midi::Constants::BPMToMidiTempo(DefaultTempo), 0);
	DefaultMaps.GetBarMap().AddTimeSignatureAtBarIncludingCountIn(0, DefaultTimeSignatureNum, DefaultTimeSignatureDenom);
}

namespace MusicClockComponentPrivate
{
	const TOptional<FMidiSongPos> NoPosition;
}

const TOptional<FMidiSongPos>& UMusicClockComponent::TryGetSongPos(ECalibratedMusicTimebase Timebase) const
{
	using namespace MusicClockComponentPrivate;

	// No clock observes the raw stream: it is the source's own unconditioned position, with no
	// calibration offset to apply. Like the other timebases, whose clocks only update while the component
	// is active, it is unset until Start and while the clocks are detached from a source kept across Stop.
	if (Timebase == ECalibratedMusicTimebase::RawAudioRenderTime)
	{
		return IsActive() && AreClocksAttached() ? MusicSource->TryGetCurrentRawSongPos() : NoPosition;
	}

	return GetMusicClock(Timebase).TryGetCurrentSongPos();
}

const TOptional<FMidiSongPos>& UMusicClockComponent::TryGetPreviousSongPos(ECalibratedMusicTimebase Timebase) const
{
	return GetMusicClock(Timebase).TryGetPreviousSongPos();
}

float UMusicClockComponent::GetPositionSeconds() const
{
	if (!HasMusicSource())
	{
		return 0.0f;
	}

	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(ECalibratedMusicTimebase::VideoRenderTime);
	return SongPos ? SongPos->SecondsIncludingCountIn : 0.0f;
}

FMusicalTime UMusicClockComponent::GetPositionMusicalTime() const
{
	if (!HasMusicSource())
	{
		return FMusicalTime();
	}

	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(ECalibratedMusicTimebase::VideoRenderTime);
	if (!SongPos || SongPos->TimeSignature.Denominator < 1)
	{
		return FMusicalTime();
	}

	return GetSongMaps().BarToMusicalTime(SongPos->BarsIncludingCountIn);
}

int32 UMusicClockComponent::GetPositionAbsoluteTick() const
{
	// Note: Since this is an override of a function in the music environment system we need to
	// be sure we are using its standard ticks per quarter note units.
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(ECalibratedMusicTimebase::VideoRenderTime);
	if (!SongPos)
	{
		return 0;
	}
	const ISongMapEvaluator& MapEvaluator = GetSongMaps();
	float CurrentTick = MapEvaluator.BarToTick(SongPos->BarsIncludingCountIn);
	return FMath::FloorToInt32((CurrentTick / MapEvaluator.GetTicksPerQuarterNote()) * MusicalTime::TicksPerQuarterNote);
}


FMusicalTime UMusicClockComponent::GetPositionMusicalTime(const FMusicalTime& SourceSpaceOffset) const
{
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(ECalibratedMusicTimebase::VideoRenderTime);
	if (!SongPos)
	{
		return FMusicalTime();
	}
	const ISongMapEvaluator& MapEvaluator = GetSongMaps();
	float CurrentTick = MapEvaluator.BarToTick(SongPos->BarsIncludingCountIn);
	
	float OffsetTick = MapEvaluator.BarToTick(static_cast<float>(SourceSpaceOffset.FractionalBar()));
	float AdjustedTick = CurrentTick - OffsetTick;

	return MapEvaluator.TickToMusicalTime(AdjustedTick);
}

int32 UMusicClockComponent::GetPositionAbsoluteTick(const FMusicalTime& SourceSpaceOffset) const
{
	// Note: Since this is an override of a function in the music environment system we need to
	// be sure we are using its standard ticks per quarter note units.
	const TOptional<FMidiSongPos>& SongPos = TryGetSongPos(ECalibratedMusicTimebase::VideoRenderTime);
	if (!SongPos)
	{
		return 0;
	}
	const ISongMapEvaluator& MapEvaluator = GetSongMaps();
	float CurrentTick = MapEvaluator.BarToTick(SongPos->BarsIncludingCountIn);
	float OffsetTick = MapEvaluator.BarToTick(static_cast<float>(SourceSpaceOffset.FractionalBar()));
	float AdjustedTick = CurrentTick - OffsetTick;
	return FMath::FloorToInt32((AdjustedTick / MapEvaluator.GetTicksPerQuarterNote()) * MusicalTime::TicksPerQuarterNote);
}

FMusicalTime UMusicClockComponent::Quantize(const FMusicalTime& MusicalTime, int32 QuantizationInterval, UFrameBasedMusicMap::EQuantizeDirection Direction) const
{
	const ISongMapEvaluator& MapEvaluator = GetSongMaps();
	const EMidiFileQuantizeDirection QuantizeDirection = (EMidiFileQuantizeDirection)Direction;
	// Up returns the next grid line even from a tick on the grid, so rounding a sub-tick input up onto a grid line would skip it.
	const EMidiFileQuantizeDirection TickRounding = QuantizeDirection == EMidiFileQuantizeDirection::Nearest ? EMidiFileQuantizeDirection::Nearest : EMidiFileQuantizeDirection::Down;
	int32 QuantizedTick = MapEvaluator.QuantizeTickToNearestSubdivision(MapEvaluator.MusicalTimeToTick(MusicalTime, TickRounding), QuantizeDirection, (EMidiClockSubdivisionQuantization) FrameBasedMusicMap::QuantiazationIntervalToQuartz(QuantizationInterval));
	return MapEvaluator.TickToMusicalTime(QuantizedTick);
}