// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionMultiply* AddProduct(UMaterial& Material, UMaterialExpression* A, UMaterialExpression* B)
	{
		UMaterialExpressionMultiply* Product = AddExpression<UMaterialExpressionMultiply>(Material);
		Product->A.Connect(0, A);
		Product->B.Connect(0, B);
		return Product;
	}
}

TEST_CASE("MaterialBuild::TranslationMultiply::Constants multiply into a constant", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant* Two = AddExpression<UMaterialExpressionConstant>(*Material);
	Two->R = 2.f;
	UMaterialExpressionConstant* Three = AddExpression<UMaterialExpressionConstant>(*Material);
	Three->R = 3.f;
	UMaterialExpressionConstant* Four = AddExpression<UMaterialExpressionConstant>(*Material);
	Four->R = 4.f;
	// (2 * 3) * 4
	UMaterialExpressionMultiply* Chain = AddProduct(*Material, AddProduct(*Material, Two, Three), Four);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Chain);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("24.000000f"));
}

TEST_CASE("MaterialBuild::TranslationMultiply::An input that is not connected is the constant on the expression", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionMultiply* Product = AddExpression<UMaterialExpressionMultiply>(*Material);
	Product->ConstA = 2.f;
	Product->ConstB = 3.f;
	Material->GetEditorOnlyData()->Roughness.Connect(0, Product);

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("6.0000000f"));
}

TEST_CASE("MaterialBuild::TranslationMultiply::A vector and a scalar multiply channel by channel in either order", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant3Vector* Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Vector->Constant = FLinearColor(1.f, 2.f, 3.f);
	UMaterialExpressionConstant* Scalar = AddExpression<UMaterialExpressionConstant>(*Material);
	Scalar->R = 2.f;
	Material->GetEditorOnlyData()->BaseColor.Connect(0, AddProduct(*Material, Vector, Scalar));

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("float3(2.0000000f, 4.0000000f, 6.0000000f)"));

	// The scalar first
	const TStrongObjectPtr<UMaterial> Reversed = NewMaterial();
	UMaterialExpressionConstant3Vector* ReversedVector = AddExpression<UMaterialExpressionConstant3Vector>(*Reversed);
	ReversedVector->Constant = FLinearColor(1.f, 2.f, 3.f);
	UMaterialExpressionConstant* ReversedScalar = AddExpression<UMaterialExpressionConstant>(*Reversed);
	ReversedScalar->R = 2.f;
	Reversed->GetEditorOnlyData()->BaseColor.Connect(0, AddProduct(*Reversed, ReversedScalar, ReversedVector));
	const FTranslation ReversedTranslation = Translate(*Reversed);
	REQUIRE(ReversedTranslation.bSucceeded);
	CHECK(ReversedTranslation.GetPixelInput(TEXT("BaseColor")) == TEXT("float3(2.0000000f, 4.0000000f, 6.0000000f)"));
}

TEST_CASE("MaterialBuild::TranslationMultiply::Two vectors multiply channel by channel", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant3Vector* First = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	First->Constant = FLinearColor(1.f, 2.f, 3.f);
	UMaterialExpressionConstant3Vector* Second = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Second->Constant = FLinearColor(2.f, 3.f, 4.f);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, AddProduct(*Material, First, Second));

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("float3(2.0000000f, 6.0000000f, 12.000000f)"));
}

TEST_CASE("MaterialBuild::TranslationMultiply::A parameter product is read from the uniform buffer, not as a literal", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(*Material);
	Constant->R = 3.f;
	UMaterialExpressionScalarParameter* Parameter = AddExpression<UMaterialExpressionScalarParameter>(*Material);
	Parameter->ParameterName = TEXT("Scale");
	Parameter->DefaultValue = 0.25f;
	Material->GetEditorOnlyData()->Roughness.Connect(0, AddProduct(*Material, Constant, Parameter));

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	// The value is known only when the parameter is set, so the shader reads it from the uniform buffer
	const FString Roughness = Translation.GetPixelInput(TEXT("Roughness"));
	INFO(Roughness);
	CHECK(Roughness.StartsWith(TEXT("__Material_UB__.PreshaderBuffer[")));

	// The constant is folded into the preshader rather than written to the shader. The product lives in the preshader table,
	// which this test cannot see, so only the absence of the literals is checked.
	CHECK(!Roughness.Contains(TEXT("3.0000000f")));
	CHECK(!Roughness.Contains(TEXT("0.25000000f")));
}

TEST_CASE("MaterialBuild::TranslationMultiply::A vector parameter keeps its channels", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionVectorParameter* Tint = AddExpression<UMaterialExpressionVectorParameter>(*Material);
	Tint->ParameterName = TEXT("Tint");
	Tint->DefaultValue = FLinearColor(0.5f, 0.25f, 0.125f, 1.f);
	UMaterialExpressionConstant3Vector* Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Vector->Constant = FLinearColor(1.f, 2.f, 3.f);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, AddProduct(*Material, Vector, Tint));

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	const FString BaseColor = Translation.GetPixelInput(TEXT("BaseColor"));
	INFO(BaseColor);
	CHECK(BaseColor.StartsWith(TEXT("__Material_UB__.PreshaderBuffer[")));
	CHECK(BaseColor.EndsWith(TEXT(".xyz")));

	// The vector constant is part of what the preshader evaluates: the parameter alone reads a different slot
	const TStrongObjectPtr<UMaterial> Bare = NewMaterial();
	UMaterialExpressionVectorParameter* BareTint = AddExpression<UMaterialExpressionVectorParameter>(*Bare);
	BareTint->ParameterName = TEXT("Tint");
	BareTint->DefaultValue = FLinearColor(0.5f, 0.25f, 0.125f, 1.f);
	Bare->GetEditorOnlyData()->BaseColor.Connect(0, BareTint);
	const FTranslation BareTranslation = Translate(*Bare);
	REQUIRE(BareTranslation.bSucceeded);
	CHECK(BareTranslation.GetPixelInput(TEXT("BaseColor")) != BaseColor);
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
