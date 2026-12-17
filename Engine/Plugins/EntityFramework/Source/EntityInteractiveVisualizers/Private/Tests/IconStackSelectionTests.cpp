// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentVisualizers/ComponentIconStacks.h"
#include "Elements/Framework/EngineElementsLibrary.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Engine/Texture2D.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Misc/AutomationTest.h"

namespace UE::InteractiveVisualizers::Entity
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FIconStackSelectionModifiersTest, "Entity.InteractiveVisualizers.IconStack.Selection.Modifiers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIconStackSelectionModifiersTest::RunTest(const FString& Parameters)
{
	UTypedElementSelectionSet* SelectionSet = NewObject<UTypedElementSelectionSet>();
	const FTypedElementHandle First = UEngineElementsLibrary::AcquireEditorObjectElementHandle(NewObject<UTexture2D>());
	const FTypedElementHandle Second = UEngineElementsLibrary::AcquireEditorObjectElementHandle(NewObject<UTexture2D>());
	const TSet<FKey> Buttons{ EKeys::LeftMouseButton };
	const auto Click = [SelectionSet, &Buttons](const FTypedElementHandle& Target, bool bShift, bool bControl)
	{
		const FModifierKeysState Keys(bShift, false, bControl, false, false, false, false, false, false);
		const FPointerEvent Event(0, FVector2f::ZeroVector, FVector2f::ZeroVector, Buttons, EKeys::LeftMouseButton, 0.0f, Keys);
		return IconStacks::SelectElementDirectly(*SelectionSet, Target, Event, FText::FromString(TEXT("Test stack selection")));
	};
	TestTrue(TEXT("First click selects"), Click(First, false, false) && SelectionSet->IsElementSelected(First, {}));
	TestTrue(TEXT("Shift adds"), Click(Second, true, false) && SelectionSet->IsElementSelected(Second, {}) && SelectionSet->IsElementSelected(First, {}));
	TestTrue(TEXT("Ctrl removes only the clicked element"), Click(First, false, true) && !SelectionSet->IsElementSelected(First, {}) && SelectionSet->IsElementSelected(Second, {}));
	TestTrue(TEXT("Ctrl adds it back"), Click(First, false, true) && SelectionSet->IsElementSelected(First, {}));
	SelectionSet->ClearSelection({});
	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
