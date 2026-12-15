// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "Framework/Text/TextHitPoint.h"
#include "Framework/Text/TextLayout.h"
#include "SlateWidgetTestHelpers.h"
#include "Widgets/Text/SMultiLineEditableText.h"

// Tests for the widgets of Widgets/Text: each one drives a text widget into an edge case that used to crash or misbehave,
// and checks that it now behaves sensibly.

namespace UE::Slate::Test::TextWidgets
{
	FString NormalizeLineEndings(const FText& InText)
	{
		return InText.ToString().Replace(TEXT("\r\n"), TEXT("\n"));
	}
}

/**
 * SelectText did not validate its locations; out-of-range locations later indexed the line models out of bounds.
 * A location on a line that does not exist is ignored (and clears the selection), an offset out of its line is clamped to the line.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateTextMultiLineEditableTextSelectOutOfRangeTest, "Slate.Text.MultiLineEditableText.SelectTextOutOfRange", UE::Slate::Test::WidgetHelpers::WidgetTestFlags)
bool FSlateTextMultiLineEditableTextSelectOutOfRangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::TextWidgets;
	TSharedRef<SMultiLineEditableText> EditableText = SNew(SMultiLineEditableText).Text(FText::FromString(TEXT("AB\nCD")));
	// The text layout is (re)built during the prepass, so prepass before selecting.
	EditableText->SlatePrepass(1.0f);

	EditableText->SelectText(FTextLocation(10, 0), FTextLocation(12, 3));
	EditableText->DeleteSelectedText();
	TestEqual(TEXT("Text unchanged after a selection on lines that do not exist"), NormalizeLineEndings(EditableText->GetPlainText()), FString(TEXT("AB\nCD")));

	EditableText->SelectText(FTextLocation(0, 0), FTextLocation(0, 1));
	EditableText->SelectText(FTextLocation(5, 0), FTextLocation(5, 1));
	EditableText->DeleteSelectedText();
	TestEqual(TEXT("A selection on a line that does not exist clears the previous selection"), NormalizeLineEndings(EditableText->GetPlainText()), FString(TEXT("AB\nCD")));

	EditableText->SelectText(FTextLocation(1, 1), FTextLocation(1, 99));
	EditableText->DeleteSelectedText();
	TestEqual(TEXT("An offset past the end of the line is clamped to the end of the line"), NormalizeLineEndings(EditableText->GetPlainText()), FString(TEXT("AB\nC")));

	EditableText->SelectText(FTextLocation(0, 0), FTextLocation(0, 1));
	EditableText->DeleteSelectedText();
	TestEqual(TEXT("A valid selection still works"), NormalizeLineEndings(EditableText->GetPlainText()), FString(TEXT("B\nC")));
	return true;
}

/**
 * GetTextRectForLine and GetTextLocationAt both operate in local widget space and must round-trip cleanly at non-unit layout scales.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateTextMultiLineEditableTextLocationAndRectTest, "Slate.Text.MultiLineEditableText.LocationAndRectAtScale", UE::Slate::Test::WidgetHelpers::WidgetTestFlags)
bool FSlateTextMultiLineEditableTextLocationAndRectTest::RunTest(const FString& Parameters)
{
	TSharedRef<SMultiLineEditableText> EditableText = SNew(SMultiLineEditableText).Text(FText::FromString(TEXT("First Line\nSecond Line")));
	// Prepass at a non-unit scale so the layout's internal scale differs from local widget space.
	EditableText->SlatePrepass(2.0f);

	TestFalse(TEXT("Negative line index returns unset rect"), EditableText->GetTextRectForLine(-1).IsSet());
	TestFalse(TEXT("Out-of-range line index returns unset rect"), EditableText->GetTextRectForLine(2).IsSet());

	const TOptional<FSlateRect> Line0Rect = EditableText->GetTextRectForLine(0);
	const TOptional<FSlateRect> Line1Rect = EditableText->GetTextRectForLine(1);
	if (!TestTrue(TEXT("Line 0 rect is set"), Line0Rect.IsSet()) || !TestTrue(TEXT("Line 1 rect is set"), Line1Rect.IsSet()))
	{
		return false;
	}

	TestTrue(TEXT("Line 1 is positioned below line 0"), Line1Rect->Top > Line0Rect->Top);

	ETextHitPoint HitPoint = ETextHitPoint::LeftGutter;
	const FTextLocation Line1CenterLocation = EditableText->GetTextLocationAt(FVector2f(Line1Rect->GetCenter()), &HitPoint);
	TestEqual(TEXT("Center of line 1 rect maps back to line 1 at scale 2.0"), Line1CenterLocation.GetLineIndex(), 1);
	TestEqual(TEXT("Center of line 1 rect reports WithinText"), HitPoint, ETextHitPoint::WithinText);

	const FVector2f RightGutterPos(Line1Rect->Right + 100.0f, Line1Rect->GetCenter().Y);
	const FTextLocation RightGutterLocation = EditableText->GetTextLocationAt(RightGutterPos, &HitPoint);
	TestEqual(TEXT("Point to the right of line 1 maps to line 1"), RightGutterLocation.GetLineIndex(), 1);
	TestEqual(TEXT("Point to the right of line 1 reports RightGutter"), HitPoint, ETextHitPoint::RightGutter);

	// Soft-wrapped lines should expand the returned rect across all of the line's views.
	TSharedRef<SMultiLineEditableText> WrappedText = SNew(SMultiLineEditableText)
		.WrapTextAt(80.0f)
		.Text(FText::FromString(TEXT("This is a long first line that should wrap onto multiple visual lines\nShort")));
	WrappedText->SlatePrepass(2.0f);

	const TOptional<FSlateRect> WrappedLine0Rect = WrappedText->GetTextRectForLine(0);
	const TOptional<FSlateRect> WrappedLine1Rect = WrappedText->GetTextRectForLine(1);
	if (!TestTrue(TEXT("Wrapped line 0 rect is set"), WrappedLine0Rect.IsSet()) || !TestTrue(TEXT("Wrapped line 1 rect is set"), WrappedLine1Rect.IsSet()))
	{
		return false;
	}

	TestTrue(TEXT("Wrapped line 0 is taller than single-line line 1"), WrappedLine0Rect->GetSize().Y > WrappedLine1Rect->GetSize().Y);
	TestTrue(TEXT("Line 1 starts at or below the bottom of wrapped line 0"), WrappedLine1Rect->Top >= WrappedLine0Rect->Bottom - UE_KINDA_SMALL_NUMBER);

	const FVector2f WrappedLine0LowerHalf(WrappedLine0Rect->GetCenter().X, FMath::Lerp(WrappedLine0Rect->Top, WrappedLine0Rect->Bottom, 0.75f));
	const FTextLocation WrappedLowerLocation = WrappedText->GetTextLocationAt(WrappedLine0LowerHalf);
	TestEqual(TEXT("Point in lower half of wrapped line 0 still maps to line 0"), WrappedLowerLocation.GetLineIndex(), 0);

	return true;
}

#endif // WITH_AUTOMATION_WORKER
