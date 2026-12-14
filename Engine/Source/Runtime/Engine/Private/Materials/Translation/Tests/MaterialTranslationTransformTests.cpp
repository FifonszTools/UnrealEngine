// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/Translation/Tests/MaterialTranslationTestHarness.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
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
		UMaterialExpressionConstant3Vector* Vector = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
		Vector->Constant = FLinearColor(0.25f, 0.5f, 0.75f);

		UMaterialExpressionTransform* Transform = AddExpression<UMaterialExpressionTransform>(*Material);
		Transform->TransformSourceType = TRANSFORMSOURCE_World;
		Transform->TransformType = TRANSFORM_World;
		Transform->Input.Connect(0, Vector);

		TArray<double> Values;
		UTEST_TRUE(TEXT("The world to world transform evaluates"), EvaluateExpression(*this, *Material, *Transform, 0, Values));
		UTEST_EQUAL(TEXT("A vector has three components"), Values.Num(), 3);
		UTEST_TRUE(TEXT("The vector is unchanged"), FMath::IsNearlyEqual(Values[0], 0.25, 1e-6) && FMath::IsNearlyEqual(Values[1], 0.5, 1e-6) && FMath::IsNearlyEqual(Values[2], 0.75, 1e-6));
	}

	{
		const TStrongObjectPtr<UMaterial> Material = NewTestMaterial();
		UMaterialExpressionConstant* Height = AddExpression<UMaterialExpressionConstant>(*Material);
		Height->R = 0.75f;

		UMaterialExpressionTransform* Transform = AddExpression<UMaterialExpressionTransform>(*Material);
		Transform->TransformSourceType = TRANSFORMSOURCE_Tangent;
		Transform->TransformType = TRANSFORM_Tangent;
		Transform->Input.Connect(0, Height);

		TArray<double> Values;
		UTEST_TRUE(TEXT("The tangent scalar transform evaluates"), EvaluateExpression(*this, *Material, *Transform, 0, Values));
		UTEST_EQUAL(TEXT("A scalar in tangent space becomes a vector"), Values.Num(), 3);
		UTEST_TRUE(TEXT("The scalar is the height of the vector"), FMath::IsNearlyEqual(Values[0], 0.0, 1e-6) && FMath::IsNearlyEqual(Values[1], 0.0, 1e-6) && FMath::IsNearlyEqual(Values[2], 0.75, 1e-6));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
