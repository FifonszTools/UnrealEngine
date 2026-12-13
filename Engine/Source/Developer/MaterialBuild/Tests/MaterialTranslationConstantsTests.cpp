// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

// What the pixel inputs of a material with nothing connected are, which every other translation test builds on.
TEST_CASE("MaterialBuild::TranslationConstants::An empty material translates to the default inputs", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	REQUIRE(!Translation.MaterialSource.IsEmpty());

	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("(float3)0.0000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.0000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Specular")) == TEXT("0.50000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.50000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Opacity")) == TEXT("1.0000000f"));
	CHECK(Translation.GetPixelInput(TEXT("OpacityMask")) == TEXT("1.0000000f"));
	CHECK(Translation.GetPixelInput(TEXT("AmbientOcclusion")) == TEXT("1.0000000f"));
	CHECK(Translation.GetPixelInput(TEXT("Tangent")) == TEXT("float3(1.0000000f, 0.0000000f, 0.0000000f)"));
}

TEST_CASE("MaterialBuild::TranslationConstants::A scalar constant is written as a literal", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(*Material);
	Constant->R = 0.75f;
	Material->GetEditorOnlyData()->Roughness.Connect(0, Constant);
	// A scalar given to a vector input fills every channel
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Constant);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.75000000f"));
	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("(float3)0.75000000f"));
	// An input nothing is connected to keeps its default
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("0.0000000f"));
}

TEST_CASE("MaterialBuild::TranslationConstants::A negative constant keeps its sign", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(*Material);
	Constant->R = -1.5f;
	Material->GetEditorOnlyData()->Metallic.Connect(0, Constant);

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("Metallic")) == TEXT("-1.5000000f"));
}

TEST_CASE("MaterialBuild::TranslationConstants::A vector constant is written as a vector literal", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Constant->Constant = FLinearColor(0.25f, 0.5f, 0.75f);
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Constant);
	// A vector given to a scalar input gives its first channel
	Material->GetEditorOnlyData()->Roughness.Connect(0, Constant);

	const FTranslation Translation = Translate(*Material);
	INFO(Translation.AllErrors());
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("float3(0.25000000f, 0.50000000f, 0.75000000f)"));
	CHECK(Translation.GetPixelInput(TEXT("Roughness")) == TEXT("0.25000000f"));
}

TEST_CASE("MaterialBuild::TranslationConstants::The red output of a vector constant is a single channel", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Constant->Constant = FLinearColor(0.25f, 0.5f, 0.75f);
	Material->GetEditorOnlyData()->BaseColor.Connect(1, Constant);

	const FTranslation Translation = Translate(*Material);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("(float3)0.25000000f"));
}

TEST_CASE("MaterialBuild::TranslationConstants::A constant that nothing reads does not change the result", "[MaterialBuild][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TStrongObjectPtr<UMaterial> Empty = NewMaterial();
	const FTranslation EmptyTranslation = Translate(*Empty);

	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	AddExpression<UMaterialExpressionConstant>(*Material)->R = 0.1f;
	AddExpression<UMaterialExpressionConstant3Vector>(*Material)->Constant = FLinearColor(1.f, 0.f, 0.f);
	const FTranslation Translation = Translate(*Material);

	REQUIRE(EmptyTranslation.bSucceeded);
	REQUIRE(Translation.bSucceeded);
	CHECK(Translation.MaterialSource == EmptyTranslation.MaterialSource);
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
