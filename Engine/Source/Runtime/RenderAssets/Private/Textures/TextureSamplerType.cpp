// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Textures/TextureSamplerType.h"

#include "Engine/Texture.h"
#include "Hash/xxhash.h"
#include "MaterialValueType.h"

namespace UE::Textures
{

EMaterialSamplerType GetSamplerTypeForTexture(const UTexture* Texture, bool ForceNoVT)
{
	if (!Texture)
	{
		return SAMPLERTYPE_Color;
	}

	if (Texture->GetMaterialType() == MCT_TextureExternal)
	{
		return SAMPLERTYPE_External;
	}
	else if (Texture->LODGroup == TEXTUREGROUP_8BitData || Texture->LODGroup == TEXTUREGROUP_16BitData)
	{
		return SAMPLERTYPE_Data;
	}

	const bool bVirtual = ForceNoVT ? false : Texture->GetMaterialType() == MCT_TextureVirtual;

	switch (Texture->CompressionSettings)
	{
		case TC_Normalmap:
			return bVirtual ? SAMPLERTYPE_VirtualNormal : SAMPLERTYPE_Normal;
		case TC_Grayscale:
			return Texture->SRGB	? (bVirtual ? SAMPLERTYPE_VirtualGrayscale : SAMPLERTYPE_Grayscale)
									: (bVirtual ? SAMPLERTYPE_VirtualLinearGrayscale : SAMPLERTYPE_LinearGrayscale);
		case TC_Alpha:
			return bVirtual ? SAMPLERTYPE_VirtualAlpha : SAMPLERTYPE_Alpha;
		case TC_Masks:
			return bVirtual ? SAMPLERTYPE_VirtualMasks : SAMPLERTYPE_Masks;
		case TC_DistanceFieldFont:
			return SAMPLERTYPE_DistanceFieldFont;
		default:
			return Texture->SRGB	? (bVirtual ? SAMPLERTYPE_VirtualColor : SAMPLERTYPE_Color)
									: (bVirtual ? SAMPLERTYPE_VirtualLinearColor : SAMPLERTYPE_LinearColor);
	}
}

uint64 GetTextureCompileRelevantStateHash(const UTexture* Texture)
{
	if (!Texture)
	{
		return 0;
	}

	// MaterialType covers the texture dimension/class and whether it is virtual (MCT_TextureVirtual).
	// The derived sampler type covers SRGB, CompressionSettings and LODGroup - everything the
	// translator bakes into the generated sampling code.
	const EMaterialValueType MaterialType = Texture->GetMaterialType();
	const EMaterialSamplerType SamplerType = GetSamplerTypeForTexture(Texture);

	FXxHash64Builder Builder;
	Builder.Update(&MaterialType, sizeof(MaterialType));
	Builder.Update(&SamplerType, sizeof(SamplerType));
	return Builder.Finalize().Hash;
}

} // namespace UE::Textures
