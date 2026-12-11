// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"

#include "NativeObjectMemberBindingTestTypes.generated.h"

// An object, not a data asset, whose members the Object Property and Call Function native functions read.
UCLASS()
class UUAFNativeObjectMemberTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float Health = 0.0f;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector Location = FVector::ZeroVector;

	UFUNCTION(BlueprintPure, Category = "Test")
	float GetDoubleHealth() const
	{
		return Health * 2.0f;
	}

	UFUNCTION(BlueprintPure, Category = "Test")
	int32 GetRounded() const
	{
		return FMath::RoundToInt32(Health);
	}

	// Takes a parameter, so Call Function can't call it.
	UFUNCTION(BlueprintPure, Category = "Test")
	float Scale(float InFactor) const
	{
		return Health * InFactor;
	}
};

// A subclass, whose objects have the members the object class declares.
UCLASS()
class UUAFNativeObjectMemberDerivedTestObject : public UUAFNativeObjectMemberTestObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float Armor = 0.0f;
};

// An object of an unrelated class with members of the same names, which a call naming the other class's members doesn't read.
UCLASS()
class UUAFNativeObjectMemberOtherTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float Health = 0.0f;

	UFUNCTION(BlueprintPure, Category = "Test")
	float GetDoubleHealth() const
	{
		return Health * 2.0f;
	}
};
