// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionDistance.h"
#include "Materials/MaterialExpressionFmod.h"
#include "Materials/MaterialExpressionLength.h"
#include "UObject/StrongObjectPtr.h"

// Length is the Euclidean length of the vector, a scalar, and of a scalar its absolute value. A translator that returned
// the squared length, a single component or the sum of the components, or left the sign of a scalar, gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationLengthTest,
	"System.Engine.Materials.Translation.LengthFmod.Length",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationLengthTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionLength* Length = AddExpression<UMaterialExpressionLength>(*Material);
		Length->Input.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(3.0f, 0.0f, 4.0f)));
		TArray<double> Values;
		UTEST_TRUE(TEXT("The length of a vector evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Length, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, TEXT("length of (3,0,4)"), Values, { 5.0 });
	}
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionLength* Length = AddExpression<UMaterialExpressionLength>(*Material);
		Length->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, -2.0f));
		TArray<double> Values;
		UTEST_TRUE(TEXT("The length of a scalar evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Length, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, TEXT("length of -2"), Values, { 2.0 });
	}
	return true;
}

// Distance is the length of the difference of its two inputs, whichever comes first. A translator that took the
// difference without its length, the length of one input, or a signed difference, gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationDistanceTest,
	"System.Engine.Materials.Translation.LengthFmod.Distance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationDistanceTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	for (const bool bFarFirst : { false, true })
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionDistance* Distance = AddExpression<UMaterialExpressionDistance>(*Material);
		UMaterialExpression* Near = FTranslationTestHarness::AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f));
		UMaterialExpression* Far = FTranslationTestHarness::AddVector(*Material, FLinearColor(4.0f, 6.0f, 3.0f));
		Distance->A.Connect(0, bFarFirst ? Far : Near);
		Distance->B.Connect(0, bFarFirst ? Near : Far);

		TArray<double> Values;
		UTEST_TRUE(TEXT("The distance evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Distance, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, bFarFirst ? TEXT("distance from (4,6,3) to (1,2,3)") : TEXT("distance from (1,2,3) to (4,6,3)"), Values, { 5.0 });
	}
	return true;
}

// Fmod is the remainder of A over B with the sign of A, like the shader's fmod: 5.5 mod 2 is 1.5 and -5.5 mod 2 is -1.5.
// A translator that used the floor-based modulo (0.5 for -5.5), swapped the operands (2 for 2 mod 5.5), or returned the
// quotient gives other values.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationFmodTest,
	"System.Engine.Materials.Translation.LengthFmod.Fmod",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationFmodTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	struct FCase
	{
		const TCHAR* What;
		float A;
		float B;
		double Expected;
	};
	const FCase Cases[] = {
		{ TEXT("5.5 mod 2"), 5.5f, 2.0f, 1.5 },
		{ TEXT("-5.5 mod 2"), -5.5f, 2.0f, -1.5 },
		{ TEXT("2 mod 5.5"), 2.0f, 5.5f, 2.0 },
	};
	for (const FCase& Case : Cases)
	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionFmod* Fmod = AddExpression<UMaterialExpressionFmod>(*Material);
		Fmod->A.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.A));
		Fmod->B.Connect(0, FTranslationTestHarness::AddScalar(*Material, Case.B));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The fmod evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Fmod, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, Case.What, Values, { Case.Expected });
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
