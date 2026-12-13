// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionFunctionOutput* AddFunctionOutput(UMaterialFunction& Function)
	{
		UMaterialExpressionFunctionOutput* Output = AddExpression<UMaterialExpressionFunctionOutput>(Function);
		Output->OutputName = TEXT("Out");
		Output->ConditionallyGenerateId(true);
		return Output;
	}

	UMaterialExpressionMaterialFunctionCall* AddCall(UMaterial& Material, UMaterialFunction& Function)
	{
		UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(Material);
		Call->SetMaterialFunction(&Function);
		return Call;
	}
}

TEST_CASE("MaterialBuild::TranslationErrors::A function output that nothing feeds fails the translation", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestUnconnectedOutput"));
	AddFunctionOutput(*Function);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddCall(*Material, *Function));

	const FTranslation Translation = Translate(*Material);
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.MaterialSource.IsEmpty());
	CHECK(Translation.HasError(TEXT("Missing")));
	// The error says where the call came from
	CHECK(Translation.HasError(TEXT("MF_TestUnconnectedOutput")));
}

TEST_CASE("MaterialBuild::TranslationErrors::A function cannot call itself", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestSelfCall"));
	UMaterialExpressionFunctionOutput* Output = AddFunctionOutput(*Function);
	UMaterialExpressionMaterialFunctionCall* Inner = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Function);
	// The call refuses the function that contains it, so the cycle never reaches the translator
	CHECK(!Inner->SetMaterialFunction(Function.Get()));
	CHECK(Inner->Outputs.Num() == 0);
	Output->A.Connect(0, Inner);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddCall(*Material, *Function));

	const FTranslation Translation = Translate(*Material);
	// The failure is the output nothing feeds, reported against the function
	CHECK(!Translation.bSucceeded);
	CHECK(Translation.HasError(TEXT("Missing")));
	CHECK(Translation.HasError(TEXT("MF_TestSelfCall")));
}

TEST_CASE("MaterialBuild::TranslationFunctionInputs::An open function input reads its preview value", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestPreviewDefault"));
	UMaterialExpressionFunctionInput* Input = AddExpression<UMaterialExpressionFunctionInput>(*Function);
	Input->InputName = TEXT("In");
	Input->InputType = FunctionInput_Scalar;
	Input->bUsePreviewValueAsDefault = true;
	Input->PreviewValue = FVector4f(0.375f, 0.f, 0.f, 0.f);
	Input->ConditionallyGenerateId(true);
	AddFunctionOutput(*Function)->A.Connect(0, Input);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddCall(*Material, *Function));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.37500000f"));
}

TEST_CASE("MaterialBuild::TranslationErrors::A failed translation is reported again when repeated", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterialFunction> Function = NewFunction(TEXT("MF_TestRepeatFailure"));
	AddFunctionOutput(*Function);
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddCall(*Material, *Function));

	const FTranslation First = Translate(*Material);
	const FTranslation Second = Translate(*Material);
	CHECK(!First.bSucceeded);
	CHECK(!Second.bSucceeded);
	REQUIRE(!First.Errors.IsEmpty());
	CHECK(First.AllErrors() == Second.AllErrors());
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
