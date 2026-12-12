// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Sampler type checks for material textures: the errors a material build reports when an authored sampler type does not
// match the texture, and the textures and sampler types font samples get.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialExpressionUtils.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::MaterialExpressionUtils::VerifySamplerType", "[MaterialBuild][SamplerType]")
{
	using MaterialExpressionUtils::VerifySamplerType;

	FString Error;
	CHECK(VerifySamplerType(SP_PCD3D_SM6, nullptr, nullptr, SAMPLERTYPE_Normal, Error));
	CHECK(Error.IsEmpty());

	TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage()));
	Texture->CompressionSettings = TC_Normalmap;
	Texture->SRGB = false;

	CHECK(VerifySamplerType(SP_PCD3D_SM6, nullptr, Texture.Get(), SAMPLERTYPE_Normal, Error));
	CHECK(Error.IsEmpty());

	// A mismatch names both sampler types and the texture.
	CHECK_FALSE(VerifySamplerType(SP_PCD3D_SM6, nullptr, Texture.Get(), SAMPLERTYPE_Color, Error));
	CHECK(Error.StartsWith(TEXT("Sampler type is ")));
	CHECK(Error.EndsWith(Texture->GetPathName()));

	// Normal and Masks sampler types need a linear texture, even when the texture otherwise matches.
	Error.Reset();
	CHECK_FALSE(VerifySamplerType(TEXT("/Game/Mask"), SAMPLERTYPE_Masks, true, SAMPLERTYPE_Masks, Error));
	CHECK(Error.StartsWith(TEXT("To use ")));
	CHECK(Error.EndsWith(TEXT("SRGB must be disabled for /Game/Mask")));

	Error.Reset();
	CHECK(VerifySamplerType(TEXT("/Game/Mask"), SAMPLERTYPE_Masks, false, SAMPLERTYPE_Masks, Error));
	CHECK(Error.IsEmpty());
}

TEST_CASE("MaterialBuild::MaterialExpressionUtils::GetFontPageTexture", "[MaterialBuild][SamplerType]")
{
	using MaterialExpressionUtils::GetFontPageTexture;

	TStrongObjectPtr<UTexture2D> DefaultTexture(NewObject<UTexture2D>(GetTransientPackage()));
	DefaultTexture->SRGB = true;

	TStrongObjectPtr<UTexture2D> DistanceFieldPage(NewObject<UTexture2D>(GetTransientPackage()));
	DistanceFieldPage->CompressionSettings = TC_DistanceFieldFont;
	DistanceFieldPage->SRGB = false;

	TStrongObjectPtr<UFont> Font(NewObject<UFont>(GetTransientPackage()));
	Font->Textures.Add(nullptr);
	Font->Textures.Add(DistanceFieldPage.Get());

	// A page without a texture samples the default texture as color.
	{
		auto [bSuccess, Texture, SamplerType, Error] = GetFontPageTexture(Font.Get(), 0, DefaultTexture.Get(), SP_PCD3D_SM6, nullptr);
		CHECK(bSuccess);
		CHECK(Texture == DefaultTexture.Get());
		CHECK(SamplerType == SAMPLERTYPE_Color);
		CHECK(Error.IsEmpty());
	}

	// Without a default texture, such a page can't be sampled.
	{
		auto [bSuccess, Texture, SamplerType, Error] = GetFontPageTexture(Font.Get(), 0, nullptr, SP_PCD3D_SM6, nullptr);
		CHECK_FALSE(bSuccess);
		CHECK(Texture == nullptr);
		CHECK_FALSE(Error.IsEmpty());
	}

	{
		auto [bSuccess, Texture, SamplerType, Error] = GetFontPageTexture(Font.Get(), 1, DefaultTexture.Get(), SP_PCD3D_SM6, nullptr);
		CHECK(bSuccess);
		CHECK(Texture == DistanceFieldPage.Get());
		CHECK(SamplerType == SAMPLERTYPE_DistanceFieldFont);
	}

	// A page whose settings don't match a font sampler type can't be sampled, and the error says why.
	DistanceFieldPage->CompressionSettings = TC_Normalmap;
	{
		auto [bSuccess, Texture, SamplerType, Error] = GetFontPageTexture(Font.Get(), 1, DefaultTexture.Get(), SP_PCD3D_SM6, nullptr);
		CHECK_FALSE(bSuccess);
		CHECK(Texture == nullptr);
		CHECK(Error.StartsWith(TEXT("Sampler type is ")));
	}
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
