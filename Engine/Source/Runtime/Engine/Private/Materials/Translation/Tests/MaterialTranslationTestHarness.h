// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/Translation/MaterialTranslationTesting.h"

// Helpers of the engine's own translation tests, besides the public ones (see MaterialTranslationTesting.h).
namespace UE::MaterialTranslationTests
{
	// What the tests share to build materials, run them and check the result.
	class FTranslationTestHarness
	{
	public:
		// Adds a custom output expression to the material that calls BuildFunction when built, letting a test emit values no
		// material expression emits, such as tuples.
		static void AddTestOutput(UMaterial& Material, TFunction<void(FMaterialEmitter&)> BuildFunction);

		// Translates the material with a test output that reads output OutputIndex of Expression, and runs it, returning in
		// OutValues the scalars of the value, one per component. Texture coordinates and uniforms take their defaults.
		// Reports a test error and returns false when the translation or the run fails. Call it once per material: the test
		// output it adds stays in the material.
		static bool EvaluateExpression(FAutomationTestBase& Test, UMaterial& Material, UMaterialExpression& Expression, int32 OutputIndex, TArray<double>& OutValues);

		// Adds a scalar constant or a three component constant to the material.
		static UMaterialExpression* AddScalar(UMaterial& Material, float Value);
		static UMaterialExpression* AddVector(UMaterial& Material, const FLinearColor& Value);

		// Checks that Actual, the values EvaluateExpression returned, are Expected, reporting What and the first component
		// that differs on mismatch. Returns whether they are the same.
		static bool ExpectValues(FAutomationTestBase& Test, const TCHAR* What, const TArray<double>& Actual, TConstArrayView<double> Expected);

		// Checks that the template parameter Name the HLSL lowering generated is exactly Expected, reporting the actual value
		// on mismatch. Returns whether it is.
		static bool TestShaderParameter(FAutomationTestBase& Test, const FTranslation& Translation, const TCHAR* Name, const TCHAR* Expected);

		// Returns whether the table holds a numeric parameter of the given type and name.
		static bool HasNumericParameter(FMaterialUniformTable const& InTable, EMaterialParameterType InType, FName InName);
	};
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
