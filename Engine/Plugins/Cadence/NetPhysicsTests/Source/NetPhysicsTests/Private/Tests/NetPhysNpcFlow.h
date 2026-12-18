// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "CoreTypes.h"
#include "GameFramework/PlayerController.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestPawnFlow.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** What the input and state flow specs of the network physics component share: an input no two frames have alike, and what each world held after every engine frame. */
namespace UE::NetPhysics::Tests::NpcFlow
{

static constexpr int32 OwnerClient = 0;
static constexpr int32 ObserverClient = 1;
static constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
static constexpr int32 OwnerWorld = 1;
static constexpr int32 ObserverWorld = 2;

/** Row flag bits of the data a callback was given. */
static constexpr uint8 ReceivedFlag = 1;
static constexpr uint8 AlteredFlag = 2;

/** The move fed on one engine frame: opposite directions in turn, so the pawn stays near where it is, and a size no other frame of a 64-frame window has, shrinking from frame to frame, so a merge of an older input into a newer one shows in the value. */
inline float GetDistinctMove(int32 EngineFrame)
{
	const float Size = 0.6f - 0.004f * static_cast<float>(EngineFrame % 64);
	return (EngineFrame % 2) == 0 ? Size : -Size;
}

/** As GetDistinctMove with a size that grows from frame to frame: a merge of an older input into a newer one leaves the newer value as it is. */
inline float GetGrowingMove(int32 EngineFrame)
{
	const float Size = 0.3f + 0.004f * static_cast<float>(EngineFrame % 64);
	return (EngineFrame % 2) == 0 ? Size : -Size;
}

/** What the case held after one engine frame. */
struct FFrameSample
{
	int32 EngineFrame = 0;
	/** The move the owner's drive was fed before the frame. */
	float OwnerMove = 0.0f;
	/** The server frame each world simulates next, after the frame. */
	int32 ServerUpcomingFrame = 0;
	int32 OwnerUpcomingFrame = 0;
	int32 ObserverUpcomingFrame = 0;
	FNetPhysPawnFlowStatus Server;
	FNetPhysPawnFlowStatus Owner;
	FNetPhysPawnFlowStatus Observer;
	/** How many resimulations each client's solver has run. */
	int32 OwnerNumResims = 0;
	int32 ObserverNumResims = 0;
	/** The input buffer time the server holds for the owner's player controller, in ms; negative without one. */
	float ServerBufferTargetMs = -1.0f;
	/** How many frames ahead of the step it just ran the server holds inputs of the pawn: what its buffer scaling measured on that step. */
	int32 ServerBufferFrames = 0;
};

/** Ticks one engine frame at a time, feeds the owner's drive, and keeps what every world held after each frame. */
class FSampler
{
public:
	FSampler(FNetPhysFixture& InFixture, FNetPhysBodyId InPawn)
		: Fixture(InFixture)
		, Pawn(InPawn)
	{
	}

	/** Ticks NumEngineFrames frames; with bFeedOwner the owner's drive is fed the distinct move of each frame. */
	void Tick(int32 NumEngineFrames, bool bFeedOwner = true)
	{
		IHost& Host = Fixture.GetHost();
		for (int32 Index = 0; Index < NumEngineFrames; ++Index)
		{
			FFrameSample Sample;
			Sample.EngineFrame = Fixture.GetEngineFrame();
			if (bFeedOwner)
			{
				Sample.OwnerMove = bHasFixedMove ? FixedMove : (bGrowingMoves ? GetGrowingMove(Sample.EngineFrame) : GetDistinctMove(Sample.EngineFrame));
				Host.SetPawnMoveInputInWorld(Pawn, OwnerWorld, FVector2D(Sample.OwnerMove, 0.0));
			}
			Fixture.TickFrames(1);
			Sample.ServerUpcomingFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
			Sample.OwnerUpcomingFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			Sample.ObserverUpcomingFrame = Fixture.NumWorlds() > ObserverWorld ? Fixture.GetUpcomingServerFrame(ObserverWorld) : 0;
			Sample.Server = Host.GetPawnFlowStatus(Pawn, ServerWorld);
			Sample.Owner = Host.GetPawnFlowStatus(Pawn, OwnerWorld);
			Sample.OwnerNumResims = Fixture.GetRecorder().NumResims(OwnerWorld);
			if (Fixture.NumWorlds() > ObserverWorld)
			{
				Sample.Observer = Host.GetPawnFlowStatus(Pawn, ObserverWorld);
				Sample.ObserverNumResims = Fixture.GetRecorder().NumResims(ObserverWorld);
			}
			const APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
			Sample.ServerBufferTargetMs = ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f;
			Sample.ServerBufferFrames = Sample.Server.InputHistoryLatestServerFrame - (Sample.ServerUpcomingFrame - 1);
			Samples.Add(Sample);
		}
	}

	int32 Num() const
	{
		return Samples.Num();
	}

	const FFrameSample& operator[](int32 Index) const
	{
		return Samples[Index];
	}

	const FFrameSample& Last() const
	{
		return Samples.Last();
	}

	/** True: the owner is fed moves whose size grows from frame to frame instead of shrinking. */
	bool bGrowingMoves = false;
	/** True: the owner is fed FixedMove on every frame, so a client that holds the last input it has predicts the pawn exactly. */
	bool bHasFixedMove = false;
	float FixedMove = 0.0f;

private:
	FNetPhysFixture& Fixture;
	FNetPhysBodyId Pawn;
	TArray<FFrameSample> Samples;
};

/** The value of the last forward row of one kind on each server frame. */
inline TMap<int32, float> GetForwardValuesByFrame(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind)
{
	TMap<int32, float> ValueByFrame;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == Kind && !Row.bIsResim)
		{
			ValueByFrame.Add(Row.ServerFrame, Row.Value);
		}
	}
	return ValueByFrame;
}

/** The value of the forward state the rows built for each stamp: what the state stamped with a server frame holds. */
inline TMap<int32, float> GetStateValuesByStamp(const TArray<FNetPhysPawnCallbackRow>& Rows)
{
	TMap<int32, float> ValueByStamp;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildState && !Row.bIsResim)
		{
			ValueByStamp.Add(Row.DataServerFrame, Row.Value);
		}
	}
	return ValueByStamp;
}

/** The first forward row of one kind on a server frame; null without one. */
inline const FNetPhysPawnCallbackRow* FindForwardRow(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, int32 ServerFrame)
{
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == Kind && !Row.bIsResim && Row.ServerFrame == ServerFrame)
		{
			return &Row;
		}
	}
	return nullptr;
}

/** Forward rows of one kind in [FromFrame, ToFrame] whose data carries every bit of FlagsSet and none of FlagsClear. */
inline int32 CountForwardWithFlags(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, int32 FromFrame, int32 ToFrame, uint8 FlagsSet, uint8 FlagsClear)
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		const bool bInRange = Row.Kind == Kind && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame;
		NumRows += (bInRange && (Row.Flags & FlagsSet) == FlagsSet && (Row.Flags & FlagsClear) == 0) ? 1 : 0;
	}
	return NumRows;
}

/** The step at which the server first validated an input stamped with each server frame: when a copy of that input first reached the physics thread. */
inline TMap<int32, int32> GetFirstValidationStepByInputFrame(const TArray<FNetPhysPawnCallbackRow>& ServerRows)
{
	TMap<int32, int32> StepByInputFrame;
	for (const FNetPhysPawnCallbackRow& Row : ServerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ValidateInput && (Row.Flags & FNetPhysPawnCallbackRow::GameThreadFlag) == 0 && !StepByInputFrame.Contains(Row.DataServerFrame))
		{
			StepByInputFrame.Add(Row.DataServerFrame, Row.ServerFrame);
		}
	}
	return StepByInputFrame;
}

/** What a stretch of lost owner packets did to the server's input buffer, read from when each input first reached the server's physics thread. */
struct FLossWindow
{
	/** The input the owner built in the first engine frame whose packets were lost. */
	int32 FirstLostFrame = 0;
	int32 NumLostPackets = 0;
	/** How many frames ahead of its step the server held inputs right before the loss. */
	int32 BufferFrames = 0;
	/** The server frames judged: from before the first lost input to after the server caught up. */
	int32 FromFrame = 0;
	int32 ToFrame = 0;
	/** Frames whose input had not reached the server's physics thread when the server stepped them. */
	TArray<int32> HoleFrames;
	/** Of the hole frames: those whose input reached it later. */
	TArray<int32> LateFrames;
};

/** Loses every packet the owner sends for NumPackets engine frames, then ticks NumFramesAfter more; with ExtraLagFrames the owner's packets are also held back that many frames longer from the loss on. The hole frames are read with FindHoles once the rows are in. */
inline FLossWindow LoseOwnerPackets(FNetPhysFixture& Fixture, FSampler& Sampler, int32 NumPackets, int32 NumFramesAfter, int32 ExtraLagFrames = 0)
{
	FLossWindow Window;
	const FFrameSample& Before = Sampler.Last();
	Window.BufferFrames = Before.Server.InputHistoryLatestServerFrame - (Before.ServerUpcomingFrame - 1);
	Window.FirstLostFrame = Before.OwnerUpcomingFrame;
	Window.NumLostPackets = NumPackets;
	Window.FromFrame = Window.FirstLostFrame - 3;
	Window.ToFrame = Window.FirstLostFrame + NumPackets + 6;
	if (ExtraLagFrames > 0)
	{
		Fixture.SetLagFrames(OwnerWorld, Fixture.GetLagFrames() + static_cast<uint32>(ExtraLagFrames));
	}
	Fixture.SetDropPackets(OwnerWorld, true);
	Sampler.Tick(NumPackets);
	Fixture.SetDropPackets(OwnerWorld, false);
	Sampler.Tick(NumFramesAfter);
	return Window;
}

/** Fills the hole frames of a loss window from the server's validation rows: a frame is a hole when no copy of its input was validated by the step that needed it. */
inline void FindHoles(const TArray<FNetPhysPawnCallbackRow>& ServerRows, FLossWindow& Window)
{
	const TMap<int32, int32> FirstValidationStep = GetFirstValidationStepByInputFrame(ServerRows);
	for (int32 Frame = Window.FromFrame; Frame <= Window.ToFrame; ++Frame)
	{
		const int32* Step = FirstValidationStep.Find(Frame);
		if (Step == nullptr || *Step > Frame)
		{
			Window.HoleFrames.Add(Frame);
			if (Step != nullptr)
			{
				Window.LateFrames.Add(Frame);
			}
		}
	}
}

/** A floor and one pawn built as Params say on a fixture set up with Options, every client synced and the pawn in every world; an invalid id when a set-up check failed. */
inline FNetPhysBodyId SetUpPawn(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, const FNetPhysPawnParams& Params)
{
	if (!Spec.Fixture.SetUp(Spec, Options))
	{
		return FNetPhysBodyId();
	}
	return NpcRows::SpawnPawnAndWait(Spec, Params);
}

} // namespace UE::NetPhysics::Tests::NpcFlow

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
