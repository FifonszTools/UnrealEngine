// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIScriptBridge.h"

#include "Templates/UnrealTemplate.h"

static FString PendingScriptResult;

void UA2UIScriptBridge::SetResult(const FString& Json)
{
	PendingScriptResult = Json;
}

FString UA2UIScriptBridge::TakeResult()
{
	return MoveTemp(PendingScriptResult);
}
