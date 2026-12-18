// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, forward and resimulated: a predicted action of the owner that replays while the server has not confirmed it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsReplaySpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunForward(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 FramesAhead, double MaxError, ENetPhysPawnModel Model);
	void RunHeldBack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 NumResims, bool bReplayOn, const TCHAR* RewindBeforeAdvance, bool bAsksForReplay = true);
	void RunResimStartsOnFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bReplayOn);
	void RunResimBeforeRegisteringStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSharedInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerTag = 1;
	static constexpr int32 ServerTag = 2;
	static constexpr float KickSpeed = 100.0f;
	/** In cm. Ceiling: 1.5 times the 0.0000065 cm a clean run measured over a resimulation that replays the action, never raised. */
	static constexpr double MaxBeliefChange = 0.00001;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsReplaySpec)

void FNetPhysFlowActionsReplaySpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("A01 Immediate action, no resimulation"), [this, Context]()
		{
			/** Ceiling: 1.5 times the 0.0205 cm a clean run measured, never raised. */
			RunForward(Context, TEXT("A01"), 0, 0.031, ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A01p Immediate action, no resimulation, payload data model"), [this, Context]()
		{
			/** Ceiling: 1.5 times the 0.0205 cm a clean run measured on the legacy model, never raised. */
			RunForward(Context, TEXT("A01p"), 0, 0.031, ENetPhysPawnModel::Payload);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A02 Action at a frame, no resimulation"), [this, Context]()
		{
			/** Ceiling: 1.5 times the 0.00011 cm a clean run measured, never raised. */
			RunForward(Context, TEXT("A02"), 5, 0.00017, ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A10 Confirmation held back, resimulation from before the frame of the action"), [this, Context]()
		{
			RunHeldBack(Context, TEXT("A10"), 1, /*bReplayOn*/ true, nullptr);
		}, ENetPhysHostCapability::Pawn);

		/** With the replay switched off a resimulation drops the unconfirmed prediction. */
		Control(TEXT("A10"), { TEXT("A10.3"), TEXT("A10.4") }, [this, Context]()
		{
			RunHeldBack(Context, TEXT("A10"), 1, /*bReplayOn*/ false, nullptr);
		}, ENetPhysHostCapability::Pawn);

		/** The replay as the rework intends it covers every predicted action enqueued on the game thread, also of a type that does not ask for it. */
		Case(TEXT("A10n Confirmation held back, action type that does not ask for the replay"), [this, Context]()
		{
			RunHeldBack(Context, TEXT("A10n"), 1, /*bReplayOn*/ true, nullptr, /*bAsksForReplay*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A11 Confirmation held back, two resimulations in a row"), [this, Context]()
		{
			RunHeldBack(Context, TEXT("A11"), 2, /*bReplayOn*/ true, nullptr);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A12 Action registered one step before its frame, resimulation starts on its frame"), [this, Context]()
		{
			RunResimStartsOnFrame(Context, /*bReplayOn*/ true);
		}, ENetPhysHostCapability::Pawn);

		/** With the replay switched off the resimulation, which does not run the registering step, has no action to apply. */
		Control(TEXT("A12"), { TEXT("A12.3"), TEXT("A12.4") }, [this, Context]()
		{
			RunResimStartsOnFrame(Context, /*bReplayOn*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A13 Resimulation of the registering step before the action applied forward"), [this, Context]()
		{
			RunResimBeforeRegisteringStep(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A14 Two physics steps in one game frame share the input"), [this, Context]()
		{
			RunSharedInput(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A15 Rewind before the advance"), [this, Context]()
		{
			RunHeldBack(Context, TEXT("A15"), 1, /*bReplayOn*/ true, TEXT("1"));
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A15b Rewind inside the advance"), [this, Context]()
		{
			RunHeldBack(Context, TEXT("A15b"), 1, /*bReplayOn*/ true, TEXT("0"));
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowActionsReplaySpec::RunForward(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 FramesAhead, double MaxError, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.Params.Model = Model;
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);

	/** The owner's next step: an immediate enqueue lands on it. The server, which trails the owner, makes the same action for the same frame. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) + FramesAhead;
	FNetPhysActionRequest OwnerRequest = Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed));
	if (FramesAhead > 0)
	{
		OwnerRequest = AtFrame(OwnerRequest, Frame);
	}
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(*CheckId(Id, 1), Owner.Applied.Num() == 1 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the owner applies its action once, on a forward step of the frame it was made for; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(*CheckId(Id, 2), Server.Applied.Num() == 1 && CountPass(Server.Applied, 0) == 1 && Server.Applied[0].ServerFrame == Frame,
		FString::Printf(TEXT("the server applies the action once, on the same frame; %s"), *DescribeRows(Server.Applied, Frame)));

	const int32 NumOwnerResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumOwnerResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	Check(*CheckId(Id, 3), NumOwnerResims == 0, FString::Printf(TEXT("the owner predicted what the server did, so it does not resimulate: %d resimulations"), NumOwnerResims));

	int32 NumFramesCompared = 0;
	const double OwnerError = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, Frame, Frame + 20, ENetPhysPass::First, NumFramesCompared);
	LogValue(TEXT("OwnerFirstBeliefErrorCm"), OwnerError);
	/** A state row is what the step starts from once its actions are applied, so the kick shows between the row of the frame before and the row of the frame. */
	FNetPhysStateRow OwnerAfter;
	FNetPhysStateRow OwnerBefore;
	const bool bHasRows = Fixture.GetRecorder().FindState(OwnerWorld, Pawn.Index, Frame, ENetPhysPass::First, OwnerAfter) && Fixture.GetRecorder().FindState(OwnerWorld, Pawn.Index, Frame - 1, ENetPhysPass::First, OwnerBefore);
	const double SpeedGain = OwnerAfter.LinearVelocity.X - OwnerBefore.LinearVelocity.X;
	LogValue(TEXT("OwnerSpeedGain"), SpeedGain);
	int32 NumFramesBefore = 0;
	LogValue(TEXT("OwnerErrorBeforeTheActionCm"), Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Pawn.Index, Frame - 10, Frame - 1, ENetPhysPass::First, NumFramesBefore));
	Check(*CheckId(Id, 4), bHasRows && NumFramesCompared == 21 && SpeedGain > 0.5 * KickSpeed && OwnerError <= MaxError,
		FString::Printf(TEXT("the action moved the pawn on the owner (speed gained over the step %.2f cm/s of a %.0f cm/s kick) and the owner's first belief is the server's: %.6f cm apart at most over %d frames, ceiling %.6f"), SpeedGain, KickSpeed, OwnerError, NumFramesCompared, MaxError));

	Check(*CheckId(Id, 5), Server.Received.Num() == 1 && Owner.Received.Num() == 1 && Owner.Received[0].ActionId == Server.Received[0].ActionId && !Owner.Received[0].HasServerId() && Owner.Received[0].ActionId != 0,
		FString::Printf(TEXT("the server got one proposal and the owner got it back confirmed under the id it gave it; server got %s; owner got %s"), *DescribeRows(Server.Received, Frame), *DescribeRows(Owner.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Frame);
}

void FNetPhysFlowActionsReplaySpec::RunHeldBack(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 NumResims, bool bReplayOn, const TCHAR* RewindBeforeAdvance, bool bAsksForReplay)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	if (!bReplayOn)
	{
		Setup.CVars.Add({ TEXT("np2.Resim.NetworkedActions.ReplayUnconfirmedPredicted"), TEXT("0") });
	}
	if (RewindBeforeAdvance != nullptr)
	{
		Setup.CVars.Add({ TEXT("p.Resim.RewindBeforeAdvance"), RewindBeforeAdvance });
	}
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OwnerRequest = MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed);
	FNetPhysActionRequest ServerRequest = MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed);
	OwnerRequest.bReplays = bAsksForReplay;
	ServerRequest.bReplays = bAsksForReplay;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(ServerRequest, Frame));

	/** The server trails the owner, so its confirmation is still on its way when the owner is asked to resimulate from before the frame. */
	Fixture.TickFrames(3);
	bool bPassesCoverFrame = true;
	FString PassText;
	for (int32 ResimIndex = 0; ResimIndex < NumResims; ++ResimIndex)
	{
		/** A resimulation cannot start on a frame an earlier one started on or before, so each starts one frame later, still before the action. */
		const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3 + ResimIndex);
		bPassesCoverFrame &= Pass == ResimIndex + 1 && DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame);
		PassText += TEXT(" ") + DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame) + TEXT(";");
	}
	const FNetPhysPawnActionLog OwnerAfterResims = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 LastJudgedFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;
	const double BeliefChange = MeasureBeliefChange(Fixture, OwnerWorld, Pawn, Frame + 1, LastJudgedFrame);

	Fixture.TickPhysicsFrames(30);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(*CheckId(Id, 1), OwnerAfterResims.Received.Num() == 0, FString::Printf(TEXT("no confirmation had reached the owner when it resimulated: %d actions received by then"), OwnerAfterResims.Received.Num()));
	Check(*CheckId(Id, 2), bPassesCoverFrame && OwnerAfterResims.NumResims == NumResims, FString::Printf(TEXT("the owner ran %d resimulations, expected %d, each from before the frame of the action and through it:%s"), OwnerAfterResims.NumResims, NumResims, *PassText));

	bool bOncePerPass = true;
	for (int32 Pass = 1; Pass <= NumResims; ++Pass)
	{
		bOncePerPass &= Count(OwnerAfterResims.Applied, OwnerTag, Pass, Frame) == 1 && CountPass(OwnerAfterResims.Applied, Pass) == 1;
	}
	Check(*CheckId(Id, 3), bOncePerPass, FString::Printf(TEXT("every resimulation applies the unconfirmed action once, on its frame; %s"), *DescribeRows(OwnerAfterResims.Applied, Frame)));

	LogValue(TEXT("OwnerBeliefChangeCm"), BeliefChange);
	Check(*CheckId(Id, 4), BeliefChange >= 0.0 && BeliefChange <= MaxBeliefChange,
		FString::Printf(TEXT("the state keeps the action: what the owner believes after the resimulations is %.6f cm from what it first believed, over the frames %+d to %+d (ceiling %.6f; without the action it is centimetres)"), BeliefChange, 1, LastJudgedFrame - Frame, MaxBeliefChange));

	Check(*CheckId(Id, 5), Count(OwnerAfterResims.Applied, OwnerTag, 0, Frame) == 1 && CountPass(OwnerAfterResims.Applied, 0) == 1,
		FString::Printf(TEXT("the forward pass applied the action once, on its frame; %s"), *DescribeRows(OwnerAfterResims.Applied, Frame)));

	Check(*CheckId(Id, 6), Server.Received.Num() == 1, FString::Printf(TEXT("the server got one proposal: %s"), *DescribeRows(Server.Received, Frame)));

	AddToHash(RecorderHash, OwnerAfterResims.Applied, Frame);
	AddToHash(RecorderHash, Server.Received, Frame, /*bWithFrames*/ false);
	RecorderHash.Add(OwnerAfterResims.NumResims);
}

void FNetPhysFlowActionsReplaySpec::RunResimStartsOnFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bReplayOn)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	if (!bReplayOn)
	{
		Setup.CVars.Add({ TEXT("np2.Resim.NetworkedActions.ReplayUnconfirmedPredicted"), TEXT("0") });
	}
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Enqueued before the owner's next step for the frame after it: that step registers it, the step of the frame applies it. */
	const int32 RegisteringFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 Frame = RegisteringFrame + 1;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)), Frame));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Fixture.TickFrames(4);

	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame);
	const FNetPhysResimRow Resim = Pass > 0 ? GetResimOfPass(Fixture, Pawn, OwnerWorld, Pass) : FNetPhysResimRow();
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 LastJudgedFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - 1;
	const double BeliefChange = MeasureBeliefChange(Fixture, OwnerWorld, Pawn, Frame + 1, LastJudgedFrame);
	Fixture.TickPhysicsFrames(30);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A12.1"), Pass == 1 && Resim.StartServerFrame == Frame && Owner.Received.Num() == 0,
		FString::Printf(TEXT("the owner resimulated once, from the frame of the action exactly, before a confirmation reached it: %s, %d actions received"), *DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame), Owner.Received.Num()));
	Check(TEXT("A12.2"), Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && CountPass(Owner.Applied, 0) == 1, FString::Printf(TEXT("the forward pass applied the action once, on its frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A12.3"), Count(Owner.Applied, OwnerTag, 1, Frame) == 1 && CountPass(Owner.Applied, 1) == 1,
		FString::Printf(TEXT("the resimulation, which does not run the step that registered the action, applies it once on its frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	LogValue(TEXT("OwnerBeliefChangeCm"), BeliefChange);
	/** Ceiling: 1.5 times the 0.0228 cm a clean run measured, never raised; a resimulation whose first step applies the action lands further from the first belief than one that starts earlier. */
	const double MaxChangeFromFirstStep = 0.035;
	Check(TEXT("A12.4"), BeliefChange >= 0.0 && BeliefChange <= MaxChangeFromFirstStep, FString::Printf(TEXT("the state keeps the action: the owner's belief after the resimulation is %.6f cm from its first, ceiling %.6f"), BeliefChange, MaxChangeFromFirstStep));

	AddToHash(RecorderHash, Owner.Applied, Frame);
	RecorderHash.Add(Resim.StartServerFrame - Frame);
}

void FNetPhysFlowActionsReplaySpec::RunResimBeforeRegisteringStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 RegisteringFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 Frame = RegisteringFrame + 8;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)), Frame));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Fixture.TickFrames(3);

	/** The resimulation runs the step that registered the action again and ends before the frame the action is for. */
	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, RegisteringFrame - 2);
	const FNetPhysResimRow Resim = Pass > 0 ? GetResimOfPass(Fixture, Pawn, OwnerWorld, Pass) : FNetPhysResimRow();
	const int32 NumAppliedAfterResim = Host.GetPawnActionLog(Pawn, OwnerWorld).Applied.Num();
	TickUntilUpcoming(Fixture, OwnerWorld, Frame + 3);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	Fixture.TickPhysicsFrames(30);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A13.1"), Pass == 1 && Resim.StartServerFrame <= RegisteringFrame && Resim.StartServerFrame + Resim.NumSteps > RegisteringFrame && Resim.StartServerFrame + Resim.NumSteps <= Frame && NumAppliedAfterResim == 0,
		FString::Printf(TEXT("the owner resimulated once, through the step that registered the action (frame %+d) and not as far as its frame, with nothing applied yet: %s, %d applies by then"), RegisteringFrame - Frame, *DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame), NumAppliedAfterResim));
	Check(TEXT("A13.2"), Owner.Applied.Num() == 1 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1, FString::Printf(TEXT("the action is applied once, forward, on its frame: no second entry from the resimulated registering step; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A13.3"), Server.Received.Num() == 1, FString::Printf(TEXT("the server got one proposal: %s"), *DescribeRows(Server.Received, Frame)));

	AddToHash(RecorderHash, Owner.Applied, Frame);
	AddToHash(RecorderHash, Server.Received, Frame, /*bWithFrames*/ false);
}

void FNetPhysFlowActionsReplaySpec::RunSharedInput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner renders at half the physics rate: every other engine frame it ticks once and runs two steps on one game thread input. */
	Fixture.SetFrameSeconds(OwnerWorld, 2.0f * Fixture.GetStepSeconds());
	Fixture.SetTickCadence(OwnerWorld, 1, 2);
	Fixture.TickPhysicsFrames(60);
	const int32 FrameBeforeTick = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.TickFrames(2);
	const int32 StepsPerOwnerTick = Fixture.GetUpcomingServerFrame(OwnerWorld) - FrameBeforeTick;
	const int32 NumOwnerResimsBefore = Host.GetPawnActionLog(Pawn, OwnerWorld).NumResims;

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Fixture.TickFrames(4);

	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3, 6);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	Fixture.TickPhysicsFrames(30);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A14.1"), StepsPerOwnerTick == 2 && Pass == NumOwnerResimsBefore + 1 && DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame + 1) && Owner.Received.Num() == 0,
		FString::Printf(TEXT("the owner runs two steps per tick (measured %d) and resimulated through the frame of the action and the one after, before a confirmation: %s, %d actions received"), StepsPerOwnerTick, *DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame), Owner.Received.Num()));
	Check(TEXT("A14.2"), Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && CountPass(Owner.Applied, 0) == 1,
		FString::Printf(TEXT("of the two steps that share the input only the first registers the action: applied once, forward, on the first step's frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A14.3"), Count(Owner.Applied, OwnerTag, Pass, Frame) == 1 && CountPass(Owner.Applied, Pass) == 1, FString::Printf(TEXT("the resimulation applies it once, on its frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A14.4"), Server.Received.Num() == 1, FString::Printf(TEXT("the server got one proposal: %s"), *DescribeRows(Server.Received, Frame)));

	AddToHash(RecorderHash, Owner.Applied, Frame);
	AddToHash(RecorderHash, Server.Received, Frame, /*bWithFrames*/ false);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
