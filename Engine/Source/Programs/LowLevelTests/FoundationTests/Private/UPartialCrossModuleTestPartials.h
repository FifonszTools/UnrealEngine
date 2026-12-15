// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CrossModulePartialOwnerPartials.h"
#include "UPartialCrossModuleTestClasses.h"
#include "UPartialTestClasses.h"
#include "UPartialCrossModuleTestPartials.generated.h"

// Partial in another module than its class (FoundationTestsPartialOwner). The modules are loaded together, so the class is laid out with it.
// Implements an interface on behalf of the class
UPARTIAL(UCrossModulePartialOwnerObject)
struct FCrossModulePartial final : public ICrossModulePartialInterface
{
	GENERATED_BODY()

	UPROPERTY()
	int32 CrossModuleValue = 31;

	UPROPERTY()
	FString CrossModuleString = TEXT("CrossModule");

	UFUNCTION()
	int32 GetOwnerAndPartialValue() const { return GetOwner().OwnerValue + CrossModuleValue; }

	virtual int32 GetCrossModuleValue() const override { return CrossModuleValue + 1; }
};

// Sorts before the partial in the module of the class, and has a larger alignment than it
UPARTIAL(UCrossModulePartialOwnerObject)
struct FCrossModuleAnotherPartial
{
	GENERATED_BODY()

	UPROPERTY()
	int64 AnotherValue = 41;

	// The only instanced reference of the class, which its module doesn't know about
	UPROPERTY(Instanced)
	TObjectPtr<UObject> AnotherSubobject;
};

// Creates a default subobject of a class the module of its owner can't name, like a partial in a higher module on a class of a lower one.
// Its owner's CDO is built after the partial is linked, so the CDO has the subobject too
UPARTIAL(UCrossModulePartialOwnerObject)
struct FCrossModuleSubobjectPartial
{
	GENERATED_BODY()

	void CreateDefaultSubobjects(const FObjectInitializer& ObjectInitializer)
	{
		CrossModuleSubobject = ObjectInitializer.CreateDefaultSubobject<UPartialDefaultSubobject>(&GetOwner(), TEXT("CrossModuleSubobject"));
	}

	UPROPERTY()
	TObjectPtr<UPartialDefaultSubobject> CrossModuleSubobject;
};

// Overrides a partial from the module of the base class
UPARTIAL(UCrossModuleDerivedPartialOwnerObject)
struct FCrossModuleOverridingPartial : public FCrossModuleOwnerModulePartial
{
	GENERATED_BODY()

	virtual int32 GetKind() const override { return 2; }

	UFUNCTION()
	int32 GetDerivedOwnerValue() const { return GetOwner().DerivedOwnerValue; }
};
