// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressions/MaterialExpressionWaterFoamSim.h"

#include "WaterMaterialExpressionSample.h"

#define LOCTEXT_NAMESPACE "MaterialExpressionWaterFoamSim"

UMaterialExpressionWaterFoamSim::UMaterialExpressionWaterFoamSim(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	MenuCategories.Add(LOCTEXT("Water", "Water"));
	bShaderInputData = true;

	Outputs.Reset();
	Outputs.Add(FExpressionOutput(TEXT(""), 1, 1, 0, 0, 0));
}

#if WITH_EDITOR
void UMaterialExpressionWaterFoamSim::Build(FMaterialEmitter& Em)
{
	Em.Output(0, UE::Water::EmitWaterSample(Em, Position, TEXTVIEW("WaterFoamSim"), MIR::FType::MakeFloatScalar(),
		TEXT("return GetWaterFoam(SamplePositionXY, WaterZoneIndex);")));
}

void UMaterialExpressionWaterFoamSim::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Water Foam Sim"));
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
