// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionDotProduct.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionPower.h"
#include "UObject/StrongObjectPtr.h"

// Power(Base, Exponent) is Base raised to Exponent. A translator swapping the operands gives 3^2 = 9, not 2^3 = 8.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationPowerTest,
	"System.Engine.Materials.Translation.VectorMath.Power",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationPowerTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionPower* Power = AddExpression<UMaterialExpressionPower>(*Material);
	Power->Base.Connect(0, FTranslationTestHarness::AddScalar(*Material, 2.0f));
	Power->Exponent.Connect(0, FTranslationTestHarness::AddScalar(*Material, 3.0f));

	TArray<double> Values;
	UTEST_TRUE(TEXT("The power evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Power, 0, Values));
	FTranslationTestHarness::ExpectValues(*this, TEXT("2 to the power of 3"), Values, { 8.0 });
	return true;
}

// The dot product is the sum of the component products, a scalar. A translator multiplying component-wise returns three
// values, and one reading the same input twice returns another sum.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationDotProductTest,
	"System.Engine.Materials.Translation.VectorMath.DotProduct",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationDotProductTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionDotProduct* Dot = AddExpression<UMaterialExpressionDotProduct>(*Material);
	Dot->A.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(1.0f, 2.0f, 3.0f)));
	Dot->B.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(4.0f, 5.0f, 6.0f)));

	TArray<double> Values;
	UTEST_TRUE(TEXT("The dot product evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Dot, 0, Values));
	FTranslationTestHarness::ExpectValues(*this, TEXT("(1,2,3) . (4,5,6)"), Values, { 32.0 });
	return true;
}

// Normalize scales a vector to length one, keeping its direction. A translator that does not divide by the length returns
// the input, one dividing by the squared length returns other components.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationNormalizeTest,
	"System.Engine.Materials.Translation.VectorMath.Normalize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationNormalizeTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
	UMaterialExpressionNormalize* Normalize = AddExpression<UMaterialExpressionNormalize>(*Material);
	Normalize->VectorInput.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(3.0f, 0.0f, 4.0f)));

	TArray<double> Values;
	UTEST_TRUE(TEXT("The normalize evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Normalize, 0, Values));
	FTranslationTestHarness::ExpectValues(*this, TEXT("normalized (3,0,4)"), Values, { 0.6, 0.0, 0.8 });
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
