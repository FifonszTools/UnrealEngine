// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPlatform.h"

#include "Chaos/KinematicTargets.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInternalInterface.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/BoxComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/World.h"
#include "GameFramework/GameStateBase.h"
#include "Math/NumericLimits.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Net/UnrealNetwork.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/BodyInstance.h"

#include <atomic>

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPlatform)

/** The physics thread half of a platform driven by the server frame: gives the platform the kinematic target of every step, resimulated or not. */
class FNetPhysTestPlatformAsync : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>
{
public:
	FNetPhysTestPlatformAsync(const FNetPhysTestPlatformSetup& InSetup, Chaos::FConstPhysicsObjectHandle InPhysicsObject, double InStepSeconds)
		: StartServerFrame(InSetup.StartServerFrame)
		, Setup(InSetup)
		, PhysicsObject(InPhysicsObject)
		, StepSeconds(InStepSeconds)
	{
	}

	virtual FName GetFNameForStatId() const override
	{
		static const FLazyName StaticName("FNetPhysTestPlatformAsync");
		return StaticName;
	}

	/** The server frame the motion starts on: the setup's until the server orders another. */
	std::atomic<int32> StartServerFrame;

private:
	virtual void OnPreSimulate_Internal() override
	{
		Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
		Chaos::FWritePhysicsObjectInterface_Internal Interface = Chaos::FPhysicsObjectInternalInterface::GetWrite();
		Chaos::FPBDRigidParticleHandle* Particle = Interface.GetRigidParticle(PhysicsObject);
		if (Particle == nullptr || Particle->ObjectState() != Chaos::EObjectStateType::Kinematic)
		{
			return;
		}
		/** The target is where the step ends: the pose of the next server frame. */
		const int32 ServerFrame = RigidsSolver->GetCurrentFrame() + UE::NetworkPhysicsUtils::GetNetworkPhysicsTickOffset_Internal(RigidsSolver);
		const FTransform Target = Setup.GetPose(static_cast<double>(ServerFrame + 1 - StartServerFrame.load()) * StepSeconds);
		RigidsSolver->GetEvolution()->SetParticleKinematicTarget(Particle, Chaos::FKinematicTarget::MakePositionTarget(Target));
	}

	const FNetPhysTestPlatformSetup Setup;
	Chaos::FConstPhysicsObjectHandle PhysicsObject;
	const double StepSeconds;
};

FTransform FNetPhysTestPlatformSetup::GetPose(double SecondsSinceStart) const
{
	const double EndSeconds = NumPeriods > 0 ? static_cast<double>(NumPeriods) * static_cast<double>(TravelPeriodSeconds) : TNumericLimits<double>::Max();
	const double Seconds = FMath::Clamp(SecondsSinceStart, 0.0, EndSeconds);
	FVector Location = RestLocation;
	if (TravelPeriodSeconds > 0.0f)
	{
		Location += Travel * (0.5 * (1.0 - FMath::Cos(2.0 * UE_DOUBLE_PI * Seconds / static_cast<double>(TravelPeriodSeconds))));
	}
	const double YawSeconds = Seconds < 1.0 ? 0.5 * Seconds * Seconds : Seconds - 0.5;
	const FQuat Rotation(FVector::UpVector, FMath::DegreesToRadians(static_cast<double>(YawDegreesPerSecond) * YawSeconds));
	return FTransform(Rotation, Location);
}

ANetPhysTestPlatform::ANetPhysTestPlatform()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(false);
	SetNetUpdateFrequency(100.0f);

	Box = CreateDefaultSubobject<UBoxComponent>(TEXT("Box"));
	RootComponent = Box;
	Box->InitBoxExtent(FVector(250.0f, 250.0f, 25.0f));
	Box->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Box->SetMobility(EComponentMobility::Movable);
	Box->SetSimulatePhysics(false);
	/** The physics thread moves the platform of the ServerFrame drive: the game thread shows it where the simulation has it. */
	Box->BodyInstance.bUpdateKinematicFromSimulation = true;
}

void ANetPhysTestPlatform::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestPlatform, Setup);
	DOREPLIFETIME(ANetPhysTestPlatform, StartOrderServerFrame);
}

void ANetPhysTestPlatform::BeginPlay()
{
	Super::BeginPlay();

	if (!Box->GetUnscaledBoxExtent().Equals(Setup.HalfExtent))
	{
		Box->SetBoxExtent(Setup.HalfExtent, /*bUpdateOverlaps*/ false);
		Box->RecreatePhysicsState();
	}
	if (Setup.Drive != ENetPhysTestPlatformDrive::ServerFrame)
	{
		SetActorTickEnabled(true);
		return;
	}
	const UWorld* World = GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	if (Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr)
	{
		Async = Solver->CreateAndRegisterSimCallbackObject_External<FNetPhysTestPlatformAsync>(Setup, Box->GetPhysicsObjectByName(NAME_None), static_cast<double>(Solver->GetAsyncDeltaTime()));
		ApplyStartOrder();
	}
}

void ANetPhysTestPlatform::StartOnServerFrame(int32 ServerFrame)
{
	StartOrderServerFrame = ServerFrame;
	ApplyStartOrder();
	ForceNetUpdate();
}

void ANetPhysTestPlatform::OnRep_StartOrderServerFrame()
{
	ApplyStartOrder();
}

void ANetPhysTestPlatform::ApplyStartOrder()
{
	if (Async != nullptr && StartOrderServerFrame != INDEX_NONE)
	{
		Async->StartServerFrame.store(StartOrderServerFrame);
	}
}

void ANetPhysTestPlatform::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	const UWorld* World = GetWorld();
	FPhysScene* PhysScene = World ? World->GetPhysicsScene() : nullptr;
	Chaos::FPhysicsSolver* Solver = PhysScene ? PhysScene->GetSolver() : nullptr;
	if (Async != nullptr && Solver != nullptr)
	{
		Solver->UnregisterAndFreeSimCallbackObject_External(Async);
	}
	Async = nullptr;
	Super::EndPlay(EndPlayReason);
}

void ANetPhysTestPlatform::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	const UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}
	if (Setup.Drive == ENetPhysTestPlatformDrive::KeyframedFromServerTime)
	{
		const AGameStateBase* GameState = World->GetGameState();
		const double ServerSeconds = GameState ? GameState->GetServerWorldTimeSeconds() : World->GetTimeSeconds();
		const FTransform Pose = Setup.GetPose(ServerSeconds - Setup.StartServerSeconds);
		SetActorLocationAndRotation(Pose.GetLocation(), Pose.GetRotation(), /*bSweep*/ false, nullptr, ETeleportType::None);
	}
	else if (HasAuthority())
	{
		const FTransform Pose = Setup.GetPose(World->GetTimeSeconds() - Setup.StartServerSeconds);
		const ETeleportType Teleport = Setup.Drive == ENetPhysTestPlatformDrive::TeleportedEveryFrame ? ETeleportType::TeleportPhysics : ETeleportType::None;
		SetActorLocationAndRotation(Pose.GetLocation(), Pose.GetRotation(), /*bSweep*/ false, nullptr, Teleport);
	}
}

ANetPhysTestRespawner::ANetPhysTestRespawner()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetNetUpdateFrequency(100.0f);
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void ANetPhysTestRespawner::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestRespawner, Order);
}

void ANetPhysTestRespawner::Respawn(AActor* Target, const FVector& Location)
{
	Order.Target = Target;
	Order.Location = Location;
	++Order.Serial;
	CarryOut();
}

void ANetPhysTestRespawner::OnRep_Order()
{
	CarryOut();
}

void ANetPhysTestRespawner::CarryOut()
{
	AActor* Target = Order.Target;
	UPrimitiveComponent* Root = Target ? Cast<UPrimitiveComponent>(Target->GetRootComponent()) : nullptr;
	if (Root == nullptr || Order.Serial == LastSerialCarriedOut)
	{
		return;
	}
	LastSerialCarriedOut = Order.Serial;
	++NumRespawns;
	Target->SetActorLocation(Order.Location, /*bSweep*/ false, nullptr, ETeleportType::ResetPhysics);
	Root->SetPhysicsLinearVelocity(FVector::ZeroVector);
	Root->SetPhysicsAngularVelocityInDegrees(FVector::ZeroVector);
}
