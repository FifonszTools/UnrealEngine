// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestPawn.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestPawnTwin.generated.h"

class UBoxComponent;

/** A test pawn with a second simulated box and a second drive: two network physics components on one actor, one per body. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestTwinPawn : public ANetPhysTestPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestTwinPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	UBoxComponent* GetSecondBox() const
	{
		return SecondBox;
	}

	UNetPhysTestDriveComponent* GetSecondDrive() const
	{
		return SecondDrive;
	}

	/** How far the second box starts from the first, along Y, in cm. */
	static constexpr float SecondBoxOffset = 400.0f;

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> SecondBox;

	UPROPERTY()
	TObjectPtr<UNetPhysTestDriveComponent> SecondDrive;
};

/** As ANetPhysTestTwinPawn, with both drives on the payload data model. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestTwinPayloadPawn : public ANetPhysTestTwinPawn
{
	GENERATED_BODY()

public:
	ANetPhysTestTwinPayloadPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());
};
