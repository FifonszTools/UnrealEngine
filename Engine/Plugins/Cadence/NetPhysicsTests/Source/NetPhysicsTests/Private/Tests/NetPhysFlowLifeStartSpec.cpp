// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Life, the start of a body: a Resimulation body that is in motion when the clients first hear of it rests where the server has it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLifeStartSpec, "Flow.Life", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** LIF-14: a pawn or a plain body spawned 1 cm above its rest height, with the async interpolation multiplier as given (0 leaves the baseline's). */
	void RunSpawnedInMotion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bPawn, int32 InterpolationMultiplier);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	/** Stated before the first run: with the baseline's multiplier the clients are 3e-6 cm from the server. */
	static constexpr double RestToleranceCm = 0.01;
	static constexpr int32 NumStartFrames = 5;
	static constexpr int32 NumSettleFrames = 90;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLifeStartSpec)

void FNetPhysFlowLifeStartSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("LIF-14a A pawn spawned in motion rests where the server has it"), [this, Context]()
		{
			RunSpawnedInMotion(Context, TEXT("LIF-14a"), /*bPawn*/ true, /*InterpolationMultiplier*/ 0);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-14b A pawn spawned in motion rests where the server has it, async interpolation multiplier 1"), [this, Context]()
		{
			RunSpawnedInMotion(Context, TEXT("LIF-14b"), /*bPawn*/ true, /*InterpolationMultiplier*/ 1);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-14c A body spawned in motion rests where the server has it"), [this, Context]()
		{
			RunSpawnedInMotion(Context, TEXT("LIF-14c"), /*bPawn*/ false, /*InterpolationMultiplier*/ 0);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-14d A body spawned in motion rests where the server has it, async interpolation multiplier 1"), [this, Context]()
		{
			RunSpawnedInMotion(Context, TEXT("LIF-14d"), /*bPawn*/ false, /*InterpolationMultiplier*/ 1);
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysFlowLifeStartSpec::RunSpawnedInMotion(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bPawn, int32 InterpolationMultiplier)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (InterpolationMultiplier > 0)
	{
		Options.CVars.Add({ TEXT("p.AsyncInterpolationMultiplier"), FString::FromInt(InterpolationMultiplier) });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);

	/** 1 cm above the height the body rests at, so it is falling when the server first replicates it. */
	const FVector SpawnLocation(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	FNetPhysBodyId Body;
	if (bPawn)
	{
		FNetPhysPawnParams PawnParams;
		PawnParams.Location = SpawnLocation;
		PawnParams.OwnerClient = OwnerClient;
		Body = Host.SpawnPawn(PawnParams);
	}
	else
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Location = SpawnLocation;
		Body = Host.SpawnBody(BodyParams);
	}
	if (!Check(TEXT("Setup.Spawn"), Body.IsValid(), TEXT("the host spawned the body")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(NumStartFrames))
	{
		return;
	}
	/** Logged, not judged: how far the clients' copies are from the server's in their first frames, before anything can have corrected them. */
	LogValue(TEXT("OwnerStartErrorCm"), BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient, NumStartFrames));
	LogValue(TEXT("ObserverStartErrorCm"), BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient, NumStartFrames));
	if (!Fixture.TickPhysicsFrames(NumSettleFrames))
	{
		return;
	}

	FNetPhysStateRow ServerRow;
	const bool bServerRests = BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow) && ServerRow.LinearVelocity.Size() < 0.01;
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), bServerRests, FString::Printf(TEXT("the server's body is at rest %d frames after the clients have it: %.4f cm/s"), NumSettleFrames, ServerRow.LinearVelocity.Size())))
	{
		return;
	}

	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerResims"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)));
	LogValue(TEXT("ObserverResims"), Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(ObserverClient)));
	Check(*FString::Printf(TEXT("%s.1"), Id), OwnerErrorCm <= RestToleranceCm, FString::Printf(TEXT("the owner has the resting body %.5f cm from the server's at the same server frames (at most %.2f cm expected)"), OwnerErrorCm, RestToleranceCm));
	Check(*FString::Printf(TEXT("%s.2"), Id), ObserverErrorCm <= RestToleranceCm, FString::Printf(TEXT("the observer has the resting body %.5f cm from the server's at the same server frames (at most %.2f cm expected)"), ObserverErrorCm, RestToleranceCm));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, ServerRow.ServerFrame - 10);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
