// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressions/MaterialExpressionWaterDisplacement.h"

#include "WaterMaterialExpressionSample.h"

#define LOCTEXT_NAMESPACE "MaterialExpressionWaterDisplacement"

UMaterialExpressionWaterDisplacement::UMaterialExpressionWaterDisplacement(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	MenuCategories.Add(LOCTEXT("Water", "Water"));
	bShaderInputData = true;

	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT("XYZ"), 1, 1, 1, 1, 0));
	Outputs.Add(FExpressionOutput(TEXT("XY"), 1, 1, 1, 0, 0));
	Outputs.Add(FExpressionOutput(TEXT("Z"), 1, 0, 0, 1, 0));

	bShowOutputNameOnPin = true;
}

#if WITH_EDITOR
void UMaterialExpressionWaterDisplacement::Build(FMaterialEmitter& Em)
{
	const MIR::FValueRef Displacement = UE::Water::EmitWaterSample(Em, Position, TEXTVIEW("WaterDisplacement"), MIR::FType::MakeFloatVector(3),
		TEXT("return GetWaterDisplacement(SamplePositionXY, Scene.Water.DisplacementPageResTotal, WaterZoneIndex);"));
	UE_MIR_CHECK(Em, Displacement);

	Em.Output(0, Displacement);
	Em.Output(1, Em.Swizzle(Displacement, MIR::FSwizzleMask::XY()));
	Em.Output(2, Em.Subscript(Displacement, 2));
}

void UMaterialExpressionWaterDisplacement::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Water Displacement"));
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
