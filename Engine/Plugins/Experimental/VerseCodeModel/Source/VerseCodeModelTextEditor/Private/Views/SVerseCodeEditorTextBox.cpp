// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Views/SVerseCodeEditorTextBox.h"

#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Commands/InputChord.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Rendering/SlateRenderer.h"
#include "Views/SVerseCodeTextSearchWidget.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SMultiLineEditableText.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelTextEditor"

namespace VerseCodeEditorTextBoxPrivate
{
	constexpr int32 IndentWidth = 4;

	int32 GetNumSpacesAtStartOfLine(const FString& InLine)
	{
		int32 NumSpaces = 0;
		for (const TCHAR Char : InLine)
		{
			if (Char != TEXT(' '))
			{
				break;
			}
			++NumSpaces;
		}
		return NumSpaces;
	}

	bool IsOpenBrace(TCHAR InCharacter)
	{
		return InCharacter == TEXT('{') || InCharacter == TEXT('[') || InCharacter == TEXT('(');
	}

	bool IsCloseBrace(TCHAR InCharacter)
	{
		return InCharacter == TEXT('}') || InCharacter == TEXT(']') || InCharacter == TEXT(')');
	}

	TCHAR GetMatchedCloseBrace(TCHAR InCharacter)
	{
		return InCharacter == TEXT('{') ? TEXT('}') : (InCharacter == TEXT('[') ? TEXT(']') : TEXT(')'));
	}

	bool IsWhiteSpace(TCHAR InCharacter)
	{
		return InCharacter == TEXT(' ') || InCharacter == TEXT('\r') || InCharacter == TEXT('\n');
	}
}

FVerseCodeEditorTextBoxCommands::FVerseCodeEditorTextBoxCommands()
	: TCommands<FVerseCodeEditorTextBoxCommands>(
		TEXT("VerseCodeModelTextEditor.CodeEditor"),
		NSLOCTEXT("Contexts", "VerseCodeModelTextEditorCodeEditor", "Verse Code Editor Text Box"),
		NAME_None,
		FAppStyle::GetAppStyleSetName())
{
}

void FVerseCodeEditorTextBoxCommands::RegisterCommands()
{
	UI_COMMAND(Save, "Save", "Write the buffer back to the .verse file", EUserInterfaceActionType::Button, FInputChord(EKeys::Enter, EModifierKey::Alt));
	UI_COMMAND(Search, "Search", "Search for text", EUserInterfaceActionType::Button, FInputChord(EKeys::F, EModifierKey::Control));
	UI_COMMAND(NextOccurrence, "Next Occurrence", "Go to the next match", EUserInterfaceActionType::Button, FInputChord(EKeys::F3, EModifierKey::None));
	UI_COMMAND(PreviousOccurrence, "Previous Occurrence", "Go to the previous match", EUserInterfaceActionType::Button, FInputChord(EKeys::F3, EModifierKey::Shift));
	UI_COMMAND(ToggleComment, "Toggle Comment", "Comment or uncomment the selected lines", EUserInterfaceActionType::Button, FInputChord(EKeys::Slash, EModifierKey::Control));
}

SVerseCodeEditorTextBox::SVerseCodeEditorTextBox()
	: TopLevelCommandList(MakeShared<FUICommandList>())
	, TextCommandList(MakeShared<FUICommandList>())
{
}

void SVerseCodeEditorTextBox::Construct(const FArguments& InArgs)
{
	FVerseCodeEditorTextBoxCommands::Register();
	RegisterCommands();

	OnSaveRequested = InArgs._OnSaveRequested;
	IsReadOnlyAttribute = InArgs._IsReadOnly;
	HasErrors = InArgs._HasErrors;

	const TSharedRef<SScrollBar> HScrollBar = SNew(SScrollBar).Orientation(Orient_Horizontal);
	const TSharedRef<SScrollBar> VScrollBar = SNew(SScrollBar).Orientation(Orient_Vertical);
	VerticalScrollBar = VScrollBar;

	const FTextBlockStyle& TextStyle = FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("MessageLog");
	Font = InArgs._Font.IsSet() ? InArgs._Font.GetValue() : TextStyle.Font;

	Text = SNew(SMultiLineEditableText)
		.Font(Font)
		.TextStyle(&TextStyle)
		.Marshaller(InArgs._Marshaller)
		.Text(InArgs._Text)
		.OnTextChanged(InArgs._OnTextChanged)
		.OnTextCommitted(InArgs._OnTextCommitted)
		.OnKeyCharHandler(this, &SVerseCodeEditorTextBox::OnTextKeyChar)
		.OnKeyDownHandler(this, &SVerseCodeEditorTextBox::OnTextKeyDown)
		// Tab would otherwise move focus to the next widget; OnTextKeyChar turns it into indentation.
		.OnIsTypedCharValid_Lambda([](const TCHAR InChar) { return true; })
		.AutoWrapText(false)
		.ClearTextSelectionOnFocusLoss(false)
		.AllowContextMenu(true)
		.ContextMenuExtender(FMenuExtensionDelegate::CreateLambda(
			[this](FMenuBuilder& InBuilder)
			{
				if (!IsReadOnly())
				{
					const FVerseCodeEditorTextBoxCommands& Commands = FVerseCodeEditorTextBoxCommands::Get();
					InBuilder.PushCommandList(TextCommandList);
					InBuilder.AddMenuEntry(Commands.Save);
					InBuilder.AddMenuEntry(Commands.ToggleComment);
					InBuilder.PopCommandList();
				}
			}))
		.IsReadOnly(this, &SVerseCodeEditorTextBox::IsReadOnly)
		.HScrollBar(HScrollBar)
		.VScrollBar(VScrollBar);

	SearchBar = SNew(SVerseCodeTextSearchWidget)
		.OnTextChanged(this, &SVerseCodeEditorTextBox::OnSearchTextChanged)
		.OnTextCommitted(this, &SVerseCodeEditorTextBox::OnSearchTextCommitted)
		.SearchResultData(this, &SVerseCodeEditorTextBox::GetSearchResultData)
		.OnResultNavigationButtonClicked(this, &SVerseCodeEditorTextBox::OnSearchResultNavigationButtonClicked);

	ChildSlot
	[
		SAssignNew(Body, SVerticalBox)

		+ SVerticalBox::Slot()
		[
			SNew(SBorder)
			.BorderBackgroundColor(this, &SVerseCodeEditorTextBox::GetBorderBackgroundColor)
			[
				SNew(SGridPanel)
				.FillColumn(0, 1.0f)
				.FillRow(0, 1.0f)

				+ SGridPanel::Slot(0, 0)
				[
					Text.ToSharedRef()
				]

				+ SGridPanel::Slot(1, 0)
				[
					VScrollBar
				]

				+ SGridPanel::Slot(0, 1)
				[
					HScrollBar
				]
			]
		]
	];
}

void SVerseCodeEditorTextBox::RegisterCommands()
{
	const FVerseCodeEditorTextBoxCommands& Commands = FVerseCodeEditorTextBoxCommands::Get();

	TopLevelCommandList->MapAction(Commands.Search, FExecuteAction::CreateSP(this, &SVerseCodeEditorTextBox::OnTriggerSearch));
	TopLevelCommandList->MapAction(Commands.NextOccurrence, FExecuteAction::CreateSP(this, &SVerseCodeEditorTextBox::OnGoToNextOccurrence));
	TopLevelCommandList->MapAction(Commands.PreviousOccurrence, FExecuteAction::CreateSP(this, &SVerseCodeEditorTextBox::OnGoToPreviousOccurrence));
	TextCommandList->MapAction(Commands.Save, FExecuteAction::CreateSP(this, &SVerseCodeEditorTextBox::OnSave));
	TextCommandList->MapAction(Commands.ToggleComment, FExecuteAction::CreateSP(this, &SVerseCodeEditorTextBox::OnToggleComment));
}

void SVerseCodeEditorTextBox::SetText(const FText& InText)
{
	Text->SetText(InText);
}

FText SVerseCodeEditorTextBox::GetText() const
{
	return Text->GetText();
}

void SVerseCodeEditorTextBox::ReplaceText(const FString& NewText)
{
	const FTextLocation CursorLocation = Text->GetCursorLocation();

	{
		SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);
		Text->SelectAllText();
		Text->InsertTextAtCursor(NewText);
	}

	const int32 LastLine = FMath::Max(const_cast<const SMultiLineEditableText*>(Text.Get())->GetTextLineCount() - 1, 0);
	const int32 Line = FMath::Clamp(CursorLocation.GetLineIndex(), 0, LastLine);
	FString LineText;
	Text->GetTextLine(Line, LineText);
	Text->GoTo(FTextLocation(Line, FMath::Clamp(CursorLocation.GetOffset(), 0, LineText.Len())));
}

FTextLocation SVerseCodeEditorTextBox::GetCursorLocation() const
{
	return Text->GetCursorLocation();
}

int32 SVerseCodeEditorTextBox::GetLineCount() const
{
	return const_cast<const SMultiLineEditableText*>(Text.Get())->GetTextLineCount();
}

FString SVerseCodeEditorTextBox::GetLineText(int32 LineIndex) const
{
	FString Line;
	if (LineIndex >= 0 && LineIndex < const_cast<const SMultiLineEditableText*>(Text.Get())->GetTextLineCount())
	{
		Text->GetTextLine(LineIndex, Line);
	}
	return Line;
}

TOptional<FTextLocation> SVerseCodeEditorTextBox::FindLocationAt(const FVector2f& ScreenPosition) const
{
	const FGeometry& Geometry = Text->GetTickSpaceGeometry();
	if (!Geometry.IsUnderLocation(ScreenPosition))
	{
		return TOptional<FTextLocation>();
	}

	// Lines are not wrapped: whole lines of one height are counted from the vertical scroll, characters by their width.
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	const float LineHeight = static_cast<float>(FontMeasure->GetMaxCharacterHeight(Font));
	if (LineHeight <= 0.0f)
	{
		return TOptional<FTextLocation>();
	}

	const FVector2f Local = Geometry.AbsoluteToLocal(ScreenPosition);
	const int32 LineCount = GetLineCount();
	const float FirstVisibleLine = VerticalScrollBar.IsValid() ? VerticalScrollBar->DistanceFromTop() * static_cast<float>(LineCount) : 0.0f;
	const int32 Line = FMath::FloorToInt(Local.Y / LineHeight + FMath::RoundToFloat(FirstVisibleLine));
	if (Line < 0 || Line >= LineCount)
	{
		return TOptional<FTextLocation>();
	}

	const FString LineText = GetLineText(Line);
	int32 Column = 0;
	while (Column < LineText.Len() && FontMeasure->Measure(LineText.Left(Column + 1), Font).X <= Local.X)
	{
		++Column;
	}
	return FTextLocation(Line, Column);
}
FReply SVerseCodeEditorTextBox::OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape && HideSearchBar())
	{
		return FReply::Handled();
	}

	if (TopLevelCommandList->ProcessCommandBindings(InKeyEvent))
	{
		return FReply::Handled();
	}

	return SCompoundWidget::OnPreviewKeyDown(MyGeometry, InKeyEvent);
}

void SVerseCodeEditorTextBox::ShowSearchBar()
{
	if (bIsSearchBarHidden)
	{
		bIsSearchBarHidden = false;
		Body->InsertSlot(0)
		.AutoHeight()
		[
			SearchBar.ToSharedRef()
		];
	}
}

bool SVerseCodeEditorTextBox::HideSearchBar()
{
	if (bIsSearchBarHidden)
	{
		return false;
	}

	bIsSearchBarHidden = true;
	SearchBar->ClearSearchText();
	Body->RemoveSlot(SearchBar.ToSharedRef());

	FSlateApplication::Get().ForEachUser([this](FSlateUser& User)
	{
		User.SetFocus(Text.ToSharedRef(), EFocusCause::SetDirectly);
	});
	return true;
}

void SVerseCodeEditorTextBox::OnTriggerSearch()
{
	ShowSearchBar();
	SearchBar->TriggerSearch(Text->GetSelectedText());
}

void SVerseCodeEditorTextBox::GoToLocation(int32 StartLine, int32 StartColumn, int32 EndLine, int32 EndColumn)
{
	const FTextLocation Start(StartLine, StartColumn);
	const FTextLocation End(EndLine, EndColumn);

	Text->SelectText(Start, End);
	Text->ScrollTo(Start);

	FSlateApplication::Get().ForEachUser([this](FSlateUser& User)
	{
		User.SetFocus(Text.ToSharedRef(), EFocusCause::SetDirectly);
	});
}

void SVerseCodeEditorTextBox::RevealLocation(int32 Line, int32 Column)
{
	// The text scrolls the shortest way to show a line, so one below the view lands at the bottom: the line a view's
	// height further down is what to scroll to. The view has no height until it is laid out, so an active timer waits.
	const FTextLocation Location(Line, Column);
	Text->GoTo(Location);

	const bool bWasPending = PendingReveal.IsSet();
	PendingReveal = Location;
	PendingRevealFrames = 0;
	if (!bWasPending)
	{
		RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SVerseCodeEditorTextBox::OnRevealTick));
	}
}

EActiveTimerReturnType SVerseCodeEditorTextBox::OnRevealTick(double InCurrentTime, float InDeltaTime)
{
	if (!PendingReveal.IsSet())
	{
		return EActiveTimerReturnType::Stop;
	}

	const float ViewHeight = Text->GetTickSpaceGeometry().GetLocalSize().Y;
	if (ViewHeight <= 0.0f && ++PendingRevealFrames < 10)
	{
		return EActiveTimerReturnType::Continue;
	}

	// Lines are not wrapped, so the view holds a line per line height of the font.
	const float LineHeight = static_cast<float>(FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->GetMaxCharacterHeight(Font));
	const int32 VisibleLines = LineHeight > 0.0f ? FMath::FloorToInt(ViewHeight / LineHeight) : 0;
	const int32 LastLine = FMath::Max(const_cast<const SMultiLineEditableText*>(Text.Get())->GetTextLineCount() - 1, 0);
	const int32 BottomLine = FMath::Clamp(PendingReveal->GetLineIndex() + FMath::Max(VisibleLines - 1, 0), 0, LastLine);
	Text->ScrollTo(FTextLocation(BottomLine, 0));

	PendingReveal.Reset();
	return EActiveTimerReturnType::Stop;
}

void SVerseCodeEditorTextBox::OnSearchTextChanged(const FText& InTextToSearch)
{
	// The search starts from the beginning of the selection; GoTo clears it and the first match restores one.
	Text->GoTo(Text->GetSelection().GetBeginning());
	Text->SetSearchText(InTextToSearch);
}

void SVerseCodeEditorTextBox::OnSearchTextCommitted(const FText& InTextToSearch, ETextCommit::Type InCommitType)
{
	if (!InTextToSearch.EqualTo(Text->GetSearchText()))
	{
		Text->SetSearchText(InTextToSearch);
	}
	else if (InCommitType == ETextCommit::OnEnter)
	{
		OnSearchResultNavigationButtonClicked(SSearchBox::SearchDirection::Next);
	}
}

TOptional<SSearchBox::FSearchResultData> SVerseCodeEditorTextBox::GetSearchResultData() const
{
	if (Text->GetSearchText().IsEmpty())
	{
		return TOptional<SSearchBox::FSearchResultData>();
	}

	SSearchBox::FSearchResultData Result;
	Result.CurrentSearchResultIndex = Text->GetSearchResultIndex();
	Result.NumSearchResults = Text->GetNumSearchResults();
	return Result;
}

void SVerseCodeEditorTextBox::OnSearchResultNavigationButtonClicked(SSearchBox::SearchDirection InDirection)
{
	Text->AdvanceSearch(InDirection == SSearchBox::SearchDirection::Previous);
}

void SVerseCodeEditorTextBox::OnGoToNextOccurrence()
{
	OnSearchResultNavigationButtonClicked(SSearchBox::SearchDirection::Next);
}

void SVerseCodeEditorTextBox::OnGoToPreviousOccurrence()
{
	OnSearchResultNavigationButtonClicked(SSearchBox::SearchDirection::Previous);
}

FReply SVerseCodeEditorTextBox::OnTextKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) const
{
	if (!IsReadOnly() && TextCommandList->ProcessCommandBindings(InKeyEvent))
	{
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

void SVerseCodeEditorTextBox::OnSave() const
{
	OnSaveRequested.ExecuteIfBound();
}

void SVerseCodeEditorTextBox::OnToggleComment() const
{
	using namespace VerseCodeEditorTextBoxPrivate;

	SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);

	const FTextLocation CursorLocation = Text->GetCursorLocation();
	const FTextSelection Selection = Text->GetSelection();
	const FTextLocation SelectionStart = CursorLocation == Selection.GetBeginning() ? Selection.GetEnd() : Selection.GetBeginning();

	FTextLocation NewCursorLocation = CursorLocation;
	FTextLocation NewSelectionStart = SelectionStart;

	const int32 StartLine = Selection.GetBeginning().GetLineIndex();
	const int32 EndLine = Selection.GetEnd().GetLineIndex();

	// Comment when any non-blank line is not a comment yet; blank lines do not vote and are left alone.
	bool bShouldComment = false;
	bool bAreAllLinesEmpty = true;
	int32 MinNumLeadingSpaces = INDEX_NONE;
	for (int32 Index = StartLine; Index <= EndLine; ++Index)
	{
		FString Line;
		Text->GetTextLine(Index, Line);
		const int32 NumSpaces = GetNumSpacesAtStartOfLine(Line);
		if (NumSpaces >= Line.Len())
		{
			continue;
		}

		bAreAllLinesEmpty = false;
		if (!FStringView(Line).RightChop(NumSpaces).StartsWith(TEXT("#")))
		{
			bShouldComment = true;
		}
		MinNumLeadingSpaces = MinNumLeadingSpaces == INDEX_NONE ? NumSpaces : FMath::Min(MinNumLeadingSpaces, NumSpaces);
	}

	MinNumLeadingSpaces = MinNumLeadingSpaces / IndentWidth * IndentWidth;

	// With no selection, commenting a line or pressing on a blank one moves down a line, so repeated presses walk the file.
	const bool bShouldGoToNewLine = !Text->AnyTextSelected() && (bShouldComment || bAreAllLinesEmpty);

	for (int32 Index = StartLine; Index <= EndLine; ++Index)
	{
		FString Line;
		Text->GetTextLine(Index, Line);
		const int32 NumSpaces = GetNumSpacesAtStartOfLine(Line);
		if (Line.IsEmpty() || NumSpaces >= Line.Len())
		{
			continue;
		}

		int32 LineShift = 0;
		if (bShouldComment)
		{
			Text->GoTo(FTextLocation(Index, MinNumLeadingSpaces));
			Text->InsertTextAtCursor(TEXT("# "));
			LineShift = 2;
		}
		else
		{
			const int32 CommentOffset = Line.Find(TEXT("#"));
			if (ensure(CommentOffset != INDEX_NONE))
			{
				const int32 ContentOffset = Line.IsValidIndex(CommentOffset + 2) && Line[CommentOffset + 1] == TEXT(' ') ? 2 : 1;
				Text->SelectText({ Index, CommentOffset }, { Index, CommentOffset + ContentOffset });
				Text->DeleteSelectedText();
				LineShift = -ContentOffset;
			}
		}

		if (Index == CursorLocation.GetLineIndex())
		{
			NewCursorLocation = FTextLocation(CursorLocation, LineShift);
		}
		if (Index == SelectionStart.GetLineIndex())
		{
			NewSelectionStart = FTextLocation(SelectionStart, LineShift);
		}
	}

	if (!bShouldGoToNewLine)
	{
		Text->SelectText(NewSelectionStart, NewCursorLocation);
		return;
	}

	const int32 NextLineIndex = CursorLocation.GetLineIndex() + 1;
	if (NextLineIndex < const_cast<const SMultiLineEditableText*>(Text.Get())->GetTextLineCount())
	{
		FString NextLine;
		Text->GetTextLine(NextLineIndex, NextLine);
		Text->GoTo({ NextLineIndex, FMath::Min(CursorLocation.GetOffset(), NextLine.Len()) });
	}
	else
	{
		Text->GoTo(NewCursorLocation);
	}
}

FReply SVerseCodeEditorTextBox::OnTextKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent) const
{
	using namespace VerseCodeEditorTextBoxPrivate;

	if (Text->IsTextReadOnly())
	{
		return FReply::Unhandled();
	}

	const TCHAR Character = InCharacterEvent.GetCharacter();

	if (Character == TEXT('\b'))
	{
		// Backspace on an open brace directly followed by its close brace deletes both.
		if (Text->AnyTextSelected())
		{
			return FReply::Unhandled();
		}

		const FTextLocation CursorLocation = Text->GetCursorLocation();
		const int32 Offset = CursorLocation.GetOffset();
		FString Line;
		Text->GetTextLine(CursorLocation.GetLineIndex(), Line);

		if (Line.IsValidIndex(Offset) && Line.IsValidIndex(Offset - 1)
			&& IsOpenBrace(Line[Offset - 1]) && Line[Offset] == GetMatchedCloseBrace(Line[Offset - 1]))
		{
			SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);
			Text->SelectText(FTextLocation(CursorLocation, -1), FTextLocation(CursorLocation, 1));
			Text->DeleteSelectedText();
			Text->GoTo(FTextLocation(CursorLocation, -1));
			return FReply::Handled();
		}
		return FReply::Unhandled();
	}

	if (Character == TEXT('\t'))
	{
		SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);

		const FTextLocation CursorLocation = Text->GetCursorLocation();
		const bool bShouldIncreaseIndentation = !InCharacterEvent.GetModifierKeys().IsShiftDown();

		// Shift+Tab after spaces that follow the line's code takes back what Tab put in there: the spaces before the
		// cursor, down to the previous tab stop. Anywhere else it outdents the line, as it does for a selection.
		if (!bShouldIncreaseIndentation && !Text->AnyTextSelected())
		{
			FString CursorLine;
			Text->GetTextLine(CursorLocation.GetLineIndex(), CursorLine);
			const int32 Offset = FMath::Min(CursorLocation.GetOffset(), CursorLine.Len());

			int32 NumSpacesBeforeCursor = 0;
			while (NumSpacesBeforeCursor < Offset && CursorLine[Offset - NumSpacesBeforeCursor - 1] == TEXT(' '))
			{
				++NumSpacesBeforeCursor;
			}

			if (NumSpacesBeforeCursor > 0 && NumSpacesBeforeCursor < Offset)
			{
				const int32 NumSpacesToRemove = FMath::Min(NumSpacesBeforeCursor, (Offset - 1) % IndentWidth + 1);
				Text->SelectText(FTextLocation(CursorLocation, -NumSpacesToRemove), CursorLocation);
				Text->DeleteSelectedText();
				return FReply::Handled();
			}
		}

		const bool bShouldIndentLine = Text->AnyTextSelected() || !bShouldIncreaseIndentation;
		if (!bShouldIndentLine)
		{
			const int32 NumSpacesForIndentation = IndentWidth - CursorLocation.GetOffset() % IndentWidth;
			Text->InsertTextAtCursor(FString::ChrN(NumSpacesForIndentation, TEXT(' ')));
			return FReply::Handled();
		}

		const FTextSelection Selection = Text->GetSelection();
		const FTextLocation SelectionStart = CursorLocation == Selection.GetBeginning() ? Selection.GetEnd() : Selection.GetBeginning();

		FTextLocation NewCursorLocation;
		FTextLocation NewSelectionStart;

		const int32 StartLine = Selection.GetBeginning().GetLineIndex();
		const int32 EndLine = Selection.GetEnd().GetLineIndex();
		for (int32 Index = StartLine; Index <= EndLine; ++Index)
		{
			const FTextLocation LineStart(Index, 0);
			Text->GoTo(LineStart);

			FString Line;
			Text->GetTextLine(Index, Line);
			const int32 NumSpaces = GetNumSpacesAtStartOfLine(Line);
			const int32 NumExtraSpaces = NumSpaces % IndentWidth;

			int32 NumSpacesForIndentation;
			if (bShouldIncreaseIndentation)
			{
				NumSpacesForIndentation = NumExtraSpaces == 0 ? IndentWidth : IndentWidth - NumExtraSpaces;
				Text->InsertTextAtCursor(FString::ChrN(NumSpacesForIndentation, TEXT(' ')));
			}
			else
			{
				NumSpacesForIndentation = NumExtraSpaces == 0 ? FMath::Min(IndentWidth, NumSpaces) : NumExtraSpaces;
				Text->SelectText(LineStart, FTextLocation(LineStart, NumSpacesForIndentation));
				Text->DeleteSelectedText();
			}

			const int32 CursorShift = bShouldIncreaseIndentation ? NumSpacesForIndentation : -NumSpacesForIndentation;
			if (Index == CursorLocation.GetLineIndex())
			{
				NewCursorLocation = FTextLocation(CursorLocation, CursorShift);
			}
			if (Index == SelectionStart.GetLineIndex())
			{
				NewSelectionStart = FTextLocation(SelectionStart, CursorShift);
			}
		}

		Text->SelectText(NewSelectionStart, NewCursorLocation);
		return FReply::Handled();
	}

	if (Character == TEXT('\n') || Character == TEXT('\r'))
	{
		SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);
		// The text after the cursor is already on its new line by the time this runs.
		HandleAutoIndent();
		return FReply::Handled();
	}

	if (IsOpenBrace(Character))
	{
		const TCHAR CloseBrace = GetMatchedCloseBrace(Character);
		const FTextLocation CursorLocation = Text->GetCursorLocation();
		FString Line;
		Text->GetCurrentTextLine(Line);

		// Pair the brace at the end of the line, before whitespace, or before a close brace that an earlier open brace
		// already matches. An unmatched close brace is left to be closed by the new one.
		bool bShouldAutoInsertBraces = CursorLocation.GetOffset() >= Line.Len();
		if (!bShouldAutoInsertBraces)
		{
			const TCHAR NextChar = Text->GetCharacterAt(CursorLocation);
			if (IsWhiteSpace(NextChar))
			{
				bShouldAutoInsertBraces = true;
			}
			else if (IsCloseBrace(NextChar))
			{
				int32 BraceBalancePrior = 0;
				for (int32 Index = 0; Index < CursorLocation.GetOffset() && Index < Line.Len(); ++Index)
				{
					BraceBalancePrior += Line[Index] == Character;
					BraceBalancePrior -= Line[Index] == CloseBrace;
				}

				int32 BraceBalanceLater = 0;
				for (int32 Index = CursorLocation.GetOffset(); Index < Line.Len(); ++Index)
				{
					BraceBalanceLater += Line[Index] == Character;
					BraceBalanceLater -= Line[Index] == CloseBrace;
				}

				bShouldAutoInsertBraces = BraceBalancePrior >= -BraceBalanceLater;
			}
		}

		if (!bShouldAutoInsertBraces)
		{
			return FReply::Unhandled();
		}

		SMultiLineEditableText::FScopedEditableTextTransaction Transaction(Text);
		Text->InsertTextAtCursor(FString::Chr(Character));
		Text->InsertTextAtCursor(FString::Chr(CloseBrace));
		Text->GoTo(FTextLocation(Text->GetCursorLocation(), -1));
		return FReply::Handled();
	}

	if (IsCloseBrace(Character))
	{
		// Typing the close brace that is already there steps over it instead of doubling it.
		if (Text->AnyTextSelected())
		{
			return FReply::Unhandled();
		}

		const FTextLocation CursorLocation = Text->GetCursorLocation();
		FString Line;
		Text->GetTextLine(CursorLocation.GetLineIndex(), Line);
		const int32 Offset = CursorLocation.GetOffset();
		if (Line.IsValidIndex(Offset) && Line[Offset] == Character)
		{
			Text->GoTo(FTextLocation(CursorLocation, 1));
			return FReply::Handled();
		}
		return FReply::Unhandled();
	}

	return FReply::Unhandled();
}

void SVerseCodeEditorTextBox::HandleAutoIndent() const
{
	using namespace VerseCodeEditorTextBoxPrivate;

	const FTextLocation CursorLocation = Text->GetCursorLocation();
	const int32 CurLineIndex = CursorLocation.GetLineIndex();
	const int32 LastLineIndex = CurLineIndex - 1;
	if (LastLineIndex < 0)
	{
		return;
	}

	FString LastLine;
	Text->GetTextLine(LastLineIndex, LastLine);

	const int32 NumSpacesForCurrentIndentation = GetNumSpacesAtStartOfLine(LastLine) / IndentWidth * IndentWidth;
	const FString CurrentIndentation = FString::ChrN(NumSpacesForCurrentIndentation, TEXT(' '));
	const FString NextIndentation = FString::ChrN(NumSpacesForCurrentIndentation + IndentWidth, TEXT(' '));

	int32 BraceBalance = 0;
	for (const TCHAR Char : LastLine)
	{
		BraceBalance += Char == TEXT('{');
		BraceBalance -= Char == TEXT('}');
	}

	if (BraceBalance <= 0)
	{
		Text->InsertTextAtCursor(CurrentIndentation);
		return;
	}

	Text->InsertTextAtCursor(NextIndentation);

	// Enter between `{` and `}` puts the close brace on its own line at the outer indentation.
	FString CurLine;
	Text->GetTextLine(CurLineIndex, CurLine);

	BraceBalance = 0;
	int32 CloseBraceOffset = 0;
	for (const TCHAR Char : CurLine)
	{
		BraceBalance += Char == TEXT('{');
		BraceBalance -= Char == TEXT('}');
		if (BraceBalance < 0)
		{
			break;
		}
		++CloseBraceOffset;
	}

	if (BraceBalance < 0)
	{
		const FTextLocation SavedCursorLocation = Text->GetCursorLocation();
		Text->GoTo(FTextLocation(CurLineIndex, CloseBraceOffset));
		Text->InsertTextAtCursor(TEXT("\n") + CurrentIndentation);
		Text->GoTo(SavedCursorLocation);
	}
}

bool SVerseCodeEditorTextBox::IsReadOnly() const
{
	return IsReadOnlyAttribute.Get(false);
}

FSlateColor SVerseCodeEditorTextBox::GetBorderBackgroundColor() const
{
	if (HasErrors.Get(false))
	{
		return FLinearColor(0.9f, 0.1f, 0.1f, 1.0f);
	}
	return IsReadOnly() ? FLinearColor(0.72f, 0.72f, 0.72f, 1.0f) : FLinearColor(0.4f, 0.4f, 0.4f, 1.0f);
}

#undef LOCTEXT_NAMESPACE
