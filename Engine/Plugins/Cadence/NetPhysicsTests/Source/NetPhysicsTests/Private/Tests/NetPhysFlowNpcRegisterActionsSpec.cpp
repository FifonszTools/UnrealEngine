// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.NpcRegister, actions alone: a network physics component with an action handler and no data types, on an actor that is no pawn. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterActionsSpec, "Flow.NpcRegister", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunActionOnlyActor(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 ServerTag = 1;
	static constexpr int32 OwnerTag = 2;
	static constexpr int32 ServerAnswerTag = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowNpcRegisterActionsSpec)

void FNetPhysFlowNpcRegisterActionsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("NRG-08 Action-only component on an actor that is no pawn"), [this, Context]()
		{
			RunActionOnlyActor(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

void FNetPhysFlowNpcRegisterActionsSpec::RunActionOnlyActor(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	/** An actor owned by the owner's player controller: nothing possesses it, no data types are registered, the action handler is all its component has. */
	FSetup Setup;
	Setup.Params.bIsPawn = false;
	Setup.Params.Registration = ENetPhysDriveRegistration::None;
	const FNetPhysBodyId Actor = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Actor.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	bool bHalfEverywhere = true;
	bool bNoHistoryAnywhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysPawnStatus Status = Host.GetPawnStatus(Actor, WorldIndex);
		bHalfEverywhere &= Status.bHasComponent && Status.bHasPhysicsThreadHalf;
		bNoHistoryAnywhere &= !Status.bHasInputHistory && !Status.bHasStateHistory;
	}
	const FNetPhysPawnStatus OwnerStatus = Host.GetPawnStatus(Actor, OwnerWorld);
	const FNetPhysPawnStatus ObserverStatus = Host.GetPawnStatus(Actor, ObserverWorld);
	Check(TEXT("NRG-08.1"), bHalfEverywhere && bNoHistoryAnywhere, FString::Printf(TEXT("the component has a physics thread half on every machine (%d) and no input or state history on any (%d)"), bHalfEverywhere ? 1 : 0, bNoHistoryAnywhere ? 1 : 0));
	Check(TEXT("NRG-08.2"), OwnerStatus.bIsLocallyControlled && OwnerStatus.bPhysicsThreadIsLocallyControlled && !ObserverStatus.bIsLocallyControlled,
		FString::Printf(TEXT("the component is locally controlled on the machine whose player controller owns the actor, on both threads (%d, %d), and not on the observer (%d)"),
			OwnerStatus.bIsLocallyControlled ? 1 : 0, OwnerStatus.bPhysicsThreadIsLocallyControlled ? 1 : 0, ObserverStatus.bIsLocallyControlled ? 1 : 0));

	/** A server action to every client, and an owner's proposal the server takes. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	FNetPhysActionRequest ServerRequest = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	ServerRequest.SourceId = 1;
	Host.EnqueuePawnAction(Actor, ServerWorld, ServerRequest);
	const int32 ProposalFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest OwnerRequest = MakeRequest(EStyle::Proposed, OwnerTag, 2.0f);
	OwnerRequest.SourceId = 2;
	FNetPhysActionRequest AnswerRequest = ProducedBySimulation(MakeRequest(EStyle::Proposed, ServerAnswerTag, 2.0f), ProposalFrame);
	AnswerRequest.SourceId = 2;
	Host.EnqueuePawnAction(Actor, OwnerWorld, OwnerRequest);
	Host.EnqueuePawnAction(Actor, ServerWorld, AnswerRequest);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Actor, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Actor, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Actor, ObserverWorld);
	LogRows(Fixture, Actor, Frame);
	Check(TEXT("NRG-08.3"), Count(Server.Applied, ServerTag, 0, Frame) == 1 && Count(Owner.Applied, ServerTag, 0, Frame) == 1 && Count(Observer.Applied, ServerTag, 0, Frame) == 1 && Count(Owner.Received, ServerTag) == 1 && Count(Observer.Received, ServerTag) == 1,
		FString::Printf(TEXT("the server's action reaches both clients and every machine applies it once, on its frame; server %s; owner %s; observer %s"), *DescribeRows(Server.Applied, Frame), *DescribeRows(Owner.Applied, Frame), *DescribeRows(Observer.Applied, Frame)));
	const FNetPhysActionRow* Proposal = Find(Server.Received, OwnerTag);
	const FNetPhysActionRow* Taken = Find(Server.Applied, OwnerTag);
	const FNetPhysActionRow* Confirmed = Find(Observer.Received, OwnerTag);
	Check(TEXT("NRG-08.4"), Count(Owner.Applied, OwnerTag, 0, ProposalFrame) == 1 && Proposal != nullptr && Proposal->ActionId != 0 && !Proposal->HasServerId() && Server.Received.Num() == 1
			&& Taken != nullptr && Taken->ActionId == Proposal->ActionId && Taken->ServerFrame == ProposalFrame && Count(Server.Applied, ServerAnswerTag) == 0 && Confirmed != nullptr && Confirmed->ActionId == Proposal->ActionId,
		FString::Printf(TEXT("the owner predicts its action, its proposal reaches the server, the server takes it for its own equal action and the observer gets it confirmed under the proposal's id; server got %s; server applied %s; observer got %s"),
			*DescribeRows(Server.Received, Frame), *DescribeRows(Server.Applied, Frame), *DescribeRows(Observer.Received, Frame)));

	/** The drive of the actor registered nothing, so the component has no data to call it with. */
	int32 NumDataRows = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const TArray<FNetPhysPawnCallbackRow> Rows = Host.GetPawnCallbackRows(Actor, WorldIndex);
		int32 NumWorldDataRows = 0;
		int32 NumPayloadRows = 0;
		NpcRows::CountDataRows(Rows, NumWorldDataRows, NumPayloadRows);
		NumDataRows += NumWorldDataRows;
	}
	Check(TEXT("NRG-08.5"), NumDataRows == 0, FString::Printf(TEXT("no input or state callback on any machine: %d"), NumDataRows));

	AddLogsToHash(RecorderHash, Fixture, Actor, Frame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
