// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFMPartialTestObject.generated.h"

UCLASS(Partial)
class UAutoRTFMPartialTestObject : public UObject
{
	GENERATED_BODY()
};

// Default subobject that FAutoRTFMTestPartial creates in CreateDefaultSubobjects
UCLASS()
class UAutoRTFMPartialTestSubobject : public UObject
{
	GENERATED_BODY()
};
