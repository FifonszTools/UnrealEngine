// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material quality level materials draw with comes from RenderCore's scalability cache.
// RenderAssetsTests never starts Engine, so the scalability settings sink never fills that cache here.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "CachedSystemScalabilityCVars.h"
#include "MaterialQualityLevel.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeExit.h"
#include "ScalabilityCVarCache.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests::CachedMaterialQualityLevel
{

TEST_CASE("RenderAssets::CachedMaterialQualityLevel::Without scalability settings materials draw at High", "[RenderAssets][MaterialQuality]")
{
	// A process without Engine never applies scalability settings.
	REQUIRE_FALSE(AreCachedScalabilityCVarsInitialized());

	// Catches a reader that goes to the cache unguarded, which asserts in every game without Engine,
	// and a fallback that drifts from High, r.MaterialQualityLevel's default, which would pick other shader maps there.
	CHECK(GetCachedMaterialQualityLevel() == EMaterialQualityLevel::High);
	CHECK(GetCurrentMaterialQualityLevelChecked() == EMaterialQualityLevel::High);
}

TEST_CASE("RenderAssets::CachedMaterialQualityLevel::Once scalability settings are cached materials draw at the cached level", "[RenderAssets][MaterialQuality]")
{
	FCachedSystemScalabilityCVars& Cache = GetMutableCachedScalabilityCVars();
	const FCachedSystemScalabilityCVars Original = Cache;
	ON_SCOPE_EXIT { Cache = Original; };

	Cache.bInitialized = true;
	REQUIRE(AreCachedScalabilityCVarsInitialized());

	for (const EMaterialQualityLevel::Type Level : { EMaterialQualityLevel::Low, EMaterialQualityLevel::Epic, EMaterialQualityLevel::Medium })
	{
		Cache.MaterialQualityLevel = Level;

		// Catches a reader that keeps answering High, or reads a second copy, once Engine has applied the settings.
		CHECK(GetCachedMaterialQualityLevel() == Level);
		CHECK(GetCurrentMaterialQualityLevelChecked() == Level);
	}
}

} // namespace UE::RenderAssets::Tests::CachedMaterialQualityLevel

#endif
