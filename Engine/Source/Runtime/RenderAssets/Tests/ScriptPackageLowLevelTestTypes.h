// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Interface.h"
#include "UObject/Object.h"

#include "ScriptPackageLowLevelTestTypes.generated.h"

// Types of the RenderAssets tests module that keep the /Script/Engine path, as types moved out of Engine do with the UHT
// ScriptPackage specifier. ScriptPackageTests.cpp checks them without Engine. They copy Private/ScriptPackageTestTypes.h,
// which the editor tests use: module test builds compile RenderAssets with WITH_TESTS=0, which leaves those out. The names
// differ because UHT sees both in a module test build. RenderAssets.Build.cs keeps Tests/ out of RenderAssets itself, so
// the two never register in the same process.
#if WITH_TESTS

UENUM(ScriptPackage=Engine)
enum class EScriptPackageLowLevelTestEnum : uint8
{
	First,
	Second,
};

USTRUCT(ScriptPackage=Engine)
struct FScriptPackageLowLevelTestStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	UPROPERTY()
	EScriptPackageLowLevelTestEnum Enum = EScriptPackageLowLevelTestEnum::First;
};

UINTERFACE(ScriptPackage=Engine)
class UScriptPackageLowLevelTestInterface : public UInterface
{
	GENERATED_BODY()
};

class IScriptPackageLowLevelTestInterface
{
	GENERATED_BODY()
};

UCLASS(ScriptPackage=Engine)
class UScriptPackageLowLevelTestObject : public UObject, public IScriptPackageLowLevelTestInterface
{
	GENERATED_BODY()

public:
	UPROPERTY()
	FScriptPackageLowLevelTestStruct Struct;

	UPROPERTY()
	TObjectPtr<UScriptPackageLowLevelTestObject> Other;

	UFUNCTION()
	int32 Twice(int32 InValue) const
	{
		return InValue * 2;
	}
};

#endif // WITH_TESTS
