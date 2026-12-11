// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "MaterialExpressionOver.h"
#include "Materials/Translation/MaterialEmitter.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionOver)

#define LOCTEXT_NAMESPACE "MaterialExpressionMaterialXOver"

#if WITH_EDITOR

UMaterialExpressionMaterialXOver::UMaterialExpressionMaterialXOver(const FObjectInitializer& ObjectInitializer)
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

int32 UMaterialExpressionMaterialXOver::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if(!A.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Over input A"));
	}

	if(!B.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Over input B"));
	}

	int32 IndexAlpha = Alpha.GetTracedInput().Expression ? Alpha.Compile(Compiler) : Compiler->Constant(ConstAlpha);

	int32 IndexA = A.Compile(Compiler);
	int32 IndexB = B.Compile(Compiler);

	int32 IndexAlphaA = Compiler->ComponentMask(IndexA, false, false, false, true);

	int32 IndexOneMinusAlphaA = Compiler->Sub(Compiler->Constant(1.f), IndexAlphaA);
	int32 Over = Compiler->Add(IndexA, Compiler->Mul(IndexB, IndexOneMinusAlphaA));

	return Compiler->Lerp(IndexB, Over, IndexAlpha);
}

void UMaterialExpressionMaterialXOver::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef AValue = Em.Input(&A);
	MIR::FValueRef BValue = Em.Input(&B);
	MIR::FValueRef AlphaValue = Em.InputDefaultFloat(&Alpha, ConstAlpha);

	// A + B * (1 - a)
	MIR::FValueRef AlphaA = Em.Swizzle(AValue, MIR::FSwizzleMask(false, false, false, true));
	MIR::FValueRef OneMinusAlphaA = Em.Subtract(Em.ConstantFloat(1.f), AlphaA);
	MIR::FValueRef OverValue = Em.Add(AValue, Em.Multiply(BValue, OneMinusAlphaA));
	Em.Output(0, Em.Lerp(BValue, OverValue, AlphaValue));
}

void UMaterialExpressionMaterialXOver::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MaterialX Over"));
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE 