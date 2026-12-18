// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestSafeActors.h"

#include "Chaos/Framework/PhysicsSolverBase.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeLock.h"
#include "Net/UnrealNetwork.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestSafeActors)

namespace UE::NetPhysics::Tests::Private
{
	static Chaos::FPhysicsSolver* GetSafeActorSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}
}

ANetPhysTestSafeRelay::ANetPhysTestSafeRelay()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetNetUpdateFrequency(100.0f);
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ANetPhysTestSafeRelay::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestSafeRelay, LatestOrder);
}

void ANetPhysTestSafeRelay::SendByRpc(const FNetPhysTestSafeOrder& Order)
{
	MulticastOrder(Order);
}

void ANetPhysTestSafeRelay::SendByProperty(const FNetPhysTestSafeOrder& Order)
{
	LatestOrder = Order;
	HandleOrder(Order);
}

void ANetPhysTestSafeRelay::MulticastOrder_Implementation(const FNetPhysTestSafeOrder& Order)
{
	HandleOrder(Order);
}

void ANetPhysTestSafeRelay::OnRep_LatestOrder()
{
	HandleOrder(LatestOrder);
}

void ANetPhysTestSafeRelay::HandleOrder(const FNetPhysTestSafeOrder& Order)
{
	UWorld* World = GetWorld();
	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetSafeActorSolver(World);
	UPrimitiveComponent* TargetRoot = Order.Target ? Cast<UPrimitiveComponent>(Order.Target->GetRootComponent()) : nullptr;
	/** An order whose target has not replicated here yet comes again through the property's notify once it has. */
	if (Solver == nullptr || TargetRoot == nullptr || HandledCommands.Contains(Order.CommandIndex))
	{
		return;
	}
	HandledCommands.Add(Order.CommandIndex);
	if (!RunLog.IsValid())
	{
		RunLog = MakeShared<FNetPhysTestSafeRunLog, ESPMode::ThreadSafe>();
	}
	if (Order.ServerFrame != INDEX_NONE && (!Order.Force.IsZero() || !Order.Torque.IsZero()))
	{
		/** As game code stamps a force for a server frame: the body instance converts the frame and schedules the force on this machine's step. */
		FAsyncPhysicsTimestamp Timestamp;
		Timestamp.ServerFrame = Order.ServerFrame;
		Timestamp.LocalFrame = 0;
		FBodyInstance* BodyInstance = TargetRoot->GetBodyInstance();
		if (BodyInstance != nullptr && !Order.Force.IsZero())
		{
			BodyInstance->AddForce(Order.Force, /*bAllowSubstepping*/ false, /*bAccelChange*/ true, Timestamp, World->GetFirstPlayerController());
		}
		if (BodyInstance != nullptr && !Order.Torque.IsZero())
		{
			BodyInstance->AddTorqueInRadians(Order.Torque, /*bAllowSubstepping*/ false, /*bAccelChange*/ true, Timestamp, World->GetFirstPlayerController());
		}
		return;
	}

	const APlayerController* PlayerController = World->GetFirstPlayerController();
	FNetPhysTestSafeRun Run;
	Run.CommandIndex = Order.CommandIndex;
	Run.BodyIndex = Order.BodyIndex;
	Run.bHadTickOffset = PlayerController != nullptr && PlayerController->IsLocalController() && PlayerController->GetNetworkPhysicsTickOffsetAssigned();

	Chaos::FConstPhysicsObjectHandle PhysicsObject = TargetRoot->GetPhysicsObjectByName(NAME_None);
	const FVector VelocityChange = Order.VelocityChange;
	const TSharedRef<FNetPhysTestSafeRunLog, ESPMode::ThreadSafe> Log = RunLog.ToSharedRef();
	auto Command = [Solver, PhysicsObject, VelocityChange, Log, Run]()
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject))
		{
			Particle->SetV(Particle->GetV() + VelocityChange);
		}
		FNetPhysTestSafeRun Row = Run;
		Row.LocalFrame = Solver->GetCurrentFrame();
		Row.ServerFrame = UE::NetworkPhysicsUtils::LocalToServerFrame(Row.LocalFrame, UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver));
		Row.bIsResim = static_cast<Chaos::FPhysicsSolverBase*>(Solver)->IsResimming();
		FScopeLock ScopeLock(&Log->Lock);
		Log->Runs.Add(Row);
	};

	if (Order.ServerFrame == INDEX_NONE)
	{
		Solver->EnqueueCommandImmediate(MoveTemp(Command));
		return;
	}
	/** The engine's conversion, which reads the offset from the world's physics replication: a world without a player controller of its own gets 0 and no null to trip over. */
	const int32 TickOffset = UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_External(World);
	const int32 LocalStep = UE::NetworkPhysicsUtils::ServerToLocalFrame(Order.ServerFrame, TickOffset);
	Solver->EnqueueCommandScheduled_External(LocalStep, MoveTemp(Command));
}

TArray<FNetPhysTestSafeRun> ANetPhysTestSafeRelay::CopyRuns() const
{
	if (!RunLog.IsValid())
	{
		return TArray<FNetPhysTestSafeRun>();
	}
	FScopeLock ScopeLock(&RunLog->Lock);
	return RunLog->Runs;
}

ANetPhysTestSafeAsyncTicker::ANetPhysTestSafeAsyncTicker()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	bAsyncPhysicsTickEnabled = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ANetPhysTestSafeAsyncTicker::SetTarget(UPrimitiveComponent* InTarget, const FVector& InAcceleration)
{
	Target = InTarget;
	Acceleration = InAcceleration;
}

void ANetPhysTestSafeAsyncTicker::AsyncPhysicsTickActor(float DeltaTime, float SimTime)
{
	Super::AsyncPhysicsTickActor(DeltaTime, SimTime);

	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetSafeActorSolver(GetWorld());
	if (Solver == nullptr)
	{
		return;
	}
	FNetPhysTestSafeTick Tick;
	Tick.LocalFrame = Solver->GetCurrentFrame();
	Tick.ServerFrame = Tick.LocalFrame + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver);
	Tick.bIsResim = static_cast<Chaos::FPhysicsSolverBase*>(Solver)->IsResimming();
	Ticks.Add(Tick);

	if (Target != nullptr)
	{
		if (FBodyInstanceAsyncPhysicsTickHandle Handle = Target->GetBodyInstanceAsyncPhysicsTickHandle())
		{
			Handle->AddForce(Acceleration * Handle->M());
		}
	}
}

void UNetPhysTestSafeEventCounter::StartCounting(UPrimitiveComponent* Primitive)
{
	if (Primitive == nullptr)
	{
		return;
	}
	Primitive->SetNotifyRigidBodyCollision(true);
	Primitive->BodyInstance.bGenerateWakeEvents = true;
	Primitive->OnComponentHit.AddUniqueDynamic(this, &UNetPhysTestSafeEventCounter::HandleHit);
	Primitive->OnComponentWake.AddUniqueDynamic(this, &UNetPhysTestSafeEventCounter::HandleWake);
	Primitive->OnComponentSleep.AddUniqueDynamic(this, &UNetPhysTestSafeEventCounter::HandleSleep);
}

void UNetPhysTestSafeEventCounter::HandleHit(UPrimitiveComponent* HitComponent, AActor* OtherActor, UPrimitiveComponent* OtherComponent, FVector NormalImpulse, const FHitResult& Hit)
{
	++NumHits;
}

void UNetPhysTestSafeEventCounter::HandleWake(UPrimitiveComponent* WakingComponent, FName BoneName)
{
	++NumWakes;
}

void UNetPhysTestSafeEventCounter::HandleSleep(UPrimitiveComponent* SleepingComponent, FName BoneName)
{
	++NumSleeps;
}
