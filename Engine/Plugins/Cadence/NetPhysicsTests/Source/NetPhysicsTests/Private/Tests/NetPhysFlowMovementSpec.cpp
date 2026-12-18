// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Movement: what the server gathers into a body's replicated movement and what a client receives. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowMovementSpec, "Flow.Movement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** MOV-01. Its rows are each other's control: the Default body is the same gather without the server's state cache, and carries no frame. */
	void RunServerGather(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** True when the owner received a server frame for Body at which the server recorder has the body at the received position. */
	bool HasStampedState(UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* ModeName);

	static constexpr int32 OwnerClient = 0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowMovementSpec)

void FNetPhysFlowMovementSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("MOV-01 Server gather"), [this, Context]()
		{
			RunServerGather(Context);
		}, Needs);
	});
}

void FNetPhysFlowMovementSpec::RunServerGather(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** Four bodies drifting at 100 cm/s, clear of each other and of any floor, one per replication mode. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::None };
	FNetPhysBodyId Bodies[UE_ARRAY_COUNT(Modes)];
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		BodyParams.LinearVelocity = FVector(100.0, 0.0, 0.0);
		BodyParams.bEnableGravity = false;
		Bodies[ModeIndex] = Host.SpawnBody(BodyParams);
	}

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	const bool bPredictiveInterpolationStamped = HasStampedState(Bodies[1], TEXT("PredictiveInterpolation"));
	const bool bResimulationStamped = HasStampedState(Bodies[2], TEXT("Resimulation"));
	Check(TEXT("MOV-01.1"), bPredictiveInterpolationStamped && bResimulationStamped,
		FString::Printf(TEXT("the owner received a server frame with the server's state of that frame for the PredictiveInterpolation body (%d) and the Resimulation body (%d)"), bPredictiveInterpolationStamped ? 1 : 0, bResimulationStamped ? 1 : 0));

	FNetPhysReceivedMovement DefaultMovement;
	const bool bHasDefaultMovement = Host.GetReceivedMovement(Bodies[0], OwnerClient, DefaultMovement);
	Check(TEXT("MOV-01.2"), bHasDefaultMovement && DefaultMovement.ServerFrame == 0, FString::Printf(TEXT("the Default body's replicated movement carries no server frame (received %d)"), DefaultMovement.ServerFrame));

	FNetPhysBodyStatus NoneStatus;
	const bool bHasNoneStatus = Host.GetStatus(Bodies[3], OwnerClient, NoneStatus);
	Check(TEXT("MOV-01.3"), bHasNoneStatus && NoneStatus.bHasReplicationTarget && NoneStatus.LastResult == EPhysicsReplicationTargetResult::NotReplicated,
		FString::Printf(TEXT("the None body's status on the owner reads NotReplicated (target %d, result %d)"), NoneStatus.bHasReplicationTarget ? 1 : 0, static_cast<int32>(NoneStatus.LastResult)));

	/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
	const int32 PingDependentBodies[] = { Bodies[0].Index, Bodies[1].Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

bool FNetPhysFlowMovementSpec::HasStampedState(UE::NetPhysics::Tests::FNetPhysBodyId Body, const TCHAR* ModeName)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysReceivedMovement Movement;
	if (!Fixture.GetHost().GetReceivedMovement(Body, OwnerClient, Movement) || Movement.ServerFrame == 0)
	{
		return false;
	}
	FNetPhysStateRow ServerRow;
	if (!Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, Movement.ServerFrame, ENetPhysPass::First, ServerRow))
	{
		return false;
	}
	/** Replicated movement rounds a location to whole centimetres by default, so each axis is within half of one. */
	const double HalfWireGridCm = 0.5;
	const FVector PositionError = (ServerRow.Position - Movement.Location).GetAbs();
	LogValue(*FString::Printf(TEXT("StampedPositionErrorCm.%s"), ModeName), PositionError.GetMax());
	return PositionError.GetMax() <= HalfWireGridCm;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
