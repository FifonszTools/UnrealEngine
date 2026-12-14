// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The mip generation and downscale settings that a texture build takes from a texture and its LOD group.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Engine/TextureLODSettings.h"
#include "RenderCooker/TextureBuildData.h"
#include "RenderCookerTestTexture.h"
#include "TestHarness.h"
#include "TextureCook.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::Cook::Tests
{

namespace
{
	struct FMipGenResult
	{
		TextureMipGenSettings MipGenSettings = TMGS_MAX;
		float Sharpen = -100.0f;
		uint32 KernelSize = 0;
		bool bDownsampleWithAverage = false;
		bool bSharpenWithoutColorShift = false;
		bool bBorderColorBlack = false;
	};

	// LOD settings with one default group for every texture group, and a texture in the World group.
	struct FCookLODSettingsFixture
	{
		FCookLODSettingsFixture()
			: Settings(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient))
			, Texture(NewObject<URenderCookerTestTexture>(GetTransientPackage(), NAME_None, RF_Transient))
		{
			Settings->TextureLODGroups.SetNum(TEXTUREGROUP_MAX);
			Texture->LODGroup = TEXTUREGROUP_World;
		}

		UE_NONCOPYABLE(FCookLODSettingsFixture);

		FTextureLODGroup& Group(TextureGroup InGroup = TEXTUREGROUP_World)
		{
			return Settings->GetTextureLODGroup(InGroup);
		}

		FTextureBuildData& BuildData()
		{
			return Texture->GetPartial<FTextureBuildData>();
		}

		FMipGenResult MipGen() const
		{
			FMipGenResult Result;
			UE::TextureCook::GetMipGenSettings(*Settings, *Texture, Result.MipGenSettings, Result.Sharpen, Result.KernelSize,
				Result.bDownsampleWithAverage, Result.bSharpenWithoutColorShift, Result.bBorderColorBlack);
			return Result;
		}

		TPair<float, ETextureDownscaleOptions> Downscale(FName IniPlatformName) const
		{
			TPair<float, ETextureDownscaleOptions> Result(0.0f, ETextureDownscaleOptions::Default);
			UE::TextureCook::GetDownscaleOptions(*Settings, *Texture, IniPlatformName, Result.Key, Result.Value);
			return Result;
		}

		TStrongObjectPtr<UTextureLODSettings> Settings;
		TStrongObjectPtr<URenderCookerTestTexture> Texture;
	};
}

// Catches: the texture's own setting not winning over its group's, the wrong group, or the sharpen and blur parameters
// changing for a setting.
TEST_CASE("RenderCooker::TextureCook::Mip generation comes from the texture or its group", "[RenderCooker][TextureLODSettings]")
{
	FCookLODSettingsFixture Fixture;
	Fixture.Group(TEXTUREGROUP_World).MipGenSettings = TMGS_Sharpen5;
	Fixture.Group(TEXTUREGROUP_UI).MipGenSettings = TMGS_Blur2;

	// From the texture's group
	Fixture.BuildData().MipGenSettings = TMGS_FromTextureGroup;
	FMipGenResult Sharpen = Fixture.MipGen();
	CHECK(Sharpen.MipGenSettings == TMGS_Sharpen5);
	CHECK(Sharpen.Sharpen == 1.0f);
	CHECK(Sharpen.KernelSize == 8);
	CHECK(Sharpen.bDownsampleWithAverage);
	CHECK(Sharpen.bSharpenWithoutColorShift);
	CHECK_FALSE(Sharpen.bBorderColorBlack);

	// Another group
	Fixture.Texture->LODGroup = TEXTUREGROUP_UI;
	FMipGenResult Blur = Fixture.MipGen();
	CHECK(Blur.MipGenSettings == TMGS_Blur2);
	CHECK(Blur.Sharpen == -4.0f);
	CHECK(Blur.KernelSize == 6);
	CHECK_FALSE(Blur.bDownsampleWithAverage);
	CHECK_FALSE(Blur.bSharpenWithoutColorShift);
	CHECK(Blur.bBorderColorBlack);

	// The texture's own setting wins, and a simple average is a 2x2 kernel with no sharpening
	Fixture.BuildData().MipGenSettings = TMGS_SimpleAverage;
	FMipGenResult Average = Fixture.MipGen();
	CHECK(Average.MipGenSettings == TMGS_SimpleAverage);
	CHECK(Average.Sharpen == 0.0f);
	CHECK(Average.KernelSize == 2);
}

// Catches: angular filtering kept on a texture that is not a cube, or color-shift-free sharpening on normal maps and masks.
TEST_CASE("RenderCooker::TextureCook::Mip generation follows the texture's kind", "[RenderCooker][TextureLODSettings]")
{
	FCookLODSettingsFixture Fixture;

	// The test texture is 2D
	Fixture.BuildData().MipGenSettings = TMGS_Angular;
	CHECK(Fixture.MipGen().MipGenSettings == TMGS_SimpleAverage);

	Fixture.BuildData().MipGenSettings = TMGS_Sharpen2;
	CHECK(Fixture.MipGen().bSharpenWithoutColorShift);
	Fixture.Texture->CompressionSettings = TC_Masks;
	CHECK_FALSE(Fixture.MipGen().bSharpenWithoutColorShift);
	Fixture.Texture->CompressionSettings = TC_Normalmap;
	CHECK_FALSE(Fixture.MipGen().bSharpenWithoutColorShift);
}

// Catches: the texture's per-platform downscale or its own options not winning over the group's, the group's factor not
// being clamped, or the legacy filter not replacing the group's default options.
TEST_CASE("RenderCooker::TextureCook::Downscale comes from the texture for the platform or from its group", "[RenderCooker][TextureLODSettings]")
{
	FCookLODSettingsFixture Fixture;
	const FName Windows(TEXT("Windows"));
	const FName Android(TEXT("Android"));
	Fixture.Group().Downscale = 2.0f;
	Fixture.Group().DownscaleOptions = ETextureDownscaleOptions::Sharpen3;
	Fixture.Texture->Downscale.Default = 0.0f;
	Fixture.Texture->Downscale.PerPlatform.Add(Android, 4.0f);
	Fixture.Texture->DownscaleOptions = ETextureDownscaleOptions::Default;

	// Not set on the texture for the platform: the group's
	CHECK(Fixture.Downscale(Windows).Key == 2.0f);
	CHECK(Fixture.Downscale(Windows).Value == ETextureDownscaleOptions::Sharpen3);
	// Set on the texture for the platform
	CHECK(Fixture.Downscale(Android).Key == 4.0f);
	// The group's factor is clamped to 1..8
	Fixture.Group().Downscale = 20.0f;
	CHECK(Fixture.Downscale(Windows).Key == 8.0f);

	// The texture's own options win
	Fixture.Texture->DownscaleOptions = ETextureDownscaleOptions::Sharpen5;
	CHECK(Fixture.Downscale(Windows).Value == ETextureDownscaleOptions::Sharpen5);

	// The group's default options become a simple average with the legacy mip filter, and stay with the new one
	Fixture.Texture->DownscaleOptions = ETextureDownscaleOptions::Default;
	Fixture.Group().DownscaleOptions = ETextureDownscaleOptions::Default;
	Fixture.BuildData().bUseNewMipFilter = false;
	CHECK(Fixture.Downscale(Windows).Value == ETextureDownscaleOptions::SimpleAverage);
	Fixture.BuildData().bUseNewMipFilter = true;
	CHECK(Fixture.Downscale(Windows).Value == ETextureDownscaleOptions::Default);
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
