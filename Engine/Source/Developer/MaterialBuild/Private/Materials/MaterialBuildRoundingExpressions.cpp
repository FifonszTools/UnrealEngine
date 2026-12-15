// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The rounding, remainder, exponential, logarithm and square root expression classes the cooker of a game without Engine loads. Their legacy
// translation is in Engine, in overrides of FMaterialExpressionTranslation.

#include "Materials/MaterialExpressionCeil.h"
#include "Materials/MaterialExpressionExponential.h"
#include "Materials/MaterialExpressionExponential2.h"
#include "Materials/MaterialExpressionFmod.h"
#include "Materials/MaterialExpressionLogarithm.h"
#include "Materials/MaterialExpressionLogarithm10.h"
#include "Materials/MaterialExpressionLogarithm2.h"
#include "Materials/MaterialExpressionModulo.h"
#include "Materials/MaterialExpressionRound.h"
#include "Materials/MaterialExpressionSign.h"
#include "Materials/MaterialExpressionSquareRoot.h"
#include "Materials/MaterialExpressionTruncate.h"
#include "Materials/MaterialExpressionTruncateLWC.h"

#if WITH_EDITOR
#include "MaterialValueType.h"
#include "Materials/MaterialBuildUtils.h"
#include "Materials/Translation/MaterialEmitter.h"

void UMaterialExpressionCeil::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Ceil(Em.Input(&Input)));
}

EMaterialValueType UMaterialExpressionCeil::GetOutputValueType(int32 OutputIndex)
{
	return static_cast<EMaterialValueType>(MCT_Float | MCT_UInt);
}

void UMaterialExpressionCeil::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Ceil"));
}

void UMaterialExpressionRound::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Round(Em.Input(&Input)));
}

EMaterialValueType UMaterialExpressionRound::GetOutputValueType(int32 OutputIndex)
{
	return static_cast<EMaterialValueType>(MCT_Float | MCT_UInt);
}

void UMaterialExpressionRound::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Round"));
}

void UMaterialExpressionRound::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Rounds the value up to the next whole number if the fractional part is greater than or equal to half, else rounds down."), 40, OutToolTip);
}

void UMaterialExpressionTruncate::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Truncate(Em.Input(&Input)));
}

EMaterialValueType UMaterialExpressionTruncate::GetOutputValueType(int32 OutputIndex)
{
	return static_cast<EMaterialValueType>(MCT_Float | MCT_UInt);
}

void UMaterialExpressionTruncate::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Truncate"));
}

void UMaterialExpressionTruncate::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Truncates a value by discarding the fractional part."), 40, OutToolTip);
}

void UMaterialExpressionTruncateLWC::Build(FMaterialEmitter& Em)
{
	MIR::FValueRef InputValue = Em.Input(&Input);
	int32 LWCTruncateMode = UE::MaterialBuild::GetLWCTruncateMode();

	if (InputValue && (LWCTruncateMode == 1 || LWCTruncateMode == 2))
	{
		TOptional<MIR::FPrimitive> Primitive = InputValue->Type.AsPrimitive();
		if (Primitive && Primitive->ScalarKind == MIR::EScalarKind::Double)
		{
			Em.Output(0, Em.CastToFloatKind(Em.Input(&Input)));
			return;
		}
	}

	Em.Output(0, InputValue);
}

void UMaterialExpressionSign::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Sign(Em.Input(&Input)));
}

void UMaterialExpressionSign::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Sign"));
}

void UMaterialExpressionSign::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns -1 if the input is less than 0, 1 if greater, or 0 if equal."), 40, OutToolTip);
}

void UMaterialExpressionFmod::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Fmod(Em.Input(&A), Em.Input(&B)));
}

void UMaterialExpressionFmod::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Fmod"));
}

void UMaterialExpressionModulo::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Operator(MIR::BO_Modulo, Em.Input(&A), Em.Input(&B)));
}

EMaterialValueType UMaterialExpressionModulo::GetInputValueType(int32 InputIndex)
{
	return static_cast<EMaterialValueType>(MCT_Float | MCT_LWCType | MCT_UInt);
}

EMaterialValueType UMaterialExpressionModulo::GetOutputValueType(int32 OutputIndex)
{
	return static_cast<EMaterialValueType>(MCT_Float | MCT_LWCType | MCT_UInt);
}

void UMaterialExpressionModulo::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Modulo"));
}

FText UMaterialExpressionModulo::GetKeywords() const
{
	return FText::FromString(TEXT("%"));
}

void UMaterialExpressionExponential::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Exponential(Em.Input(&Input)));
}

void UMaterialExpressionExponential::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Exp"));
}

void UMaterialExpressionExponential::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns the base-e exponential, or e^x, of the input."), 40, OutToolTip);
}

void UMaterialExpressionExponential2::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Exponential2(Em.Input(&Input)));
}

void UMaterialExpressionExponential2::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Exp2"));
}

void UMaterialExpressionExponential2::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns the base 2 exponential, or 2^x, of the input."), 40, OutToolTip);
}

void UMaterialExpressionLogarithm::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm(Em.Input(&Input)));
}

void UMaterialExpressionLogarithm::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Log"));
}

void UMaterialExpressionLogarithm::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns the base-e logarithm, or natural logarithm, of the input. Input should be greater than 0."), 40, OutToolTip);
}

void UMaterialExpressionLogarithm2::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm2(Em.Input(&X)));
}

void UMaterialExpressionLogarithm2::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Log2"));
}

void UMaterialExpressionLogarithm2::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns the base-2 logarithm of the input. Input should be greater than 0."), 40, OutToolTip);
}

void UMaterialExpressionLogarithm10::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Logarithm10(Em.Input(&X)));
}

void UMaterialExpressionLogarithm10::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Log10"));
}

void UMaterialExpressionLogarithm10::GetExpressionToolTip(TArray<FString>& OutToolTip)
{
	ConvertToMultilineToolTip(TEXT("Returns the base-10 logarithm of the input. Input should be greater than 0."), 40, OutToolTip);
}

void UMaterialExpressionSquareRoot::Build(FMaterialEmitter& Em)
{
	Em.Output(0, Em.Sqrt(Em.Input(&Input)));
}

void UMaterialExpressionSquareRoot::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Sqrt"));
}
#endif // WITH_EDITOR
