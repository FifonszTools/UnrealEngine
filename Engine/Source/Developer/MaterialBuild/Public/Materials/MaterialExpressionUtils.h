// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * MaterialExpressionUtils - Utility functions for the material translators
 */

#pragma once

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/TextureDefines.h"
#include "RHIShaderPlatform.h"
#include "Templates/Tuple.h"

#define UE_API MATERIALBUILD_API

enum class ERuntimeVirtualTextureMaterialType : uint8;
class ITargetPlatform;
class UFont;
class UTexture;
namespace UE::Shader { enum class EValueType : uint8; }

// How a translator unpacks a runtime virtual texture sample into an output value.
enum class EVirtualTextureUnpackType
{
	None,
	BaseColorYCoCg,
	NormalBC3,
	NormalBC5,
	NormalBC3BC3,
	NormalBC5BC1,
	HeightR16,
	NormalBGR565,
	BaseColorSRGB,
	DisplacementR16,
};

struct FRuntimeVirtualTextureUnpackProperties
{
	bool bIsBaseColorValid : 1 = false;
	bool bIsSpecularValid : 1 = false;
	bool bIsRoughnessValid : 1 = false;
	bool bIsNormalValid : 1 = false;
	bool bIsWorldHeightValid : 1 = false;
	bool bIsMaskValid : 1 = false;
	bool bIsMask4Valid : 1 = false;
	bool bIsDisplacementValid : 1 = false;

	uint32 UnpackTarget = 0;
	uint32 UnpackMask = 0;
	EVirtualTextureUnpackType UnpackType = EVirtualTextureUnpackType::None;
	TArray<float, TInlineAllocator<4>> ConstantVector;
};

namespace MaterialExpressionUtils
{

/**
 * Returns true if SamplerType is CorrectSamplerType and, for Normal and Masks, the texture is not sRGB. Otherwise returns
 * false and describes the mismatch for the texture named TexturePathName in OutErrorMessage.
 */
UE_API bool VerifySamplerType(const FString& TexturePathName, EMaterialSamplerType CorrectSamplerType, bool bSRGB, EMaterialSamplerType SamplerType, FString& OutErrorMessage);

/**
 * Returns true if a material can sample Texture with SamplerType on ShaderPlatform. A null texture is valid. A virtual
 * sampler type is checked as its non-virtual type where the platform has no virtual texturing, and textures whose sRGB
 * flag changes at runtime accept any color sampler type. Otherwise returns false and describes the mismatch in
 * OutErrorMessage.
 */
UE_API bool VerifySamplerType(EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform, const UTexture* Texture, EMaterialSamplerType SamplerType, FString& OutErrorMessage);

/**
 * Returns the texture and sampler type of page Page of an offline cached Font (DefaultTexture if the page has none), or
 * false and why it can't be sampled, which includes a page with no texture when DefaultTexture is null.
 */
UE_API TTuple<bool, UTexture*, EMaterialSamplerType, FString> GetFontPageTexture(const UFont* Font, int32 Page, UTexture* DefaultTexture, EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform);

/**
 * Computes how output OutputIndex of a Runtime Virtual Texture Sample unpacks MaterialType content, or its default value
 * when bIsVirtualTextureValid is false. Returns false for an invalid output index.
 */
UE_API bool GetRuntimeVirtualTextureUnpackProperties(ERuntimeVirtualTextureMaterialType MaterialType, int32 OutputIndex, bool bIsVirtualTextureValid, FRuntimeVirtualTextureUnpackProperties& OutProperties);

/**
 * Returns the shader type a translator declares for runtime virtual texture uniform UniformIndex, an
 * ERuntimeVirtualTextureShaderUniform. URuntimeVirtualTexture::GetUniformParameter fills that uniform at runtime, so the two
 * must agree on which components each uniform uses.
 */
UE_API UE::Shader::EValueType GetRuntimeVirtualTextureUniformType(int32 UniformIndex);

} // MaterialExpressionUtils

#undef UE_API
