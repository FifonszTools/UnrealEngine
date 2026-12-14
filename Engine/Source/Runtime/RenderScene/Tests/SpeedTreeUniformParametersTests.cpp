// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "SpeedTreeUniformParameters.h"

#include "TestHarness.h"

TEST_CASE("RenderScene::SpeedTreeUniformParameters::Name", "[RenderScene][SpeedTreeUniformParameters]")
{
	// SpeedTree vertex factory shaders bind the buffer by this name.
	const FShaderParametersMetadata* Metadata = FSpeedTreeUniformParameters::FTypeInfo::GetStructMetadata();
	REQUIRE(Metadata != nullptr);
	CHECK(FCString::Strcmp(Metadata->GetShaderVariableName(), TEXT("SpeedTreeData")) == 0);
	CHECK(Metadata->GetSize() == sizeof(FSpeedTreeUniformParameters));
	// Wind and PrevWind: 19 float4 members each.
	CHECK(sizeof(FSpeedTreeUniformParameters) == 38 * sizeof(FVector4f));
}

#endif // WITH_LOW_LEVEL_TESTS
