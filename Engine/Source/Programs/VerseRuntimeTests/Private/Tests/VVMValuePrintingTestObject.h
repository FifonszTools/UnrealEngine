// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VVMValuePrintingTestObject.generated.h"

UCLASS()
class UVVMValuePrintingTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TObjectPtr<UVVMValuePrintingTestObject> OtherObject = nullptr;

	// A container for tests that need an element ref.
	UPROPERTY()
	TArray<int32> Numbers;

	// A container of optionals for testing VNativeRef::Set epoch refresh when unsetting an element.
	UPROPERTY()
	TArray<TOptional<int64>> Optionals;
};
