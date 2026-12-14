// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/InstancedStruct.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "StructurePropertyNodeTests.generated.h"

#if WITH_EDITORONLY_DATA

UCLASS(EditInlineNew, DefaultToInstanced, HideDropdown)
class UStructurePropertyNodeTestInlineObject : public UObject
{
	GENERATED_BODY()
public:

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 InlineValue = 0;
};

USTRUCT(meta = (Hidden))
struct FStructurePropertyNodeTestBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 SharedValue = 0;

	UPROPERTY(EditAnywhere, Category = "Test")
	TArray<int32> SharedArray;

	UPROPERTY(EditAnywhere, Instanced, Category = "Test")
	TObjectPtr<UStructurePropertyNodeTestInlineObject> SharedObject;

	UPROPERTY(EditAnywhere, Category = "Test")
	bool bSharedCondition = false;

	UPROPERTY(EditAnywhere, Category = "Test", meta = (EditCondition = "bSharedCondition"))
	int32 ConditionalValue = 0;
};

USTRUCT(meta = (Hidden))
struct FStructurePropertyNodeTestDerivedA : public FStructurePropertyNodeTestBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	float ValueA = 0.f;
};

USTRUCT(meta = (Hidden))
struct FStructurePropertyNodeTestDerivedB : public FStructurePropertyNodeTestBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	bool bValueB = false;
};

USTRUCT(meta = (Hidden))
struct FStructurePropertyNodeTestUnrelated
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	int64 OtherValue = 0;
};

UCLASS(HideDropdown)
class UStructurePropertyNodeTestInstancedStructOwner : public UObject
{
	GENERATED_BODY()
public:

	UPROPERTY(EditAnywhere, Category = "Test")
	FInstancedStruct Value;
};

#endif // WITH_EDITORONLY_DATA
