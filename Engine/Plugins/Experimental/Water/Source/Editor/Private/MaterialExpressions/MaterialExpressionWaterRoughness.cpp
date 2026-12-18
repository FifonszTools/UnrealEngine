// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressions/MaterialExpressionWaterRoughness.h"

#include "WaterMaterialExpressionSample.h"

#define LOCTEXT_NAMESPACE "MaterialExpressionWaterRoughness"

UMaterialExpressionWaterRoughness::UMaterialExpressionWaterRoughness(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	MenuCategories.Add(LOCTEXT("Water", "Water"));
	bShaderInputData = true;
	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT(""), 1, 1, 0, 0, 0));
}

#if WITH_EDITOR
void UMaterialExpressionWaterRoughness::Build(FMaterialEmitter& Em)
{
	Em.Output(0, UE::Water::EmitWaterSample(Em, Position, TEXTVIEW("WaterRoughness"), MIR::FType::MakeFloatScalar(),
		TEXT("return GetWaterRoughness(SamplePositionXY, WaterZoneIndex);")));
}

void UMaterialExpressionWaterRoughness::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Water Roughness"));
}
#endif

#undef LOCTEXT_NAMESPACE
