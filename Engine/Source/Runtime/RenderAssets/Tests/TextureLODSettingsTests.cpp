// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "DeviceProfiles/DeviceProfile.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/TextureLODSettingsForTexture.h"
#include "Engine/TexturePlatformData.h"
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

namespace
{
	// A 2D texture of the given size with platform data and nothing else, so its surface size is known.
	struct FTextureFixture
	{
		FTextureFixture(int32 Width, int32 Height)
			: Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient))
		{
			FTexturePlatformData* PlatformData = new FTexturePlatformData();
			PlatformData->SizeX = Width;
			PlatformData->SizeY = Height;
			Texture->SetPlatformData(PlatformData);
		}

		~FTextureFixture()
		{
			Texture->SetPlatformData(nullptr);
		}

		UE_NONCOPYABLE(FTextureFixture);

		TStrongObjectPtr<UTexture2D> Texture;
	};
}

// Catches: the texture's size, LOD group or cinematic mips not reaching the LOD bias of the settings.
TEST_CASE("RenderAssets::TextureLODSettings::A texture's LOD bias comes from its size, group and cinematic mips", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_Character).MaxLODSize = 64;
	FTextureFixture Small(64, 64);
	FTextureFixture Large(256, 256);
	Large.Texture->NumCinematicMipLevels = 3;

	// The size: 256 down to 64 in the Character group is two mips, and 64 is not cut
	Large.Texture->LODGroup = TEXTUREGROUP_Character;
	Small.Texture->LODGroup = TEXTUREGROUP_Character;
	CHECK(UE::TextureLODSettings::CalculateLODBias(*Fixture.Settings, Large.Texture.Get(), false) == 2);
	CHECK(UE::TextureLODSettings::CalculateLODBias(*Fixture.Settings, Small.Texture.Get(), false) == 0);

	// The group: the World group has no limit
	Large.Texture->LODGroup = TEXTUREGROUP_World;
	CHECK(UE::TextureLODSettings::CalculateLODBias(*Fixture.Settings, Large.Texture.Get(), false) == 0);

	// The cinematic mips, unless they are left out
	CHECK(UE::TextureLODSettings::CalculateLODBias(*Fixture.Settings, Large.Texture.Get(), true) == 3);
	CHECK(UE::TextureLODSettings::CalculateLODBias(*Fixture.Settings, Large.Texture.Get()) == 3);
}

// Catches: the texture's own filter not winning over its group's, or the filter of the wrong group.
TEST_CASE("RenderAssets::TextureLODSettings::A texture's sampler filter is its own or its group's", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	FTextureLODGroup& World = Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_World);
	World.MinMagFilter = NAME_Point;
	World.MipFilter = NAME_Point;
	World.SetupGroup();
	FTextureLODGroup& UI = Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI);
	UI.MinMagFilter = NAME_Linear;
	UI.MipFilter = NAME_Point;
	UI.SetupGroup();
	REQUIRE(World.Filter == ETextureSamplerFilter::Point);
	REQUIRE(UI.Filter == ETextureSamplerFilter::Bilinear);

	FTextureFixture Texture(16, 16);
	Texture.Texture->LODGroup = TEXTUREGROUP_World;
	Texture.Texture->Filter = TF_Default;
	CHECK(UE::TextureLODSettings::GetSamplerFilter(*Fixture.Settings, Texture.Texture.Get()) == ETextureSamplerFilter::Point);
	Texture.Texture->LODGroup = TEXTUREGROUP_UI;
	CHECK(UE::TextureLODSettings::GetSamplerFilter(*Fixture.Settings, Texture.Texture.Get()) == ETextureSamplerFilter::Bilinear);

	Texture.Texture->Filter = TF_Nearest;
	CHECK(UE::TextureLODSettings::GetSamplerFilter(*Fixture.Settings, Texture.Texture.Get()) == ETextureSamplerFilter::Point);
	Texture.Texture->Filter = TF_Trilinear;
	CHECK(UE::TextureLODSettings::GetSamplerFilter(*Fixture.Settings, Texture.Texture.Get()) == ETextureSamplerFilter::Trilinear);
	Texture.Texture->LODGroup = TEXTUREGROUP_World;
	Texture.Texture->Filter = TF_Bilinear;
	CHECK(UE::TextureLODSettings::GetSamplerFilter(*Fixture.Settings, Texture.Texture.Get()) == ETextureSamplerFilter::Bilinear);
}

// Catches: the texture's own mip load options not winning over its group's, or the options of the wrong group.
TEST_CASE("RenderAssets::TextureLODSettings::A texture's mip load options are its own or its group's", "[RenderAssets][TextureLODSettings]")
{
	FLODSettingsFixture Fixture;
	Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_World).MipLoadOptions = ETextureMipLoadOptions::AllMips;
	Fixture.Settings->GetTextureLODGroup(TEXTUREGROUP_UI).MipLoadOptions = ETextureMipLoadOptions::OnlyFirstMip;

	FTextureFixture Texture(16, 16);
	Texture.Texture->MipLoadOptions = ETextureMipLoadOptions::Default;
	Texture.Texture->LODGroup = TEXTUREGROUP_World;
	CHECK(UE::TextureLODSettings::GetMipLoadOptions(*Fixture.Settings, Texture.Texture.Get()) == ETextureMipLoadOptions::AllMips);
	Texture.Texture->LODGroup = TEXTUREGROUP_UI;
	CHECK(UE::TextureLODSettings::GetMipLoadOptions(*Fixture.Settings, Texture.Texture.Get()) == ETextureMipLoadOptions::OnlyFirstMip);

	Texture.Texture->MipLoadOptions = ETextureMipLoadOptions::AllMips;
	CHECK(UE::TextureLODSettings::GetMipLoadOptions(*Fixture.Settings, Texture.Texture.Get()) == ETextureMipLoadOptions::AllMips);
}

// Catches: groups a profile's section leaves out not taken from the parent, groups left out of order, or the group ids
// not matching their index, which every lookup by group relies on.
TEST_CASE("RenderAssets::TextureLODSettings::Validating takes the missing groups from the parent, in group order", "[RenderAssets][TextureLODSettings]")
{
	TStrongObjectPtr<UTextureLODSettings> Parent(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	Parent->ValidateTextureLODGroups(nullptr);
	Parent->GetTextureLODGroup(TEXTUREGROUP_World).MaxLODSize = 123;
	Parent->GetTextureLODGroup(TEXTUREGROUP_UI).MaxLODSize = 77;

	// The section lists UI before World, and leaves World out
	TStrongObjectPtr<UTextureLODSettings> Child(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	FTextureLODGroup& ChildUI = Child->TextureLODGroups.AddDefaulted_GetRef();
	ChildUI.Group = TEXTUREGROUP_UI;
	ChildUI.MaxLODSize = 64;
	FTextureLODGroup& ChildCharacter = Child->TextureLODGroups.AddDefaulted_GetRef();
	ChildCharacter.Group = TEXTUREGROUP_Character;
	ChildCharacter.MaxLODSize = 32;
	Child->ValidateTextureLODGroups(Parent.Get());

	REQUIRE(Child->TextureLODGroups.Num() == TEXTUREGROUP_MAX);
	for (int32 GroupId = 0; GroupId < TEXTUREGROUP_MAX; ++GroupId)
	{
		CHECK(Child->TextureLODGroups[GroupId].Group == GroupId);
	}
	CHECK(Child->GetTextureLODGroup(TEXTUREGROUP_World).MaxLODSize == 123);
	CHECK(Child->GetTextureLODGroup(TEXTUREGROUP_UI).MaxLODSize == 64);
	CHECK(Child->GetTextureLODGroup(TEXTUREGROUP_Character).MaxLODSize == 32);
}

// Catches: a profile without a parent (GlobalDefaults) left with missing groups, which lookups by group index would read past.
TEST_CASE("RenderAssets::TextureLODSettings::Validating without a parent fills in default groups", "[RenderAssets][TextureLODSettings]")
{
	TStrongObjectPtr<UTextureLODSettings> Settings(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	FTextureLODGroup& World = Settings->TextureLODGroups.AddDefaulted_GetRef();
	World.Group = TEXTUREGROUP_World;
	World.MaxLODSize = 123;
	Settings->ValidateTextureLODGroups(nullptr);

	REQUIRE(Settings->TextureLODGroups.Num() == TEXTUREGROUP_MAX);
	CHECK(Settings->GetTextureLODGroup(TEXTUREGROUP_World).MaxLODSize == 123);
	CHECK(Settings->GetTextureLODGroup(TEXTUREGROUP_UI).MaxLODSize == FTextureLODGroup().MaxLODSize);
}

// Catches: a profile that doesn't set the optional quality level not taking its parent's, or one that does losing its own.
TEST_CASE("RenderAssets::TextureLODSettings::Validating takes the optional quality level from the parent when unset", "[RenderAssets][TextureLODSettings]")
{
	TStrongObjectPtr<UTextureLODSettings> Parent(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	Parent->TextureGroupOptionalQualityLevel = 2;
	Parent->ValidateTextureLODGroups(nullptr);

	TStrongObjectPtr<UTextureLODSettings> Unset(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	CHECK(Unset->TextureGroupOptionalQualityLevel == -1);
	Unset->ValidateTextureLODGroups(Parent.Get());
	CHECK(Unset->TextureGroupOptionalQualityLevel == 2);

	TStrongObjectPtr<UTextureLODSettings> Set(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	Set->TextureGroupOptionalQualityLevel = 1;
	Set->ValidateTextureLODGroups(Parent.Get());
	CHECK(Set->TextureGroupOptionalQualityLevel == 1);
}

// Catches: a profile's settings reading or saving another section than the profile's own [<Name> DeviceProfile], where
// DeviceProfiles.ini keeps the profile's texture groups next to its cvars, or not being found in the profile.
TEST_CASE("RenderAssets::TextureLODSettings::A device profile's settings use the profile's config section", "[RenderAssets][TextureLODSettings]")
{
	TStrongObjectPtr<UDeviceProfile> Profile(NewObject<UDeviceProfile>(GetTransientPackage(), TEXT("TextureLODSettingsTestProfile"), RF_Transient));
	TStrongObjectPtr<UTextureLODSettings> Settings(NewObject<UTextureLODSettings>(Profile.Get(), Profile->GetFName(), RF_Transient));

	FString Section;
	Settings->OverridePerObjectConfigSection(Section);
	CHECK(Section == TEXT("TextureLODSettingsTestProfile DeviceProfile"));
	CHECK(Settings->GetDeviceProfile() == Profile.Get());
#if WITH_EDITOR
	CHECK(UTextureLODSettings::FindInDeviceProfile(*Profile) == Settings.Get());
#endif

	// Settings that belong to no profile keep the section they were given
	TStrongObjectPtr<UTextureLODSettings> Loose(NewObject<UTextureLODSettings>(GetTransientPackage(), NAME_None, RF_Transient));
	FString LooseSection = TEXT("Unchanged");
	Loose->OverridePerObjectConfigSection(LooseSection);
	CHECK(LooseSection == TEXT("Unchanged"));
	CHECK(Loose->GetDeviceProfile() == nullptr);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
