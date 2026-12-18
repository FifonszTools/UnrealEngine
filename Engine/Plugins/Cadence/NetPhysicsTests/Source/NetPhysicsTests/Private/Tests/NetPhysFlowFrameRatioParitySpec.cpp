// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcFlow.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, a server whose game frame holds two physics steps: every state and target it sends is of one parity of server frames, which starts the local frames of a ratio-2 client or falls inside them. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioParitySpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The fixture with a server at 60 Hz physics and 30 game frames a second and both clients at ratio 2, one step per client frame (checks Setup.*). */
	bool SetUpTwoStepsPerServerFrame(UE::NetPhysics::Tests::FNetPhysFixtureOptions Options);
	/** One game frame of the server with one physics step in place of two, as after a short frame: from here on the server frames it sends for are of the other parity than before. As the handshake leaves them, the states of a network physics component are of server frames inside a client's local frame and the replicated movement of server frames that start one. */
	void TickOneOddServerFrame();
	/** FRT-23: the owner's custom state set wrong, with the server's states inside the owner's local frames as the handshake leaves them, or at their start after an odd server frame. RedundantStates below 0 leaves the console value. */
	void RunStatePerGameFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame, int32 RedundantStates, bool bStartResimInsideFrame);
	/** FRT-30b and c: a sleeping body moved on the owner alone, with the server's sleeping targets on or inside the owner's local frames. */
	void RunRestErrorAsleep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame);
	/** FRT-33a: a body displaced on the owner with np2.Resim.StartResimInsideFrame on and the targets inside the owner's local frames. FRT-33c judges what the owner's history holds of the frame the resimulation started inside, and that alone; FRT-33d is the same with the console variable off and the targets on the frame starts. */
	void RunResimFromInsideFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeHistoryAlone, bool bStartInsideFrame);
	/** FRT-29b and c: a body that bounces off a wall, with the server's targets on or inside the owner's local frames. */
	void RunBounce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame);
	/** Whether the newest replicated movement of a body the owner received is of a server frame that starts one of its local frames (check Id). */
	bool DoesTargetStartLocalFrame(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, bool& bOutStartsLocalFrame);
	/** FRT-28's fall on one fixture. Returns the resimulations of owner and observer over the fall and sets bOutTargetStartsLocalFrame; INDEX_NONE when the fixture could not run it. */
	int32 CountResimsOfFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame, bool bStartResimInsideFrame, bool& bOutTargetStartsLocalFrame);

	/** FRT-24b and c: the observer resimulates when it receives an input (np2.Resim.TriggerResimOnInputReceive), from the frame its component names as the latest received state; with the server's states inside its local frames or on their starts. */
	void RunResimOnInputReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bStatesOnFrameStarts);
	/** Whether the newest state a world was sent of the pawn is of a server frame that starts one of that world's local frames. */
	bool IsNewestStateOnLocalFrameStart(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex);
	/** What the owner's resimulations of one run began with. */
	struct FResimStarts
	{
		bool bRan = false;
		int32 NumResims = 0;
		int32 NumShortFirstSteps = 0;
		int32 NumWholeFirstSteps = 0;
	};
	/** FRT-34b on one fixture: the server's states inside the owner's local frames and np2.Resim.StartResimInsideFrame on; the owner's charge is set wrong, or six of its input messages in a row are lost, so that the server sends it the inputs it stepped with instead. */
	FResimStarts RunOwnerResimStarts(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bLoseInputs);
	/** FRT-35b: FRT-33a's displaced body with the adaptive coalescing grouping as much as it may. */
	void RunCoalescedInsideStart(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** ROB-09h: np2.Resim.StartResimInsideFrame flipped on the owner every five frames while a body is moved on it three times. */
	void RunStartInsideFrameFlipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-24: what the owner's component names as its latest received state while every state it is sent falls inside one of its local frames. */
	void RunDroppedStatesCounted(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-35 on one fixture: a server with three physics steps per game frame, clients at ratio 3, the owner's custom state set wrong. Returns the engine frames to its correction, INDEX_NONE when it is not corrected in 300, less when the fixture could not run it. */
	int32 MeasureCorrectionAtRatioThree(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStartResimInsideFrame, int32& OutStateFramesIntoLocalFrame);

	static constexpr float ServerStepSeconds = 1.0f / 60.0f;
	static constexpr float ServerFrameSeconds = 1.0f / 30.0f;
	static constexpr int32 Ratio = 2;
	/** Engine frames from the wrong state to its correction: 10 with the states on the frame starts and 11 with two states per message in the first clean run, times 1.5. */
	static constexpr int32 MaxFramesToCorrection = 17;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioParitySpec)

void FNetPhysFlowFrameRatioParitySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-23a One state per two server frames, on the frames that start a local frame"), [this, Context]()
		{
			RunStatePerGameFrame(Context, TEXT("FRT-23a"), /*bOddServerFrame*/ true, INDEX_NONE, /*bStartResimInsideFrame*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-23b One state per two server frames, on the frames inside a local frame"), [this, Context]()
		{
			RunStatePerGameFrame(Context, TEXT("FRT-23b"), /*bOddServerFrame*/ false, INDEX_NONE, /*bStartResimInsideFrame*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-23c Two states per two server frames, the newer inside a local frame"), [this, Context]()
		{
			RunStatePerGameFrame(Context, TEXT("FRT-23c"), /*bOddServerFrame*/ false, 1, /*bStartResimInsideFrame*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-33b One state per two server frames, inside a local frame, with the resimulation starting inside the frame"), [this, Context]()
		{
			RunStatePerGameFrame(Context, TEXT("FRT-33b"), /*bOddServerFrame*/ false, INDEX_NONE, /*bStartResimInsideFrame*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-33a A displaced body with the targets inside the local frames and the resimulation starting inside the frame"), [this, Context]()
		{
			RunResimFromInsideFrame(Context, TEXT("FRT-33a"), /*bJudgeHistoryAlone*/ false, /*bStartInsideFrame*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-33c The history of the local frame a resimulation started inside"), [this, Context]()
		{
			RunResimFromInsideFrame(Context, TEXT("FRT-33c"), /*bJudgeHistoryAlone*/ true, /*bStartInsideFrame*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-33d The history of the local frame a resimulation started at, from the start of the frame"), [this, Context]()
		{
			RunResimFromInsideFrame(Context, TEXT("FRT-33d"), /*bJudgeHistoryAlone*/ true, /*bStartInsideFrame*/ false);
		}, ENetPhysHostCapability::Body);

		/** Characterization: the component counts a state as received before its history decides to drop it. */
		Case(TEXT("FRT-24 The latest received state frame of an owner whose states all fall inside its local frames"), [this, Context]()
		{
			RunDroppedStatesCounted(Context);
		}, ENetPhysHostCapability::Pawn);

		/** Characterization: a resimulation an input starts begins at the frame the component counted a state for, which the history did not keep. */
		Case(TEXT("FRT-24b A resimulation started by an input, the server's states inside the observer's local frames"), [this, Context]()
		{
			RunResimOnInputReceive(Context, TEXT("FRT-24b"), /*bStatesOnFrameStarts*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-24c A resimulation started by an input, the server's states on the starts of the observer's local frames"), [this, Context]()
		{
			RunResimOnInputReceive(Context, TEXT("FRT-24c"), /*bStatesOnFrameStarts*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ROB-09h np2.Resim.StartResimInsideFrame flipped during play at ratio 2"), [this, Context]()
		{
			RunStartInsideFrameFlipped(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-34b An input that changed on the local frame of a state inside it keeps the resimulation at the frame start"), [this, Context]()
		{
			const FResimStarts FromState = RunOwnerResimStarts(Context, TEXT("FRT-34b"), /*bLoseInputs*/ false);
			Fixture.TearDown();
			const FResimStarts FromInput = RunOwnerResimStarts(Context, TEXT("FRT-34b"), /*bLoseInputs*/ true);
			if (!FromState.bRan || !FromInput.bRan)
			{
				return;
			}
			LogValue(TEXT("ResimsFromWrongState"), FromState.NumResims);
			LogValue(TEXT("ShortFirstStepsFromWrongState"), FromState.NumShortFirstSteps);
			LogValue(TEXT("ResimsFromChangedInput"), FromInput.NumResims);
			LogValue(TEXT("ShortFirstStepsFromChangedInput"), FromInput.NumShortFirstSteps);
			LogValue(TEXT("WholeFirstStepsFromChangedInput"), FromInput.NumWholeFirstSteps);
			Check(TEXT("FRT-34b.Script"), FromState.NumResims == 1 && FromState.NumShortFirstSteps == 1 && FromInput.NumResims >= 1,
				FString::Printf(TEXT("for its wrong charge the owner resimulated %d times (once expected), %d of them with a first step of half a local step (the case needs the one); for the inputs the server stepped with in place of its lost ones it resimulated %d times (the case needs one or more)"),
					FromState.NumResims, FromState.NumShortFirstSteps, FromInput.NumResims));
			Check(TEXT("FRT-34b.1"), FromInput.NumShortFirstSteps == 0 && FromInput.NumWholeFirstSteps == FromInput.NumResims,
				FString::Printf(TEXT("of the %d resimulations the owner started for an input the server changed, %d began with half a local step and %d with a whole one; expected a whole one in each: the input of that local frame changed, though a state from inside it was received too"),
					FromInput.NumResims, FromInput.NumShortFirstSteps, FromInput.NumWholeFirstSteps));
			RecorderHash.Add(FromState.NumResims);
			RecorderHash.Add(FromState.NumShortFirstSteps);
			RecorderHash.Add(FromInput.NumResims);
			RecorderHash.Add(FromInput.NumShortFirstSteps);
		}, ENetPhysHostCapability::Pawn);

		/** Characterization: the coalescing never groups the first step of a resimulation, so the start inside the frame stays. */
		Case(TEXT("FRT-35b A resimulation that starts inside the frame with the adaptive coalescing grouping its later steps"), [this, Context]()
		{
			RunCoalescedInsideStart(Context);
		}, ENetPhysHostCapability::Body);

		/** Characterization: the console variable is read at ratio 2 alone. */
		Case(TEXT("FRT-35 np2.Resim.StartResimInsideFrame at ratio 3"), [this, Context]()
		{
			int32 FramesIntoLocalFrameOff = 0;
			int32 FramesIntoLocalFrameOn = 0;
			const int32 FramesToCorrectionOff = MeasureCorrectionAtRatioThree(Context, /*bStartResimInsideFrame*/ false, FramesIntoLocalFrameOff);
			Fixture.TearDown();
			const int32 FramesToCorrectionOn = MeasureCorrectionAtRatioThree(Context, /*bStartResimInsideFrame*/ true, FramesIntoLocalFrameOn);
			if (FramesToCorrectionOff < INDEX_NONE || FramesToCorrectionOn < INDEX_NONE)
			{
				return;
			}
			LogValue(TEXT("StateFramesIntoLocalFrame"), FramesIntoLocalFrameOn);
			LogValue(TEXT("FramesToCorrectionOff"), FramesToCorrectionOff);
			LogValue(TEXT("FramesToCorrectionOn"), FramesToCorrectionOn);
			Check(TEXT("FRT-35.Script"), FramesIntoLocalFrameOn != 0 && FramesIntoLocalFrameOn == FramesIntoLocalFrameOff,
				FString::Printf(TEXT("the newest state the owner at ratio 3 was sent is %d server frames into a local frame with the console variable off and %d with it on; the case needs the same in both and not 0"), FramesIntoLocalFrameOff, FramesIntoLocalFrameOn));
			Check(TEXT("FRT-35.1"), FramesToCorrectionOn == FramesToCorrectionOff,
				FString::Printf(TEXT("a wrong custom state on an owner at ratio 3 is corrected %d engine frames after it was set with np2.Resim.StartResimInsideFrame on and %d with it off (-1: not within 300 frames); pinned: the same, the console variable does nothing at a ratio other than 2"), FramesToCorrectionOn, FramesToCorrectionOff));
			RecorderHash.Add(FramesToCorrectionOn);
			RecorderHash.Add(FramesToCorrectionOff);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-29b A body bounces off a wall at 2000 cm/s, one target per two server frames, on the frames that start a local frame"), [this, Context]()
		{
			RunBounce(Context, TEXT("FRT-29b"), /*bOddServerFrame*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-29c A body bounces off a wall at 2000 cm/s, one target per two server frames, on the frames inside a local frame"), [this, Context]()
		{
			RunBounce(Context, TEXT("FRT-29c"), /*bOddServerFrame*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-30b A sleeping body moved on the owner, sleeping targets on the frames that start a local frame"), [this, Context]()
		{
			RunRestErrorAsleep(Context, TEXT("FRT-30b"), /*bOddServerFrame*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-30c A sleeping body moved on the owner, sleeping targets on the frames inside a local frame"), [this, Context]()
		{
			RunRestErrorAsleep(Context, TEXT("FRT-30c"), /*bOddServerFrame*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-28 Free fall with one target per two server frames, on and inside the local frames"), [this, Context]()
		{
			bool bStartsLocalFrame = false;
			bool bStartsLocalFrameAfterOddFrame = false;
			const int32 NumResims = CountResimsOfFall(Context, TEXT("FRT-28"), /*bOddServerFrame*/ false, /*bStartResimInsideFrame*/ false, bStartsLocalFrame);
			Fixture.TearDown();
			const int32 NumResimsAfterOddFrame = CountResimsOfFall(Context, TEXT("FRT-28"), /*bOddServerFrame*/ true, /*bStartResimInsideFrame*/ false, bStartsLocalFrameAfterOddFrame);
			if (NumResims == INDEX_NONE || NumResimsAfterOddFrame == INDEX_NONE)
			{
				return;
			}
			LogValue(TEXT("ResimsWithTargetsOnFrameStarts"), bStartsLocalFrame ? NumResims : NumResimsAfterOddFrame);
			LogValue(TEXT("ResimsWithTargetsInsideFrames"), bStartsLocalFrame ? NumResimsAfterOddFrame : NumResims);
			Check(TEXT("FRT-28.Script"), bStartsLocalFrame != bStartsLocalFrameAfterOddFrame, FString::Printf(TEXT("the targets start a local frame of the owner in one run and fall inside one in the other (starts a local frame: %d without and %d with the odd server frame)"), bStartsLocalFrame ? 1 : 0, bStartsLocalFrameAfterOddFrame ? 1 : 0));
			Check(TEXT("FRT-28.1"), FMath::Abs(NumResims - NumResimsAfterOddFrame) <= 1,
				FString::Printf(TEXT("over the same fall owner and observer resimulated %d times with the targets on the server frames that start their local frames and %d times with the targets inside their local frames; expected the same, give or take one"),
					bStartsLocalFrame ? NumResims : NumResimsAfterOddFrame, bStartsLocalFrame ? NumResimsAfterOddFrame : NumResims));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-33e Free fall with the targets inside the local frames and the resimulation starting inside the frame"), [this, Context]()
		{
			bool bStartsLocalFrame = false;
			bool bStartsLocalFrameAfterOddFrame = false;
			const int32 NumResims = CountResimsOfFall(Context, TEXT("FRT-33e"), /*bOddServerFrame*/ false, /*bStartResimInsideFrame*/ false, bStartsLocalFrame);
			Fixture.TearDown();
			const int32 NumResimsInside = CountResimsOfFall(Context, TEXT("FRT-33e"), /*bOddServerFrame*/ true, /*bStartResimInsideFrame*/ true, bStartsLocalFrameAfterOddFrame);
			if (NumResims == INDEX_NONE || NumResimsInside == INDEX_NONE)
			{
				return;
			}
			Check(TEXT("FRT-33e.Script"), bStartsLocalFrame && !bStartsLocalFrameAfterOddFrame, FString::Printf(TEXT("the targets start a local frame of the owner in the first run and fall inside one in the second (starts a local frame: %d and %d)"), bStartsLocalFrame ? 1 : 0, bStartsLocalFrameAfterOddFrame ? 1 : 0));
			Check(TEXT("FRT-33e.1"), FMath::Abs(NumResims - NumResimsInside) <= 1,
				FString::Printf(TEXT("over the same fall owner and observer resimulated %d times with the targets on the starts of their local frames, and %d times with the targets inside their local frames and np2.Resim.StartResimInsideFrame on; expected the same, give or take one"), NumResims, NumResimsInside));
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowFrameRatioParitySpec::SetUpTwoStepsPerServerFrame(UE::NetPhysics::Tests::FNetPhysFixtureOptions Options)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	Options.PhysicsSettings.AsyncFixedTimeStepSize = ServerStepSeconds;
	Options.FrameSeconds = ServerFrameSeconds;
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return false;
	}
	/** A client frame is a server game frame here, so the clients hold their packets as many frames as the server does. */
	Fixture.SetLagFrames(OwnerWorld, Fixture.GetLagFrames());
	Fixture.SetLagFrames(ObserverWorld, Fixture.GetLagFrames());
	const bool bPaced = Fixture.GetFrameSeconds(OwnerWorld) == ServerFrameSeconds && Fixture.GetWorldStepSeconds(OwnerWorld) == ServerFrameSeconds;
	return Check(TEXT("Setup.Pace"), bPaced, FString::Printf(TEXT("the owner's frame is %.5f s and its step %.5f s, both expected to be the server's game frame of %.5f s"), Fixture.GetFrameSeconds(OwnerWorld), Fixture.GetWorldStepSeconds(OwnerWorld), ServerFrameSeconds));
}

void FNetPhysFlowFrameRatioParitySpec::TickOneOddServerFrame()
{
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 ServerFrameBefore = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.SetFrameSeconds(ServerWorld, ServerStepSeconds);
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(ServerWorld, ServerFrameSeconds);
	const int32 NumSteps = Fixture.GetUpcomingServerFrame(ServerWorld) - ServerFrameBefore;
	Check(TEXT("Setup.OddFrame"), NumSteps == 1, FString::Printf(TEXT("the server's short game frame held %d physics steps, expected 1"), NumSteps));
}

void FNetPhysFlowFrameRatioParitySpec::RunStatePerGameFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame, int32 RedundantStates, bool bStartResimInsideFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (RedundantStates >= 0)
	{
		Options.CVars.Add({ TEXT("np2.Resim.RedundantStates"), FString::FromInt(RedundantStates) });
	}
	if (bStartResimInsideFrame)
	{
		Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("1") });
	}
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bSetCompareFlags = true;
	Params.bCompareState = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The legacy state answers a compare with "equal" unless the drive that built the predicted state says it compares the charge. */
	Host.SetPawnStateComparesCharge(Pawn, OwnerWorld, true);
	/** Nothing drives the pawn, so the charge stays what it is set to on each machine until a state of the server replaces it. */
	const float RightCharge = 10.0f;
	const float WrongCharge = 5.0f;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnCharge(Pawn, WorldIndex, RightCharge);
	}
	Fixture.TickFrames(60);
	if (bOddServerFrame)
	{
		TickOneOddServerFrame();
	}
	Fixture.TickFrames(15);

	/** The newest state the owner was sent: on a server frame that starts one of its local frames, or inside one. */
	const int32 OffsetBefore = Fixture.GetTickOffset(OwnerWorld);
	int32 NewestStateFrame = INDEX_NONE;
	int32 NumStatesInMessage = 0;
	for (const FNetPhysChannelEntry& Entry : Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyStates))
	{
		NewestStateFrame = FMath::Max(NewestStateFrame, Entry.ServerFrame);
		++NumStatesInMessage;
	}
	const int32 NewestStateRemainder = Modulo(NewestStateFrame - OffsetBefore, Ratio);
	LogValue(TEXT("StatesPerMessage"), NumStatesInMessage);
	LogValue(TEXT("NewestStateFramesIntoLocalFrame"), NewestStateRemainder);
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), NewestStateFrame != INDEX_NONE && (NewestStateRemainder == 0) == bOddServerFrame,
		FString::Printf(TEXT("the newest of the %d states in the owner's last state message is of server frame %d, %d server frames into a local frame; the case needs it %s"), NumStatesInMessage, NewestStateFrame, NewestStateRemainder, bOddServerFrame ? TEXT("at the start of a local frame") : TEXT("inside one"))))
	{
		return;
	}

	const int32 OwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 WrongEngineFrame = Fixture.GetEngineFrame();
	Host.SetPawnCharge(Pawn, OwnerWorld, WrongCharge);
	Fixture.TickFrames(2);

	/** The owner builds a state on every step; the first it builds with the server's charge again tells when the wrong one was replaced. */
	const int32 MaxFramesWatched = 300;
	int32 FramesToCorrection = INDEX_NONE;
	bool bSawWrongState = false;
	for (int32 Index = 0; Index < MaxFramesWatched && FramesToCorrection == INDEX_NONE; ++Index)
	{
		const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
		float NewestCharge = RightCharge;
		for (int32 RowIndex = OwnerRows.Num() - 1; RowIndex >= 0; --RowIndex)
		{
			if (OwnerRows[RowIndex].Kind == ENetPhysPawnCallback::BuildState && !OwnerRows[RowIndex].bIsResim)
			{
				NewestCharge = OwnerRows[RowIndex].Value;
				break;
			}
		}
		bSawWrongState |= NewestCharge == WrongCharge;
		if (bSawWrongState && NewestCharge == RightCharge)
		{
			FramesToCorrection = Fixture.GetEngineFrame() - WrongEngineFrame;
			break;
		}
		Fixture.TickFrames(1);
	}
	Fixture.TickFrames(30);
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - OwnerResimsBefore;
	const int32 OffsetAfter = Fixture.GetTickOffset(OwnerWorld);
	LogValue(TEXT("FramesToCorrection"), FramesToCorrection);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("OwnerOffsetChange"), OffsetAfter - OffsetBefore);

	Check(*FString::Printf(TEXT("%s.1"), Id), bSawWrongState && FramesToCorrection != INDEX_NONE && FramesToCorrection <= MaxFramesToCorrection,
		FString::Printf(TEXT("the owner built a state with the wrong charge (%d) and built one with the server's charge again %d engine frames after the charge was set wrong (-1: not within %d frames); expected within %d frames; its tick offset moved by %d server frames meanwhile"),
			bSawWrongState ? 1 : 0, FramesToCorrection, MaxFramesWatched, MaxFramesToCorrection, OffsetAfter - OffsetBefore));
	Check(*FString::Printf(TEXT("%s.2"), Id), NumResims == 1, FString::Printf(TEXT("the owner resimulated %d times for the one wrong state, expected once"), NumResims));

	RecorderHash.Add(NewestStateRemainder);
	RecorderHash.Add(FramesToCorrection);
	RecorderHash.Add(NumResims);
}

int32 FNetPhysFlowFrameRatioParitySpec::CountResimsOfFall(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame, bool bStartResimInsideFrame, bool& bOutTargetStartsLocalFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (bStartResimInsideFrame)
	{
		Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("1") });
	}
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return INDEX_NONE;
	}
	IHost& Host = Fixture.GetHost();
	/** Hung far above anything until the script lets it fall. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 30000.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return INDEX_NONE;
	}
	Fixture.TickFrames(60);
	if (bOddServerFrame)
	{
		TickOneOddServerFrame();
	}
	Fixture.TickFrames(6);

	FNetPhysReceivedMovement Movement;
	const bool bHasMovement = Host.GetReceivedMovement(Body, OwnerClient, Movement);
	const int32 OffsetBefore = Fixture.GetTickOffset(OwnerWorld);
	bOutTargetStartsLocalFrame = Modulo(Movement.ServerFrame - OffsetBefore, Ratio) == 0;
	if (!Check(*FString::Printf(TEXT("%s.Movement"), Id), bHasMovement && Movement.ServerFrame > 0, TEXT("the owner received a replicated movement of the body that names its server frame")))
	{
		return INDEX_NONE;
	}

	/** Three seconds of fall, over within four seconds of the odd frame: after five the server gives a client whose clock it cannot settle a new tick offset, which puts the targets back on the starts of its local frames. */
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 20;
	FNetPhysScriptedForce Fall;
	Fall.BodyIndex = Body.Index;
	Fall.Acceleration = FVector(0.0, 0.0, -980.0);
	Fall.StartServerFrame = ScriptStartFrame;
	Recorder.AddScriptedForce(Fall);
	Fixture.TickFrames(10);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	const int32 OffsetAfter = Fixture.GetTickOffset(OwnerWorld);

	int32 NumFramesCompared = 0;
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	const double FirstBeliefErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, LastServerFrame, ENetPhysPass::First, NumFramesCompared);
	const TCHAR* Suffix = bStartResimInsideFrame ? TEXT("StartingInsideFrame") : (bOddServerFrame ? TEXT("AfterOddFrame") : TEXT(""));
	LogValue(*FString::Printf(TEXT("TargetStartsLocalFrame%s"), Suffix), bOutTargetStartsLocalFrame ? 1.0 : 0.0);
	LogValue(*FString::Printf(TEXT("Resims%s"), Suffix), NumResims);
	LogValue(*FString::Printf(TEXT("ResimsBefore%s"), Suffix), NumResimsBefore);
	LogValue(*FString::Printf(TEXT("OwnerFirstBeliefErrorCm%s"), Suffix), FirstBeliefErrorCm);
	LogValue(*FString::Printf(TEXT("OwnerOffsetChange%s"), Suffix), OffsetAfter - OffsetBefore);
	Check(*FString::Printf(TEXT("%s.Offset"), Id), OffsetAfter == OffsetBefore && NumFramesCompared > 0, FString::Printf(TEXT("the owner's tick offset moved by %d server frames during the fall (the case needs it to stay); %d frames compared"), OffsetAfter - OffsetBefore, NumFramesCompared));

	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
	return NumResims;
}

bool FNetPhysFlowFrameRatioParitySpec::DoesTargetStartLocalFrame(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body, bool& bOutStartsLocalFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysReceivedMovement Movement;
	const bool bHasMovement = Fixture.GetHost().GetReceivedMovement(Body, OwnerClient, Movement);
	bOutStartsLocalFrame = Modulo(Movement.ServerFrame - Fixture.GetTickOffset(OwnerWorld), Ratio) == 0;
	return Check(Id, bHasMovement && Movement.ServerFrame > 0, TEXT("the owner received a replicated movement of the body that names its server frame"));
}

void FNetPhysFlowFrameRatioParitySpec::RunRestErrorAsleep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpTwoStepsPerServerFrame(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(30);
	if (bOddServerFrame)
	{
		/** Before the body sleeps, so the sleeping targets the server sends are of the other parity too. */
		TickOneOddServerFrame();
	}
	const int32 OffsetAfterOddFrame = Fixture.GetTickOffset(OwnerWorld);
	const bool bAsleep = Fixture.TickUntil([this, Body]()
	{
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		return BodyProbes::FindLatestState(Fixture, FrameRatioRows::ServerWorld, Body, ServerRow) && ServerRow.bSleeping && BodyProbes::FindLatestState(Fixture, FrameRatioRows::OwnerWorld, Body, OwnerRow) && OwnerRow.bSleeping;
	}, 300);
	if (!Check(TEXT("Setup.Asleep"), bAsleep, TEXT("the body sleeps on the server and on the owner within 300 engine frames")))
	{
		return;
	}
	Fixture.TickFrames(10);
	bool bStartsLocalFrame = false;
	if (!DoesTargetStartLocalFrame(*FString::Printf(TEXT("%s.Movement"), Id), Body, bStartsLocalFrame)
		|| !Check(*FString::Printf(TEXT("%s.Script"), Id), bStartsLocalFrame != bOddServerFrame, FString::Printf(TEXT("the newest target of the sleeping body starts a local frame of the owner: %d; the case needs %d"), bStartsLocalFrame ? 1 : 0, bOddServerFrame ? 0 : 1)))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OffsetBefore = Fixture.GetTickOffset(OwnerWorld);
	LogValue(TEXT("OwnerOffsetChangeBeforeDisplace"), OffsetBefore - OffsetAfterOddFrame);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(30.0, 0.0, 0.0));
	Fixture.TickFrames(120);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	FNetPhysStateRow OwnerRow;
	const bool bOwnerAsleep = BodyProbes::FindLatestState(Fixture, OwnerWorld, Body, OwnerRow) && OwnerRow.bSleeping;
	int32 NumFramesCompared = 0;
	const double ErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesCompared);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	LogValue(TEXT("OwnerAsleep"), bOwnerAsleep ? 1.0 : 0.0);
	LogValue(TEXT("OwnerOffsetChange"), Fixture.GetTickOffset(OwnerWorld) - OffsetBefore);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumFramesCompared == 10 && ErrorCm <= RestRule::RestCm && bOwnerAsleep,
		FString::Printf(TEXT("four seconds after the sleeping body was moved 30 cm on the owner alone the owner has it %.3f cm from the server's (%d frames compared) and asleep: %d; at most %.1f cm and asleep expected"), ErrorCm, NumFramesCompared, bOwnerAsleep ? 1 : 0, RestRule::RestCm));
	Check(*FString::Printf(TEXT("%s.2"), Id), NumResims >= 1 && NumResims <= 2, FString::Printf(TEXT("the owner resimulated %d times for the one displacement; one expected, two at the most"), NumResims));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowFrameRatioParitySpec::RunResimFromInsideFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeHistoryAlone, bool bStartInsideFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (bStartInsideFrame)
	{
		Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("1") });
	}
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** Two bodies nothing acts on, drifting side by side: the one the owner will have wrong, and one whose targets come once a second, so it has none on the frame of the resimulation. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 400.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(0.0, 90.0, 0.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	FNetPhysBodyParams BystanderParams = BodyParams;
	BystanderParams.Location = FVector(0.0, 0.0, 800.0);
	BystanderParams.NetUpdateFrequency = 1.0f;
	const FNetPhysBodyId Bystander = Host.SpawnBody(BystanderParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);
	if (bStartInsideFrame)
	{
		TickOneOddServerFrame();
	}
	Fixture.TickFrames(15);
	bool bStartsLocalFrame = false;
	if (!DoesTargetStartLocalFrame(*FString::Printf(TEXT("%s.Movement"), Id), Body, bStartsLocalFrame)
		|| !Check(*FString::Printf(TEXT("%s.Script"), Id), bStartsLocalFrame != bStartInsideFrame, FString::Printf(TEXT("the newest target of the body %s a local frame of the owner"), bStartInsideFrame ? TEXT("falls inside") : TEXT("starts"))))
	{
		return;
	}
	int32 NumFramesComparedBefore = 0;
	const double ErrorBeforeCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesComparedBefore);

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumHeadsBefore = Recorder.NumResimHeads(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	const bool bResimulated = Fixture.TickUntil([this, NumResimsBefore]() { return Fixture.GetRecorder().NumResims(FrameRatioRows::OwnerWorld) > NumResimsBefore; }, 40);

	/** What the owner's history holds of the frame the resimulation started inside, asked for while the history still has that frame. */
	const int32 FirstResimStartFrame = bResimulated ? Recorder.GetResim(OwnerWorld, NumResimsBefore).StartServerFrame : 0;
	if (bResimulated)
	{
		Recorder.RequestPastState(OwnerWorld, Body.Index, FirstResimStartFrame);
		Recorder.RequestPastState(OwnerWorld, Body.Index, FirstResimStartFrame + Ratio);
	}
	Fixture.TickFrames(60);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResims"), NumResims);
	if (bJudgeHistoryAlone)
	{
		/** The history of the frame the resimulation started inside holds the body at the start of that local frame, where the server had it. */
		FNetPhysStateRow PastRow;
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow ServerNextRow;
		const bool bHasPast = bResimulated && Recorder.FindPastState(OwnerWorld, Body.Index, FirstResimStartFrame, PastRow) && Recorder.FindState(ServerWorld, Body.Index, FirstResimStartFrame, ENetPhysPass::Last, ServerRow)
			&& Recorder.FindState(ServerWorld, Body.Index, FirstResimStartFrame + 1, ENetPhysPass::Last, ServerNextRow);
		const FVector Difference = PastRow.Position - ServerRow.Position;
		const double PastErrorCm = bHasPast ? Difference.Size() : -1.0;
		LogValue(TEXT("HistoryAtFrameStartErrorCm"), PastErrorCm);
		LogValue(TEXT("HistoryAtFrameStartErrorX"), Difference.X);
		LogValue(TEXT("HistoryAtFrameStartErrorY"), Difference.Y);
		LogValue(TEXT("HistoryErrorToServerOneFrameLaterCm"), bHasPast ? FVector::Dist(PastRow.Position, ServerNextRow.Position) : -1.0);
		/** Two values that tell what the history holds in place of the frame start: the owner's error before the displacement, and how far its history of the next local frame is from this one. */
		FNetPhysStateRow PastNextRow;
		const bool bHasPastNext = bHasPast && Recorder.FindPastState(OwnerWorld, Body.Index, FirstResimStartFrame + Ratio, PastNextRow);
		LogValue(TEXT("OwnerErrorBeforeDisplacementCm"), ErrorBeforeCm);
		LogValue(TEXT("HistoryToHistoryOfNextLocalFrameCm"), bHasPastNext ? FVector::Dist(PastRow.Position, PastNextRow.Position) : -1.0);
		Check(*FString::Printf(TEXT("%s.1"), Id), bHasPast && PastErrorCm <= RestRule::RestCm, FString::Printf(TEXT("the owner's history of the local frame the resimulation started %s has the body %.4f cm from where the server had it at the start of that frame (%.4f along the displacement, %.4f along the drift; -1: no history); at most %.1f cm expected"),
			bStartInsideFrame ? TEXT("inside") : TEXT("at"), PastErrorCm, Difference.X, Difference.Y, RestRule::RestCm));
		RecorderHash.Add(NumResims);
		return;
	}
	Check(TEXT("FRT-33a.1"), NumResims == 1, FString::Printf(TEXT("the owner resimulated %d times for the one displacement, expected once"), NumResims));
	if (NumResims < 1)
	{
		return;
	}

	/** The steps of the resimulation as the recorder's callback was given them: the first is the rest of its local frame from the server frame of the target on, half a local step. */
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const int32 Pass = NumResimsBefore + 1;
	const float LocalStepSeconds = Fixture.GetWorldStepSeconds(OwnerWorld);
	FNetPhysStateRow FirstStepRow;
	FNetPhysStateRow SecondStepRow;
	const bool bHasSteps = Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame, Pass, FirstStepRow) && Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame + Ratio, Pass, SecondStepRow);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("FirstResimStepSeconds"), FirstStepRow.StepSeconds);
	LogValue(TEXT("SecondResimStepSeconds"), SecondStepRow.StepSeconds);
	Check(TEXT("FRT-33a.2"), bHasSteps && FMath::IsNearlyEqual(FirstStepRow.StepSeconds, 0.5f * LocalStepSeconds, 1.e-6f) && FMath::IsNearlyEqual(SecondStepRow.StepSeconds, LocalStepSeconds, 1.e-6f),
		FString::Printf(TEXT("the first step of the resimulation is %.5f s long and the second %.5f s; expected %.5f s, half a local step, and %.5f s"), FirstStepRow.StepSeconds, SecondStepRow.StepSeconds, 0.5f * LocalStepSeconds, LocalStepSeconds));

	int32 NumFramesCompared = 0;
	const double ErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesCompared);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("FRT-33a.3"), NumFramesCompared == 10 && ErrorCm <= RestRule::RestCm, FString::Printf(TEXT("afterwards the owner has the body at most %.4f cm from the server's on its last %d local frames; at most %.1f cm expected"), ErrorCm, NumFramesCompared, RestRule::RestCm));

	/** The body without a target on that frame: where the rewind found it at the owner's newest frame, and where the resimulation left it there. */
	double BystanderMovedCm = -1.0;
	for (int32 HeadIndex = NumHeadsBefore; HeadIndex < Recorder.NumResimHeads(OwnerWorld); ++HeadIndex)
	{
		const FNetPhysResimHeadRow Head = Recorder.GetResimHead(OwnerWorld, HeadIndex);
		if (Head.BodyIndex == Bystander.Index && Head.ResimIndex == NumResimsBefore)
		{
			BystanderMovedCm = FVector::Dist(Head.PositionBefore, Head.PositionAfter);
		}
	}
	LogValue(TEXT("BystanderMovedCm"), BystanderMovedCm);
	Check(TEXT("FRT-33a.4"), BystanderMovedCm >= 0.0 && BystanderMovedCm <= 0.01, FString::Printf(TEXT("the resimulation moved the body that had no target on its frame by %.5f cm at the owner's newest frame (-1: no row); expected nothing"), BystanderMovedCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowFrameRatioParitySpec::RunBounce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bOddServerFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpTwoStepsPerServerFrame(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A wall that does not move and a body that floats at rest before it, both with a surface that gives the whole speed back. */
	FNetPhysBodyParams WallParams;
	WallParams.Location = FVector(1000.0, 0.0, 500.0);
	WallParams.HalfExtent = FVector(50.0, 500.0, 500.0);
	WallParams.bSimulatePhysics = false;
	WallParams.bEnableGravity = false;
	WallParams.bHasMaterial = true;
	WallParams.Friction = 0.0f;
	WallParams.Restitution = 1.0f;
	Host.SpawnBody(WallParams);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(-2000.0, 0.0, 500.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.bUseCCD = true;
	BodyParams.bHasMaterial = true;
	BodyParams.Friction = 0.0f;
	BodyParams.Restitution = 1.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);
	if (bOddServerFrame)
	{
		TickOneOddServerFrame();
	}
	Fixture.TickFrames(6);
	bool bStartsLocalFrame = false;
	if (!DoesTargetStartLocalFrame(*FString::Printf(TEXT("%s.Movement"), Id), Body, bStartsLocalFrame)
		|| !Check(*FString::Printf(TEXT("%s.Script"), Id), bStartsLocalFrame != bOddServerFrame, FString::Printf(TEXT("the newest target of the body starts a local frame of the owner: %d; the case needs %d"), bStartsLocalFrame ? 1 : 0, bOddServerFrame ? 0 : 1)))
	{
		return;
	}

	/** The server sends the body at the wall; the bounce comes within three seconds of the odd frame, before the server gives the owner a new tick offset. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OffsetBefore = Fixture.GetTickOffset(OwnerWorld);
	const int32 LaunchFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const double SpeedCmPerSecond = 2000.0;
	Host.SetBodyLinearVelocity(Body, ServerWorld, FVector(SpeedCmPerSecond, 0.0, 0.0));
	Fixture.TickFrames(25);
	const int32 NumResimsBeforeBounce[] = { 0, Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	Fixture.TickFrames(65);
	const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);

	int32 BounceFrame = INDEX_NONE;
	FNetPhysStateRow BounceRow;
	for (int32 ServerFrame = LaunchFrame; ServerFrame <= LastFrame && BounceFrame == INDEX_NONE; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(ServerWorld, Body.Index, ServerFrame, ENetPhysPass::Last, Row) && Row.LinearVelocity.X < 0.0)
		{
			BounceFrame = ServerFrame;
			BounceRow = Row;
		}
	}
	const int32 OffsetChange = Fixture.GetTickOffset(OwnerWorld) - OffsetBefore;
	LogValue(TEXT("BounceAfterLaunchFrames"), BounceFrame == INDEX_NONE ? -1 : BounceFrame - LaunchFrame);
	LogValue(TEXT("SpeedAfterBounce"), BounceRow.LinearVelocity.X);
	LogValue(TEXT("OwnerOffsetChange"), OffsetChange);
	if (!Check(*FString::Printf(TEXT("%s.Script2"), Id), BounceFrame != INDEX_NONE && BounceFrame - LaunchFrame > 60 && BounceFrame - LaunchFrame < 120 && BounceRow.LinearVelocity.X < -0.9 * SpeedCmPerSecond && OffsetChange == 0,
		FString::Printf(TEXT("on the server the body flies back from server frame %+d after the launch at %.1f cm/s, and the owner's tick offset moved by %d; the case needs a bounce between 60 and 120 server frames after the launch that keeps nine tenths of the speed, and the offset to stay"), BounceFrame - LaunchFrame, BounceRow.LinearVelocity.X, OffsetChange)))
	{
		return;
	}

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const int32 NumResims = Recorder.NumResims(WorldIndex) - NumResimsBeforeBounce[WorldIndex];
		int32 NumEndFrames = 0;
		const double EndErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Body.Index, 10, NumEndFrames);
		int32 NumAfterFrames = 0;
		const double AfterBounceFirstBeliefCm = Recorder.MeasureMaxPositionError(WorldIndex, ServerWorld, Body.Index, BounceFrame, LastFrame, ENetPhysPass::First, NumAfterFrames);
		LogValue(*FString::Printf(TEXT("%sResimsFromBeforeBounce"), ClientName), NumResims);
		LogValue(*FString::Printf(TEXT("%sFirstBeliefAfterBounceCm"), ClientName), AfterBounceFirstBeliefCm);
		LogValue(*FString::Printf(TEXT("%sEndErrorCm"), ClientName), EndErrorCm);
		Check(*FString::Printf(TEXT("%s.1.%s"), Id, ClientName), NumResims <= 1, FString::Printf(TEXT("the %s resimulated %d times from before the bounce to the end of the case; at most one expected for the one bounce"), ClientName, NumResims));
		/** The 2 cm of the rest rule: once the bounce is corrected nothing acts on the body, and a step of any length predicts it. */
		Check(*FString::Printf(TEXT("%s.2.%s"), Id, ClientName), NumEndFrames == 10 && EndErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("the %s has the body %.3f cm from the server's on its last %d local frames, well after the bounce; at most %.1f cm expected"), ClientName, EndErrorCm, NumEndFrames, RestRule::RestCm));
	}

	Recorder.AddRowsToHash(RecorderHash, LaunchFrame);
}

void FNetPhysFlowFrameRatioParitySpec::RunDroppedStatesCounted(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpTwoStepsPerServerFrame(MakeFixtureOptions(Context)))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bSetCompareFlags = true;
	Params.bCompareState = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Fixture.TickFrames(75);
	const int32 Offset = Fixture.GetTickOffset(OwnerWorld);
	int32 NewestStateFrame = INDEX_NONE;
	for (const FNetPhysChannelEntry& Entry : Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyStates))
	{
		NewestStateFrame = FMath::Max(NewestStateFrame, Entry.ServerFrame);
	}
	if (!Check(TEXT("FRT-24.Script"), NewestStateFrame != INDEX_NONE && Modulo(NewestStateFrame - Offset, Ratio) != 0, FString::Printf(TEXT("the newest state the owner was sent is of server frame %d, %d server frames into a local frame; the case needs it inside one"), NewestStateFrame, Modulo(NewestStateFrame - Offset, Ratio))))
	{
		return;
	}

	const int32 EarlyFrame = Host.GetPawnFlowStatus(Pawn, OwnerWorld).LatestReceivedStateServerFrame;
	Fixture.TickFrames(30);
	const int32 LateFrame = Host.GetPawnFlowStatus(Pawn, OwnerWorld).LatestReceivedStateServerFrame;
	/** The owner's state history over the ten local frames up to the one that covers that frame: an entry flagged received would be a state the history took. */
	const int32 LateLocalFrame = Fixture.ServerToLocalFrame(OwnerWorld, LateFrame);
	int32 NumReceivedEntries = 0;
	for (int32 LocalFrame = LateLocalFrame - 9; LocalFrame <= LateLocalFrame; ++LocalFrame)
	{
		const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ true, Fixture.LocalToServerFrame(OwnerWorld, LocalFrame));
		NumReceivedEntries += (Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0) ? 1 : 0;
	}
	LogValue(TEXT("LatestReceivedStateFrameAdvance"), LateFrame - EarlyFrame);
	LogValue(TEXT("ReceivedStateEntriesInTenLocalFrames"), NumReceivedEntries);
	/** The kit reads that frame as the first server frame of the local frame the component names. */
	Check(TEXT("FRT-24.1"), LateFrame - EarlyFrame >= 50 && NumReceivedEntries == 0,
		FString::Printf(TEXT("over 30 engine frames, 60 server frames, the frame the owner's component names as its latest received state went on by %d server frames, and the state history holds %d received entries for the ten local frames up to it; pinned: it goes on with the server and the history holds none: the count runs before the history drops the state"),
			LateFrame - EarlyFrame, NumReceivedEntries));
	RecorderHash.Add(LateFrame - EarlyFrame);
	RecorderHash.Add(NumReceivedEntries);
}

int32 FNetPhysFlowFrameRatioParitySpec::MeasureCorrectionAtRatioThree(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bStartResimInsideFrame, int32& OutStateFramesIntoLocalFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	constexpr int32 SlowRatio = 3;
	constexpr int32 NotRun = INDEX_NONE - 1;
	/** A server at 90 Hz physics and 30 game frames a second sends one state per three server frames; a client at ratio 3 steps once per game frame. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), bStartResimInsideFrame ? TEXT("1") : TEXT("0") });
	Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / 90.0f;
	Options.FrameSeconds = ServerFrameSeconds;
	if (!FrameRatioRows::SetUp(*this, Options, SlowRatio, SlowRatio))
	{
		return NotRun;
	}
	Fixture.SetLagFrames(OwnerWorld, Fixture.GetLagFrames());
	Fixture.SetLagFrames(ObserverWorld, Fixture.GetLagFrames());
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bSetCompareFlags = true;
	Params.bCompareState = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return NotRun;
	}
	IHost& Host = Fixture.GetHost();
	Host.SetPawnStateComparesCharge(Pawn, OwnerWorld, true);
	const float RightCharge = 10.0f;
	const float WrongCharge = 5.0f;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnCharge(Pawn, WorldIndex, RightCharge);
	}
	Fixture.TickFrames(60);
	/** One game frame of the server with one physics step in place of three: from here on its states are of server frames inside the owner's local frames. */
	Fixture.SetFrameSeconds(ServerWorld, 1.0f / 90.0f);
	Fixture.TickFrames(1);
	Fixture.SetFrameSeconds(ServerWorld, ServerFrameSeconds);
	Fixture.TickFrames(15);
	int32 NewestStateFrame = INDEX_NONE;
	for (const FNetPhysChannelEntry& Entry : Host.GetPawnChannelEntries(Pawn, OwnerWorld, ENetPhysPawnChannel::LegacyStates))
	{
		NewestStateFrame = FMath::Max(NewestStateFrame, Entry.ServerFrame);
	}
	OutStateFramesIntoLocalFrame = Modulo(NewestStateFrame - Fixture.GetTickOffset(OwnerWorld), SlowRatio);

	const int32 WrongEngineFrame = Fixture.GetEngineFrame();
	Host.SetPawnCharge(Pawn, OwnerWorld, WrongCharge);
	Fixture.TickFrames(2);
	int32 FramesToCorrection = INDEX_NONE;
	bool bSawWrongState = false;
	for (int32 Index = 0; Index < 300 && FramesToCorrection == INDEX_NONE; ++Index)
	{
		const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
		float NewestCharge = RightCharge;
		for (int32 RowIndex = OwnerRows.Num() - 1; RowIndex >= 0; --RowIndex)
		{
			if (OwnerRows[RowIndex].Kind == ENetPhysPawnCallback::BuildState && !OwnerRows[RowIndex].bIsResim)
			{
				NewestCharge = OwnerRows[RowIndex].Value;
				break;
			}
		}
		bSawWrongState |= NewestCharge == WrongCharge;
		if (bSawWrongState && NewestCharge == RightCharge)
		{
			FramesToCorrection = Fixture.GetEngineFrame() - WrongEngineFrame;
			break;
		}
		Fixture.TickFrames(1);
	}
	return bSawWrongState ? FramesToCorrection : NotRun;
}

void FNetPhysFlowFrameRatioParitySpec::RunResimOnInputReceive(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bStatesOnFrameStarts)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.TriggerResimOnInputReceive"), TEXT("1") });
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return;
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The owner's move changes on every one of its ticks and is too weak to move the pawn: the observer gets a newer input with every update. */
	auto TickOwner = [this, &Host, Pawn](int32 NumEngineFrames)
	{
		for (int32 Index = 0; Index < NumEngineFrames; ++Index)
		{
			Host.SetPawnMoveInputInWorld(Pawn, FrameRatioRows::OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame()), 0.0));
			Fixture.TickFrames(1);
		}
	};
	TickOwner(60);
	/** A short server frame moves the server's states to the other parity of server frames. */
	if (IsNewestStateOnLocalFrameStart(Pawn, ObserverWorld) != bStatesOnFrameStarts)
	{
		TickOneOddServerFrame();
	}
	TickOwner(15);
	int32 NewestStateFrame = INDEX_NONE;
	for (const FNetPhysChannelEntry& Entry : Host.GetPawnChannelEntries(Pawn, ObserverWorld, ENetPhysPawnChannel::LegacyStates))
	{
		NewestStateFrame = FMath::Max(NewestStateFrame, Entry.ServerFrame);
	}
	const int32 StateFramesIntoLocalFrame = Modulo(NewestStateFrame - Fixture.GetTickOffset(ObserverWorld), Ratio);
	LogValue(TEXT("StateFramesIntoObserverLocalFrame"), StateFramesIntoLocalFrame);
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), NewestStateFrame != INDEX_NONE && (StateFramesIntoLocalFrame == 0) == bStatesOnFrameStarts,
		FString::Printf(TEXT("the newest state the observer was sent is of server frame %d, %d server frames into a local frame; the case needs it %s"), NewestStateFrame, StateFramesIntoLocalFrame, bStatesOnFrameStarts ? TEXT("at the start of a local frame") : TEXT("inside one"))))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(ObserverWorld);
	int32 NumResimsJudged = 0;
	int32 NumStartsWithReceivedState = 0;
	/** Read right after each resimulation, while the observer's state history still holds its first frame. */
	for (int32 Index = 0; Index < 60; ++Index)
	{
		const int32 NumResimsSoFar = Recorder.NumResims(ObserverWorld);
		TickOwner(1);
		for (int32 ResimIndex = NumResimsSoFar; ResimIndex < Recorder.NumResims(ObserverWorld); ++ResimIndex)
		{
			const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, ObserverWorld, /*bStateHistory*/ true, Recorder.GetResim(ObserverWorld, ResimIndex).StartServerFrame);
			++NumResimsJudged;
			NumStartsWithReceivedState += (Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0) ? 1 : 0;
		}
	}
	const int32 NumResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	LogValue(TEXT("ObserverResims"), NumResims);
	LogValue(TEXT("ResimStartsWithAReceivedState"), NumStartsWithReceivedState);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumResims >= 10 && NumResimsJudged == NumResims, FString::Printf(TEXT("in 60 engine frames of inputs that change on every tick the observer resimulated %d times (10 or more expected: one per update with a newer input), %d of them judged"), NumResims, NumResimsJudged));
	if (bStatesOnFrameStarts)
	{
		Check(*FString::Printf(TEXT("%s.2"), Id), NumStartsWithReceivedState == NumResimsJudged, FString::Printf(TEXT("%d of the %d resimulations start at a frame the observer's state history holds a received state for; expected every one"), NumStartsWithReceivedState, NumResimsJudged));
	}
	else
	{
		/** Pinned: the frame the component names was counted before the history dropped its state. */
		Check(*FString::Printf(TEXT("%s.2"), Id), NumStartsWithReceivedState == 0, FString::Printf(TEXT("%d of the %d resimulations start at a frame the observer's state history holds a received state for; pinned: none, every state is of a server frame inside a local frame and is dropped"), NumStartsWithReceivedState, NumResimsJudged));
	}
	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumStartsWithReceivedState);
}

void FNetPhysFlowFrameRatioParitySpec::RunStartInsideFrameFlipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpTwoStepsPerServerFrame(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body nothing acts on, drifting; its targets fall inside the owner's local frames after the odd server frame. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 400.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(0.0, 90.0, 0.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);
	TickOneOddServerFrame();
	Fixture.TickFrames(15);
	bool bStartsLocalFrame = false;
	if (!DoesTargetStartLocalFrame(TEXT("ROB-09h.Movement"), Body, bStartsLocalFrame) || !Check(TEXT("ROB-09h.Script"), !bStartsLocalFrame, TEXT("the newest target of the body falls inside a local frame of the owner")))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 OffsetBefore = Fixture.GetTickOffset(OwnerWorld);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	/** Three seconds: the console variable changes on the owner every five frames, and the body is moved 50 cm on the owner once a second, so a start inside a frame is asked for while it is on and taken up while it is off, and the other way round. */
	constexpr int32 NumDisplacements = 3;
	int32 NumFlips = 0;
	for (int32 Frame = 0; Frame < 30 * NumDisplacements; ++Frame)
	{
		if (Frame % 5 == 0)
		{
			Fixture.SetWorldCVar(OwnerWorld, TEXT("np2.Resim.StartResimInsideFrame"), (NumFlips % 2) == 0 ? TEXT("1") : TEXT("0"));
			++NumFlips;
		}
		if (Frame % 30 == 7)
		{
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
		}
		Fixture.TickFrames(1);
	}
	Fixture.SetWorldCVar(OwnerWorld, TEXT("np2.Resim.StartResimInsideFrame"), TEXT("0"));
	Fixture.TickFrames(20);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const int32 OffsetChange = Fixture.GetTickOffset(OwnerWorld) - OffsetBefore;
	int32 NumFramesCompared = 0;
	const double ErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesCompared);
	LogValue(TEXT("Flips"), NumFlips);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("OwnerOffsetChange"), OffsetChange);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ROB-09h.1"), NumResims >= NumDisplacements && NumResims <= 2 * NumDisplacements, FString::Printf(TEXT("while the console variable changed %d times the owner resimulated %d times for %d displacements; expected one or two for each"), NumFlips, NumResims, NumDisplacements));
	Check(TEXT("ROB-09h.2"), OffsetChange == 0 && NumFramesCompared == 10 && ErrorCm <= RestRule::RestCm, FString::Printf(TEXT("afterwards the owner has the body at most %.4f cm from the server's on its last %d local frames (at most %.1f cm expected) and its tick offset moved by %d (the case needs it to stay)"), ErrorCm, NumFramesCompared, RestRule::RestCm, OffsetChange));
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

FNetPhysFlowFrameRatioParitySpec::FResimStarts FNetPhysFlowFrameRatioParitySpec::RunOwnerResimStarts(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bLoseInputs)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FResimStarts Starts;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("1") });
	Options.CVars.Add({ TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), TEXT("0") });
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return Starts;
	}
	/** One trigger a run: the state is compared where the charge is set wrong, the input where messages are lost. */
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.bSetCompareFlags = true;
	Params.bCompareInput = bLoseInputs;
	Params.bCompareState = !bLoseInputs;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid())
	{
		return Starts;
	}
	IHost& Host = Fixture.GetHost();
	Host.SetPawnStateComparesCharge(Pawn, OwnerWorld, true);
	const float RightCharge = 10.0f;
	const float WrongCharge = 5.0f;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnCharge(Pawn, WorldIndex, RightCharge);
	}
	/** A move no other tick has and too weak to carry the pawn off: an input the server makes up for a lost one is another than the owner's. */
	auto TickOwner = [this, &Host, Pawn](int32 NumEngineFrames)
	{
		for (int32 Index = 0; Index < NumEngineFrames; ++Index)
		{
			Host.SetPawnMoveInputInWorld(Pawn, FrameRatioRows::OwnerWorld, FVector2D(0.5f * NpcFlow::GetDistinctMove(Fixture.GetEngineFrame()), 0.0));
			Fixture.TickFrames(1);
		}
	};
	TickOwner(60);
	/** A short server frame moves the server's states to the other parity of server frames. */
	if (IsNewestStateOnLocalFrameStart(Pawn, OwnerWorld))
	{
		TickOneOddServerFrame();
	}
	TickOwner(15);
	if (!Check(*FString::Printf(TEXT("%s.States"), Id), !IsNewestStateOnLocalFrameStart(Pawn, OwnerWorld), TEXT("the newest state the owner was sent is of a server frame inside one of its local frames")))
	{
		return Starts;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	if (bLoseInputs)
	{
		Fixture.SetDropPackets(OwnerWorld, true);
		TickOwner(6);
		Fixture.SetDropPackets(OwnerWorld, false);
	}
	else
	{
		Host.SetPawnCharge(Pawn, OwnerWorld, WrongCharge);
	}
	TickOwner(30);

	const float LocalStepSeconds = Fixture.GetWorldStepSeconds(OwnerWorld);
	Starts.NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	for (int32 ResimIndex = NumResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		FNetPhysStateRow FirstStepRow;
		if (Recorder.FindStateInPass(OwnerWorld, Pawn.Index, Recorder.GetResim(OwnerWorld, ResimIndex).StartServerFrame, ResimIndex + 1, FirstStepRow))
		{
			Starts.NumShortFirstSteps += FMath::IsNearlyEqual(FirstStepRow.StepSeconds, 0.5f * LocalStepSeconds, 1.e-6f) ? 1 : 0;
			Starts.NumWholeFirstSteps += FMath::IsNearlyEqual(FirstStepRow.StepSeconds, LocalStepSeconds, 1.e-6f) ? 1 : 0;
		}
	}
	Starts.bRan = true;
	return Starts;
}

void FNetPhysFlowFrameRatioParitySpec::RunCoalescedInsideStart(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.StartResimInsideFrame"), TEXT("1") });
	/** A budget of a ten-thousandth of a step and no accurate head: every resimulation groups as much as it may. */
	Options.CVars.Add({ TEXT("p.Resim.EnableAdaptiveCoalescing"), TEXT("1") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingBudgetMultiplier"), TEXT("0.0001") });
	Options.CVars.Add({ TEXT("p.Resim.CoalescingAccurateHeadFrames"), TEXT("0") });
	Options.CVars.Add({ TEXT("p.Resim.MaxCoalesceMultiplier"), TEXT("3") });
	if (!SetUpTwoStepsPerServerFrame(Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** A body nothing acts on, drifting: a longer step leaves it where shorter ones would. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 400.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(0.0, 90.0, 0.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(60);
	TickOneOddServerFrame();
	Fixture.TickFrames(15);
	bool bStartsLocalFrame = false;
	if (!DoesTargetStartLocalFrame(TEXT("FRT-35b.Movement"), Body, bStartsLocalFrame)
		|| !Check(TEXT("FRT-35b.Targets"), !bStartsLocalFrame, TEXT("the newest target of the body falls inside a local frame of the owner")))
	{
		return;
	}

	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResims"), NumResims);
	if (!Check(TEXT("FRT-35b.Script"), NumResims == 1, FString::Printf(TEXT("the owner resimulated %d times for the one displacement, expected once"), NumResims)))
	{
		return;
	}

	/** The steps of the resimulation in frame order: a grouped step has its row on the last server frame it stands for. */
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const float LocalStepSeconds = Fixture.GetWorldStepSeconds(OwnerWorld);
	float FirstStepSeconds = 0.0f;
	float LongestStepSeconds = 0.0f;
	int32 NumStepRows = 0;
	for (int32 ServerFrame = Resim.StartServerFrame; ServerFrame < Resim.StartServerFrame + 64; ++ServerFrame)
	{
		FNetPhysStateRow StepRow;
		if (Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame, NumResimsBefore + 1, StepRow))
		{
			FirstStepSeconds = NumStepRows == 0 ? StepRow.StepSeconds : FirstStepSeconds;
			LongestStepSeconds = FMath::Max(LongestStepSeconds, StepRow.StepSeconds);
			++NumStepRows;
		}
	}
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("ResimStepRows"), NumStepRows);
	LogValue(TEXT("FirstResimStepSeconds"), FirstStepSeconds);
	LogValue(TEXT("LongestResimStepSeconds"), LongestStepSeconds);
	Check(TEXT("FRT-35b.Grouped"), LongestStepSeconds > 1.5f * LocalStepSeconds,
		FString::Printf(TEXT("the longest of the %d steps of the resimulation is %.5f s, a local step is %.5f s; the case needs a step that stands for two local frames or more"), NumStepRows, LongestStepSeconds, LocalStepSeconds));
	Check(TEXT("FRT-35b.1"), NumStepRows > 0 && FMath::IsNearlyEqual(FirstStepSeconds, 0.5f * LocalStepSeconds, 1.e-6f),
		FString::Printf(TEXT("the first step of the resimulation is %.5f s long; pinned: %.5f s, half a local step: the coalescing leaves the first step of a resimulation alone, so the start inside the frame stays"), FirstStepSeconds, 0.5f * LocalStepSeconds));

	int32 NumFramesCompared = 0;
	const double ErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumFramesCompared);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("FRT-35b.2"), NumFramesCompared == 10 && ErrorCm <= RestRule::RestCm, FString::Printf(TEXT("afterwards the owner has the body at most %.4f cm from the server's on its last %d local frames; at most %.1f cm expected"), ErrorCm, NumFramesCompared, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}


bool FNetPhysFlowFrameRatioParitySpec::IsNewestStateOnLocalFrameStart(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex)
{
	using namespace UE::NetPhysics::Tests;

	int32 NewestStateFrame = INDEX_NONE;
	for (const FNetPhysChannelEntry& Entry : Fixture.GetHost().GetPawnChannelEntries(Pawn, WorldIndex, ENetPhysPawnChannel::LegacyStates))
	{
		NewestStateFrame = FMath::Max(NewestStateFrame, Entry.ServerFrame);
	}
	return FrameRatioRows::Modulo(NewestStateFrame - Fixture.GetTickOffset(WorldIndex), Ratio) == 0;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
