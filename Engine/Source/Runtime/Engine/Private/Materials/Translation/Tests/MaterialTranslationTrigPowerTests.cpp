// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionCosine.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionSine.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialTranslationTrigPowerTests
{
	// A point of a wave: the input, the period and the value.
	struct FWavePoint
	{
		float Input;
		float Period;
		double Expected;
	};
}

// Sine of the input in units of the period: a quarter of a period is the peak, half of it the zero crossing, and a period
// of 0 leaves the input in radians. A translator that multiplied by the period instead of 2 pi over it, dropped the period
// or swapped sine and cosine would give other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationSineTest,
	"System.Engine.Materials.Translation.TrigPower.Sine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationSineTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;
	using namespace UE::MaterialTranslationTrigPowerTests;

	const FWavePoint Points[] = {
		{ 0.25f, 1.0f, 1.0 },
		{ 0.125f, 1.0f, 0.70710678118654752 },
		{ 0.5f, 1.0f, 0.0 },
		{ 1.0f, 4.0f, 1.0 },
		{ 1.5707963267948966f, 0.0f, 1.0 },
	};
	for (const FWavePoint& Point : Points)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionSine* Sine = AddExpression<UMaterialExpressionSine>(*Material);
		Sine->Period = Point.Period;
		Sine->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Point.Input));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The sine evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Sine, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("sine of %g with period %g"), Point.Input, Point.Period), Values, { Point.Expected });
	}
	return true;
}

// Cosine uses the period like sine does and starts at its peak: cosine of 0 is 1, of half a period -1, of a quarter 0. A
// translator giving sine for cosine returns 0 at the start.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationCosineTest,
	"System.Engine.Materials.Translation.TrigPower.Cosine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationCosineTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;
	using namespace UE::MaterialTranslationTrigPowerTests;

	const FWavePoint Points[] = {
		{ 0.0f, 1.0f, 1.0 },
		{ 0.5f, 1.0f, -1.0 },
		{ 0.25f, 1.0f, 0.0 },
		{ 2.0f, 4.0f, -1.0 },
		{ 3.1415926535897932f, 0.0f, -1.0 },
	};
	for (const FWavePoint& Point : Points)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionCosine* Cosine = AddExpression<UMaterialExpressionCosine>(*Material);
		Cosine->Period = Point.Period;
		Cosine->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, Point.Input));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The cosine evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Cosine, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, *FString::Printf(TEXT("cosine of %g with period %g"), Point.Input, Point.Period), Values, { Point.Expected });
	}
	return true;
}

// Power with a fraction and a negative exponent, with the exponent as an input and as the expression's own constant, and
// the base clamped at zero: a base of 0 or less gives 0, so (-2)^2 is 0, not 4. A translator that
// dropped the constant exponent, truncated the exponent to an integer or let a negative base through gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationPowerFractionTest,
	"System.Engine.Materials.Translation.TrigPower.PowerFraction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationPowerFractionTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	struct FCase
	{
		const TCHAR* What;
		float Base;
		float Exponent;
		bool bExponentConnected;
		double Expected;
	};
	const FCase Cases[] = {
		{ TEXT("4 to the power of 0.5"), 4.0f, 0.5f, true, 2.0 },
		{ TEXT("2 to the power of -1"), 2.0f, -1.0f, true, 0.5 },
		{ TEXT("9 to the constant power of 0.5"), 9.0f, 0.5f, false, 3.0 },
		{ TEXT("-2 to the power of 2"), -2.0f, 2.0f, true, 0.0 },
		{ TEXT("0 to the power of 3"), 0.0f, 3.0f, true, 0.0 },
	};
	for (const FCase& Case : Cases)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionPower* Power = AddExpression<UMaterialExpressionPower>(*Material);
		Power->Base.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Base));
		if (Case.bExponentConnected)
		{
			Power->Exponent.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Exponent));
		}
		else
		{
			Power->ConstExponent = Case.Exponent;
		}

		TArray<double> Values;
		UTEST_TRUE(TEXT("The power evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Power, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, Case.What, Values, { Case.Expected });
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
