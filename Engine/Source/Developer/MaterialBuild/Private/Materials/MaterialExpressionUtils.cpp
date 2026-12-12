// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionUtils.h"

#include "Engine/Font.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "MaterialShared.h"
#include "RenderAssetsLogs.h"
#include "RenderUtils.h"
#include "Shader/ShaderTypes.h"
#include "Textures/TextureSamplerType.h"
#include "UObject/Class.h"
#include "VT/RuntimeVirtualTextureEnum.h"

namespace MaterialExpressionUtils
{

bool VerifySamplerType(const FString& TexturePathName, EMaterialSamplerType CorrectSamplerType, bool bSRGB, EMaterialSamplerType SamplerType, FString& OutErrorMessage)
{
	if (SamplerType != CorrectSamplerType)
	{
		UEnum* SamplerTypeEnum = StaticEnum<EMaterialSamplerType>();
		check(SamplerTypeEnum);

		const FString SamplerTypeDisplayName = SamplerTypeEnum->GetDisplayNameTextByValue(SamplerType).ToString();
		const FString TextureTypeDisplayName = SamplerTypeEnum->GetDisplayNameTextByValue(CorrectSamplerType).ToString();

		OutErrorMessage = FString::Printf(TEXT("Sampler type is %s, should be %s for %s"), *SamplerTypeDisplayName, *TextureTypeDisplayName, *TexturePathName);

		return false;
	}

	if ((SamplerType == SAMPLERTYPE_Normal || SamplerType == SAMPLERTYPE_Masks) && bSRGB)
	{
		UEnum* SamplerTypeEnum = StaticEnum<EMaterialSamplerType>();
		check(SamplerTypeEnum);

		const FString SamplerTypeDisplayName = SamplerTypeEnum->GetDisplayNameTextByValue(SamplerType).ToString();

		OutErrorMessage = FString::Printf(TEXT("To use '%s' as sampler type, SRGB must be disabled for %s"), *SamplerTypeDisplayName, *TexturePathName);

		return false;
	}

	return true;
}

bool VerifySamplerType(EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform, const UTexture* Texture, EMaterialSamplerType SamplerType, FString& OutErrorMessage)
{
	if (!Texture)
	{
		return true;
	}

	EMaterialSamplerType CorrectSamplerType = UE::Textures::GetSamplerTypeForTexture(Texture);
	bool bIsVirtualTextured = IsVirtualSamplerType(SamplerType);
	if (bIsVirtualTextured && !UseVirtualTexturing(ShaderPlatform))
	{
		SamplerType = UE::Textures::GetSamplerTypeForTexture(Texture, !bIsVirtualTextured);
	}

	// Textures whose SRGB flag is updated at runtime (e.g. UMediaTexture driven by the
	// currently playing sample) should accept Color and LinearColor sampler types
	// interchangeably. Otherwise the load-time default can mismatch an authored sampler
	// before any playback has occurred and cause the material to fail compile.
	if (Texture->HasRuntimeVariableSRGB())
	{
		auto IsColorOrLinearColorFn = [](EMaterialSamplerType Type)
		{
			return Type == SAMPLERTYPE_Color
				|| Type == SAMPLERTYPE_LinearColor
				|| Type == SAMPLERTYPE_VirtualColor
				|| Type == SAMPLERTYPE_VirtualLinearColor;
		};

		if (IsColorOrLinearColorFn(CorrectSamplerType) && IsColorOrLinearColorFn(SamplerType))
		{
			return true;
		}
	}

	return VerifySamplerType(Texture->GetPathName(), CorrectSamplerType, Texture->SRGB, SamplerType, OutErrorMessage);
}

TTuple<bool, UTexture*, EMaterialSamplerType, FString> GetFontPageTexture(const UFont* Font, int32 Page, UTexture* DefaultTexture, EShaderPlatform ShaderPlatform, const ITargetPlatform* TargetPlatform)
{
	UTexture* Texture = Font->Textures[Page];
	if (!Texture)
	{
		UE_LOGF(LogMaterial, Log, "Invalid font texture. Using default texture");
		Texture = DefaultTexture;
	}
	if (!Texture)
	{
		return { false, nullptr, SAMPLERTYPE_MAX, FString::Printf(TEXT("Font page %d has no texture and there is no default texture"), Page) };
	}

	EMaterialSamplerType ExpectedSamplerType;
	if (Texture->CompressionSettings == TC_DistanceFieldFont)
	{
		ExpectedSamplerType = SAMPLERTYPE_DistanceFieldFont;
	}
	else
	{
		ExpectedSamplerType = Texture->SRGB ? SAMPLERTYPE_Color : SAMPLERTYPE_LinearColor;
	}

	FString SamplerTypeError;
	if (!VerifySamplerType(ShaderPlatform, TargetPlatform, Texture, ExpectedSamplerType, SamplerTypeError))
	{
		return { false, nullptr, SAMPLERTYPE_MAX, SamplerTypeError };
	}

	return { true, Texture, ExpectedSamplerType, FString() };
}

bool GetRuntimeVirtualTextureUnpackProperties(ERuntimeVirtualTextureMaterialType MaterialType, int32 OutputIndex, bool bIsVirtualTextureValid, FRuntimeVirtualTextureUnpackProperties& Output)
{
	Output = FRuntimeVirtualTextureUnpackProperties{};

	switch (MaterialType)
	{
		case ERuntimeVirtualTextureMaterialType::BaseColor: Output.bIsBaseColorValid = true; break;
		case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Roughness: Output.bIsBaseColorValid = Output.bIsNormalValid = Output.bIsRoughnessValid = true; break;
		case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular: Output.bIsRoughnessValid = Output.bIsBaseColorValid = Output.bIsNormalValid = Output.bIsSpecularValid = true; break;
		case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_YCoCg: Output.bIsRoughnessValid = Output.bIsBaseColorValid = Output.bIsNormalValid = Output.bIsSpecularValid = true; break;
		case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_Mask_YCoCg: Output.bIsRoughnessValid = Output.bIsBaseColorValid = Output.bIsNormalValid = Output.bIsSpecularValid = Output.bIsMaskValid = true; break;
		case ERuntimeVirtualTextureMaterialType::Mask4: Output.bIsMask4Valid = true; break;
		case ERuntimeVirtualTextureMaterialType::WorldHeight: Output.bIsWorldHeightValid = true; break;
		case ERuntimeVirtualTextureMaterialType::Displacement: Output.bIsDisplacementValid = true; break;
	}

	switch (OutputIndex)
	{
		case 0:
			if (bIsVirtualTextureValid && Output.bIsBaseColorValid)
			{
				switch (MaterialType)
				{
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_YCoCg: [[fallthrough]];
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_Mask_YCoCg: Output.UnpackType = EVirtualTextureUnpackType::BaseColorYCoCg; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Roughness: Output.UnpackType = EVirtualTextureUnpackType::BaseColorSRGB; break;
					default: Output.UnpackTarget = 0; Output.UnpackMask = 0x7; break;
				}
			}
			else
			{
				Output.ConstantVector = { 0.f, 0.f, 0.f };
			}
			break;
		case 1:
			if (bIsVirtualTextureValid && Output.bIsSpecularValid)
			{
				switch (MaterialType)
				{
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular: Output.UnpackTarget = 1; Output.UnpackMask = 0x1; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_YCoCg: [[fallthrough]];
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_Mask_YCoCg: Output.UnpackTarget = 2; Output.UnpackMask = 0x1; break;
				}
			}
			else
			{
				Output.ConstantVector = { 0.5f };
			}
			break;
		case 2:
			if (bIsVirtualTextureValid && Output.bIsRoughnessValid)
			{
				switch (MaterialType)
				{
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Roughness: Output.UnpackTarget = 1; Output.UnpackMask = 0x2; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular: Output.UnpackTarget = 1; Output.UnpackMask = 0x2; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_YCoCg: [[fallthrough]];
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_Mask_YCoCg: Output.UnpackTarget = 2; Output.UnpackMask = 0x2; break;
				}
			}
			else
			{
				Output.ConstantVector = { 0.5f };
			}
			break;
		case 3:
			if (bIsVirtualTextureValid && Output.bIsNormalValid)
			{
				switch (MaterialType)
				{
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Roughness: Output.UnpackType = EVirtualTextureUnpackType::NormalBGR565; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular: Output.UnpackType = EVirtualTextureUnpackType::NormalBC3BC3; break;
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_YCoCg: [[fallthrough]];
					case ERuntimeVirtualTextureMaterialType::BaseColor_Normal_Specular_Mask_YCoCg: Output.UnpackType = EVirtualTextureUnpackType::NormalBC5BC1; break;
				}
			}
			else
			{
				Output.ConstantVector = { 0.f, 0.f, 1.f };
			}
			break;
		case 4:
			if (bIsVirtualTextureValid && Output.bIsWorldHeightValid)
			{
				Output.UnpackType = EVirtualTextureUnpackType::HeightR16;
			}
			else
			{
				Output.ConstantVector = { 0.f };
			}
			break;
		case 5:
			if (bIsVirtualTextureValid && Output.bIsMaskValid)
			{
				Output.UnpackTarget = 2; Output.UnpackMask = 0x8;
			}
			else
			{
				Output.ConstantVector = { 1.f };
			}
			break;
		case 6:
			if (bIsVirtualTextureValid && Output.bIsDisplacementValid)
			{
				Output.UnpackType = EVirtualTextureUnpackType::DisplacementR16;
			}
			else
			{
				Output.ConstantVector = { 0.f };
			}
			break;
		case 7:
			if (bIsVirtualTextureValid && Output.bIsMask4Valid)
			{
				Output.UnpackTarget = 0; Output.UnpackMask = 0xf;
			}
			else
			{
				Output.ConstantVector = { 0.f, 0.f, 0.f, 0.f };
			}
			break;
		default:
			return false;
	}
	return true;
}

UE::Shader::EValueType GetRuntimeVirtualTextureUniformType(int32 UniformIndex)
{
	switch (UniformIndex)
	{
	case ERuntimeVirtualTextureShaderUniform_WorldToUVTransform0: return UE::Shader::EValueType::Double3;
	case ERuntimeVirtualTextureShaderUniform_WorldToUVTransform1: return UE::Shader::EValueType::Float3;
	case ERuntimeVirtualTextureShaderUniform_WorldToUVTransform2: return UE::Shader::EValueType::Float3;
	case ERuntimeVirtualTextureShaderUniform_WorldHeightUnpack: return UE::Shader::EValueType::Float2;
	default:
		break;
	}

	check(0);
	return UE::Shader::EValueType::Float4;
}

} // MaterialExpressionUtils
