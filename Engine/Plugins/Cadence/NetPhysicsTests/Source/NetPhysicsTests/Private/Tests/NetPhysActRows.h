// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "NetPhysNpcRows.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestSpec.h"

#include <initializer_list>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Set-up and readings of the networked action cases: a pawn with the action handler, requests, and counts over the rows of applied and received actions. */
namespace UE::NetPhysics::Tests::ActRows
{

using EStyle = FNetworkPhysicsActionPayload::EActionAuthorStyle;

constexpr int32 OwnerClient = 0;
constexpr int32 ObserverClient = 1;
constexpr int32 ServerWorld = FNetPhysFixture::ServerWorldIndex;
constexpr int32 OwnerWorld = 1;
constexpr int32 ObserverWorld = 2;
constexpr int32 AnyPass = INDEX_NONE;
constexpr int32 AnyFrame = MIN_int32;

/** What a case changes of the default set-up before the worlds exist. */
struct FSetup
{
	FSetup()
	{
		Params.Actions.bEnabled = true;
	}

	TArray<FNetPhysCVarOverride> CVars;
	TOptional<uint32> LagFrames;
	/** Set to false for a solver that does not step with a fixed step. */
	TOptional<bool> bTickPhysicsAsync;
	FNetPhysPawnParams Params;
	/** Server steps ticked after the pawn is controlled, so it rests on the floor. */
	int32 NumSettleSteps = 30;
};

/** Sets the fixture up, spawns the pawn at rest on a floor and waits for it; an invalid id when a set-up check failed. */
inline FNetPhysBodyId SpawnActionPawn(FNetPhysSpecBase& Spec, FNetPhysFixtureOptions Options, const FSetup& Setup)
{
	Options.CVars.Append(Setup.CVars);
	if (Setup.LagFrames.IsSet())
	{
		Options.LagFrames = Setup.LagFrames.GetValue();
	}
	if (Setup.bTickPhysicsAsync.IsSet())
	{
		Options.PhysicsSettings.bTickPhysicsAsync = Setup.bTickPhysicsAsync.GetValue();
		Options.bExpectFixedStep = Setup.bTickPhysicsAsync.GetValue();
	}
	if (!Spec.Fixture.SetUp(Spec, Options))
	{
		return FNetPhysBodyId();
	}
	/** An actor that is no pawn is controlled through its owner, which the wait for a possessed pawn does not see. */
	FNetPhysPawnParams Params = Setup.Params;
	Spec.Fixture.GetHost().SpawnFloor(0.0f);
	Params.Location = FVector(0.0, 0.0, Spec.Fixture.GetHost().GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Spawned = Spec.Fixture.GetHost().SpawnPawn(Params);
	const FNetPhysBodyId Pawn = NpcRows::WaitForPawn(Spec, Spawned, Params.bIsPawn && Params.OwnerClient != INDEX_NONE) ? Spawned : FNetPhysBodyId();
	if (Pawn.IsValid() && !Spec.Fixture.TickPhysicsFrames(Setup.NumSettleSteps))
	{
		return FNetPhysBodyId();
	}
	return Pawn;
}

inline FNetPhysActionRequest MakeRequest(EStyle Style, int32 Tag, float Value = 1.0f, float Kick = 0.0f)
{
	FNetPhysActionRequest Request;
	Request.Style = Style;
	Request.Tag = Tag;
	Request.Value = Value;
	Request.Kick = Kick;
	return Request;
}

inline FNetPhysActionRequest AtFrame(FNetPhysActionRequest Request, int32 ServerFrame)
{
	Request.Timing = ENetPhysActionTiming::AtFrame;
	Request.AtServerFrame = ServerFrame;
	return Request;
}

inline FNetPhysActionRequest Replaying(FNetPhysActionRequest Request)
{
	Request.bReplays = true;
	return Request;
}

/** The server's simulation makes the action for Frame on the step before it, as game code run by that step would: after the proposals for the frame arrived. */
inline FNetPhysActionRequest ProducedBySimulation(FNetPhysActionRequest Request, int32 Frame)
{
	Request.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	Request.OnServerFrame = Frame - 1;
	Request.Timing = ENetPhysActionTiming::Immediate;
	return Request;
}

/** Declares the report of an ensure a case provokes. An ensure reports once per process, so the case may or may not see it: any number of each line is expected, none included. */
inline void ExpectEnsureReports(FAutomationTestBase& Test, std::initializer_list<const TCHAR*> OwnWordings)
{
	for (const TCHAR* OwnWording : OwnWordings)
	{
		Test.AddExpectedErrorPlain(OwnWording, EAutomationExpectedErrorFlags::Contains, -1);
	}
	Test.AddExpectedErrorPlain(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
	Test.AddExpectedErrorPlain(TEXT("=== Handled ensure: ==="), EAutomationExpectedErrorFlags::Contains, -1);
	Test.AddExpectedErrorPlain(TEXT("Stack: "), EAutomationExpectedErrorFlags::Contains, -1);
	Test.AddExpectedErrorPlain(TEXT("[Callstack]"), EAutomationExpectedErrorFlags::Contains, -1);
	Test.AddExpectedErrorPlain(TEXT("Script Stack ("), EAutomationExpectedErrorFlags::Contains, -1);
	Test.AddExpectedError(TEXT("^LogOutputDevice: $"), EAutomationExpectedErrorFlags::Contains, -1);
}

inline FString CheckId(const TCHAR* CaseId, int32 Number)
{
	return FString::Printf(TEXT("%s.%d"), CaseId, Number);
}

/** Asks one world for a resimulation from a server frame and ticks until one ran; the pass its rows carry, 0 when none ran within MaxEngineFrames. */
inline int32 ResimFrom(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 FromServerFrame, int32 MaxEngineFrames = 4)
{
	const int32 NumBefore = Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex).NumResims;
	Fixture.GetRecorder().RequestResim(WorldIndex, Pawn.Index, FromServerFrame);
	const bool bRan = Fixture.TickUntil([&Fixture, Pawn, WorldIndex, NumBefore]() { return Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex).NumResims > NumBefore; }, MaxEngineFrames);
	return bRan ? NumBefore + 1 : 0;
}

/** The recorder's row of the resimulation whose action rows carry Pass. */
inline FNetPhysResimRow GetResimOfPass(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 Pass)
{
	const int32 NumBeforePawn = Fixture.GetRecorder().NumResims(WorldIndex) - Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex).NumResims;
	return Fixture.GetRecorder().GetResim(WorldIndex, NumBeforePawn + Pass - 1);
}

/** True when the resimulation of Pass ran the steps of the server frames FromFrame to ToFrame. */
inline bool DoesPassCover(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 Pass, int32 FromFrame, int32 ToFrame)
{
	if (Pass <= 0)
	{
		return false;
	}
	const FNetPhysResimRow Resim = GetResimOfPass(Fixture, Pawn, WorldIndex, Pass);
	return Resim.StartServerFrame <= FromFrame && Resim.StartServerFrame + Resim.NumSteps > ToFrame;
}

inline FString DescribePass(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 Pass, int32 BaseFrame)
{
	if (Pass <= 0)
	{
		return TEXT("no resimulation ran");
	}
	const FNetPhysResimRow Resim = GetResimOfPass(Fixture, Pawn, WorldIndex, Pass);
	return FString::Printf(TEXT("resimulation %d ran the frames %+d to %+d"), Pass, Resim.StartServerFrame - BaseFrame, Resim.StartServerFrame + Resim.NumSteps - 1 - BaseFrame);
}

/** The largest distance in cm between what a world first believed of a body and what it believes now, over a frame range; -1 without a frame to compare. */
inline double MeasureBeliefChange(FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame)
{
	int32 NumFramesCompared = 0;
	const double Change = Fixture.GetRecorder().MeasureMaxPositionError(WorldIndex, WorldIndex, Body.Index, FromFrame, ToFrame, ENetPhysPass::First, NumFramesCompared);
	return NumFramesCompared > 0 ? Change : -1.0;
}

/** The largest distance in cm between what a world believes now of a body and the server, over a frame range; -1 without a frame to compare. */
inline double MeasureErrorToServer(FNetPhysFixture& Fixture, int32 WorldIndex, FNetPhysBodyId Body, int32 FromFrame, int32 ToFrame)
{
	int32 NumFramesCompared = 0;
	const double Error = Fixture.GetRecorder().MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, FromFrame, ToFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? Error : -1.0;
}

/** Ticks until a world's action component has been handed NumActions actions by the network. */
inline bool TickUntilReceived(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumActions, int32 MaxEngineFrames = 40)
{
	if (Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex).Received.Num() >= NumActions)
	{
		return true;
	}
	return Fixture.TickUntil([&Fixture, Pawn, WorldIndex, NumActions]() { return Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex).Received.Num() >= NumActions; }, MaxEngineFrames);
}

/** Ticks until a world is about to simulate ServerFrame. */
inline bool TickUntilUpcoming(FNetPhysFixture& Fixture, int32 WorldIndex, int32 ServerFrame, int32 MaxEngineFrames = 200)
{
	if (Fixture.GetUpcomingServerFrame(WorldIndex) >= ServerFrame)
	{
		return true;
	}
	return Fixture.TickUntil([&Fixture, WorldIndex, ServerFrame]() { return Fixture.GetUpcomingServerFrame(WorldIndex) >= ServerFrame; }, MaxEngineFrames);
}

inline bool IsPass(const FNetPhysActionRow& Row, int32 Pass)
{
	return Pass == AnyPass || Row.Pass == Pass;
}

/** Rows of one tag in one pass (0 forward, N the Nth resimulation, AnyPass all) on one server frame (AnyFrame all). */
inline int32 Count(const TArray<FNetPhysActionRow>& Rows, int32 Tag, int32 Pass = AnyPass, int32 ServerFrame = AnyFrame)
{
	int32 NumRows = 0;
	for (const FNetPhysActionRow& Row : Rows)
	{
		NumRows += (Row.Tag == Tag && IsPass(Row, Pass) && (ServerFrame == AnyFrame || Row.ServerFrame == ServerFrame)) ? 1 : 0;
	}
	return NumRows;
}

/** Rows of one pass, whatever their tag. */
inline int32 CountPass(const TArray<FNetPhysActionRow>& Rows, int32 Pass)
{
	int32 NumRows = 0;
	for (const FNetPhysActionRow& Row : Rows)
	{
		NumRows += IsPass(Row, Pass) ? 1 : 0;
	}
	return NumRows;
}

/** Rows of resimulated steps, whatever their tag. */
inline int32 CountResim(const TArray<FNetPhysActionRow>& Rows, int32 Tag = INDEX_NONE)
{
	int32 NumRows = 0;
	for (const FNetPhysActionRow& Row : Rows)
	{
		NumRows += (Row.bIsResim && (Tag == INDEX_NONE || Row.Tag == Tag)) ? 1 : 0;
	}
	return NumRows;
}

/** The first row of a tag in a pass; null without one. */
inline const FNetPhysActionRow* Find(const TArray<FNetPhysActionRow>& Rows, int32 Tag, int32 Pass = AnyPass)
{
	for (const FNetPhysActionRow& Row : Rows)
	{
		if (Row.Tag == Tag && IsPass(Row, Pass))
		{
			return &Row;
		}
	}
	return nullptr;
}

/** The last row of a tag in a pass; null without one. */
inline const FNetPhysActionRow* FindLast(const TArray<FNetPhysActionRow>& Rows, int32 Tag, int32 Pass = AnyPass)
{
	for (int32 Index = Rows.Num() - 1; Index >= 0; --Index)
	{
		if (Rows[Index].Tag == Tag && IsPass(Rows[Index], Pass))
		{
			return &Rows[Index];
		}
	}
	return nullptr;
}

/** The server frame of a row relative to BaseFrame, or -999 without a row. */
inline int32 FrameOf(const FNetPhysActionRow* Row, int32 BaseFrame)
{
	return Row ? Row->ServerFrame - BaseFrame : -999;
}

/** The rows as text, frames relative to BaseFrame: what a failed check shows. */
inline FString DescribeRows(const TArray<FNetPhysActionRow>& Rows, int32 BaseFrame, int32 MaxRows = 24)
{
	FString Text = FString::Printf(TEXT("%d rows:"), Rows.Num());
	for (int32 Index = 0; Index < Rows.Num() && Index < MaxRows; ++Index)
	{
		const FNetPhysActionRow& Row = Rows[Index];
		Text += FString::Printf(TEXT(" [tag %d frame %+d pass %d id %04x value %.2f stamp %+d style %d source %u]"), Row.Tag, Row.ServerFrame - BaseFrame, Row.Pass, static_cast<uint32>(Row.ActionId), Row.Value,
			Row.DataServerFrame == INDEX_NONE ? -999 : Row.DataServerFrame - BaseFrame, static_cast<int32>(Row.Style), Row.SourceId);
	}
	return Text;
}

/** Logs the applied and received rows of every world, frames relative to BaseFrame. */
inline void LogRows(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 BaseFrame)
{
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysPawnActionLog Log = Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex);
		UE_LOGF(LogNetPhysicsTests, Display, "ActionRows World=%d Applied %ls", WorldIndex, *DescribeRows(Log.Applied, BaseFrame));
		UE_LOGF(LogNetPhysicsTests, Display, "ActionRows World=%d Received %ls", WorldIndex, *DescribeRows(Log.Received, BaseFrame));
		UE_LOGF(LogNetPhysicsTests, Display, "ActionRows World=%d Resims=%d UpcomingFrame=%+d", WorldIndex, Fixture.GetRecorder().NumResims(WorldIndex), Fixture.GetUpcomingServerFrame(WorldIndex) - BaseFrame);
	}
}

/** Feeds the rows into the hash, frames relative to BaseFrame; received rows are fed without the frame they arrived on. */
inline void AddToHash(FNetPhysRecorderHash& Hash, const TArray<FNetPhysActionRow>& Rows, int32 BaseFrame, bool bWithFrames = true)
{
	for (const FNetPhysActionRow& Row : Rows)
	{
		Hash.Add(Row.Tag);
		Hash.Add(bWithFrames ? Row.ServerFrame - BaseFrame : 0);
		Hash.Add(bWithFrames ? Row.Pass : 0);
		Hash.Add(static_cast<int32>(Row.ActionId));
		Hash.Add(static_cast<double>(Row.Value));
		Hash.Add(Row.DataServerFrame == INDEX_NONE ? INDEX_NONE : Row.DataServerFrame - BaseFrame);
		Hash.Add(static_cast<int32>(Row.Style));
	}
}

/** Feeds the applied rows of every world and the received rows without their arrival frames into the hash. */
inline void AddLogsToHash(FNetPhysRecorderHash& Hash, FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 BaseFrame)
{
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysPawnActionLog Log = Fixture.GetHost().GetPawnActionLog(Pawn, WorldIndex);
		AddToHash(Hash, Log.Applied, BaseFrame);
		AddToHash(Hash, Log.Received, BaseFrame, /*bWithFrames*/ false);
	}
}

} // namespace UE::NetPhysics::Tests::ActRows

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
