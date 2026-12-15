// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The scene view exposure settings without Engine. Their /Script/Engine path is not checked here: this test process does not start the object system.

#if WITH_LOW_LEVEL_TESTS

#include "CoreTypes.h"
#include "Engine/SceneViewTypes.h"

#include "TestHarness.h"

namespace UE::RenderScene::Private::SceneViewTypesTests
{
	TEST_CASE("RenderScene::SceneViewTypes::ExposureSettingsString", "[RenderScene][SceneViewTypes]")
	{
		FExposureSettings Settings;
		Settings.SetFromString(TEXT("2.5,1"));
		CHECK(Settings.FixedEV100 == 2.5f);
		CHECK(Settings.bFixed);
		CHECK(Settings.ToString() == TEXT("2.500000,1"));
	}
}

#endif // WITH_LOW_LEVEL_TESTS
