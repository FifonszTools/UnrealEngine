// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Setup, the settings that switch networked physics off or resize it: history capture alone, no fixed step, the history length, and the debug output. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupMoreSpec, "Flow.Setup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunHistoryCaptureOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** SET-04 and SET-05: the three ways a solver ends up without a fixed step. */
	void RunNoFixedStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bAsyncSetting, const TCHAR* CVarName, const TCHAR* CVarValue);
	void RunHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunDebugOutput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** One forced divergence on the owner with the debug output as given; returns the hash of every recorded row, 0 when the fixture could not run it. */
	uint64 HashOneDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDebugOutput);

	static constexpr int32 OwnerClient = 0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupMoreSpec)

void FNetPhysFlowSetupMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SET-03 History capture on, prediction off"), [this, Context]()
		{
			RunHistoryCaptureOnly(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-04 Async physics off"), [this, Context]()
		{
			RunNoFixedStep(Context, TEXT("SET-04"), /*bAsyncSetting*/ false, nullptr, nullptr);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-05 Async interpolation off"), [this, Context]()
		{
			RunNoFixedStep(Context, TEXT("SET-05"), /*bAsyncSetting*/ true, TEXT("p.UseAsyncInterpolation"), TEXT("0"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-05b Async physics force-disabled"), [this, Context]()
		{
			RunNoFixedStep(Context, TEXT("SET-05b"), /*bAsyncSetting*/ true, TEXT("p.ForceDisableAsyncPhysics"), TEXT("1"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-06 Latency setting and step size"), [this, Context]()
		{
			RunHistoryLength(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-12 Debug draws and logs on"), [this, Context]()
		{
			RunDebugOutput(Context);
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysFlowSetupMoreSpec::RunHistoryCaptureOnly(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = false;
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsHistoryCapture = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(120);

	bool bCallbackOnEveryWorld = true;
	bool bRewindDataOnEveryWorld = true;
	bool bNoOffsetAnywhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bCallbackOnEveryWorld &= FNetPhysFixture::HasRewindCallback(Fixture.GetWorld(WorldIndex));
		bRewindDataOnEveryWorld &= FNetPhysFixture::HasRewindData(Fixture.GetWorld(WorldIndex));
	}
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		bNoOffsetAnywhere &= !Fixture.IsTickOffsetAssigned(ClientIndex);
	}
	Check(TEXT("SET-03.1"), bCallbackOnEveryWorld, TEXT("with history capture on and prediction off a rewind callback is installed on the server solver and on every client solver"));
	Check(TEXT("SET-03.2"), bRewindDataOnEveryWorld, TEXT("with history capture on and prediction off the server solver and every client solver have rewind data"));
	Check(TEXT("SET-03.3"), bNoOffsetAnywhere, TEXT("with prediction off no client has a tick offset after 4 s: the handshake does not run"));

	RecorderHash.Add(bCallbackOnEveryWorld ? 1 : 0);
	RecorderHash.Add(bRewindDataOnEveryWorld ? 1 : 0);
	RecorderHash.Add(bNoOffsetAnywhere ? 1 : 0);
}

void FNetPhysFlowSetupMoreSpec::RunNoFixedStep(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bAsyncSetting, const TCHAR* CVarName, const TCHAR* CVarValue)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.bTickPhysicsAsync = bAsyncSetting;
	Options.bExpectFixedStep = false;
	if (CVarName != nullptr)
	{
		Options.CVars.Add({ CVarName, CVarValue });
	}
	/** Each client world says once per body that Resimulation cannot run. */
	AddExpectedMessagePlain(TEXT("Resimulation physics replication can't run for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Mode = EPhysicsReplicationMode::Resimulation;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.ResetStatusSummaries();
	Fixture.TickFrames(120);

	bool bNoFixedStepAnywhere = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bNoFixedStepAnywhere &= !FNetPhysFixture::UsesFixedStep(Fixture.GetWorld(WorldIndex));
	}
	Check(*FString::Printf(TEXT("%s.Script"), IdPrefix), bNoFixedStepAnywhere, TEXT("no solver steps with a fixed step"));

	bool bNoOffsetAnywhere = true;
	bool bFallbackNamedOnEveryClient = Fixture.NumClients() > 0;
	FNetPhysBodyStatusSummary LastSummary;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		bNoOffsetAnywhere &= !Fixture.IsTickOffsetAssigned(ClientIndex);
		LastSummary = Fixture.GetStatusSummary(Body, ClientIndex);
		bFallbackNamedOnEveryClient &= LastSummary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::NoRewindDataNoFixedTimestep);
	}
	LogValue(TEXT("PollsWithTarget"), LastSummary.NumPollsWithTarget);
	LogValue(TEXT("FallbackReasonsSeen"), LastSummary.FallbackReasonsSeen);
	LogValue(TEXT("EffectiveModesSeen"), LastSummary.EffectiveModesSeen);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), bNoOffsetAnywhere, TEXT("without a fixed step no client has a tick offset after 4 s: the handshake does not run"));
	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), bFallbackNamedOnEveryClient, FString::Printf(TEXT("the Resimulation body's status on every client names the no-fixed-step fallback (last client: %d of %d frames with a target, fallback reasons seen 0x%x, effective modes seen 0x%x)"),
		LastSummary.NumPollsWithTarget, LastSummary.NumPolls, LastSummary.FallbackReasonsSeen, LastSummary.EffectiveModesSeen));

	RecorderHash.Add(bNoOffsetAnywhere ? 1 : 0);
	RecorderHash.Add(static_cast<int32>(LastSummary.FallbackReasonsSeen));
}

void FNetPhysFlowSetupMoreSpec::RunHistoryLength(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** The history holds the latency setting in steps: two latencies at three step rates. */
	const float LatenciesMs[] = { 1000.0f, 500.0f };
	const float StepRates[] = { 30.0f, 60.0f, 120.0f };
	for (const float LatencyMs : LatenciesMs)
	{
		for (const float StepRate : StepRates)
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / StepRate;
			Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = LatencyMs;
			if (!Fixture.SetUp(*this, Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			Host.SpawnFloor(0.0f);
			FNetPhysBodyParams BodyParams;
			BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
			Host.SpawnBody(BodyParams);
			if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			Fixture.TickPhysicsFrames(30);

			/** The latency in steps, and the history holds the next power of two of that: measured, the setting is a lower bound. */
			const int32 LatencyFrames = FMath::CeilToInt32(LatencyMs * 0.001f * StepRate);
			const int32 ExpectedFrames = static_cast<int32>(FMath::RoundUpToPowerOfTwo(static_cast<uint32>(LatencyFrames)));
			const int32 OwnerFrames = FNetPhysFixture::GetRewindCapacity(Fixture.GetClientWorld(OwnerClient));
			UE_LOGF(LogNetPhysicsTests, Display, "HistoryLength Path=%ls LatencyMs=%.0f StepRate=%.0f LatencyFrames=%d Expected=%d Owner=%d", *GetTestFullName(), LatencyMs, StepRate, LatencyFrames, ExpectedFrames, OwnerFrames);
			Check(TEXT("SET-06.1"), OwnerFrames == ExpectedFrames, FString::Printf(TEXT("at %.0f steps per second and a latency setting of %.0f ms (%d steps) the owner's rewind history holds %d frames, expected %d"), StepRate, LatencyMs, LatencyFrames, OwnerFrames, ExpectedFrames));
			RecorderHash.Add(OwnerFrames);
			Fixture.TearDown();
		}
	}
}

uint64 FNetPhysFlowSetupMoreSpec::HashOneDivergence(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bDebugOutput)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (bDebugOutput)
	{
		Options.CVars.Add({ TEXT("p.Net.DebugDraw.ShowRepMode"), TEXT("1") });
		Options.CVars.Add({ TEXT("p.RenderInterp.DebugDraw"), TEXT("1") });
		Options.CVars.Add({ TEXT("Net.RepMovement.DrawDebug"), TEXT("1") });
		Options.CVars.Add({ TEXT("np2.Resim.DrawDebug"), TEXT("1") });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return 0;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return 0;
	}
	Fixture.TickPhysicsFrames(30);
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);

	FNetPhysRecorderHash Hash;
	Fixture.GetRecorder().AddRowsToHash(Hash, DisplaceFrame);
	LogValue(bDebugOutput ? TEXT("RowsWithDebugOutput") : TEXT("RowsWithoutDebugOutput"), Hash.GetNumRows());
	LogValue(bDebugOutput ? TEXT("OwnerResimsWithDebugOutput") : TEXT("OwnerResimsWithoutDebugOutput"), Fixture.GetRecorder().NumResims(OwnerWorld));
	return Hash.GetValue();
}

void FNetPhysFlowSetupMoreSpec::RunDebugOutput(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const uint64 HashWithout = HashOneDivergence(Context, /*bDebugOutput*/ false);
	Fixture.TearDown();
	const uint64 HashWith = HashOneDivergence(Context, /*bDebugOutput*/ true);
	Check(TEXT("SET-12.1"), HashWithout != 0 && HashWith == HashWithout, FString::Printf(TEXT("one forced divergence records the same rows with the debug draws on (hash %016llx) as without them (hash %016llx)"), HashWith, HashWithout));
	RecorderHash.Add(HashWith == HashWithout ? 1 : 0);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
