// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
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

/** Flow.FrameRatio, states, targets and resimulation: what a client that steps slower than the server corrects, from which of its frames, and what it agrees on afterwards. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioResimSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	enum class EScene : uint8
	{
		/** A box at rest on the floor. */
		Rest,
		/** A box that falls freely, far above the floor, for the whole case. */
		FreeFall,
		/** A box on the floor a script pushes along it on every machine. */
		Push,
	};

	/** The fixture with both clients at Ratio and a floor (checks Setup.*). */
	bool SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, int32 Ratio);
	/** Resimulations of the owner's and of the observer's solver so far. */
	int32 GetNumResims() const;
	/** Checks Id: the body is within the rest rule's distance of the server's on each client's last 10 local frames. */
	void CheckRest(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body);

	void RunStateCompare(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-41a with resimulation as given; its control runs it with p.Resim.ForceSkipResim 1. */
	void RunOneForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed);
	void RunPositionThreshold(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunConstantVelocity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** FRT-27 for one scene and ratio. PinnedResims is what owner and observer together resimulate over the script; 0 for the rest scene. */
	void RunNoDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EScene Scene, int32 Ratio, int32 PinnedResims);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioResimSpec)

void FNetPhysFlowFrameRatioResimSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-22 Custom state wrong on the owner at ratio 2, compare-state on"), [this, Context]()
		{
			RunStateCompare(Context);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("FRT-41a One forced divergence at ratio 2"), [this, Context]()
		{
			RunOneForcedDivergence(Context, /*bResimAllowed*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("FRT-41a"), { TEXT("FRT-41a.1"), TEXT("FRT-41a.3") }, [this, Context]()
		{
			RunOneForcedDivergence(Context, /*bResimAllowed*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-41b Position threshold at ratio 2"), [this, Context]()
		{
			RunPositionThreshold(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-26 Constant velocity at ratio 2, a target every server frame"), [this, Context]()
		{
			RunConstantVelocity(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27a No divergence at ratio 2: rest"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27a"), EScene::Rest, 2, 0);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27b No divergence at ratio 3: rest"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27b"), EScene::Rest, 3, 0);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27c No divergence at ratio 4: rest"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27c"), EScene::Rest, 4, 0);
		}, ENetPhysHostCapability::Body);

		/** Characterization for the six cases below: the resimulations of owner and observer together over the script, as the first clean run had them. A fall is 5 s long, a push 3 s. */
		Case(TEXT("FRT-27d No divergence at ratio 2: free fall"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27d"), EScene::FreeFall, 2, 14);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27e No divergence at ratio 3: free fall"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27e"), EScene::FreeFall, 3, 26);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27f No divergence at ratio 4: free fall"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27f"), EScene::FreeFall, 4, 36);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27g No divergence at ratio 2: push"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27g"), EScene::Push, 2, 2);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27h No divergence at ratio 3: push"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27h"), EScene::Push, 3, 2);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("FRT-27i No divergence at ratio 4: push"), [this, Context]()
		{
			RunNoDivergence(Context, TEXT("FRT-27i"), EScene::Push, 4, 6);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowFrameRatioResimSpec::SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, int32 Ratio)
{
	using namespace UE::NetPhysics::Tests;

	if (!FrameRatioRows::SetUp(*this, Options, Ratio, Ratio))
	{
		return false;
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

int32 FNetPhysFlowFrameRatioResimSpec::GetNumResims() const
{
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	return Fixture.GetRecorder().NumResims(OwnerWorld) + Fixture.GetRecorder().NumResims(ObserverWorld);
}

void FNetPhysFlowFrameRatioResimSpec::CheckRest(const TCHAR* Id, UE::NetPhysics::Tests::FNetPhysBodyId Body)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 NumLocalFrames = 10;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, NumLocalFrames, NumOwnerFrames);
	const double ObserverErrorCm = MeasureErrorOnLastLocalFrames(Fixture, ObserverClient, Body.Index, NumLocalFrames, NumObserverFrames);
	LogValue(TEXT("OwnerRestErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverRestErrorCm"), ObserverErrorCm);
	Check(Id, NumOwnerFrames == NumLocalFrames && NumObserverFrames == NumLocalFrames && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("on its last %d local frames the owner has the body at most %.4f cm from the server's at the same server frame (%d frames compared) and the observer %.4f cm (%d frames compared); at most %.1f cm expected of a body at rest"),
			NumLocalFrames, OwnerErrorCm, NumOwnerFrames, ObserverErrorCm, NumObserverFrames, RestRule::RestCm));
}

void FNetPhysFlowFrameRatioResimSpec::RunStateCompare(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 Ratio = 2;
	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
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
	/** The charge grows by one per step that drives, so a machine that steps half as often would be behind until it is full: it starts full on every machine. */
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetPawnCharge(Pawn, WorldIndex, FNetPhysTestDriveAsync::MaxCharge);
	}
	/** One steady move, too weak to beat the floor's friction: the pawn stays where it is, so nothing but the state asks for a resimulation. */
	Host.SetPawnMoveInput(Pawn, FVector2D(0.2, 0.0));
	Fixture.TickFrames(90);

	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	const int32 WrongFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const float WrongCharge = 5.0f;
	Host.SetPawnCharge(Pawn, OwnerWorld, WrongCharge);
	Fixture.TickFrames(80);
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(ServerWorld) - 1;
	const int32 NumResims = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = NumResims > 0 ? Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore) : FNetPhysResimRow();
	const int32 StartRemainder = NumResims > 0 ? Modulo(Resim.StartServerFrame - Fixture.GetTickOffset(OwnerWorld), Ratio) : 0;
	LogValue(TEXT("ResimsBeforeWrongState"), NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("ResimStartMinusWrongFrame"), NumResims > 0 ? Resim.StartServerFrame - WrongFrame : 0);
	Check(TEXT("FRT-22.1"), NumResims == 1 && Resim.StartServerFrame > WrongFrame && StartRemainder == 0,
		FString::Printf(TEXT("after its charge was set wrong on server frame %d the owner resimulated %d times, the first from server frame %d, %d server frames into a local frame; expected one resimulation, from the start of a local frame after the wrong one"),
			WrongFrame, NumResims, Resim.StartServerFrame, StartRemainder));

	/** The states the owner predicted against the server's states of the server frames that start its local frames: the server's from the resimulation on. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, ServerWorld);
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TMap<int32, float> ServerStates = NpcFlow::GetStateValuesByStamp(ServerRows);
	TMap<int32, float> OwnerLastStates;
	for (const FNetPhysPawnCallbackRow& Row : OwnerRows)
	{
		if (Row.Kind == ENetPhysPawnCallback::BuildState)
		{
			OwnerLastStates.Add(Row.DataServerFrame, Row.Value);
		}
	}
	const int32 FirstFrameAfter = NumResims > 0 ? Resim.StartServerFrame + 1 : WrongFrame + 1;
	int32 NumCompared = 0;
	int32 NumDifferent = 0;
	int32 NumOwnerStatesOffStart = 0;
	for (int32 Frame = FirstFrameAfter; Frame <= ToFrame; ++Frame)
	{
		const float* ServerState = ServerStates.Find(Frame);
		const float* OwnerState = OwnerLastStates.Find(Frame);
		if (OwnerState != nullptr)
		{
			NumOwnerStatesOffStart += Modulo(Frame - Fixture.GetTickOffset(OwnerWorld), Ratio) != 0 ? 1 : 0;
		}
		if (ServerState != nullptr && OwnerState != nullptr)
		{
			++NumCompared;
			NumDifferent += *ServerState != *OwnerState ? 1 : 0;
		}
	}
	LogValue(TEXT("StatesCompared"), NumCompared);
	LogValue(TEXT("StatesDifferent"), NumDifferent);
	Check(TEXT("FRT-22.2"), NumCompared > 10 && NumDifferent == 0 && NumOwnerStatesOffStart == 0,
		FString::Printf(TEXT("of the %d server frames from %d to %d that both the owner and the server built a state for, the owner's state differs from the server's on %d, and %d states of the owner are stamped with a server frame that does not start a local frame; expected the server's state on every one and none off a frame start"),
			NumCompared, FirstFrameAfter, ToFrame, NumDifferent, NumOwnerStatesOffStart));

	/** The owner's state history: a received state on each of the last local frames a state arrived for, stamped with the server frame that starts the local frame. */
	const int32 LatestReceivedFrame = Host.GetPawnFlowStatus(Pawn, OwnerWorld).LatestReceivedStateServerFrame;
	const int32 NumLocalFramesRead = 5;
	int32 NumReceivedOnStart = 0;
	FString EntryText;
	for (int32 Index = 0; Index < NumLocalFramesRead; ++Index)
	{
		const int32 StartFrame = LatestReceivedFrame - Index * Ratio;
		const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ true, StartFrame);
		const FNetPhysPawnHistoryEntry EntryOfNextServerFrame = Host.GetPawnHistoryEntry(Pawn, OwnerWorld, /*bStateHistory*/ true, StartFrame + 1);
		const bool bReceivedOnStart = Entry.bIsValid && (Entry.Flags & NpcFlow::ReceivedFlag) != 0 && Entry.DataServerFrame == StartFrame && EntryOfNextServerFrame.DataServerFrame == StartFrame;
		NumReceivedOnStart += bReceivedOnStart ? 1 : 0;
		EntryText += FString::Printf(TEXT(" [frame %d: valid %d flags %d stamp %d]"), StartFrame, Entry.bIsValid ? 1 : 0, static_cast<int32>(Entry.Flags), Entry.DataServerFrame);
	}
	const int32 LatestRemainder = Modulo(LatestReceivedFrame - Fixture.GetTickOffset(OwnerWorld), Ratio);
	Check(TEXT("FRT-22.3"), LatestReceivedFrame != INDEX_NONE && LatestRemainder == 0 && NumReceivedOnStart == NumLocalFramesRead,
		FString::Printf(TEXT("the owner's latest received state is of server frame %d, %d server frames into a local frame, and %d of its last %d local frames hold a received state stamped with their first server frame; expected the start of a local frame and all of them:%s"),
			LatestReceivedFrame, LatestRemainder, NumReceivedOnStart, NumLocalFramesRead, *EntryText));

	RecorderHash.Add(NumResims);
	RecorderHash.Add(NumResims > 0 ? Resim.StartServerFrame - WrongFrame : 0);
	RecorderHash.Add(NumCompared);
	RecorderHash.Add(NumDifferent);
	RecorderHash.Add(NumReceivedOnStart);
}

void FNetPhysFlowFrameRatioResimSpec::RunOneForcedDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 Ratio = 2;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bResimAllowed)
	{
		Options.CVars.Add({ TEXT("p.Resim.ForceSkipResim"), TEXT("1") });
	}
	if (!SetUpWithFloor(Options, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);

	/** The owner's next step is the first to start from the moved body. */
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResimsBefore"), NumOwnerResimsBefore);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	Check(TEXT("FRT-41a.1"), NumOwnerResims == 1 && NumObserverResims == 0, FString::Printf(TEXT("the owner resimulated %d times (one expected) and the observer %d times (none expected)"), NumOwnerResims, NumObserverResims));

	if (NumOwnerResims >= 1)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumOwnerResimsBefore);
		const int32 StartAfterDisplace = Resim.StartServerFrame - DisplaceFrame;
		LogValue(TEXT("ResimStartAfterDisplaceFrames"), StartAfterDisplace);
		LogValue(TEXT("ResimSteps"), Resim.NumSteps);
		/** The first server state stamped at or after the displaced local frame is the first the owner's history disagrees with; states arrive every server frame, so it is of the displaced local frame or the one after. */
		const bool bStartsAtFirstTarget = StartAfterDisplace == 0 || StartAfterDisplace == Ratio;
		const bool bEndsAtHead = Resim.HeadLocalFrame != INDEX_NONE && Resim.NumSteps >= 1 && Resim.StartLocalFrame + Resim.NumSteps == Resim.HeadLocalFrame;
		Check(TEXT("FRT-41a.2"), bStartsAtFirstTarget && bEndsAtHead, FString::Printf(TEXT("the resimulation starts %d server frames after the displaced local frame (0 or %d expected: the start of that local frame or of the next), runs %d steps and ends at local frame %d (start %d plus steps expected)"),
			StartAfterDisplace, Ratio, Resim.NumSteps, Resim.HeadLocalFrame, Resim.StartLocalFrame));
	}

	CheckRest(TEXT("FRT-41a.3"), Body);

	FNetPhysBodyStatus Status;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, Status);
	Check(TEXT("FRT-41a.4"), bHasStatus && Status.bHasReplicationTarget && Status.LastResult == EPhysicsReplicationTargetResult::Applied, FString::Printf(TEXT("the body's last replication result on the owner is Applied (target %d, result %d)"), Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));

	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
}

void FNetPhysFlowFrameRatioResimSpec::RunPositionThreshold(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	/** Only the position check runs, so a divergence under the threshold stays for as long as the case looks. */
	const int32 Ratio = 2;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	FPhysicsReplicationResimulationSettings& Settings = Options.PhysicsSettings.PhysicsPrediction.ResimulationSettings;
	Settings.bEnableResimulationErrorPositionThreshold = true;
	Settings.bEnableResimulationErrorRotationThreshold = false;
	Settings.bEnableResimulationErrorLinearVelocityThreshold = false;
	Settings.bEnableResimulationErrorAngularVelocityThreshold = false;
	const double ThresholdCm = Settings.ResimulationErrorPositionThreshold;
	if (!SetUpWithFloor(Options, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** A body that floats at rest keeps whatever pose it is given. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(60))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 PerturbFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);

	/** Half a centimetre under the threshold, then one more: half a centimetre over it. */
	const double Margin = 0.5;
	FNetPhysPerturbation Under;
	Under.Position = FVector(ThresholdCm - Margin, 0.0, 0.0);
	Fixture.PerturbOnClient(Body, OwnerClient, Under);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsUnder = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	int32 NumFramesUnder = 0;
	const double DifferenceUnder = MeasureErrorOnLastLocalFrames(Fixture, OwnerClient, Body.Index, 5, NumFramesUnder);
	LogValue(TEXT("ResimsUnder"), NumResimsUnder);
	LogValue(TEXT("DifferenceUnder"), DifferenceUnder);
	Check(TEXT("FRT-41b.1"), NumResimsUnder == 0 && NumFramesUnder == 5 && FMath::Abs(DifferenceUnder - (ThresholdCm - Margin)) <= 0.1,
		FString::Printf(TEXT("the owner resimulated %d times in 60 server frames with the body %.3f cm off the server's, under the threshold of %.1f cm (no resimulation and a difference of %.1f cm expected)"), NumResimsUnder, DifferenceUnder, ThresholdCm, ThresholdCm - Margin));

	FNetPhysPerturbation Step;
	Step.Position = FVector(2.0 * Margin, 0.0, 0.0);
	Fixture.PerturbOnClient(Body, OwnerClient, Step);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsOver = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore - NumResimsUnder;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("ResimsOver"), NumResimsOver);
	Check(TEXT("FRT-41b.2"), NumResimsOver == 1 && NumObserverResims == 0,
		FString::Printf(TEXT("the owner resimulated %d times in 90 server frames once the body was %.1f cm off, over the threshold of %.1f cm (one expected); the observer, which nothing moved, %d times (none expected)"), NumResimsOver, ThresholdCm + Margin, ThresholdCm, NumObserverResims));

	CheckRest(TEXT("FRT-41b.3"), Body);
	Recorder.AddRowsToHash(RecorderHash, PerturbFrame);
}

void FNetPhysFlowFrameRatioResimSpec::RunConstantVelocity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	const int32 Ratio = 2;
	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Nothing acts on the body: it keeps the velocity the server gives it, and a step of any length moves it along the same line. */
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 500.0);
	BodyParams.bEnableGravity = false;
	BodyParams.LinearDamping = 0.0f;
	BodyParams.LinearVelocity = FVector(173.0, 41.0, 0.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = GetNumResims();
	Fixture.ResetStatusSummaries();
	const int32 NumServerFrames = 900;
	Fixture.TickPhysicsFrames(NumServerFrames);
	const int32 NumResims = GetNumResims() - NumResimsBefore;
	LogValue(TEXT("ResimsBefore"), NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);
	Check(TEXT("FRT-26.1"), NumResims == 0, FString::Printf(TEXT("owner and observer resimulated %d times in %d server frames of a body at constant velocity, expected none"), NumResims, NumServerFrames));

	const uint32 AppliedBit = 1u << static_cast<uint32>(EPhysicsReplicationTargetResult::Applied);
	const uint32 ResimulationBit = FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation);
	const FNetPhysBodyStatusSummary OwnerSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	const FNetPhysBodyStatusSummary ObserverSummary = Fixture.GetStatusSummary(Body, ObserverClient);
	Check(TEXT("FRT-26.2"), OwnerSummary.NumPollsWithTarget > 0 && OwnerSummary.ResultsSeen == AppliedBit && OwnerSummary.EffectiveModesSeen == ResimulationBit
			&& ObserverSummary.NumPollsWithTarget > 0 && ObserverSummary.ResultsSeen == AppliedBit && ObserverSummary.EffectiveModesSeen == ResimulationBit,
		FString::Printf(TEXT("over the case the body's replication result was Applied and its mode Resimulation whenever it had a target: owner %d polls with a target, results seen 0x%x, modes seen 0x%x; observer %d, 0x%x, 0x%x; expected results 0x%x and modes 0x%x"),
			OwnerSummary.NumPollsWithTarget, OwnerSummary.ResultsSeen, OwnerSummary.EffectiveModesSeen, ObserverSummary.NumPollsWithTarget, ObserverSummary.ResultsSeen, ObserverSummary.EffectiveModesSeen, AppliedBit, ResimulationBit));

	/** A client's first simulation of each of its frames against the server's at the same server frame. */
	const int32 LastServerFrame = Recorder.GetLatestServerFrame(ServerWorld, Body.Index);
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, BaseFrame, LastServerFrame, ENetPhysPass::First, NumOwnerFrames);
	const double ObserverErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Body.Index, BaseFrame, LastServerFrame, ENetPhysPass::First, NumObserverFrames);
	FNetPhysStateRow FirstRow;
	FNetPhysStateRow LastRow;
	const bool bHasRows = Recorder.FindState(ServerWorld, Body.Index, BaseFrame, ENetPhysPass::Last, FirstRow) && Recorder.FindState(ServerWorld, Body.Index, LastServerFrame, ENetPhysPass::Last, LastRow);
	const double TravelledCm = bHasRows ? FVector::Dist(FirstRow.Position, LastRow.Position) : 0.0;
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerFramesCompared"), NumOwnerFrames);
	LogValue(TEXT("TravelledCm"), TravelledCm);
	/** The 2 cm of the rest rule: a body nothing acts on is predicted as exactly as one at rest. */
	Check(TEXT("FRT-26.3"), TravelledCm > 4000.0 && NumOwnerFrames >= NumServerFrames / Ratio - 1 && NumObserverFrames >= NumServerFrames / Ratio - 1 && OwnerErrorCm <= RestRule::RestCm && ObserverErrorCm <= RestRule::RestCm,
		FString::Printf(TEXT("while the server moved the body %.1f cm the owner had it at most %.4f cm from the server's at the same server frame over %d of its frames and the observer %.4f cm over %d; at most %.1f cm expected on every local frame of the %d server frames"),
			TravelledCm, OwnerErrorCm, NumOwnerFrames, ObserverErrorCm, NumObserverFrames, RestRule::RestCm, NumServerFrames));

	Recorder.AddRowsToHash(RecorderHash, BaseFrame);
}

void FNetPhysFlowFrameRatioResimSpec::RunNoDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EScene Scene, int32 Ratio, int32 PinnedResims)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!SetUpWithFloor(MakeFixtureOptions(Context), Ratio))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	if (Scene == EScene::FreeFall)
	{
		/** Hung far above the floor until the script lets it fall: it does not reach the floor in the case. */
		BodyParams.Location = FVector(0.0, 0.0, 30000.0);
		BodyParams.bEnableGravity = false;
		BodyParams.LinearDamping = 0.0f;
	}
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	/** The script starts at a server frame no world has simulated yet: the clients run ahead of the server. */
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld) + 30;
	const int32 NumScriptFrames = Scene == EScene::Rest ? 300 : (Scene == EScene::FreeFall ? 150 : 90);
	if (Scene == EScene::FreeFall)
	{
		FNetPhysScriptedForce Fall;
		Fall.BodyIndex = Body.Index;
		Fall.Acceleration = FVector(0.0, 0.0, -980.0);
		Fall.StartServerFrame = ScriptStartFrame;
		Recorder.AddScriptedForce(Fall);
	}
	else if (Scene == EScene::Push)
	{
		/** Enough to overcome friction and keep the body accelerating along the floor for as long as the script runs, and not enough to take it off the floor's edge. */
		FNetPhysScriptedForce Push;
		Push.BodyIndex = Body.Index;
		Push.Acceleration = FVector(900.0, 0.0, 0.0);
		Push.StartServerFrame = ScriptStartFrame;
		Push.EndServerFrame = ScriptStartFrame + NumScriptFrames;
		Recorder.AddScriptedForce(Push);
	}
	Fixture.TickPhysicsFrames(30);
	const int32 NumResimsBefore = GetNumResims();
	Fixture.TickPhysicsFrames(NumScriptFrames);
	const int32 NumResims = GetNumResims() - NumResimsBefore;
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld);
	const double ScriptSeconds = static_cast<double>(NumScriptFrames) * static_cast<double>(Fixture.GetStepSeconds());
	const double ResimsPerSecond = static_cast<double>(NumResims) / ScriptSeconds;

	FNetPhysStateRow StartRow;
	FNetPhysStateRow EndRow;
	const bool bHasRows = Recorder.FindState(ServerWorld, Body.Index, ScriptStartFrame, ENetPhysPass::Last, StartRow) && Recorder.FindState(ServerWorld, Body.Index, ScriptStartFrame + NumScriptFrames - 1, ENetPhysPass::Last, EndRow);
	const double TravelledCm = bHasRows ? FVector::Dist(StartRow.Position, EndRow.Position) : -1.0;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerFirstErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Body.Index, ScriptStartFrame, ScriptStartFrame + NumScriptFrames - 1, ENetPhysPass::First, NumOwnerFrames);
	const double ObserverFirstErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, ServerWorld, Body.Index, ScriptStartFrame, ScriptStartFrame + NumScriptFrames - 1, ENetPhysPass::First, NumObserverFrames);
	LogValue(TEXT("ResimsBeforeScript"), NumResimsBefore);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerResimsInAll"), NumOwnerResims);
	LogValue(TEXT("ResimsPerSecond"), ResimsPerSecond);
	LogValue(TEXT("ServerTravelledCm"), TravelledCm);
	LogValue(TEXT("OwnerFirstBeliefErrorCm"), OwnerFirstErrorCm);
	LogValue(TEXT("ObserverFirstBeliefErrorCm"), ObserverFirstErrorCm);

	const bool bMoved = Scene == EScene::Rest ? (TravelledCm >= 0.0 && TravelledCm < 1.0) : TravelledCm > 100.0;
	Check(*FString::Printf(TEXT("%s.Script"), Id), bMoved && NumOwnerFrames > 0 && NumObserverFrames > 0, FString::Printf(TEXT("on the server the body moved %.1f cm over the %d server frames of the script (%s expected); %d owner and %d observer frames compared"),
		TravelledCm, NumScriptFrames, Scene == EScene::Rest ? TEXT("under 1 cm") : TEXT("over 100 cm"), NumOwnerFrames, NumObserverFrames));

	if (Scene == EScene::Rest)
	{
		Check(*FString::Printf(TEXT("%s.1"), Id), NumResims == 0, FString::Printf(TEXT("owner and observer at ratio %d resimulated %d times in %.1f s with a body at rest and nothing diverging, expected none"), Ratio, NumResims, ScriptSeconds));
		CheckRest(*FString::Printf(TEXT("%s.2"), Id), Body);
	}
	else
	{
		/** Characterization: a step several server steps long integrates an acceleration differently, so the client leaves the server at a steady rate and corrects at a steady rate. */
		Check(*FString::Printf(TEXT("%s.1"), Id), NumResims == PinnedResims,
			FString::Printf(TEXT("owner and observer at ratio %d together resimulated %d times in %.1f s of a body under a constant acceleration, %.2f per second; pinned at %d times"), Ratio, NumResims, ScriptSeconds, ResimsPerSecond, PinnedResims));
	}

	Recorder.AddRowsToHash(RecorderHash, ScriptStartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
