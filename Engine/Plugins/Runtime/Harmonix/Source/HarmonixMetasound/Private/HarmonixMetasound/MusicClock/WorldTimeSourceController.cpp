// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "HarmonixMetasound/MusicClock/WorldTimeSourceController.h"

#include "Engine/World.h"
#include "HarmonixMidi/MusicTimeRange.h"
#include "Misc/App.h"

Harmonix::FWorldTimeSourceController::FWorldTimeSourceController(UObject* InContextObj)
	: ContextObj(InContextObj)
{
}

FString Harmonix::FWorldTimeSourceController::GetDisplayName() const
{
	return TEXT("RealTimeSourceController");
}

TOptional<FVector> Harmonix::FWorldTimeSourceController::TryGetAudioSourceLocation() const
{
	return {};
}

double Harmonix::FWorldTimeSourceController::GetDeltaTime() const
{
	if (TStrongObjectPtr<UObject> Obj = ContextObj.Pin())
	{
		if (const UWorld* World = Obj->GetWorld())
		{
			FGameTime GameTime = World->GetTime();
			return GameTime.GetDeltaWorldTimeSeconds();
		}
	}

	return 0.0;
}

void Harmonix::FWorldTimeSourceController::Update()
{
	double DeltaTime = GetDeltaTime() * Speed;

	const ESourceState PrevState = CurrentSourceState;
	ESourceJump Jump = ESourceJump::None;

	if (PendingTransport)
	{
		CurrentSourceState = PendingTransport->State;
		if (PendingTransport->TimeSeconds)
		{
			RunTimeSeconds = *PendingTransport->TimeSeconds;

			// Observers only see where the frame ends, so any explicit time change between playing states is a seek (e.g. Stop then Start).
			if (PrevState != ESourceState::Stopped && CurrentSourceState != ESourceState::Stopped)
			{
				Jump = ESourceJump::Seek;
			}
		}

		PendingTransport.Reset();
	}

	// Requests that cancel out, such as Pause then Continue, leave the source advancing as usual.
	const bool bRunningThroughout = PrevState == ESourceState::Running && CurrentSourceState == ESourceState::Running;
	if (bRunningThroughout && Jump == ESourceJump::None)
	{
		RunTimeSeconds += DeltaTime;

		if (LoopRangeSeconds.IsSet() && RunTimeSeconds >= LoopRangeSeconds->GetEnd())
		{
			RunTimeSeconds = LoopRangeSeconds->WrapTimeToRange(RunTimeSeconds);
			Jump = ESourceJump::Loop;
		}
	}

	LatestTransition = { PrevState, CurrentSourceState, Jump };
}

Harmonix::ESourceState Harmonix::FWorldTimeSourceController::GetCurrentSourceState() const
{
	return CurrentSourceState;
}

Harmonix::FSourceTransition Harmonix::FWorldTimeSourceController::GetLatestTransition() const
{
	return LatestTransition;
}

double Harmonix::FWorldTimeSourceController::GetCurrentTime() const
{
	return RunTimeSeconds;
}

float Harmonix::FWorldTimeSourceController::GetSpeed() const
{
	if (TStrongObjectPtr<UObject> Obj = ContextObj.Pin())
	{
		if (const UWorld* World = Obj->GetWorld())
		{
			FGameTime GameTime = World->GetTime();
			if (GameTime.GetDeltaRealTimeSeconds() > 0.0f)
			{
				return GameTime.GetTimeDilation() * Speed;
			}
			return Speed;
		}
	}

	return 0.0;
}

void Harmonix::FWorldTimeSourceController::SetSpeed(float InSpeed)
{
	Speed = FMath::Clamp(InSpeed, 0.01f, 10.0f);
}

Harmonix::FWorldTimeSourceController::FPendingTransport& Harmonix::FWorldTimeSourceController::GetPendingTransport()
{
	if (!PendingTransport)
	{
		PendingTransport.Emplace(FPendingTransport{ CurrentSourceState });
	}
	return *PendingTransport;
}

void Harmonix::FWorldTimeSourceController::Start(float InStartTime)
{
	FPendingTransport& Pending = GetPendingTransport();
	if (Pending.State == ESourceState::Stopped)
	{
		Pending.State = ESourceState::Running;
		Pending.TimeSeconds = InStartTime;
	}
}

void Harmonix::FWorldTimeSourceController::Stop()
{
	FPendingTransport& Pending = GetPendingTransport();
	Pending.State = ESourceState::Stopped;
	Pending.TimeSeconds = 0.0;
}

void Harmonix::FWorldTimeSourceController::Pause()
{
	FPendingTransport& Pending = GetPendingTransport();
	if (Pending.State == ESourceState::Running)
	{
		Pending.State = ESourceState::Paused;
	}
}

void Harmonix::FWorldTimeSourceController::Continue()
{
	FPendingTransport& Pending = GetPendingTransport();
	if (Pending.State == ESourceState::Paused)
	{
		Pending.State = ESourceState::Running;
	}
}

void Harmonix::FWorldTimeSourceController::Seek(float InSeekTime)
{
	FPendingTransport& Pending = GetPendingTransport();
	if (Pending.State != ESourceState::Stopped)
	{
		Pending.TimeSeconds = FMath::Max(InSeekTime, 0.0f);
	}
}

void Harmonix::FWorldTimeSourceController::RequestSetLoop(float StartSeconds, float LengthSeconds)
{
	LoopRangeSeconds.Reset();
	if (LengthSeconds > 0.0f)
	{
		const float EndSeconds = StartSeconds + LengthSeconds;
		if (EndSeconds > StartSeconds)
		{
			LoopRangeSeconds = FTimeRange(StartSeconds, EndSeconds - StartSeconds);
		}
	}
}

void Harmonix::FWorldTimeSourceController::RequestClearLoop()
{
	LoopRangeSeconds.Reset();
}

TOptional<Harmonix::FTimeRange> Harmonix::FWorldTimeSourceController::GetLoopRange() const
{
	return LoopRangeSeconds;
}
