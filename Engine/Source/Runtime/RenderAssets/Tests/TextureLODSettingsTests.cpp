// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/TextureLODSettings.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProperties.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RenderAssets::Tests
{

namespace
{
	// LOD settings with one default group for every texture group, and no bias from the group or the caller.
	struct FLODSettingsFixture
	{
		FLODSettingsFixture()
			: Settings(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient))
		{
			Settings->TextureLODGroups.SetNum(TEXTUREGROUP_MAX);

			// A bias from the ini files or the command line is added to every texture
			GlobalBias = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GlobalTextureLODBias"));
			REQUIRE(GlobalBias != nullptr);
			PreviousGlobalBias = GlobalBias->GetInt();
			GlobalBias->Set(0, ECVF_SetByCode);
		}

		~FLODSettingsFixture()
		{
			GlobalBias->Set(PreviousGlobalBias, ECVF_SetByCode);
		}

		UE_NONCOPYABLE(FLODSettingsFixture);

		FTextureLODGroup& Group()
		{
			return Settings->GetTextureLODGroup(TEXTUREGROUP_World);
		}

		// The bias of a texture in the group, with no bias of its own and no cinematic mips unless asked for.
		int32 Bias(int32 Width, int32 Height, int32 NumCinematicMips = 0, TextureMipGenSettings MipGen = TMGS_FromTextureGroup,
			bool bVirtualTexture = false, int32 MinSize = 0, int32 MaxSize = 0) const
		{
			return Settings->CalculateLODBias(Width, Height, MinSize, MaxSize, TEXTUREGROUP_World, 0, NumCinematicMips, MipGen, bVirtualTexture);
		}

		TStrongObjectPtr<UTextureLODSettings> Settings;

	private:
		IConsoleVariable* GlobalBias = nullptr;
		int32 PreviousGlobalBias = 0;
	};
}

TEST_CASE("RenderAssets::TextureLODSettings::A texture without bias keeps all its mips", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	CHECK(Fixture.Bias(256, 256) == 0);
	CHECK(Fixture.Bias(256, 64) == 0);
	CHECK(Fixture.Bias(1, 1) == 0);
}

TEST_CASE("RenderAssets::TextureLODSettings::Cinematic mips are dropped from the top of the mip chain", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	CHECK(Fixture.Bias(256, 256, 2) == 2);
	// A texture never loses all its mips: 256 has nine, and the last one stays
	CHECK(Fixture.Bias(256, 256, 100) == 8);
	CHECK(Fixture.Bias(1, 1, 3) == 0);
}

TEST_CASE("RenderAssets::TextureLODSettings::A texture without mips is not biased", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	CHECK(Fixture.Bias(256, 256, 5, TMGS_NoMipmaps) == 0);

	// Or when it takes the setting of its group
	Fixture.Group().MipGenSettings = TMGS_NoMipmaps;
	CHECK(Fixture.Bias(256, 256, 5, TMGS_FromTextureGroup) == 0);
	// A setting of the texture's own wins over the group's
	CHECK(Fixture.Bias(256, 256, 5, TMGS_SimpleAverage) == 5);
}

TEST_CASE("RenderAssets::TextureLODSettings::A virtual texture has mips and no cinematic mips", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	CHECK(Fixture.Bias(256, 256, 5, TMGS_SimpleAverage, false) == 5);
	CHECK(Fixture.Bias(256, 256, 5, TMGS_SimpleAverage, true) == 0);
	CHECK(Fixture.Bias(256, 256, 5, TMGS_NoMipmaps, true) == 0);

	// No mips does not apply to it either: the group's own bias for virtual textures still counts. It is only counted
	// where content is not cooked, since a cook has applied it already.
	if (!FPlatformProperties::RequiresCookedData())
	{
		Fixture.Group().LODBias_VT = 2;
		CHECK(Fixture.Bias(256, 256, 0, TMGS_NoMipmaps, true) == 2);
		CHECK(Fixture.Bias(256, 256, 0, TMGS_NoMipmaps, false) == 0);
	}
}

TEST_CASE("RenderAssets::TextureLODSettings::The group's largest size cuts the top mips", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	Fixture.Group().MaxLODSize = 64;
	// 256 down to 64 is two mips
	CHECK(Fixture.Bias(256, 256) == 2);
	CHECK(Fixture.Bias(64, 64) == 0);
	// A texture smaller than the limit is left alone
	CHECK(Fixture.Bias(16, 16) == 0);
}

TEST_CASE("RenderAssets::TextureLODSettings::The group's smallest size stops cinematic mips from cutting further", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	Fixture.Group().MinLODSize = 64;
	// Five cinematic mips would take 256 down to 8, but the top mip stays at 64
	CHECK(Fixture.Bias(256, 256, 5) == 2);
	// Within the limit the bias is used as is
	CHECK(Fixture.Bias(256, 256, 1) == 1);
}

TEST_CASE("RenderAssets::TextureLODSettings::The texture's own size limits clamp the bias", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	// A texture's smallest size stops the bias at 64, which is two mips down from 256
	CHECK(Fixture.Bias(256, 256, 10, TMGS_FromTextureGroup, false, /*MinSize*/ 64) == 2);
	// A texture's largest size is applied before the mips are counted. With the group limit at 64, 256 would be two mips
	// down, and capped at 128 first it is one.
	Fixture.Group().MaxLODSize = 64;
	CHECK(Fixture.Bias(256, 256) == 2);
	CHECK(Fixture.Bias(256, 256, 0, TMGS_FromTextureGroup, false, 0, /*MaxSize*/ 128) == 1);
}

TEST_CASE("RenderAssets::TextureLODSettings::Optional mips are the ones above the optional size", "[RenderAssets][TextureLODSettings]")
{
	if (FPlatformProperties::RequiresCookedData())
	{
		SKIP("Optional mips are only worked out where content is cooked");
	}
	FLODSettingsFixture Fixture;
	Fixture.Group().OptionalMaxLODSize = 1024;

	// A 4096 texture has 13 mips; 4096 and 2048 are above the optional size
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 100, TMGS_FromTextureGroup) == 2);
	// The most that can be optional is what is not needed inline
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 1, TMGS_FromTextureGroup) == 1);
	// A texture within the optional size has none
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 16, 16, 5, 100, TMGS_FromTextureGroup) == 0);

	// A bias on the group moves mips into the optional set
	Fixture.Group().OptionalLODBias = 1;
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 100, TMGS_FromTextureGroup) == 3);

	// A texture without mips has no optional ones
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 100, TMGS_NoMipmaps) == 0);
}

TEST_CASE("RenderAssets::TextureLODSettings::The optional quality level replaces the optional size", "[RenderAssets][TextureLODSettings]")
{
	if (FPlatformProperties::RequiresCookedData())
	{
		SKIP("Optional mips are only worked out where content is cooked");
	}
	FLODSettingsFixture Fixture;
	Fixture.Group().OptionalMaxLODSize = 1024;
	Fixture.Group().MaxLODSize_Low = 256;

	// With no level chosen the optional size is used
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 100, TMGS_FromTextureGroup) == 2);
	// With the lowest level 256 is the size, so 4096 down to 512 are optional
	Fixture.Settings->TextureGroupOptionalQualityLevel = 0;
	CHECK(Fixture.Settings->CalculateNumOptionalMips(TEXTUREGROUP_World, 4096, 4096, 13, 100, TMGS_FromTextureGroup) == 4);
}

TEST_CASE("RenderAssets::TextureLODSettings::Groups are reached by their texture group", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI).LODBias = 3;
	CHECK(Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI).LODBias == 3);
	CHECK(Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_World).LODBias == 0);

	const UTextureLODSettings& ConstSettings = *Fixture.Settings;
	CHECK(&ConstSettings.GetTextureLODGroup(TEXTUREGROUP_UI) == &Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI));
}

TEST_CASE("RenderAssets::TextureLODSettings::A group reports its sampler filter and mip generation setting", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	FTextureLODGroup& Group = Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI);
	Group.MinMagFilter = NAME_Point;
	Group.SetupGroup();
	Group.MipGenSettings = TMGS_Sharpen2;

	CHECK(Fixture.Settings->GetSamplerFilter(int32(TEXTUREGROUP_UI)) == ETextureSamplerFilter::Point);
	CHECK(Fixture.Settings->GetTextureMipGenSettings(TEXTUREGROUP_UI) == TMGS_Sharpen2);
	// The other groups keep their defaults
	CHECK(Fixture.Settings->GetTextureMipGenSettings(TEXTUREGROUP_World) == TMGS_SimpleAverage);
}

TEST_CASE("RenderAssets::TextureLODSettings::The texture group names are in the order of the enum", "[RenderAssets][TextureLODSettings]")
{
	const TArray<FString> Names = UTextureLODSettings::GetTextureGroupNames();
	REQUIRE(Names.Num() == TEXTUREGROUP_MAX);
	CHECK(Names[TEXTUREGROUP_World] == TEXT("TEXTUREGROUP_World"));
	CHECK(Names[TEXTUREGROUP_UI] == TEXT("TEXTUREGROUP_UI"));
	// No name is used twice
	TSet<FString> Unique(Names);
	CHECK(Unique.Num() == Names.Num());
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
