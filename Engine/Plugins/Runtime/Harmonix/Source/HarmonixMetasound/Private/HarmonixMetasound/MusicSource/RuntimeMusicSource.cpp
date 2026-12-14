// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HarmonixMetasound/MusicSource/RuntimeMusicSource.h"
#include "Harmonix.h"
#include "HarmonixMetasound/Subsystems/MidiClockUpdateSubsystem.h"
#include "HarmonixMidi/MidiFile.h"
#include "HarmonixMidi/MusicTimeRange.h"

void URuntimeMusicSource::BeginDestroy()
{
	UMidiClockUpdateSubsystem::StopTrackingMusicSource(this);
	Super::BeginDestroy();
}

void URuntimeMusicSource::Initialize(TSharedPtr<Harmonix::ITimeSource> InTimeSource, const ISongMapEvaluator* InSongMaps)
{
	TimeSource = InTimeSource;
	MidiFile = nullptr;

	DefaultMaps.EmptyAllMaps();
	if (InSongMaps)
	{
		DefaultMaps.Copy(*InSongMaps, 0, InSongMaps->GetSongLengthData().LastTick);
	}
	else
	{
		DefaultMaps.Init(Harmonix::Midi::Constants::GTicksPerQuarterNoteInt);
		DefaultMaps.GetTempoMap().AddTempoInfoPoint(Harmonix::Midi::Constants::BPMToMidiTempo(120.0f), 0);
		DefaultMaps.GetBarMap().AddTimeSignatureAtBarIncludingCountIn(0, 4, 4);
	}

	// Re-apply any existing loop region to the (possibly new) time source.
	ApplyLoopRegionToTimeSource();
}

void URuntimeMusicSource::InitializeWithMidi(TSharedPtr<Harmonix::ITimeSource> InTimeSource, UMidiFile* InMidiFile)
{
	TimeSource = InTimeSource;
	MidiFile = InMidiFile;

	// Re-apply any existing loop region to the (possibly new) time source.
	ApplyLoopRegionToTimeSource();
}

void URuntimeMusicSource::Start()
{
	if (TimeSource)
	{
		TimeSource->RequestStart(StartPositionSeconds);
	}
}

void URuntimeMusicSource::Pause()
{
	if (TimeSource)
	{
		TimeSource->RequestPause();
	}
}

void URuntimeMusicSource::Continue()
{
	if (TimeSource)
	{
		TimeSource->RequestContinue();
	}
}

void URuntimeMusicSource::Stop()
{
	if (TimeSource)
	{
		TimeSource->RequestStop();
	}
	CurrentPos.Reset();
	PrevPos.Reset();
}

Harmonix::ESourceState URuntimeMusicSource::GetSourceState() const
{
	if (TimeSource)
	{
		return TimeSource->GetCurrentSourceState();
	}
	return Harmonix::ESourceState::Stopped;
}

Harmonix::FSourceTransition URuntimeMusicSource::GetLatestTransition() const
{
	if (TimeSource)
	{
		return TimeSource->GetLatestTransition();
	}
	return {};
}

const TOptional<FMidiSongPos>& URuntimeMusicSource::TryGetCurrentSongPos() const
{
	return CurrentPos;
}

const TOptional<FMidiSongPos>& URuntimeMusicSource::TryGetPreviousSongPos() const
{
	return PrevPos;
}

const ISongMapEvaluator* URuntimeMusicSource::GetCurrentSongMapEvaluator() const
{
	return GetMaps();
}

float URuntimeMusicSource::GetCurrentSpeed() const
{
	if (TimeSource)
	{
		return TimeSource->GetSpeed();
	}
	return 1.0f;
}

TOptional<Harmonix::FMusicTimeRange> URuntimeMusicSource::GetLoopRegion() const
{
	const ISongMapEvaluator* Maps = GetMaps();
	if (!TimeSource || !Maps)
	{
		return {};
	}
	
	TOptional<Harmonix::FTimeRange> LoopRangeSeconds = TimeSource->GetLoopRange();
	if (!LoopRangeSeconds || !LoopRange)
	{
		return {};
	}
	
	return LoopRange;
}

void URuntimeMusicSource::SetLoopRegion(int32 StartBar, int32 NumBars)
{
	LoopRange = Harmonix::FMusicTimeRange::FromBars(StartBar, NumBars);
	ApplyLoopRegionToTimeSource();
}

void URuntimeMusicSource::ClearLoopRegion()
{
	LoopRange.Reset();
	if (TimeSource)
	{
		TimeSource->RequestClearLoop();
	}
}

void URuntimeMusicSource::ApplyLoopRegionToTimeSource()
{
	const ISongMapEvaluator* Maps = GetMaps();
	if (!LoopRange.IsSet() || LoopRange->IsEmpty() || !Maps)
	{
		if (TimeSource)
		{
			TimeSource->RequestClearLoop();
		}
		return;
	}
	
	Harmonix::FTimeRange LoopRangeSeconds = LoopRange->ToTimeRange(*Maps);

	if (TimeSource)
	{
		TimeSource->RequestSetLoop(LoopRangeSeconds.GetStart(), LoopRangeSeconds.GetLength());
	}
}

void URuntimeMusicSource::Seek(const FMusicTimestamp& Timestamp)
{
	if (!TimeSource)
	{
		return;
	}

	const ISongMapEvaluator* Maps = GetMaps();
	if (!Maps)
	{
		return;
	}

	float Tick = Maps->MusicTimestampToTick(Timestamp);
	float Ms = Maps->TickToMs(Tick);
	float Seconds = Ms / 1000.f;

	TimeSource->RequestSeek(Seconds);
}

void URuntimeMusicSource::SetTempo(float BPM)
{
	if (BPM <= 0.f)
	{
		return;
	}

	// When driven by a MIDI file, we can't modify external maps — copy to DefaultMaps first
	if (MidiFile.IsValid())
	{
		const ISongMapEvaluator* ExternalMaps = MidiFile->GetSongMaps();
		if (ExternalMaps)
		{
			DefaultMaps.Copy(*ExternalMaps, 0, ExternalMaps->GetSongLengthData().LastTick);
		}
		MidiFile = nullptr;
	}

	DefaultMaps.EmptyTempoMap();
	DefaultMaps.GetTempoMap().AddTempoInfoPoint(Harmonix::Midi::Constants::BPMToMidiTempo(BPM), 0);

	ApplyLoopRegionToTimeSource();
}

void URuntimeMusicSource::SetTimeSignature(int32 Numerator, int32 Denominator)
{
	if (Numerator <= 0 || Denominator <= 0)
	{
		return;
	}

	// When driven by a MIDI file, copy to DefaultMaps first
	if (MidiFile.IsValid())
	{
		const ISongMapEvaluator* ExternalMaps = MidiFile->GetSongMaps();
		if (ExternalMaps)
		{
			DefaultMaps.Copy(*ExternalMaps, 0, ExternalMaps->GetSongLengthData().LastTick);
		}
		MidiFile = nullptr;
	}

	DefaultMaps.EmptyBarMap();
	DefaultMaps.EmptyBeatMap();
	DefaultMaps.GetBarMap().AddTimeSignatureAtBarIncludingCountIn(0, Numerator, Denominator);

	ApplyLoopRegionToTimeSource();
}

void URuntimeMusicSource::SetSpeed(float Speed)
{
	if (TimeSource)
	{
		TimeSource->RequestSetSpeed(Speed);
	}
}

TOptional<FVector> URuntimeMusicSource::TryGetAudioSourceLocation() const
{
	if (TimeSource)
	{
		return TimeSource->TryGetAudioSourceLocation();
	}
	return {};
}

void URuntimeMusicSource::Update()
{
	check(IsInGameThread());

	if (!TimeSource)
	{
		return;
	}

	TimeSource->Update();

	// A paused source holds its position until a seek moves it.
	const Harmonix::FSourceTransition Transition = TimeSource->GetLatestTransition();
	const bool bSeekedWhilePaused = Transition.To == Harmonix::ESourceState::Paused && Transition.Jump == Harmonix::ESourceJump::Seek;
	if (TimeSource->GetCurrentSourceState() != Harmonix::ESourceState::Running && !bSeekedWhilePaused)
	{
		return;
	}

	const ISongMapEvaluator* Maps = GetMaps();
	if (!Maps)
	{
		return;
	}

	PrevPos = CurrentPos;

	// The time source owns loop enforcement. It wraps its own time and reports ESourceJump::Loop,
	// so GetCurrentTime() is already within the loop region here. No wrapping needed.
	double SourceTimeSeconds = TimeSource->GetCurrentTime();
	float SourceTimeMs = static_cast<float>(SourceTimeSeconds * 1000.0);

	CurrentPos.Emplace();
	CurrentPos->SetByMs(SourceTimeMs, *Maps, GetCurrentSpeed());
}

#if !UE_BUILD_SHIPPING
FString URuntimeMusicSource::GetDisplayName() const
{
	if (TimeSource)
	{
		return FString::Printf(TEXT("RuntimeMusicSource: %s"), *TimeSource->GetDisplayName());
	}
	return TEXT("RuntimeMusicSource (no time source)");
}
#endif

const ISongMapEvaluator* URuntimeMusicSource::GetMaps() const
{
	if (MidiFile.IsValid())
	{
		return MidiFile->GetSongMaps();
	}
	return &DefaultMaps;
}
