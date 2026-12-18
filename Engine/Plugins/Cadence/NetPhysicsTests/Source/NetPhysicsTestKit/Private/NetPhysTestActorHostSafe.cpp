// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestActorHost.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Components/PrimitiveComponent.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "Field/FieldSystemActor.h"
#include "Field/FieldSystemComponent.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestSafeActors.h"
#include "Tests/NetTestHelpers.h"

/** The Actor host's operations for game code around a body: commands the server sends, fixed-tick code, counted events, attachment, ownership. */
namespace UE::NetPhysics::Tests
{

void FNetPhysActorHost::AddBodyForce(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->AddForce(Acceleration, NAME_None, /*bAccelChange*/ true);
	}
}

void FNetPhysActorHost::PrepareBodyCommands()
{
	UWorld* ServerWorld = Fixture ? Fixture->GetServerWorld() : nullptr;
	if (ServerWorld != nullptr && !ServerRelay.IsValid())
	{
		FNetPhysScopedGWorld ServerGWorld(ServerWorld);
		ServerRelay = ServerWorld->SpawnActor<ANetPhysTestSafeRelay>(FVector::ZeroVector, FRotator::ZeroRotator);
	}
}

int32 FNetPhysActorHost::SendBodyCommand(FNetPhysBodyId Body, const FNetPhysBodyCommand& Command)
{
	PrepareBodyCommands();
	AActor* Target = FindBody(Body, FNetPhysFixture::ServerWorldIndex);
	ANetPhysTestSafeRelay* Relay = ServerRelay.Get();
	if (Relay == nullptr || Target == nullptr)
	{
		return INDEX_NONE;
	}
	FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
	FNetPhysTestSafeOrder Order;
	Order.Target = Target;
	Order.CommandIndex = NumCommandsSent++;
	Order.BodyIndex = Body.Index;
	Order.ServerFrame = Command.ServerFrame;
	Order.VelocityChange = Command.VelocityChange;
	Order.Force = Command.Force;
	Order.Torque = Command.Torque;
	if (Command.Transport == ENetPhysCommandTransport::Rpc)
	{
		Relay->SendByRpc(Order);
	}
	else
	{
		Relay->SendByProperty(Order);
	}
	return Order.CommandIndex;
}

TArray<FNetPhysBodyCommandRun> FNetPhysActorHost::GetBodyCommandRuns(int32 WorldIndex) const
{
	TArray<FNetPhysBodyCommandRun> Runs;
	const ANetPhysTestSafeRelay* Relay = ServerRelay.Get();
	if (Relay != nullptr && WorldIndex != FNetPhysFixture::ServerWorldIndex)
	{
		const UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
		const int32 ClientId = Fixture ? Fixture->GetClientId(WorldIndex - 1) : INDEX_NONE;
		const bool bCanResolve = TestWorlds != nullptr && ClientId != INDEX_NONE && TestWorlds->IsServerObjectReplicated(Relay);
		Relay = bCanResolve ? TestWorlds->FindReplicatedObjectOnClient(ServerRelay.Get(), static_cast<uint32>(ClientId)) : nullptr;
	}
	if (Relay == nullptr)
	{
		return Runs;
	}
	const TArray<FNetPhysTestSafeRun> RelayRuns = Relay->CopyRuns();
	Runs.Reserve(RelayRuns.Num());
	for (const FNetPhysTestSafeRun& RelayRun : RelayRuns)
	{
		FNetPhysBodyCommandRun& Run = Runs.AddDefaulted_GetRef();
		Run.CommandIndex = RelayRun.CommandIndex;
		Run.BodyIndex = RelayRun.BodyIndex;
		Run.LocalFrame = RelayRun.LocalFrame;
		Run.ServerFrame = RelayRun.ServerFrame;
		Run.bIsResim = RelayRun.bIsResim;
		Run.bHadTickOffset = RelayRun.bHadTickOffset;
	}
	return Runs;
}

void FNetPhysActorHost::StartBodyAsyncTick(FNetPhysBodyId Body, int32 WorldIndex, const FVector& Acceleration)
{
	UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (Root == nullptr || World == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(World);
	ANetPhysTestSafeAsyncTicker* Ticker = World->SpawnActor<ANetPhysTestSafeAsyncTicker>(FVector::ZeroVector, FRotator::ZeroRotator);
	if (Ticker == nullptr)
	{
		return;
	}
	Ticker->SetTarget(Root, Acceleration);
	AsyncTickers.SetNum(FMath::Max(AsyncTickers.Num(), WorldIndex + 1));
	AsyncTickers[WorldIndex].SetNum(FMath::Max(AsyncTickers[WorldIndex].Num(), Body.Index + 1));
	AsyncTickers[WorldIndex][Body.Index] = Ticker;
}

TArray<FNetPhysAsyncTickRow> FNetPhysActorHost::GetBodyAsyncTicks(FNetPhysBodyId Body, int32 WorldIndex) const
{
	TArray<FNetPhysAsyncTickRow> Rows;
	const ANetPhysTestSafeAsyncTicker* Ticker = (AsyncTickers.IsValidIndex(WorldIndex) && AsyncTickers[WorldIndex].IsValidIndex(Body.Index)) ? AsyncTickers[WorldIndex][Body.Index].Get() : nullptr;
	if (Ticker == nullptr)
	{
		return Rows;
	}
	Rows.Reserve(Ticker->GetTicks().Num());
	for (const FNetPhysTestSafeTick& Tick : Ticker->GetTicks())
	{
		FNetPhysAsyncTickRow& Row = Rows.AddDefaulted_GetRef();
		Row.LocalFrame = Tick.LocalFrame;
		Row.ServerFrame = Tick.ServerFrame;
		Row.bIsResim = Tick.bIsResim;
	}
	return Rows;
}

void FNetPhysActorHost::StartCountingBodyEvents(FNetPhysBodyId Body, int32 WorldIndex)
{
	AActor* Actor = FindBody(Body, WorldIndex);
	UPrimitiveComponent* Root = FindRoot(Body, WorldIndex);
	if (Actor == nullptr || Root == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
	UNetPhysTestSafeEventCounter* Counter = Actor->FindComponentByClass<UNetPhysTestSafeEventCounter>();
	if (Counter == nullptr)
	{
		Counter = NewObject<UNetPhysTestSafeEventCounter>(Actor);
		Counter->RegisterComponent();
	}
	Counter->StartCounting(Root);
}

FNetPhysBodyEventCounts FNetPhysActorHost::GetBodyEventCounts(FNetPhysBodyId Body, int32 WorldIndex) const
{
	FNetPhysBodyEventCounts Counts;
	const AActor* Actor = FindBody(Body, WorldIndex);
	if (const UNetPhysTestSafeEventCounter* Counter = Actor ? Actor->FindComponentByClass<UNetPhysTestSafeEventCounter>() : nullptr)
	{
		Counts.NumHits = Counter->NumHits;
		Counts.NumWakes = Counter->NumWakes;
		Counts.NumSleeps = Counter->NumSleeps;
	}
	return Counts;
}

void FNetPhysActorHost::AttachBody(FNetPhysBodyId Body, FNetPhysBodyId Parent, bool bWeld)
{
	AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex);
	UPrimitiveComponent* ParentRoot = FindRoot(Parent, FNetPhysFixture::ServerWorldIndex);
	if (Actor != nullptr && ParentRoot != nullptr)
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->AttachToComponent(ParentRoot, FAttachmentTransformRules(EAttachmentRule::KeepWorld, bWeld));
	}
}

void FNetPhysActorHost::DetachBody(FNetPhysBodyId Body)
{
	if (AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex))
	{
		FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
		Actor->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
	}
}

void FNetPhysActorHost::SetBodyOwner(FNetPhysBodyId Body, int32 OwnerClient)
{
	AActor* Actor = FindBody(Body, FNetPhysFixture::ServerWorldIndex);
	UE::Net::FTestWorlds* TestWorlds = Fixture ? Fixture->GetTestWorlds() : nullptr;
	if (Actor == nullptr || TestWorlds == nullptr || !OwnerClients.IsValidIndex(Body.Index))
	{
		return;
	}
	FNetPhysScopedGWorld ServerGWorld(Fixture->GetServerWorld());
	const int32 ClientId = OwnerClient != INDEX_NONE ? Fixture->GetClientId(OwnerClient) : INDEX_NONE;
	APlayerController* NewOwner = ClientId != INDEX_NONE ? TestWorlds->GetServerPlayerControllerOfClient(static_cast<uint32>(ClientId)) : nullptr;
	Actor->SetOwner(NewOwner);
	OwnerClients[Body.Index] = NewOwner != nullptr ? OwnerClient : INDEX_NONE;
}

void FNetPhysActorHost::RecreateBodyPhysicsState(FNetPhysBodyId Body, int32 WorldIndex)
{
	if (UPrimitiveComponent* Root = FindRoot(Body, WorldIndex))
	{
		FNetPhysScopedGWorld WorldScope(Fixture->GetWorld(WorldIndex));
		Root->RecreatePhysicsState();
	}
}

void FNetPhysActorHost::ApplyRadialForceField(int32 WorldIndex, const FVector& Center, float Magnitude)
{
	UWorld* World = Fixture ? Fixture->GetWorld(WorldIndex) : nullptr;
	if (World == nullptr)
	{
		return;
	}
	FNetPhysScopedGWorld WorldScope(World);
	FieldActors.SetNum(FMath::Max(FieldActors.Num(), WorldIndex + 1));
	AFieldSystemActor* FieldActor = FieldActors[WorldIndex].Get();
	if (FieldActor == nullptr)
	{
		FieldActor = World->SpawnActor<AFieldSystemActor>(FVector::ZeroVector, FRotator::ZeroRotator);
		FieldActors[WorldIndex] = FieldActor;
	}
	if (UFieldSystemComponent* FieldComponent = FieldActor ? FieldActor->GetFieldSystemComponent() : nullptr)
	{
		FieldComponent->ApplyRadialForce(/*Enabled*/ true, Center, Magnitude);
	}
}

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
