// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "NetPhysEntityCases.h"
#include "NetPhysEntityHost.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Entity: a sleeping body that something wakes on one machine alone, and a sleep type written through the physics properties of the part. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysEntitySleepSpec, "Entity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up with a floor and one box resting on it that may sleep; invalid when the set-up failed. */
	UE::NetPhysics::Tests::FNetPhysBodyId SetUpRestingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** The worlds, of the first NumWorlds, whose newest state row of the body has a sleep type that forbids sleeping; INDEX_NONE when a world has no row. */
	int32 CountNeverSleepWorlds(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumWorlds) const;
	/** The worlds, of the first NumWorlds, whose newest state row of the body is asleep. */
	int32 CountSleepingWorlds(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumWorlds) const;

	void RunWakeOnOneMachine(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerWakes);
	void RunSleepTypeWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSleepTypeOnJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	void RunSleepTypeAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr double ToleranceCm = 2.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysEntitySleepSpec)

void FNetPhysEntitySleepSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("ENT-10b A sleeping body woken by an impulse on the server alone"), [this, Context]()
		{
			RunWakeOnOneMachine(Context, TEXT("ENT-10b"), /*bServerWakes*/ true);
		});

		Case(TEXT("ENT-10c A sleeping body woken by an impulse on the owner alone"), [this, Context]()
		{
			RunWakeOnOneMachine(Context, TEXT("ENT-10c"), /*bServerWakes*/ false);
		});

		Case(TEXT("ENT-28b A sleep type written through the physics properties on the server"), [this, Context]()
		{
			RunSleepTypeWrite(Context);
		});

		Case(TEXT("ENT-28c A sleep type written through the physics properties, then a client joins"), [this, Context]()
		{
			RunSleepTypeOnJoiner(Context);
		});

		Case(TEXT("ENT-28d A sleep type written through the physics properties, then the particle is recreated"), [this, Context]()
		{
			RunSleepTypeAfterRecreate(Context);
		});
	});
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysEntitySleepSpec::SetUpRestingBox(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	if (!SetUpOnEntityHost(Fixture, *this, MakeFixtureOptions(Context)))
	{
		return FNetPhysBodyId();
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	/** The host leaves the sleep policy of a body that may sleep alone, so the case's own writes are the only ones. */
	BodyParams.bAllowSleep = true;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!TickUntilReady(Fixture, 30))
	{
		return FNetPhysBodyId();
	}
	return Body;
}

int32 FNetPhysEntitySleepSpec::CountNeverSleepWorlds(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumWorlds) const
{
	using namespace UE::NetPhysics::Tests;

	int32 NumNeverSleep = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		FNetPhysStateRow Row;
		if (!EntityCases::GetLatestState(Fixture, WorldIndex, Body, Row))
		{
			return INDEX_NONE;
		}
		NumNeverSleep += Row.bNeverSleep ? 1 : 0;
	}
	return NumNeverSleep;
}

int32 FNetPhysEntitySleepSpec::CountSleepingWorlds(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumWorlds) const
{
	using namespace UE::NetPhysics::Tests;

	int32 NumSleeping = 0;
	for (int32 WorldIndex = 0; WorldIndex < NumWorlds; ++WorldIndex)
	{
		FNetPhysStateRow Row;
		NumSleeping += (EntityCases::GetLatestState(Fixture, WorldIndex, Body, Row) && Row.bSleeping) ? 1 : 0;
	}
	return NumSleeping;
}

void FNetPhysEntitySleepSpec::RunWakeOnOneMachine(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bServerWakes)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpRestingBox(Context);
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumWorlds = Fixture.NumWorlds();
	const bool bAsleepEverywhere = Fixture.TickUntil([this, Body, NumWorlds]() { return CountSleepingWorlds(Body, NumWorlds) == NumWorlds; }, 300);
	if (!Check(*FString::Printf(TEXT("%s.0"), Id), bAsleepEverywhere, TEXT("within 300 frames the resting body is asleep on every machine")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);
	FNetPhysStateRow ServerBefore;
	GetLatestState(Fixture, ServerWorld, Body, ServerBefore);
	const int32 NumResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	/** A change of velocity of 300 cm/s along the floor, on one machine alone; then six seconds for the box to slide and come to rest. */
	Host.AddBodyImpulse(Body, bServerWakes ? ServerWorld : OwnerWorld, FVector(300.0, 0.0, 0.0));
	Fixture.TickPhysicsFrames(180);

	FNetPhysStateRow ServerAfter;
	const bool bHasRows = GetLatestState(Fixture, ServerWorld, Body, ServerAfter);
	const double ServerMovedCm = FVector::Dist(ServerAfter.Position, ServerBefore.Position);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore[0];
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumResimsBefore[1];
	const double OwnerErrorCm = MeasureErrorNow(Fixture, Body, OwnerWorld);
	const double ObserverErrorCm = MeasureErrorNow(Fixture, Body, ObserverWorld);
	const int32 NumSleepingAtEnd = CountSleepingWorlds(Body, NumWorlds);
	LogValue(TEXT("ServerMovedCm"), ServerMovedCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("SleepingWorldsAtEnd"), NumSleepingAtEnd);

	if (bServerWakes)
	{
		if (!Check(*FString::Printf(TEXT("%s.Script"), Id), bHasRows && ServerMovedCm >= 20.0, FString::Printf(TEXT("the impulse on the server moved its body %.1f cm; at least 20 cm expected"), ServerMovedCm)))
		{
			return;
		}
		Check(*FString::Printf(TEXT("%s.1"), Id), NumOwnerResims >= 1 && NumObserverResims >= 1 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the clients, whose copies slept, resimulated %d and %d times (at least once each expected: the server's states wake them) and ended %.3f cm and %.3f cm from the server's body; tolerance %.1f cm"), NumOwnerResims, NumObserverResims, OwnerErrorCm, ObserverErrorCm, ToleranceCm));
	}
	else
	{
		if (!Check(*FString::Printf(TEXT("%s.Script"), Id), bHasRows && ServerMovedCm <= 0.1 && NumOwnerResims >= 1, FString::Printf(TEXT("the impulse on the owner left the server's body where it was (moved %.3f cm) and the owner resimulated %d times; at least one correction expected"), ServerMovedCm, NumOwnerResims)))
		{
			return;
		}
		Check(*FString::Printf(TEXT("%s.1"), Id), OwnerErrorCm <= ToleranceCm && NumObserverResims == 0,
			FString::Printf(TEXT("the owner's body, woken where the server's sleeps, ended %.3f cm from the server's (tolerance %.1f cm) and the observer, which nothing touched, resimulated %d times (none expected)"), OwnerErrorCm, ToleranceCm, NumObserverResims));
	}
	/** A wake costs the corrections that carry it: 3 for each client when the server wakes the body and 1 for the owner when it wakes its own copy, in the first clean run, times 1.5. */
	const int32 MaxResims = bServerWakes ? 5 : 2;
	Check(*FString::Printf(TEXT("%s.2"), Id), NumOwnerResims <= MaxResims && NumObserverResims <= MaxResims, FString::Printf(TEXT("in the 180 frames after the wake the owner resimulated %d times and the observer %d times; at most %d each expected: no run of resimulations"), NumOwnerResims, NumObserverResims, MaxResims));
	Check(*FString::Printf(TEXT("%s.3"), Id), NumSleepingAtEnd == NumWorlds, FString::Printf(TEXT("six seconds after the wake the body is asleep in %d of %d worlds; all expected: at rest again, every machine has it in the same sleep state"), NumSleepingAtEnd, NumWorlds));
	RecorderHash.Add(NumOwnerResims);
	RecorderHash.Add(NumObserverResims);
	RecorderHash.Add(NumSleepingAtEnd);
}

void FNetPhysEntitySleepSpec::RunSleepTypeWrite(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpRestingBox(Context);
	if (!Body.IsValid())
	{
		return;
	}
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumWorlds = Fixture.NumWorlds();
	const int32 NumNeverSleepAtStart = CountNeverSleepWorlds(Body, NumWorlds);
	LogValue(TEXT("NeverSleepWorldsAtStart"), NumNeverSleepAtStart);
	if (!Check(TEXT("ENT-28b.0"), NumNeverSleepAtStart == 0, FString::Printf(TEXT("before any write the body's sleep type forbids sleeping in %d of %d worlds; none expected"), NumNeverSleepAtStart, NumWorlds)))
	{
		return;
	}

	EntityHost.SetServerSleepType(Body, /*bNeverSleep*/ true);
	Fixture.TickPhysicsFrames(30);
	const int32 NumNeverSleepAfterWrite = CountNeverSleepWorlds(Body, NumWorlds);
	LogValue(TEXT("NeverSleepWorldsAfterWrite"), NumNeverSleepAfterWrite);
	Check(TEXT("ENT-28b.1"), NumNeverSleepAfterWrite == NumWorlds, FString::Printf(TEXT("30 frames after the server wrote never-sleep through the physics properties the body's sleep type forbids sleeping in %d of %d worlds; all expected: the sleep type replicates"), NumNeverSleepAfterWrite, NumWorlds));

	/** A write of another property of the same block on the server may not take the sleep type back. */
	EntityHost.SetServerBodyGravity(Body, false);
	EntityHost.SetServerBodyGravity(Body, true);
	Fixture.TickPhysicsFrames(30);
	const int32 NumNeverSleepAfterGravity = CountNeverSleepWorlds(Body, NumWorlds);
	LogValue(TEXT("NeverSleepWorldsAfterGravityWrite"), NumNeverSleepAfterGravity);
	Check(TEXT("ENT-28b.2"), NumNeverSleepAfterGravity == NumWorlds, FString::Printf(TEXT("after gravity was turned off and on on the server the body's sleep type forbids sleeping in %d of %d worlds; all expected"), NumNeverSleepAfterGravity, NumWorlds));

	/** Five seconds at rest: no machine puts the body to sleep, and none resimulates for it. */
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld);
	Fixture.TickPhysicsFrames(150);
	const int32 NumSleepingAtRest = CountSleepingWorlds(Body, NumWorlds);
	const int32 NumResimsAtRest = Recorder.NumResims(OwnerWorld) + Recorder.NumResims(ObserverWorld) - NumResimsBefore;
	LogValue(TEXT("SleepingWorldsAtRest"), NumSleepingAtRest);
	LogValue(TEXT("ClientResimsAtRest"), NumResimsAtRest);
	Check(TEXT("ENT-28b.3"), NumSleepingAtRest == 0 && NumResimsAtRest == 0, FString::Printf(TEXT("after 5 s at rest with never-sleep the body is asleep in %d of %d worlds and the two clients resimulated %d times; none expected of either"), NumSleepingAtRest, NumWorlds, NumResimsAtRest));

	/** Back to the sleep of its material: every machine may put the body to sleep again, and does. */
	EntityHost.SetServerSleepType(Body, /*bNeverSleep*/ false);
	Fixture.TickPhysicsFrames(150);
	const int32 NumNeverSleepAtEnd = CountNeverSleepWorlds(Body, NumWorlds);
	const int32 NumSleepingAtEnd = CountSleepingWorlds(Body, NumWorlds);
	LogValue(TEXT("NeverSleepWorldsAtEnd"), NumNeverSleepAtEnd);
	LogValue(TEXT("SleepingWorldsAtEnd"), NumSleepingAtEnd);
	Check(TEXT("ENT-28b.4"), NumNeverSleepAtEnd == 0 && NumSleepingAtEnd == NumWorlds, FString::Printf(TEXT("5 s after the server wrote material sleep the body's sleep type forbids sleeping in %d of %d worlds (none expected) and the body is asleep in %d (all expected)"), NumNeverSleepAtEnd, NumWorlds, NumSleepingAtEnd));

	RecorderHash.Add(NumNeverSleepAfterWrite);
	RecorderHash.Add(NumNeverSleepAfterGravity);
	RecorderHash.Add(NumSleepingAtRest);
	RecorderHash.Add(NumNeverSleepAtEnd);
	RecorderHash.Add(NumSleepingAtEnd);
}

void FNetPhysEntitySleepSpec::RunSleepTypeOnJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpRestingBox(Context);
	if (!Body.IsValid())
	{
		return;
	}
	GetEntityHost(Fixture).SetServerSleepType(Body, /*bNeverSleep*/ true);
	Fixture.TickPhysicsFrames(60);
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const bool bHasBody = Fixture.TickUntil([this, Body, JoinerWorld]() { return Fixture.GetHost().GetPhysicsObject(Body, JoinerWorld) != nullptr && Fixture.IsTickOffsetAssigned(JoinerWorld - 1); }, 300);
	if (!Check(TEXT("ENT-28c.0"), bHasBody, TEXT("within 300 frames of joining the client has its tick offset and the body with a physics object")))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumResimsAtBody = Recorder.NumResims(JoinerWorld);
	Fixture.TickPhysicsFrames(150);
	FNetPhysStateRow JoinerRow;
	const bool bHasRow = GetLatestState(Fixture, JoinerWorld, Body, JoinerRow);
	const int32 NumResims = Recorder.NumResims(JoinerWorld) - NumResimsAtBody;
	LogValue(TEXT("JoinerNeverSleep"), JoinerRow.bNeverSleep ? 1.0 : 0.0);
	LogValue(TEXT("JoinerSleeping"), JoinerRow.bSleeping ? 1.0 : 0.0);
	LogValue(TEXT("JoinerResims"), NumResims);
	Check(TEXT("ENT-28c.1"), bHasRow && JoinerRow.bNeverSleep && !JoinerRow.bSleeping, FString::Printf(TEXT("5 s after it got the body the joining client's body has a sleep type that forbids sleeping: %d (expected: the server wrote never-sleep before the join) and is asleep: %d (not expected)"), JoinerRow.bNeverSleep ? 1 : 0, JoinerRow.bSleeping ? 1 : 0));
	/** A joiner may need a correction while it learns the body's state, as for any dynamic entity. */
	Check(TEXT("ENT-28c.2"), NumResims <= 2, FString::Printf(TEXT("in its first 150 frames with the resting body the joining client resimulated %d times; at most 2 expected: no run of resimulations"), NumResims));
	RecorderHash.Add(JoinerRow.bNeverSleep ? 1 : 0);
	RecorderHash.Add(NumResims);
}

void FNetPhysEntitySleepSpec::RunSleepTypeAfterRecreate(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::EntityCases;

	const FNetPhysBodyId Body = SetUpRestingBox(Context);
	if (!Body.IsValid())
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysEntityHost& EntityHost = GetEntityHost(Fixture);
	const int32 NumWorlds = Fixture.NumWorlds();
	EntityHost.SetServerSleepType(Body, /*bNeverSleep*/ true);
	Fixture.TickPhysicsFrames(30);
	const int32 NumNeverSleepBefore = CountNeverSleepWorlds(Body, NumWorlds);
	const Chaos::FConstPhysicsObjectHandle ObjectsBefore[3] = { Host.GetPhysicsObject(Body, ServerWorld), Host.GetPhysicsObject(Body, OwnerWorld), Host.GetPhysicsObject(Body, ObserverWorld) };

	/** Neither collidable nor queryable takes the physics body away on every machine; either on makes a new one. */
	EntityHost.SetServerMeshCollision(Body, false, false);
	Fixture.TickPhysicsFrames(10);
	EntityHost.SetServerMeshCollision(Body, true, true);
	const bool bBackEverywhere = Fixture.TickUntil([this, Body]() { return Fixture.GetHost().GetPhysicsObject(Body, ServerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, OwnerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, ObserverWorld) != nullptr; }, 60);
	Fixture.TickPhysicsFrames(30);
	const int32 NumObjectsChanged = (Host.GetPhysicsObject(Body, ServerWorld) != ObjectsBefore[0] ? 1 : 0) + (Host.GetPhysicsObject(Body, OwnerWorld) != ObjectsBefore[1] ? 1 : 0) + (Host.GetPhysicsObject(Body, ObserverWorld) != ObjectsBefore[2] ? 1 : 0);
	if (!Check(TEXT("ENT-28d.0"), NumNeverSleepBefore == NumWorlds && bBackEverywhere && NumObjectsChanged == 3, FString::Printf(TEXT("before the recreate the body's sleep type forbids sleeping in %d of %d worlds (all expected); after collidable and queryable went off and on the body has a physics object on every machine: %d, another one than before in %d of 3 worlds"), NumNeverSleepBefore, NumWorlds, bBackEverywhere ? 1 : 0, NumObjectsChanged)))
	{
		return;
	}
	const int32 NumNeverSleepAfter = CountNeverSleepWorlds(Body, NumWorlds);
	LogValue(TEXT("NeverSleepWorldsAfterRecreate"), NumNeverSleepAfter);
	Check(TEXT("ENT-28d.1"), NumNeverSleepAfter == NumWorlds, FString::Printf(TEXT("30 frames after the particle was recreated the body's sleep type forbids sleeping in %d of %d worlds; all expected: the sleep type written through the physics properties holds for the body, whatever particle stands for it"), NumNeverSleepAfter, NumWorlds));
	RecorderHash.Add(NumNeverSleepBefore);
	RecorderHash.Add(NumNeverSleepAfter);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
