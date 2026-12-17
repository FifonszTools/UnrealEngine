// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The view and time expression classes the cooker of a game without Engine loads. Their legacy translation is in Engine, in overrides of
// FMaterialExpressionTranslation.

#include "Materials/MaterialExpressionDeltaTime.h"
#include "Materials/MaterialExpressionEyeAdaptation.h"
#include "Materials/MaterialExpressionEyeAdaptationInverse.h"
#include "Materials/MaterialExpressionIsFirstPerson.h"
#include "Materials/MaterialExpressionIsOrthographic.h"
#include "Materials/MaterialExpressionSceneTexelSize.h"
#include "Materials/MaterialExpressionViewProperty.h"
#include "Materials/MaterialExpressionViewSize.h"

#if WITH_EDITOR
#include "Materials/Translation/MaterialEmitter.h"
#include "MIR/MIREmitter.h"

UMaterialExpressionViewProperty::UMaterialExpressionViewProperty(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bShowOutputNameOnPin = true;

	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT("Property")));
	Outputs.Add(FExpressionOutput(TEXT("InvProperty")));
}

void UMaterialExpressionViewProperty::Build(FMaterialEmitter& Em)
{
	for (int32 OutputIndex = 0; OutputIndex < 2; ++OutputIndex)
	{
		const bool bInvProperty = OutputIndex == 1;
		if (Property == MEVP_BufferSize)
		{
			// Materials that handled a buffer larger than the view read the view size as the buffer size, so they stay
			// compatible with scene texture lookups.
			Em.Output(OutputIndex, Em.ViewProperty(MEVP_ViewSize, bInvProperty));
		}
		else if (Property == MEVP_ViewportOffset)
		{
			// Scene texture lookups start at the view rect, so the offset the material sees is zero. The inverse has no
			// meaning and is zero too.
			Em.Output(OutputIndex, Em.ConstantFloat2({ 0.0f, 0.0f }));
		}
		else
		{
			Em.Output(OutputIndex, Em.ViewProperty(Property, bInvProperty));
		}
	}
}

void UMaterialExpressionViewProperty::GetCaption(TArray<FString>& OutCaptions) const
{
	const UEnum* ViewPropertyEnum = StaticEnum<EMaterialExposedViewProperty>();
	check(ViewPropertyEnum);

	OutCaptions.Add(ViewPropertyEnum->GetDisplayNameTextByValue(Property).ToString());
}

void UMaterialExpressionViewSize::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.ViewProperty(MEVP_ViewSize));
}

void UMaterialExpressionViewSize::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("ViewSize"));
}

void UMaterialExpressionIsOrthographic::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("IsOrthographic"));
}

void UMaterialExpressionDeltaTime::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("DeltaTime"));
}

void UMaterialExpressionSceneTexelSize::Build(FMaterialEmitter& Em)
{
	// To make sure any material that were correctly handling BufferUV != ViewportUV, we just lie to material
	// to make it believe ViewSize == BufferSize, so they are still compatible with SceneTextureLookup().
	Em.Output(0, Em.ViewProperty(MEVP_ViewSize, true));
}

void UMaterialExpressionSceneTexelSize::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("SceneTexelSize"));
}

void UMaterialExpressionIsFirstPerson::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("IsFirstPerson"));
}

UMaterialExpressionEyeAdaptation::UMaterialExpressionEyeAdaptation(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT("EyeAdaptation")));
}

void UMaterialExpressionEyeAdaptation::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(FString("EyeAdaptation"));
}

UMaterialExpressionEyeAdaptationInverse::UMaterialExpressionEyeAdaptationInverse(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT("EyeAdaptationInverse")));
}

void UMaterialExpressionEyeAdaptationInverse::Build(FMaterialEmitter& Em)
{
	check(ExternalCodeIdentifiers.Num() == 1);
	// The light value keeps its type: its number of components, so a four component light value is scaled as a whole, and
	// its precision, so a large world coordinate value stays one.
	MIR::FValueRef LightValue = Em.CheckIsScalarOrVector(Em.InputDefaultFloat3(&LightValueInput, { 1.0f, 1.0f, 1.0f }));
	if (LightValue && !LightValue->Type.IsDouble())
	{
		LightValue = Em.CastToFloatKind(LightValue);
	}
	MIR::FValueRef AlphaValue = Em.CastToFloat(Em.InputDefaultFloat(&AlphaInput, 1.0f), 1);
	MIR::FValueRef MultiplierValue = EmitExternalCode(Em, 0, { AlphaValue });
	Em.Output(0, Em.Multiply(LightValue, MultiplierValue));
}

void UMaterialExpressionEyeAdaptationInverse::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(FString("EyeAdaptationInverse"));
}

#endif // WITH_EDITOR
