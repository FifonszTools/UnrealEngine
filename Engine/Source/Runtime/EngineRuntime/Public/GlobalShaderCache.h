// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RHIFeatureLevel.h"
#include "RHIShaderPlatform.h"

#define UE_API ENGINERUNTIME_API

/** Loads the cooked global shader cache file into the existing GGlobalShaderMap[Platform]. Returns false if there is no file. */
UE_API bool TryLoadCookedGlobalShaderMap(EShaderPlatform Platform);

namespace UE::EngineRuntime
{
	/**
	 * Loads the global shader map of Platform, the way CompileGlobalShaderMap does, from the cooked global shader cache file
	 * when the process renders and the file exists; otherwise CompileGlobalShaderMap compiles it, or reports the missing file
	 * in a cooked game. Code that runs in a cooked game calls this, not CompileGlobalShaderMap.
	 */
	UE_API void LoadGlobalShaderMap(EShaderPlatform Platform, bool bRefreshShaderMap);
	UE_API void LoadGlobalShaderMap(ERHIFeatureLevel::Type FeatureLevel, bool bRefreshShaderMap);
}

#undef UE_API
