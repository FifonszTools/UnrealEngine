// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, sources and odd uses: the source id of an object, a confirmed action in a resimulation, an action that moves another actor's body, and components nobody controls or with nothing but actions. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsMoreSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunSourceIds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLocalSource(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunConfirmedInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOtherBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNoController(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunActionOnlyReplay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 ServerTag = 1;
	static constexpr int32 OwnerTag = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsMoreSpec)

void FNetPhysFlowActionsMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ACT-N09a Source id of a level-placed object and of a replicated spawned object"), [this, Context]()
		{
			RunSourceIds(Context);
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::Body);

		Case(TEXT("ACT-N09b Source id of a local-only object"), [this, Context]()
		{
			RunLocalSource(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N10 Confirmed action in a resimulation"), [this, Context]()
		{
			RunConfirmedInResim(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N13 Action on one actor's component that moves another actor's body"), [this, Context]()
		{
			RunOtherBody(Context);
		}, ENetPhysHostCapability::Pawn | ENetPhysHostCapability::Body);

		Case(TEXT("ACT-N16 Autonomous-only styles on an actor nobody controls"), [this, Context]()
		{
			RunNoController(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N21 Replaying prediction on an action-only component with no state and no physics target"), [this, Context]()
		{
			RunActionOnlyReplay(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowActionsMoreSpec::RunSourceIds(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(300.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId OtherBody = Host.SpawnBody(BodyParams);
	if (!Check(TEXT("Setup.Spawn"), OtherBody.IsValid(), TEXT("the host spawned a second body")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickFrames(10);

	/** The id the engine derives for an object, asked on every machine. */
	uint32 LevelIds[3] = { 0, 0, 0 };
	uint32 PawnIds[3] = { 0, 0, 0 };
	uint32 BodyIds[3] = { 0, 0, 0 };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		LevelIds[WorldIndex] = Host.GetPawnActionSourceId(Pawn, WorldIndex, ENetPhysActionSource::LevelObject, FNetPhysBodyId());
		PawnIds[WorldIndex] = Host.GetPawnActionSourceId(Pawn, WorldIndex, ENetPhysActionSource::Body, Pawn);
		BodyIds[WorldIndex] = Host.GetPawnActionSourceId(Pawn, WorldIndex, ENetPhysActionSource::Body, OtherBody);
	}
	Check(TEXT("ACT-N09a.1"), LevelIds[0] != 0 && LevelIds[0] == LevelIds[1] && LevelIds[0] == LevelIds[2],
		FString::Printf(TEXT("an object the level was saved with has one id, not 0, on the server and both clients: %u, %u, %u"), LevelIds[0], LevelIds[1], LevelIds[2]));
	Check(TEXT("ACT-N09a.2"), PawnIds[0] != 0 && PawnIds[0] == PawnIds[1] && PawnIds[0] == PawnIds[2] && BodyIds[0] != 0 && BodyIds[0] == BodyIds[1] && BodyIds[0] == BodyIds[2] && BodyIds[0] != PawnIds[0],
		FString::Printf(TEXT("a replicated spawned actor has one id, not 0, on the server and both clients, and two such actors have two ids: the pawn %u, %u, %u; the body %u, %u, %u"), PawnIds[0], PawnIds[1], PawnIds[2], BodyIds[0], BodyIds[1], BodyIds[2]));

	/** Enqueued through the source object overloads, the action carries that id to every machine. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	FNetPhysActionRequest LevelRequest = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	LevelRequest.Source = ENetPhysActionSource::LevelObject;
	FNetPhysActionRequest BodyRequest = AtFrame(MakeRequest(EStyle::Authority, OwnerTag, 2.0f), Frame);
	BodyRequest.Source = ENetPhysActionSource::Body;
	BodyRequest.SourceBodyIndex = OtherBody.Index;
	Host.EnqueuePawnAction(Pawn, ServerWorld, LevelRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, BodyRequest);
	Fixture.TickPhysicsFrames(40);

	bool bRowsCarryIds = true;
	FString RowText;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, WorldIndex);
		const FNetPhysActionRow* LevelRow = Find(Log.Applied, ServerTag);
		const FNetPhysActionRow* BodyRow = Find(Log.Applied, OwnerTag);
		bRowsCarryIds &= LevelRow != nullptr && BodyRow != nullptr && LevelRow->SourceId == LevelIds[0] && BodyRow->SourceId == BodyIds[0];
		RowText += FString::Printf(TEXT(" [world %d: %u and %u]"), WorldIndex, LevelRow ? LevelRow->SourceId : 0, BodyRow ? BodyRow->SourceId : 0);
	}
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N09a.3"), bRowsCarryIds, FString::Printf(TEXT("the actions enqueued with the two objects as their source are applied on every machine with those ids:%s"), *RowText));

	RecorderHash.Add(static_cast<int32>(LevelIds[0]));
	RecorderHash.Add(bRowsCarryIds ? 1 : 0);
}

void FNetPhysFlowActionsMoreSpec::RunLocalSource(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	ExpectEnsureReports(*this, { TEXT("could not find a network stable source to base an ID from") });
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	uint32 LocalIds[3] = { 1, 1, 1 };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		LocalIds[WorldIndex] = Host.GetPawnActionSourceId(Pawn, WorldIndex, ENetPhysActionSource::LocalObject, FNetPhysBodyId());
	}
	Check(TEXT("ACT-N09b.1"), LocalIds[0] == 0 && LocalIds[1] == 0 && LocalIds[2] == 0, FString::Printf(TEXT("an actor spawned on one machine alone has no id: %u, %u, %u"), LocalIds[0], LocalIds[1], LocalIds[2]));

	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	FNetPhysActionRequest Request = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	Request.Source = ENetPhysActionSource::LocalObject;
	Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N09b.2"), Server.Applied.Num() == 1 && Server.Applied[0].SourceId == 0 && Server.Applied[0].ServerFrame == Frame && Owner.Applied.Num() == 1 && Owner.Applied[0].SourceId == 0,
		FString::Printf(TEXT("the action enqueued with that actor as its source is still enqueued, with source id 0, and applied on the server and the owner; server %s; owner %s"), *DescribeRows(Server.Applied, Frame), *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsMoreSpec::RunConfirmedInResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame));
	TickUntilUpcoming(Fixture, OwnerWorld, Frame + 4);
	const FNetPhysPawnActionLog OwnerForward = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 FirstPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bFirstCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, FirstPass, Frame - 1, Frame);
	const int32 SecondPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 1);
	const bool bSecondCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, SecondPass, Frame - 1, Frame);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N10.1"), OwnerForward.Applied.Num() == 1 && Count(OwnerForward.Applied, ServerTag, 0, Frame) == 1, FString::Printf(TEXT("the owner applied the confirmed action once on a forward step of its frame; %s"), *DescribeRows(OwnerForward.Applied, Frame)));
	Check(TEXT("ACT-N10.2"), bFirstCovers && bSecondCovers && Count(Owner.Applied, ServerTag, FirstPass, Frame) == 1 && Count(Owner.Applied, ServerTag, SecondPass, Frame) == 1 && Owner.Applied.Num() == 3,
		FString::Printf(TEXT("each of two resimulations through the frame applies it once more (%s; %s); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, FirstPass, Frame), *DescribePass(Fixture, Pawn, OwnerWorld, SecondPass, Frame), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("ACT-N10.3"), Observer.Applied.Num() == 1 && Observer.NumResims == 0, FString::Printf(TEXT("the observer, not resimulated, applied it once; %s"), *DescribeRows(Observer.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsMoreSpec::RunOtherBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BallParams;
	BallParams.Location = FVector(300.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Ball = Host.SpawnBody(BallParams);
	if (!Check(TEXT("Setup.Spawn"), Ball.IsValid(), TEXT("the host spawned the other body")) || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnActionOtherBody(Pawn, WorldIndex, Ball);
	}
	Fixture.TickPhysicsFrames(30);
	const float BallKick = 150.0f;

	/** A command on the pawn's component that moves the other body, scheduled far enough ahead for every machine to have it before the frame. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	FNetPhysActionRequest Request = AtFrame(MakeRequest(EStyle::Authority, ServerTag, 1.0f, BallKick), Frame);
	Request.bKicksOtherBody = true;
	Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
	TickUntilUpcoming(Fixture, OwnerWorld, Frame + 5);

	const int32 NumOwnerResimsBefore = Host.GetPawnActionLog(Pawn, OwnerWorld).NumResims;
	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame);
	const double BallBeliefChange = MeasureBeliefChange(Fixture, OwnerWorld, Ball, Frame + 1, Fixture.GetUpcomingServerFrame(OwnerWorld) - 1);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N13.1"), Count(Server.Applied, ServerTag, 0, Frame) == 1 && Count(Owner.Applied, ServerTag, 0, Frame) == 1 && Count(Observer.Applied, ServerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the server and both clients apply the action on the same frame, on a forward step; server %s; owner %s; observer %s"), *DescribeRows(Server.Applied, Frame), *DescribeRows(Owner.Applied, Frame), *DescribeRows(Observer.Applied, Frame)));

	FNetPhysStateRow BallBefore;
	FNetPhysStateRow BallAfter;
	FNetPhysStateRow PawnBefore;
	FNetPhysStateRow PawnAfter;
	const bool bHasRows = Fixture.GetRecorder().FindState(ServerWorld, Ball.Index, Frame - 1, ENetPhysPass::First, BallBefore) && Fixture.GetRecorder().FindState(ServerWorld, Ball.Index, Frame, ENetPhysPass::First, BallAfter)
		&& Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, Frame - 1, ENetPhysPass::First, PawnBefore) && Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, Frame, ENetPhysPass::First, PawnAfter);
	const double BallSpeedGain = BallAfter.LinearVelocity.X - BallBefore.LinearVelocity.X;
	const double PawnSpeedGain = PawnAfter.LinearVelocity.X - PawnBefore.LinearVelocity.X;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerBallError = Fixture.GetRecorder().MeasureMaxPositionError(OwnerWorld, ServerWorld, Ball.Index, Frame, Frame + 15, ENetPhysPass::First, NumOwnerFrames);
	const double ObserverBallError = Fixture.GetRecorder().MeasureMaxPositionError(ObserverWorld, ServerWorld, Ball.Index, Frame, Frame + 15, ENetPhysPass::First, NumObserverFrames);
	LogValue(TEXT("BallSpeedGain"), BallSpeedGain);
	LogValue(TEXT("PawnSpeedGain"), PawnSpeedGain);
	LogValue(TEXT("OwnerBallErrorCm"), OwnerBallError);
	LogValue(TEXT("ObserverBallErrorCm"), ObserverBallError);
	LogValue(TEXT("OwnerBallBeliefChangeCm"), BallBeliefChange);
	/** Ceiling: 1.5 times the 0.0023 cm a clean run measured, never raised. */
	const double MaxBallError = 0.0035;
	Check(TEXT("ACT-N13.2"), bHasRows && BallSpeedGain > 0.5 * BallKick && FMath::Abs(PawnSpeedGain) < 1.0 && NumOwnerFrames == 16 && NumObserverFrames == 16 && OwnerBallError <= MaxBallError && ObserverBallError <= MaxBallError,
		FString::Printf(TEXT("the action moved the other body and not the pawn (speed gained on the server: body %.2f cm/s, pawn %.2f cm/s) and both clients first believed of the body what the server did: %.6f and %.6f cm apart at most, ceiling %.6f"),
			BallSpeedGain, PawnSpeedGain, OwnerBallError, ObserverBallError, MaxBallError));
	/** Ceiling: 1.5 times the 0.0000094 cm a clean run measured, never raised. */
	const double MaxBallBeliefChange = 0.000015;
	Check(TEXT("ACT-N13.3"), bCovers && Pass == NumOwnerResimsBefore + 1 && Count(Owner.Applied, ServerTag, Pass, Frame) == 1 && BallBeliefChange >= 0.0 && BallBeliefChange <= MaxBallBeliefChange,
		FString::Printf(TEXT("a resimulation of the owner through the frame applies the action again and replays it for the other body: the owner's belief of that body after it is %.6f cm from its first, ceiling %.6f (%s); %s"),
			BallBeliefChange, MaxBallBeliefChange, *DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame), *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsMoreSpec::RunNoController(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.Params.OwnerClient = INDEX_NONE;
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ClientPredictedTag = 10;
	const int32 ClientProposedTag = 20;
	const int32 ServerPredictedTag = 30;
	const int32 ServerProposedTag = 40;

	/** Both clients enqueue the two styles meant for the autonomous side, on a pawn no machine controls; the server makes the same actions. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	for (int32 WorldIndex = OwnerWorld; WorldIndex <= ObserverWorld; ++WorldIndex)
	{
		FNetPhysActionRequest PredictedRequest = AtFrame(MakeRequest(EStyle::PredictedAutonomousOnly, ClientPredictedTag + WorldIndex), Frame);
		PredictedRequest.SourceId = 1;
		FNetPhysActionRequest ProposedRequest = AtFrame(MakeRequest(EStyle::ProposedAutonomousOnly, ClientProposedTag + WorldIndex, 2.0f), Frame);
		ProposedRequest.SourceId = 2;
		Host.EnqueuePawnAction(Pawn, WorldIndex, PredictedRequest);
		Host.EnqueuePawnAction(Pawn, WorldIndex, ProposedRequest);
	}
	FNetPhysActionRequest ServerPredicted = AtFrame(MakeRequest(EStyle::PredictedAutonomousOnly, ServerPredictedTag), Frame);
	ServerPredicted.SourceId = 1;
	FNetPhysActionRequest ServerProposed = AtFrame(MakeRequest(EStyle::ProposedAutonomousOnly, ServerProposedTag, 2.0f), Frame);
	ServerProposed.SourceId = 2;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerPredicted);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerProposed);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	const int32 NumLocalApplies = Count(Owner.Applied, ClientPredictedTag + OwnerWorld) + Count(Owner.Applied, ClientProposedTag + OwnerWorld) + Count(Observer.Applied, ClientPredictedTag + ObserverWorld) + Count(Observer.Applied, ClientProposedTag + ObserverWorld);
	/** Characterization: with no autonomous side there is no local prediction of these styles anywhere. */
	Check(TEXT("ACT-N16.1"), NumLocalApplies == 0 && Server.Received.Num() == 0, FString::Printf(TEXT("no client applies its own copy (%d applies) and none sends the server anything (%d arrivals)"), NumLocalApplies, Server.Received.Num()));
	const bool bServerCopies = Count(Server.Applied, ServerPredictedTag, 0, Frame) == 1 && Count(Server.Applied, ServerProposedTag, 0, Frame) == 1
		&& Count(Owner.Applied, ServerPredictedTag, 0, Frame) == 1 && Count(Owner.Applied, ServerProposedTag, 0, Frame) == 1 && Count(Observer.Applied, ServerPredictedTag, 0, Frame) == 1 && Count(Observer.Applied, ServerProposedTag, 0, Frame) == 1;
	Check(TEXT("ACT-N16.2"), bServerCopies && Owner.Applied.Num() == 2 && Observer.Applied.Num() == 2,
		FString::Printf(TEXT("every machine applies the server's two actions once, on their frame; server %s; owner %s; observer %s"), *DescribeRows(Server.Applied, Frame), *DescribeRows(Owner.Applied, Frame), *DescribeRows(Observer.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsMoreSpec::RunActionOnlyReplay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	/** A pawn whose component has the action handler and no data types, and whose body is not replicated as movement: no state stream and no replication target tell the client what the server has simulated. */
	FSetup Setup;
	Setup.Params.Registration = ENetPhysDriveRegistration::None;
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SetBodyReplicatesMovement(Pawn, false);
	Fixture.TickPhysicsFrames(30);
	const FNetPhysPawnStatus Status = Host.GetPawnStatus(Pawn, OwnerWorld);

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Predicted, OwnerTag)));
	const int32 NumResims = 3;
	bool bPassesCover = true;
	bool bOncePerPass = true;
	FString PassText;
	for (int32 ResimIndex = 0; ResimIndex < NumResims; ++ResimIndex)
	{
		/** Eight frames apart, well past the time a server state would have passed the frame; each resimulation starts one frame later than the one before and still before the action. */
		Fixture.TickFrames(8);
		const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3 + ResimIndex);
		bPassesCover &= DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame);
		const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, OwnerWorld);
		bOncePerPass &= Pass > 0 && Count(Log.Applied, OwnerTag, Pass, Frame) == 1;
		PassText += TEXT(" ") + DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame) + TEXT(";");
	}
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("LastResimOnOwnerFrame"), Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame);

	Check(TEXT("ACT-N21.1"), Status.bHasPhysicsThreadHalf && !Status.bHasInputHistory && !Status.bHasStateHistory && Status.bIsLocallyControlled,
		FString::Printf(TEXT("the owner's component has a physics thread half, no input history (%d) and no state history (%d), and is locally controlled (%d)"), Status.bHasInputHistory ? 1 : 0, Status.bHasStateHistory ? 1 : 0, Status.bIsLocallyControlled ? 1 : 0));
	/** Characterization: nothing retires the prediction, so it is replayed in every resimulation through its frame. */
	Check(TEXT("ACT-N21.2"), bPassesCover && bOncePerPass && Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && Owner.Applied.Num() == 1 + NumResims,
		FString::Printf(TEXT("the unconfirmed prediction is applied once forward and once more in each of %d resimulations through its frame, the last %d frames after it:%s %s"), NumResims, Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame, *PassText, *DescribeRows(Owner.Applied, Frame)));

	AddToHash(RecorderHash, Owner.Applied, Frame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
