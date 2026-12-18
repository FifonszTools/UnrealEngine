// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/Framework/PhysicsSolverBase.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, proposals: what the server does with an owner's proposal when it makes the action itself, and with what a client must not send. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsProposalSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How the server's own action relates to the owner's proposal. */
	enum class EOutcome : uint8
	{
		Accepted,
		Rejected,
		Unmatched,
	};

	void RunProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EOutcome Outcome);
	void RunWindow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Window);
	void RunLateProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerAppliesLateProposals);
	void RunForbiddenSend(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bProposedStyle);
	void RunDuplicateSend(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNoHandler(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNoEquality(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunNeverProduced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** How many frames the server's action histories hold. */
	int32 GetServerActionHistoryFrames() const;

	static constexpr int32 OwnerTag = 1;
	static constexpr int32 ServerTag = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsProposalSpec)

void FNetPhysFlowActionsProposalSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ACT-N02a Proposal accepted: the server's value is within the tolerance"), [this, Context]()
		{
			RunProposal(Context, TEXT("ACT-N02a"), EOutcome::Accepted);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N02b Proposal rejected: same source, another value"), [this, Context]()
		{
			RunProposal(Context, TEXT("ACT-N02b"), EOutcome::Rejected);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N02c Proposal unmatched: the server's action has another source"), [this, Context]()
		{
			RunProposal(Context, TEXT("ACT-N02c"), EOutcome::Unmatched);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N02d Proposal against the server's frame, window 0"), [this, Context]()
		{
			RunWindow(Context, TEXT("ACT-N02d"), 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N02e Proposal against the server's frame, window 1"), [this, Context]()
		{
			RunWindow(Context, TEXT("ACT-N02e"), 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N02f Proposal against the server's frame, window 2"), [this, Context]()
		{
			RunWindow(Context, TEXT("ACT-N02f"), 2);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N03a Late proposal, the server applies late proposals"), [this, Context]()
		{
			RunLateProposal(Context, TEXT("ACT-N03a"), true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N03b Late proposal, the server does not apply late proposals"), [this, Context]()
		{
			RunLateProposal(Context, TEXT("ACT-N03b"), false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N04a Client sends an action of a style that is not proposed"), [this, Context]()
		{
			RunForbiddenSend(Context, TEXT("ACT-N04a"), /*bProposedStyle*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N04b Client sends a proposal with id 0"), [this, Context]()
		{
			RunForbiddenSend(Context, TEXT("ACT-N04b"), /*bProposedStyle*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N04c Client sends the same proposal id twice"), [this, Context]()
		{
			RunDuplicateSend(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N11a No action handler"), [this, Context]()
		{
			RunNoHandler(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N11b Action type that does not override the equality"), [this, Context]()
		{
			RunNoEquality(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N12 Proposal the server never produces"), [this, Context]()
		{
			RunNeverProduced(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

int32 FNetPhysFlowActionsProposalSpec::GetServerActionHistoryFrames() const
{
	return FMath::Max(1, FMath::CeilToInt32((0.001f * Chaos::FPhysicsSolverBase::GetPhysicsHistoryTimeLength()) / Fixture.GetStepSeconds()));
}

void FNetPhysFlowActionsProposalSpec::RunProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EOutcome Outcome)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float OwnerValue = 1.0f;
	const float ServerValue = Outcome == EOutcome::Rejected ? 5.0f : 1.3f;

	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, MakeRequest(EStyle::Proposed, OwnerTag, OwnerValue));
	FNetPhysActionRequest ServerRequest = ProducedBySimulation(MakeRequest(EStyle::Proposed, ServerTag, ServerValue), Frame);
	ServerRequest.SourceId = Outcome == EOutcome::Unmatched ? 2 : 1;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;

	Check(*CheckId(Id, 1), Server.Received.Num() == 1 && ProposalId != 0 && !Server.Received[0].HasServerId() && Server.Received[0].DataServerFrame == Frame,
		FString::Printf(TEXT("the server got the owner's proposal for the frame, under an id of the client's; %s"), *DescribeRows(Server.Received, Frame)));

	const bool bOneOnFrame = Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == Frame;
	const FNetPhysActionRow Applied = Server.Applied.Num() > 0 ? Server.Applied[0] : FNetPhysActionRow();
	bool bAsExpected = false;
	const TCHAR* Expected = TEXT("");
	switch (Outcome)
	{
	case EOutcome::Accepted:
		bAsExpected = Applied.Tag == OwnerTag && Applied.Value == OwnerValue && Applied.ActionId == ProposalId;
		Expected = TEXT("the client's payload under the client's id");
		break;
	case EOutcome::Rejected:
		bAsExpected = Applied.Tag == ServerTag && Applied.Value == ServerValue && Applied.ActionId == ProposalId;
		Expected = TEXT("its own payload under the client's id");
		break;
	default:
		bAsExpected = Applied.Tag == ServerTag && Applied.Value == ServerValue && Applied.HasServerId();
		Expected = TEXT("its own payload under a new server id");
		break;
	}
	Check(*CheckId(Id, 2), bOneOnFrame && bAsExpected, FString::Printf(TEXT("the server applies one action on the frame: %s; %s"), Expected, *DescribeRows(Server.Applied, Frame)));

	const bool bClientsGotIt = Owner.Received.Num() == 1 && Observer.Received.Num() == 1 && Owner.Received[0].ActionId == Applied.ActionId && Observer.Received[0].ActionId == Applied.ActionId
		&& Owner.Received[0].Tag == Applied.Tag && Observer.Received[0].Tag == Applied.Tag && Owner.Received[0].Value == Applied.Value && Owner.Received[0].DataServerFrame == Frame;
	Check(*CheckId(Id, 3), bClientsGotIt, FString::Printf(TEXT("both clients get the confirmed action as the server applied it; owner got %s; observer got %s"), *DescribeRows(Owner.Received, Frame), *DescribeRows(Observer.Received, Frame)));
	/** A proposal the server takes is the action the owner predicted, so nothing resimulates. Another value or another source is not: the owner resimulates from the frame once and applies the server's action in it. */
	const int32 NumExpectedResims = Applied.Tag == OwnerTag ? 0 : 1;
	Check(*CheckId(Id, 4), Owner.Applied.Num() == 1 + NumExpectedResims && Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && Owner.NumResims == NumExpectedResims && (NumExpectedResims == 0 || Count(Owner.Applied, Applied.Tag, 1, Frame) == 1),
		FString::Printf(TEXT("the owner applied its prediction once on the forward step and resimulated %d times (%d expected: a confirmed action that is not the predicted one is applied once in a resimulation from its frame); %s"), Owner.NumResims, NumExpectedResims, *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunWindow(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Window)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.CVars.Add({ TEXT("np2.Resim.NetworkedActions.EquivalenceFrameWindow"), FString::FromInt(Window) });
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 InsideOwnerTag = 11;
	const int32 InsideServerTag = 12;
	const int32 OutsideOwnerTag = 21;
	const int32 OutsideServerTag = 22;

	/** First a proposal whose frame the server's action is Window frames after: the last frame inside the window. */
	const int32 InsideFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest InsideOwner = MakeRequest(EStyle::Proposed, InsideOwnerTag);
	InsideOwner.SourceId = 10;
	FNetPhysActionRequest InsideServer = ProducedBySimulation(MakeRequest(EStyle::Proposed, InsideServerTag), InsideFrame + Window);
	InsideServer.SourceId = 10;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, InsideOwner);
	Host.EnqueuePawnAction(Pawn, ServerWorld, InsideServer);
	Fixture.TickPhysicsFrames(30);

	/** Then one the server's action is Window + 1 frames after: the first frame outside. */
	const int32 OutsideFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OutsideOwner = MakeRequest(EStyle::Proposed, OutsideOwnerTag);
	OutsideOwner.SourceId = 20;
	FNetPhysActionRequest OutsideServer = ProducedBySimulation(MakeRequest(EStyle::Proposed, OutsideServerTag), OutsideFrame + Window + 1);
	OutsideServer.SourceId = 20;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OutsideOwner);
	Host.EnqueuePawnAction(Pawn, ServerWorld, OutsideServer);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, InsideFrame);
	const FNetPhysActionRow* InsideProposal = Find(Server.Received, InsideOwnerTag);
	const FNetPhysActionRow* OutsideProposal = Find(Server.Received, OutsideOwnerTag);

	Check(*CheckId(Id, 1), Server.Received.Num() == 2 && InsideProposal != nullptr && OutsideProposal != nullptr, FString::Printf(TEXT("the server got both proposals; %s"), *DescribeRows(Server.Received, InsideFrame)));
	const FNetPhysActionRow* InsideApplied = Find(Server.Applied, InsideOwnerTag);
	Check(*CheckId(Id, 2), InsideProposal != nullptr && InsideApplied != nullptr && Count(Server.Applied, InsideServerTag) == 0 && InsideApplied->ActionId == InsideProposal->ActionId && InsideApplied->ServerFrame == InsideFrame + Window,
		FString::Printf(TEXT("the server's action %d frames after the proposal's frame, inside a window of %d, takes the proposal: the client's payload under the client's id, applied on the server's frame; %s"), Window, Window, *DescribeRows(Server.Applied, InsideFrame)));
	const FNetPhysActionRow* OutsideApplied = Find(Server.Applied, OutsideServerTag);
	Check(*CheckId(Id, 3), OutsideApplied != nullptr && Count(Server.Applied, OutsideOwnerTag) == 0 && OutsideApplied->HasServerId() && OutsideApplied->ServerFrame == OutsideFrame + Window + 1,
		FString::Printf(TEXT("the server's action %d frames after the proposal's frame, outside a window of %d, does not: its own payload under a new server id; %s"), Window + 1, Window, *DescribeRows(Server.Applied, InsideFrame)));
	Check(*CheckId(Id, 4), Server.Applied.Num() == 2, FString::Printf(TEXT("the server applied two actions in all: %d"), Server.Applied.Num()));

	AddLogsToHash(RecorderHash, Fixture, Pawn, InsideFrame);
}

void FNetPhysFlowActionsProposalSpec::RunLateProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerAppliesLateProposals)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.CVars.Add({ TEXT("np2.Resim.NetworkedActions.ServerApplyLateProposals"), bServerAppliesLateProposals ? TEXT("1") : TEXT("0") });
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner proposes for a frame; the server makes the action for that frame only once it has simulated three frames past it, as it would for an input that came late. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, MakeRequest(EStyle::Proposed, OwnerTag));
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 3);
	const int32 NumProposalsAtServer = Host.GetPawnActionLog(Pawn, ServerWorld).Received.Num();
	const int32 ServerFrameAtEnqueue = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Proposed, ServerTag), Frame));
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;
	LogValue(TEXT("ServerFrameAtEnqueue"), ServerFrameAtEnqueue - Frame);

	Check(*CheckId(Id, 1), NumProposalsAtServer == 1 && ServerFrameAtEnqueue >= Frame + 3, FString::Printf(TEXT("the server had the proposal and had simulated past its frame (next frame %+d) when it made the action; %d proposals"), ServerFrameAtEnqueue - Frame, NumProposalsAtServer));
	const bool bClientsGotOne = Owner.Received.Num() == 1 && Observer.Received.Num() == 1 && Owner.Received[0].ActionId == ProposalId && Owner.Received[0].Tag == OwnerTag;
	if (bServerAppliesLateProposals)
	{
		Check(*CheckId(Id, 2), Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == ServerFrameAtEnqueue && Server.Applied[0].Tag == OwnerTag && Server.Applied[0].ActionId == ProposalId,
			FString::Printf(TEXT("the server applies the accepted proposal on its next frame (%+d); %s"), ServerFrameAtEnqueue - Frame, *DescribeRows(Server.Applied, Frame)));
		Check(*CheckId(Id, 3), bClientsGotOne && Owner.Received[0].DataServerFrame == ServerFrameAtEnqueue && Observer.Received[0].DataServerFrame == ServerFrameAtEnqueue,
			FString::Printf(TEXT("the clients get the confirmation stamped with the frame the server applied it on (%+d), not the proposal's; owner got %s; observer got %s"), ServerFrameAtEnqueue - Frame, *DescribeRows(Owner.Received, Frame), *DescribeRows(Observer.Received, Frame)));
	}
	else
	{
		Check(*CheckId(Id, 2), Server.Applied.Num() == 0, FString::Printf(TEXT("the server confirms the proposal on the frame it already simulated and never applies it; %s"), *DescribeRows(Server.Applied, Frame)));
		Check(*CheckId(Id, 3), bClientsGotOne && Owner.Received[0].DataServerFrame == Frame && Observer.Received[0].DataServerFrame == Frame,
			FString::Printf(TEXT("the clients get the confirmation stamped with the proposal's frame; owner got %s; observer got %s"), *DescribeRows(Owner.Received, Frame), *DescribeRows(Observer.Received, Frame)));
	}

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunForbiddenSend(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bProposedStyle)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	ExpectEnsureReports(*this, {});
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner's machine sends the server an action it must not: one of a style that is not proposed under an id, or a proposal without an id. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 15;
	const uint16 SentId = bProposedStyle ? 0 : 77;
	Host.SendPawnActionToServer(Pawn, OwnerWorld, MakeRequest(bProposedStyle ? EStyle::Proposed : EStyle::Authority, OwnerTag), SentId, Frame);
	const bool bArrived = TickUntilReceived(Fixture, Pawn, ServerWorld, 1);
	const int32 ArrivedOnFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - Frame;

	/** Had the server kept what it was sent as a proposal, its own equal action for the frame would take that payload. */
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Proposed, ServerTag), Frame));
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(*CheckId(Id, 1), bArrived && ArrivedOnFrame < 0 && Server.Received.Num() == 1 && Server.Received[0].ActionId == SentId && Server.Received[0].Tag == OwnerTag,
		FString::Printf(TEXT("what the client sent reached the server before the frame (server frame %+d on arrival); %s"), ArrivedOnFrame, *DescribeRows(Server.Received, Frame)));
	Check(*CheckId(Id, 2), Server.Applied.Num() == 1 && Server.Applied[0].Tag == ServerTag && Server.Applied[0].HasServerId() && Server.Applied[0].ServerFrame == Frame,
		FString::Printf(TEXT("the server dropped it: its own action for the frame is applied as its own payload under a new server id; %s"), *DescribeRows(Server.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunDuplicateSend(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const uint16 SentId = 77;
	const int32 SecondServerTag = 4;

	/** The same proposal id arrives twice, in two sends. The server then makes the action twice: one proposal can be taken once. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 15;
	Host.SendPawnActionToServer(Pawn, OwnerWorld, MakeRequest(EStyle::Proposed, OwnerTag), SentId, Frame);
	Fixture.TickFrames(1);
	Host.SendPawnActionToServer(Pawn, OwnerWorld, MakeRequest(EStyle::Proposed, OwnerTag), SentId, Frame);
	const bool bArrived = TickUntilReceived(Fixture, Pawn, ServerWorld, 2);
	Fixture.TickFrames(1);
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Proposed, ServerTag), Frame));
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Proposed, SecondServerTag), Frame));
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N04c.1"), bArrived && Server.Received.Num() == 2 && Server.Received[0].ActionId == SentId && Server.Received[1].ActionId == SentId,
		FString::Printf(TEXT("the proposal reached the server twice under the same id; %s"), *DescribeRows(Server.Received, Frame)));
	const FNetPhysActionRow* Taken = Find(Server.Applied, OwnerTag);
	const FNetPhysActionRow* Own = Find(Server.Applied, SecondServerTag);
	Check(TEXT("ACT-N04c.2"), Server.Applied.Num() == 2 && Count(Server.Applied, OwnerTag) == 1 && Taken != nullptr && Taken->ActionId == SentId && Own != nullptr && Own->HasServerId() && Count(Server.Applied, ServerTag) == 0,
		FString::Printf(TEXT("the second arrival was ignored: the server's first action takes the one proposal, its second finds none and is applied as its own under a server id; %s"), *DescribeRows(Server.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunNoHandler(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 LateTag = 3;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnActionHandler(Pawn, WorldIndex, false);
	}
	Fixture.TickFrames(2);

	/** With no handler anywhere: an action of the server for a frame every machine still has ahead of it. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 20;
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame));
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 5);
	int32 NumAppliedWithoutHandler = 0;
	int32 NumReceivedByClients = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, WorldIndex);
		NumAppliedWithoutHandler += Log.Applied.Num();
		NumReceivedByClients += WorldIndex != ServerWorld ? Log.Received.Num() : 0;
	}
	Check(TEXT("ACT-N11a.1"), NumAppliedWithoutHandler == 0 && NumReceivedByClients == 2, FString::Printf(TEXT("without a handler nothing is applied on any machine (%d applies) while the action still reaches both clients (%d arrivals)"), NumAppliedWithoutHandler, NumReceivedByClients));

	/** The frame of the last applied actions advances without a handler: an immediate enqueue made on the physics thread after a step applied its actions is filed for the next step, where a handler set in between applies it. */
	const int32 EnqueueFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	FNetPhysActionRequest LateRequest = MakeRequest(EStyle::Authority, LateTag);
	LateRequest.SourceId = 3;
	LateRequest.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	LateRequest.OnServerFrame = EnqueueFrame;
	Host.EnqueuePawnAction(Pawn, ServerWorld, LateRequest);
	Fixture.TickFrames(1);
	const bool bOneStep = Fixture.GetUpcomingServerFrame(ServerWorld) == EnqueueFrame + 1;
	Host.SetPawnActionHandler(Pawn, ServerWorld, true);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N11a.2"), bOneStep && Server.Applied.Num() == 1 && Count(Server.Applied, LateTag, 0, EnqueueFrame + 1) == 1,
		FString::Printf(TEXT("the action enqueued on the step of frame %+d, with no handler set, is applied on the frame after it once a handler is there; %s"), EnqueueFrame - Frame, *DescribeRows(Server.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunNoEquality(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	ExpectEnsureReports(*this, { TEXT("IsNearlyEqual is not overridden for an action") });
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Proposal and server action are equal in every field, of a type that leaves the comparison to the base struct. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OwnerRequest = MakeRequest(EStyle::Proposed, OwnerTag);
	OwnerRequest.Type = ENetPhysActionType::Bare;
	FNetPhysActionRequest ServerRequest = ProducedBySimulation(MakeRequest(EStyle::Proposed, ServerTag), Frame);
	ServerRequest.Type = ENetPhysActionType::Bare;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;
	Check(TEXT("ACT-N11b.1"), Server.Received.Num() == 1 && ProposalId != 0 && Server.Received[0].Type == ENetPhysActionType::Bare, FString::Printf(TEXT("the server got the proposal; %s"), *DescribeRows(Server.Received, Frame)));
	Check(TEXT("ACT-N11b.2"), Server.Applied.Num() == 1 && Server.Applied[0].Tag == ServerTag && Server.Applied[0].ActionId == ProposalId && Server.Applied[0].ServerFrame == Frame,
		FString::Printf(TEXT("the equal proposal is no match: the server applies its own payload, under the proposal's id as for a proposal of the same source it rejects; %s"), *DescribeRows(Server.Applied, Frame)));
	/** Without the equality the owner's prediction does not count as the action the server confirmed, so the confirmation is applied in a resimulation from its frame. */
	Check(TEXT("ACT-N11b.3"), Owner.Applied.Num() == 2 && Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && Owner.Applied[0].Type == ENetPhysActionType::Bare && Count(Owner.Applied, ServerTag, 1, Frame) == 1 && Owner.NumResims == 1,
		FString::Printf(TEXT("the owner predicted the action once and applied the server's copy once, in the one resimulation its late confirmation starts (%d resimulations); %s"), Owner.NumResims, *DescribeRows(Owner.Applied, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsProposalSpec::RunNeverProduced(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 HistoryFrames = GetServerActionHistoryFrames();
	LogValue(TEXT("ServerActionHistoryFrames"), HistoryFrames);
	const int32 FirstTag = 11;
	const int32 FirstServerTag = 12;
	const int32 SecondTag = 21;
	const int32 SlotTag = 22;
	const int32 SecondServerTag = 23;

	/** A proposal the server does not answer for three times the length of its action history. */
	const int32 FirstFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest FirstRequest = MakeRequest(EStyle::Proposed, FirstTag);
	FirstRequest.SourceId = 10;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, FirstRequest);
	Fixture.TickPhysicsFrames(3 * HistoryFrames);
	FNetPhysActionRequest FirstServerRequest = AtFrame(MakeRequest(EStyle::Proposed, FirstServerTag), FirstFrame);
	FirstServerRequest.SourceId = 10;
	const int32 FirstAnswerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.EnqueuePawnAction(Pawn, ServerWorld, FirstServerRequest);
	Fixture.TickPhysicsFrames(10);

	/** A proposal followed by another, of another source, on the frame that shares its slot of the history. */
	const int32 SecondFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest SecondRequest = MakeRequest(EStyle::Proposed, SecondTag);
	SecondRequest.SourceId = 20;
	FNetPhysActionRequest SlotRequest = AtFrame(MakeRequest(EStyle::Proposed, SlotTag), SecondFrame + HistoryFrames);
	SlotRequest.SourceId = 30;
	Host.EnqueuePawnAction(Pawn, OwnerWorld, SecondRequest);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, SlotRequest);
	Fixture.TickPhysicsFrames(20);
	FNetPhysActionRequest SecondServerRequest = AtFrame(MakeRequest(EStyle::Proposed, SecondServerTag), SecondFrame);
	SecondServerRequest.SourceId = 20;
	Host.EnqueuePawnAction(Pawn, ServerWorld, SecondServerRequest);
	Fixture.TickPhysicsFrames(20);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	LogRows(Fixture, Pawn, FirstFrame);
	const FNetPhysActionRow* FirstProposal = Find(Server.Received, FirstTag);
	const FNetPhysActionRow* FirstApplied = Find(Server.Applied, FirstTag);
	Check(TEXT("ACT-N12.1"), Server.Received.Num() == 3 && FirstProposal != nullptr, FString::Printf(TEXT("the server got the three proposals; %s"), *DescribeRows(Server.Received, FirstFrame)));
	/** Characterization: nothing ages a proposal out. */
	Check(TEXT("ACT-N12.2"), FirstProposal != nullptr && FirstApplied != nullptr && FirstApplied->ActionId == FirstProposal->ActionId && FirstApplied->ServerFrame == FirstAnswerFrame && Count(Server.Applied, FirstServerTag) == 0,
		FString::Printf(TEXT("%d frames after the proposal, three times the %d frames of the history, the server's action for the proposal's frame still takes it; %s"), FirstAnswerFrame - FirstFrame, HistoryFrames, *DescribeRows(Server.Applied, FirstFrame)));
	/** Characterization: a proposal is gone once another is filed on the frame that shares its slot. */
	const FNetPhysActionRow* SecondApplied = Find(Server.Applied, SecondServerTag);
	Check(TEXT("ACT-N12.3"), SecondApplied != nullptr && SecondApplied->HasServerId() && Count(Server.Applied, SecondTag) == 0,
		FString::Printf(TEXT("a proposal whose slot of the history a later proposal took, %d frames on, is gone: the server's action for its frame is applied as its own under a server id; %s"), HistoryFrames, *DescribeRows(Server.Applied, FirstFrame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, FirstFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
