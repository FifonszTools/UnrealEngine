// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, retirement: what ends the replay of an unconfirmed prediction, several actions of one source, and the replay by role and switch. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsRetireSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunConfirmed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunServerLate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNeverProduced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunServerFirst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunPredictedStyle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ServerFrameOffset);
	void RunRejected(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunTwoInOneTick(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunConsecutiveFrames(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunFirstConfirmed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunProxy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunAuthorityOnClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunControlLost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReplayOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunManyActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerTag = 1;
	static constexpr int32 ServerTag = 2;
	static constexpr int32 SecondOwnerTag = 3;
	static constexpr int32 SecondServerTag = 4;
	static constexpr float KickSpeed = 100.0f;
	/** In cm. Ceiling: 1.5 times the 0.134 cm a clean run measured between the owner and the server after a resimulation from a server state, never raised. */
	static constexpr double MaxSettledError = 0.2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsRetireSpec)

void FNetPhysFlowActionsRetireSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("A20 Proposal confirmed on the predicted frame"), [this, Context]()
		{
			RunConfirmed(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A21 Server applies the action four frames late"), [this, Context]()
		{
			RunServerLate(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A22 Server never produces the action"), [this, Context]()
		{
			RunNeverProduced(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A23 Server produced its own action before the proposal arrived"), [this, Context]()
		{
			RunServerFirst(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A24 Predicted style, no proposal, confirmed on the same frame"), [this, Context]()
		{
			RunPredictedStyle(Context, TEXT("A24"), 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A24b Predicted style, no proposal, confirmed one frame later"), [this, Context]()
		{
			RunPredictedStyle(Context, TEXT("A24b"), 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A25 Server's value differs beyond the tolerance"), [this, Context]()
		{
			RunRejected(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A30 Two actions of one source in one tick"), [this, Context]()
		{
			RunTwoInOneTick(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A31 Actions on consecutive frames, each registered one step ahead"), [this, Context]()
		{
			RunConsecutiveFrames(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A32 First of two actions confirmed, second not"), [this, Context]()
		{
			RunFirstConfirmed(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A40 Prediction on a simulated proxy, server frame outside the window"), [this, Context]()
		{
			RunProxy(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A41.ByBehaviour The server never replays"), [this, Context]()
		{
			RunServer(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A42 Authority style enqueued on a client"), [this, Context]()
		{
			RunAuthorityOnClient(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A43 Control lost between registration and resimulation"), [this, Context]()
		{
			RunControlLost(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A50 Replay switched off"), [this, Context]()
		{
			RunReplayOff(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("A60.ByBehaviour Many actions, no resimulations"), [this, Context]()
		{
			RunManyActions(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowActionsRetireSpec::RunConfirmed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	LogValue(TEXT("OwnerRewindCapacity"), FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld)));

	/** The server makes the action with a value inside the tolerance of the owner's, so it takes the owner's proposal. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.2f, KickSpeed)), Frame));

	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	LogValue(TEXT("ConfirmationArrivedOnOwnerFrame"), Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame);
	/** A few frames more, so the server's state for the frames after the action has arrived as well: a prediction would be retired by it. */
	Fixture.TickFrames(4);
	const int32 FirstPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const FString FirstPassText = DescribePass(Fixture, Pawn, OwnerWorld, FirstPass, Frame);
	const bool bFirstCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, FirstPass, Frame - 1, Frame);
	/** A resimulation cannot start on a frame an earlier one started on or before. */
	const int32 SecondPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 1);
	const bool bSecondCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, SecondPass, Frame - 1, Frame);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;

	Check(TEXT("A20.1"), Server.Received.Num() == 1 && ProposalId != 0 && !Server.Received[0].HasServerId() && Server.Received[0].Tag == OwnerTag,
		FString::Printf(TEXT("the server got one proposal, under an id of the client's; %s"), *DescribeRows(Server.Received, Frame)));
	Check(TEXT("A20.2"), Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == Frame && Server.Applied[0].Tag == OwnerTag && Server.Applied[0].ActionId == ProposalId,
		FString::Printf(TEXT("the server applied the owner's payload once, on the predicted frame, under the proposal's id; %s"), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("A20.3"), bConfirmed && Owner.Received.Num() == 1 && Owner.Received[0].ActionId == ProposalId && Owner.Received[0].DataServerFrame == Frame,
		FString::Printf(TEXT("the owner got the confirmation under its own id, stamped with the predicted frame; %s"), *DescribeRows(Owner.Received, Frame)));
	Check(TEXT("A20.4"), bFirstCovers && bSecondCovers, FString::Printf(TEXT("after the confirmation the owner was resimulated twice through the frame of the action: %s; %s"), *FirstPassText, *DescribePass(Fixture, Pawn, OwnerWorld, SecondPass, Frame)));
	Check(TEXT("A20.5"), CountPass(Owner.Applied, FirstPass) == 1 && Count(Owner.Applied, OwnerTag, FirstPass, Frame) == 1 && CountPass(Owner.Applied, SecondPass) == 1 && Count(Owner.Applied, OwnerTag, SecondPass, Frame) == 1,
		FString::Printf(TEXT("each of the two resimulations applies one action on the frame, the confirmed copy, and not the prediction beside it; %s"), *DescribeRows(Owner.Applied, Frame)));
	const double SettledError = MeasureErrorToServer(Fixture, OwnerWorld, Pawn, Frame + 1, Frame + 20);
	LogValue(TEXT("OwnerSettledErrorCm"), SettledError);
	Check(TEXT("A20.6"), SettledError >= 0.0 && SettledError <= MaxSettledError, FString::Printf(TEXT("the owner's belief after the resimulations is the server's: %.6f cm apart at most, ceiling %.6f"), SettledError, MaxSettledError));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunServerLate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 LateFrames = 4;

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame + LateFrames));
	Fixture.TickFrames(3);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame);
	const FString EarlyText = DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame);

	/** The kick is too small for the server's state to start a resimulation of its own, so once the server's action and its state for the frames around it have arrived the owner is asked for one through both frames. */
	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	Fixture.TickFrames(4);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame + LateFrames);
	const FString LateText = DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A21.1"), bEarlyCovers && Count(Owner.Applied, OwnerTag, EarlyPass, Frame) == 1 && CountPass(Owner.Applied, EarlyPass) == 1,
		FString::Printf(TEXT("before the server's state passed the frame a resimulation replays the prediction once: %s; %s"), *EarlyText, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A21.2"), Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == Frame + LateFrames && Server.Applied[0].Tag == ServerTag && Server.Applied[0].HasServerId(),
		FString::Printf(TEXT("the server applied its own action once, %d frames after the predicted frame, under a server id (the proposal is outside the frame window); %s"), LateFrames, *DescribeRows(Server.Applied, Frame)));

	Check(TEXT("A21.3"), bConfirmed && bLateCovers && LatePass > EarlyPass && Count(Owner.Applied, OwnerTag, LatePass) == 0,
		FString::Printf(TEXT("once the server's state passed the frame without the action a resimulation through it does not replay the prediction (%s); %s"), *LateText, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A21.4"), Count(Owner.Applied, ServerTag, LatePass, Frame + LateFrames) == 1 && CountPass(Owner.Applied, LatePass) == 1,
		FString::Printf(TEXT("that resimulation applies the confirmed copy alone, on the server's frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	const double SettledError = MeasureErrorToServer(Fixture, OwnerWorld, Pawn, Frame + LateFrames + 12, Frame + LateFrames + 30);
	LogValue(TEXT("OwnerSettledErrorCm"), SettledError);
	LogValue(TEXT("OwnerResims"), Owner.NumResims);
	Check(TEXT("A21.5"), SettledError >= 0.0 && SettledError <= MaxSettledError, FString::Printf(TEXT("the owner ends where the server is: %.6f cm apart at most over the frames %+d to %+d, ceiling %.6f"), SettledError, LateFrames + 12, LateFrames + 30, MaxSettledError));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunNeverProduced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Fixture.TickFrames(3);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame);
	const FString EarlyText = DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame);

	/** The server's state for the frames after the action arrives without it: the owner is corrected, and the prediction is retired. */
	Fixture.TickFrames(14);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame);
	const FString LateText = DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A22.1"), bEarlyCovers && Count(Owner.Applied, OwnerTag, EarlyPass, Frame) == 1,
		FString::Printf(TEXT("before the server's state passed the frame a resimulation replays the prediction once: %s; %s"), *EarlyText, *DescribeRows(Owner.Applied, Frame)));
	int32 NumLateApplies = 0;
	for (const FNetPhysActionRow& Row : Owner.Applied)
	{
		NumLateApplies += Row.Pass > EarlyPass ? 1 : 0;
	}
	Check(TEXT("A22.2"), bLateCovers && LatePass > EarlyPass && NumLateApplies == 0,
		FString::Printf(TEXT("once the server's state passed the frame the replay stops: a resimulation through the frame applies nothing (%s): %d applies after the first resimulation; %s"), *LateText, NumLateApplies, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A22.3"), Server.Applied.Num() == 0 && Server.Received.Num() == 1, FString::Printf(TEXT("the server got the proposal and applied nothing: %d applies; got %s"), Server.Applied.Num(), *DescribeRows(Server.Received, Frame)));
	const double SettledError = MeasureErrorToServer(Fixture, OwnerWorld, Pawn, Frame + 20, Frame + 40);
	LogValue(TEXT("OwnerSettledErrorCm"), SettledError);
	LogValue(TEXT("OwnerResims"), Owner.NumResims);
	Check(TEXT("A22.4"), SettledError >= 0.0 && SettledError <= MaxSettledError, FString::Printf(TEXT("the owner ends where the server is: %.6f cm apart at most over the frames +20 to +40, ceiling %.6f"), SettledError, MaxSettledError));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunServerFirst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The server registers its own action for the frame at once, long before the owner's proposal can arrive: it gets a server id. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Fixture.TickFrames(1);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame);
	const int32 NumReceivedAtEarlyPass = Host.GetPawnActionLog(Pawn, OwnerWorld).Received.Num();
	const FString EarlyText = DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame);

	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	LogValue(TEXT("ConfirmationArrivedOnOwnerFrame"), Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame);
	Fixture.TickFrames(1);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame);
	const FString LateText = DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame);
	const int32 LatePassFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame;
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("LatePassOnOwnerFrame"), LatePassFrame);

	Check(TEXT("A23.1"), bEarlyCovers && NumReceivedAtEarlyPass == 0 && Count(Owner.Applied, OwnerTag, EarlyPass, Frame) == 1 && CountPass(Owner.Applied, EarlyPass) == 1,
		FString::Printf(TEXT("before the confirmation arrived a resimulation replays the prediction once: %s, %d actions received by then; %s"), *EarlyText, NumReceivedAtEarlyPass, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A23.2"), bConfirmed && Owner.Received.Num() == 1 && Owner.Received[0].HasServerId() && Owner.Received[0].Tag == ServerTag && Owner.Received[0].DataServerFrame == Frame,
		FString::Printf(TEXT("the owner got the server's own action for the frame, under a server id; %s"), *DescribeRows(Owner.Received, Frame)));
	Check(TEXT("A23.3"), bLateCovers && Count(Owner.Applied, OwnerTag, LatePass) == 0 && Count(Owner.Applied, ServerTag, LatePass, Frame) == 1 && CountPass(Owner.Applied, LatePass) == 1,
		FString::Printf(TEXT("after that confirmation a resimulation applies the confirmed copy alone: the replay of the prediction stopped (%s); %s"), *LateText, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A23.4"), Server.Applied.Num() == 1 && Server.Applied[0].Tag == ServerTag && Server.Applied[0].ServerFrame == Frame && Server.Received.Num() == 1,
		FString::Printf(TEXT("the server applied its own action once and the proposal that came later changed nothing; applied %s; got %s"), *DescribeRows(Server.Applied, Frame), *DescribeRows(Server.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunPredictedStyle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 ServerFrameOffset)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** A predicted style sends no proposal, so the prediction has no id a confirmation could name: it is retired by a confirmed action of its source within the frame window. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 ServerFrame = Frame + ServerFrameOffset;
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(Replaying(MakeRequest(EStyle::Predicted, ServerTag, 1.0f, KickSpeed)), ServerFrame));
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Predicted, OwnerTag, 1.0f, KickSpeed)));
	Fixture.TickFrames(1);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame);
	const int32 NumReceivedAtEarlyPass = Host.GetPawnActionLog(Pawn, OwnerWorld).Received.Num();
	const FString EarlyText = DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame);

	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	Fixture.TickFrames(1);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, ServerFrame);
	const FString LateText = DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(*CheckId(Id, 1), Server.Received.Num() == 0 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1, FString::Printf(TEXT("the owner predicts the action on its frame and sends the server nothing: server got %d; %s"), Server.Received.Num(), *DescribeRows(Owner.Applied, Frame)));
	Check(*CheckId(Id, 2), bEarlyCovers && NumReceivedAtEarlyPass == 0 && Count(Owner.Applied, OwnerTag, EarlyPass, Frame) == 1 && CountPass(Owner.Applied, EarlyPass) == 1,
		FString::Printf(TEXT("before the confirmation arrived a resimulation replays the prediction once: %s, %d actions received by then; %s"), *EarlyText, NumReceivedAtEarlyPass, *DescribeRows(Owner.Applied, Frame)));
	Check(*CheckId(Id, 3), bConfirmed && bLateCovers && Count(Owner.Applied, OwnerTag, LatePass) == 0 && Count(Owner.Applied, ServerTag, LatePass, ServerFrame) == 1 && CountPass(Owner.Applied, LatePass) == 1,
		FString::Printf(TEXT("after the server's action of the same source, %d frames from the prediction, arrived a resimulation applies the confirmed copy alone, on the server's frame (%s); %s"), ServerFrameOffset, *LateText, *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunRejected(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float ServerValue = 5.0f;

	/** The values differ, the kicks do not: the server's state alone starts no resimulation, so what a resimulation applies is the action's doing. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, ServerValue, KickSpeed)), Frame));
	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	Fixture.TickFrames(1);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame);
	const FString LateText = DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;

	Check(TEXT("A25.1"), Server.Received.Num() == 1 && ProposalId != 0 && !Server.Received[0].HasServerId(), FString::Printf(TEXT("the server got one proposal, under an id of the client's; %s"), *DescribeRows(Server.Received, Frame)));
	Check(TEXT("A25.2"), Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == Frame && Server.Applied[0].Tag == ServerTag && Server.Applied[0].Value == ServerValue && Server.Applied[0].ActionId == ProposalId,
		FString::Printf(TEXT("the server applied its own value once, on the frame, under the proposal's id; %s"), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("A25.3"), Owner.Received.Num() == 1 && Owner.Received[0].ActionId == ProposalId && Owner.Received[0].Value == ServerValue,
		FString::Printf(TEXT("the owner got the server's value back under its own id; %s"), *DescribeRows(Owner.Received, Frame)));

	const FNetPhysActionRow* ResimRow = Find(Owner.Applied, ServerTag, LatePass);
	Check(TEXT("A25.4"), bConfirmed && bLateCovers && ResimRow != nullptr && ResimRow->ServerFrame == Frame && ResimRow->Value == ServerValue && ResimRow->ActionId == ProposalId && CountPass(Owner.Applied, LatePass) == 1,
		FString::Printf(TEXT("a resimulation of the owner through the frame, after the confirmation, applies one action on it: the server's value under the client's id, and not the prediction (%s); %s"), *LateText, *DescribeRows(Owner.Applied, Frame)));
	LogValue(TEXT("OwnerResims"), Owner.NumResims);

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunTwoInOneTick(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float HalfKick = 0.5f * KickSpeed;

	/** Two equal actions of one type and source, made in the same tick for the same frame. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, HalfKick)));
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, SecondOwnerTag, 1.0f, HalfKick)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, HalfKick)), Frame));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, SecondServerTag, 1.0f, HalfKick)), Frame));
	Fixture.TickFrames(3);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame);
	const int32 NumReceivedAtEarlyPass = Host.GetPawnActionLog(Pawn, OwnerWorld).Received.Num();

	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, 2);
	Fixture.TickFrames(4);
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A30.1"), CountPass(Owner.Applied, 0) == 2 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && Count(Owner.Applied, SecondOwnerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the forward pass applies both actions once, on the frame; %s"), *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A30.2"), bEarlyCovers && NumReceivedAtEarlyPass == 0 && CountPass(Owner.Applied, EarlyPass) == 2 && Count(Owner.Applied, OwnerTag, EarlyPass, Frame) == 1 && Count(Owner.Applied, SecondOwnerTag, EarlyPass, Frame) == 1,
		FString::Printf(TEXT("a resimulation before the confirmations applies both once (%s, %d actions received by then); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame), NumReceivedAtEarlyPass, *DescribeRows(Owner.Applied, Frame)));
	const bool bTwoProposals = Server.Received.Num() == 2 && Server.Received[0].ActionId != Server.Received[1].ActionId && Server.Received[0].ActionId != 0 && Server.Received[1].ActionId != 0;
	const bool bServerAppliedBoth = Server.Applied.Num() == 2 && Server.Applied[0].ServerFrame == Frame && Server.Applied[1].ServerFrame == Frame && !Server.Applied[0].HasServerId() && !Server.Applied[1].HasServerId() && Server.Applied[0].ActionId != Server.Applied[1].ActionId;
	Check(TEXT("A30.3"), bTwoProposals && bServerAppliedBoth, FString::Printf(TEXT("the server got two proposals and applied two actions on the frame, one under each proposal's id; got %s; applied %s"), *DescribeRows(Server.Received, Frame), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("A30.4"), bConfirmed && bLateCovers && CountPass(Owner.Applied, LatePass) == 2 && Count(Owner.Applied, OwnerTag, LatePass, Frame) == 1 && Count(Owner.Applied, SecondOwnerTag, LatePass, Frame) == 1,
		FString::Printf(TEXT("a resimulation after both confirmations applies two actions on the frame, one of each (%s); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame), *DescribeRows(Owner.Applied, Frame)));
	const double SettledError = MeasureErrorToServer(Fixture, OwnerWorld, Pawn, Frame + 1, Frame + 20);
	LogValue(TEXT("OwnerSettledErrorCm"), SettledError);
	Check(TEXT("A30.5"), SettledError >= 0.0 && SettledError <= MaxSettledError, FString::Printf(TEXT("the owner's belief after the resimulations is the server's: %.6f cm apart at most, ceiling %.6f"), SettledError, MaxSettledError));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunConsecutiveFrames(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumActions = 5;
	const int32 FirstOwnerTag = 10;
	const int32 FirstServerTag = 20;
	const float SmallKick = 0.3f * KickSpeed;

	/** A command sent every tick for the frame after the next step: each step registers the action of the frame after it. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 1;
	bool bOneStepPerTick = true;
	for (int32 Index = 0; Index < NumActions; ++Index)
	{
		const int32 ActionFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 1;
		bOneStepPerTick &= ActionFrame == Frame + Index;
		Host.EnqueuePawnAction(Pawn, OwnerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, FirstOwnerTag + Index, 1.0f, SmallKick)), ActionFrame));
		Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, FirstServerTag + Index, 1.0f, SmallKick)), ActionFrame));
		Fixture.TickFrames(1);
	}
	Fixture.TickFrames(2);
	const int32 EarlyPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bEarlyCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, EarlyPass, Frame - 1, Frame + NumActions - 1);
	const int32 NumReceivedAtEarlyPass = Host.GetPawnActionLog(Pawn, OwnerWorld).Received.Num();

	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, OwnerWorld, NumActions);
	Fixture.TickFrames(4);
	/** A resimulation cannot start on a frame an earlier one started on or before. */
	const int32 LatePass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 1);
	const bool bLateCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, LatePass, Frame - 1, Frame + NumActions - 1);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	bool bForwardOnce = CountPass(Owner.Applied, 0) == NumActions;
	bool bEarlyOnce = CountPass(Owner.Applied, EarlyPass) == NumActions;
	bool bLateOnce = CountPass(Owner.Applied, LatePass) == NumActions;
	bool bServerOnce = Server.Applied.Num() == NumActions && Server.Received.Num() == NumActions;
	for (int32 Index = 0; Index < NumActions; ++Index)
	{
		bForwardOnce &= Count(Owner.Applied, FirstOwnerTag + Index, 0, Frame + Index) == 1;
		bEarlyOnce &= Count(Owner.Applied, FirstOwnerTag + Index, EarlyPass, Frame + Index) == 1;
		bLateOnce &= Count(Owner.Applied, FirstOwnerTag + Index, LatePass, Frame + Index) == 1;
		bServerOnce &= Count(Server.Applied, FirstOwnerTag + Index, 0, Frame + Index) == 1;
	}
	Check(TEXT("A31.1"), bOneStepPerTick && bForwardOnce, FString::Printf(TEXT("the forward pass applies each of the %d actions once, on its own frame; %s"), NumActions, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A31.2"), bEarlyCovers && NumReceivedAtEarlyPass == 0 && bEarlyOnce,
		FString::Printf(TEXT("a resimulation before the confirmations applies each once, on its own frame (%s, %d actions received by then); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, EarlyPass, Frame), NumReceivedAtEarlyPass, *DescribeRows(Owner.Applied, Frame)));
	Check(TEXT("A31.3"), bServerOnce, FString::Printf(TEXT("the server got %d proposals and applied each owner's payload once, on its frame; got %s; applied %s"), NumActions, *DescribeRows(Server.Received, Frame), *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("A31.4"), bConfirmed && bLateCovers && bLateOnce,
		FString::Printf(TEXT("a resimulation after the confirmations applies each once, on its own frame (%s); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, LatePass, Frame), *DescribeRows(Owner.Applied, Frame)));
	const double SettledError = MeasureErrorToServer(Fixture, OwnerWorld, Pawn, Frame + NumActions, Frame + NumActions + 15);
	LogValue(TEXT("OwnerSettledErrorCm"), SettledError);
	Check(TEXT("A31.5"), SettledError >= 0.0 && SettledError <= MaxSettledError, FString::Printf(TEXT("the owner's belief after the resimulations is the server's: %.6f cm apart at most, ceiling %.6f"), SettledError, MaxSettledError));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunFirstConfirmed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float HalfKick = 0.5f * KickSpeed;

	/** Two actions of one source on neighbouring frames; the server makes the first only. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, HalfKick)));
	Host.EnqueuePawnAction(Pawn, OwnerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, SecondOwnerTag, 1.0f, HalfKick)), Frame + 1));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, HalfKick)), Frame));

	/** The request is made two steps before the step that takes in the first action's confirmation, so the resimulation runs on that step: after the confirmation and before the server's state passed the second action's frame. */
	const int32 FramesUntilConfirmation = 9;
	TickUntilUpcoming(Fixture, OwnerWorld, Frame + FramesUntilConfirmation - 1);
	ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);

	/** The step that took the confirmation in is the one the owner was about to run when it arrived; the resimulation that ran before that step went forward is the one judged. */
	const int32 ConfirmedOnFrame = Owner.Received.Num() > 0 ? Owner.Received[0].ServerFrame : INDEX_NONE;
	int32 JudgedPass = 0;
	FString PassText;
	for (int32 Pass = 1; Pass <= Owner.NumResims; ++Pass)
	{
		const FNetPhysResimRow Resim = GetResimOfPass(Fixture, Pawn, OwnerWorld, Pass);
		const int32 HeadFrame = Resim.StartServerFrame + Resim.NumSteps;
		PassText += FString::Printf(TEXT(" [%d: frames %+d to %+d: first %d, second %d]"), Pass, Resim.StartServerFrame - Frame, HeadFrame - 1 - Frame, Count(Owner.Applied, OwnerTag, Pass), Count(Owner.Applied, SecondOwnerTag, Pass));
		JudgedPass = (JudgedPass == 0 && ConfirmedOnFrame != INDEX_NONE && HeadFrame == ConfirmedOnFrame) ? Pass : JudgedPass;
	}
	LogValue(TEXT("ConfirmationArrivedOnOwnerFrame"), ConfirmedOnFrame - Frame);
	LogValue(TEXT("JudgedPass"), JudgedPass);

	Check(TEXT("A32.1"), Owner.Received.Num() == 1 && Server.Received.Num() == 2 && Owner.Received[0].ActionId == Server.Received[0].ActionId && Owner.Received[0].DataServerFrame == Frame,
		FString::Printf(TEXT("the server got both proposals and confirmed the first; owner got %s; server got %s"), *DescribeRows(Owner.Received, Frame), *DescribeRows(Server.Received, Frame)));
	Check(TEXT("A32.2"), JudgedPass > 0 && DoesPassCover(Fixture, Pawn, OwnerWorld, JudgedPass, Frame - 1, Frame + 1),
		FString::Printf(TEXT("a resimulation through both frames ran on the step that took the confirmation in (owner frame %+d); passes:%s"), ConfirmedOnFrame - Frame, *PassText));
	Check(TEXT("A32.3"), JudgedPass > 0 && Count(Owner.Applied, OwnerTag, JudgedPass, Frame) == 1 && Count(Owner.Applied, SecondOwnerTag, JudgedPass, Frame + 1) == 1 && CountPass(Owner.Applied, JudgedPass) == 2,
		FString::Printf(TEXT("that resimulation applies the first action once (its confirmed copy) and still replays the unconfirmed second on its frame; passes:%s"), *PassText));

	AddToHash(RecorderHash, Owner.Received, Frame, /*bWithFrames*/ false);
	AddToHash(RecorderHash, Server.Received, Frame, /*bWithFrames*/ false);
	RecorderHash.Add(JudgedPass);
	RecorderHash.Add(FStringView(PassText));
}

void FNetPhysFlowActionsRetireSpec::RunProxy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 ServerFrameOffset = 4;

	/** The observer predicts the action on its own frame; the server makes it four frames later, outside the frame window, and its confirmation is on the way at once. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ObserverWorld);
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame + ServerFrameOffset));
	Host.EnqueuePawnAction(Pawn, ObserverWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	const bool bConfirmed = TickUntilReceived(Fixture, Pawn, ObserverWorld, 1);
	LogValue(TEXT("ConfirmationArrivedOnObserverFrame"), Fixture.GetUpcomingServerFrame(ObserverWorld) - Frame);
	Fixture.TickFrames(1);
	const int32 Pass = ResimFrom(Fixture, Pawn, ObserverWorld, Frame - 2);
	const bool bCovers = DoesPassCover(Fixture, Pawn, ObserverWorld, Pass, Frame - 1, Frame + ServerFrameOffset);
	const FString PassText = DescribePass(Fixture, Pawn, ObserverWorld, Pass, Frame);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A40.1"), bConfirmed && bCovers && Count(Observer.Applied, OwnerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the observer predicted the action on its frame and, with the server's confirmation in hand, was resimulated through both frames: %s; %s"), *PassText, *DescribeRows(Observer.Applied, Frame)));
	bool bNoPassAppliesBoth = true;
	for (int32 OnePass = 1; OnePass <= Observer.NumResims; ++OnePass)
	{
		bNoPassAppliesBoth &= !(Count(Observer.Applied, OwnerTag, OnePass) > 0 && Count(Observer.Applied, ServerTag, OnePass) > 0);
	}
	Check(TEXT("A40.2"), bNoPassAppliesBoth, FString::Printf(TEXT("no resimulation applies both the confirmed copy and the prediction of the same action; %s"), *DescribeRows(Observer.Applied, Frame)));

	AddToHash(RecorderHash, Observer.Applied, Frame);
	AddToHash(RecorderHash, Observer.Received, Frame, /*bWithFrames*/ false);
}

void FNetPhysFlowActionsRetireSpec::RunServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Replaying actions of both predicted kinds, made on the server. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysActionRequest PredictedRequest = Replaying(MakeRequest(EStyle::Predicted, OwnerTag, 1.0f, KickSpeed));
	FNetPhysActionRequest ProposedRequest = Replaying(MakeRequest(EStyle::Proposed, ServerTag, 3.0f, KickSpeed));
	ProposedRequest.SourceId = 2;
	Host.EnqueuePawnAction(Pawn, ServerWorld, PredictedRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProposedRequest);
	Fixture.TickPhysicsFrames(60);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);

	Check(TEXT("A41.1"), Server.Applied.Num() == 2 && Count(Server.Applied, OwnerTag, 0, Frame) == 1 && Count(Server.Applied, ServerTag, 0, Frame) == 1 && Server.NumResims == 0 && Fixture.GetRecorder().NumResims(ServerWorld) == 0,
		FString::Printf(TEXT("the server applies each action once, on a forward step, and never resimulates (%d resimulations); %s"), Server.NumResims, *DescribeRows(Server.Applied, Frame)));
	LogValue(TEXT("OwnerResims"), Owner.NumResims);

	AddToHash(RecorderHash, Server.Applied, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunAuthorityOnClient(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld);

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, MakeRequest(EStyle::Authority, OwnerTag, 1.0f, KickSpeed));
	Host.EnqueuePawnAction(Pawn, ObserverWorld, MakeRequest(EStyle::Authority, SecondOwnerTag, 1.0f, KickSpeed));
	FNetPhysActionRequest PhysicsThreadRequest = MakeRequest(EStyle::Authority, ServerTag, 1.0f, KickSpeed);
	PhysicsThreadRequest.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, PhysicsThreadRequest);
	Fixture.TickPhysicsFrames(40);

	int32 NumApplied = 0;
	int32 NumReceived = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, WorldIndex);
		NumApplied += Log.Applied.Num();
		NumReceived += Log.Received.Num();
	}
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("A42.1"), NumApplied == 0 && NumReceived == 0 && NumResims == 0,
		FString::Printf(TEXT("an Authority action enqueued on a client, from either thread, is dropped: %d applies on any machine, %d actions sent to any machine, %d resimulations on the clients"), NumApplied, NumReceived, NumResims));

	RecorderHash.Add(NumApplied);
	RecorderHash.Add(NumReceived);
}

void FNetPhysFlowActionsRetireSpec::RunControlLost(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	TickUntilReceived(Fixture, Pawn, ServerWorld, 1);
	Host.PossessPawn(Pawn, INDEX_NONE);
	const bool bLostControl = Fixture.TickUntil([this, Pawn]() { return !Fixture.GetHost().GetPawnStatus(Pawn, UE::NetPhysics::Tests::ActRows::OwnerWorld).bIsLocallyControlled; }, 40);
	Fixture.TickFrames(2);
	const int32 LostOnFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) - Frame;
	const int32 NumProposalsBefore = Host.GetPawnActionLog(Pawn, ServerWorld).Received.Num();
	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bCovers = DoesPassCover(Fixture, Pawn, OwnerWorld, Pass, Frame - 1, Frame);
	const FString PassText = DescribePass(Fixture, Pawn, OwnerWorld, Pass, Frame);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("ControlLostOnOwnerFrame"), LostOnFrame);
	LogValue(TEXT("PredictionAppliesInThePass"), Count(Owner.Applied, OwnerTag, Pass));

	Check(TEXT("A43.1"), bLostControl && bCovers && NumProposalsBefore == 1,
		FString::Printf(TEXT("the owner registered the action and sent its proposal (%d at the server), lost control of the pawn (seen on its frame %+d) and was then resimulated through the frame of the action: %s"), NumProposalsBefore, LostOnFrame, *PassText));
	Check(TEXT("A43.2"), Server.Received.Num() == 1, FString::Printf(TEXT("the resimulation made no new proposal: the server got %s"), *DescribeRows(Server.Received, Frame)));

	AddToHash(RecorderHash, Server.Received, Frame, /*bWithFrames*/ false);
	AddToHash(RecorderHash, Owner.Applied, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunReplayOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.CVars.Add({ TEXT("np2.Resim.NetworkedActions.ReplayUnconfirmedPredicted"), TEXT("0") });
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Proposed, OwnerTag, 1.0f, KickSpeed)));
	Host.EnqueuePawnAction(Pawn, ServerWorld, ProducedBySimulation(Replaying(MakeRequest(EStyle::Proposed, ServerTag, 1.0f, KickSpeed)), Frame));
	Fixture.TickFrames(3);
	const int32 FirstPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 3);
	/** A resimulation cannot start on a frame an earlier one started on or before. */
	const int32 SecondPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 2);
	const bool bCover = DoesPassCover(Fixture, Pawn, OwnerWorld, FirstPass, Frame - 1, Frame) && DoesPassCover(Fixture, Pawn, OwnerWorld, SecondPass, Frame - 1, Frame);
	const FNetPhysPawnActionLog OwnerAfterResims = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const double BeliefChange = MeasureBeliefChange(Fixture, OwnerWorld, Pawn, Frame + 1, Fixture.GetUpcomingServerFrame(OwnerWorld) - 1);
	TickUntilReceived(Fixture, Pawn, OwnerWorld, 1);
	Fixture.TickFrames(1);
	const int32 ThirdPass = ResimFrom(Fixture, Pawn, OwnerWorld, Frame - 1);
	Fixture.TickPhysicsFrames(30);

	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("OwnerBeliefChangeCm"), BeliefChange);

	Check(TEXT("A50.1"), Count(OwnerAfterResims.Applied, OwnerTag, 0, Frame) == 1 && CountPass(OwnerAfterResims.Applied, 0) == 1, FString::Printf(TEXT("the forward pass applies the action once, on its frame; %s"), *DescribeRows(OwnerAfterResims.Applied, Frame)));
	Check(TEXT("A50.2"), bCover && OwnerAfterResims.Received.Num() == 0 && CountResim(OwnerAfterResims.Applied) == 0 && BeliefChange > 1.0,
		FString::Printf(TEXT("two resimulations through the frame, before a confirmation (%d received), drop the action: %d applies in them, and the owner's belief moved %.3f cm from its first, by more than 1 cm"), OwnerAfterResims.Received.Num(), CountResim(OwnerAfterResims.Applied), BeliefChange));
	const FNetPhysActionRow* LastRow = Owner.Applied.Num() > 0 ? &Owner.Applied.Last() : nullptr;
	Check(TEXT("A50.3"), Owner.Received.Num() == 1 && ThirdPass > SecondPass && CountPass(Owner.Applied, ThirdPass) == 1 && LastRow != nullptr && LastRow->Pass == ThirdPass && LastRow->ServerFrame == Frame && LastRow->ActionId == Owner.Received[0].ActionId && LastRow->ActionId != 0,
		FString::Printf(TEXT("nothing of the prediction is tracked: the action comes back only as the confirmed copy, under the id the server sent, in a resimulation after the confirmation (%s); %s"), *DescribePass(Fixture, Pawn, OwnerWorld, ThirdPass, Frame), *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsRetireSpec::RunManyActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumActions = 120;
	const int32 FirstTag = 1000;
	const int32 RewindCapacity = FNetPhysFixture::GetRewindCapacity(Fixture.GetWorld(OwnerWorld));
	LogValue(TEXT("OwnerRewindCapacity"), RewindCapacity);

	/** One replaying prediction per frame that the server never confirms and that moves nothing, so nothing resimulates. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	for (int32 Index = 0; Index < NumActions; ++Index)
	{
		Host.EnqueuePawnAction(Pawn, OwnerWorld, Replaying(MakeRequest(EStyle::Predicted, FirstTag + Index, 1.0f)));
		Fixture.TickFrames(1);
	}
	const FNetPhysPawnActionLog OwnerBefore = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const int32 HeadFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 ResimDepth = FMath::Min(RewindCapacity - 4, 40);
	const int32 Pass = ResimFrom(Fixture, Pawn, OwnerWorld, HeadFrame - ResimDepth);
	const FNetPhysResimRow Resim = Pass > 0 ? GetResimOfPass(Fixture, Pawn, OwnerWorld, Pass) : FNetPhysResimRow();
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, HeadFrame);

	Check(TEXT("A60.1"), OwnerBefore.Applied.Num() == NumActions && OwnerBefore.NumResims == 0, FString::Printf(TEXT("%d actions were applied once each, forward, with no resimulation: %d applies, %d resimulations"), NumActions, OwnerBefore.Applied.Num(), OwnerBefore.NumResims));

	/** What the one deep resimulation replays is what is still tracked of the frames it ran. */
	int32 NumReplayed = 0;
	int32 OldestReplayedFrame = MAX_int32;
	for (const FNetPhysActionRow& Row : Owner.Applied)
	{
		if (Row.Pass == Pass && Row.bIsResim)
		{
			++NumReplayed;
			OldestReplayedFrame = FMath::Min(OldestReplayedFrame, Row.ServerFrame);
		}
	}
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("Replayed"), NumReplayed);
	LogValue(TEXT("OldestReplayedFrameBeforeHead"), HeadFrame - OldestReplayedFrame);
	/** Ceiling: 1.5 times the 8 a clean run measured, never raised. */
	const int32 MaxReplayed = 12;
	Check(TEXT("A60.2"), Pass == 1 && Resim.NumSteps >= 25 && NumReplayed >= 1 && NumReplayed <= MaxReplayed && NumReplayed == HeadFrame - OldestReplayedFrame,
		FString::Printf(TEXT("a resimulation of %d steps replays only the newest actions, the ones the server's state has not passed: %d replayed (ceiling %d), the oldest %d frames before the head; older ones are no longer tracked"),
			Resim.NumSteps, NumReplayed, MaxReplayed, HeadFrame - OldestReplayedFrame));

	RecorderHash.Add(OwnerBefore.Applied.Num());
	RecorderHash.Add(NumReplayed);
	RecorderHash.Add(Resim.NumSteps);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
