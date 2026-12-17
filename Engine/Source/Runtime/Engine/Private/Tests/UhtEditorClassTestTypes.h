// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Interface.h"
#include "UObject/Object.h"
#if WITH_TESTS && WITH_EDITOR
#include "Tests/UhtEditorClassTestBase.h"
#endif

#include "UhtEditorClassTestTypes.generated.h"

#if WITH_TESTS
#if WITH_EDITOR
// An Engine interface declared inside WITH_EDITOR. Game targets don't have it, and UHT leaves it and its native interface out of them.
UINTERFACE(MinimalAPI, meta = (CannotImplementInterfaceInBlueprint))
class UUhtEditorInterfaceTest : public UInterface
{
	GENERATED_BODY()
};

class IUhtEditorInterfaceTest
{
	GENERATED_BODY()

public:
	virtual int32 GetEditorInterfaceValue() const = 0;
};

// An Engine class declared inside WITH_EDITOR whose parent and property types are in MaterialBuild, which only editor
// targets give Engine. Game targets don't have the class, and UHT leaves it out of them. Test builds only.
UCLASS()
class UUhtEditorClassTestObject : public UUhtEditorClassTestBase, public IUhtEditorInterfaceTest
{
	GENERATED_BODY()

public:
	virtual int32 GetEditorInterfaceValue() const override
	{
		return 42;
	}

	UPROPERTY()
	FUhtEditorClassTestStruct Struct;

	UPROPERTY()
	TObjectPtr<UUhtEditorClassTestBase> Other;

	/**
	 * UHT accepts a Serialize declared directly in the body of a class inside WITH_EDITOR, also when a preprocessor block
	 * follows it. Counts calls for the test.
	 */
	virtual void Serialize(FArchive& Ar) override
	{
		Super::Serialize(Ar);
		++SerializeCalls;
	}

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	int32 EditorOnlyValue = 0;
#endif

	int32 SerializeCalls = 0;
};
#endif // WITH_EDITOR
#endif // WITH_TESTS
