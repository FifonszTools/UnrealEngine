// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Interface.h"
#include "UObject/Object.h"

#include "UhtEditorClassTestTypes.generated.h"

#if WITH_EDITOR
// A class declared inside WITH_EDITOR, the only type of its header. FoundationTests has no editor, and neither its parent
// nor its property types are declared in any module of the target, so UHT has to leave the class out.
UCLASS()
class UUhtEditorClassLeftOutTestObject : public UUhtTestBaseOutsideTheTarget
{
	GENERATED_BODY()

public:
	UPROPERTY()
	int32 Value = 0;

	UPROPERTY()
	FUhtTestStructOutsideTheTarget Struct;
};

// An interface declared inside WITH_EDITOR. FoundationTests has no editor, so UHT has to leave the interface and its native
// interface out; the function's parameter type isn't declared in any module of the target.
UINTERFACE()
class UUhtEditorInterfaceLeftOutTest : public UInterface
{
	GENERATED_BODY()
};

class IUhtEditorInterfaceLeftOutTest
{
	GENERATED_BODY()

public:
	UFUNCTION()
	virtual void TakeStruct(const FUhtTestStructOutsideTheTarget& Struct) = 0;
};
#endif // WITH_EDITOR

#if WITH_EDITOR != 0
// An interface whose comparison holds only with the editor, so UHT leaves it out like one inside #if WITH_EDITOR
UINTERFACE()
class UUhtComparedEditorOnlyInterfaceTest : public UInterface
{
	GENERATED_BODY()
};

class IUhtComparedEditorOnlyInterfaceTest
{
	GENERATED_BODY()

public:
	UFUNCTION()
	virtual void TakeStruct(const FUhtTestStructOutsideTheTarget& Struct) = 0;
};
#endif
