// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestSphereBody.h"

#include "Components/SphereComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/ReplicatedState.h"
#include "Net/UnrealNetwork.h"
#include "NetPhysTestLog.h"
#include "PhysicsEngine/BodyInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestSphereBody)

ANetPhysTestSphereBody::ANetPhysTestSphereBody()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	Sphere = CreateDefaultSubobject<USphereComponent>(TEXT("Sphere"));
	RootComponent = Sphere;
	Sphere->InitSphereRadius(50.0f);
	Sphere->BodyInstance.SetMassOverride(100.0f, true);
	Sphere->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	Sphere->SetSimulatePhysics(true);
	Sphere->BodyInstance.SleepFamily = ESleepFamily::Custom;
	Sphere->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;
}

void ANetPhysTestSphereBody::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestSphereBody, Setup);
}

void ANetPhysTestSphereBody::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	FRepMovement& Movement = GetReplicatedMovement_Mutable();
	Movement.LocationQuantizationLevel = Setup.LocationQuantization;
	Movement.VelocityQuantizationLevel = Setup.VelocityQuantization;
	Movement.RotationQuantizationLevel = Setup.RotationQuantization;

	Sphere->SetSphereRadius(static_cast<float>(Setup.HalfExtent.X), /*bUpdateOverlaps*/ false);
	Sphere->BodyInstance.SetMassOverride(Setup.MassKg, true);
	Sphere->BodyInstance.bUseCCD = Setup.bUseCCD;
	Sphere->BodyInstance.SleepFamily = Setup.bAllowSleep ? ESleepFamily::Normal : ESleepFamily::Custom;
	Sphere->BodyInstance.CustomSleepThresholdMultiplier = Setup.bAllowSleep ? 1.0f : 0.0f;
	Sphere->RecreatePhysicsState();
	Sphere->SetEnableGravity(Setup.bEnableGravity);
	Sphere->SetLinearDamping(Setup.LinearDamping);
	Sphere->SetAngularDamping(Setup.AngularDamping);
	if (!Setup.bSimulatePhysics)
	{
		Sphere->SetSimulatePhysics(false);
	}
	if (Setup.bHasSettings)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "The sphere test body carries no network physics settings component; spawn a box for a case about per-actor settings");
	}
}
