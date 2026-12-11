// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"

#include "AIAssistantStagingBackendTestObject.generated.h"

/** Object whose edits the staging backend specs capture and roll back. */
UCLASS()
class UAIAssistantStagingBackendTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	int32 IntValue = 0;
};
