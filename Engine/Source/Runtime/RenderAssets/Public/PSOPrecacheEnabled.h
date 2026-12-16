// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API RENDERASSETS_API

class FAutoConsoleVariableRef;

/** What PSO precaching does with the PSOs it collects: compile them, or only preload their shaders. */
enum class EPSOPrecacheMode : uint8
{
	PSO = 0,
	PreloadShader = 1,
};

/** r.PSOPrecache.Mode. Exported so that a module above this one can bind a change handler to it. */
extern UE_API FAutoConsoleVariableRef CVarPSOPrecacheMode;

/** The mode set by r.PSOPrecache.Mode. */
UE_API EPSOPrecacheMode GetPSOPrecacheMode();

/** Whether shaders are preloaded dynamically, in place of compiling full PSOs. */
UE_API bool IsPSOShaderPreloadingEnabled();

#undef UE_API
