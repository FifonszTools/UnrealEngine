// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// A runtime virtual texture without Engine: the class keeps its /Script/Engine path, the default host makes no render resource,
// the material uniform values come from the texture itself, and material cached data and parameter values hand the texture back typed.

#if WITH_LOW_LEVEL_TESTS

#include "MaterialCachedData.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameters.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VT/RuntimeVirtualTexture.h"
#include "VT/RuntimeVirtualTextureEnum.h"

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::RuntimeVirtualTexture::WithoutEngine", "[RenderAssets][RuntimeVirtualTexture]")
{
	TStrongObjectPtr<URuntimeVirtualTexture> Texture(NewObject<URuntimeVirtualTexture>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Texture);

	SECTION("The class keeps its /Script/Engine path, so saved assets and string references still resolve")
	{
		CHECK(URuntimeVirtualTexture::StaticClass()->GetPathName() == TEXT("/Script/Engine.RuntimeVirtualTexture"));
	}

	SECTION("The default host makes no render resource, so there is no producer or allocation to sample")
	{
		CHECK_FALSE(Texture->GetProducerHandle().IsValid());
		CHECK(Texture->GetAllocatedVirtualTexture() == nullptr);
	}

	SECTION("Initialize sets the world-to-UV and height uniforms the material reads, with or without a render resource")
	{
		const FTransform VolumeToWorld(FQuat::Identity, FVector(100.0, 200.0, 300.0), FVector(4.0, 8.0, 1.0));
		const FBox WorldBounds(FVector(0.0, 0.0, -50.0), FVector(10.0, 10.0, 150.0));
		Texture->Initialize(nullptr, FVTProducerDescription(), VolumeToWorld, WorldBounds, {});

		CHECK(Texture->GetUniformParameter(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform0) == FVector4(100.0, 200.0, 300.0, 1.0));
		CHECK(Texture->GetUniformParameter(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform1) == FVector4(0.25, 0.0, 0.0, 1.0));
		CHECK(Texture->GetUniformParameter(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform2) == FVector4(0.0, 0.125, 0.0, 1.0));
		CHECK(Texture->GetUniformParameter(ERuntimeVirtualTextureShaderUniform_WorldHeightUnpack) == FVector4(200.0, -50.0, 0.0, 0.0));

		Texture->Release();
	}

	SECTION("The default content has a base color, normal and specular layer, and only the base color is sRGB")
	{
		REQUIRE(Texture->GetMaterialType() == ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular);
		CHECK(Texture->GetLayerCount() == URuntimeVirtualTexture::GetLayerCount(ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular));
		CHECK(Texture->IsLayerSRGB(0));
		CHECK_FALSE(Texture->IsLayerSRGB(1));
		CHECK_FALSE(Texture->IsLayerYCoCg(0));
	}

	SECTION("A material's cached data and parameter values hand a runtime virtual texture parameter back as the texture")
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));

		const FMaterialParameterInfo Info(FName(TEXT("RVT")));
		FMaterialCachedExpressionData Data;
		Data.RuntimeEntries[(int32)EMaterialParameterType::RuntimeVirtualTexture].ParameterInfoSet.Add(Info);
		Data.RuntimeVirtualTextureValues.Add(Texture.Get());

		FMaterialParameterMetadata Result;
		REQUIRE(Data.GetParameterValue(EMaterialParameterType::RuntimeVirtualTexture, FMemoryImageMaterialParameterInfo(Info), Result, *Material));
		CHECK(Result.Value.Type == EMaterialParameterType::RuntimeVirtualTexture);
		CHECK(Result.Value.RuntimeVirtualTexture == Texture.Get());
		CHECK(Result.Value.AsTextureObject() == Texture.Get());
	}
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
