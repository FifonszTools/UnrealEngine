// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "TestHarness.h"

// Each case names the regression it catches.
namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* AddScalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionConstant* AddScalar(UMaterialFunction& Function, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Function);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionFunctionInput* AddScalarFunctionInput(UMaterialFunction& Function, const TCHAR* Name, float PreviewValue)
	{
		UMaterialExpressionFunctionInput* Input = AddExpression<UMaterialExpressionFunctionInput>(Function);
		Input->InputName = Name;
		Input->InputType = FunctionInput_Scalar;
		Input->bUsePreviewValueAsDefault = true;
		Input->PreviewValue = FVector4f(PreviewValue, 0.f, 0.f, 0.f);
		Input->ConditionallyGenerateId(true);
		return Input;
	}

	UMaterialExpressionFunctionOutput* AddNamedFunctionOutput(UMaterialFunction& Function, const TCHAR* Name, int32 SortPriority, UMaterialExpression* Source)
	{
		UMaterialExpressionFunctionOutput* Output = AddExpression<UMaterialExpressionFunctionOutput>(Function);
		Output->OutputName = Name;
		Output->SortPriority = SortPriority;
		Output->ConditionallyGenerateId(true);
		Output->A.Connect(0, Source);
		return Output;
	}

	// A function whose only output is its only input.
	TStrongObjectPtr<UMaterialFunction> NewIdentityFunction(const TCHAR* Name, float PreviewValue)
	{
		TStrongObjectPtr<UMaterialFunction> Function = NewFunction(Name);
		AddNamedFunctionOutput(*Function, TEXT("Out"), 0, AddScalarFunctionInput(*Function, TEXT("In"), PreviewValue));
		return Function;
	}

	template<typename OwnerType>
	UMaterialExpressionMaterialFunctionCall* AddFunctionCall(OwnerType& Owner, UMaterialFunction& Function, UMaterialExpression* Input)
	{
		UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(Owner);
		REQUIRE(Call->SetMaterialFunction(&Function));
		REQUIRE(Call->FunctionInputs.Num() == 1);
		if (Input)
		{
			Call->FunctionInputs[0].Input.Connect(0, Input);
		}
		return Call;
	}
}

// Regression: the call drops the value wired to a function input and the function reads its preview value instead.
TEST_CASE("MaterialBuild::TranslationFunctions::A function input receives the value wired to it", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewIdentityFunction(TEXT("MF_TestIdentity"), 0.375f);
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddFunctionCall(*Material, *Function, AddScalar(*Material, 0.625f)));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
}

// Regression: the result of a call is cached per function, so a second call with another value returns the first call's value.
TEST_CASE("MaterialBuild::TranslationFunctions::Two calls of one function keep their own values", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewIdentityFunction(TEXT("MF_TestIdentityTwice"), 0.375f);
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddFunctionCall(*Material, *Function, AddScalar(*Material, 0.625f)));
	Material->GetEditorOnlyData()->Metallic.Connect(0, AddFunctionCall(*Material, *Function, AddScalar(*Material, 0.875f)));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.87500000f"));
}

// Regression: the inputs of the calling function are lost when a function calls another one, so the inner call reads its preview value.
TEST_CASE("MaterialBuild::TranslationFunctions::A value passes through two levels of functions", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Inner = NewIdentityFunction(TEXT("MF_TestInner"), 0.125f);

	const TStrongObjectPtr<UMaterialFunction> Outer = NewFunction(TEXT("MF_TestOuter"));
	UMaterialExpressionFunctionInput* OuterInput = AddScalarFunctionInput(*Outer, TEXT("In"), 0.375f);
	UMaterialExpressionMaterialFunctionCall* InnerCall = AddFunctionCall(*Outer, *Inner, OuterInput);
	AddNamedFunctionOutput(*Outer, TEXT("Out"), 0, InnerCall);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddFunctionCall(*Material, *Outer, AddScalar(*Material, 0.625f)));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.62500000f"));
}

// Regression: the output index of a call is off by one, so a function with two outputs hands out the wrong one.
TEST_CASE("MaterialBuild::TranslationFunctions::Each output of a function is its own value", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestTwoOutputs"));
	AddNamedFunctionOutput(*Function, TEXT("First"), 0, AddScalar(*Function, 0.25f));
	AddNamedFunctionOutput(*Function, TEXT("Second"), 1, AddScalar(*Function, 0.75f));

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
	REQUIRE(Call->SetMaterialFunction(Function.Get()));
	REQUIRE(Call->Outputs.Num() == 2);
	Material->GetEditorOnlyData()->Metallic.Connect(0, Call);
	Material->GetEditorOnlyData()->Roughness.Connect(1, Call);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.25000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.75000000f"));
}

// Regression: a parameter passed into a function is turned into a constant, so changing the parameter on an instance has no effect.
TEST_CASE("MaterialBuild::TranslationFunctions::A parameter passed through a function stays a parameter", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewIdentityFunction(TEXT("MF_TestIdentityParameter"), 0.375f);
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionScalarParameter* Parameter = AddExpression<UMaterialExpressionScalarParameter>(*Material);
	Parameter->ParameterName = TEXT("Rough");
	Parameter->DefaultValue = 0.625f;
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddFunctionCall(*Material, *Function, Parameter));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	INFO(Roughness);
	// The only parameter of the material is the one wired through the function
	CHECK(Roughness.StartsWith(TEXT("__Material_UB__.PreshaderBuffer[")));
	CHECK(!Roughness.Contains(TEXT("0.62500000f")));
}

// Regression: the second call of a function reads another slot than the first, or the parameter of a different function
// shares its slot. The registered parameters are not visible from the HLSL, so this checks the slot each call reads; it
// cannot tell a per-call copy that is merged by name from a single parameter.
TEST_CASE("MaterialBuild::TranslationFunctions::Two calls of a function read the same parameter slot", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestOwnParameter"));
	UMaterialExpressionScalarParameter* Parameter = AddExpression<UMaterialExpressionScalarParameter>(*Function);
	Parameter->ParameterName = TEXT("Inner");
	Parameter->DefaultValue = 0.625f;
	AddNamedFunctionOutput(*Function, TEXT("Out"), 0, Parameter);

	// A second function with a parameter of another name
	const TStrongObjectPtr<UMaterialFunction> OtherFunction = NewFunction(TEXT("MF_TestOtherParameter"));
	UMaterialExpressionScalarParameter* OtherParameter = AddExpression<UMaterialExpressionScalarParameter>(*OtherFunction);
	OtherParameter->ParameterName = TEXT("Other");
	OtherParameter->DefaultValue = 0.125f;
	AddNamedFunctionOutput(*OtherFunction, TEXT("Out"), 0, OtherParameter);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialEditorOnlyData& Data = *Material->GetEditorOnlyData();
	for (FExpressionInput* Input : { &Data.Roughness, &Data.Metallic })
	{
		UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
		REQUIRE(Call->SetMaterialFunction(Function.Get()));
		Input->Connect(0, Call);
	}
	UMaterialExpressionMaterialFunctionCall* OtherCall = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
	REQUIRE(OtherCall->SetMaterialFunction(OtherFunction.Get()));
	Data.Specular.Connect(0, OtherCall);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	INFO(Roughness);
	CHECK(Roughness.StartsWith(TEXT("__Material_UB__.PreshaderBuffer[")));
	// Both calls read the one parameter, and a parameter of another name is a different one
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == Roughness);
	CHECK(Translation.GetPixelInput(TEXT("Specular")).StartsWith(TEXT("__Material_UB__.PreshaderBuffer[")));
	CHECK(Translation.GetPixelInput(TEXT("Specular")) != Roughness);
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
