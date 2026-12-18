// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: what an entity body does when its target cannot run in Resimulation, a kinematic entity moved by code against dynamic bodies, and body creation deferred to Mass. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityFallbackSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Moves the body 50 cm on the owner, ticks 90 frames; returns the owner's resimulations and sets its distance from the server's after. */
	int32 DisplaceAndCount(UE::NetPhysics::Tests::FNetPhysBodyId Body, double& OutErrorCm);
	void RunShortHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunLagAboveLatencySetting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** A body at rest in a world set where no client can resimulate, for the reason the options carry. */
	void RunWithoutResimulation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, const TCHAR* Why, const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	void RunPushedByCodeDrivenEntity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, double StepCm, int32 MaxResims);
	void RunOnRisingEntity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, uint32 LagFrames);
	void RunMassDeferral(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
	/** How far behind the server's an interpolated body drifting at 6 cm/s is at the same server frame: 2.74 cm in the first clean run, times 1.5. */
	static constexpr double InterpolationLagToleranceCm = 4.2;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityFallbackSpec)

void FNetPhysEntityFallbackSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-03a Fallback: target older than the rewind history.ByBehaviour"), [this, Context]()
		{
			RunShortHistory(Context);
		});

		Case(TEXT("ENT-03b Fallback: lag above the latency setting.ByBehaviour"), [this, Context]()
		{
			RunLagAboveLatencySetting(Context);
		});

		Case(TEXT("ENT-03c No tick offset assigned.ByBehaviour"), [this, Context]()
		{
			/** The handshake that assigns the offset never starts: as in a world whose clients have no player controller to carry it. */
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.TickOffsetUpdateIntervalTime"), TEXT("0") });
			RunWithoutResimulation(Context, TEXT("ENT-03c"), TEXT("with no tick offset assigned"), Options);
		});

		Case(TEXT("ENT-03d Fallback: Physics Prediction off.ByBehaviour"), [this, Context]()
		{
			/** A network physics component that sets up in this case says that Physics Prediction is off (how many do depends on what was registered again, none in some runs), and each client says that Resimulation cannot run. */
			AddExpectedMessagePlain(TEXT("A NetworkPhysicsComponent is trying to set up but"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			AddExpectedMessagePlain(TEXT("Resimulation physics replication can't run"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = false;
			RunWithoutResimulation(Context, TEXT("ENT-03d"), TEXT("with Physics Prediction off"), Options);
		});

		Case(TEXT("ENT-03e Fallback: no fixed physics step.ByBehaviour"), [this, Context]()
		{
			/** Each client says once that Resimulation cannot run. */
			AddExpectedMessagePlain(TEXT("Resimulation physics replication can't run"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.bTickPhysicsAsync = false;
			RunWithoutResimulation(Context, TEXT("ENT-03e"), TEXT("with async physics off"), Options);
		});

		Case(TEXT("ENT-22a A code-driven kinematic entity pushing a dynamic entity body"), [this, Context]()
		{
			/** Resimulations of the two clients over the push: 64 in the first clean run, times 1.5. */
			RunPushedByCodeDrivenEntity(Context, TEXT("ENT-22a"), 5.0, 96);
		});

		Case(TEXT("ENT-22b A code-driven kinematic entity pushing a dynamic entity body at speed"), [this, Context]()
		{
			/** 10 in the first clean run, times 1.5. */
			RunPushedByCodeDrivenEntity(Context, TEXT("ENT-22b"), 40.0, 15);
		});

		Case(TEXT("ENT-35a A body on a rising code-driven kinematic entity, lag 3 frames"), [this, Context]()
		{
			RunOnRisingEntity(Context, TEXT("ENT-35a"), 3);
		});

		Case(TEXT("ENT-35b A body on a rising code-driven kinematic entity, lag 8 frames"), [this, Context]()
		{
			RunOnRisingEntity(Context, TEXT("ENT-35b"), 8);
		});

		Case(TEXT("ENT-51 An entity body with body creation deferred to Mass"), [this, Context]()
		{
			RunMassDeferral(Context);
		});
	});
}

int32 FNetPhysEntityFallbackSpec::DisplaceAndCount(UE::NetPhysics::Tests::FNetPhysBodyId Body, double& OutErrorCm)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);
	OutErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	return Recorder.NumResims(OwnerWorld) - NumResimsBefore;
}

void FNetPhysEntityFallbackSpec::RunShortHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}
	/** The owner runs ahead of the states it receives by more frames than the override leaves of its history. */
	Fixture.GetSettings().SetInt(TEXT("p.Resim.ClampedFramesOverride"), 4);
	Fixture.TickPhysicsFrames(10);
	double ClampedErrorCm = 0.0;
	const int32 NumClampedResims = DisplaceAndCount(Body, ClampedErrorCm);
	LogValue(TEXT("Resims.Clamped"), NumClampedResims);
	LogValue(TEXT("OwnerErrorCm.Clamped"), ClampedErrorCm);
	Check(TEXT("ENT-03a.1"), NumClampedResims == 0 && ClampedErrorCm <= InterpolationLagToleranceCm, FString::Printf(TEXT("with 4 frames of rewind history a %.0f cm displacement on the owner was corrected with %d resimulations (none expected: the target is older than the history and runs in PredictiveInterpolation) and ended %.3f cm from the server's; tolerance %.1f cm"), DisplacementCm, NumClampedResims, ClampedErrorCm, InterpolationLagToleranceCm));

	/** The whole history again: the reason ends and the body is back in Resimulation. */
	Fixture.GetSettings().SetInt(TEXT("p.Resim.ClampedFramesOverride"), 0);
	Fixture.TickPhysicsFrames(30);
	double ReturnedErrorCm = 0.0;
	const int32 NumReturnedResims = DisplaceAndCount(Body, ReturnedErrorCm);
	LogValue(TEXT("Resims.Returned"), NumReturnedResims);
	LogValue(TEXT("OwnerErrorCm.Returned"), ReturnedErrorCm);
	Check(TEXT("ENT-03a.2"), NumReturnedResims == 1 && ReturnedErrorCm <= ToleranceCm, FString::Printf(TEXT("with the whole history back a %.0f cm displacement was corrected with %d resimulations (one expected) and ended %.3f cm from the server's; tolerance %.1f cm"), DisplacementCm, NumReturnedResims, ReturnedErrorCm, ToleranceCm));
	RecorderHash.Add(NumClampedResims);
	RecorderHash.Add(NumReturnedResims);
}

void FNetPhysEntityFallbackSpec::RunLagAboveLatencySetting(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	/** 100 ms of supported latency are 3 frames of history, fewer than the frames the owner runs ahead of the states it receives. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = 100.0f;
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 6.0, 0.0)));
	if (!TickUntilReady(Fixture, 60))
	{
		return;
	}
	double ErrorCm = 0.0;
	const int32 NumResims = DisplaceAndCount(Body, ErrorCm);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ENT-03b.1"), NumResims == 0 && ErrorCm <= InterpolationLagToleranceCm, FString::Printf(TEXT("with 100 ms of supported latency and 3 frames of lag a %.0f cm displacement on the owner was corrected with %d resimulations (none expected: the target is older than the history and runs in PredictiveInterpolation) and ended %.3f cm from the server's; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, InterpolationLagToleranceCm));
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityFallbackSpec::RunWithoutResimulation(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, const TCHAR* Why, const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	/** At rest: without a tick offset the frames of two machines cannot be told apart, and a body that stands still is in the same place on all of them. */
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector::ZeroVector));
	if (!Fixture.TickUntilBodiesReplicated(300) || !Fixture.TickPhysicsFrames(90))
	{
		return;
	}
	const bool bOffsetAssigned = Fixture.IsTickOffsetAssigned(OwnerClient);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsBeforeQuiet = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(60);
	const int32 NumQuietResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforeQuiet;
	double ErrorCm = 0.0;
	const int32 NumResims = DisplaceAndCount(Body, ErrorCm);
	LogValue(TEXT("TickOffsetAssigned"), bOffsetAssigned ? 1.0 : 0.0);
	LogValue(TEXT("QuietResims"), NumQuietResims);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), !bOffsetAssigned, FString::Printf(TEXT("%s the owner has no tick offset"), Why)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), NumQuietResims == 0 && NumResims == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("%s the owner resimulated %d times in 60 quiet frames and %d times for a %.0f cm displacement (none expected: every target runs in PredictiveInterpolation), and its body ended %.3f cm from the server's; tolerance %.1f cm"), Why, NumQuietResims, NumResims, DisplacementCm, ErrorCm, ToleranceCm));
	RecorderHash.Add(NumQuietResims);
	RecorderHash.Add(NumResims);
}

void FNetPhysEntityFallbackSpec::RunPushedByCodeDrivenEntity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, double StepCm, int32 MaxResims)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	/** The pusher is kinematic and moved by a transform write on every frame, as a keyframed entity is: a teleport each time, with no velocity of its own. */
	FNetPhysBodyParams PusherParams;
	PusherParams.Location = FVector(0.0, 0.0, 300.0);
	PusherParams.bSimulatePhysics = false;
	const FNetPhysBodyId Pusher = Host.SpawnBody(PusherParams);
	const FNetPhysBodyId Body = Host.SpawnBody(MakeDriftingBodyParams(FVector(200.0, 0.0, 300.0), FVector::ZeroVector));
	if (!TickUntilReady(Fixture, 5))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	static constexpr double TravelCm = 400.0;
	const int32 NumMoves = FMath::RoundToInt32(TravelCm / StepCm);
	for (int32 MoveIndex = 1; MoveIndex <= NumMoves; ++MoveIndex)
	{
		EntityHost.TeleportBodyBy(Pusher, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, FVector(StepCm * MoveIndex, 0.0, 300.0), FQuat::Identity);
		Fixture.TickFrames(1);
	}
	const int32 NumPushResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	Fixture.TickPhysicsFrames(45);
	FNetPhysStateRow ServerRow;
	const bool bHasRow = GetLatestState(Fixture, ServerWorld, Body, ServerRow);
	const double PusherX = EntityHost.GetBodyGlobalTransform(Pusher, ServerWorld).GetLocation().X;
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Body, OwnerWorld), MeasureErrorNow(Fixture, Body, ObserverWorld));
	LogValue(TEXT("PushResims"), NumPushResims);
	LogValue(TEXT("ServerBodyX"), ServerRow.Position.X);
	LogValue(TEXT("ServerPusherX"), PusherX);
	LogValue(TEXT("ServerBodySpeed"), ServerRow.LinearVelocity.Size());
	LogValue(TEXT("ClientErrorCm"), ErrorCm);
	/** Both boxes are 100 cm wide: pushed, the body's centre stays a box ahead of the pusher's. */
	Check(*FString::Printf(TEXT("%s.1"), Id), bHasRow && ServerRow.Position.X >= PusherX + 99.0, FString::Printf(TEXT("after the pusher moved %.0f cm in steps of %.0f cm the server's body is at X %.2f and the pusher at X %.2f; the body at least 99 cm ahead expected: it was pushed, not passed through"), TravelCm, StepCm, ServerRow.Position.X, PusherX));
	Check(*FString::Printf(TEXT("%s.2"), Id), ErrorCm <= ToleranceCm, FString::Printf(TEXT("45 frames after the push the clients' bodies are at most %.3f cm from the server's; tolerance %.1f cm"), ErrorCm, ToleranceCm));
	/** Characterization: what the push costs the two clients in resimulations; a client has the pusher where the server has it now and the body where it predicts it. */
	Check(*FString::Printf(TEXT("%s.3"), Id), NumPushResims <= MaxResims, FString::Printf(TEXT("over the %d frames of the push the two clients resimulated %d times; at most %d expected"), NumMoves, NumPushResims, MaxResims));
	RecorderHash.Add(NumPushResims);
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysEntityFallbackSpec::RunOnRisingEntity(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, uint32 LagFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.LagFrames = LagFrames;
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	/** A kinematic slab moved up by a transform write on every frame, with a box under gravity standing on it. */
	FNetPhysBodyParams PlatformParams;
	PlatformParams.Location = FVector(0.0, 0.0, 0.0);
	PlatformParams.HalfExtent = FVector(200.0, 200.0, 50.0);
	PlatformParams.bSimulatePhysics = false;
	const FNetPhysBodyId Platform = Host.SpawnBody(PlatformParams);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 50.0 + Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!TickUntilReady(Fixture, 30))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	static constexpr int32 NumMoves = 90;
	static constexpr double StepCm = 2.0;
	int32 NumResimsAfterStart = 0;
	for (int32 MoveIndex = 1; MoveIndex <= NumMoves; ++MoveIndex)
	{
		EntityHost.TeleportBodyBy(Platform, ServerWorld, FNetPhysEntityHost::ETeleportEntry::GlobalTransform, FVector(0.0, 0.0, StepCm * MoveIndex), FQuat::Identity);
		Fixture.TickFrames(1);
		if (MoveIndex == 30)
		{
			/** The first second is the start of the ride; the two after it are judged. */
			NumResimsAfterStart = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
		}
	}
	const int32 NumRideResims = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsAfterStart;
	FNetPhysStateRow ServerRow;
	const bool bHasRow = GetLatestState(Fixture, ServerWorld, Body, ServerRow);
	const double PlatformZ = EntityHost.GetBodyGlobalTransform(Platform, ServerWorld).GetLocation().Z;
	LogValue(TEXT("RideResims"), NumRideResims);
	LogValue(TEXT("ServerBodyZ"), ServerRow.Position.Z);
	LogValue(TEXT("ServerPlatformZ"), PlatformZ);
	LogValue(TEXT("OwnerErrorCm"), MeasureErrorNow(Fixture, Body, OwnerWorld));
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bHasRow && ServerRow.Position.Z >= PlatformZ + 95.0, FString::Printf(TEXT("the server's body is at Z %.2f over a platform at Z %.2f: it rides on it"), ServerRow.Position.Z, PlatformZ)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), NumRideResims <= 2, FString::Printf(TEXT("over 60 frames of the ride, at %u frames of lag, the two clients resimulated %d times; at most one each expected: no persistent resimulations for a body carried by a moving kinematic entity"), LagFrames, NumRideResims));
	RecorderHash.Add(NumRideResims > 2 ? 1 : 0);
}

void FNetPhysEntityFallbackSpec::RunMassDeferral(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("SceneGraph.Mass.BodyInstancesInitialization.Enabled"), TEXT("1") });
	if (!SetUpOnEntityHost(Fixture, *this, Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0)));
	if (!TickUntilReady(Fixture, 45))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const bool bBridged = GetEntityHost(Fixture).IsReplicationComponentBridged(Body, OwnerClient) && GetEntityHost(Fixture).IsReplicationComponentBridged(Body, ObserverClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("ENT-51.1"), bBridged && NumResims == 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("with body creation deferred to Mass the clients' replication components are bridged to the server's: %d; a %.0f cm displacement on the owner was corrected with %d resimulations (one expected) and ended %.3f cm from the server's; tolerance %.1f cm"), bBridged ? 1 : 0, DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
