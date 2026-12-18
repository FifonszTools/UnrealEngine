// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Setup: what has to hold on the worlds before any networked physics case means anything. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupSpec, "Flow.Setup", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** SET-01 on the settings as given; its control runs it with Physics Prediction off. */
	void RunEverythingOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPhysicsPrediction);
	/** SET-02: what a client can read about a Resimulation body when Physics Prediction is off. */
	void RunPredictionOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowSetupSpec)

void FNetPhysFlowSetupSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SET-01 Everything on"), [this, Context]()
		{
			RunEverythingOn(Context, /*bPhysicsPrediction*/ true);
		}, ENetPhysHostCapability::Body);

		Control(TEXT("SET-01"), { TEXT("Setup.Synced"), TEXT("SET-01.1"), TEXT("SET-01.2"), TEXT("SET-01.3"), TEXT("SET-01.4") }, [this, Context]()
		{
			RunEverythingOn(Context, /*bPhysicsPrediction*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SET-02 Physics Prediction off"), [this, Context]()
		{
			RunPredictionOff(Context);
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysFlowSetupSpec::RunPredictionOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = false;
	/** Each client world says once that Resimulation cannot run. */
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
	Fixture.TickPhysicsFrames(60);

	bool bNoCallbackAnywhere = !FNetPhysFixture::HasRewindCallback(Fixture.GetServerWorld());
	bool bFallbackNamedOnEveryClient = Fixture.NumClients() > 0;
	FNetPhysBodyStatusSummary LastSummary;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		bNoCallbackAnywhere &= !FNetPhysFixture::HasRewindCallback(Fixture.GetClientWorld(ClientIndex));
		LastSummary = Fixture.GetStatusSummary(Body, ClientIndex);
		bFallbackNamedOnEveryClient &= LastSummary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::NoRewindDataPredictionOff);
	}
	Check(TEXT("SET-02.1"), bNoCallbackAnywhere, TEXT("no solver has a rewind callback with Physics Prediction and history capture off"));
	Check(TEXT("SET-02.2"), bFallbackNamedOnEveryClient, FString::Printf(TEXT("the Resimulation body's status on every client names the prediction-off fallback (last client: %d of %d frames with a target, fallback reasons seen 0x%x)"),
		LastSummary.NumPollsWithTarget, LastSummary.NumPolls, LastSummary.FallbackReasonsSeen));

	RecorderHash.Add(bNoCallbackAnywhere ? 1 : 0);
	RecorderHash.Add(bFallbackNamedOnEveryClient ? 1 : 0);
}

void FNetPhysFlowSetupSpec::RunEverythingOn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPhysicsPrediction)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = bPhysicsPrediction;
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

	/** The handshake needs about ten frames with this lag; without Physics Prediction it never runs. */
	const int32 MaxSyncFrames = 120;
	Fixture.TickUntilSynced(MaxSyncFrames);
	if (!Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	bool bCallbackOnEveryWorld = FNetPhysFixture::HasRewindCallback(Fixture.GetServerWorld());
	bool bRewindDataOnClientsOnly = !FNetPhysFixture::HasRewindData(Fixture.GetServerWorld());
	bool bOffsetOnEveryClient = true;
	bool bFixedStepOnEveryClient = true;
	bool bStatusOnEveryClient = true;
	FNetPhysBodyStatus LastStatus;
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		bCallbackOnEveryWorld &= FNetPhysFixture::HasRewindCallback(Fixture.GetClientWorld(ClientIndex));
		bRewindDataOnClientsOnly &= FNetPhysFixture::HasRewindData(Fixture.GetClientWorld(ClientIndex));
		bOffsetOnEveryClient &= Fixture.IsTickOffsetAssigned(ClientIndex);
		bFixedStepOnEveryClient &= FNetPhysFixture::UsesFixedStep(Fixture.GetClientWorld(ClientIndex));

		FNetPhysBodyStatus Status;
		const bool bHasStatus = Host.GetStatus(Body, ClientIndex, Status);
		bStatusOnEveryClient &= bHasStatus && Status.bHasReplicationTarget && Status.EffectiveMode == EPhysicsReplicationMode::Resimulation
			&& Status.FallbackReason == EPhysicsReplicationFallbackReason::None && Status.LastResult == EPhysicsReplicationTargetResult::Applied;
		LastStatus = Status;
	}
	Check(TEXT("SET-01.1"), bCallbackOnEveryWorld, TEXT("a rewind callback is installed on the server solver and on every client solver"));
	Check(TEXT("SET-01.2"), bRewindDataOnClientsOnly, TEXT("every client solver has rewind data and the server solver has none"));
	Check(TEXT("SET-01.3"), bOffsetOnEveryClient, TEXT("every client has its tick offset assigned"));
	Check(TEXT("SET-01.4"), bStatusOnEveryClient, FString::Printf(TEXT("the body's status on every client is Resimulation, no fallback, Applied (last client read: target %d, effective mode %d, fallback %d, result %d)"),
		LastStatus.bHasReplicationTarget ? 1 : 0, static_cast<int32>(LastStatus.EffectiveMode), static_cast<int32>(LastStatus.FallbackReason), static_cast<int32>(LastStatus.LastResult)));
	Check(TEXT("SET-01.5"), bFixedStepOnEveryClient, TEXT("every client solver reports a fixed step"));

	RecorderHash.Add(Fixture.NumClients());
	RecorderHash.Add(bCallbackOnEveryWorld ? 1 : 0);
	RecorderHash.Add(bRewindDataOnClientsOnly ? 1 : 0);
	RecorderHash.Add(bOffsetOnEveryClient ? 1 : 0);
	RecorderHash.Add(bStatusOnEveryClient ? 1 : 0);
	RecorderHash.Add(bFixedStepOnEveryClient ? 1 : 0);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
