// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/WorldSettings.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestPawnActions.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Tests/NetTestHelpers.h"

/** The networked action operations of the actor host. */
namespace UE::NetPhysics::Tests
{

UClass* FNetPhysActorHost::SelectActionPawnClass(const FNetPhysPawnParams& Params)
{
	if (!Params.bIsPawn)
	{
		return ANetPhysTestActionActor::StaticClass();
	}
	if (Params.Component != ENetPhysPawnComponent::DefaultSubobject || !Params.bSetNetAddressable)
	{
		return nullptr;
	}
	if (Params.Registration == ENetPhysDriveRegistration::None)
	{
		return ANetPhysTestActionOnlyPawn::StaticClass();
	}
	if (Params.Registration != ENetPhysDriveRegistration::AtInitialize || Params.Model == ENetPhysPawnModel::LegacyInputOnly)
	{
		return nullptr;
	}
	return Params.Model == ENetPhysPawnModel::Payload ? ANetPhysTestActionPayloadPawn::StaticClass() : ANetPhysTestActionPawn::StaticClass();
}

void FNetPhysActorHost::PrepareActionPawn(AActor& Pawn, const FNetPhysPawnParams& Params)
{
	Pawn.SetNetUpdateFrequency(Params.Actions.NetUpdateFrequency);
}

FNetPhysBodyId FNetPhysActorHost::SpawnActionActor(const FNetPhysPawnParams& Params)
{
	UWorld* ServerWorld = Fixture->GetServerWorld();
	UE::Net::FTestWorlds* TestWorlds = Fixture->GetTestWorlds();
	const bool bActionOnly = Params.Registration == ENetPhysDriveRegistration::None;
	const bool bIsBuilt = Params.Component == ENetPhysPawnComponent::DefaultSubobject && (bActionOnly || (Params.Registration == ENetPhysDriveRegistration::AtInitialize && Params.Model == ENetPhysPawnModel::Legacy));
	if (!bIsBuilt)
	{
		return FNetPhysBodyId();
	}
	const int32 ClientId = Params.OwnerClient != INDEX_NONE ? Fixture->GetClientId(Params.OwnerClient) : INDEX_NONE;
	AActor* Owner = FindBody(Params.OwnerBody, FNetPhysFixture::ServerWorldIndex);
	if (Owner == nullptr && ClientId != INDEX_NONE)
	{
		Owner = TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId));
	}
	UClass* ActorClass = bActionOnly ? ANetPhysTestActionOnlyActor::StaticClass() : ANetPhysTestActionActor::StaticClass();
	const FTransform Transform(FQuat::Identity, Params.Location);
	ANetPhysTestDrivenActor* Actor = ServerWorld->SpawnActorDeferred<ANetPhysTestDrivenActor>(ActorClass, Transform, Owner, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Actor == nullptr)
	{
		return FNetPhysBodyId();
	}
	PrepareActionPawn(*Actor, Params);
	Actor->FinishSpawning(Transform);
	UNetworkPhysicsComponent* NetworkPhysicsComponent = Actor->GetDrive()->GetNetworkPhysicsComponent();
	if (Params.bServerRelaysLocalInputs && NetworkPhysicsComponent != nullptr)
	{
		NetworkPhysicsComponent->SetIsRelayingLocalInputs(true);
	}
	OwnerClients.Add(Params.OwnerClient);
	return FNetPhysBodyId{ ServerBodies.Add(Actor) };
}

UNetPhysTestActionComponent* FNetPhysActorHost::FindActionComponent(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	const AActor* Actor = FindBody(Pawn, WorldIndex);
	return Actor ? Actor->FindComponentByClass<UNetPhysTestActionComponent>() : nullptr;
}

const UObject* FNetPhysActorHost::FindActionSource(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysActionSource Source, int32 SourceBodyIndex) const
{
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (World == nullptr)
	{
		return nullptr;
	}
	switch (Source)
	{
	case ENetPhysActionSource::Body:
		return FindBody(SourceBodyIndex != INDEX_NONE ? FNetPhysBodyId{ SourceBodyIndex } : Pawn, WorldIndex);
	case ENetPhysActionSource::LevelObject:
		return World->GetWorldSettings();
	case ENetPhysActionSource::LocalObject:
	{
		LocalActionSources.SetNum(FMath::Max(LocalActionSources.Num(), WorldIndex + 1));
		if (!LocalActionSources[WorldIndex].IsValid())
		{
			/** Spawned at runtime and not replicated: no name the network can find it by and no handle in the replication system. */
			FNetPhysScopedGWorld WorldScope(World);
			LocalActionSources[WorldIndex] = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity);
		}
		return LocalActionSources[WorldIndex].Get();
	}
	default:
		return nullptr;
	}
}

void FNetPhysActorHost::EnqueuePawnAction(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request)
{
	UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex);
	if (Actions == nullptr)
	{
		return;
	}
	const UObject* SourceObject = FindActionSource(Pawn, WorldIndex, Request.Source, Request.SourceBodyIndex);
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	Actions->Enqueue(Request, SourceObject);
}

FNetPhysPawnActionLog FNetPhysActorHost::GetPawnActionLog(FNetPhysBodyId Pawn, int32 WorldIndex) const
{
	FNetPhysPawnActionLog Result;
	if (!Pawn.IsValid() || WorldIndex < 0)
	{
		return Result;
	}
	ActionLogs.SetNum(FMath::Max(ActionLogs.Num(), WorldIndex + 1));
	TArray<TSharedPtr<FNetPhysTestActionLog, ESPMode::ThreadSafe>>& KnownLogs = ActionLogs[WorldIndex];
	KnownLogs.SetNum(FMath::Max(KnownLogs.Num(), Pawn.Index + 1));
	if (const UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex))
	{
		Result.bExists = true;
		if (Actions->GetLog().IsValid())
		{
			KnownLogs[Pawn.Index] = Actions->GetLog();
		}
	}
	if (const TSharedPtr<FNetPhysTestActionLog, ESPMode::ThreadSafe>& Log = KnownLogs[Pawn.Index])
	{
		FScopeLock ScopeLock(&Log->Lock);
		Result.Applied = Log->Applied;
		Result.Received = Log->Received;
		Result.NumAppliesAfterShutdown = Log->NumAppliesAfterShutdown;
		Result.NumResims = Log->NumResims;
	}
	return Result;
}

uint32 FNetPhysActorHost::GetPawnActionSourceId(FNetPhysBodyId Pawn, int32 WorldIndex, ENetPhysActionSource Source, FNetPhysBodyId SourceBody) const
{
	const UObject* SourceObject = FindActionSource(Pawn, WorldIndex, Source, SourceBody.Index);
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	return UE::NetworkPhysicsUtils::GetNetworkStableHash_External(SourceObject);
}

void FNetPhysActorHost::SetPawnActionHandler(FNetPhysBodyId Pawn, int32 WorldIndex, bool bEnabled)
{
	if (UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Actions->SetHandlerEnabled(bEnabled);
	}
}

void FNetPhysActorHost::SendPawnActionToServer(FNetPhysBodyId Pawn, int32 WorldIndex, const FNetPhysActionRequest& Request, uint16 ActionId, int32 ServerFrame)
{
	if (UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Actions->SendToServer(Request, ActionId, ServerFrame);
	}
}

void FNetPhysActorHost::SetPawnActionOtherBody(FNetPhysBodyId Pawn, int32 WorldIndex, FNetPhysBodyId Body)
{
	if (UNetPhysTestActionComponent* Actions = FindActionComponent(Pawn, WorldIndex))
	{
		Actions->SetOtherPhysicsObject(GetPhysicsObject(Body, WorldIndex));
	}
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
