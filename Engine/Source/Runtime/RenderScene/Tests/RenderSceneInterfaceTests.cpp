// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "RenderSceneInterface.h"

#include "TestHarness.h"

namespace UE::RenderScene::Private::RenderSceneInterfaceTests
{
	class FTestScene : public FRenderSceneInterface
	{
	public:
		FTestScene(ERHIFeatureLevel::Type InFeatureLevel, EShaderPlatform InShaderPlatform)
			: FRenderSceneInterface(InFeatureLevel, InShaderPlatform)
		{
		}
	};
}

TEST_CASE("RenderScene::RenderSceneInterface::Defaults", "[RenderScene][Smoke]")
{
	using namespace UE::RenderScene::Private::RenderSceneInterfaceTests;

	const FTestScene Scene(ERHIFeatureLevel::ES3_1, SP_VULKAN_PCES3_1);
	const FRenderSceneInterface& Interface = Scene;
	CHECK(Interface.GetFeatureLevel() == ERHIFeatureLevel::ES3_1);
	CHECK(Interface.GetShaderPlatform() == SP_VULKAN_PCES3_1);
	CHECK(Interface.GetParameterCollectionBufferStore() == nullptr);
	CHECK(Interface.GetSpeedTreeUniformBuffer(nullptr) == nullptr);
}

#endif // WITH_LOW_LEVEL_TESTS
