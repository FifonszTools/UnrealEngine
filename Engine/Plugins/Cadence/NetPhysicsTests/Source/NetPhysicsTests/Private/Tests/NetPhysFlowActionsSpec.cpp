// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Actions, routing: which machine applies an action and which sends it, by author style, by the machine that enqueued it and by the thread it was enqueued from. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsSpec, "Flow.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunRouting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld, ENetPhysActionThread Thread);

	/** What one style enqueued on one machine has to give: applies and arrivals per world (server, owner, observer) and whether the applied rows carry a server id. */
	struct FRoute
	{
		int32 Applied[3] = { 0, 0, 0 };
		int32 Received[3] = { 0, 0, 0 };
		bool bServerId = false;
	};
	static FRoute GetExpectedRoute(int32 EnqueueWorld, UE::NetPhysics::Tests::ActRows::EStyle Style);

	static constexpr int32 NumStyles = 5;
	static constexpr int32 FirstTag = 10;
	static constexpr uint32 FirstSourceId = 100;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowActionsSpec)

void FNetPhysFlowActionsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ACT-N01a Routing of the five author styles enqueued on the server from the game thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01a"), ActRows::ServerWorld, ENetPhysActionThread::Game);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N01b Routing of the five author styles enqueued on the server from the physics thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01b"), ActRows::ServerWorld, ENetPhysActionThread::PhysicsProcessInputs);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N01c Routing of the five author styles enqueued on the owner from the game thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01c"), ActRows::OwnerWorld, ENetPhysActionThread::Game);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N01d Routing of the five author styles enqueued on the owner from the physics thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01d"), ActRows::OwnerWorld, ENetPhysActionThread::PhysicsProcessInputs);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N01e Routing of the five author styles enqueued on the observer from the game thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01e"), ActRows::ObserverWorld, ENetPhysActionThread::Game);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("ACT-N01f Routing of the five author styles enqueued on the observer from the physics thread"), [this, Context]()
		{
			RunRouting(Context, TEXT("ACT-N01f"), ActRows::ObserverWorld, ENetPhysActionThread::PhysicsProcessInputs);
		}, ENetPhysHostCapability::Pawn);
	});
}

FNetPhysFlowActionsSpec::FRoute FNetPhysFlowActionsSpec::GetExpectedRoute(int32 EnqueueWorld, UE::NetPhysics::Tests::ActRows::EStyle Style)
{
	using namespace UE::NetPhysics::Tests::ActRows;

	const bool bProposed = Style == EStyle::Proposed || Style == EStyle::ProposedAutonomousOnly;
	const bool bAutonomousOnly = Style == EStyle::PredictedAutonomousOnly || Style == EStyle::ProposedAutonomousOnly;
	FRoute Route;
	if (EnqueueWorld == ServerWorld)
	{
		/** The server confirms whatever it produces and every client gets and applies the confirmed copy. */
		Route.Applied[ServerWorld] = Route.Applied[OwnerWorld] = Route.Applied[ObserverWorld] = 1;
		Route.Received[OwnerWorld] = Route.Received[ObserverWorld] = 1;
		Route.bServerId = true;
	}
	else if (EnqueueWorld == OwnerWorld && Style != EStyle::Authority)
	{
		/** The owner predicts every style but Authority and sends the server a proposal for the proposed ones. */
		Route.Applied[OwnerWorld] = 1;
		Route.Received[ServerWorld] = bProposed ? 1 : 0;
	}
	else if (EnqueueWorld == ObserverWorld && Style != EStyle::Authority && !bAutonomousOnly)
	{
		/** A machine that does not control the pawn predicts the styles that are not for the autonomous side alone and sends nothing. */
		Route.Applied[ObserverWorld] = 1;
	}
	return Route;
}

void FNetPhysFlowActionsSpec::RunRouting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 EnqueueWorld, ENetPhysActionThread Thread)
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

	/** A client's enqueue is immediate. The server's is for a frame far enough ahead that the confirmed copy reaches the clients, which run ahead of the server, before they simulate it. */
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(EnqueueWorld);
	const int32 FramesAhead = EnqueueWorld == ServerWorld ? 25 : 0;
	const bool bOnPhysicsThread = Thread != ENetPhysActionThread::Game;
	for (int32 StyleIndex = 0; StyleIndex < NumStyles; ++StyleIndex)
	{
		FNetPhysActionRequest Request = MakeRequest(static_cast<EStyle>(StyleIndex), FirstTag + StyleIndex, 1.0f + 10.0f * static_cast<float>(StyleIndex));
		Request.SourceId = FirstSourceId + static_cast<uint32>(StyleIndex);
		Request.Thread = Thread;
		if (FramesAhead > 0)
		{
			Request = AtFrame(Request, BaseFrame + FramesAhead + 2 * StyleIndex);
		}
		Host.EnqueuePawnAction(Pawn, EnqueueWorld, Request);
	}
	Fixture.TickPhysicsFrames(60);

	FNetPhysPawnActionLog Logs[3];
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		Logs[WorldIndex] = Host.GetPawnActionLog(Pawn, WorldIndex);
	}
	LogRows(Fixture, Pawn, BaseFrame);

	FString AppliedText;
	FString ReceivedText;
	FString IdText;
	FString FrameText;
	bool bAppliedAsExpected = true;
	bool bReceivedAsExpected = true;
	bool bIdsAsExpected = true;
	bool bFramesAsExpected = true;
	for (int32 StyleIndex = 0; StyleIndex < NumStyles; ++StyleIndex)
	{
		const int32 Tag = FirstTag + StyleIndex;
		const FRoute Route = GetExpectedRoute(EnqueueWorld, static_cast<EStyle>(StyleIndex));
		/** An immediate enqueue lands on the step after it was made; from the physics thread the step it is made on has applied its actions already, so it lands one later. */
		const int32 ExpectedFrame = FramesAhead > 0 ? BaseFrame + FramesAhead + 2 * StyleIndex : BaseFrame + (bOnPhysicsThread ? 1 : 0);
		for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
		{
			const int32 NumApplied = Count(Logs[WorldIndex].Applied, Tag);
			const int32 NumReceived = Count(Logs[WorldIndex].Received, Tag);
			bAppliedAsExpected &= NumApplied == Route.Applied[WorldIndex];
			bReceivedAsExpected &= NumReceived == Route.Received[WorldIndex];
			AppliedText += FString::Printf(TEXT(" %d/%d"), NumApplied, Route.Applied[WorldIndex]);
			ReceivedText += FString::Printf(TEXT(" %d/%d"), NumReceived, Route.Received[WorldIndex]);
			if (const FNetPhysActionRow* Row = Find(Logs[WorldIndex].Applied, Tag))
			{
				bIdsAsExpected &= Route.bServerId ? Row->HasServerId() : Row->ActionId == 0;
				bFramesAsExpected &= Row->ServerFrame == ExpectedFrame && !Row->bIsResim;
				IdText += FString::Printf(TEXT(" %04x"), static_cast<uint32>(Row->ActionId));
				FrameText += FString::Printf(TEXT(" %+d(%+d)"), Row->ServerFrame - BaseFrame, ExpectedFrame - BaseFrame);
			}
			if (const FNetPhysActionRow* Row = Find(Logs[WorldIndex].Received, Tag))
			{
				/** What a client sends the server is a proposal under an id of the client's own; what the server sends is under a server id. */
				bIdsAsExpected &= Row->ActionId != 0 && Row->HasServerId() == (WorldIndex != ServerWorld);
				IdText += FString::Printf(TEXT(" r%04x"), static_cast<uint32>(Row->ActionId));
			}
		}
		AppliedText += TEXT(";");
		ReceivedText += TEXT(";");
		IdText += TEXT(";");
		FrameText += TEXT(";");
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), bAppliedAsExpected, FString::Printf(TEXT("applies as measured/expected on server, owner, observer, per style Authority; Predicted; PredictedAutonomousOnly; Proposed; ProposedAutonomousOnly:%s"), *AppliedText));
	Check(*FString::Printf(TEXT("%s.2"), Id), bReceivedAsExpected, FString::Printf(TEXT("actions that arrived from the network as measured/expected on server, owner, observer, per style:%s"), *ReceivedText));
	Check(*FString::Printf(TEXT("%s.3"), Id), bIdsAsExpected, FString::Printf(TEXT("the server's actions carry a server id on every machine, a client's prediction carries none and its proposal reaches the server under a client id; ids of the applied rows and (r) of the arrivals, per style:%s"), *IdText));
	Check(*FString::Printf(TEXT("%s.4"), Id), bFramesAsExpected, FString::Printf(TEXT("every apply is on a forward step of the frame the enqueue names; frame of the apply (expected), relative to the frame the enqueue was made before, per style:%s"), *FrameText));

	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld) - NumResimsBefore;
	LogValue(TEXT("ClientResims"), NumResims);
	Check(*FString::Printf(TEXT("%s.5"), Id), NumResims == 0, FString::Printf(TEXT("an action that moves nothing causes no resimulation: %d on the clients"), NumResims));

	AddLogsToHash(RecorderHash, Fixture, Pawn, BaseFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
