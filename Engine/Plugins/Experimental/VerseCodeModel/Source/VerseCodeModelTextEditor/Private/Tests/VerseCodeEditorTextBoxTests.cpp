// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "Input/Events.h"
#include "Internationalization/Text.h"
#include "Layout/Children.h"
#include "Layout/Geometry.h"
#include "Templates/SharedPointer.h"
#include "Views/SVerseCodeEditorTextBox.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"

namespace VerseCodeEditorTextBoxTestsPrivate
{

/** The text the box types into: the key handlers are bound on it, so a key sent to it goes the way a typed one does. */
static TSharedPtr<SWidget> FindInnerText(const TSharedRef<SWidget>& Widget)
{
	if (Widget->GetType() == TEXT("SMultiLineEditableText"))
	{
		return Widget;
	}

	FChildren* Children = Widget->GetAllChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		if (const TSharedPtr<SWidget> Found = FindInnerText(Children->GetChildAt(Index)))
		{
			return Found;
		}
	}

	return nullptr;
}

static void TypeTab(SWidget& InnerText, bool bIsShiftDown)
{
	const FModifierKeysState Modifiers(bIsShiftDown, false, false, false, false, false, false, false, false);
	InnerText.OnKeyChar(FGeometry(), FCharacterEvent(TEXT('\t'), Modifiers, 0, false));
}

} // namespace VerseCodeEditorTextBoxTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeEditorTextBoxTabTest, "System.VerseCodeModel.TextEditor.TextBox.TabAndShiftTab", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeEditorTextBoxTabTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeEditorTextBoxTestsPrivate;

	if (!TestTrue(TEXT("Slate is up"), FSlateApplication::IsInitialized()))
	{
		return false;
	}

	const TSharedRef<SVerseCodeEditorTextBox> TextBox = SNew(SVerseCodeEditorTextBox)
		.Text(FText::FromString(TEXT("subject := class:\n    Count:int = 1\n        Deep:int = 2\nFlat:int = 3")));
	const TSharedPtr<SWidget> InnerText = FindInnerText(TextBox);
	if (!TestTrue(TEXT("The box holds a multi-line text"), InnerText.IsValid()))
	{
		return false;
	}

	// The cursor in the middle of a line, nothing selected.
	TextBox->RevealLocation(2, 12);
	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("Shift+Tab takes one indent off the line the cursor is on"), TextBox->GetLineText(2), FString(TEXT("    Deep:int = 2")));
	TestEqual(TEXT("The cursor stays on its character"), TextBox->GetCursorLocation().GetOffset(), 8);

	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("A second Shift+Tab takes the last indent off"), TextBox->GetLineText(2), FString(TEXT("Deep:int = 2")));

	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("Shift+Tab on a line without indent leaves it alone"), TextBox->GetLineText(2), FString(TEXT("Deep:int = 2")));

	TextBox->RevealLocation(3, 0);
	TypeTab(*InnerText, /*bIsShiftDown*/ false);
	TestEqual(TEXT("Tab at the start of a line indents it"), TextBox->GetLineText(3), FString(TEXT("    Flat:int = 3")));

	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("Shift+Tab takes back what Tab put in"), TextBox->GetLineText(3), FString(TEXT("Flat:int = 3")));

	// Tab in the middle of a line puts spaces in at the cursor, up to the next tab stop; Shift+Tab takes them out again.
	TextBox->RevealLocation(1, 13);
	TypeTab(*InnerText, /*bIsShiftDown*/ false);
	TestEqual(TEXT("Tab in the middle of a line pads to the next tab stop"), TextBox->GetLineText(1), FString(TEXT("    Count:int    = 1")));
	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("Shift+Tab right after takes the padding out"), TextBox->GetLineText(1), FString(TEXT("    Count:int = 1")));
	TestEqual(TEXT("And puts the cursor back"), TextBox->GetCursorLocation().GetOffset(), 13);

	// Not after spaces, in the middle of a line: the line is outdented.
	TextBox->RevealLocation(1, 9);
	TypeTab(*InnerText, /*bIsShiftDown*/ true);
	TestEqual(TEXT("Shift+Tab in the middle of a word outdents the line"), TextBox->GetLineText(1), FString(TEXT("Count:int = 1")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
