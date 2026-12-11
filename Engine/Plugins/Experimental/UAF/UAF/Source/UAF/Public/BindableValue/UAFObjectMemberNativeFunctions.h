// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#include "UAFObjectMemberNativeFunctions.generated.h"

/**
 * Names a function of a class, such as a getter.
 * A call calls it only on an object of the class that declares it, or of a subclass. A Blueprint override in a subclass isn't called.
 */
USTRUCT()
struct FUAFObjectFunctionReference
{
	GENERATED_BODY()

	/** The function. Its owner is the class that declares it. */
	UPROPERTY(EditAnywhere, Category = "Function")
	TObjectPtr<UFunction> Function;
};

/**
 * Native functions that read a property of, or call a function on, any object.
 * They run on whatever thread a bindable resolves on, usually an animation worker thread, while the game thread can change the object.
 * They are for power users who know the object doesn't change while the animation reads it.
 */
namespace UE::UAF::ObjectMember
{
	/** The id of Object Property, which reads a property of an object. Assets store it. */
	inline const FName ObjectPropertyId(TEXT("ObjectProperty"));

	/** The id of Call Function, which calls a function of an object and reads its return value. Assets store it. */
	inline const FName CallFunctionId(TEXT("CallFunction"));

	/** The input that holds the object. */
	inline const FName ObjectInput(TEXT("Object"));

	/** The input of Object Property that names the property, an FUAFObjectFieldReference. */
	inline const FName FieldInput(TEXT("Field"));

	/** The input of Call Function that names the function, an FUAFObjectFunctionReference. */
	inline const FName FunctionInput(TEXT("Function"));

	/** Whether Call Function can call InFunction: its only parameter is its return value, of a type a bindable can take. */
	UAF_API bool IsCallableFunction(const UFunction* InFunction);
}
