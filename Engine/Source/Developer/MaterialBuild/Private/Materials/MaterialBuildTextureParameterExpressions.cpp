// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The base class of the texture sample parameter expressions, which the cooker of a game without Engine loads. Its legacy
// translation is in Engine, in an override of FMaterialExpressionTranslation.

#include "Materials/MaterialExpressionTextureSampleParameter.h"

#if WITH_EDITOR
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/Translation/Utility.h"

UMaterialExpressionTextureSampleParameter::UMaterialExpressionTextureSampleParameter(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bIsParameterExpression = true;
	bShowTextureInputPin = false;
}

void UMaterialExpressionTextureSampleParameter::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Texture Param"));
	OutCaptions.Add(FString::Printf(TEXT("'%s'"), *ParameterName.ToString()));
}

bool UMaterialExpressionTextureSampleParameter::MatchesSearchQuery(const TCHAR* SearchQuery)
{
	if (ParameterName.ToString().Contains(SearchQuery))
	{
		return true;
	}

	return Super::MatchesSearchQuery(SearchQuery);
}

FString UMaterialExpressionTextureSampleParameter::GetEditableName() const
{
	return ParameterName.ToString();
}

void UMaterialExpressionTextureSampleParameter::SetEditableName(const FString& NewName)
{
	ParameterName = *NewName;
}

void UMaterialExpressionTextureSampleParameter::ValidateParameterName(const bool bAllowDuplicateName)
{
	ValidateParameterNameInternal(this, Material, bAllowDuplicateName);
}

bool UMaterialExpressionTextureSampleParameter::SetParameterValue(FName InParameterName, UTexture* InValue, EMaterialExpressionSetParameterValueFlags Flags)
{
	if (InParameterName == ParameterName)
	{
		if (Texture != InValue)
		{
			Texture = InValue;
			if (EnumHasAnyFlags(Flags, EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty))
			{
				UE::Materials::SendPostEditChangeProperty(this, GET_MEMBER_NAME_STRING_CHECKED(ThisClass, Texture));
			}
		}
		return true;
	}
	return false;
}

bool UMaterialExpressionTextureSampleParameter::TextureIsValid(UTexture* /*InTexture*/, FString& OutMessage)
{
	OutMessage = TEXT("Invalid texture type");
	return false;
}

void UMaterialExpressionTextureSampleParameter::SetDefaultTexture()
{
	// Does nothing in the base case...
}

void UMaterialExpressionTextureSampleParameter::Build(FMaterialEmitter& Em)
{
	BuildTextureSampleParameter(Em);
}

void UMaterialExpressionTextureSampleParameter::BuildTextureSampleParameter(FMaterialEmitter& Em)
{
	FString ErrorMessage;
	if (!TextureIsValid(Texture, ErrorMessage))
	{
		UE_MIR_ERROR(Em, TEXT("%s"), *ErrorMessage);
	}

	MIR::FValueRef ParameterValue = MaterialTranslation::BuildParameterValue(Em, this, { .SamplerType = SamplerType });
	UE_MIR_CHECK(Em, ParameterValue);

	// Named parameter nodes ignore the AutomaticViewMipBias pin and use the property (legacy parity)
	const bool bHasParameterName = GetParameterName().IsValid() && !GetParameterName().IsNone();
	BuildTextureSampleExpression(Em, ParameterValue, SamplerType, /*bMarkPotentiallyManipulateTexCoords=*/true, /*bAutomaticViewMipBiasFromProperty=*/bHasParameterName);
}

void UMaterialExpressionTextureSampleParameter::BuildTextureSampleParameterWithCoordinatesInput(FMaterialEmitter& Em)
{
	MIR::FValueRef CoordinatesValue = Em.Input(&Coordinates);
	UE_MIR_CHECK(Em, CoordinatesValue);

	BuildTextureSampleParameter(Em);
}
#endif // WITH_EDITOR
