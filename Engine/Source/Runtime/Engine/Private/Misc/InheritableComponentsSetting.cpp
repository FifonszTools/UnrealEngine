// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/InheritableComponentsSetting.h"

#include "CoreGlobals.h"
#include "Misc/CachedConfigReads.h"
#include "Misc/CoreMisc.h"

bool UE::Engine::Private::IsInheritableComponentsEnabled()
{
	static const FBoolConfigValueHelper EnableInheritableComponents(TEXT("Kismet"), TEXT("bEnableInheritableComponents"), GEngineIni);
	UE_PROVIDE_CACHED_CONFIG_VALUE_READ(TEXT("Kismet"), TEXT("bEnableInheritableComponents"), GEngineIni);
	return EnableInheritableComponents;
}
