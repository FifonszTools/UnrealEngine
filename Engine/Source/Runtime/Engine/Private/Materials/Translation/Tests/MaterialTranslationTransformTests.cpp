// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionTransform.h"
#include "UObject/StrongObjectPtr.h"

// Only the transforms the interpreter can run are covered: transforms between different bases read dynamic data such as
// the tangent basis. A transform between a basis and itself returns its input, and a scalar input in tangent space is the height of a vector,
// (0, 0, x). A translator that transformed a basis into itself, or let the scalar reach the transform as is, would change them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialTranslationTransformSameBasisTest,
	"System.Engine.Materials.Translation.Transform.SameBasis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialTranslationTransformSameBasisTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialTranslationTests;

	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionTransform* Transform = AddExpression<UMaterialExpressionTransform>(*Material);
		Transform->TransformSourceType = TRANSFORMSOURCE_World;
		Transform->TransformType = TRANSFORM_World;
		Transform->Input.Connect(0, FTranslationTestHarness::AddVector(*Material, FLinearColor(0.25f, 0.5f, 0.75f)));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The world to world transform evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Transform, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, TEXT("The vector is unchanged"), Values, { 0.25, 0.5, 0.75 });
	}

	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionTransform* Transform = AddExpression<UMaterialExpressionTransform>(*Material);
		Transform->TransformSourceType = TRANSFORMSOURCE_Tangent;
		Transform->TransformType = TRANSFORM_Tangent;
		Transform->Input.Connect(0, FTranslationTestHarness::AddScalar(*Material, 0.75f));

		TArray<double> Values;
		UTEST_TRUE(TEXT("The tangent scalar transform evaluates"), FTranslationTestHarness::EvaluateExpression(*this, *Material, *Transform, 0, Values));
		FTranslationTestHarness::ExpectValues(*this, TEXT("The scalar is the height of the vector"), Values, { 0.0, 0.0, 0.75 });
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
