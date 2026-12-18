// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/Framework/PhysicsSolverBase.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, timing: the frame an action lands on by how and where it was enqueued, and what becomes of an action filed for a frame that is over or out of reach. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsTimingSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunTimings(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld, ENetPhysActionThread Thread);
	void RunPastFrameOnOwner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNoFixedStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunContactModificationDelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunContactModificationSameFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunRepeatedEnqueue(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld);
	void RunLateArrival(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunBeyondHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPastFrameOnServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 ImmediateTag = 1;
	static constexpr int32 DelayTag = 2;
	static constexpr int32 AtFrameTag = 3;
	static constexpr float DelaySeconds = 0.25f;
	static constexpr int32 AtFrameAhead = 12;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsTimingSpec)

void FNetPhysFlowActionsTimingSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ACT-N05a Immediate, delayed and at a frame, enqueued on the server from the game thread"), [this, Context]()
		{
			RunTimings(Context, TEXT("ACT-N05a"), ActRows::ServerWorld, ENetPhysActionThread::Game);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N05b Immediate, delayed and at a frame, enqueued on the owner from the game thread"), [this, Context]()
		{
			RunTimings(Context, TEXT("ACT-N05b"), ActRows::OwnerWorld, ENetPhysActionThread::Game);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N05c Immediate, delayed and at a frame, enqueued on the server from the physics thread"), [this, Context]()
		{
			RunTimings(Context, TEXT("ACT-N05c"), ActRows::ServerWorld, ENetPhysActionThread::PhysicsProcessInputs);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N05d Action at a frame already past, on the owner"), [this, Context]()
		{
			RunPastFrameOnOwner(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N05e Delayed action on a solver without a fixed step"), [this, Context]()
		{
			RunNoFixedStep(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N17a Enqueue with delay 0 from a contact modification callback"), [this, Context]()
		{
			RunContactModificationDelay(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N17b Enqueue for the running frame from a contact modification callback"), [this, Context]()
		{
			RunContactModificationSameFrame(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N18a The same scheduled action enqueued again every tick, on the server"), [this, Context]()
		{
			RunRepeatedEnqueue(Context, TEXT("ACT-N18a"), ActRows::ServerWorld);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N18b The same scheduled action enqueued again every tick, on the owner"), [this, Context]()
		{
			RunRepeatedEnqueue(Context, TEXT("ACT-N18b"), ActRows::OwnerWorld);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N18c Proposal that arrives after its frame"), [this, Context]()
		{
			RunLateArrival(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N19 Action scheduled further ahead than the action history is long"), [this, Context]()
		{
			RunBeyondHistory(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N20 Server action at a frame the server already applied"), [this, Context]()
		{
			RunPastFrameOnServer(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowActionsTimingSpec::RunTimings(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld, ENetPhysActionThread Thread)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const EStyle Style = EnqueueWorld == ServerWorld ? EStyle::Authority : EStyle::Predicted;
	const bool bOnPhysicsThread = Thread != ENetPhysActionThread::Game;

	/** Three actions of three sources, enqueued before the same step. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(EnqueueWorld);
	FNetPhysActionRequest Immediate = MakeRequest(Style, ImmediateTag);
	Immediate.SourceId = 1;
	Immediate.Thread = Thread;
	FNetPhysActionRequest Delayed = MakeRequest(Style, DelayTag);
	Delayed.SourceId = 2;
	Delayed.Thread = Thread;
	Delayed.Timing = ENetPhysActionTiming::Delay;
	Delayed.DelaySeconds = DelaySeconds;
	FNetPhysActionRequest Scheduled = AtFrame(MakeRequest(Style, AtFrameTag), Frame + AtFrameAhead);
	Scheduled.SourceId = 3;
	Scheduled.Thread = Thread;
	Host.EnqueuePawnAction(Pawn, EnqueueWorld, Immediate);
	Host.EnqueuePawnAction(Pawn, EnqueueWorld, Delayed);
	Host.EnqueuePawnAction(Pawn, EnqueueWorld, Scheduled);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, EnqueueWorld);
	LogRows(Fixture, Pawn, Frame);
	const int32 DelayFrames = FMath::CeilToInt32(DelaySeconds / Fixture.GetStepSeconds());
	/** From the game thread the next step registers and applies an immediate action; from the physics thread the step it is enqueued on has applied its actions, so the next one applies it. The delay counts from the step the enqueue was made before or on. */
	const int32 ImmediateFrame = Frame + (bOnPhysicsThread ? 1 : 0);
	const int32 DelayedFrame = Frame + DelayFrames;
	LogValue(TEXT("DelayFrames"), DelayFrames);
	LogValue(TEXT("ImmediateAppliedOnFrame"), FrameOf(Find(Log.Applied, ImmediateTag), Frame));
	LogValue(TEXT("DelayedAppliedOnFrame"), FrameOf(Find(Log.Applied, DelayTag), Frame));
	LogValue(TEXT("AtFrameAppliedOnFrame"), FrameOf(Find(Log.Applied, AtFrameTag), Frame));

	Check(*CheckId(Id, 1), Count(Log.Applied, ImmediateTag) == 1 && Count(Log.Applied, ImmediateTag, 0, ImmediateFrame) == 1,
		FString::Printf(TEXT("the immediate action is applied once, on frame %+d; %s"), ImmediateFrame - Frame, *DescribeRows(Log.Applied, Frame)));
	Check(*CheckId(Id, 2), Count(Log.Applied, DelayTag) == 1 && Count(Log.Applied, DelayTag, 0, DelayedFrame) == 1,
		FString::Printf(TEXT("the action delayed by %.2f s, %d steps, is applied once, on frame %+d; %s"), DelaySeconds, DelayFrames, DelayedFrame - Frame, *DescribeRows(Log.Applied, Frame)));
	Check(*CheckId(Id, 3), Count(Log.Applied, AtFrameTag) == 1 && Count(Log.Applied, AtFrameTag, 0, Frame + AtFrameAhead) == 1,
		FString::Printf(TEXT("the action for frame %+d is applied once, on that frame; %s"), AtFrameAhead, *DescribeRows(Log.Applied, Frame)));
	Check(*CheckId(Id, 4), Log.Applied.Num() == 3, FString::Printf(TEXT("three applies in all: %d"), Log.Applied.Num()));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunPastFrameOnOwner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 FramesBack = 3;

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) - FramesBack;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, AtFrame(MakeRequest(EStyle::Predicted, ImmediateTag), Frame));
	Fixture.TickFrames(15);
	const FNetPhysPawnActionLog OwnerBeforeResim = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame);
	const FString PassText = DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame);
	Fixture.TickPhysicsFrames(10);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);

	/** Characterization: an action filed for a frame already simulated asks for no resimulation and waits for one. */
	Check(TEXT("ACT-N05d.1"), OwnerBeforeResim.Applied.Num() == 0 && OwnerBeforeResim.NumResims == 0,
		FString::Printf(TEXT("an action for a frame %d steps back is not applied and starts no resimulation in 15 frames: %d applies, %d resimulations"), FramesBack, OwnerBeforeResim.Applied.Num(), OwnerBeforeResim.NumResims));
	Check(TEXT("ACT-N05d.2"), bCovers && Owner.Applied.Num() == 1 && Count(Owner.Applied, ImmediateTag, Pass, Frame) == 1,
		FString::Printf(TEXT("a resimulation through the frame applies it once, on that frame (%s); %s"), *PassText, *DescribeRows(Owner.Applied, Frame)));

	AddToHash(RecorderHash, Owner.Applied, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunNoFixedStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.bTickPhysicsAsync = false;
	Options.bExpectFixedStep = false;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams Params;
	Params.Actions.bEnabled = true;
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	if (!Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(30);

	/** Without a fixed step the solver runs one step per world tick, as long as the tick. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysActionRequest Immediate = MakeRequest(EStyle::Authority, ImmediateTag);
	Immediate.SourceId = 1;
	FNetPhysActionRequest Delayed = MakeRequest(EStyle::Authority, DelayTag);
	Delayed.SourceId = 2;
	Delayed.Timing = ENetPhysActionTiming::Delay;
	Delayed.DelaySeconds = DelaySeconds;
	Host.EnqueuePawnAction(Pawn, ServerWorld, Immediate);
	Host.EnqueuePawnAction(Pawn, ServerWorld, Delayed);
	Fixture.TickFrames(30);
	const int32 NumStepsTicked = Fixture.GetUpcomingServerFrame(ServerWorld) - Frame;

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	const int32 DelayTicks = FMath::CeilToInt32(DelaySeconds / Fixture.GetFrameSeconds(ServerWorld));
	LogValue(TEXT("StepsIn30Ticks"), NumStepsTicked);
	LogValue(TEXT("ImmediateAppliedOnFrame"), FrameOf(Find(Server.Applied, ImmediateTag), Frame));
	LogValue(TEXT("DelayedAppliedOnFrame"), FrameOf(Find(Server.Applied, DelayTag), Frame));

	Check(TEXT("ACT-N05e.1"), !FNetPhysFixture::UsesFixedStep(Fixture.GetServerWorld()) && NumStepsTicked == 30 && Count(Server.Applied, ImmediateTag) == 1 && Count(Server.Applied, ImmediateTag, 0, Frame) == 1,
		FString::Printf(TEXT("the server solver has no fixed step and ran %d steps in 30 ticks; the immediate action is applied once, on the next step; %s"), NumStepsTicked, *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("ACT-N05e.2"), Count(Server.Applied, DelayTag) == 1 && FrameOf(Find(Server.Applied, DelayTag), Frame) >= DelayTicks - 1 && FrameOf(Find(Server.Applied, DelayTag), Frame) <= DelayTicks,
		FString::Printf(TEXT("the action delayed by %.2f s is applied once, %d ticks of %.4f s later, give or take one; %s"), DelaySeconds, DelayTicks, Fixture.GetFrameSeconds(ServerWorld), *DescribeRows(Server.Applied, Frame)));

	AddToHash(RecorderHash, Server.Applied, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunContactModificationDelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The pawn rests on the floor, so every step has contacts to modify. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 2;
	FNetPhysActionRequest Request = MakeRequest(EStyle::Authority, ImmediateTag);
	Request.Thread = ENetPhysActionThread::PhysicsContactModification;
	Request.OnServerFrame = Frame;
	Request.Timing = ENetPhysActionTiming::Delay;
	Request.DelaySeconds = 0.0f;
	Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("AppliedOnFrameAfterEnqueue"), FrameOf(Find(Server.Applied, ImmediateTag), Frame));

	/** Characterization: a delay of 0 is an immediate enqueue, which is filed for the step after the one that already applied its actions. */
	Check(TEXT("ACT-N17a.1"), Server.Applied.Num() == 1 && Count(Server.Applied, ImmediateTag, 0, Frame + 1) == 1,
		FString::Printf(TEXT("an action enqueued with delay 0 from the contact modification of a step is applied once on the server, on the step after; %s"), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("ACT-N17a.2"), Owner.Received.Num() == 1 && Owner.Received[0].DataServerFrame == Frame + 1 && Owner.Applied.Num() == 1 && Count(Owner.Applied, ImmediateTag, 1, Frame + 1) == 1 && Owner.NumResims == 1,
		FString::Printf(TEXT("the owner gets it stamped with that frame, which the owner has simulated already, and applies it once on that frame in the one resimulation its arrival starts (%d applies, %d resimulations); got %s"), Owner.Applied.Num(), Owner.NumResims, *DescribeRows(Owner.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunContactModificationSameFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner's simulation predicts an action for the frame it is on, from the contact modification of that frame's step, and does so again whenever the step is resimulated. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 2;
	FNetPhysActionRequest Request = AtFrame(MakeRequest(EStyle::Predicted, ImmediateTag), Frame);
	Request.Thread = ENetPhysActionThread::PhysicsContactModification;
	Request.OnServerFrame = Frame;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Request);
	Fixture.TickFrames(10);
	const FNetPhysPawnActionLog OwnerBeforeResim = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 FirstPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bFirstCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, FirstPass, Frame - 1, Frame);
	const int32 SecondPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 1);
	const bool bSecondCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, SecondPass, Frame - 1, Frame);
	Fixture.TickPhysicsFrames(10);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);

	/** Characterization: the frame has applied its actions when the contact modification runs, and nothing asks for a resimulation. */
	Check(TEXT("ACT-N17b.1"), OwnerBeforeResim.Applied.Num() == 0 && OwnerBeforeResim.NumResims == 0,
		FString::Printf(TEXT("an action enqueued for the running frame from its contact modification is not applied and starts no resimulation in 10 frames: %d applies, %d resimulations"), OwnerBeforeResim.Applied.Num(), OwnerBeforeResim.NumResims));
	Check(TEXT("ACT-N17b.2"), bFirstCovers && bSecondCovers && Count(Owner.Applied, ImmediateTag, FirstPass, Frame) == 1 && CountPass(Owner.Applied, FirstPass) == 1 && Count(Owner.Applied, ImmediateTag, SecondPass, Frame) == 1 && CountPass(Owner.Applied, SecondPass) == 1,
		FString::Printf(TEXT("each of two resimulations through the frame applies it once: the one the pass before left there (%s; %s); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, FirstPass, Frame), *DescribePass(Fixture, Pawn, OwnerWorld, SecondPass, Frame), *DescribeRows(Owner.Applied, Frame)));

	AddToHash(RecorderHash, Owner.Applied, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunRepeatedEnqueue(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const EStyle Style = EnqueueWorld == ServerWorld ? EStyle::Authority : EStyle::Predicted;
	const int32 NumTicks = 5;

	/** Game code that sends its command for one frame again on every tick until the frame comes. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(EnqueueWorld) + 10;
	for (int32 Index = 0; Index < NumTicks; ++Index)
	{
		Host.EnqueuePawnAction(Pawn, EnqueueWorld, AtFrame(MakeRequest(Style, ImmediateTag), Frame));
		Fixture.TickFrames(1);
	}
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, EnqueueWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("Applies"), Log.Applied.Num());
	Check(*CheckId(Id, 1), Log.Applied.Num() == 1 && Count(Log.Applied, ImmediateTag, 0, Frame) == 1,
		FString::Printf(TEXT("the action enqueued %d times for one frame, with one source and one value, is applied once on that frame; %s"), NumTicks, *DescribeRows(Log.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunLateArrival(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 OwnerTag = 1;
	const int32 ServerTag = 2;

	/** The owner's packets are held back four times as long as before, so the proposal reaches the server after the server simulated its frame and made the action itself. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.SetLagFrames(OwnerWorld, 4 * Fixture.GetLagFrames());
	Host.EnqueuePawnAction(Pawn, OwnerWorld, MakeRequest(EStyle::Proposed, OwnerTag));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(MakeRequest(EStyle::Proposed, ServerTag), Frame));
	Fixture.TickFrames(2);
	Fixture.SetLagFrames(OwnerWorld, Fixture.GetLagFrames());
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	const int32 ArrivedOnFrame = Server.Received.Num() > 0 ? Server.Received[0].ServerFrame - Frame : -999;
	LogValue(TEXT("ProposalArrivedOnServerFrame"), ArrivedOnFrame);

	/** Characterization: the late proposal is kept and changes nothing. */
	Check(TEXT("ACT-N18c.1"), Server.Received.Num() == 1 && ArrivedOnFrame > 0, FString::Printf(TEXT("the proposal reached the server after the server simulated its frame (server frame %+d on arrival); %s"), ArrivedOnFrame, *DescribeRows(Server.Received, Frame)));
	Check(TEXT("ACT-N18c.2"), Server.Applied.Num() == 1 && Server.Applied[0].Tag == ServerTag && Server.Applied[0].HasServerId() && Server.Applied[0].ServerFrame == Frame,
		FString::Printf(TEXT("the server applied its own action once, on the frame, under a server id, and nothing more when the proposal came; %s"), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("ACT-N18c.3"), Owner.Received.Num() == 1 && Owner.Received[0].HasServerId() && Owner.Applied.Num() == 1 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the owner applied its prediction once and got the server's action under a server id; applied %s; got %s"), *DescribeRows(Owner.Applied, Frame), *DescribeRows(Owner.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTimingSpec::RunBeyondHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 HistoryFrames = FMath::Max(1, FMath::CeilToInt32((0.001f * Chaos::FPhysicsSolverBase::GetPhysicsHistoryTimeLength()) / Fixture.GetStepSeconds()));
	LogValue(TEXT("ServerActionHistoryFrames"), HistoryFrames);
	const int32 FarTag = 1;
	const int32 NearTag = 2;

	/** An action further ahead than the history is long, then one on the frame that shares its slot of the history. */
	const int32 NearFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 6;
	const int32 FarFrame = NearFrame + HistoryFrames;
	FNetPhysActionRequest FarRequest = AtFrame(MakeRequest(EStyle::Authority, FarTag), FarFrame);
	FarRequest.SourceId = 1;
	FNetPhysActionRequest NearRequest = AtFrame(MakeRequest(EStyle::Authority, NearTag), NearFrame);
	NearRequest.SourceId = 2;
	Host.EnqueuePawnAction(Pawn, ServerWorld, FarRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, NearRequest);
	Fixture.TickPhysicsFrames(HistoryFrames + 20);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, NearFrame);
	Check(TEXT("ACT-N19.1"), Count(Server.Applied, NearTag, 0, NearFrame) == 1 && Count(Server.Applied, FarTag, 0, FarFrame) == 1 && Server.Applied.Num() == 2,
		FString::Printf(TEXT("both actions run on their frames, %+d and %+d (%d frames of history apart); %s"), 0, FarFrame - NearFrame, HistoryFrames, *DescribeRows(Server.Applied, NearFrame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, NearFrame);
}

void FNetPhysFlowActionsTimingSpec::RunPastFrameOnServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 FramesBack = 3;

	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) - FramesBack;
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Authority, ImmediateTag), Frame));
	const bool bArrived = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	Fixture.TickFrames(3);
	const int32 AppliedFrame = Frame + FramesBack;
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);

	/** The server never resimulates: an action for a frame behind it goes on the next step it applies, and the clients are told that frame. They have simulated it by then, so each applies the action on it in a resimulation that its arrival starts. */
	Check(TEXT("ACT-N20.1"), Server.Applied.Num() == 1 && Count(Server.Applied, ImmediateTag, 0, AppliedFrame) == 1, FString::Printf(TEXT("the server applies its own action for a frame %d steps back once, on the next step it applies, frame %+d; %s"), FramesBack, FramesBack, *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("ACT-N20.2"), bArrived && Owner.Received.Num() == 1 && Observer.Received.Num() == 1 && Owner.Received[0].DataServerFrame == AppliedFrame && Observer.Received[0].DataServerFrame == AppliedFrame,
		FString::Printf(TEXT("both clients get it stamped with the frame the server applied it on, %+d; owner got %s; observer got %s"), FramesBack, *DescribeRows(Owner.Received, Frame), *DescribeRows(Observer.Received, Frame)));
	Check(TEXT("ACT-N20.3"), Owner.Applied.Num() == 1 && Count(Owner.Applied, ImmediateTag, 1, AppliedFrame) == 1 && Owner.NumResims == 1 && Observer.Applied.Num() == 1 && Count(Observer.Applied, ImmediateTag, 1, AppliedFrame) == 1 && Observer.NumResims == 1,
		FString::Printf(TEXT("each client applies it once on that frame, in the one resimulation its late arrival starts: the owner %d resimulations, %s; the observer %d resimulations, %s"), Owner.NumResims, *DescribeRows(Owner.Applied, Frame), Observer.NumResims, *DescribeRows(Observer.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
