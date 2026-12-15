// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Materials/SharedSamplerStates.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RenderAssets::Tests
{

// Shared sampler states made before any device profile has texture LOD settings take the defaults of a group no profile
// sets, rather than reading through null settings.
TEST_CASE("RenderAssets::SharedSamplerStates::Without settings the states take the default group", "[RenderAssets][SharedSamplerStates]")
{
	const FTextureLODGroup DefaultGroup;
	const FSharedSamplerStateSettings Settings = FSharedSamplerStateSettings::Read(nullptr);
	CHECK(Settings.Filter == (ESamplerFilter)DefaultGroup.Filter);
	CHECK(Settings.MaxAnisotropy == DefaultGroup.MaxAniso);
	CHECK(Settings.MipBias == UTexture2D::GetGlobalMipMapLODBias());
}

TEST_CASE("RenderAssets::SharedSamplerStates::The states take the world group of the settings", "[RenderAssets][SharedSamplerStates]")
{
	TStrongObjectPtr<UTextureLODSettings> LODSettings(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	LODSettings->TextureLODGroups.SetNum(TEXTUREGROUP_MAX);
	FTextureLODGroup& World = LODSettings->GetTextureLODGroup(TEXTUREGROUP_World);
	World.Filter = ETextureSamplerFilter::AnisotropicLinear;
	World.MaxAniso = 8;
	// Another group's values are not taken
	LODSettings->GetTextureLODGroup(TEXTUREGROUP_UI).Filter = ETextureSamplerFilter::Point;

	const FSharedSamplerStateSettings Settings = FSharedSamplerStateSettings::Read(LODSettings.Get());
	CHECK(Settings.Filter == SF_AnisotropicLinear);
	CHECK(Settings.MaxAnisotropy == 8);

	// A state keeps the values it is made with: its InitRHI, on the render thread, reads no UObject
	const FSharedSamplerState State(/*bWrap*/ true, Settings);
	CHECK(State.Settings.Filter == SF_AnisotropicLinear);
	CHECK(State.Settings.MaxAnisotropy == 8);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
