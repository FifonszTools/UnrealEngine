// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "MaterialExpressionBurn.h"
#include "Materials/Translation/MaterialEmitter.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionBurn)

#define LOCTEXT_NAMESPACE "MaterialExpressionMaterialXBurn"

#if WITH_EDITOR

UMaterialExpressionMaterialXBurn::UMaterialExpressionMaterialXBurn(const FObjectInitializer& ObjectInitializer)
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

int32 UMaterialExpressionMaterialXBurn::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if(!A.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Burn input A"));
	}

	if(!B.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Burn input B"));
	}

	int32 IndexAlpha = Alpha.GetTracedInput().Expression ? Alpha.Compile(Compiler) : Compiler->Constant(ConstAlpha);

	int32 OneIndex = Compiler->Constant(1.f);
	auto OneMinus = [&](int32 index)
	{
		return Compiler->Sub(OneIndex, index);
	};

	int32 IndexB = B.Compile(Compiler);
	int32 Burn = OneMinus(Compiler->Div(OneMinus(IndexB), A.Compile(Compiler)));

	return Compiler->Lerp(IndexB, Burn, IndexAlpha);
}

void UMaterialExpressionMaterialXBurn::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef AValue = Em.Input(&A);
	MIR::FValueRef BValue = Em.Input(&B);
	MIR::FValueRef AlphaValue = Em.InputDefaultFloat(&Alpha, ConstAlpha);

	MIR::FValueRef One = Em.ConstantFloat(1.f);
	// 1 - (1 - B) / A
	MIR::FValueRef BurnValue = Em.Subtract(One, Em.Divide(Em.Subtract(One, BValue), AValue));

	Em.Output(0, Em.Lerp(BValue, BurnValue, AlphaValue));
}

void UMaterialExpressionMaterialXBurn::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MaterialX Burn"));
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE 