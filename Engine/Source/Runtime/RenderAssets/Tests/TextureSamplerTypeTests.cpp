// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The sampler type a texture's settings call for. Material builds check authored sampler types against it, and cooked
// clients hash it to detect texture changes that need recompiled shaders, so it must give the same answer in both.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/Texture2D.h"
#include "TestHarness.h"
#include "Textures/TextureSamplerType.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::Textures::SamplerTypeForTexture", "[RenderAssets][SamplerType]")
{
	using UE::Textures::GetSamplerTypeForTexture;

	CHECK(GetSamplerTypeForTexture(nullptr) == SAMPLERTYPE_Color);

	TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage()));

	struct FCase
	{
		TextureCompressionSettings Compression;
		bool bSRGB;
		EMaterialSamplerType Expected;
		EMaterialSamplerType ExpectedVirtual;
	};
	const FCase Cases[] =
	{
		{ TC_Default, true, SAMPLERTYPE_Color, SAMPLERTYPE_VirtualColor },
		{ TC_Default, false, SAMPLERTYPE_LinearColor, SAMPLERTYPE_VirtualLinearColor },
		{ TC_Normalmap, false, SAMPLERTYPE_Normal, SAMPLERTYPE_VirtualNormal },
		{ TC_Grayscale, true, SAMPLERTYPE_Grayscale, SAMPLERTYPE_VirtualGrayscale },
		{ TC_Grayscale, false, SAMPLERTYPE_LinearGrayscale, SAMPLERTYPE_VirtualLinearGrayscale },
		{ TC_Alpha, false, SAMPLERTYPE_Alpha, SAMPLERTYPE_VirtualAlpha },
		{ TC_Masks, false, SAMPLERTYPE_Masks, SAMPLERTYPE_VirtualMasks },
		{ TC_DistanceFieldFont, false, SAMPLERTYPE_DistanceFieldFont, SAMPLERTYPE_DistanceFieldFont },
	};
	for (const FCase& Case : Cases)
	{
		Texture->CompressionSettings = Case.Compression;
		Texture->SRGB = Case.bSRGB;

		Texture->VirtualTextureStreaming = false;
		CHECK(GetSamplerTypeForTexture(Texture.Get()) == Case.Expected);

		// ForceNoVT gives a virtual texture the sampler type it would have without virtual texturing.
		Texture->VirtualTextureStreaming = true;
		CHECK(GetSamplerTypeForTexture(Texture.Get()) == Case.ExpectedVirtual);
		CHECK(GetSamplerTypeForTexture(Texture.Get(), true) == Case.Expected);
	}

	// Data LOD groups take precedence over compression and virtual texturing.
	Texture->CompressionSettings = TC_Normalmap;
	Texture->LODGroup = TEXTUREGROUP_8BitData;
	CHECK(GetSamplerTypeForTexture(Texture.Get()) == SAMPLERTYPE_Data);
	Texture->LODGroup = TEXTUREGROUP_16BitData;
	CHECK(GetSamplerTypeForTexture(Texture.Get()) == SAMPLERTYPE_Data);
}

TEST_CASE("RenderAssets::Textures::TextureCompileRelevantStateHash", "[RenderAssets][SamplerType]")
{
	using UE::Textures::GetTextureCompileRelevantStateHash;

	CHECK(GetTextureCompileRelevantStateHash(nullptr) == 0);

	TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage()));
	Texture->CompressionSettings = TC_Default;
	Texture->SRGB = true;
	const uint64 ColorHash = GetTextureCompileRelevantStateHash(Texture.Get());
	CHECK(ColorHash != 0);

	// Settings outside the sampler type, such as the filter, leave the hash alone.
	Texture->Filter = TF_Nearest;
	CHECK(GetTextureCompileRelevantStateHash(Texture.Get()) == ColorHash);

	// Every setting the sampler type depends on changes it.
	Texture->SRGB = false;
	const uint64 LinearHash = GetTextureCompileRelevantStateHash(Texture.Get());
	CHECK(LinearHash != ColorHash);

	Texture->CompressionSettings = TC_Normalmap;
	CHECK(GetTextureCompileRelevantStateHash(Texture.Get()) != LinearHash);

	Texture->CompressionSettings = TC_Default;
	Texture->VirtualTextureStreaming = true;
	CHECK(GetTextureCompileRelevantStateHash(Texture.Get()) != LinearHash);
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
