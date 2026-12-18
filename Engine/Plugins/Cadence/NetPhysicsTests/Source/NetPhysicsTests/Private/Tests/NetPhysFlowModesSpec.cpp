// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Modes: what each physics replication mode does with a body that a client alone has moved. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowModesSpec, "Flow.Modes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** MOD-01 with the resimulation position threshold as given; its control raises it above the displacement. */
	void RunPerturbedBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float PositionThresholdCm);
	/** The owner's distance from the server's position of a body, at the same server frames, over the last frames both recorded. */
	double MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* ModeName);

	static constexpr int32 OwnerClient = 0;
	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowModesSpec)

void FNetPhysFlowModesSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("MOD-01 Each mode on a free body perturbed on the client"), [this, Context]()
		{
			RunPerturbedBodies(Context, FNetPhysPhysicsSettings().PhysicsPrediction.ResimulationSettings.ResimulationErrorPositionThreshold);
		}, Needs);

		Control(TEXT("MOD-01"), { TEXT("MOD-01.1.Resimulation"), TEXT("MOD-01.4") }, [this, Context]()
		{
			RunPerturbedBodies(Context, /*PositionThresholdCm*/ 2.0f * DisplacementCm);
		}, Needs);
	});
}

void FNetPhysFlowModesSpec::RunPerturbedBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, float PositionThresholdCm)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.ResimulationSettings.ResimulationErrorPositionThreshold = PositionThresholdCm;
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::None };
	const TCHAR* ModeNames[] = { TEXT("Default"), TEXT("PredictiveInterpolation"), TEXT("Resimulation"), TEXT("None") };
	const TCHAR* ConvergeCheckIds[] = { TEXT("MOD-01.1.Default"), TEXT("MOD-01.1.PredictiveInterpolation"), TEXT("MOD-01.1.Resimulation") };
	constexpr int32 ResimulationIndex = 2;
	constexpr int32 NoneIndex = 3;
	FNetPhysBodyId Bodies[UE_ARRAY_COUNT(Modes)];
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, Host.GetBodyHalfHeight() + 1.0);
		Bodies[ModeIndex] = Host.SpawnBody(BodyParams);
	}

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumFramesToConverge = 90;
	const FVector Displacement(DisplacementCm, 0.0, 0.0);

	/** A Default body has a status only while its target is held, so the statuses are judged over the frames from here on. */
	Fixture.ResetStatusSummaries();

	/** The three bodies no resimulation is for are moved first, so a resimulation in their window is not theirs to have. */
	const int32 FirstDisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsAtStart = Fixture.GetRecorder().NumResims(OwnerWorld);
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		if (ModeIndex != ResimulationIndex)
		{
			Fixture.DisplaceOnClient(Bodies[ModeIndex], OwnerClient, Displacement);
		}
	}
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	const int32 NumResimsForOtherModes = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsAtStart;

	Fixture.DisplaceOnClient(Bodies[ResimulationIndex], OwnerClient, Displacement);
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	const int32 NumResimsForResimulation = Fixture.GetRecorder().NumResims(OwnerWorld) - NumResimsAtStart - NumResimsForOtherModes;

	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(ConvergeCheckIds); ++ModeIndex)
	{
		const double ErrorCm = MeasureOwnerErrorNow(Bodies[ModeIndex], ModeNames[ModeIndex]);
		Check(ConvergeCheckIds[ModeIndex], ErrorCm <= ToleranceCm, FString::Printf(TEXT("the %s body on the owner is %.3f cm from the server's at the same server frame, %d frames after it was moved %.0f cm; tolerance %.1f cm"), ModeNames[ModeIndex], ErrorCm, NumFramesToConverge, DisplacementCm, ToleranceCm));
	}

	const double NoneErrorCm = MeasureOwnerErrorNow(Bodies[NoneIndex], ModeNames[NoneIndex]);
	Check(TEXT("MOD-01.2"), FMath::Abs(NoneErrorCm - DisplacementCm) <= ToleranceCm, FString::Printf(TEXT("the None body on the owner is still %.3f cm from the server's, expected the %.0f cm it was moved within %.1f cm"), NoneErrorCm, DisplacementCm, ToleranceCm));

	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(ConvergeCheckIds); ++ModeIndex)
	{
		const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Bodies[ModeIndex], OwnerClient);
		Check(TEXT("MOD-01.3"), Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(Modes[ModeIndex]),
			FString::Printf(TEXT("the %s body's effective mode on the owner was the requested one whenever it had a target (%d frames with a target, modes seen 0x%x)"), ModeNames[ModeIndex], Summary.NumPollsWithTarget, Summary.EffectiveModesSeen));
	}

	LogValue(TEXT("ResimsForOtherModes"), NumResimsForOtherModes);
	LogValue(TEXT("ResimsForResimulation"), NumResimsForResimulation);
	Check(TEXT("MOD-01.4"), NumResimsForResimulation >= 1 && NumResimsForOtherModes == 0,
		FString::Printf(TEXT("the owner resimulated %d times for the Resimulation body (at least once expected) and %d times while only the other three were displaced (none expected)"), NumResimsForResimulation, NumResimsForOtherModes));

	/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
	const int32 PingDependentBodies[] = { Bodies[0].Index, Bodies[1].Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, FirstDisplaceFrame, PingDependentBodies);
}

double FNetPhysFlowModesSpec::MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* ModeName)
{
	using namespace UE::NetPhysics::Tests;

	/** The server trails the owner, so the newest frames both have are the server's newest. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), ModeName), ErrorCm);
	/** No frame in common is no agreement. */
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
