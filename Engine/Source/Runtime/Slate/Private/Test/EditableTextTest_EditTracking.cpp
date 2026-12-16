// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "SlateGlobals.h"

#if WITH_AUTOMATION_WORKER && WITH_FANCY_TEXT

#include "Framework/Text/TextLayout.h"
#include "Input/Events.h"
#include "SlateWidgetTestHelpers.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/SlateEditableTextTypes.h"

namespace UE::Slate::Test::EditTracking
{
	FString ExtractSelectionText(const SMultiLineEditableText& Widget, const FTextSelection& Selection)
	{
		const FTextLocation Begin = Selection.GetBeginning();
		const FTextLocation End = Selection.GetEnd();
		const int32 LineCount = Widget.GetTextLineCount();
		if (!Begin.IsValid() || !End.IsValid() || Begin.GetLineIndex() >= LineCount || End.GetLineIndex() >= LineCount)
		{
			return TEXT("<INVALID_SELECTION>");
		}

		FString Result;
		for (int32 LineIdx = Begin.GetLineIndex(); LineIdx <= End.GetLineIndex(); ++LineIdx)
		{
			FString LineText;
			Widget.GetTextLine(LineIdx, LineText);

			const int32 StartCol = (LineIdx == Begin.GetLineIndex()) ? Begin.GetOffset() : 0;
			const int32 EndCol = (LineIdx == End.GetLineIndex()) ? End.GetOffset() : LineText.Len();
			if (StartCol < 0 || EndCol > LineText.Len() || StartCol > EndCol)
			{
				return TEXT("<OUT_OF_BOUNDS_SELECTION>");
			}

			if (LineIdx > Begin.GetLineIndex())
			{
				Result.AppendChar(TEXT('\n'));
			}
			Result.Append(LineText.Mid(StartCol, EndCol - StartCol));
		}
		return Result;
	}

	void SendChar(const TSharedRef<SMultiLineEditableText>& Widget, TCHAR Ch)
	{
		const FGeometry Geometry;
		const FCharacterEvent Event(Ch, FModifierKeysState(), /*UserIndex=*/0, /*bIsRepeat=*/false);
		static_cast<SWidget&>(*Widget).OnKeyChar(Geometry, Event);
	}

	void SendKey(const TSharedRef<SMultiLineEditableText>& Widget, FKey Key, bool bCtrl = false)
	{
		const FGeometry Geometry;
		const FModifierKeysState Modifiers(
			/*bInIsLeftShiftDown=*/false, /*bInIsRightShiftDown=*/false,
			/*bInIsLeftControlDown=*/bCtrl, /*bInIsRightControlDown=*/false,
			/*bInIsLeftAltDown=*/false, /*bInIsRightAltDown=*/false,
			/*bInIsLeftCommandDown=*/false, /*bInIsRightCommandDown=*/false,
			/*bInAreCapsLocked=*/false);
		const FKeyEvent Event(Key, Modifiers, /*UserIndex=*/0, /*bIsRepeat=*/false, /*InCharacterCode=*/0, /*InKeyCode=*/0);
		static_cast<SWidget&>(*Widget).OnKeyDown(Geometry, Event);
	}
}

BEGIN_DEFINE_SPEC(FSlateEditableTextEditTrackingSpec, "Slate.Core.Text.EditableText.EditTracking", UE::Slate::Test::WidgetHelpers::WidgetTestFlags)
END_DEFINE_SPEC(FSlateEditableTextEditTrackingSpec)

void FSlateEditableTextEditTrackingSpec::Define()
{
	using namespace UE::Slate::Test::EditTracking;

	Describe("FTextEditChange::Relocate", [this]()
	{
		It("Relocates single points across inserts, deletes, splits, joins, and full replacement", [this]()
		{
			// Single-line insert of 3 chars at (1, 5)
			const FTextEditChange Insert(FTextLocation(1, 5), FTextLocation(1, 5), FTextLocation(1, 8));
			{
				FTextLocation Before(1, 2);
				TestTrue(TEXT("Point before insert survives"), Insert.Relocate(Before));
				TestEqual(TEXT("Point before insert unchanged"), Before, FTextLocation(1, 2));

				FTextLocation AtStartRight(1, 5);
				TestTrue(TEXT("Point at insert start (right bias) survives"), Insert.Relocate(AtStartRight, true));
				TestEqual(TEXT("Point at insert start (right bias) shifts to NewEnd"), AtStartRight, FTextLocation(1, 8));

				FTextLocation AtStartLeft(1, 5);
				TestTrue(TEXT("Point at insert start (left bias) survives"), Insert.Relocate(AtStartLeft, false));
				TestEqual(TEXT("Point at insert start (left bias) stays at Start"), AtStartLeft, FTextLocation(1, 5));

				FTextLocation AfterSameLine(1, 9);
				TestTrue(TEXT("Point after insert on same line survives"), Insert.Relocate(AfterSameLine));
				TestEqual(TEXT("Point after insert on same line shifts"), AfterSameLine, FTextLocation(1, 12));

				FTextLocation AfterLaterLine(3, 4);
				TestTrue(TEXT("Point on later line survives"), Insert.Relocate(AfterLaterLine));
				TestEqual(TEXT("Point on later line unchanged"), AfterLaterLine, FTextLocation(3, 4));
			}

			// Point strictly inside deleted span
			const FTextEditChange Delete(FTextLocation(1, 2), FTextLocation(1, 7), FTextLocation(1, 2));
			{
				FTextLocation Inside(1, 4);
				TestFalse(TEXT("Point strictly inside deleted span returns false"), Delete.Relocate(Inside));
				TestEqual(TEXT("Point strictly inside deleted span clamps to Start"), Inside, FTextLocation(1, 2));
			}

			// Line split at (2, 4) -> (3, 0)
			const FTextEditChange Split(FTextLocation(2, 4), FTextLocation(2, 4), FTextLocation(3, 0));
			{
				FTextLocation SameLineAfter(2, 9);
				TestTrue(TEXT("Point after split survives"), Split.Relocate(SameLineAfter));
				TestEqual(TEXT("Point after split moves to next line"), SameLineAfter, FTextLocation(3, 5));

				FTextLocation LaterLine(4, 2);
				TestTrue(TEXT("Point on later line survives"), Split.Relocate(LaterLine));
				TestEqual(TEXT("Point on later line increments line index"), LaterLine, FTextLocation(5, 2));
			}

			// Inverse of split (line join) brings both points back
			const FTextEditChange Join = Split.MakeInverse();
			{
				FTextLocation Joined(3, 5);
				TestTrue(TEXT("Point after join survives"), Join.Relocate(Joined));
				TestEqual(TEXT("Point after join returns to original location"), Joined, FTextLocation(2, 9));

				FTextLocation LaterLine(5, 2);
				TestTrue(TEXT("Point on later line after join survives"), Join.Relocate(LaterLine));
				TestEqual(TEXT("Point on later line after join returns to original line"), LaterLine, FTextLocation(4, 2));
			}

			// Full replacement invalidates
			{
				FTextLocation AnyLoc(0, 1);
				TestFalse(TEXT("Full replacement returns false"), FTextEditChange::MakeFullReplacement().Relocate(AnyLoc));
			}
		});

		It("Handles all range overlap cases accurately", [this]()
		{
			// 1. Edit strictly after range (and pure insert right at End) -> Unchanged, while still normalizing reversed endpoints
			{
				FTextSelection ReversedRange(FTextLocation(0, 6), FTextLocation(0, 2));
				const FTextEditChange InsertAtEnd(FTextLocation(0, 6), FTextLocation(0, 6), FTextLocation(0, 9));
				TestEqual(TEXT("Insert right at End is Unchanged"), InsertAtEnd.Relocate(ReversedRange), ETextEditRelocateResult::Unchanged);
				TestEqual(TEXT("Reversed range LocationA normalized"), ReversedRange.LocationA, FTextLocation(0, 2));
				TestEqual(TEXT("Reversed range LocationB normalized"), ReversedRange.LocationB, FTextLocation(0, 6));
			}

			// 1b. Point range on a subsequent line across a single-line edit -> Unchanged (coordinates did not move)
			{
				FTextSelection PointOnNextLine(FTextLocation(1, 4), FTextLocation(1, 4));
				const FTextEditChange SameLineInsert(FTextLocation(0, 1), FTextLocation(0, 1), FTextLocation(0, 5));
				TestEqual(TEXT("Point on later line across single-line insert is Unchanged"), SameLineInsert.Relocate(PointOnNextLine), ETextEditRelocateResult::Unchanged);
				TestEqual(TEXT("Point on later line LocationA unchanged"), PointOnNextLine.LocationA, FTextLocation(1, 4));
				TestEqual(TEXT("Point on later line LocationB unchanged"), PointOnNextLine.LocationB, FTextLocation(1, 4));
			}

			// 2. Edit strictly before range (and pure insert right at Begin) -> Moved
			{
				FTextSelection Range(FTextLocation(0, 2), FTextLocation(0, 6));
				const FTextEditChange InsertAtBegin(FTextLocation(0, 2), FTextLocation(0, 2), FTextLocation(0, 5));
				TestEqual(TEXT("Insert right at Begin is Moved"), InsertAtBegin.Relocate(Range), ETextEditRelocateResult::Moved);
				TestEqual(TEXT("Range Begin shifted"), Range.GetBeginning(), FTextLocation(0, 5));
				TestEqual(TEXT("Range End shifted"), Range.GetEnd(), FTextLocation(0, 9));
			}

			// 3. Edit completely covers range -> Removed
			{
				FTextSelection Range(FTextLocation(0, 2), FTextLocation(0, 6));
				const FTextEditChange Cover(FTextLocation(0, 1), FTextLocation(0, 8), FTextLocation(0, 1));
				TestEqual(TEXT("Covering deletion is Removed"), Cover.Relocate(Range), ETextEditRelocateResult::Removed);
			}

			// 4. Edit strictly inside range -> Modified (grows/shrinks)
			{
				FTextSelection Range(FTextLocation(0, 2), FTextLocation(0, 6));
				const FTextEditChange InsertInside(FTextLocation(0, 4), FTextLocation(0, 4), FTextLocation(0, 7));
				TestEqual(TEXT("Insert inside range is Modified"), InsertInside.Relocate(Range), ETextEditRelocateResult::Modified);
				TestEqual(TEXT("Range Begin unchanged"), Range.GetBeginning(), FTextLocation(0, 2));
				TestEqual(TEXT("Range End extended"), Range.GetEnd(), FTextLocation(0, 9));
			}

			// 5. Left-edge overlap -> Modified (surviving tail)
			{
				FTextSelection Range(FTextLocation(0, 4), FTextLocation(0, 8));
				const FTextEditChange LeftOverlap(FTextLocation(0, 2), FTextLocation(0, 6), FTextLocation(0, 2));
				TestEqual(TEXT("Left overlap is Modified"), LeftOverlap.Relocate(Range), ETextEditRelocateResult::Modified);
				TestEqual(TEXT("Surviving tail Begin"), Range.GetBeginning(), FTextLocation(0, 2));
				TestEqual(TEXT("Surviving tail End"), Range.GetEnd(), FTextLocation(0, 4));
			}

			// 6. Right-edge overlap -> Modified (surviving head)
			{
				FTextSelection Range(FTextLocation(0, 2), FTextLocation(0, 6));
				const FTextEditChange RightOverlap(FTextLocation(0, 4), FTextLocation(0, 8), FTextLocation(0, 4));
				TestEqual(TEXT("Right overlap is Modified"), RightOverlap.Relocate(Range), ETextEditRelocateResult::Modified);
				TestEqual(TEXT("Surviving head Begin"), Range.GetBeginning(), FTextLocation(0, 2));
				TestEqual(TEXT("Surviving head End"), Range.GetEnd(), FTextLocation(0, 4));
			}

			// 7. Full replacement -> Removed
			{
				FTextSelection Range(FTextLocation(0, 2), FTextLocation(0, 6));
				TestEqual(TEXT("Full replacement is Removed"), FTextEditChange::MakeFullReplacement().Relocate(Range), ETextEditRelocateResult::Removed);
			}

			// 8. Batch relocation short-circuits on Removed
			{
				FTextSelection Range(FTextLocation(0, 5), FTextLocation(0, 9));
				const TArray<FTextEditChange> Batch = {
					FTextEditChange(FTextLocation(0, 0), FTextLocation(0, 0), FTextLocation(0, 3)), // shifts to (0,8)..(0,12)
					FTextEditChange(FTextLocation(0, 7), FTextLocation(0, 15), FTextLocation(0, 7)), // covers (0,8)..(0,12) -> Removed
					FTextEditChange(FTextLocation(0, 0), FTextLocation(0, 0), FTextLocation(0, 1)), // should not undo Removed
				};
				TestEqual(TEXT("Batch with covering delete returns Removed"), FTextEditChange::Relocate(Range, Batch), ETextEditRelocateResult::Removed);
				TestEqual(TEXT("Short-circuited Removed range Begin stays at deletion Start"), Range.LocationA, FTextLocation(0, 7));
				TestEqual(TEXT("Short-circuited Removed range End stays at deletion Start"), Range.LocationB, FTextLocation(0, 7));
			}
		});
	});

	Describe("SMultiLineEditableText", [this]()
	{
		It("Emits exact edits for typing, backspace, delete, enter, selection replacement, and SetText", [this]()
		{
			TArray<FTextEditChange> Recorded;
			TSharedRef<SMultiLineEditableText> Widget = SNew(SMultiLineEditableText)
				.Text(FText::FromString(TEXT("Hello\nWorld")))
				.OnTextEdited_Lambda([&Recorded](TArrayView<const FTextEditChange> Changes)
				{
					Recorded.Append(Changes.GetData(), Changes.Num());
				});
			Widget->SlatePrepass(1.0f);

			TestEqual(TEXT("No edit emitted during Construct"), Recorded.Num(), 0);

			// Type '!' at (0, 5)
			Widget->GoTo(FTextLocation(0, 5));
			SendChar(Widget, TEXT('!'));
			if (TestEqual(TEXT("Single edit for TypeChar"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("TypeChar edit"), Recorded[0], FTextEditChange(FTextLocation(0, 5), FTextLocation(0, 5), FTextLocation(0, 6)));
			}
			Recorded.Reset();

			// Press Enter at (0, 6) -> splits line 0 to (1, 0)
			SendKey(Widget, EKeys::Enter);
			if (TestEqual(TEXT("Single edit for Enter"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Enter edit"), Recorded[0], FTextEditChange(FTextLocation(0, 6), FTextLocation(0, 6), FTextLocation(1, 0)));
			}
			Recorded.Reset();

			// Backspace at (1, 0) -> joins line 1 back onto line 0 at (0, 6)
			SendChar(Widget, TEXT('\b'));
			if (TestEqual(TEXT("Single edit for Backspace line join"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Backspace join edit"), Recorded[0], FTextEditChange(FTextLocation(0, 6), FTextLocation(1, 0), FTextLocation(0, 6)));
			}
			Recorded.Reset();

			// Backspace at (0, 6) -> deletes '!' at (0, 5)..(0, 6)
			SendChar(Widget, TEXT('\b'));
			if (TestEqual(TEXT("Single edit for Backspace char"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Backspace char edit"), Recorded[0], FTextEditChange(FTextLocation(0, 5), FTextLocation(0, 6), FTextLocation(0, 5)));
			}
			Recorded.Reset();

			// Delete at EOL (0, 5) -> joins line 1 ("World") onto line 0 ("Hello")
			SendKey(Widget, EKeys::Delete);
			if (TestEqual(TEXT("Single edit for Delete EOL join"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Delete EOL join edit"), Recorded[0], FTextEditChange(FTextLocation(0, 5), FTextLocation(1, 0), FTextLocation(0, 5)));
			}
			Recorded.Reset();

			// Select "loWo" (0, 3)..(0, 7) and InsertTextAtCursor("X\nY") -> coalesced into ONE replacement edit!
			Widget->SelectText(FTextLocation(0, 3), FTextLocation(0, 7));
			Widget->InsertTextAtCursor(FString(TEXT("X\nY")));
			if (TestEqual(TEXT("Replace selection with multi-line text coalesces to 1 edit"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Coalesced replacement edit"), Recorded[0], FTextEditChange(FTextLocation(0, 3), FTextLocation(0, 7), FTextLocation(1, 1)));
			}
			Recorded.Reset();

			// SetText emits bIsFullReplacement
			Widget->SetText(FText::FromString(TEXT("Replaced")));
			if (TestEqual(TEXT("SetText emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("SetText edit is flagged bIsFullReplacement"), Recorded[0].bIsFullReplacement);
			}
		});

		It("Tracks Undo and Redo via exact inverse/forward edits and preserves marker invariants", [this]()
		{
			TArray<FTextEditChange> EditLog;
			TSharedRef<SMultiLineEditableText> Widget = SNew(SMultiLineEditableText)
				.Text(FText::FromString(TEXT("alpha beta\ngamma delta\nepsilon zeta")))
				.OnTextEdited_Lambda([&EditLog](TArrayView<const FTextEditChange> Changes)
				{
					EditLog.Append(Changes.GetData(), Changes.Num());
				});
			Widget->SlatePrepass(1.0f);

			// Anchor diagnostic ranges on three tokens at snapshot time.
			FTextSelection BetaRange(FTextLocation(0, 6), FTextLocation(0, 10));   // "beta"
			FTextSelection DeltaRange(FTextLocation(1, 6), FTextLocation(1, 11));  // "delta"
			FTextSelection ZetaRange(FTextLocation(2, 8), FTextLocation(2, 12));   // "zeta"

			auto ReplayNewEdits = [this, &EditLog, &BetaRange, &DeltaRange, &ZetaRange](int32& InOutAppliedCount, int32 ExpectedNewEditCount)
			{
				const int32 NewEditCount = EditLog.Num() - InOutAppliedCount;
				TestEqual(TEXT("Expected number of emitted edit changes"), NewEditCount, ExpectedNewEditCount);
				const TArrayView<const FTextEditChange> NewEdits(EditLog.GetData() + InOutAppliedCount, NewEditCount);
				for (const FTextEditChange& Change : NewEdits)
				{
					TestFalse(TEXT("Interactive/Undo/Redo edit must not be a full replacement"), Change.bIsFullReplacement);
				}
				FTextEditChange::Relocate(BetaRange, NewEdits);
				FTextEditChange::Relocate(DeltaRange, NewEdits);
				FTextEditChange::Relocate(ZetaRange, NewEdits);
				InOutAppliedCount = EditLog.Num();
			};

			int32 AppliedCount = 0;

			// Edit 1: Insert "prefix_" at (0, 0)
			Widget->GoTo(FTextLocation(0, 0));
			Widget->InsertTextAtCursor(FString(TEXT("prefix_")));
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("beta after insert on line 0"), ExtractSelectionText(*Widget, BetaRange), FString(TEXT("beta")));
			TestEqual(TEXT("delta after insert on line 0"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));
			TestEqual(TEXT("zeta after insert on line 0"), ExtractSelectionText(*Widget, ZetaRange), FString(TEXT("zeta")));

			// Edit 2: Insert two newlines before "gamma" at (1, 0)
			Widget->GoTo(FTextLocation(1, 0));
			Widget->InsertTextAtCursor(FString(TEXT("lineA\nlineB\n")));
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("beta after multi-line insert"), ExtractSelectionText(*Widget, BetaRange), FString(TEXT("beta")));
			TestEqual(TEXT("delta after multi-line insert"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));
			TestEqual(TEXT("zeta after multi-line insert"), ExtractSelectionText(*Widget, ZetaRange), FString(TEXT("zeta")));

			// Edit 3: Replace "gamma" with "G" on its current line (line 3, cols 0..5)
			Widget->SelectText(FTextLocation(3, 0), FTextLocation(3, 5));
			Widget->InsertTextAtCursor(FString(TEXT("G")));
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("delta after same-line replacement before it"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));
			TestEqual(TEXT("zeta after same-line replacement"), ExtractSelectionText(*Widget, ZetaRange), FString(TEXT("zeta")));

			// Undo all three edits one by one (Ctrl+Z)
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("delta after Undo 1"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));

			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("delta after Undo 2"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));
			TestEqual(TEXT("zeta after Undo 2"), ExtractSelectionText(*Widget, ZetaRange), FString(TEXT("zeta")));

			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			ReplayNewEdits(AppliedCount, 1);
			TestEqual(TEXT("beta Begin returned to original location after Undo 3"), BetaRange.GetBeginning(), FTextLocation(0, 6));
			TestEqual(TEXT("beta End returned to original location after Undo 3"), BetaRange.GetEnd(), FTextLocation(0, 10));
			TestEqual(TEXT("delta Begin returned to original location after Undo 3"), DeltaRange.GetBeginning(), FTextLocation(1, 6));
			TestEqual(TEXT("delta End returned to original location after Undo 3"), DeltaRange.GetEnd(), FTextLocation(1, 11));
			TestEqual(TEXT("zeta Begin returned to original location after Undo 3"), ZetaRange.GetBeginning(), FTextLocation(2, 8));
			TestEqual(TEXT("zeta End returned to original location after Undo 3"), ZetaRange.GetEnd(), FTextLocation(2, 12));

			// Redo two edits (Ctrl+Y)
			SendKey(Widget, EKeys::Y, /*bCtrl=*/true);
			SendKey(Widget, EKeys::Y, /*bCtrl=*/true);
			ReplayNewEdits(AppliedCount, 2);
			TestEqual(TEXT("beta Begin shifted after Redo x2"), BetaRange.GetBeginning(), FTextLocation(0, 13));
			TestEqual(TEXT("beta End shifted after Redo x2"), BetaRange.GetEnd(), FTextLocation(0, 17));
			TestEqual(TEXT("delta Begin shifted after Redo x2"), DeltaRange.GetBeginning(), FTextLocation(3, 6));
			TestEqual(TEXT("delta End shifted after Redo x2"), DeltaRange.GetEnd(), FTextLocation(3, 11));
			TestEqual(TEXT("zeta Begin shifted after Redo x2"), ZetaRange.GetBeginning(), FTextLocation(4, 8));
			TestEqual(TEXT("zeta End shifted after Redo x2"), ZetaRange.GetEnd(), FTextLocation(4, 12));
			TestEqual(TEXT("beta after Redo x2"), ExtractSelectionText(*Widget, BetaRange), FString(TEXT("beta")));
			TestEqual(TEXT("delta after Redo x2"), ExtractSelectionText(*Widget, DeltaRange), FString(TEXT("delta")));
			TestEqual(TEXT("zeta after Redo x2"), ExtractSelectionText(*Widget, ZetaRange), FString(TEXT("zeta")));

			if (TestEqual(TEXT("Total emitted edit count across 3 edits, 3 undos, and 2 redos"), EditLog.Num(), 8))
			{
				TestEqual(TEXT("Undo 1 emits exact inverse of Edit 3"), EditLog[3], EditLog[2].MakeInverse());
				TestEqual(TEXT("Undo 2 emits exact inverse of Edit 2"), EditLog[4], EditLog[1].MakeInverse());
				TestEqual(TEXT("Undo 3 emits exact inverse of Edit 1"), EditLog[5], EditLog[0].MakeInverse());
				TestEqual(TEXT("Redo 1 replays exact Edit 1"), EditLog[6], EditLog[0]);
				TestEqual(TEXT("Redo 2 replays exact Edit 2"), EditLog[7], EditLog[1]);
			}
		});

		It("Emits full replacement when Undo or Redo crosses an untracked SetText change", [this]()
		{
			TArray<FTextEditChange> Recorded;
			TSharedRef<SMultiLineEditableText> Widget = SNew(SMultiLineEditableText)
				.Text(FText::FromString(TEXT("Hello")))
				.OnTextEdited_Lambda([&Recorded](TArrayView<const FTextEditChange> Changes)
				{
					Recorded.Append(Changes.GetData(), Changes.Num());
				});
			Widget->SlatePrepass(1.0f);

			// Edit 1: "Hello" -> "Hello!"
			Widget->GoTo(FTextLocation(0, 5));
			SendChar(Widget, TEXT('!'));
			Recorded.Reset();

			// Edit 2: "Hello!" -> "Hello!?"
			SendChar(Widget, TEXT('?'));
			Recorded.Reset();

			// External replacement bypasses UndoStates: "Hello!?" -> "Replaced"
			Widget->SetText(FText::FromString(TEXT("Replaced")));
			if (TestEqual(TEXT("SetText emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("SetText emits full replacement"), Recorded[0].bIsFullReplacement);
			}
			Recorded.Reset();

			// Undo 1 ("Replaced" -> "Hello!") crosses the untracked SetText boundary -> full replacement
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			TestEqual(TEXT("Document after Undo across SetText"), Widget->GetPlainText().ToString(), FString(TEXT("Hello!")));
			if (TestEqual(TEXT("Undo across SetText emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("Undo across SetText emits full replacement"), Recorded[0].bIsFullReplacement);
			}
			Recorded.Reset();

			// Undo 2 ("Hello!" -> "Hello") is an intact earlier undo transition -> exact inverse delta
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			TestEqual(TEXT("Document after intact second Undo"), Widget->GetPlainText().ToString(), FString(TEXT("Hello")));
			if (TestEqual(TEXT("Intact second Undo emits 1 edit"), Recorded.Num(), 1))
			{
				TestFalse(TEXT("Intact second Undo is incremental"), Recorded[0].bIsFullReplacement);
				TestEqual(TEXT("Intact second Undo inverse edit"), Recorded[0], FTextEditChange(FTextLocation(0, 5), FTextLocation(0, 6), FTextLocation(0, 5)));
			}
			Recorded.Reset();

			// Redo 1 ("Hello" -> "Hello!") replays intact forward delta
			SendKey(Widget, EKeys::Y, /*bCtrl=*/true);
			TestEqual(TEXT("Document after intact first Redo"), Widget->GetPlainText().ToString(), FString(TEXT("Hello!")));
			if (TestEqual(TEXT("Intact first Redo emits 1 edit"), Recorded.Num(), 1))
			{
				TestFalse(TEXT("Intact first Redo is incremental"), Recorded[0].bIsFullReplacement);
				TestEqual(TEXT("Intact first Redo forward edit"), Recorded[0], FTextEditChange(FTextLocation(0, 5), FTextLocation(0, 5), FTextLocation(0, 6)));
			}
			Recorded.Reset();

			// Redo 2 ("Hello!" -> "Replaced") crosses the untracked SetText boundary -> full replacement
			SendKey(Widget, EKeys::Y, /*bCtrl=*/true);
			TestEqual(TEXT("Document after Redo across SetText"), Widget->GetPlainText().ToString(), FString(TEXT("Replaced")));
			if (TestEqual(TEXT("Redo across SetText emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("Redo across SetText emits full replacement"), Recorded[0].bIsFullReplacement);
			}
			Recorded.Reset();

			// Also verify SetText called while rolled back (CurrentUndoLevel != INDEX_NONE):
			// Roll back once to "Hello!" (CurrentUndoLevel == 1), call SetText, then Undo to "Hello".
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			Recorded.Reset();

			Widget->SetText(FText::FromString(TEXT("MidUndoSetText")));
			Recorded.Reset();

			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			TestEqual(TEXT("Document after Undo following mid-undo SetText"), Widget->GetPlainText().ToString(), FString(TEXT("Hello")));
			if (TestEqual(TEXT("Undo following mid-undo SetText emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("Undo following mid-undo SetText emits full replacement"), Recorded[0].bIsFullReplacement);
			}
		});

		It("Records full removed line-break span when multi-line selection ends at EOL of a non-final line", [this]()
		{
			TArray<FTextEditChange> Recorded;
			TSharedRef<SMultiLineEditableText> Widget = SNew(SMultiLineEditableText)
				.Text(FText::FromString(TEXT("ab\ncd\nef")))
				.OnTextEdited_Lambda([&Recorded](TArrayView<const FTextEditChange> Changes)
				{
					Recorded.Append(Changes.GetData(), Changes.Num());
				});
			Widget->SlatePrepass(1.0f);

			FTextSelection TrailingMarker(FTextLocation(2, 0), FTextLocation(2, 2)); // "ef"

			// Select (0, 1)..(1, 2): EndLine ("cd") is fully selected and is not the last line,
			// so DeleteSelectedText removes "cd" and joins line 0 ("a") with line 2 ("ef") -> "aef".
			Widget->SelectText(FTextLocation(0, 1), FTextLocation(1, 2));
			SendKey(Widget, EKeys::Delete);

			TestEqual(TEXT("Document after deleting selection ending at non-final EOL"), Widget->GetPlainText().ToString(), FString(TEXT("aef")));
			if (TestEqual(TEXT("Delete selection emits 1 edit"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Recorded OldEnd includes consumed line break to (2, 0)"), Recorded[0], FTextEditChange(FTextLocation(0, 1), FTextLocation(2, 0), FTextLocation(0, 1)));
				FTextEditChange::Relocate(TrailingMarker, Recorded);
				TestEqual(TEXT("Relocated marker Begin"), TrailingMarker.GetBeginning(), FTextLocation(0, 1));
				TestEqual(TEXT("Relocated marker End"), TrailingMarker.GetEnd(), FTextLocation(0, 3));
				TestEqual(TEXT("Relocated marker text"), ExtractSelectionText(*Widget, TrailingMarker), FString(TEXT("ef")));
			}
			Recorded.Reset();

			// Undo restores "ab\ncd\nef" and shifts the marker back to (2, 0)..(2, 2)
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			TestEqual(TEXT("Document restored after Undo"), Widget->GetPlainText().ToString(), FString(TEXT("ab\ncd\nef")));
			if (TestEqual(TEXT("Undo emits 1 edit"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Undo emits exact inverse to (2, 0)"), Recorded[0], FTextEditChange(FTextLocation(0, 1), FTextLocation(0, 1), FTextLocation(2, 0)));
				FTextEditChange::Relocate(TrailingMarker, Recorded);
				TestEqual(TEXT("Marker Begin restored after Undo"), TrailingMarker.GetBeginning(), FTextLocation(2, 0));
				TestEqual(TEXT("Marker End restored after Undo"), TrailingMarker.GetEnd(), FTextLocation(2, 2));
				TestEqual(TEXT("Marker text restored after Undo"), ExtractSelectionText(*Widget, TrailingMarker), FString(TEXT("ef")));
			}
		});

		It("Emits full replacement when Undo or Redo crosses a transactionless DeleteSelectedText edit", [this]()
		{
			TArray<FTextEditChange> Recorded;
			TSharedRef<SMultiLineEditableText> Widget = SNew(SMultiLineEditableText)
				.Text(FText::FromString(TEXT("Hello World")))
				.OnTextEdited_Lambda([&Recorded](TArrayView<const FTextEditChange> Changes)
				{
					Recorded.Append(Changes.GetData(), Changes.Num());
				});
			Widget->SlatePrepass(1.0f);

			// Transaction edit: "Hello World" -> "Hello World!" (pushes UndoState "Hello World")
			Widget->GoTo(FTextLocation(0, 11));
			SendChar(Widget, TEXT('!'));
			Recorded.Reset();

			// Public DeleteSelectedText() runs outside a transaction: broadcasts immediately, pushes no UndoState
			Widget->SelectText(FTextLocation(0, 0), FTextLocation(0, 6));
			Widget->DeleteSelectedText();
			TestEqual(TEXT("Document after transactionless DeleteSelectedText"), Widget->GetPlainText().ToString(), FString(TEXT("World!")));
			if (TestEqual(TEXT("Transactionless DeleteSelectedText broadcasts immediately"), Recorded.Num(), 1))
			{
				TestEqual(TEXT("Transactionless DeleteSelectedText edit"), Recorded[0], FTextEditChange(FTextLocation(0, 0), FTextLocation(0, 6), FTextLocation(0, 0)));
			}
			Recorded.Reset();

			// Ctrl+Z transitions "World!" -> "Hello World", which must emit full replacement rather than only deleting '!'
			SendKey(Widget, EKeys::Z, /*bCtrl=*/true);
			TestEqual(TEXT("Document after Undo across transactionless edit"), Widget->GetPlainText().ToString(), FString(TEXT("Hello World")));
			if (TestEqual(TEXT("Undo across transactionless edit emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("Undo across transactionless edit emits full replacement"), Recorded[0].bIsFullReplacement);
			}
			Recorded.Reset();

			// Ctrl+Y transitions "Hello World" -> "World!", which also crosses the untracked boundary
			SendKey(Widget, EKeys::Y, /*bCtrl=*/true);
			TestEqual(TEXT("Document after Redo across transactionless edit"), Widget->GetPlainText().ToString(), FString(TEXT("World!")));
			if (TestEqual(TEXT("Redo across transactionless edit emits 1 edit"), Recorded.Num(), 1))
			{
				TestTrue(TEXT("Redo across transactionless edit emits full replacement"), Recorded[0].bIsFullReplacement);
			}
		});

		It("Forwards OnTextEdited through SMultiLineEditableTextBox and ignores read-only edits", [this]()
		{
			int32 CallbackCount = 0;
			TSharedRef<SMultiLineEditableTextBox> TextBox = SNew(SMultiLineEditableTextBox)
				.Text(FText::FromString(TEXT("Initial")))
				.OnTextEdited_Lambda([&CallbackCount](TArrayView<const FTextEditChange> Changes)
				{
					CallbackCount += Changes.Num();
				});
			TextBox->SlatePrepass(1.0f);

			TextBox->GoTo(FTextLocation(0, 7));
			TextBox->InsertTextAtCursor(FString(TEXT("!")));
			TestEqual(TEXT("SMultiLineEditableTextBox forwards SLATE_EVENT OnTextEdited"), CallbackCount, 1);

			// Rebind dynamically via SetOnTextEdited
			int32 DynamicCount = 0;
			TextBox->SetOnTextEdited(FOnTextEdited::CreateLambda([&DynamicCount](TArrayView<const FTextEditChange> Changes)
			{
				DynamicCount += Changes.Num();
			}));
			TextBox->InsertTextAtCursor(FString(TEXT("?")));
			TestEqual(TEXT("Old callback no longer invoked"), CallbackCount, 1);
			TestEqual(TEXT("New callback invoked via SetOnTextEdited"), DynamicCount, 1);

			// Read-only widget emits nothing
			TextBox->SetIsReadOnly(true);
			TextBox->InsertTextAtCursor(FString(TEXT("blocked")));
			TestEqual(TEXT("Read-only widget emits no edit events"), DynamicCount, 1);
		});
	});
}

#endif // WITH_AUTOMATION_WORKER && WITH_FANCY_TEXT
