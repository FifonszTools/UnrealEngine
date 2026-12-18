// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysActRows.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysNpcRows.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawnActions.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSafeTypes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, actions and timestamped forces: on which of its steps a client that steps slower than the server applies what the server stamped with a server frame. The owner and the observer tick on alternate engine frames, so a server frame starts a local frame of one and falls inside a local frame of the other. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioCommandSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The fixture with both clients at ratio 2, the observer ticking on the engine frames the owner does not (checks Setup.*). */
	bool SetUpAlternating(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** Checks Setup.Alternate once the clients are synced: their tick offsets differ modulo 2. */
	bool CheckAlternating();
	/** The pawn with the action handler, at rest on a floor and controlled by the owner; an invalid id when a set-up check failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnActionPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** The first server frame of the local frame of a world that covers a server frame. */
	int32 GetLocalFrameStart(int32 WorldIndex, int32 ServerFrame) const;

	void RunServerActionAtFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunOwnerActionWithDelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-46 for a force or a torque stamped for NumServerFrames consecutive server frames. */
	void RunTimestampedForce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bTorque, int32 NumServerFrames);

	/** FRT-45a and b: the owner proposes an action for its next step and the server's simulation makes the same action, with the same value or with another. */
	void RunProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bRejected);
	/** FRT-45c: the server makes the action only once it has simulated past the proposal's frame, and applies late proposals. */
	void RunLateProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	/** Console variables a case sets for its own length, on top of the fixture's. */
	TArray<UE::NetPhysics::Tests::FNetPhysCVarOverride> ExtraCVars;

	static constexpr int32 Ratio = 2;
	static constexpr int32 OwnerTag = 1;
	static constexpr int32 ServerTag = 2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioCommandSpec)

void FNetPhysFlowFrameRatioCommandSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-44a Server action at a frame, clients at ratio 2"), [this, Context]()
		{
			RunServerActionAtFrame(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-44b Owner action with a delay in seconds, clients at ratio 2"), [this, Context]()
		{
			RunOwnerActionWithDelay(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-45a Owner proposal the server accepts, clients at ratio 2"), [this, Context]()
		{
			RunProposal(Context, TEXT("FRT-45a"), /*bRejected*/ false);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-45b Owner proposal the server rejects, clients at ratio 2"), [this, Context]()
		{
			RunProposal(Context, TEXT("FRT-45b"), /*bRejected*/ true);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-45c Late owner proposal the server applies, clients at ratio 2"), [this, Context]()
		{
			RunLateProposal(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-46a Timestamped force for one server frame, clients at ratio 2"), [this, Context]()
		{
			RunTimestampedForce(Context, TEXT("FRT-46a"), /*bTorque*/ false, 1);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-46b Timestamped force for two consecutive server frames, clients at ratio 2"), [this, Context]()
		{
			RunTimestampedForce(Context, TEXT("FRT-46b"), /*bTorque*/ false, 2);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-46c Timestamped torque for one server frame, clients at ratio 2"), [this, Context]()
		{
			RunTimestampedForce(Context, TEXT("FRT-46c"), /*bTorque*/ true, 1);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowFrameRatioCommandSpec::SetUpAlternating(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Append(ExtraCVars);
	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return false;
	}
	Fixture.SetTickCadencePhase(ObserverWorld, 1);
	return true;
}

bool FNetPhysFlowFrameRatioCommandSpec::CheckAlternating()
{
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 OwnerRemainder = GetOffsetRemainder(Fixture, OwnerClient);
	const int32 ObserverRemainder = GetOffsetRemainder(Fixture, ObserverClient);
	return Check(TEXT("Setup.Alternate"), OwnerRemainder != ObserverRemainder, FString::Printf(TEXT("the owner's tick offset leaves %d modulo 2 and the observer's %d; the case needs them to differ"), OwnerRemainder, ObserverRemainder));
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowFrameRatioCommandSpec::SpawnActionPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return FNetPhysBodyId();
	}
	FNetPhysPawnParams Params;
	Params.OwnerClient = OwnerClient;
	Params.Actions.bEnabled = true;
	const FNetPhysBodyId Pawn = NpcRows::SpawnPawnAndWait(*this, Params);
	if (!Pawn.IsValid() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return FNetPhysBodyId();
	}
	return Pawn;
}

int32 FNetPhysFlowFrameRatioCommandSpec::GetLocalFrameStart(int32 WorldIndex, int32 ServerFrame) const
{
	return Fixture.LocalToServerFrame(WorldIndex, Fixture.ServerToLocalFrame(WorldIndex, ServerFrame));
}

void FNetPhysFlowFrameRatioCommandSpec::RunServerActionAtFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(Context);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 NumResimsBefore[] = { 0, Fixture.GetRecorder().NumResims(OwnerWorld), Fixture.GetRecorder().NumResims(ObserverWorld) };

	/** Two actions a server frame apart, far enough ahead that every client has them before it steps their frames: each starts a local frame of one client and falls inside a local frame of the other. */
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ActionFrames[] = { BaseFrame + 24, BaseFrame + 37 };
	const int32 Tags[] = { 11, 12 };
	for (int32 ActionIndex = 0; ActionIndex < 2; ++ActionIndex)
	{
		FNetPhysActionRequest Request = ActRows::AtFrame(ActRows::MakeRequest(ActRows::EStyle::Authority, Tags[ActionIndex], 1.0f + static_cast<float>(ActionIndex), /*Kick*/ 60.0f), ActionFrames[ActionIndex]);
		Request.SourceId = static_cast<uint32>(1 + ActionIndex);
		Host.EnqueuePawnAction(Pawn, ServerWorld, Request);
	}
	Fixture.TickPhysicsFrames(120);

	const FNetPhysPawnActionLog ServerLog = Host.GetPawnActionLog(Pawn, ServerWorld);
	bool bServerApplied = true;
	for (int32 ActionIndex = 0; ActionIndex < 2; ++ActionIndex)
	{
		bServerApplied &= ActRows::Count(ServerLog.Applied, Tags[ActionIndex]) == 1 && ActRows::Count(ServerLog.Applied, Tags[ActionIndex], 0, ActionFrames[ActionIndex]) == 1;
	}
	Check(TEXT("FRT-44a.1"), bServerApplied, FString::Printf(TEXT("the server applied each action once, on its frame (%+d and %+d); %s"), ActionFrames[0] - BaseFrame, ActionFrames[1] - BaseFrame, *ActRows::DescribeRows(ServerLog.Applied, BaseFrame)));

	int32 NumInsideLocalFrame = 0;
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		const FNetPhysPawnActionLog Log = Host.GetPawnActionLog(Pawn, WorldIndex);
		bool bAppliedOnCoveringFrame = true;
		FString ApplyText;
		for (int32 ActionIndex = 0; ActionIndex < 2; ++ActionIndex)
		{
			const int32 CoveringStart = GetLocalFrameStart(WorldIndex, ActionFrames[ActionIndex]);
			const FNetPhysActionRow* Row = ActRows::Find(Log.Applied, Tags[ActionIndex], 0);
			const int32 NumForward = ActRows::Count(Log.Applied, Tags[ActionIndex], 0);
			bAppliedOnCoveringFrame &= NumForward == 1 && Row != nullptr && Row->ServerFrame == CoveringStart && Row->ServerFrame == Fixture.LocalToServerFrame(WorldIndex, Row->LocalFrame) && Row->DataServerFrame == ActionFrames[ActionIndex];
			NumInsideLocalFrame += ActionFrames[ActionIndex] != CoveringStart ? 1 : 0;
			ApplyText += FString::Printf(TEXT(" [action for frame %+d, %d server frames into a local frame: applied %d times forward, first on frame %+d, stamped %+d]"), ActionFrames[ActionIndex] - BaseFrame, ActionFrames[ActionIndex] - CoveringStart, NumForward,
				Row ? Row->ServerFrame - BaseFrame : -1000, Row ? Row->DataServerFrame - BaseFrame : -1000);
			LogValue(*FString::Printf(TEXT("%sAppliedBeforeActionFrame%d"), ClientName, ActionIndex), Row ? ActionFrames[ActionIndex] - Row->ServerFrame : -1000);
		}
		Check(*FString::Printf(TEXT("FRT-44a.2.%s"), ClientName), bAppliedOnCoveringFrame,
			FString::Printf(TEXT("the %s applied each action once in a forward step, on the first server frame of the local frame that covers the action's server frame:%s"), ClientName, *ApplyText));

		const int32 NumResims = Fixture.GetRecorder().NumResims(WorldIndex) - NumResimsBefore[WorldIndex];
		int32 NumRestFrames = 0;
		const double RestErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ClientIndex, Pawn.Index, 10, NumRestFrames);
		LogValue(*FString::Printf(TEXT("%sResims"), ClientName), NumResims);
		LogValue(*FString::Printf(TEXT("%sRestErrorCm"), ClientName), RestErrorCm);
		Check(*FString::Printf(TEXT("FRT-44a.3.%s"), ClientName), NumRestFrames == 10 && RestErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("after both kicks the %s has the pawn at most %.4f cm from the server's on its last %d local frames, having resimulated %d times; at most %.1f cm expected at rest"), ClientName, RestErrorCm, NumRestFrames, NumResims, RestRule::RestCm));
	}
	Check(TEXT("FRT-44a.Script"), NumInsideLocalFrame == 2, FString::Printf(TEXT("of the 4 pairs of action and client, %d have the action's server frame inside a local frame (2 expected: each action once)"), NumInsideLocalFrame));

	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, BaseFrame);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseFrame);
}

void FNetPhysFlowFrameRatioCommandSpec::RunOwnerActionWithDelay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(Context);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner's game code predicts an action half a second ahead; the fixture runs the call as code of the owner's machine. */
	const float DelaySeconds = 0.5f;
	const int32 Tag = 21;
	const int32 EnqueueFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysActionRequest Request = ActRows::MakeRequest(ActRows::EStyle::Predicted, Tag);
	Request.Timing = ENetPhysActionTiming::Delay;
	Request.DelaySeconds = DelaySeconds;
	Fixture.RunAsWorld(OwnerWorld, [&Host, Pawn, &Request]()
	{
		Host.EnqueuePawnAction(Pawn, FrameRatioRows::OwnerWorld, Request);
	});
	Fixture.TickPhysicsFrames(90);

	/** The delay is whole steps of the machine that enqueues: 8 steps of a fifteenth of a second for half a second. */
	const int32 DelayLocalFrames = FMath::CeilToInt32(DelaySeconds / Fixture.GetWorldStepSeconds(OwnerWorld));
	const int32 ExpectedFrame = EnqueueFrame + DelayLocalFrames * Ratio;
	const FNetPhysPawnActionLog OwnerLog = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysActionRow* OwnerRow = ActRows::Find(OwnerLog.Applied, Tag, 0);
	LogValue(TEXT("DelayLocalFrames"), DelayLocalFrames);
	LogValue(TEXT("OwnerAppliedAfterEnqueueFrames"), OwnerRow ? OwnerRow->ServerFrame - EnqueueFrame : -1000);

	Check(TEXT("FRT-44b.1"), ActRows::Count(OwnerLog.Applied, Tag, 0) == 1 && OwnerRow != nullptr && OwnerRow->ServerFrame == ExpectedFrame && OwnerRow->DataServerFrame == ExpectedFrame,
		FString::Printf(TEXT("the owner applied the action delayed by %.2f s, %d of its steps, once in a forward step, on server frame %+d from the enqueue (stamped %+d); expected %+d, the first server frame of its local frame %d steps on; %s"),
			DelaySeconds, DelayLocalFrames, OwnerRow ? OwnerRow->ServerFrame - EnqueueFrame : -1000, OwnerRow ? OwnerRow->DataServerFrame - EnqueueFrame : -1000, ExpectedFrame - EnqueueFrame, DelayLocalFrames, *ActRows::DescribeRows(OwnerLog.Applied, EnqueueFrame)));
	/** A predicted action is the owner's own: the server performs its own and is not sent this one, so the frame the owner stamps it with is all there is to judge. */
	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, EnqueueFrame);
}

void FNetPhysFlowFrameRatioCommandSpec::RunProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bRejected)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const FNetPhysBodyId Pawn = SpawnActionPawn(Context);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const float OwnerValue = 1.0f;
	const float ServerValue = bRejected ? 5.0f : 1.3f;

	/** The owner proposes for its next step, whose first server frame is the frame the proposal is stamped with; the server's simulation makes the action on that server frame. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const FNetPhysActionRequest OwnerRequest = ActRows::MakeRequest(ActRows::EStyle::Proposed, OwnerTag, OwnerValue);
	Fixture.RunAsWorld(OwnerWorld, [&Host, Pawn, &OwnerRequest]()
	{
		Host.EnqueuePawnAction(Pawn, FrameRatioRows::OwnerWorld, OwnerRequest);
	});
	FNetPhysActionRequest ServerRequest = ActRows::ProducedBySimulation(ActRows::MakeRequest(ActRows::EStyle::Proposed, ServerTag, ServerValue), Frame);
	ServerRequest.SourceId = 1;
	Host.EnqueuePawnAction(Pawn, ServerWorld, ServerRequest);
	Fixture.TickPhysicsFrames(60);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	ActRows::LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;
	LogValue(TEXT("OwnerResims"), Owner.NumResims);

	Check(*ActRows::CheckId(Id, 1), Server.Received.Num() == 1 && ProposalId != 0 && !Server.Received[0].HasServerId() && Server.Received[0].DataServerFrame == Frame,
		FString::Printf(TEXT("the server got the owner's proposal stamped with the first server frame of the owner's local frame, under an id of the client's; %s"), *ActRows::DescribeRows(Server.Received, Frame)));

	const bool bOneOnFrame = Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == Frame;
	const FNetPhysActionRow Applied = Server.Applied.Num() > 0 ? Server.Applied[0] : FNetPhysActionRow();
	const bool bAsExpected = bRejected ? (Applied.Tag == ServerTag && Applied.Value == ServerValue && Applied.ActionId == ProposalId) : (Applied.Tag == OwnerTag && Applied.Value == OwnerValue && Applied.ActionId == ProposalId);
	Check(*ActRows::CheckId(Id, 2), bOneOnFrame && bAsExpected, FString::Printf(TEXT("the server applies one action on the frame: %s; %s"), bRejected ? TEXT("its own payload under the client's id") : TEXT("the client's payload under the client's id"), *ActRows::DescribeRows(Server.Applied, Frame)));

	const bool bClientsGotIt = Owner.Received.Num() == 1 && Observer.Received.Num() == 1 && Owner.Received[0].ActionId == Applied.ActionId && Observer.Received[0].ActionId == Applied.ActionId
		&& Owner.Received[0].Tag == Applied.Tag && Observer.Received[0].Tag == Applied.Tag && Owner.Received[0].Value == Applied.Value && Owner.Received[0].DataServerFrame == Frame;
	Check(*ActRows::CheckId(Id, 3), bClientsGotIt, FString::Printf(TEXT("both clients get the confirmed action as the server applied it; owner got %s; observer got %s"), *ActRows::DescribeRows(Owner.Received, Frame), *ActRows::DescribeRows(Observer.Received, Frame)));
	/** A proposal the server takes is the action the owner predicted, so nothing resimulates. Another value is not: the owner resimulates from the frame once and applies the server's action in it. */
	const int32 NumExpectedResims = bRejected ? 1 : 0;
	Check(*ActRows::CheckId(Id, 4), Owner.Applied.Num() == 1 + NumExpectedResims && ActRows::Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && Owner.NumResims == NumExpectedResims && (NumExpectedResims == 0 || ActRows::Count(Owner.Applied, Applied.Tag, 1, Frame) == 1),
		FString::Printf(TEXT("the owner applied its prediction once on the forward step of that local frame and resimulated %d times (%d expected: a confirmed action that is not the predicted one is applied once in a resimulation from its frame); %s"), Owner.NumResims, NumExpectedResims, *ActRows::DescribeRows(Owner.Applied, Frame)));

	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowFrameRatioCommandSpec::RunLateProposal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	TGuardValue<TArray<FNetPhysCVarOverride>> CVarGuard(ExtraCVars, TArray<FNetPhysCVarOverride>({ FNetPhysCVarOverride{ TEXT("np2.Resim.NetworkedActions.ServerApplyLateProposals"), TEXT("1") } }));
	const FNetPhysBodyId Pawn = SpawnActionPawn(Context);
	if (!Pawn.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** The owner proposes for its next step; the server makes the action for that frame only once it has simulated three frames past it, as it would for an input that came late. */
	const int32 Frame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const FNetPhysActionRequest OwnerRequest = ActRows::MakeRequest(ActRows::EStyle::Proposed, OwnerTag);
	Fixture.RunAsWorld(OwnerWorld, [&Host, Pawn, &OwnerRequest]()
	{
		Host.EnqueuePawnAction(Pawn, FrameRatioRows::OwnerWorld, OwnerRequest);
	});
	ActRows::TickUntilUpcoming(Fixture, ServerWorld, Frame + 3);
	const int32 NumProposalsAtServer = Host.GetPawnActionLog(Pawn, ServerWorld).Received.Num();
	const int32 ServerFrameAtEnqueue = Fixture.GetUpcomingServerFrame(ServerWorld);
	Host.EnqueuePawnAction(Pawn, ServerWorld, ActRows::AtFrame(ActRows::MakeRequest(ActRows::EStyle::Proposed, ServerTag), Frame));
	Fixture.TickPhysicsFrames(60);

	const FNetPhysPawnActionLog Server = Host.GetPawnActionLog(Pawn, ServerWorld);
	const FNetPhysPawnActionLog Owner = Host.GetPawnActionLog(Pawn, OwnerWorld);
	const FNetPhysPawnActionLog Observer = Host.GetPawnActionLog(Pawn, ObserverWorld);
	ActRows::LogRows(Fixture, Pawn, Frame);
	const uint16 ProposalId = Server.Received.Num() > 0 ? Server.Received[0].ActionId : 0;
	const int32 ConfirmedLocalFrameStart = GetLocalFrameStart(OwnerWorld, ServerFrameAtEnqueue);
	LogValue(TEXT("ServerFrameAtEnqueue"), ServerFrameAtEnqueue - Frame);
	LogValue(TEXT("ConfirmedFramesIntoOwnerLocalFrame"), ServerFrameAtEnqueue - ConfirmedLocalFrameStart);
	LogValue(TEXT("OwnerResims"), Owner.NumResims);

	Check(TEXT("FRT-45c.1"), NumProposalsAtServer == 1 && ServerFrameAtEnqueue >= Frame + 3, FString::Printf(TEXT("the server had the proposal and had simulated past its frame (next frame %+d) when it made the action; %d proposals"), ServerFrameAtEnqueue - Frame, NumProposalsAtServer));
	Check(TEXT("FRT-45c.2"), Server.Applied.Num() == 1 && Server.Applied[0].ServerFrame == ServerFrameAtEnqueue && Server.Applied[0].Tag == OwnerTag && Server.Applied[0].ActionId == ProposalId,
		FString::Printf(TEXT("the server applies the accepted proposal on its next frame (%+d); %s"), ServerFrameAtEnqueue - Frame, *ActRows::DescribeRows(Server.Applied, Frame)));
	const bool bClientsGotOne = Owner.Received.Num() == 1 && Observer.Received.Num() == 1 && Owner.Received[0].ActionId == ProposalId && Owner.Received[0].Tag == OwnerTag;
	Check(TEXT("FRT-45c.3"), bClientsGotOne && Owner.Received[0].DataServerFrame == ServerFrameAtEnqueue && Observer.Received[0].DataServerFrame == ServerFrameAtEnqueue,
		FString::Printf(TEXT("the clients get the confirmation stamped with the frame the server applied it on (%+d), not the proposal's; owner got %s; observer got %s"), ServerFrameAtEnqueue - Frame, *ActRows::DescribeRows(Owner.Received, Frame), *ActRows::DescribeRows(Observer.Received, Frame)));

	/** On the owner the confirmed frame maps back to the local frame that covers it: whatever a resimulation applies of the action, it applies there, once per pass. */
	int32 NumResimApplies = 0;
	int32 NumResimAppliesOffConfirmedFrame = 0;
	for (const FNetPhysActionRow& Row : Owner.Applied)
	{
		if (Row.Tag == OwnerTag && Row.Pass > 0)
		{
			++NumResimApplies;
			NumResimAppliesOffConfirmedFrame += Row.ServerFrame == ConfirmedLocalFrameStart ? 0 : 1;
		}
	}
	LogValue(TEXT("OwnerResimApplies"), NumResimApplies);
	Check(TEXT("FRT-45c.4"), ActRows::Count(Owner.Applied, OwnerTag, 0) == 1 && ActRows::Count(Owner.Applied, OwnerTag, 0, Frame) == 1 && NumResimApplies <= Owner.NumResims && NumResimAppliesOffConfirmedFrame == 0,
		FString::Printf(TEXT("the owner applied its prediction once on a forward step, on the proposal's frame, and in its %d resimulations applied the action %d times, %d of them not on the first server frame of the local frame that covers the confirmed frame (%+d); expected at most once per resimulation and none off that frame; %s"),
			Owner.NumResims, NumResimApplies, NumResimAppliesOffConfirmedFrame, ConfirmedLocalFrameStart - Frame, *ActRows::DescribeRows(Owner.Applied, Frame)));

	ActRows::AddLogsToHash(RecorderHash, Fixture, Pawn, Frame);
}

void FNetPhysFlowFrameRatioCommandSpec::RunTimestampedForce(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bTorque, int32 NumServerFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpAlternating(Context))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.PrepareBodyCommands();
	/** A body nothing else acts on: what the force gives it stays. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.AngularDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !CheckAlternating() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);

	/** Stamped far enough ahead that every client has the command before it steps the frame. */
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 ForceFrame = BaseFrame + 24;
	const FVector Acceleration = bTorque ? FVector(0.0, 0.0, 3.0) : FVector(300.0, 0.0, 0.0);
	const double StepChange = (bTorque ? Acceleration.Z : Acceleration.X) * static_cast<double>(Fixture.GetStepSeconds());
	for (int32 FrameIndex = 0; FrameIndex < NumServerFrames; ++FrameIndex)
	{
		FNetPhysBodyCommand Command;
		Command.ServerFrame = ForceFrame + FrameIndex;
		if (bTorque)
		{
			Command.Torque = Acceleration;
		}
		else
		{
			Command.Force = Acceleration;
		}
		Host.SendBodyCommand(Body, Command);
	}
	Fixture.TickPhysicsFrames(90);

	/** The velocity a world has the body at as the step of a server frame begins: along X for a force, about Z for a torque. */
	auto GetSpeedAt = [&Recorder, Body, bTorque](int32 WorldIndex, int32 ServerFrame, double& OutSpeed)
	{
		FNetPhysStateRow Row;
		if (!Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, Row))
		{
			return false;
		}
		OutSpeed = bTorque ? Row.AngularVelocity.Z : Row.LinearVelocity.X;
		return true;
	};
	const double Tolerance = 0.001 * FMath::Abs(StepChange);

	/** The server: one step's worth of change per stamped frame, on that frame's step. */
	bool bServerAsExpected = true;
	FString ServerText;
	for (int32 FrameIndex = -1; FrameIndex <= NumServerFrames; ++FrameIndex)
	{
		double SpeedBefore = 0.0;
		double SpeedAfter = 0.0;
		const bool bHasRows = GetSpeedAt(ServerWorld, ForceFrame + FrameIndex, SpeedBefore) && GetSpeedAt(ServerWorld, ForceFrame + FrameIndex + 1, SpeedAfter);
		const double Expected = (FrameIndex >= 0 && FrameIndex < NumServerFrames) ? StepChange : 0.0;
		bServerAsExpected &= bHasRows && FMath::Abs(SpeedAfter - SpeedBefore - Expected) <= Tolerance;
		ServerText += FString::Printf(TEXT(" [frame %+d: %.5f]"), FrameIndex, SpeedAfter - SpeedBefore);
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), bServerAsExpected, FString::Printf(TEXT("the server's step of each stamped frame changes the body's velocity by %.5f and the steps before and after by nothing:%s"), StepChange, *ServerText));

	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		/** Per local step from the one before the first stamped frame's to the one after the last's: what the step changed, and what the stamped frames it covers give the server. */
		const int32 FirstStart = GetLocalFrameStart(WorldIndex, ForceFrame) - Ratio;
		const int32 LastStart = GetLocalFrameStart(WorldIndex, ForceFrame + NumServerFrames - 1) + Ratio;
		bool bClientAsExpected = true;
		double TotalChange = 0.0;
		FString ClientText;
		for (int32 StartFrame = FirstStart; StartFrame <= LastStart; StartFrame += Ratio)
		{
			double SpeedBefore = 0.0;
			double SpeedAfter = 0.0;
			const bool bHasRows = GetSpeedAt(WorldIndex, StartFrame, SpeedBefore) && GetSpeedAt(WorldIndex, StartFrame + Ratio, SpeedAfter);
			const int32 NumStampedFramesCovered = FMath::Max(0, FMath::Min(StartFrame + Ratio, ForceFrame + NumServerFrames) - FMath::Max(StartFrame, ForceFrame));
			const double Expected = StepChange * NumStampedFramesCovered;
			bClientAsExpected &= bHasRows && FMath::Abs(SpeedAfter - SpeedBefore - Expected) <= Tolerance;
			TotalChange += SpeedAfter - SpeedBefore;
			ClientText += FString::Printf(TEXT(" [local step from frame %+d: %.5f, %d stamped frames covered]"), StartFrame - ForceFrame, SpeedAfter - SpeedBefore, NumStampedFramesCovered);
		}
		LogValue(*FString::Printf(TEXT("%sVelocityChange"), ClientName), TotalChange);
		LogValue(*FString::Printf(TEXT("%sForceFramesIntoLocalFrame"), ClientName), ForceFrame - GetLocalFrameStart(WorldIndex, ForceFrame));
		Check(*FString::Printf(TEXT("%s.2.%s"), Id, ClientName), bClientAsExpected,
			FString::Printf(TEXT("on the %s each local step changes the body's velocity by %.5f per stamped server frame it covers, %.5f in all (the server's %.5f expected), and the steps around them by nothing:%s"),
				ClientName, StepChange, TotalChange, StepChange * NumServerFrames, *ClientText));
	}

	const int32 NumResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 10, NumOwnerFrames);
	const double ObserverErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ObserverClient, Body.Index, 10, NumObserverFrames);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	/** The 2 cm of the rest rule: a body nothing acts on any more is predicted as exactly as one at rest. */
	Check(*FString::Printf(TEXT("%s.3"), Id), NumResims == 0 && NumOwnerFrames == 10 && NumObserverFrames == 10 && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("owner and observer resimulated %d times (none expected) and have the body at most %.4f cm and %.4f cm from the server's on their last 10 local frames; at most %.1f cm expected"), NumResims, OwnerErrorCm, ObserverErrorCm, RestRule::RestCm));

	Recorder.AddRowsToHash(RecorderHash, BaseFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
