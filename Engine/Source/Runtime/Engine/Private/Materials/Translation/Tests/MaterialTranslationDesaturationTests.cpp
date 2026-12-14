// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionDesaturation.h"
#include "Misc/Optional.h"
#include "UObject/StrongObjectPtr.h"

// Desaturation lerps the color towards its luminance, the dot product of the color and the luminance factors, by Fraction.
// The factors are uneven here, so a translator that used the wrong channel weights, the average of the channels, or
// swapped the lerp ends (Fraction 0 giving the grey) gives other values. With no Fraction connected the output is the
// luminance alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationDesaturationTest,
	"System.Engine.Materials.Translation.Desaturation.Fraction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationDesaturationTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	// Luminance of (1,2,3) with factors (0.2,0.5,0.3) is 0.2 + 1 + 0.9 = 2.1.
	struct FCase
	{
		const TCHAR* What;
		TOptional<float> Fraction;
		TArray<double> Expected;
	};
	const FCase Cases[] = {
		{ TEXT("no fraction"), {}, { 2.1 } },
		{ TEXT("fraction 0"), 0.0f, { 1.0, 2.0, 3.0 } },
		// A constant Fraction of 1 folds the lerp to the luminance, a single component.
		{ TEXT("fraction 1"), 1.0f, { 2.1 } },
		{ TEXT("fraction 0.25"), 0.25f, { 1.275, 2.025, 2.775 } },
		{ TEXT("fraction 0.5"), 0.5f, { 1.55, 2.05, 2.55 } },
	};
	for (const FCase& Case : Cases)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionDesaturation* Desaturation = AddExpression<UMaterialExpressionDesaturation>(*Material);
		Desaturation->LuminanceFactors = FLinearColor(0.2f, 0.5f, 0.3f);
		Desaturation->Input.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f)));
		if (Case.Fraction.IsSet())
		{
			Desaturation->Fraction.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.Fraction.GetValue()));
		}

		TArray<double> Values;
		UTEST_TRUE(TEXT("The desaturation evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Desaturation, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, Case.What, Values, Case.Expected);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
