// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionAbs.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionClamp.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionFloor.h"
#include "Materials/MaterialExpressionFrac.h"
#include "Materials/MaterialExpressionMax.h"
#include "Materials/MaterialExpressionMin.h"
#include "Materials/MaterialExpressionOneMinus.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "UObject/StrongObjectPtr.h"

// The channels a mask keeps are the ones it names, in order. A translator mapping a flag to another channel, or keeping
// every channel, returns other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationComponentMaskTest,
	"System.Engine.Materials.Translation.ValueMath.ComponentMask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationComponentMaskTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	struct FCase
	{
		const TCHAR* What;
		bool bR, bG, bB;
		TArray<double> Expected;
	};
	const FCase Cases[] = {
		{ TEXT("red"), true, false, false, { 1.0 } },
		{ TEXT("green"), false, true, false, { 2.0 } },
		{ TEXT("blue"), false, false, true, { 3.0 } },
		{ TEXT("red and blue"), true, false, true, { 1.0, 3.0 } },
	};
	for (const FCase& Case : Cases)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionComponentMask* Mask = AddExpression<UMaterialExpressionComponentMask>(*Material);
		Mask->R = Case.bR;
		Mask->G = Case.bG;
		Mask->B = Case.bB;
		Mask->A = false;
		Mask->Input.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f)));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The mask evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Mask, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, Case.What, Values, Case.Expected);
	}
	return true;
}

// Append puts A's components before B's. A translator appending in the other order returns the components rotated.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationAppendVectorTest,
	"System.Engine.Materials.Translation.ValueMath.AppendVector",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationAppendVectorTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	for (const bool bVectorFirst : { true, false })
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionAppendVector* Append = AddExpression<UMaterialExpressionAppendVector>(*Material);
		UMaterialExpression* Vector = FTranslationTestHarness::AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f));
		UMaterialExpression* Scalar = FTranslationTestHarness::AddScalar(*Material, 4.0f);
		Append->A.Connect(0, bVectorFirst ? Vector : Scalar);
		Append->B.Connect(0, bVectorFirst ? Scalar : Vector);

		TArray<double> Values;
		UTEST_TRUE(TEXT("The append evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Append, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, bVectorFirst ? TEXT("vector then scalar") : TEXT("scalar then vector"), Values,
			bVectorFirst ? TArray<double>{ 1.0, 2.0, 3.0, 4.0 } : TArray<double>{ 4.0, 1.0, 2.0, 3.0 });
	}
	return true;
}

// OneMinus is 1 - x per component. A translator returning x - 1, or x unchanged, gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationOneMinusTest,
	"System.Engine.Materials.Translation.ValueMath.OneMinus",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationOneMinusTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionOneMinus* OneMinus = AddExpression<UMaterialExpressionOneMinus>(*Material);
	OneMinus->Input.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(0.25f, 1.0f, 0.0f)));

	TArray<double> Values;
	UTEST_TRUE(TEXT("The one minus evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *OneMinus, 0, Values));
	FTranslationTestHarness::ExpectValues(*this, TEXT("one minus (0.25, 1, 0)"), Values, { 0.75, 0.0, 1.0 });
	return true;
}

// Clamp holds a value inside its Min and Max inputs, and Saturate inside 0 and 1. A translator swapping Min and Max,
// or clamping to other bounds, changes the value outside the range or inside it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationClampTest,
	"System.Engine.Materials.Translation.ValueMath.Clamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationClampTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	struct FCase
	{
		float Input;
		double ExpectedClamp;
		double ExpectedSaturate;
	};
	// Clamp to [0.5, 2].
	const FCase Cases[] = {
		{ 5.0f, 2.0, 1.0 },
		{ -1.0f, 0.5, 0.0 },
		{ 1.0f, 1.0, 1.0 },
		{ 0.75f, 0.75, 0.75 },
	};
	for (const FCase& Case : Cases)
	{
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionClamp* Clamp = AddExpression<UMaterialExpressionClamp>(*Material);
			Clamp->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Input));
			Clamp->Min.Connect(0, FTranslationTestHarness::AddScalar(*Material, 0.5f));
			Clamp->Max.Connect(0, FTranslationTestHarness::AddScalar(*Material, 2.0f));

			TArray<double> Values;
			UTEST_TRUE(TEXT("The clamp evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Clamp, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("clamp %g to [0.5, 2]"), Case.Input), Values, { Case.ExpectedClamp });
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionSaturate* Saturate = AddExpression<UMaterialExpressionSaturate>(*Material);
			Saturate->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Input));

			TArray<double> Values;
			UTEST_TRUE(TEXT("The saturate evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Saturate, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("saturate %g"), Case.Input), Values, { Case.ExpectedSaturate });
		}
	}
	return true;
}

// Floor, Frac and Abs each map a value their own way: 2.75 floors to 2, its fraction is 0.75, and the absolute value of
// -2.75 is 2.75. A translator mapping Floor to Ceil or Round, Frac to another function, or dropping Abs, changes them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationRoundingTest,
	"System.Engine.Materials.Translation.ValueMath.FloorFracAbs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationRoundingTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	// A negative input tells Floor from truncation (-2.75 floors to -3), and Frac, which is x - floor(x), from a signed remainder.
	struct FCase
	{
		float Input;
		double ExpectedFloor;
		double ExpectedFrac;
	};
	const FCase Cases[] = {
		{ 2.75f, 2.0, 0.75 },
		{ -2.75f, -3.0, 0.25 },
	};
	for (const FCase& Case : Cases)
	{
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionFloor* Floor = AddExpression<UMaterialExpressionFloor>(*Material);
			Floor->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Input));
			TArray<double> Values;
			UTEST_TRUE(TEXT("The floor evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Floor, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("floor %g"), Case.Input), Values, { Case.ExpectedFloor });
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionFrac* Frac = AddExpression<UMaterialExpressionFrac>(*Material);
			Frac->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Input));
			TArray<double> Values;
			UTEST_TRUE(TEXT("The frac evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Frac, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("frac %g"), Case.Input), Values, { Case.ExpectedFrac });
		}
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionAbs* Abs = AddExpression<UMaterialExpressionAbs>(*Material);
		Abs->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, -2.75f));
		TArray<double> Values;
		UTEST_TRUE(TEXT("The abs evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Abs, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, TEXT("abs -2.75"), Values, { 2.75 });
	}
	return true;
}

// Min and Max return the smaller and the larger of their inputs. A translator using one for the other swaps the results.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationMinMaxTest,
	"System.Engine.Materials.Translation.ValueMath.MinMax",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationMinMaxTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	// Each pair goes in both orders, so a translator returning one operand always gives the wrong value in one of them.
	for (const bool bSmallFirst : { true, false })
	{
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionMin* Min = AddExpression<UMaterialExpressionMin>(*Material);
			Min->A.Connect(0, FTranslationTestHarness::AddScalar(*Material, bSmallFirst ? 1.0f : 2.0f));
			Min->B.Connect(0, FTranslationTestHarness::AddScalar(*Material, bSmallFirst ? 2.0f : 1.0f));
			TArray<double> Values;
			UTEST_TRUE(TEXT("The min evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Min, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, bSmallFirst ? TEXT("min of 1 and 2") : TEXT("min of 2 and 1"), Values, { 1.0 });
		}
		{
			const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
			UMaterialExpressionMax* Max = AddExpression<UMaterialExpressionMax>(*Material);
			Max->A.Connect(0, FTranslationTestHarness::AddScalar(*Material, bSmallFirst ? 1.0f : 2.0f));
			Max->B.Connect(0, FTranslationTestHarness::AddScalar(*Material, bSmallFirst ? 2.0f : 1.0f));
			TArray<double> Values;
			UTEST_TRUE(TEXT("The max evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Max, 0, Values));
			FTranslationTestHarness::ExpectValues(*this, bSmallFirst ? TEXT("max of 1 and 2") : TEXT("max of 2 and 1"), Values, { 2.0 });
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
