// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFMPartialTestObject.h"
#include "UObject/UObjectPartials.h"
#include "UObject/WeakObjectPtr.h"
#include "AutoRTFMPartialTestPartials.generated.h"

// Only installed after the CDO has been constructed; kept alive through the final GC.
struct FAutoRTFMPartialTestState
{
	int32 Completed = 0;
	int32 BeginDestroys = 0;
	int32 Destructors = 0;
	int32 SubobjectsCreated = 0;
	// The last subobject CreateDefaultSubobjects created, set from the open so an abort doesn't roll it back
	FWeakObjectPtr LastSubobject;
	bool bAbortInConstructor = false;
	bool bAbortInCreateDefaultSubobjects = false;
	bool bRetryInConstructor = false;
	bool bRetried = false;
};

UPARTIAL(UAutoRTFMPartialTestObject)
struct FAutoRTFMTestPartial
{
	GENERATED_BODY()

	FAutoRTFMTestPartial();
	~FAutoRTFMTestPartial();
	void CreateDefaultSubobjects(const FObjectInitializer& ObjectInitializer);
	void BeginDestroy();

	// Normal resource-owning member, populated during closed construction.
	UPROPERTY()
	FString Data;

	// Created closed in CreateDefaultSubobjects, so an aborted construction rolls it back
	UPROPERTY()
	TObjectPtr<UAutoRTFMPartialTestSubobject> Subobject;

	static FAutoRTFMPartialTestState* State;
};
