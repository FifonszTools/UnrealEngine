// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestPlatform.h"
#include "Tests/NetTestHelpers.h"

/** The Actor host's operations for a kinematic platform and for a body every machine puts somewhere else when it is told. */
namespace UE::NetPhysics::Tests
{

namespace Private
{
	static ENetPhysTestPlatformDrive GetPlatformActorDrive(ENetPhysPlatformDrive Drive)
	{
		switch (Drive)
		{
		case ENetPhysPlatformDrive::ReplicatedMover: return ENetPhysTestPlatformDrive::ReplicatedMover;
		case ENetPhysPlatformDrive::KeyframedFromServerTime: return ENetPhysTestPlatformDrive::KeyframedFromServerTime;
		case ENetPhysPlatformDrive::TeleportedEveryFrame: return ENetPhysTestPlatformDrive::TeleportedEveryFrame;
		default: return ENetPhysTestPlatformDrive::ServerFrame;
		}
	}
}

FNetPhysBodyId FNetPhysActorHost::SpawnPlatform(const FNetPhysPlatformParams& Params)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestPlatform* Platform = ServerWorld->SpawnActorDeferred<ANetPhysTestPlatform>(ANetPhysTestPlatform::StaticClass(), Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Platform == nullptr)
	{
		return FNetPhysBodyId();
	}
	FNetPhysTestPlatformSetup& Setup = Platform->Setup;
	Setup.Drive = Private::GetPlatformActorDrive(Params.Drive);
	Setup.RestLocation = Params.Location;
	Setup.HalfExtent = Params.HalfExtent;
	Setup.Travel = Params.Travel;
	Setup.TravelPeriodSeconds = Params.TravelPeriodSeconds;
	Setup.NumPeriods = Params.NumPeriods;
	Setup.YawDegreesPerSecond = Params.YawDegreesPerSecond;
	Setup.StartServerFrame = Params.StartServerFrame;
	const int32 NumFramesToStart = Params.StartServerFrame - Fixture->GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Setup.StartServerSeconds = ServerWorld->GetTimeSeconds() + static_cast<double>(NumFramesToStart) * static_cast<double>(Fixture->GetStepSeconds());
	/** A platform the server alone moves reaches the clients as replicated movement; the other two are moved by every machine itself. */
	Platform->SetReplicatingMovement(Params.Drive == ENetPhysPlatformDrive::ReplicatedMover || Params.Drive == ENetPhysPlatformDrive::TeleportedEveryFrame);
	Platform->FinishSpawning(Transform);
	OwnerClients.Add(INDEX_NONE);
	return FNetPhysBodyId{ ServerBodies.Add(Platform) };
}

void FNetPhysActorHost::RespawnBodyByNotify(FNetPhysBodyId Body, const FVector& Location)
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	AActor* Target = FindBody(Body, FNetPhysFixture::ServerWorldIndex);
	if (ServerWorld == nullptr || Target == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld ServerGWorld(ServerWorld);
	if (!ServerRespawner.IsValid())
	{
		ServerRespawner = ServerWorld->SpawnActor<ANetPhysTestRespawner>(FVector::ZeroVector, FRotator::ZeroRotator);
	}
	if (ANetPhysTestRespawner* Respawner = ServerRespawner.Get())
	{
		Respawner->Respawn(Target, Location);
	}
}

int32 FNetPhysActorHost::GetNumRespawnsByNotify(int32 WorldIndex) const
{
	const ANetPhysTestRespawner* Respawner = ServerRespawner.Get();
	if (Respawner != nullptr && WorldIndex != FNetPhysFixture::ServerWorldIndex)
	{
		const UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
		const int32 ClientId = Fixture ? Fixture->GetClientId(WorldIndex - 1) : INDEX_NONE;
		const bool bCanResolve = TestWorlds != nullptr && ClientId != INDEX_NONE && TestWorlds->IsServerObjectReplicated(Respawner);
		Respawner = bCanResolve ? TestWorlds->FindReplicatedObjectOnClient(ServerRespawner.Get(), static_cast<uint32>(ClientId)) : nullptr;
	}
	return Respawner ? Respawner->GetNumRespawns() : 0;
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
