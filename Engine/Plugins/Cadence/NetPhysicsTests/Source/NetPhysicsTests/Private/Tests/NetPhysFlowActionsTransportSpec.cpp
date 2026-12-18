// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, transport: what reaches the other machines of an action sent unreliably or reliably, of many at once, of a derived struct, and what a late joiner gets. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsTransportSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunUnreliableUnderLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunUnreliableLowFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunUnreliableTwoOutputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunReliableUnderLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunManyActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bReliable);
	void RunDerived(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Rows whose tag is in [FirstTag, FirstTag + NumTags). */
	static int32 CountTags(const TArray<FNetPhysActionRow>& Rows, int32 FirstTag, int32 NumTags);

	static constexpr int32 ServerTag = 1;
	static constexpr int32 OwnerTag = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsTransportSpec)

void FNetPhysFlowActionsTransportSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ACT-N06a Unreliable action while the server's packets are lost"), [this, Context]()
		{
			RunUnreliableUnderLoss(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N06b Unreliable actions with a net update frequency below the physics rate"), [this, Context]()
		{
			RunUnreliableLowFrequency(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N06c Unreliable actions of two physics steps in one game frame"), [this, Context]()
		{
			RunUnreliableTwoOutputs(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N07 Reliable actions while packets are lost"), [this, Context]()
		{
			RunReliableUnderLoss(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N08 More than 256 unreliable actions in one step"), [this, Context]()
		{
			RunManyActions(Context, TEXT("ACT-N08"), /*bReliable*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N08b More than 256 reliable actions in one step"), [this, Context]()
		{
			RunManyActions(Context, TEXT("ACT-N08b"), /*bReliable*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N14 Derived action struct"), [this, Context]()
		{
			RunDerived(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N15 Late joiner and an action confirmed before it joined"), [this, Context]()
		{
			RunLateJoiner(Context);
		}, ENetPhysHostCapability::Pawn);
	});
}

int32 FNetPhysFlowActionsTransportSpec::CountTags(const TArray<FNetPhysActionRow>& Rows, int32 FirstTag, int32 NumTags)
{
	int32 NumRows = 0;
	for (const FNetPhysActionRow& Row : Rows)
	{
		NumRows += (Row.Tag >= FirstTag && Row.Tag < FirstTag + NumTags) ? 1 : 0;
	}
	return NumRows;
}

void FNetPhysFlowActionsTransportSpec::RunUnreliableUnderLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Every packet the server sends is lost for the six frames around the one that carries the action; the action is for a frame long after. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 50;
	Fixture.SetDropPackets(ServerWorld, true);
	Fixture.TickFrames(2);
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame));
	Fixture.TickFrames(4);
	Fixture.SetDropPackets(ServerWorld, false);
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 5);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N06a.1"), Server.Applied.Num() == 1 && Count(Server.Applied, ServerTag, 0, Frame) == 1, FString::Printf(TEXT("the server applied its action once, on its frame; %s"), *DescribeRows(Server.Applied, Frame)));
	/** Characterization: an unreliable action goes out once, so the lost packet loses it. */
	Check(TEXT("ACT-N06a.2"), Owner.Received.Num() == 0 && Observer.Received.Num() == 0 && Owner.Applied.Num() == 0 && Observer.Applied.Num() == 0,
		FString::Printf(TEXT("the action was in a lost packet and is not sent again: the clients got %d and %d actions and applied %d and %d"), Owner.Received.Num(), Observer.Received.Num(), Owner.Applied.Num(), Observer.Applied.Num()));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTransportSpec::RunUnreliableLowFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	FSetup Setup;
	Setup.Params.Actions.NetUpdateFrequency = 10.0f;
	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), Setup);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumActions = 9;
	const int32 FirstTag = 100;

	/** How often the pawn's movement, which nothing marks changed, reaches a client: the frame stamp of the replicated movement, read after each of 30 ticks. */
	int32 NumObserverUpdates = 0;
	int32 NumOwnerUpdates = 0;
	int32 LastObserverFrame = INDEX_NONE;
	int32 LastOwnerFrame = INDEX_NONE;
	for (int32 Index = 0; Index < 30; ++Index)
	{
		Fixture.TickFrames(1);
		FNetPhysReceivedMovement Movement;
		if (Host.GetReceivedMovement(Pawn, ObserverClient, Movement) && Movement.ServerFrame != LastObserverFrame)
		{
			++NumObserverUpdates;
			LastObserverFrame = Movement.ServerFrame;
		}
		if (Host.GetReceivedMovement(Pawn, OwnerClient, Movement) && Movement.ServerFrame != LastOwnerFrame)
		{
			++NumOwnerUpdates;
			LastOwnerFrame = Movement.ServerFrame;
		}
	}
	LogValue(TEXT("ObserverMovementUpdatesIn30Ticks"), NumObserverUpdates);
	LogValue(TEXT("OwnerMovementUpdatesIn30Ticks"), NumOwnerUpdates);
	Check(TEXT("ACT-N06b.Script"), NumObserverUpdates >= 8 && NumObserverUpdates <= 20, FString::Printf(TEXT("the low update frequency is in force: the pawn's movement reached the observer %d times in 30 ticks of a 30 Hz server, expected about 10 and at most 20"), NumObserverUpdates));

	/** One action per server tick for nine ticks, each for its own frame long after; the pawn is considered for replication on every third tick. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 50;
	for (int32 Index = 0; Index < NumActions; ++Index)
	{
		FNetPhysActionRequest Request = AtFrame(MakeRequest(EStyle::Authority, FirstTag + Index, 1.0f + static_cast<float>(Index)), Frame + Index);
		Request.SourceId = 100 + static_cast<uint32>(Index);
		Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
		Fixture.TickFrames(1);
	}
	TickUntilUpcoming(Fixture, ServerWorld, Frame + NumActions + 5);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("OwnerReceived"), Owner.Received.Num());
	LogValue(TEXT("ObserverReceived"), Observer.Received.Num());
	Check(TEXT("ACT-N06b.1"), Server.Applied.Num() == NumActions, FString::Printf(TEXT("the server applied its %d actions: %d"), NumActions, Server.Applied.Num()));
	Check(TEXT("ACT-N06b.2"), CountTags(Owner.Received, FirstTag, NumActions) == NumActions && CountTags(Observer.Received, FirstTag, NumActions) == NumActions && Owner.Applied.Num() == NumActions && Observer.Applied.Num() == NumActions,
		FString::Printf(TEXT("with no packet lost every client gets and applies all %d actions: the owner got %d and applied %d, the observer got %d and applied %d"), NumActions, Owner.Received.Num(), Owner.Applied.Num(), Observer.Received.Num(), Observer.Applied.Num()));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTransportSpec::RunUnreliableTwoOutputs(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 SecondTag = 3;

	/** The server ticks every other engine frame and runs two physics steps in that tick. */
	Fixture.SetFrameSeconds(ServerWorld, 2.0f * Fixture.GetStepSeconds());
	Fixture.SetTickCadence(ServerWorld, 1, 2);
	Fixture.TickPhysicsFrames(40);
	const int32 FrameBeforeTick = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.TickFrames(2);
	const int32 StepsPerServerTick = Fixture.GetUpcomingServerFrame(ServerWorld) - FrameBeforeTick;

	/** The simulation makes one action on each of the two steps of one tick, each for its own frame long after. */
	const int32 EnqueueFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 Frame = EnqueueFrame + 50;
	FNetPhysActionRequest First = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	First.SourceId = 1;
	First.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	First.OnServerFrame = EnqueueFrame;
	FNetPhysActionRequest Second = AtFrame(MakeRequest(EStyle::Authority, SecondTag, 2.0f), Frame + 1);
	Second.SourceId = 2;
	Second.Thread = ENetPhysActionThread::PhysicsProcessInputs;
	Second.OnServerFrame = EnqueueFrame + 1;
	Host.EnqueuePawnAction(Pawn, ServerWorld, First);
	Host.EnqueuePawnAction(Pawn, ServerWorld, Second);
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 6);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N06c.1"), StepsPerServerTick == 2 && Count(Server.Applied, ServerTag, 0, Frame) == 1 && Count(Server.Applied, SecondTag, 0, Frame + 1) == 1,
		FString::Printf(TEXT("the server runs two steps per tick (measured %d) and applied both actions on their frames; %s"), StepsPerServerTick, *DescribeRows(Server.Applied, Frame)));
	Check(TEXT("ACT-N06c.2"), Count(Owner.Received, ServerTag) == 1 && Count(Owner.Received, SecondTag) == 1 && Count(Observer.Received, ServerTag) == 1 && Count(Observer.Received, SecondTag) == 1,
		FString::Printf(TEXT("with no packet lost every client gets both actions; owner got %s; observer got %s"), *DescribeRows(Owner.Received, Frame), *DescribeRows(Observer.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTransportSpec::RunReliableUnderLoss(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The server and the owner each lose every packet for the six frames around the one that carries their reliable action. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 70;
	Fixture.SetDropPackets(ServerWorld, true);
	Fixture.SetDropPackets(OwnerWorld, true);
	Fixture.TickFrames(2);
	FNetPhysActionRequest ServerRequest = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	ServerRequest.SourceId = 1;
	ServerRequest.bReliable = true;
	FNetPhysActionRequest OwnerRequest = AtFrame(MakeRequest(EStyle::Proposed, OwnerTag, 2.0f), Frame);
	OwnerRequest.SourceId = 2;
	OwnerRequest.bReliable = true;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	Fixture.TickFrames(4);
	const int32 NumArrivedDuringLoss = Host.GetPawnActionLog(Pawn, ServerWorld).Received.Num() + Host.GetPawnActionLog(Pawn, OwnerWorld).Received.Num() + Host.GetPawnActionLog(Pawn, ObserverWorld).Received.Num();
	Fixture.SetDropPackets(ServerWorld, false);
	Fixture.SetDropPackets(OwnerWorld, false);
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 5);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	Check(TEXT("ACT-N07.1"), NumArrivedDuringLoss == 0, FString::Printf(TEXT("nothing arrived while the packets were lost: %d actions"), NumArrivedDuringLoss));
	Check(TEXT("ACT-N07.2"), Count(Owner.Received, ServerTag) == 1 && Count(Observer.Received, ServerTag) == 1 && Count(Owner.Applied, ServerTag, 0, Frame) == 1 && Count(Observer.Applied, ServerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the server's reliable action arrives at both clients once the loss ends and is applied on its frame; owner got %s, applied %s; observer got %s"), *DescribeRows(Owner.Received, Frame), *DescribeRows(Owner.Applied, Frame), *DescribeRows(Observer.Received, Frame)));
	Check(TEXT("ACT-N07.3"), Count(Server.Received, OwnerTag) == 1 && Server.Received.Num() == 1, FString::Printf(TEXT("the owner's reliable proposal arrives at the server once the loss ends; %s"), *DescribeRows(Server.Received, Frame)));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTransportSpec::RunManyActions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bReliable)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumActions = 300;
	const int32 FirstTag = 1000;

	/** 300 actions of one source enqueued before one step, all for one frame long after: more than one collection holds. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 50;
	FNetPhysActionRequest Request = AtFrame(MakeRequest(EStyle::Authority, FirstTag), Frame);
	Request.Count = NumActions;
	Request.ValueStep = 1.0f;
	Request.bReliable = bReliable;
	Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 5);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogValue(TEXT("ServerApplied"), Server.Applied.Num());
	LogValue(TEXT("OwnerReceived"), Owner.Received.Num());
	LogValue(TEXT("OwnerApplied"), Owner.Applied.Num());
	LogValue(TEXT("ObserverReceived"), Observer.Received.Num());
	LogValue(TEXT("ObserverApplied"), Observer.Applied.Num());
	int32 LowestTagReceived = MAX_int32;
	int32 HighestTagReceived = MIN_int32;
	int32 NumArrivalFrames = 0;
	int32 LastArrivalFrame = MIN_int32;
	for (int32 RowIndex = 0; RowIndex < Owner.Received.Num(); ++RowIndex)
	{
		const FNetPhysActionRow& Row = Owner.Received[RowIndex];
		LowestTagReceived = FMath::Min(LowestTagReceived, Row.Tag);
		HighestTagReceived = FMath::Max(HighestTagReceived, Row.Tag);
		NumArrivalFrames += Row.ServerFrame != LastArrivalFrame ? 1 : 0;
		LastArrivalFrame = Row.ServerFrame;
	}
	LogValue(TEXT("OwnerLowestActionReceived"), LowestTagReceived - FirstTag);
	LogValue(TEXT("OwnerHighestActionReceived"), HighestTagReceived - FirstTag);
	LogValue(TEXT("OwnerArrivalFrames"), NumArrivalFrames);

	/** Every tag once, on the frame, on a forward step. */
	bool bEveryTagOnce = true;
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		const TArray<FNetPhysActionRow>& Applied = WorldIndex == ServerWorld ? Server.Applied : (WorldIndex == OwnerWorld ? Owner.Applied : Observer.Applied);
		TArray<int32> NumPerTag;
		NumPerTag.SetNumZeroed(NumActions);
		for (int32 RowIndex = 0; RowIndex < Applied.Num(); ++RowIndex)
		{
			const FNetPhysActionRow& Row = Applied[RowIndex];
			const int32 TagIndex = Row.Tag - FirstTag;
			if (NumPerTag.IsValidIndex(TagIndex) && Row.ServerFrame == Frame && !Row.bIsResim)
			{
				++NumPerTag[TagIndex];
			}
		}
		for (int32 TagIndex = 0; TagIndex < NumActions; ++TagIndex)
		{
			bEveryTagOnce &= NumPerTag[TagIndex] == 1;
		}
	}
	Check(*CheckId(Id, 1), Server.Applied.Num() == NumActions, FString::Printf(TEXT("the server applied all %d actions: %d"), NumActions, Server.Applied.Num()));
	Check(*CheckId(Id, 2), Owner.Received.Num() == NumActions && Observer.Received.Num() == NumActions,
		FString::Printf(TEXT("both clients got all %d actions, over more than one send: the owner %d, the observer %d"), NumActions, Owner.Received.Num(), Observer.Received.Num()));
	Check(*CheckId(Id, 3), bEveryTagOnce && Owner.Applied.Num() == NumActions && Observer.Applied.Num() == NumActions,
		FString::Printf(TEXT("every machine applied each of the %d actions once, on the frame, on a forward step: the owner applied %d, the observer %d"), NumActions, Owner.Applied.Num(), Observer.Applied.Num()));

	RecorderHash.Add(Server.Applied.Num());
	RecorderHash.Add(Owner.Received.Num());
	RecorderHash.Add(Owner.Applied.Num());
	RecorderHash.Add(Observer.Received.Num());
	RecorderHash.Add(Observer.Applied.Num());
}

void FNetPhysFlowActionsTransportSpec::RunDerived(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float Extra = 7.5f;
	const float Unreflected = 3.25f;

	/** A derived action from the server to the clients and, as a proposal, from the owner to the server. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	FNetPhysActionRequest ServerRequest = AtFrame(MakeRequest(EStyle::Authority, ServerTag), Frame);
	ServerRequest.Type = ENetPhysActionType::Derived;
	ServerRequest.Extra = Extra;
	ServerRequest.Unreflected = Unreflected;
	ServerRequest.SourceId = 1;
	FNetPhysActionRequest OwnerRequest = MakeRequest(EStyle::Proposed, OwnerTag, 2.0f);
	OwnerRequest.Type = ENetPhysActionType::Derived;
	OwnerRequest.Extra = Extra;
	OwnerRequest.Unreflected = Unreflected;
	OwnerRequest.SourceId = 2;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);
	Host.EnqueuePawnAction(Pawn, OwnerWorld, OwnerRequest);
	Fixture.TickPhysicsFrames(40);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	LogRows(Fixture, Pawn, Frame);
	const FNetPhysActionRow* ServerRow = Find(Server.Applied, ServerTag);
	const FNetPhysActionRow* OwnerLocalRow = Find(Owner.Applied, OwnerTag);
	Check(TEXT("ACT-N14.1"), ServerRow != nullptr && ServerRow->Type == ENetPhysActionType::Derived && ServerRow->Extra == Extra && ServerRow->Unreflected == Unreflected
			&& OwnerLocalRow != nullptr && OwnerLocalRow->Type == ENetPhysActionType::Derived && OwnerLocalRow->Unreflected == Unreflected,
		FString::Printf(TEXT("on the machine that made it the action is applied as the derived struct with both fields: server extra %.2f, not reflected %.2f; owner's own not reflected %.2f"),
			ServerRow ? ServerRow->Extra : -1.0f, ServerRow ? ServerRow->Unreflected : -1.0f, OwnerLocalRow ? OwnerLocalRow->Unreflected : -1.0f));
	const FNetPhysActionRow* OwnerRow = Find(Owner.Applied, ServerTag);
	const FNetPhysActionRow* ObserverRow = Find(Observer.Applied, ServerTag);
	Check(TEXT("ACT-N14.2"), OwnerRow != nullptr && ObserverRow != nullptr && OwnerRow->Type == ENetPhysActionType::Derived && ObserverRow->Type == ENetPhysActionType::Derived
			&& OwnerRow->Extra == Extra && ObserverRow->Extra == Extra && OwnerRow->Unreflected == 0.0f && ObserverRow->Unreflected == 0.0f && OwnerRow->ServerFrame == Frame,
		FString::Printf(TEXT("the clients apply the derived struct with the reflected field and without the other: owner extra %.2f, not reflected %.2f; observer extra %.2f, not reflected %.2f"),
			OwnerRow ? OwnerRow->Extra : -1.0f, OwnerRow ? OwnerRow->Unreflected : -1.0f, ObserverRow ? ObserverRow->Extra : -1.0f, ObserverRow ? ObserverRow->Unreflected : -1.0f));
	const FNetPhysActionRow* ProposalRow = Find(Server.Received, OwnerTag);
	Check(TEXT("ACT-N14.3"), ProposalRow != nullptr && ProposalRow->Type == ENetPhysActionType::Derived && ProposalRow->Extra == Extra && ProposalRow->Unreflected == 0.0f,
		FString::Printf(TEXT("the server gets the owner's proposal as the derived struct with the reflected field and without the other: extra %.2f, not reflected %.2f"), ProposalRow ? ProposalRow->Extra : -1.0f, ProposalRow ? ProposalRow->Unreflected : -1.0f));

	AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowActionsTransportSpec::RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::ActRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(*this, MakeFixtureOptions(Context), FSetup());
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float BigKick = 300.0f;

	/** The server's action moves the pawn well before a third client joins. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(ServerWorld) + 25;
	Host.EnqueuePawnAction(Pawn, ServerWorld, AtFrame(MakeRequest(EStyle::Authority, ServerTag, 1.0f, BigKick), Frame));
	TickUntilUpcoming(Fixture, ServerWorld, Frame + 60);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	FNetPhysStateRow ServerBefore;
	FNetPhysStateRow ServerAfter;
	const bool bHasRows = Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, Frame - 1, ENetPhysPass::Last, ServerBefore) && Fixture.GetRecorder().FindState(ServerWorld, Pawn.Index, Frame + 50, ENetPhysPass::Last, ServerAfter);
	const double DistanceMoved = FVector::Dist(ServerBefore.Position, ServerAfter.Position);

	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const FNetPhysPawnActionLog Joiner = Host.GetPawnActionLog(Pawn, JoinerWorld);
	const int32 LastFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const double JoinerError = MeasureErrorToServer(Fixture, JoinerWorld, Pawn, LastFrame - 20, LastFrame);
	LogRows(Fixture, Pawn, Frame);
	LogValue(TEXT("DistanceMovedCm"), DistanceMoved);
	LogValue(TEXT("JoinerErrorCm"), JoinerError);

	Check(TEXT("ACT-N15.1"), bHasRows && DistanceMoved > 20.0 && Count(Owner.Applied, ServerTag, 0, Frame) == 1,
		FString::Printf(TEXT("the action was applied on the server and on the owner before the join and moved the pawn %.2f cm on the server"), DistanceMoved));
	Check(TEXT("ACT-N15.2"), Joiner.bExists && Joiner.Received.Num() == 0 && Joiner.Applied.Num() == 0,
		FString::Printf(TEXT("the joiner is not sent the action that was confirmed before it joined: it got %s and applied %d"), *DescribeRows(Joiner.Received, Frame), Joiner.Applied.Num()));
	/** Ceiling: 1.5 times the 0.059 cm a clean run measured, never raised. */
	const double MaxJoinerError = 0.09;
	Check(TEXT("ACT-N15.3"), JoinerError >= 0.0 && JoinerError <= MaxJoinerError, FString::Printf(TEXT("the joiner has the pawn where the action left it on the server: %.6f cm apart over the last 20 frames, ceiling %.6f"), JoinerError, MaxJoinerError));

	AddToHash(RecorderHash, Joiner.Received, Frame, /*bWithFrames*/ false);
	RecorderHash.Add(Joiner.Applied.Num());
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
