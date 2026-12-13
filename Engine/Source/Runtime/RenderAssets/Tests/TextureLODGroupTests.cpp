// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/TextureLODSettings.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests
{

namespace
{
	// The four quality levels, smallest first, as ComputeMaxSizesForQualityLevels returns them.
	struct FQualitySizes
	{
		int32 Sizes[4] = {};

		bool operator==(const FQualitySizes& Other) const
		{
			return FMemory::Memcmp(Sizes, Other.Sizes, sizeof(Sizes)) == 0;
		}
	};

	FQualitySizes ComputeSizes(const FTextureLODGroup& Group)
	{
		FQualitySizes Result;
		Group.ComputeMaxSizesForQualityLevels(Result.Sizes);
		return Result;
	}

	FQualitySizes MakeSizes(int32 Low, int32 Medium, int32 High, int32 Epic)
	{
		FQualitySizes Result;
		Result.Sizes[0] = Low;
		Result.Sizes[1] = Medium;
		Result.Sizes[2] = High;
		Result.Sizes[3] = Epic;
		return Result;
	}
}

TEST_CASE("RenderAssets::TextureLODGroup::A group without quality sizes has none for any quality level", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	CHECK(ComputeSizes(Group) == MakeSizes(-1, -1, -1, -1));
}

TEST_CASE("RenderAssets::TextureLODGroup::Quality sizes that are not set double up from the one below", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	Group.MaxLODSize = 4096;
	Group.MaxLODSize_Low = 256;
	// Medium and High double, and Epic falls back to the group's own largest size
	CHECK(ComputeSizes(Group) == MakeSizes(256, 512, 1024, 4096));
}

TEST_CASE("RenderAssets::TextureLODGroup::Low quality falls back to the optional mip size, and then to 128", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	Group.MaxLODSize = 4096;
	Group.MaxLODSize_High = 2048;
	Group.OptionalMaxLODSize = 512;
	CHECK(ComputeSizes(Group) == MakeSizes(512, 1024, 2048, 4096));

	Group.OptionalMaxLODSize = -1;
	CHECK(ComputeSizes(Group) == MakeSizes(128, 256, 2048, 4096));
}

TEST_CASE("RenderAssets::TextureLODGroup::No quality level is larger than the one above it or than the group", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	Group.MaxLODSize = 4096;
	Group.MaxLODSize_Low = 512;
	Group.MaxLODSize_Medium = 256;
	Group.MaxLODSize_High = 1024;
	Group.MaxLODSize_Epic = 2048;
	// Low is cut down to Medium
	CHECK(ComputeSizes(Group) == MakeSizes(256, 256, 1024, 2048));

	// An Epic size above the group's is cut down to the group's. Low and Medium are cut by their own limits, and High keeps its own.
	Group.MaxLODSize = 1024;
	Group.MaxLODSize_Epic = 8192;
	CHECK(ComputeSizes(Group) == MakeSizes(256, 256, 1024, 1024));
}

TEST_CASE("RenderAssets::TextureLODGroup::A group derives its sampler filter from its filter names", "[RenderAssets][TextureLODGroup]")
{
	struct FCase
	{
		FName MinMag;
		FName Mip;
		ETextureSamplerFilter Expected;
	};
	const FCase Cases[] =
	{
		{ NAME_Linear, NAME_Point, ETextureSamplerFilter::Bilinear },
		{ NAME_Linear, NAME_Linear, ETextureSamplerFilter::Trilinear },
		// Point sampling does not look at the mip filter
		{ NAME_Point, NAME_Point, ETextureSamplerFilter::Point },
		{ NAME_Point, NAME_Linear, ETextureSamplerFilter::Point },
		{ NAME_Aniso, NAME_Point, ETextureSamplerFilter::AnisotropicPoint },
		{ NAME_Aniso, NAME_Linear, ETextureSamplerFilter::AnisotropicLinear },
		// A name the group does not know is anisotropic too
		{ NAME_None, NAME_Linear, ETextureSamplerFilter::AnisotropicLinear },
	};

	for (const FCase& Case : Cases)
	{
		INFO("Min/mag " << TCHAR_TO_UTF8(*Case.MinMag.ToString()) << ", mip " << TCHAR_TO_UTF8(*Case.Mip.ToString()));
		FTextureLODGroup Group;
		Group.MinMagFilter = Case.MinMag;
		Group.MipFilter = Case.Mip;
		Group.SetupGroup();
		CHECK(Group.Filter == Case.Expected);
	}
}

TEST_CASE("RenderAssets::TextureLODGroup::A group counts its mip levels from its largest size", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	Group.MaxLODSize = 1024;
	Group.SetupGroup();
	CHECK(Group.MaxLODMipCount == 10);

	Group.MaxLODSize = 1000;
	Group.SetupGroup();
	// Rounded up to the next power of two
	CHECK(Group.MaxLODMipCount == 10);
}

TEST_CASE("RenderAssets::TextureLODGroup::Groups compare by their saved properties", "[RenderAssets][TextureLODGroup]")
{
	FTextureLODGroup Group;
	const FTextureLODGroup Copy = Group;
	CHECK(Group == Copy);

	FTextureLODGroup Changed = Group;
	Changed.LODBias += 1;
	CHECK(!(Group == Changed));

	Changed = Group;
	Changed.MipGenSettings = TMGS_NoMipmaps;
	CHECK(!(Group == Changed));

	// The sampler filter and the mip count are worked out from other properties and are not saved, so they do not count
	Changed = Group;
	Changed.MaxLODMipCount += 3;
	Changed.Filter = ETextureSamplerFilter::Point;
	CHECK(Group == Changed);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
