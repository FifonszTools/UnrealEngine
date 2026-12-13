// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialExpressionAppend4Vector.h"
#if WITH_EDITOR
#include "MaterialCompiler.h"
#include "Materials/Translation/MaterialEmitter.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionAppend4Vector)

#define LOCTEXT_NAMESPACE "MaterialExpressionMaterialXAppend4Vector"

#if WITH_EDITOR

UMaterialExpressionMaterialXAppend4Vector::UMaterialExpressionMaterialXAppend4Vector(const FObjectInitializer& ObjectInitializer)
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

int32 UMaterialExpressionMaterialXAppend4Vector::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if(!A.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Append4 input A"));
	}
	else if(!B.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Append4 input B"));
	}
	else if(!C.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Append4 input C"));
	}
	else if(!D.GetTracedInput().Expression)
	{
		return Compiler->Errorf(TEXT("Missing MaterialX Append4 input D"));
	}
	else
	{
		int32 Arg1 = A.Compile(Compiler);
		int32 Arg2 = B.Compile(Compiler);
		int32 Arg3 = C.Compile(Compiler);
		int32 Arg4 = D.Compile(Compiler);
		return Compiler->AppendVector(Arg1,
			   Compiler->AppendVector(Arg2,
			   Compiler->AppendVector(Arg3, Arg4)));
	}
}

void UMaterialExpressionMaterialXAppend4Vector::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef AValue = Em.Input(&A);
	MIR::FValueRef BValue = Em.Input(&B);
	MIR::FValueRef CValue = Em.Input(&C);
	MIR::FValueRef DValue = Em.Input(&D);
	UE_MIR_CHECK(Em, AValue, BValue, CValue, DValue);

	// Vector reads a null C or D as absent (and requires C when D is set), but like legacy AppendVector an input
	// with no value gives no value.
	if (!AValue || !BValue || !CValue || !DValue)
	{
		return;
	}

	Em.Output(0, Em.Vector(AValue, BValue, CValue, DValue));
}

void UMaterialExpressionMaterialXAppend4Vector::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MaterialX Append4"));
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE