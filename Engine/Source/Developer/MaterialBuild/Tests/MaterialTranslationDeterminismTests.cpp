// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	// A graph with constants, a parameter and products, built with the expressions added in the given order.
	TStrongObjectPtr<UMaterial> BuildGraph(bool bReverseCreationOrder)
	{
		TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionConstant* Constant = nullptr;
		UMaterialExpressionConstant3Vector* Vector = nullptr;
		UMaterialExpressionScalarParameter* Parameter = nullptr;
		UMaterialExpressionMultiply* Product = nullptr;
		UMaterialExpressionMultiply* ParameterProduct = nullptr;
		auto AddAll = [&]()
		{
			if (bReverseCreationOrder)
			{
				ParameterProduct = AddExpression<UMaterialExpressionMultiply>(*Material);
				Product = AddExpression<UMaterialExpressionMultiply>(*Material);
				Parameter = AddExpression<UMaterialExpressionScalarParameter>(*Material);
				Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
				Constant = AddExpression<UMaterialExpressionConstant>(*Material);
			}
			else
			{
				Constant = AddExpression<UMaterialExpressionConstant>(*Material);
				Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
				Parameter = AddExpression<UMaterialExpressionScalarParameter>(*Material);
				Product = AddExpression<UMaterialExpressionMultiply>(*Material);
				ParameterProduct = AddExpression<UMaterialExpressionMultiply>(*Material);
			}
		};
		AddAll();

		Constant->R = 0.75f;
		Vector->Constant = FLinearColor(1.f, 2.f, 3.f);
		Parameter->ParameterName = TEXT("Scale");
		Parameter->DefaultValue = 0.25f;
		Product->A.Connect(0, Vector);
		Product->B.Connect(0, Constant);
		ParameterProduct->A.Connect(0, Constant);
		ParameterProduct->B.Connect(0, Parameter);

		Material->GetEditorOnlyData()->BaseColor.Connect(0, Product);
		Material->GetEditorOnlyData()->Roughness.Connect(0, ParameterProduct);
		Material->GetEditorOnlyData()->Metallic.Connect(0, Constant);
		return Material;
	}
}

TEST_CASE("MaterialBuild::TranslationDeterminism::Translating twice gives the same source", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = BuildGraph(false);
	const FTranslation First = Translate(*Material);
	const FTranslation Second = Translate(*Material);

	REQUIRE(First.bSucceeded);
	REQUIRE(Second.bSucceeded);
	REQUIRE(!First.MaterialSource.IsEmpty());
	CHECK(First.MaterialSource == Second.MaterialSource);
}

TEST_CASE("MaterialBuild::TranslationDeterminism::Two equal graphs give the same source", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> MaterialA = BuildGraph(false);
	const TStrongObjectPtr<UMaterial> MaterialB = BuildGraph(false);
	const FTranslation A = Translate(*MaterialA);
	const FTranslation B = Translate(*MaterialB);

	REQUIRE(A.bSucceeded);
	REQUIRE(B.bSucceeded);
	CHECK(A.MaterialSource == B.MaterialSource);
}

TEST_CASE("MaterialBuild::TranslationDeterminism::The order expressions were created in does not change the source", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Forward = BuildGraph(false);
	const TStrongObjectPtr<UMaterial> Reverse = BuildGraph(true);
	const FTranslation A = Translate(*Forward);
	const FTranslation B = Translate(*Reverse);

	REQUIRE(A.bSucceeded);
	REQUIRE(B.bSucceeded);
	CHECK(!A.GetPixelInput(TEXT("BaseColor")).IsEmpty());
	CHECK(!A.GetPixelInput(TEXT("Roughness")).IsEmpty());
	CHECK(A.GetPixelInput(TEXT("BaseColor")) == B.GetPixelInput(TEXT("BaseColor")));
	CHECK(A.GetPixelInput(TEXT("Roughness")) == B.GetPixelInput(TEXT("Roughness")));
	CHECK(A.GetPixelInput(TEXT("Metallic")) == B.GetPixelInput(TEXT("Metallic")));
}

TEST_CASE("MaterialBuild::TranslationDeterminism::An expression nothing reads does not change the source", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = BuildGraph(false);
	const FTranslation Before = Translate(*Material);

	AddExpression<UMaterialExpressionConstant>(*Material)->R = 0.1f;
	AddExpression<UMaterialExpressionScalarParameter>(*Material)->ParameterName = TEXT("Unused");
	const FTranslation After = Translate(*Material);

	REQUIRE(Before.bSucceeded);
	REQUIRE(After.bSucceeded);
	CHECK(Before.MaterialSource == After.MaterialSource);
}

TEST_CASE("MaterialBuild::TranslationDeterminism::A different constant changes the source", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(*Material);
	Material->GetEditorOnlyData()->Roughness.Connect(0, Constant);
	Constant->R = 0.25f;
	const FTranslation Low = Translate(*Material);
	Constant->R = 0.75f;
	const FTranslation High = Translate(*Material);

	REQUIRE(Low.bSucceeded);
	REQUIRE(High.bSucceeded);
	CHECK(Low.MaterialSource != High.MaterialSource);
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
