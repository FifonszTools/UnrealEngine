// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "MaterialExpressionRampLeftRight.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#include "Materials/Translation/MaterialEmitter.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionRampLeftRight)

#define LOCTEXT_NAMESPACE "MaterialExpressionMaterialXRampLeftRight"

#if WITH_EDITOR

UMaterialExpressionMaterialXRampLeftRight::UMaterialExpressionMaterialXRampLeftRight(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Structure to hold one-time initialization
	struct FConstructorStatics
	{
		FText NAME_MaterialX;
		FConstructorStatics()
			: NAME_MaterialX(LOCTEXT("MaterialX", "MaterialX"))
		{}
	};
	static FConstructorStatics ConstructorStatics;

	MenuCategories.Add(ConstructorStatics.NAME_MaterialX);
}

int32 UMaterialExpressionMaterialXRampLeftRight::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if(!A.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX RampLR input A"));
	}

	if(!B.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX RampLR input B"));
	}

	int32 CoordinateIndex = Coordinates.GetTracedInput().Expression ? Coordinates.Compile(Compiler) : Compiler->TextureCoordinate(ConstCoordinate, false, false);

	return Compiler->Lerp(A.Compile(Compiler), B.Compile(Compiler), Compiler->Saturate(Compiler->ComponentMask(CoordinateIndex, true, false, false, false)));
}

void UMaterialExpressionMaterialXRampLeftRight::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef AValue = Em.Input(&A);
	MIR::FValueRef BValue = Em.Input(&B);

	MIR::FValueRef CoordsValue = Coordinates.GetTracedInput().Expression
		? Em.Input(&Coordinates)
		: Em.TexCoord(ConstCoordinate);

	MIR::FValueRef U = Em.Swizzle(CoordsValue, MIR::FSwizzleMask(true, false, false, false));
	Em.Output(0, Em.Lerp(AValue, BValue, Em.Saturate(U)));
}

void UMaterialExpressionMaterialXRampLeftRight::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MaterialX RampLR"));
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE 