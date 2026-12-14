// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialTranslationArithmeticTests
{
	static UMaterialExpressionConstant* AddScalar(UMaterial& Material, float Value)
	{
		UMaterialExpressionConstant* Constant = UE::MaterialTranslationTests::AddExpression<UMaterialExpressionConstant>(Material);
		Constant->R = Value;
		return Constant;
	}

	static UMaterialExpressionConstant3Vector* AddVector(UMaterial& Material, const FLinearColor& Value)
	{
		UMaterialExpressionConstant3Vector* Constant = UE::MaterialTranslationTests::AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Constant->Constant = Value;
		return Constant;
	}

	static bool ExpectValues(FAutomationTestBase& Test, const TCHAR* What, const TArray<double>& Actual, TConstArrayView<double> Expected)
	{
		if (Actual.Num() != Expected.Num())
		{
			Test.AddError(FString::Printf(TEXT("%s: expected %d components, got %d."), What, Expected.Num(), Actual.Num()));
			return false;
		}
		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			if (!FMath::IsNearlyEqual(Actual[Index], Expected[Index], 1e-6))
			{
				Test.AddError(FString::Printf(TEXT("%s: component %d is %f, expected %f."), What, Index, Actual[Index], Expected[Index]));
				return false;
			}
		}
		return true;
	}
}

// A scalar added to a vector is added to every component. A translator adding it to one component only, or taking a
// different operator, changes the sum.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationAddBroadcastTest,
	"System.Engine.Materials.Translation.Arithmetic.AddScalarToVector",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationAddBroadcastTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;
	using namespace UE::MaterialTranslationArithmeticTests;

	// The scalar goes on either side: broadcasting must not depend on the pin.
	for (const bool bScalarFirst : { false, true })
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionAdd* Add = AddExpression<UMaterialExpressionAdd>(*Material);
		UMaterialExpression* Vector = AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f));
		UMaterialExpression* Scalar = AddScalar(*Material, 0.5f);
		(bScalarFirst ? Add->A : Add->B).Connect(0, Scalar);
		(bScalarFirst ? Add->B : Add->A).Connect(0, Vector);

		TArray<double> Values;
		UTEST_TRUE(TEXT("The sum evaluates"), EvaluateExpression(*this, *Material, *Add, 0, Values));
		ExpectValues(*this, bScalarFirst ? TEXT("scalar + vector") : TEXT("vector + scalar"), Values, { 1.5, 2.5, 3.5 });
	}
	return true;
}

// Lerp(A, B, Alpha) is A at 0, B at 1 and between them elsewhere, per component, with a scalar alpha for a vector. A
// translator swapping A and B, or ignoring Alpha, gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLerpTest,
	"System.Engine.Materials.Translation.Arithmetic.Lerp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLerpTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;
	using namespace UE::MaterialTranslationArithmeticTests;

	struct FCase
	{
		float Alpha;
		TStaticArray<double, 3> Expected;
	};
	const FCase Cases[] = {
		{ 0.0f, { 1.0, 2.0, 3.0 } },
		{ 1.0f, { 5.0, 6.0, 8.0 } },
		{ 0.25f, { 2.0, 3.0, 4.25 } },
	};
	for (const FCase& Case : Cases)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionLinearInterpolate* Lerp = AddExpression<UMaterialExpressionLinearInterpolate>(*Material);
		Lerp->A.Connect(0, AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f)));
		Lerp->B.Connect(0, AddVector(*Material, FLinearColor(5.0f, 6.0f, 8.0f)));
		Lerp->Alpha.Connect(0, AddScalar(*Material, Case.Alpha));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The lerp evaluates"), EvaluateExpression(*this, *Material, *Lerp, 0, Values));
		ExpectValues(*this, *FString::Printf(TEXT("alpha %g"), Case.Alpha), Values, MakeArrayView(Case.Expected.GetData(), 3));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
