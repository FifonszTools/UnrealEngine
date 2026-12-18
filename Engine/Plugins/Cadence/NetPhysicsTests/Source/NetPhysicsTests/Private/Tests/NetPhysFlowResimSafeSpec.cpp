// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysSafeProbes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.ResimSafe: what game code that runs with the physics sees when a client resimulates. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeSpec, "Flow.ResimSafe", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The largest difference between the first and the last row a world recorded of a body, over the server frames both passes have. */
	struct FPassDifference
	{
		double PositionCm = 0.0;
		double VelocityCmPerSecond = 0.0;
		int32 NumFrames = 0;
		/** Frames of the range whose last row was recorded on a resimulated step. */
		int32 NumResimulatedFrames = 0;
	};

	/** Sets the fixture up with the bodies of Params and no floor, and ticks until every world simulates them; false when the fixture could not run the case. */
	bool SetUpBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> Params, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies);
	/** A body that floats where it is put: no gravity, no damping. */
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeFloatingBodyParams(double Y) const;
	/** A server frame no world has simulated yet, LeadFrames after the frame the world furthest ahead simulates next. */
	int32 PickFutureServerFrame(int32 LeadFrames) const;
	/** Ticks until the world simulates ServerFrame next; false when it is past it or does not get there in 300 frames. */
	bool TickUntilUpcoming(int32 WorldIndex, int32 ServerFrame);
	/** Asks the owner for a resimulation of the last Depth frames and ticks until it ran; false when none ran within 6 frames. */
	bool RunRequestedResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 Depth, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim);
	FPassDifference MeasurePassDifference(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame) const;
	/** The change of a body's velocity between the rows of two server frames of one pass; false when a row is missing. */
	bool MeasureVelocityChange(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, UE::NetPhysics::Tests::ENetPhysPass Pass, FVector& OutChange) const;

	/** SAF-01 with resimulation as given; its control runs it with p.Resim.ForceSkipResim 1. */
	void RunHooksWithAndWithoutRewind(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed);
	/** SAF-02 with the recorded inputs kept for a resimulation as given; its control runs it with p.Resim.CachePushDataAsyncInputs 0. */
	void RunInputOnResimStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bInputsRecorded);
	/** SAF-12 with the execution order of the two callbacks set as given; its control leaves both at the default order. */
	void RunRegistrationOrder(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bExplicitOrder);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** Two rows of one frame that should be the same state differ by rounding at most. */
	static constexpr double SameStateCm = 0.01;
	static constexpr double SameStateCmPerSecond = 0.01;
	static constexpr int32 RequestedDepth = 6;
	/** Characterization of SAF-11, from the first clean run. */
	static constexpr int32 PinnedSkipResims = 4;
	static constexpr double PinnedSkipErrorCm = 46.67;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeSpec)

void FNetPhysFlowResimSafeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SAF-01 Sim callback with and without the Rewind option"), [this, Context]()
		{
			RunHooksWithAndWithoutRewind(Context, /*bResimAllowed*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("SAF-01"), { TEXT("SAF-01.Resims"), TEXT("SAF-01.1"), TEXT("SAF-01.2"), TEXT("SAF-01.4") }, [this, Context]()
		{
			RunHooksWithAndWithoutRewind(Context, /*bResimAllowed*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-02 Sim callback input on a resim step"), [this, Context]()
		{
			RunInputOnResimStep(Context, /*bInputsRecorded*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("SAF-02"), { TEXT("SAF-02.1"), TEXT("SAF-02.2") }, [this, Context]()
		{
			RunInputOnResimStep(Context, /*bInputsRecorded*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-10 Callback state outside the rewind history"), [this, Context]()
		{
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0), MakeFloatingBodyParams(600.0) };
			if (!SetUpBodies(Context, {}, BodyParams, Bodies))
			{
				return;
			}
			const FNetPhysBodyId ReferenceBody = Bodies[0];
			const FNetPhysBodyId NaiveBody = Bodies[1];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** Both bodies get the same thrust on every machine: 20 steps from the trigger frame, each step's force scaled by the steps left. */
			const int32 TriggerFrame = PickFutureServerFrame(8);
			constexpr int32 ThrustSteps = 20;
			FNetPhysSafeProbes Probes(Fixture);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				FNetPhysSafeScript Script;
				Script.StartServerFrame = TriggerFrame;
				Script.TimerSteps = ThrustSteps;
				Script.Vector = FVector(90.0, 0.0, 0.0);
				Script.Act = ENetPhysSafeAct::TimerThrustPerFrame;
				Script.PhysicsObject = Host.GetPhysicsObject(ReferenceBody, WorldIndex);
				Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>(WorldIndex, MakeNetPhysSafeLog(), Script);
				Script.Act = ENetPhysSafeAct::TimerThrustNaive;
				Script.PhysicsObject = Host.GetPhysicsObject(NaiveBody, WorldIndex);
				Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>(WorldIndex, MakeNetPhysSafeLog(), Script);
			}

			/** The owner replays seven steps from the middle of the thrust. */
			const bool bReached = TickUntilUpcoming(OwnerWorld, TriggerFrame + 11);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && RunRequestedResim(ReferenceBody, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-10.Resim"), bResimRan && Resim.StartServerFrame > TriggerFrame && Resim.StartServerFrame + Resim.NumSteps <= TriggerFrame + ThrustSteps,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, inside the thrust of frames %d to %d"), Resim.NumSteps, Resim.StartServerFrame, TriggerFrame, TriggerFrame + ThrustSteps - 1)))
			{
				return;
			}

			/** Read before the next tick: a later correction replays some of these frames again and its rows would be the last ones. */
			const int32 LastResimFrame = Resim.StartServerFrame + Resim.NumSteps - 1;
			const FPassDifference ReferenceDifference = MeasurePassDifference(OwnerWorld, ReferenceBody, Resim.StartServerFrame, LastResimFrame);
			const FPassDifference NaiveDifference = MeasurePassDifference(OwnerWorld, NaiveBody, Resim.StartServerFrame, LastResimFrame);
			Fixture.TickPhysicsFrames(60);
			LogValue(TEXT("ReferencePassDifferenceCm"), ReferenceDifference.PositionCm);
			LogValue(TEXT("ReferencePassDifferenceCmPerSecond"), ReferenceDifference.VelocityCmPerSecond);
			LogValue(TEXT("NaivePassDifferenceCm"), NaiveDifference.PositionCm);
			LogValue(TEXT("NaivePassDifferenceCmPerSecond"), NaiveDifference.VelocityCmPerSecond);
			Check(TEXT("SAF-10.1"), ReferenceDifference.NumResimulatedFrames == Resim.NumSteps && ReferenceDifference.PositionCm <= SameStateCm && ReferenceDifference.VelocityCmPerSecond <= SameStateCmPerSecond,
				FString::Printf(TEXT("the body of the callback that keeps its timer per frame is on every replayed step where it was the first time: %d of %d frames replayed, largest difference %.4f cm and %.4f cm/s"),
					ReferenceDifference.NumResimulatedFrames, Resim.NumSteps, ReferenceDifference.PositionCm, ReferenceDifference.VelocityCmPerSecond));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, ReferenceBody.Index);
			int32 NumReferenceFrames = 0;
			const double ReferenceErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, ReferenceBody.Index, LastResimFrame + 1, LatestServerFrame, ENetPhysPass::First, NumReferenceFrames);
			LogValue(TEXT("ReferenceErrorAfterResimCm"), ReferenceErrorCm);
			Check(TEXT("SAF-10.2"), NumReferenceFrames > 30 && ReferenceErrorCm <= ToleranceCm,
				FString::Printf(TEXT("after the resimulation the owner's first simulation of every frame has the per-frame body at most %.3f cm from the server's over %d frames; tolerance %.1f cm"), ReferenceErrorCm, NumReferenceFrames, ToleranceCm));

			/** The naive timer is 7 steps further on when the replay starts, so every replayed step pushes with 7 units less: 21 cm/s per step. */
			Check(TEXT("SAF-10.3"), NaiveDifference.NumResimulatedFrames == Resim.NumSteps && NaiveDifference.VelocityCmPerSecond >= 100.0,
				FString::Printf(TEXT("the body of the callback that keeps its timer in one variable is replayed with another thrust: its velocity on a replayed step differs by up to %.2f cm/s from the first time (at least 100 expected)"), NaiveDifference.VelocityCmPerSecond));

			int32 NumNaiveFrames = 0;
			const double NaiveErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, NaiveBody.Index, LastResimFrame + 1, LastResimFrame + 12, ENetPhysPass::First, NumNaiveFrames);
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			LogValue(TEXT("NaiveErrorAfterResimCm"), NaiveErrorCm);
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			Check(TEXT("SAF-10.4"), NumNaiveFrames > 0 && NaiveErrorCm > 10.0 && NumOwnerResims >= 2,
				FString::Printf(TEXT("in the 12 frames after the resimulation the naive body is up to %.2f cm from the server's (more than the 10 cm threshold expected) and the owner resimulated %d times (the requested one and at least one correction expected)"), NaiveErrorCm, NumOwnerResims));

			Recorder.AddRowsToHash(RecorderHash, TriggerFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-11 A callback that skips its work in a resim"), [this, Context]()
		{
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0) };
			if (!SetUpBodies(Context, {}, BodyParams, Bodies))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** 600 cm/s^2 for 20 frames on every machine, which is 20 cm/s per step; the callback returns early on a resimulated step. */
			const int32 ForceStartFrame = PickFutureServerFrame(8);
			constexpr int32 ForceSteps = 20;
			FNetPhysSafeProbes Probes(Fixture);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				FNetPhysSafeScript Script;
				Script.Act = ENetPhysSafeAct::ForceSkippedInResim;
				Script.StartServerFrame = ForceStartFrame;
				Script.EndServerFrame = ForceStartFrame + ForceSteps;
				Script.Vector = FVector(600.0, 0.0, 0.0);
				Script.PhysicsObject = Host.GetPhysicsObject(Body, WorldIndex);
				Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(WorldIndex, MakeNetPhysSafeLog(), Script);
			}

			const bool bReached = TickUntilUpcoming(OwnerWorld, ForceStartFrame + 11);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && RunRequestedResim(Body, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-11.Resim"), bResimRan && Resim.StartServerFrame > ForceStartFrame && Resim.StartServerFrame + Resim.NumSteps <= ForceStartFrame + ForceSteps,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, inside the force of frames %d to %d"), Resim.NumSteps, Resim.StartServerFrame, ForceStartFrame, ForceStartFrame + ForceSteps - 1)))
			{
				return;
			}

			/** Characterization: the replayed steps carry no force, so the body keeps the velocity of the first replayed frame. Read before a later correction replays these frames again. */
			const int32 LastResimFrame = Resim.StartServerFrame + Resim.NumSteps - 1;
			FVector ForwardGain = FVector::ZeroVector;
			FVector ReplayedGain = FVector::ZeroVector;
			const bool bHasGains = MeasureVelocityChange(OwnerWorld, Body, Resim.StartServerFrame, LastResimFrame, ENetPhysPass::First, ForwardGain)
				&& MeasureVelocityChange(OwnerWorld, Body, Resim.StartServerFrame, LastResimFrame, ENetPhysPass::Last, ReplayedGain);
			Fixture.TickPhysicsFrames(90);
			const double ExpectedForwardGain = 20.0 * (Resim.NumSteps - 1);
			LogValue(TEXT("ForwardGainCmPerSecond"), ForwardGain.X);
			LogValue(TEXT("ReplayedGainCmPerSecond"), ReplayedGain.X);
			Check(TEXT("SAF-11.1"), bHasGains && FMath::Abs(ForwardGain.X - ExpectedForwardGain) <= 0.5 && FMath::Abs(ReplayedGain.X) <= SameStateCmPerSecond,
				FString::Printf(TEXT("over the replayed frames the body gained %.3f cm/s the first time (%.1f expected) and %.3f cm/s in the resimulation (none: the force is absent)"), ForwardGain.X, ExpectedForwardGain, ReplayedGain.X));

			/** Characterization: the owner is then wrong by the lost force until the server's states for those frames arrive, and every correction replays frames of the force without it again. */
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			double ErrorAfterResimCm[3] = { 0.0, 0.0, 0.0 };
			for (int32 ResimIndex = 0; ResimIndex < FMath::Min(NumOwnerResims, 3); ++ResimIndex)
			{
				const FNetPhysResimRow Row = Recorder.GetResim(OwnerWorld, NumOwnerResimsBefore + ResimIndex);
				int32 NumFrames = 0;
				ErrorAfterResimCm[ResimIndex] = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, Row.StartServerFrame + Row.NumSteps, Row.StartServerFrame + Row.NumSteps + 6, ENetPhysPass::First, NumFrames);
			}
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			LogValue(TEXT("ErrorAfterResim1Cm"), ErrorAfterResimCm[0]);
			LogValue(TEXT("ErrorAfterResim2Cm"), ErrorAfterResimCm[1]);
			LogValue(TEXT("ErrorAfterResim3Cm"), ErrorAfterResimCm[2]);
			Check(TEXT("SAF-11.2"), NumOwnerResims == PinnedSkipResims && FMath::Abs(ErrorAfterResimCm[0] - PinnedSkipErrorCm) <= 0.5,
				FString::Printf(TEXT("the owner resimulated %d times for the one request (pinned %d) and is up to %.2f cm from the server in the 7 frames after the first resimulation (pinned %.2f)"), NumOwnerResims, PinnedSkipResims, ErrorAfterResimCm[0], PinnedSkipErrorCm));

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			int32 NumSettledFrames = 0;
			const double SettledErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 20, LatestServerFrame, ENetPhysPass::Last, NumSettledFrames);
			LogValue(TEXT("SettledErrorCm"), SettledErrorCm);
			Check(TEXT("SAF-11.3"), NumSettledFrames > 0 && SettledErrorCm <= ToleranceCm,
				FString::Printf(TEXT("once the force is over the owner agrees with the server again: at most %.3f cm over the last %d frames; tolerance %.1f cm"), SettledErrorCm, NumSettledFrames, ToleranceCm));

			Recorder.AddRowsToHash(RecorderHash, ForceStartFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-12 Two callbacks registered in another order on client and server"), [this, Context]()
		{
			RunRegistrationOrder(Context, /*bExplicitOrder*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("SAF-12"), { TEXT("SAF-12.1"), TEXT("SAF-12.2"), TEXT("SAF-12.3") }, [this, Context]()
		{
			RunRegistrationOrder(Context, /*bExplicitOrder*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-13 Sim callback on the frozen game thread across a resim"), [this, Context]()
		{
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0) };
			if (!SetUpBodies(Context, {}, BodyParams, Bodies))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			const FNetPhysSafeLogRef FrozenLog = MakeNetPhysSafeLog();
			const FNetPhysSafeLogRef PlainLog = MakeNetPhysSafeLog();
			FNetPhysSafeProbes Probes(Fixture);
			Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::RunOnFrozenGameThread)>(OwnerWorld, FrozenLog);
			Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(OwnerWorld, PlainLog);
			Fixture.TickFrames(10);

			FNetPhysResimRow Resim;
			if (!Check(TEXT("SAF-13.Resim"), RunRequestedResim(Bodies[0], RequestedDepth, Resim) && Resim.NumSteps == RequestedDepth + 1, FString::Printf(TEXT("the owner replayed %d steps (%d expected)"), Resim.NumSteps, RequestedDepth + 1)))
			{
				return;
			}
			Fixture.TickFrames(10);

			const int32 NumFrozenForward = FrozenLog->Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false);
			const int32 NumPlainForward = PlainLog->Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false);
			const int32 NumFrozenResim = FrozenLog->Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true);
			const int32 NumPlainResim = PlainLog->Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true);
			LogValue(TEXT("FrozenForwardSteps"), NumFrozenForward);
			LogValue(TEXT("FrozenResimSteps"), NumFrozenResim);
			Check(TEXT("SAF-13.1"), NumFrozenForward == NumPlainForward && NumFrozenForward >= 20,
				FString::Printf(TEXT("the callback on the frozen game thread ran on %d forward steps, the plain callback on %d (the same, at least 20 expected)"), NumFrozenForward, NumPlainForward));
			Check(TEXT("SAF-13.2"), NumFrozenResim == 0 && NumPlainResim == Resim.NumSteps,
				FString::Printf(TEXT("on the %d resimulated steps the callback on the frozen game thread ran %d times (never expected) and the plain callback %d times (every step expected)"), Resim.NumSteps, NumFrozenResim, NumPlainResim));

			RecorderHash.Add(NumFrozenForward);
			RecorderHash.Add(NumPlainResim);
			Recorder.AddRowsToHash(RecorderHash, Resim.StartServerFrame);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowResimSafeSpec::SetUpBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, TConstArrayView<UE::NetPhysics::Tests::FNetPhysCVarOverride> CVars, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> Params, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Append(CVars.GetData(), CVars.Num());
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	for (int32 ParamsIndex = 0; ParamsIndex < Params.Num(); ++ParamsIndex)
	{
		OutBodies.Add(Host.SpawnBody(Params[ParamsIndex]));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowResimSafeSpec::MakeFloatingBodyParams(double Y) const
{
	UE::NetPhysics::Tests::FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, Y, 300.0);
	Params.bEnableGravity = false;
	Params.LinearDamping = 0.0f;
	return Params;
}

int32 FNetPhysFlowResimSafeSpec::PickFutureServerFrame(int32 LeadFrames) const
{
	int32 UpcomingServerFrame = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		UpcomingServerFrame = FMath::Max(UpcomingServerFrame, Fixture.GetUpcomingServerFrame(WorldIndex));
	}
	return UpcomingServerFrame + LeadFrames;
}

bool FNetPhysFlowResimSafeSpec::TickUntilUpcoming(int32 WorldIndex, int32 ServerFrame)
{
	for (int32 FrameIndex = 0; FrameIndex < 300 && Fixture.GetUpcomingServerFrame(WorldIndex) < ServerFrame; ++FrameIndex)
	{
		Fixture.TickFrames(1);
	}
	return Fixture.GetUpcomingServerFrame(WorldIndex) == ServerFrame;
}

bool FNetPhysFlowResimSafeSpec::RunRequestedResim(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 Depth, UE::NetPhysics::Tests::FNetPhysResimRow& OutResim)
{
	using namespace UE::NetPhysics::Tests;

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Fixture.GetRecorder().NumResims(OwnerWorld);
	Fixture.RequestResim(Body, OwnerClient, Depth);
	const bool bRan = Fixture.TickUntil([this, OwnerWorld, NumResimsBefore]()
	{
		const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
		return Recorder.NumResims(OwnerWorld) > NumResimsBefore && Recorder.GetResim(OwnerWorld, NumResimsBefore).HeadLocalFrame != INDEX_NONE;
	}, 6);
	OutResim = Fixture.GetRecorder().GetResim(OwnerWorld, NumResimsBefore);
	return bRan;
}

FNetPhysFlowResimSafeSpec::FPassDifference FNetPhysFlowResimSafeSpec::MeasurePassDifference(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FPassDifference Difference;
	for (int32 ServerFrame = FromServerFrame; ServerFrame <= ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow FirstRow;
		FNetPhysStateRow LastRow;
		if (Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, FirstRow) && Recorder.FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, LastRow))
		{
			++Difference.NumFrames;
			Difference.NumResimulatedFrames += (FirstRow.Pass == 0 && LastRow.Pass > 0) ? 1 : 0;
			Difference.PositionCm = FMath::Max(Difference.PositionCm, FVector::Dist(FirstRow.Position, LastRow.Position));
			Difference.VelocityCmPerSecond = FMath::Max(Difference.VelocityCmPerSecond, FVector::Dist(FirstRow.LinearVelocity, LastRow.LinearVelocity));
		}
	}
	return Difference;
}

bool FNetPhysFlowResimSafeSpec::MeasureVelocityChange(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, UE::NetPhysics::Tests::ENetPhysPass Pass, FVector& OutChange) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysStateRow FromRow;
	FNetPhysStateRow ToRow;
	if (!Fixture.GetRecorder().FindState(WorldIndex, Body.Index, FromServerFrame, Pass, FromRow) || !Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ToServerFrame, Pass, ToRow))
	{
		return false;
	}
	OutChange = ToRow.LinearVelocity - FromRow.LinearVelocity;
	return true;
}

void FNetPhysFlowResimSafeSpec::RunHooksWithAndWithoutRewind(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bResimAllowed)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysCVarOverride> CVars;
	if (!bResimAllowed)
	{
		CVars.Add({ TEXT("p.Resim.ForceSkipResim"), TEXT("1") });
	}
	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0) };
	if (!SetUpBodies(Context, CVars, BodyParams, Bodies))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	TArray<FNetPhysSafeLogRef> RewindLogs;
	TArray<FNetPhysSafeLogRef> PlainLogs;
	FNetPhysSafeProbes Probes(Fixture);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		RewindLogs.Add(MakeNetPhysSafeLog());
		PlainLogs.Add(MakeNetPhysSafeLog());
		Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>(WorldIndex, RewindLogs[WorldIndex]);
		Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(WorldIndex, PlainLogs[WorldIndex]);
	}
	Fixture.TickFrames(6);

	/** Two resimulations on the owner: one asked for through its rewind data, one for a correction from the server. */
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	Fixture.RequestResim(Bodies[0], OwnerClient, RequestedDepth);
	Fixture.TickFrames(8);
	Fixture.DisplaceOnClient(Bodies[0], OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(40);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	Check(TEXT("SAF-01.Resims"), NumOwnerResims == 2 && NumObserverResims == 0, FString::Printf(TEXT("the owner resimulated %d times (the requested one and the correction expected) and the observer %d times (none expected)"), NumOwnerResims, NumObserverResims));

	const FNetPhysSafeLog& OwnerRewindLog = RewindLogs[OwnerWorld].Get();
	const FNetPhysSafeLog& OwnerPlainLog = PlainLogs[OwnerWorld].Get();
	int32 NumResimSteps = 0;
	int32 NumStepsWithProcessInputs = 0;
	int32 NumStepsWithPlainPreSimulate = 0;
	int32 NumFirstStepHooksOnStart = 0;
	for (int32 ResimIndex = 0; ResimIndex < NumOwnerResims; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumOwnerResimsBefore + ResimIndex);
		LogValue(TEXT("ResimSteps"), Resim.NumSteps);
		NumResimSteps += Resim.NumSteps;
		NumFirstStepHooksOnStart += OwnerRewindLog.Count(ENetPhysSafeHook::FirstResimStep, /*bIsResim*/ true, Resim.StartLocalFrame, Resim.StartLocalFrame);
		for (int32 LocalFrame = Resim.StartLocalFrame; LocalFrame < Resim.StartLocalFrame + Resim.NumSteps; ++LocalFrame)
		{
			NumStepsWithProcessInputs += OwnerRewindLog.Count(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ true, LocalFrame, LocalFrame) >= 1 ? 1 : 0;
			NumStepsWithPlainPreSimulate += OwnerPlainLog.Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true, LocalFrame, LocalFrame) >= 1 ? 1 : 0;
		}
	}
	const int32 NumProcessInputsInResim = OwnerRewindLog.Count(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ true);
	const int32 NumFirstStepHooks = OwnerRewindLog.Count(ENetPhysSafeHook::FirstResimStep, /*bIsResim*/ true) + OwnerRewindLog.Count(ENetPhysSafeHook::FirstResimStep, /*bIsResim*/ false);
	LogValue(TEXT("ProcessInputsInResim"), NumProcessInputsInResim);
	LogValue(TEXT("FirstStepHooks"), NumFirstStepHooks);
	Check(TEXT("SAF-01.1"), NumResimSteps > 0 && NumStepsWithProcessInputs == NumResimSteps && NumProcessInputsInResim == NumResimSteps,
		FString::Printf(TEXT("with the Rewind option, process-inputs ran on %d of the %d resimulated steps, %d times in all (once on every step expected)"), NumStepsWithProcessInputs, NumResimSteps, NumProcessInputsInResim));
	Check(TEXT("SAF-01.2"), NumOwnerResims > 0 && NumFirstStepHooks == NumOwnerResims && NumFirstStepHooksOnStart == NumOwnerResims,
		FString::Printf(TEXT("with the Rewind option, the first-step hook ran %d times for %d resimulations, %d of them with the first resimulated step (once per resimulation expected)"), NumFirstStepHooks, NumOwnerResims, NumFirstStepHooksOnStart));

	int32 NumPlainProcessInputs = 0;
	int32 NumPlainFirstStepHooks = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysSafeLog& PlainLog = PlainLogs[WorldIndex].Get();
		NumPlainProcessInputs += PlainLog.Count(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ false) + PlainLog.Count(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ true);
		NumPlainFirstStepHooks += PlainLog.Count(ENetPhysSafeHook::FirstResimStep, /*bIsResim*/ false) + PlainLog.Count(ENetPhysSafeHook::FirstResimStep, /*bIsResim*/ true);
	}
	Check(TEXT("SAF-01.3"), NumPlainProcessInputs == 0 && NumPlainFirstStepHooks == 0,
		FString::Printf(TEXT("without the Rewind option, process-inputs ran %d times and the first-step hook %d times over all worlds (never expected)"), NumPlainProcessInputs, NumPlainFirstStepHooks));
	Check(TEXT("SAF-01.4"), NumResimSteps > 0 && NumStepsWithPlainPreSimulate == NumResimSteps,
		FString::Printf(TEXT("without the Rewind option, the pre-simulate hook still ran on %d of the %d resimulated steps (every step expected)"), NumStepsWithPlainPreSimulate, NumResimSteps));

	/** Forward steps: process-inputs once per step on every machine, the server included. */
	bool bForwardAsExpected = true;
	FString ForwardCounts;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysSafeLog& RewindLog = RewindLogs[WorldIndex].Get();
		const int32 NumForwardProcessInputs = RewindLog.Count(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ false);
		const int32 NumForwardPreSimulate = RewindLog.Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false);
		const int32 NumResimRows = RewindLog.Count(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true);
		bForwardAsExpected &= NumForwardProcessInputs == NumForwardPreSimulate && NumForwardPreSimulate >= 40 && (WorldIndex == OwnerWorld || NumResimRows == 0);
		ForwardCounts += FString::Printf(TEXT(" world %d: %d process-inputs on %d forward steps, %d resimulated steps;"), WorldIndex, NumForwardProcessInputs, NumForwardPreSimulate, NumResimRows);
		RecorderHash.Add(NumForwardProcessInputs - NumForwardPreSimulate);
		RecorderHash.Add(NumResimRows);
	}
	Check(TEXT("SAF-01.5"), bForwardAsExpected, FString::Printf(TEXT("with the Rewind option, process-inputs runs once on every forward step of every world and only the owner resimulates:%s"), *ForwardCounts));

	RecorderHash.Add(NumProcessInputsInResim);
	RecorderHash.Add(NumFirstStepHooks);
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowResimSafeSpec::RunInputOnResimStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bInputsRecorded)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysCVarOverride> CVars;
	if (!bInputsRecorded)
	{
		CVars.Add({ TEXT("p.Resim.CachePushDataAsyncInputs"), TEXT("0") });
	}
	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0) };
	if (!SetUpBodies(Context, CVars, BodyParams, Bodies))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	using FInputProbe = TNetPhysSafeProbe<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>;
	const FNetPhysSafeLogRef Log = MakeNetPhysSafeLog();
	FNetPhysSafeProbes Probes(Fixture);
	FInputProbe* Probe = Probes.Add<(Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>(OwnerWorld, Log);
	if (!Check(TEXT("SAF-02.Probe"), Probe != nullptr, TEXT("the owner's world has a solver to register the callback on")))
	{
		return;
	}

	/** The game thread gives the callback another number before every frame, so every step has an input of its own. */
	constexpr int32 FirstInputValue = 1000;
	constexpr int32 NumFramesBeforeRequest = 14;
	constexpr int32 NumFrames = 24;
	int32 NumResimsBefore = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		if (FNetPhysSafeInput* Input = Probe->GetProducerInputData_External())
		{
			Input->Value = FirstInputValue + FrameIndex;
		}
		if (FrameIndex == NumFramesBeforeRequest)
		{
			NumResimsBefore = Recorder.NumResims(OwnerWorld);
			Fixture.RequestResim(Bodies[0], OwnerClient, RequestedDepth);
		}
		Fixture.TickFrames(1);
	}

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	if (!Check(TEXT("SAF-02.Resim"), NumResims == 1 && Resim.NumSteps == RequestedDepth + 1, FString::Printf(TEXT("the owner resimulated %d times (once expected), %d steps (%d expected)"), NumResims, Resim.NumSteps, RequestedDepth + 1)))
	{
		return;
	}

	/** The input of the forward step the resimulation ended before: the newest the callback had when the resimulation ran. */
	FNetPhysSafeRow HeadRow;
	const bool bHasHeadRow = Log->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false, Resim.StartLocalFrame + Resim.NumSteps, HeadRow);
	int32 NumPreSimulateWithRecordedInput = 0;
	int32 NumProcessInputsWithRecordedInput = 0;
	int32 NumStepsWithNewestInput = 0;
	int32 NumDistinctForwardInputs = 0;
	int32 PreviousForwardValue = INDEX_NONE;
	FString SeenValues;
	for (int32 LocalFrame = Resim.StartLocalFrame; LocalFrame < Resim.StartLocalFrame + Resim.NumSteps; ++LocalFrame)
	{
		FNetPhysSafeRow ForwardRow;
		FNetPhysSafeRow ResimRow;
		FNetPhysSafeRow ResimInputsRow;
		const bool bHasForward = Log->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ false, LocalFrame, ForwardRow);
		const bool bHasResim = Log->Find(ENetPhysSafeHook::PreSimulate, /*bIsResim*/ true, LocalFrame, ResimRow);
		const bool bHasResimInputs = Log->Find(ENetPhysSafeHook::ProcessInputs, /*bIsResim*/ true, LocalFrame, ResimInputsRow);
		const bool bForwardHasInput = bHasForward && ForwardRow.Value >= FirstInputValue;
		NumDistinctForwardInputs += (bForwardHasInput && ForwardRow.Value != PreviousForwardValue) ? 1 : 0;
		PreviousForwardValue = ForwardRow.Value;
		NumPreSimulateWithRecordedInput += (bForwardHasInput && bHasResim && ResimRow.Value == ForwardRow.Value) ? 1 : 0;
		NumProcessInputsWithRecordedInput += (bForwardHasInput && bHasResimInputs && ResimInputsRow.Value == ForwardRow.Value) ? 1 : 0;
		NumStepsWithNewestInput += (bHasHeadRow && bHasResim && ResimRow.Value == HeadRow.Value) ? 1 : 0;
		SeenValues += FString::Printf(TEXT(" %d/%d/%d"), ForwardRow.Value, bHasResim ? ResimRow.Value : -2, bHasResimInputs ? ResimInputsRow.Value : -2);
		RecorderHash.Add(ForwardRow.Value - FirstInputValue);
		RecorderHash.Add(ResimRow.Value - FirstInputValue);
	}
	LogValue(TEXT("ResimStepsWithRecordedInput"), NumPreSimulateWithRecordedInput);
	LogValue(TEXT("ResimStepsWithNewestInput"), NumStepsWithNewestInput);
	Check(TEXT("SAF-02.Inputs"), NumDistinctForwardInputs == Resim.NumSteps && bHasHeadRow, FString::Printf(TEXT("each of the %d replayed frames had an input of its own the first time (%d distinct); forward/resim/process-inputs values:%s"), Resim.NumSteps, NumDistinctForwardInputs, *SeenValues));
	Check(TEXT("SAF-02.1"), NumPreSimulateWithRecordedInput == Resim.NumSteps && NumStepsWithNewestInput == 0,
		FString::Printf(TEXT("pre-simulate saw the input recorded for its step on %d of %d resimulated steps and the newest input (%d) on %d (every step its own, none the newest expected); forward/resim/process-inputs values:%s"),
			NumPreSimulateWithRecordedInput, Resim.NumSteps, HeadRow.Value, NumStepsWithNewestInput, *SeenValues));
	Check(TEXT("SAF-02.2"), NumProcessInputsWithRecordedInput == Resim.NumSteps,
		FString::Printf(TEXT("process-inputs saw the input recorded for its step on %d of %d resimulated steps (every step expected)"), NumProcessInputsWithRecordedInput, Resim.NumSteps));

	Recorder.AddRowsToHash(RecorderHash, Resim.StartServerFrame);
}

void FNetPhysFlowResimSafeSpec::RunRegistrationOrder(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bExplicitOrder)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysBodyId> Bodies;
	const FNetPhysBodyParams BodyParams[] = { MakeFloatingBodyParams(0.0) };
	if (!SetUpBodies(Context, {}, BodyParams, Bodies))
	{
		return;
	}
	const FNetPhysBodyId Body = Bodies[0];
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	/** One callback adds 300 cm/s, the other halves the velocity: adding first gives 150 cm/s after one step, halving first 300. */
	const int32 StartFrame = PickFutureServerFrame(8);
	constexpr int32 NumScriptFrames = 15;
	FNetPhysSafeProbes Probes(Fixture);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		FNetPhysSafeScript AddScript;
		AddScript.Act = ENetPhysSafeAct::AddVelocity;
		AddScript.PhysicsObject = Host.GetPhysicsObject(Body, WorldIndex);
		AddScript.StartServerFrame = StartFrame;
		AddScript.EndServerFrame = StartFrame + NumScriptFrames;
		AddScript.Vector = FVector(300.0, 0.0, 0.0);
		AddScript.ExecutionOrder = bExplicitOrder ? 10 : 0;
		FNetPhysSafeScript ScaleScript = AddScript;
		ScaleScript.Act = ENetPhysSafeAct::ScaleVelocity;
		ScaleScript.Scale = 0.5;
		ScaleScript.ExecutionOrder = bExplicitOrder ? 20 : 0;

		/** The server registers the adding callback first, the clients the halving one. */
		const bool bAddFirst = WorldIndex == FNetPhysFixture::ServerWorldIndex;
		Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(WorldIndex, MakeNetPhysSafeLog(), bAddFirst ? AddScript : ScaleScript);
		Probes.Add<Chaos::ESimCallbackOptions::Presimulate>(WorldIndex, MakeNetPhysSafeLog(), bAddFirst ? ScaleScript : AddScript);
	}
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, StartFrame);
	Fixture.TickPhysicsFrames(75);

	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, StartFrame, LatestServerFrame, ENetPhysPass::First, NumOwnerFrames);
	const double ObserverErrorCm = Recorder.MeasureMaxPositionError(ObserverWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, StartFrame, LatestServerFrame, ENetPhysPass::First, NumObserverFrames);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	Check(TEXT("SAF-12.1"), NumOwnerFrames > 60 && NumObserverFrames > 60 && OwnerErrorCm <= SameStateCm && ObserverErrorCm <= SameStateCm,
		FString::Printf(TEXT("the first simulation of every frame from %d on is at most %.4f cm from the server's on the owner and %.4f cm on the observer over %d frames (the same state expected)"), StartFrame, OwnerErrorCm, ObserverErrorCm, NumOwnerFrames));

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	Check(TEXT("SAF-12.2"), NumOwnerResims == 0 && NumObserverResims == 0, FString::Printf(TEXT("the owner resimulated %d times and the observer %d times (none expected: nothing differs)"), NumOwnerResims, NumObserverResims));

	/** The recorder runs after the two callbacks, so the row of the first scripted frame holds what they made of a body at rest. */
	FNetPhysStateRow ServerRow;
	FNetPhysStateRow OwnerRow;
	FNetPhysStateRow ObserverRow;
	const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, StartFrame, ENetPhysPass::First, ServerRow)
		&& Recorder.FindState(OwnerWorld, Body.Index, StartFrame, ENetPhysPass::First, OwnerRow)
		&& Recorder.FindState(ObserverWorld, Body.Index, StartFrame, ENetPhysPass::First, ObserverRow);
	LogValue(TEXT("ServerVelocityAfterFirstStep"), ServerRow.LinearVelocity.X);
	LogValue(TEXT("OwnerVelocityAfterFirstStep"), OwnerRow.LinearVelocity.X);
	Check(TEXT("SAF-12.3"), bHasRows && FMath::Abs(ServerRow.LinearVelocity.X - 150.0) <= 0.5 && FMath::Abs(OwnerRow.LinearVelocity.X - 150.0) <= 0.5 && FMath::Abs(ObserverRow.LinearVelocity.X - 150.0) <= 0.5,
		FString::Printf(TEXT("in the first scripted step the two callbacks leave the body at %.2f cm/s on the server, %.2f on the owner and %.2f on the observer (150 on each expected: add, then halve)"), ServerRow.LinearVelocity.X, OwnerRow.LinearVelocity.X, ObserverRow.LinearVelocity.X));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
