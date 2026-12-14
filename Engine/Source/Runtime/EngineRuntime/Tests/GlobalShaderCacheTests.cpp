// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "GlobalShaderCache.h"
#include "GlobalShaderMapCompiling.h"

#include "TestHarness.h"

// Catches: a renamed cache file, which a cooked game would no longer find next to its executable
TEST_CASE("EngineRuntime::GlobalShaderCache::The cache file is named after the shader platform", "[EngineRuntime][GlobalShaderCache]")
{
	CHECK(GetGlobalShaderCacheFilename(SP_PCD3D_SM6) == TEXT("Engine/GlobalShaderCache-PCD3D_SM6.bin"));
	CHECK(GetGlobalShaderCacheFilename(SP_PCD3D_SM5) == TEXT("Engine/GlobalShaderCache-PCD3D_SM5.bin"));
	CHECK(GetGlobalShaderCacheFilename(SP_VULKAN_SM5) == TEXT("Engine/GlobalShaderCache-VULKAN_SM5.bin"));
}

// Catches: a load that touches the global shader map, or fails hard, when no cooked cache exists (editor and uncooked runs)
TEST_CASE("EngineRuntime::GlobalShaderCache::Loading a platform with no cache file returns false", "[EngineRuntime][GlobalShaderCache]")
{
	CHECK_FALSE(TryLoadCookedGlobalShaderMap(SP_VULKAN_SM5));
}

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
