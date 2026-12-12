// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/MaterialExpressionEditorFunctionsTestTypes.h"

#include "MaterialShared.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
#include "Materials/MaterialExpressionConstant.h"

/**
 * Every material expression has the default editor functions, which show its ShowAsInputPin properties as pins, and an
 * expression class that overrides them gets its override from GetPartial<FMaterialExpressionEditorFunctions>().
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialExpressionEditorFunctionsTest, "System.Engine.Materials.ExpressionEditorFunctions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialExpressionEditorFunctionsTest::RunTest(const FString& Parameters)
{
	UMaterialExpressionConstant* Constant = NewObject<UMaterialExpressionConstant>(GetTransientPackage());
	Constant->R = 0.5f;
	FMaterialExpressionEditorFunctions& Functions = Constant->GetPartial<FMaterialExpressionEditorFunctions>();

	const TArray<FProperty*> PropertyInputs = Functions.GetPropertyInputs();
	if (!TestEqual(TEXT("The constant has one property input"), PropertyInputs.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("It is the value"), PropertyInputs[0]->GetFName(), GET_MEMBER_NAME_CHECKED(UMaterialExpressionConstant, R));
	const TArray<FProperty*> PinProperties = Functions.GetInputPinProperty(0);
	TestTrue(TEXT("Pin 0 is backed by the value"), PinProperties.Num() == 1 && PinProperties[0] == PropertyInputs[0]);
	TestEqual(TEXT("Pin 0 shows the value"), Functions.GetInputPinDefaultValue(0), FString(TEXT("0.5")));
	TestNull(TEXT("A float pin has no sub-category object"), Functions.GetInputPinSubCategoryObject(0));
	const int32 ExpectedHeight = FMath::Max(ME_CAPTION_HEIGHT + Constant->Outputs.Num() * ME_STD_TAB_HEIGHT, ME_CAPTION_HEIGHT + ME_STD_THUMBNAIL_SZ + ME_STD_BORDER * 2);
	TestEqual(TEXT("The default height fits the outputs and the thumbnail"), Functions.GetHeight(), ExpectedHeight);

	const UMaterialExpressionEditorFunctionsTestExpression* Overriding = GetDefault<UMaterialExpressionEditorFunctionsTestExpression>();
	TestEqual(TEXT("An overriding class gets its override"), Overriding->GetPartial<FMaterialExpressionEditorFunctions>().GetHeight(), FMaterialExpressionEditorFunctionsTestOverride::Height);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
