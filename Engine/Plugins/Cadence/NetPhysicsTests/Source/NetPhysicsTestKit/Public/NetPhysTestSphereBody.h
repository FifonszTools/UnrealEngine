// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "GameFramework/Actor.h"
#include "NetPhysTestActors.h"
#include "UObject/ObjectPtr.h"
#include "NetPhysTestSphereBody.generated.h"

class USphereComponent;

/** A replicated actor whose root is one simulated sphere: the round body of the Actor host. Its radius is the X half extent of its setup. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestSphereBody : public AActor
{
	GENERATED_BODY()

public:
	ANetPhysTestSphereBody();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	USphereComponent* GetSphere() const
	{
		return Sphere;
	}

	UPROPERTY(Replicated)
	FNetPhysTestBodySetup Setup;

private:
	UPROPERTY()
	TObjectPtr<USphereComponent> Sphere;
};
