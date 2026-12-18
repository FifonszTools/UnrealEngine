// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "A2UIScriptBridge.generated.h"

/** How a script hands its result to the editor: the Python shim around every action and model script calls SetResult with the json text of the script's result. */
UCLASS()
class A2UIEDITOR_API UA2UIScriptBridge : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void SetResult(const FString& Json);

	/** The last result a script set, emptied by the read. */
	static FString TakeResult();
};
