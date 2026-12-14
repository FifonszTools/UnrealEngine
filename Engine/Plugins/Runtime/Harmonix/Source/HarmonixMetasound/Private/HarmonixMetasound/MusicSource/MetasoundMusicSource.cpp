// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/MusicSource/MetasoundMusicSource.h"
#include "Components/AudioComponent.h"
#include "Harmonix.h"
#include "HarmonixMetasound/Analysis/MidiSongPosVertexAnalyzer.h"
#include "HarmonixMetasound/Components/MusicClockHistoryDebugLog.h"
#include "HarmonixMetasound/DataTypes/MidiClock.h"
#include "HarmonixMidi/MusicTimeRange.h"
#include "MetasoundGenerator.h"
#include "MetasoundGeneratorHandle.h"
#include "MetasoundSource.h"

DEFINE_LOG_CATEGORY_STATIC(LogMetasoundMusicSource, Log, All)

void UMetasoundMusicSource::BeginDestroy()
{
	UMidiClockUpdateSubsystem::StopTrackingMusicSource(this);
	Disconnect();
	Super::BeginDestroy();
}

// ---- Connection ----

bool UMetasoundMusicSource::ConnectToAudioComponent(UAudioComponent* InAudioComponent, FName OutputPinName)
{
	AudioComponentToWatch = InAudioComponent;
	MetasoundOutputName = OutputPinName;

	return AttemptToConnect(InAudioComponent);
}

void UMetasoundMusicSource::Disconnect()
{
	check(IsInGameThread());
	SetClockHistory(nullptr);
	DetachAllCallbacks();
	AudioComponentToWatch.Reset();
	CurrentGeneratorHandle.Reset();

	// Disconnecting is equivalent to a Stopped transition without a jump.
	PrevSourceState = CachedSourceState;
	CachedSourceState = Harmonix::ESourceState::Stopped;
	bSeekDetected = false;
	bLoopDetected = false;
	CurrentPos.Reset();
	PrevPos.Reset();
	RawPos.Reset();
}

// ---- Transport (IMusicSource) ----
// Transport is derived from the Metasound's actual state, not from explicit calls.
// These are no-ops — control the Metasound through its AudioComponent directly.

void UMetasoundMusicSource::Start() {}
void UMetasoundMusicSource::Pause() {}
void UMetasoundMusicSource::Continue() {}
void UMetasoundMusicSource::Stop() {}

Harmonix::ESourceState UMetasoundMusicSource::GetSourceState() const
{
	return CachedSourceState;
}

Harmonix::FSourceTransition UMetasoundMusicSource::GetLatestTransition() const
{
	Harmonix::FSourceTransition Transition{ PrevSourceState, CachedSourceState };
	if (bSeekDetected)
	{
		Transition.Jump = Harmonix::ESourceJump::Seek;
	}
	else if (bLoopDetected)
	{
		Transition.Jump = Harmonix::ESourceJump::Loop;
	}

	return Transition;
}

const TOptional<FMidiSongPos>& UMetasoundMusicSource::TryGetCurrentSongPos() const
{
	return CurrentPos;
}

const TOptional<FMidiSongPos>& UMetasoundMusicSource::TryGetCurrentRawSongPos() const
{
	return RawPos;
}

const TOptional<FMidiSongPos>& UMetasoundMusicSource::TryGetPreviousSongPos() const
{
	return PrevPos;
}

const ISongMapEvaluator* UMetasoundMusicSource::GetCurrentSongMapEvaluator() const
{
	check(IsInGameThread());
	if (ClockHistory && CurrentMapChain && CurrentMapChain->SongMaps)
	{
		return CurrentMapChain->SongMaps.Get();
	}
	return nullptr;
}

float UMetasoundMusicSource::GetCurrentSpeed() const
{
	return Speed;
}

TOptional<Harmonix::FMusicTimeRange> UMetasoundMusicSource::GetLoopRegion() const
{
	// Read from the live clock rather than a stored request, so the reported region is by
	// construction the one the graph is enforcing.
	if (!CurrentMapChain || !CurrentMapChain->SongMaps || CurrentMapChain->LoopLengthTicks <= 0)
	{
		return {};
	}

	FMusicTimestamp LoopStart = CurrentMapChain->SongMaps->TickToMusicTimestamp(CurrentMapChain->FirstTickInLoop);
	FMusicTimestamp LoopEnd = CurrentMapChain->SongMaps->TickToMusicTimestamp(CurrentMapChain->FirstTickInLoop + CurrentMapChain->LoopLengthTicks);
	const Harmonix::FMusicTimeRange Range = Harmonix::FMusicTimeRange(LoopStart, LoopEnd);

	if (Range.IsEmpty())
	{
		return {};
	}

	return Range;
}

void UMetasoundMusicSource::SetLoopRegion(int32 StartBar, int32 NumBars)
{
	// Verbose, not Warning: a consumer driving this per-frame would spam the log.
	UE_LOGF(LogMetasoundMusicSource, Verbose,
		"UMetasoundMusicSource cannot be told to loop; the graph owns its transport. Ignoring request for %d bars from bar %d.",
		NumBars, StartBar);
}

TOptional<FMetasoundMusicSourceTime> UMetasoundMusicSource::GetSongTimeAtPlatformTime(double PlatformTimeSeconds, double OffsetSeconds) const
{
	if (!ClockHistory || !CurrentMapChain || !CurrentMapChain->SongMaps)
	{
		return {};
	}
	const ISongMapEvaluator& Maps = *CurrentMapChain->SongMaps;
	const TOptional<HarmonixMetasound::Analysis::FAnchoredSongTime> At =
		ClockHistory->GetSongTimeAtPlatformTime(Maps, PlatformTimeSeconds, OffsetSeconds);
	if (!At.IsSet())
	{
		return {};
	}
	return ToSourceTime(*At);
}

FMetasoundMusicSourceTime UMetasoundMusicSource::ToSourceTime(const HarmonixMetasound::Analysis::FAnchoredSongTime& At) const
{
	const ISongMapEvaluator& Maps = *CurrentMapChain->SongMaps;
	const int32 FirstTickInLoop = CurrentMapChain->FirstTickInLoop;
	const int32 LoopLengthTicks = CurrentMapChain->LoopLengthTicks;
	return FMetasoundMusicSourceTime{ SongPosAt(At), At.TransportState,
		{ At.JumpCounts, At.LoopPass(Maps, FirstTickInLoop, LoopLengthTicks), FirstTickInLoop, LoopLengthTicks } };
}

FMidiSongPos UMetasoundMusicSource::SongPosAt(const HarmonixMetasound::Analysis::FAnchoredSongTime& At) const
{
	const ISongMapEvaluator& Maps = *CurrentMapChain->SongMaps;
	const float TempoMapMs = At.TempoMapSeconds * 1000.0;
	FMidiSongPos SongPos;
	if (At.IsTickShifted(CurrentMapChain->LoopLengthTicks))
	{
		const float LocalMs = Maps.TickToMs(At.LocalTick(Maps));
		SongPos = CalculateSongPosForOffsetClock(Maps, LocalMs, At.TickShift);
	}
	else if (CurrentMapChain->LoopLengthTicks > 0)
	{
		// Wrapped on the clock's own tick, as LoopPass counts it. The tempo is still at the tempo map tick.
		SongPos = CalculateSongPosForLoopingOrMonotonic(*CurrentMapChain, Maps.TickToMs(At.LocalTick(Maps)));
		SongPos.AuthoredTempo = Maps.GetTempoAtTick(FMath::FloorToInt32(Maps.MsToTick(TempoMapMs)));
	}
	else
	{
		SongPos = CalculateSongPosForLoopingOrMonotonic(*CurrentMapChain, TempoMapMs);
	}
	SongPos.Speed = At.Speed;
	return SongPos;
}

TOptional<FVector> UMetasoundMusicSource::TryGetAudioSourceLocation() const
{
	if (UAudioComponent* AudioComponent = AudioComponentToWatch.Get())
	{
		return AudioComponent->GetComponentLocation();
	}
	return {};
}

#if !UE_BUILD_SHIPPING
FString UMetasoundMusicSource::GetDisplayName() const
{
#if WITH_EDITORONLY_DATA
	if (UAudioComponent* Component = AudioComponentToWatch.Get())
	{
		if (UMetaSoundSource* Source = Cast<UMetaSoundSource>(Component->GetSound()))
		{
			return FString::Printf(TEXT("MetasoundMusicSource: %s"), *Source->GetDisplayName().ToString());
		}
	}
#endif
	return TEXT("MetasoundMusicSource");
}
#endif

// ---- Update (called per frame by subsystem) ----

void UMetasoundMusicSource::Update()
{
	if (ensureMsgf(IsInGameThread(), TEXT("%hs called from non-game thread"), __FUNCTION__) == false)
	{
		return;
	}

	// Try to connect if not yet connected
	if (AudioComponentToWatch.IsValid() && !CurrentGeneratorHandle)
	{
		AttemptToConnect(AudioComponentToWatch.Get());
	}

	PrevSourceState = CachedSourceState;
	bSeekDetected = false;
	bLoopDetected = false;

	if (!ClockHistory)
	{
		// Connected but no history yet, or not connected at all
		CachedSourceState = AudioComponentToWatch.IsValid()
			? Harmonix::ESourceState::Preparing
			: Harmonix::ESourceState::Stopped;
		return;
	}

	// Read the transport state out under the entry lock.
	HarmonixMetasound::EMusicPlayerTransportState TransportState;
	{
		auto Entry = ClockHistory->PeekLastWritten();
		TransportState = Entry->CurrentTransportState;
	}

	if (HarmonixMetasound::Analysis::IsTransportAdvancing(TransportState))
	{
		CachedSourceState = Harmonix::ESourceState::Running;
		PrevPos = CurrentPos;
		RefreshFromHistory();
	}
	else if (TransportState == HarmonixMetasound::EMusicPlayerTransportState::Pausing
		|| TransportState == HarmonixMetasound::EMusicPlayerTransportState::Paused)
	{
		// The history holds at a pause anchor, so this settles on where the graph paused. A seek made while paused
		// only reaches the history when the clock next advances, so it shows up as the continue.
		CachedSourceState = Harmonix::ESourceState::Paused;
		PrevPos = CurrentPos;
		RefreshFromHistory();
	}
	else
	{
		CachedSourceState = Harmonix::ESourceState::Stopped;

		if (PrevSourceState != Harmonix::ESourceState::Stopped)
		{
			CurrentPos.Reset();
			PrevPos.Reset();
			RawPos.Reset();
			// A restart is neither a seek nor a loop, so it compares against nothing, as attaching does.
			LastJumps.Reset();
		}
	}

#if WITH_MUSIC_CLOCK_HISTORY_DEBUG
	// This source makes only the raw and the audio render position; its clocks offset the rest downstream.
	TStaticArray<TOptional<FMidiSongPos>, (int32)ECalibratedMusicTimebase::Count> SongPositions;
	for (TOptional<FMidiSongPos>& Pos : SongPositions)
	{
		Pos = CurrentPos;
	}
	SongPositions[(int32)ECalibratedMusicTimebase::RawAudioRenderTime] = RawPos;
	if (!HistoryDebugLog)
	{
		HistoryDebugLog = MakeShared<FMusicClockHistoryDebugLog>();
	}
	HistoryDebugLog->Capture(CurrentPos.IsSet(), *ClockHistory, SongPositions, CurrentMapChain.Get(), GetName(),
		AudioComponentToWatch.Get(), FString::Printf(TEXT("%s@%s"), *MidiSongPosAnalyzerAddress.OutputName.ToString(),
			*MidiSongPosAnalyzerAddress.NodeID.ToString(EGuidFormats::DigitsLower).Left(8)));
#endif
}

// ---- History-Based Position ----

void UMetasoundMusicSource::RefreshFromHistory()
{
	using namespace HarmonixMetasound::Analysis;

	check(IsInGameThread());

	if (ClockHistory->Positions.NumWrittenSlots() == 0)
	{
		return;
	}

	if (!CurrentMapChain || !CurrentMapChain->SongMaps || !CurrentMapChain->IsLatest())
	{
		CurrentMapChain = ClockHistory->GetLatestMapsForConsumer();
		if (!CurrentMapChain || !CurrentMapChain->SongMaps)
		{
			return;
		}
	}

	// Read the raw position under the entry lock.
	int32 TickAtRawRenderTime;
	float SpeedAtRawRenderTime;
	{
		auto Entry = ClockHistory->PeekLastWritten();
		TickAtRawRenderTime = Entry->UpToTick;
		SpeedAtRawRenderTime = Entry->CurrentSpeed;
	}

	// Intentionally kept out of the lock.
	RawPos.Emplace();
	RawPos->SetByTick(TickAtRawRenderTime, *CurrentMapChain->SongMaps, SpeedAtRawRenderTime);

	// FPlatformTime::Seconds() is what the anchors are stamped with. Before the first one there is no answer,
	// so the position is unset, including one left from a history this source was attached to before.
	const TOptional<FAnchoredSongTime> At =
		ClockHistory->GetSongTimeAtPlatformTime(*CurrentMapChain->SongMaps, FPlatformTime::Seconds());
	if (!At.IsSet())
	{
		CurrentPos.Reset();
		return;
	}

	const FMetasoundMusicSourceTime SongTime = ToSourceTime(*At);
	if (LastJumps.IsSet())
	{
		bSeekDetected = SongTime.Jumps.SeekedSince(*LastJumps);
		bLoopDetected = SongTime.Jumps.LoopedSince(*LastJumps) && !bSeekDetected;
	}
	LastJumps = SongTime.Jumps;

	CurrentPos = SongTime.SongPos;
	Speed = At->Speed;
}

// ---- Song Position Calculation ----

FMidiSongPos UMetasoundMusicSource::CalculateSongPosForLoopingOrMonotonic(const HarmonixMetasound::Analysis::FSongMapChain& MapChain, float AbsoluteMs) const
{
	const ISongMapEvaluator& Maps = *MapChain.SongMaps;
	float NewPositionTick = 0.f;
	if (MapChain.LoopLengthTicks > 0)
	{
		float DrivingTick = Maps.MsToTick(AbsoluteMs);
		float TickPastLoop = MapChain.FirstTickInLoop + MapChain.LoopLengthTicks;
		if (DrivingTick >= TickPastLoop)
		{
			float WrappedTick = MapChain.FirstTickInLoop
				+ FMath::Fmod(DrivingTick - MapChain.FirstTickInLoop, static_cast<float>(MapChain.LoopLengthTicks));

			FMidiSongPos OutSongPos;
			OutSongPos.SetByTick(WrappedTick, Maps);
			OutSongPos.AuthoredTempo = Maps.GetTempoAtTick(FMath::FloorToInt32(DrivingTick));
			return OutSongPos;
		}
		NewPositionTick = DrivingTick;
	}
	else
	{
		NewPositionTick = Maps.MsToTick(AbsoluteMs);
	}

	FMidiSongPos OutSongPos;
	OutSongPos.SetByMsAndTick(AbsoluteMs, NewPositionTick, Maps);
	return OutSongPos;
}

FMidiSongPos UMetasoundMusicSource::CalculateSongPosForOffsetClock(const ISongMapEvaluator& Maps, float PositionMs, float ClockTickOffset) const
{
	float NewPositionTick = Maps.MsToTick(PositionMs);
	FMidiSongPos OutSongPos;
	OutSongPos.SetByTick(NewPositionTick, Maps);
	OutSongPos.AuthoredTempo = Maps.GetTempoAtTick(FMath::FloorToInt32(NewPositionTick - ClockTickOffset));
	return OutSongPos;
}

// ---- Generator Connection ----

bool UMetasoundMusicSource::AttemptToConnect(UAudioComponent* InAudioComponent)
{
	using namespace HarmonixMetasound::Analysis;

	check(IsInGameThread());
	if (!AudioComponentToWatch.IsValid() || MetasoundOutputName.IsNone())
	{
		return false;
	}

	if (!Cast<UMetaSoundSource>(AudioComponentToWatch->GetSound()))
	{
		return false;
	}

	DetachAllCallbacks();
	CurrentGeneratorHandle.Reset(UMetasoundGeneratorHandle::CreateMetaSoundGeneratorHandle(AudioComponentToWatch.Get()));
	if (!CurrentGeneratorHandle)
	{
		return false;
	}

	bool bWatchingOutput = CurrentGeneratorHandle->WatchOutput(MetasoundOutputName,
		FOnMetasoundOutputValueChangedNative::CreateLambda([](FName, const FMetaSoundOutput&) {}),
		FMidiSongPosVertexAnalyzer::GetAnalyzerName(),
		FMidiSongPosVertexAnalyzer::SongPosition.Name);

	if (bWatchingOutput)
	{
		ensure(CurrentGeneratorHandle->TryCreateAnalyzerAddress(MetasoundOutputName,
			FMidiSongPosVertexAnalyzer::GetAnalyzerName(),
			FMidiSongPosVertexAnalyzer::SongPosition.Name,
			MidiSongPosAnalyzerAddress));
	}

	GeneratorAttachedCallbackHandle = CurrentGeneratorHandle->OnGeneratorHandleAttached.AddUObject(
		this, &UMetasoundMusicSource::OnGeneratorAttached);
	GeneratorDetachedCallbackHandle = CurrentGeneratorHandle->OnGeneratorHandleDetached.AddUObject(
		this, &UMetasoundMusicSource::OnGeneratorDetached);
	GeneratorIOUpdatedCallbackHandle = CurrentGeneratorHandle->OnIOUpdatedWithChanges.AddUObject(
		this, &UMetasoundMusicSource::OnGeneratorIOUpdatedWithChanges);

	GraphChangedCallbackHandle = CurrentGeneratorHandle->AddGraphSetCallback(
		UMetasoundGeneratorHandle::FOnSetGraph::FDelegate::CreateUObject(this, &UMetasoundMusicSource::OnGraphSet));

	return true;
}

void UMetasoundMusicSource::DetachAllCallbacks()
{
	if (CurrentGeneratorHandle)
	{
		CurrentGeneratorHandle->OnGeneratorHandleAttached.Remove(GeneratorAttachedCallbackHandle);
		GeneratorAttachedCallbackHandle.Reset();
		CurrentGeneratorHandle->OnGeneratorHandleDetached.Remove(GeneratorDetachedCallbackHandle);
		GeneratorDetachedCallbackHandle.Reset();
		CurrentGeneratorHandle->OnIOUpdatedWithChanges.Remove(GeneratorIOUpdatedCallbackHandle);
		GeneratorIOUpdatedCallbackHandle.Reset();
		CurrentGeneratorHandle->RemoveGraphSetCallback(GraphChangedCallbackHandle);
		GraphChangedCallbackHandle.Reset();
	}
	SetClockHistory(nullptr);
}

void UMetasoundMusicSource::OnGeneratorAttached()
{
	OnConnected.Broadcast();

	UnderlyingGenerator = CurrentGeneratorHandle->GetGenerator();
	SetClockHistory(UMidiClockUpdateSubsystem::GetOrCreateClockHistory(MidiSongPosAnalyzerAddress));
	if (!ClockHistory)
	{
		UE_LOGF(LogMetasoundMusicSource, Warning, "OnGeneratorAttached: Failed to create clock history for address '%ls'", *MidiSongPosAnalyzerAddress.ToString());
		return;
	}
}

void UMetasoundMusicSource::OnGraphSet()
{
	SetClockHistory(UMidiClockUpdateSubsystem::GetOrCreateClockHistory(MidiSongPosAnalyzerAddress));
	if (!ClockHistory)
	{
		UE_LOGF(LogMetasoundMusicSource, Warning, "OnGraphSet: Failed to create clock history for address '%ls'", *MidiSongPosAnalyzerAddress.ToString());
		return;
	}
}

void UMetasoundMusicSource::OnGeneratorIOUpdatedWithChanges(const TArray<Metasound::FVertexInterfaceChange>& VertexInterfaceChanges)
{
	if (!MetasoundOutputName.IsNone() && VertexInterfaceChanges.Num() > 0)
	{
		SetClockHistory(UMidiClockUpdateSubsystem::GetOrCreateClockHistory(MidiSongPosAnalyzerAddress));
		if (!ClockHistory)
		{
			UE_LOGF(LogMetasoundMusicSource, Warning, "OnGeneratorIOUpdatedWithChanges: Failed to create clock history for address '%ls'", *MidiSongPosAnalyzerAddress.ToString());
			return;
		}
	}
}

void UMetasoundMusicSource::OnGeneratorDetached()
{
	TWeakPtr<Metasound::FMetasoundGenerator> DetachingGenerator = CurrentGeneratorHandle->GetGenerator();
	if (DetachingGenerator != UnderlyingGenerator)
	{
		return;
	}

	OnDisconnected.Broadcast();

	SetClockHistory(nullptr);
}

void UMetasoundMusicSource::SetClockHistory(const UMidiClockUpdateSubsystem::FClockHistoryPtr& NewHistory)
{
	if (NewHistory != ClockHistory)
	{
		ClockHistory = NewHistory;
		CurrentMapChain = nullptr;
		LastJumps.Reset();
		// Positions from another history, or from none, mean nothing here.
		CurrentPos.Reset();
		PrevPos.Reset();
		RawPos.Reset();
	}
}
