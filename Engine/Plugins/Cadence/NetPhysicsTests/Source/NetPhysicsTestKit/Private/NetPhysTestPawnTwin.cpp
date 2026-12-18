// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnTwin.h"

#include "Components/BoxComponent.h"
#include "Engine/CollisionProfile.h"
#include "PhysicsEngine/BodyInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnTwin)

ANetPhysTestTwinPawn::ANetPhysTestTwinPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	/** Attached so every machine places it from the pawn's spawn transform; a simulated body leaves its parent when it begins play. */
	SecondBox = CreateDefaultSubobject<UBoxComponent>(TEXT("SecondBox"));
	SecondBox->SetupAttachment(GetBox());
	SecondBox->SetRelativeLocation(FVector(0.0, SecondBoxOffset, 0.0));
	SecondBox->InitBoxExtent(FVector(HalfExtent));
	SecondBox->BodyInstance.SetMassOverride(MassKg, true);
	SecondBox->SetCollisionProfileName(UCollisionProfile::PhysicsActor_ProfileName);
	SecondBox->SetSimulatePhysics(true);
	SecondBox->BodyInstance.SleepFamily = ESleepFamily::Custom;
	SecondBox->BodyInstance.CustomSleepThresholdMultiplier = 0.0f;

	SecondDrive = CreateDefaultSubobject<UNetPhysTestDriveComponent>(TEXT("SecondDrive"));
	SecondDrive->SetDrivenBody(SecondBox);
}

ANetPhysTestTwinPayloadPawn::ANetPhysTestTwinPayloadPawn(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	GetDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
	GetSecondDrive()->SetStructure(ENetPhysPawnModel::Payload, ENetPhysDriveRegistration::AtInitialize, /*bInAddComponentAtInitialize*/ false);
}
