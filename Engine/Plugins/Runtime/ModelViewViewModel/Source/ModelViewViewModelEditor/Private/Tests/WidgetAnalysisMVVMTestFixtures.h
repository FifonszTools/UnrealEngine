// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Blueprint/UserWidget.h"
#include "MVVMViewModelBase.h"
#include "WidgetAnalysisMVVMTestFixtures.generated.h"

/** Test-only ViewModel used as the second hop of a multi-hop source path ("Inventory.Count"), so
 *  unconnected-detection tests can assert on how the *root* of such a path is classified. */
UCLASS(Hidden, hidedropdown)
class UWidgetConnectionMapperTestNestedViewModel : public UMVVMViewModelBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, FieldNotify, Category = "Test")
	int32 Count = 0;
};

/** Test-only ViewModel with a known FieldNotify property and an Inventory field that roots a
 *  multi-hop source path. */
UCLASS(Hidden, hidedropdown)
class UWidgetConnectionMapperTestViewModel : public UMVVMViewModelBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, FieldNotify, Category = "Test")
	int32 TestField = 0;

	UPROPERTY(BlueprintReadWrite, FieldNotify, Category = "Test")
	TObjectPtr<UWidgetConnectionMapperTestNestedViewModel> Inventory;

	UFUNCTION(BlueprintCallable, Category = "Test")
	void HandleActionClicked()
	{
	}
};

/** Test-only ViewModel with an FName source; separate from UWidgetConnectionMapperTestViewModel, whose fields the row-count tests enumerate. */
UCLASS(Hidden, hidedropdown)
class UWidgetConnectionMapperTestNameViewModel : public UMVVMViewModelBase
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, FieldNotify, Category = "Test")
	FName NameField;
};

/** Struct with no conversion function to bridge to it, so bindings targeting it are Unbridgeable.
 *  A struct rather than a UObject because object pin compatibility is too permissive. */
USTRUCT(BlueprintType)
struct FWidgetConnectionMapperTestExoticStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Dummy = 0;
};

/** Test-only widget exposing MVVM destination properties for the misconfiguration-detection tests:
 *  IntDestination is type-compatible with TestField (Connected case); TextDestination is
 *  mismatched but has a real conversion function (Fixable); ExoticDestination is mismatched with
 *  no conversion function anywhere (Unbridgeable); FloatDestination only has functions that need
 *  more inputs than NameField (Unbridgeable); ReadOnlyIntDestination is type-compatible but
 *  BlueprintReadOnly, which IsBindingValid rejects outright regardless of type (Unknown). */
UCLASS(Hidden, hidedropdown)
class UWidgetConnectionMapperTestWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadWrite, Category = "Test")
	int32 IntDestination = 0;

	UPROPERTY(BlueprintReadWrite, Category = "Test")
	FText TextDestination;

	UPROPERTY(BlueprintReadWrite, Category = "Test")
	FWidgetConnectionMapperTestExoticStruct ExoticDestination;

	UPROPERTY(BlueprintReadWrite, Category = "Test")
	float FloatDestination = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "Test")
	int32 ReadOnlyIntDestination = 0;
};
