// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressionContrast.h"
#include "Materials/Translation/MaterialEmitter.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionContrast)

#define LOCTEXT_NAMESPACE "MaterialExpressionMaterialXContrast"

#if WITH_EDITOR

UMaterialExpressionMaterialXContrast::UMaterialExpressionMaterialXContrast(const FObjectInitializer& ObjectInitializer)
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

int32 UMaterialExpressionMaterialXContrast::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if(!Input.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Contrast Input"));
	}

	int32 IndexAmount = Amount.GetTracedInput().Expression ? Amount.Compile(Compiler) : Compiler->Constant(ConstAmount);
	int32 IndexPivot = Pivot.GetTracedInput().Expression ? Pivot.Compile(Compiler) : Compiler->Constant(ConstPivot);

	int32 IndexSub = Compiler->Sub(Input.Compile(Compiler), IndexPivot);
	int32 IndexMul = Compiler->Mul(IndexSub, IndexAmount);
	int32 IndexAdd = Compiler->Add(IndexMul, IndexPivot);

	return IndexAdd;
}

void UMaterialExpressionMaterialXContrast::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef InputValue = Em.Input(&Input);
	MIR::FValueRef AmountValue = Em.InputDefaultFloat(&Amount, ConstAmount);
	MIR::FValueRef PivotValue = Em.InputDefaultFloat(&Pivot, ConstPivot);

	// (Input - Pivot) * Amount + Pivot
	MIR::FValueRef SubValue = Em.Subtract(InputValue, PivotValue);
	MIR::FValueRef MulValue = Em.Multiply(SubValue, AmountValue);
	Em.Output(0, Em.Add(MulValue, PivotValue));
}

void UMaterialExpressionMaterialXContrast::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MaterialX Contrast"));
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE 