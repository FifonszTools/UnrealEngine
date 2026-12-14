// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The arithmetic, vector and clamp expressions, which a cooker without Engine loads and translates.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "MaterialTranslationTestHelpers.h"
#include "Materials/MaterialExpressionAbs.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionClamp.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionDivide.h"
#include "Materials/MaterialExpressionDotProduct.h"
#include "Materials/MaterialExpressionFloor.h"
#include "Materials/MaterialExpressionFrac.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionOneMinus.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "Materials/MaterialExpressionSubtract.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests::Translation
{

namespace
{
	UMaterialExpressionConstant* AddConstant(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	UMaterialExpressionConstant3Vector* AddVector(UMaterial& Material, const FLinearColor& Value)
	{
		UMaterialExpressionConstant3Vector* Vector = AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Vector->Constant = Value;
		return Vector;
	}

	// Translates a material whose roughness is Expression, and returns what the roughness is assigned.
	FString TranslateRoughness(UMaterial& Material, UMaterialExpression* Expression)
	{
		Material.GetEditorOnlyData()->Roughness.Connect(0, Expression);
		const FTranslation Translation = Translate(Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		return Translation.GetPixelInput(TEXT("Roughness"));
	}

	template<typename ExpressionType>
	ExpressionType* AddUnary(UMaterial& Material, float Value)
	{
		ExpressionType* Expression = AddExpression<ExpressionType>(Material);
		Expression->Input.Connect(0, AddConstant(Material, Value));
		return Expression;
	}
}

// Saved materials and config name the classes by their /Script/Engine paths.
TEST_CASE("MaterialBuild::MathExpressions::The classes keep their Engine paths", "[MaterialBuild][MathExpressions]")
{
	CHECK(UMaterialExpressionAbs::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAbs"));
	CHECK(UMaterialExpressionAdd::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAdd"));
	CHECK(UMaterialExpressionAppendVector::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionAppendVector"));
	CHECK(UMaterialExpressionClamp::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionClamp"));
	CHECK(UMaterialExpressionComponentMask::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionComponentMask"));
	CHECK(UMaterialExpressionDivide::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDivide"));
	CHECK(UMaterialExpressionDotProduct::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionDotProduct"));
	CHECK(UMaterialExpressionFloor::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFloor"));
	CHECK(UMaterialExpressionFrac::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFrac"));
	CHECK(UMaterialExpressionLinearInterpolate::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionLinearInterpolate"));
	CHECK(UMaterialExpressionOneMinus::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionOneMinus"));
	CHECK(UMaterialExpressionPower::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionPower"));
	CHECK(UMaterialExpressionSaturate::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSaturate"));
	CHECK(UMaterialExpressionSubtract::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionSubtract"));
	CHECK(StaticEnum<EClampMode>()->GetPathName() == TEXT("/Script/Engine.EClampMode"));
}

TEST_CASE("MaterialBuild::MathExpressions::The editor captions", "[MaterialBuild][MathExpressions]")
{
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	auto Caption = [](const UMaterialExpression* Expression)
	{
		TArray<FString> Captions;
		Expression->GetCaption(Captions);
		return FString::Join(Captions, TEXT("|"));
	};
	CHECK(Caption(AddExpression<UMaterialExpressionAbs>(*Material)) == TEXT("Abs"));
	CHECK(Caption(AddExpression<UMaterialExpressionAdd>(*Material)) == TEXT("Add"));
	CHECK(Caption(AddExpression<UMaterialExpressionAppendVector>(*Material)) == TEXT("Append"));
	CHECK(Caption(AddExpression<UMaterialExpressionClamp>(*Material)) == TEXT("Clamp"));
	CHECK(Caption(AddExpression<UMaterialExpressionDivide>(*Material)) == TEXT("Divide"));
	CHECK(Caption(AddExpression<UMaterialExpressionDotProduct>(*Material)) == TEXT("Dot"));
	CHECK(Caption(AddExpression<UMaterialExpressionFloor>(*Material)) == TEXT("Floor"));
	CHECK(Caption(AddExpression<UMaterialExpressionFrac>(*Material)) == TEXT("Frac"));
	CHECK(Caption(AddExpression<UMaterialExpressionLinearInterpolate>(*Material)) == TEXT("Lerp"));
	CHECK(Caption(AddExpression<UMaterialExpressionOneMinus>(*Material)) == TEXT("1-x"));
	CHECK(Caption(AddExpression<UMaterialExpressionPower>(*Material)) == TEXT("Power"));
	CHECK(Caption(AddExpression<UMaterialExpressionSaturate>(*Material)) == TEXT("Saturate"));
	CHECK(Caption(AddExpression<UMaterialExpressionSubtract>(*Material)) == TEXT("Subtract"));

	UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
	Mask->R = true;
	Mask->G = false;
	Mask->B = true;
	Mask->A = false;
	CHECK(Caption(Mask) == TEXT("Mask ( R B )"));
	CHECK(UMaterialExpressionComponentMask::GetMaskText(false, true, false, true) == TEXT("( G A )"));
}

TEST_CASE("MaterialBuild::MathExpressions::Binary operators use their constants for inputs that are not connected", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionAdd* Add = AddExpression<UMaterialExpressionAdd>(*Material);
		Add->ConstA = 2.f;
		Add->ConstB = 3.f;
		CHECK(TranslateRoughness(*Material, Add) == TEXT("5.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSubtract* Subtract = AddExpression<UMaterialExpressionSubtract>(*Material);
		Subtract->ConstA = 5.f;
		Subtract->ConstB = 3.f;
		CHECK(TranslateRoughness(*Material, Subtract) == TEXT("2.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDivide* Divide = AddExpression<UMaterialExpressionDivide>(*Material);
		Divide->ConstA = 1.f;
		Divide->ConstB = 4.f;
		CHECK(TranslateRoughness(*Material, Divide) == TEXT("0.25000000f"));
	}
}

TEST_CASE("MaterialBuild::MathExpressions::Connected inputs replace the constants and keep their order", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionSubtract* Subtract = AddExpression<UMaterialExpressionSubtract>(*Material);
		Subtract->ConstA = 100.f;
		Subtract->ConstB = 100.f;
		Subtract->A.Connect(0, AddConstant(*Material, 1.f));
		Subtract->B.Connect(0, AddConstant(*Material, 0.25f));
		CHECK(TranslateRoughness(*Material, Subtract) == TEXT("0.75000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDivide* Divide = AddExpression<UMaterialExpressionDivide>(*Material);
		Divide->A.Connect(0, AddConstant(*Material, 3.f));
		Divide->B.Connect(0, AddConstant(*Material, 4.f));
		CHECK(TranslateRoughness(*Material, Divide) == TEXT("0.75000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionAdd* Add = AddExpression<UMaterialExpressionAdd>(*Material);
		Add->ConstB = 0.5f;
		Add->A.Connect(0, AddConstant(*Material, 0.125f));
		CHECK(TranslateRoughness(*Material, Add) == TEXT("0.62500000f"));
	}
}

TEST_CASE("MaterialBuild::MathExpressions::Unary operators", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	struct FCase
	{
		const TCHAR* Name;
		TFunction<UMaterialExpression*(UMaterial&)> Make;
		const TCHAR* Expected;
	};
	const FCase Cases[] = {
		{ TEXT("Abs"), [](UMaterial& M) { return AddUnary<UMaterialExpressionAbs>(M, -0.5f); }, TEXT("0.50000000f") },
		{ TEXT("Floor"), [](UMaterial& M) { return AddUnary<UMaterialExpressionFloor>(M, 1.75f); }, TEXT("1.0000000f") },
		{ TEXT("Frac"), [](UMaterial& M) { return AddUnary<UMaterialExpressionFrac>(M, 1.75f); }, TEXT("0.75000000f") },
		{ TEXT("OneMinus"), [](UMaterial& M) { return AddUnary<UMaterialExpressionOneMinus>(M, 0.25f); }, TEXT("0.75000000f") },
		{ TEXT("Saturate high"), [](UMaterial& M) { return AddUnary<UMaterialExpressionSaturate>(M, 1.5f); }, TEXT("1.0000000f") },
		{ TEXT("Saturate low"), [](UMaterial& M) { return AddUnary<UMaterialExpressionSaturate>(M, -1.5f); }, TEXT("0.0000000f") },
	};
	for (const FCase& Case : Cases)
	{
		INFO(Case.Name);
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		CHECK(TranslateRoughness(*Material, Case.Make(*Material)) == Case.Expected);
	}
}

TEST_CASE("MaterialBuild::MathExpressions::Unary operators fail without an input", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	const TFunction<UMaterialExpression*(UMaterial&)> Makers[] = {
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionAbs>(M); },
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionFloor>(M); },
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionFrac>(M); },
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionSaturate>(M); },
		[](UMaterial& M) -> UMaterialExpression*
		{
			// Select a channel, so that only the missing input can fail the mask.
			UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(M);
			Mask->R = true;
			return Mask;
		},
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionClamp>(M); },
		[](UMaterial& M) -> UMaterialExpression* { return AddExpression<UMaterialExpressionPower>(M); },
	};
	for (const TFunction<UMaterialExpression*(UMaterial&)>& Make : Makers)
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpression* Expression = Make(*Material);
		INFO(Expression->GetClass()->GetName());
		Material->GetEditorOnlyData()->Roughness.Connect(0, Expression);
		const FTranslation Translation = Translate(*Material);
		CHECK_FALSE(Translation.bSucceeded);
	}

	// 1-x reads an input that is not connected as zero.
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	CHECK(TranslateRoughness(*Material, AddExpression<UMaterialExpressionOneMinus>(*Material)) == TEXT("1.0000000f"));
}

TEST_CASE("MaterialBuild::MathExpressions::Power raises the base to the exponent", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPower* Power = AddExpression<UMaterialExpressionPower>(*Material);
		Power->Base.Connect(0, AddConstant(*Material, 2.f));
		Power->ConstExponent = 3.f;
		CHECK(TranslateRoughness(*Material, Power) == TEXT("8.0000000f"));
	}
	{
		// A connected exponent replaces the constant.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPower* Power = AddExpression<UMaterialExpressionPower>(*Material);
		Power->Base.Connect(0, AddConstant(*Material, 4.f));
		Power->Exponent.Connect(0, AddConstant(*Material, 0.5f));
		Power->ConstExponent = 3.f;
		CHECK(TranslateRoughness(*Material, Power) == TEXT("2.0000000f"));
	}
	{
		// A base at or below zero gives zero instead of an undefined pow.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionPower* Power = AddExpression<UMaterialExpressionPower>(*Material);
		Power->Base.Connect(0, AddConstant(*Material, -2.f));
		Power->ConstExponent = 2.f;
		CHECK(TranslateRoughness(*Material, Power) == TEXT("0.0000000f"));
	}
}

TEST_CASE("MaterialBuild::MathExpressions::Clamp follows its mode", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	struct FCase
	{
		EClampMode Mode;
		float Input;
		const TCHAR* Expected;
	};
	// The bounds are 0.25 and 0.5.
	const FCase Cases[] = {
		{ CMODE_Clamp, 0.75f, TEXT("0.50000000f") },
		{ CMODE_Clamp, 0.125f, TEXT("0.25000000f") },
		{ CMODE_ClampMin, 0.125f, TEXT("0.25000000f") },
		{ CMODE_ClampMin, 0.75f, TEXT("0.75000000f") },
		{ CMODE_ClampMax, 0.75f, TEXT("0.50000000f") },
		{ CMODE_ClampMax, 0.125f, TEXT("0.12500000f") },
	};
	for (const FCase& Case : Cases)
	{
		INFO("Mode " << int32(Case.Mode) << ", input " << Case.Input);
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionClamp* Clamp = AddUnary<UMaterialExpressionClamp>(*Material, Case.Input);
		Clamp->ClampMode = Case.Mode;
		Clamp->MinDefault = 0.25f;
		Clamp->MaxDefault = 0.5f;
		CHECK(TranslateRoughness(*Material, Clamp) == Case.Expected);
	}

	// Connected bounds replace the defaults.
	const TStrongObjectPtr<UMaterial> Material = NewMaterial();
	UMaterialExpressionClamp* Clamp = AddUnary<UMaterialExpressionClamp>(*Material, 0.9f);
	Clamp->Max.Connect(0, AddConstant(*Material, 0.375f));
	CHECK(TranslateRoughness(*Material, Clamp) == TEXT("0.37500000f"));
}

TEST_CASE("MaterialBuild::MathExpressions::Lerp blends its inputs by alpha", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLinearInterpolate* Lerp = AddExpression<UMaterialExpressionLinearInterpolate>(*Material);
		Lerp->ConstA = 0.f;
		Lerp->ConstB = 4.f;
		Lerp->ConstAlpha = 0.25f;
		CHECK(TranslateRoughness(*Material, Lerp) == TEXT("1.0000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionLinearInterpolate* Lerp = AddExpression<UMaterialExpressionLinearInterpolate>(*Material);
		Lerp->A.Connect(0, AddConstant(*Material, 1.f));
		Lerp->B.Connect(0, AddConstant(*Material, 3.f));
		Lerp->Alpha.Connect(0, AddConstant(*Material, 0.75f));
		CHECK(TranslateRoughness(*Material, Lerp) == TEXT("2.5000000f"));
	}
}

TEST_CASE("MaterialBuild::MathExpressions::Vector expressions", "[MaterialBuild][MathExpressions][Translation]")
{
	FDefaultTranslatorsGuard DefaultTranslators;

	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDotProduct* Dot = AddExpression<UMaterialExpressionDotProduct>(*Material);
		Dot->A.Connect(0, AddVector(*Material, FLinearColor(1.f, 2.f, 3.f)));
		Dot->B.Connect(0, AddVector(*Material, FLinearColor(2.f, 3.f, 4.f)));
		CHECK(TranslateRoughness(*Material, Dot) == TEXT("20.000000f"));
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
		Mask->Input.Connect(0, AddVector(*Material, FLinearColor(1.f, 2.f, 3.f)));
		Mask->R = false;
		Mask->G = true;
		Mask->B = false;
		Mask->A = false;
		CHECK(TranslateRoughness(*Material, Mask) == TEXT("2.0000000f"));
	}
	{
		// Appending a scalar to a scalar and then a scalar to that makes a vector of the three in order.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionAppendVector* First = AddExpression<UMaterialExpressionAppendVector>(*Material);
		First->A.Connect(0, AddConstant(*Material, 1.f));
		First->B.Connect(0, AddConstant(*Material, 2.f));
		UMaterialExpressionAppendVector* Second = AddExpression<UMaterialExpressionAppendVector>(*Material);
		Second->A.Connect(0, First);
		Second->B.Connect(0, AddConstant(*Material, 3.f));
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Second);

		const FTranslation Translation = Translate(*Material);
		INFO(Translation.AllErrors());
		REQUIRE(Translation.bSucceeded);
		CHECK(Translation.GetPixelInput(TEXT("BaseColor")) == TEXT("float3(1.0000000f, 2.0000000f, 3.0000000f)"));
	}
	{
		// A dot product needs both inputs.
		const TStrongObjectPtr<UMaterial> Material = NewMaterial();
		UMaterialExpressionDotProduct* Dot = AddExpression<UMaterialExpressionDotProduct>(*Material);
		Dot->A.Connect(0, AddVector(*Material, FLinearColor(1.f, 2.f, 3.f)));
		Material->GetEditorOnlyData()->Roughness.Connect(0, Dot);
		CHECK_FALSE(Translate(*Material).bSucceeded);
	}
}

} // namespace UE::MaterialBuild::Tests::Translation

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
