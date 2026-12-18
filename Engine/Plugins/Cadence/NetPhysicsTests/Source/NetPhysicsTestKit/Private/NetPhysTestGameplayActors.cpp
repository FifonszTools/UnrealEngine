// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestGameplayActors.h"

#include "Chaos/Framework/PhysicsSolverBase.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeLock.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestGameplayActors)

namespace UE::NetPhysics::Tests::Private
{
	static Chaos::FPhysicsSolver* GetGameplayActorSolver(const UWorld* World)
	{
		FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
		return PhysScene ? PhysScene->GetSolver() : nullptr;
	}
}

ANetPhysTestCallbackOwner::ANetPhysTestCallbackOwner()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ANetPhysTestCallbackOwner::Own(Chaos::ISimCallbackObject* Callback)
{
	if (Callback != nullptr)
	{
		Callbacks.Add(Callback);
	}
}

void ANetPhysTestCallbackOwner::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetGameplayActorSolver(GetWorld()))
	{
		for (int32 CallbackIndex = 0; CallbackIndex < Callbacks.Num(); ++CallbackIndex)
		{
			Solver->UnregisterAndFreeSimCallbackObject_External(Callbacks[CallbackIndex]);
		}
	}
	Callbacks.Reset();
	Super::EndPlay(EndPlayReason);
}

ANetPhysTestClientImpulseRelay::ANetPhysTestClientImpulseRelay()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bOnlyRelevantToOwner = true;
	SetNetUpdateFrequency(100.0f);
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ANetPhysTestClientImpulseRelay::SendImpulse(AActor* Target, const FVector& VelocityChange, int32 ImpulseIndex)
{
	const UWorld* World = GetWorld();
	APlayerController* PlayerController = World ? World->GetFirstPlayerController() : nullptr;
	if (PlayerController == nullptr || Target == nullptr)
	{
		return;
	}
	/** The step this machine runs next and the server frame that step is, as the player controller of this machine converts them. */
	const FAsyncPhysicsTimestamp Timestamp = PlayerController->GetPhysicsTimestamp();
	Schedule(Target, VelocityChange, ImpulseIndex, Timestamp.LocalFrame, Timestamp.ServerFrame);
	ServerApplyImpulse(Target, VelocityChange, ImpulseIndex, Timestamp.ServerFrame);
}

void ANetPhysTestClientImpulseRelay::ServerApplyImpulse_Implementation(AActor* Target, FVector VelocityChange, int32 ImpulseIndex, int32 ServerFrame)
{
	/** The server's steps are the server frames: it schedules the frame the client named as it is. */
	Schedule(Target, VelocityChange, ImpulseIndex, ServerFrame, ServerFrame);
}

void ANetPhysTestClientImpulseRelay::Schedule(AActor* Target, const FVector& VelocityChange, int32 ImpulseIndex, int32 LocalFrame, int32 NamedServerFrame)
{
	Chaos::FPhysicsSolver* Solver = UE::NetPhysics::Tests::Private::GetGameplayActorSolver(GetWorld());
	const UPrimitiveComponent* TargetRoot = Target ? Cast<UPrimitiveComponent>(Target->GetRootComponent()) : nullptr;
	if (Solver == nullptr || TargetRoot == nullptr)
	{
		return;
	}
	if (!RunLog.IsValid())
	{
		RunLog = MakeShared<FNetPhysTestClientImpulseRunLog, ESPMode::ThreadSafe>();
	}
	FNetPhysTestClientImpulseRun Run;
	Run.ImpulseIndex = ImpulseIndex;
	Run.NamedServerFrame = NamedServerFrame;
	Chaos::FConstPhysicsObjectHandle PhysicsObject = TargetRoot->GetPhysicsObjectByName(NAME_None);
	const TSharedRef<FNetPhysTestClientImpulseRunLog, ESPMode::ThreadSafe> Log = RunLog.ToSharedRef();
	Solver->EnqueueCommandScheduled_External(LocalFrame, [Solver, PhysicsObject, VelocityChange, Log, Run]()
	{
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		if (Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject))
		{
			Particle->SetV(Particle->GetV() + VelocityChange);
		}
		FNetPhysTestClientImpulseRun Row = Run;
		Row.LocalFrame = Solver->GetCurrentFrame();
		Row.ServerFrame = Row.LocalFrame + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(Solver);
		Row.bIsResim = static_cast<Chaos::FPhysicsSolverBase*>(Solver)->IsResimming();
		FScopeLock ScopeLock(&Log->Lock);
		Log->Runs.Add(Row);
	});
}

TArray<FNetPhysTestClientImpulseRun> ANetPhysTestClientImpulseRelay::CopyRuns() const
{
	if (!RunLog.IsValid())
	{
		return TArray<FNetPhysTestClientImpulseRun>();
	}
	FScopeLock ScopeLock(&RunLog->Lock);
	return RunLog->Runs;
}
