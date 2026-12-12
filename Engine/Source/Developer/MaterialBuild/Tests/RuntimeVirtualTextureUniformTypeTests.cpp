// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The shader types translators declare for runtime virtual texture uniforms must cover every component the texture fills at
// runtime, or a material reads truncated world-to-UV or height values.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Materials/MaterialExpressionUtils.h"
#include "Misc/ScopeExit.h"
#include "Shader/ShaderTypes.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VT/RuntimeVirtualTexture.h"
#include "VT/RuntimeVirtualTextureEnum.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::MaterialExpressionUtils::GetRuntimeVirtualTextureUniformType", "[MaterialBuild][RuntimeVirtualTexture]")
{
	using MaterialExpressionUtils::GetRuntimeVirtualTextureUniformType;

	TStrongObjectPtr<URuntimeVirtualTexture> Texture(NewObject<URuntimeVirtualTexture>(GetTransientPackage(), NAME_None, RF_Transient));
	REQUIRE(Texture);

	// A rotated, offset volume makes every world-to-UV component non-zero, so a declared type too narrow for the data shows up.
	const FTransform VolumeToWorld(FQuat(FRotator(30.0, 45.0, 60.0)), FVector(100000.0, 200000.0, 300.0), FVector(4.0, 8.0, 2.0));
	const FBox WorldBounds(FVector(0.0, 0.0, -50.0), FVector(10.0, 10.0, 150.0));
	Texture->Initialize(nullptr, FVTProducerDescription(), VolumeToWorld, WorldBounds, {});
	ON_SCOPE_EXIT { Texture->Release(); };

	for (int32 UniformIndex = 0; UniformIndex < ERuntimeVirtualTextureShaderUniform_Count; ++UniformIndex)
	{
		INFO("Uniform " << UniformIndex);
		const UE::Shader::EValueType Type = GetRuntimeVirtualTextureUniformType(UniformIndex);
		const int32 NumComponents = UE::Shader::GetValueTypeDescription(Type).NumComponents;
		REQUIRE(NumComponents >= 1);
		REQUIRE(NumComponents <= 3);

		// Components past the declared width carry no data. The world-to-UV rows are vectors whose fourth component is padding.
		const FVector4 Value = Texture->GetUniformParameter(UniformIndex);
		for (int32 Component = 0; Component < 3; ++Component)
		{
			if (Component >= NumComponents)
			{
				CHECK(Value[Component] == 0.0);
			}
		}
	}

	SECTION("The world origin needs large-world precision; the axis and height rows do not")
	{
		CHECK(UE::Shader::IsLWCType(GetRuntimeVirtualTextureUniformType(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform0)));
		CHECK_FALSE(UE::Shader::IsLWCType(GetRuntimeVirtualTextureUniformType(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform1)));
		CHECK_FALSE(UE::Shader::IsLWCType(GetRuntimeVirtualTextureUniformType(ERuntimeVirtualTextureShaderUniform_WorldToUVTransform2)));
		CHECK_FALSE(UE::Shader::IsLWCType(GetRuntimeVirtualTextureUniformType(ERuntimeVirtualTextureShaderUniform_WorldHeightUnpack)));
	}

	SECTION("The height row is the height range and the minimum height, and nothing else")
	{
		const FVector4 Height = Texture->GetUniformParameter(ERuntimeVirtualTextureShaderUniform_WorldHeightUnpack);
		CHECK(Height == FVector4(200.0, -50.0, 0.0, 0.0));
		CHECK(UE::Shader::GetValueTypeDescription(GetRuntimeVirtualTextureUniformType(ERuntimeVirtualTextureShaderUniform_WorldHeightUnpack)).NumComponents == 2);
	}
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
