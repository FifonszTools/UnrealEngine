// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: an entity body and an actor body in one world, one pushing the other. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityMixedSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void RunPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bEntityPushes, int32 MaxPushResims);

	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntityMixedSpec)

void FNetPhysEntityMixedSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-19a An entity body driven by a scripted force pushes an actor body"), [this, Context]()
		{
			RunPush(Context, TEXT("ENT-19a"), /*bEntityPushes*/ true, /*MaxPushResims*/ 0);
		});

		Case(TEXT("ENT-19b An actor body driven by a scripted force pushes an entity body"), [this, Context]()
		{
			/** Resimulations of the two clients over the push: 6 in the first clean run, times 1.5. */
			RunPush(Context, TEXT("ENT-19b"), /*bEntityPushes*/ false, /*MaxPushResims*/ 9);
		});
	});
}

void FNetPhysEntityMixedSpec::RunPush(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bEntityPushes, int32 MaxPushResims)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	/** The pusher at the origin, the pushed body a box width away from its face; both drift side by side along Y with gravity off, so neither ever rests. */
	const FNetPhysBodyParams PusherParams = MakeDriftingBodyParams(FVector(0.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0));
	const FNetPhysBodyParams PushedParams = MakeDriftingBodyParams(FVector(200.0, 0.0, 300.0), FVector(0.0, 30.0, 0.0));
	/** The actor's states travel on the finest grid an actor has, so its wire grid is not what the case measures. */
	FNetPhysBodyParams ActorParams = bEntityPushes ? PushedParams : PusherParams;
	ActorParams.LocationQuantization = EVectorQuantization::RoundTwoDecimals;
	ActorParams.VelocityQuantization = EVectorQuantization::RoundTwoDecimals;
	ActorParams.RotationQuantization = ERotatorQuantization::ShortComponents;
	const FNetPhysBodyId EntityBody = Host.SpawnBody(bEntityPushes ? PusherParams : PushedParams);
	const FNetPhysBodyId ActorBody = EntityHost.SpawnActorBody(ActorParams);
	if (!ActorBody.IsValid() || !TickUntilReady(Fixture, 60))
	{
		return;
	}
	const FNetPhysBodyId Pusher = bEntityPushes ? EntityBody : ActorBody;
	const FNetPhysBodyId Pushed = bEntityPushes ? ActorBody : EntityBody;
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	/** Every machine applies the same force to the pusher on the same steps, so the push itself needs no correction. */
	FNetPhysScriptedForce Force;
	Force.BodyIndex = Pusher.Index;
	Force.Acceleration = FVector(300.0, 0.0, 0.0);
	Force.StartServerFrame = BaseServerFrame + 20;
	Force.EndServerFrame = Force.StartServerFrame + 30;
	Recorder.AddScriptedForce(Force);
	const int32 NumResimsBeforePush[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	Fixture.TickPhysicsFrames(90);
	FNetPhysStateRow PusherRow;
	FNetPhysStateRow PushedRow;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Pusher, PusherRow) && GetLatestState(Fixture, ServerWorld, Pushed, PushedRow);
	const int32 NumPushResims = Recorder.NumResims(OwnerWorld) - NumResimsBeforePush[0] + Recorder.NumResims(ObserverWorld) - NumResimsBeforePush[1];
	const double PushErrorCm = FMath::Max(FMath::Max(MeasureErrorNow(Fixture, Pusher, OwnerWorld), MeasureErrorNow(Fixture, Pushed, OwnerWorld)), FMath::Max(MeasureErrorNow(Fixture, Pusher, ObserverWorld), MeasureErrorNow(Fixture, Pushed, ObserverWorld)));
	LogValue(TEXT("ServerPushedSpeed"), PushedRow.LinearVelocity.Size());
	LogValue(TEXT("ServerPusherSpeed"), PusherRow.LinearVelocity.Size());
	LogValue(TEXT("PushResims"), NumPushResims);
	LogValue(TEXT("PushErrorCm"), PushErrorCm);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bHasRows && PushedRow.LinearVelocity.X > 10.0, FString::Printf(TEXT("on the server the pushed body moves at %.1f cm/s along X after the push: the two bodies collided"), PushedRow.LinearVelocity.X)))
	{
		return;
	}
	Check(*FString::Printf(TEXT("%s.1"), Id), PushErrorCm <= ToleranceCm, FString::Printf(TEXT("after the push the clients' two bodies are at most %.3f cm from the server's; tolerance %.1f cm"), PushErrorCm, ToleranceCm));
	/** Characterization: what a push every machine simulates alike costs the two clients in resimulations. */
	Check(*FString::Printf(TEXT("%s.3"), Id), NumPushResims <= MaxPushResims, FString::Printf(TEXT("over the push the two clients resimulated %d times; at most %d expected"), NumPushResims, MaxPushResims));

	/** The owner's pusher is moved aside: one resimulation brings both bodies back. */
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Pusher, OwnerClient, FVector(0.0, DisplacementCm, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = FMath::Max(MeasureErrorNow(Fixture, Pusher, OwnerWorld), MeasureErrorNow(Fixture, Pushed, OwnerWorld));
	LogValue(TEXT("Resims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumResims == 1 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement of the pusher on the owner was corrected with %d resimulations (one expected, for both bodies) and left the owner's two bodies at most %.3f cm from the server's; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
