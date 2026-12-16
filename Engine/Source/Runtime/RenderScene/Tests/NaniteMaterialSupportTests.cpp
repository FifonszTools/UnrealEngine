// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Which materials Nanite can render. The Nanite vertex factory compiles only for these, and Engine falls back to
// non-Nanite rendering for the rest, so both must give the same answer.

#if WITH_LOW_LEVEL_TESTS

#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "NaniteMaterialSupport.h"
#include "TestHarness.h"

namespace UE::RenderScene::Tests
{

TEST_CASE("RenderScene::Nanite::SupportedMaterials", "[RenderScene][Nanite]")
{
	CHECK(Nanite::IsSupportedBlendMode(BLEND_Opaque));
	CHECK(Nanite::IsSupportedBlendMode(BLEND_Masked));
	CHECK_FALSE(Nanite::IsSupportedBlendMode(BLEND_Additive));

	IConsoleVariable* AllowTranslucency = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Nanite.AllowTranslucency"));
	REQUIRE(AllowTranslucency != nullptr);
	CHECK(Nanite::IsSupportedBlendMode(BLEND_Translucent) == (AllowTranslucency->GetInt() != 0));

	CHECK(Nanite::IsSupportedMaterialDomain(MD_Surface));
	CHECK_FALSE(Nanite::IsSupportedMaterialDomain(MD_PostProcess));
	CHECK_FALSE(Nanite::IsSupportedMaterialDomain(MD_UI));

	CHECK(Nanite::IsSupportedShadingModel(FMaterialShadingModelField(MSM_DefaultLit)));
	CHECK_FALSE(Nanite::IsSupportedShadingModel(FMaterialShadingModelField(MSM_SingleLayerWater)));
}

} // namespace UE::RenderScene::Tests

#endif // WITH_LOW_LEVEL_TESTS
