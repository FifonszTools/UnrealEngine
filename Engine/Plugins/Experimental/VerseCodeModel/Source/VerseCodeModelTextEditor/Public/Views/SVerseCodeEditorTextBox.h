// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Commands/Commands.h"
#include "Framework/SlateDelegates.h"
#include "Framework/Text/TextLayout.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Math/Vector2D.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Styling/SlateColor.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "Types/WidgetActiveTimerDelegate.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/SCompoundWidget.h"

class FUICommandList;
class ITextLayoutMarshaller;
class SMultiLineEditableText;
class SScrollBar;
class SVerseCodeTextSearchWidget;
class SVerticalBox;

/** Key bindings of SVerseCodeEditorTextBox. */
class VERSECODEMODELTEXTEDITOR_API FVerseCodeEditorTextBoxCommands : public TCommands<FVerseCodeEditorTextBoxCommands>
{
public:
	FVerseCodeEditorTextBoxCommands();

	virtual void RegisterCommands() override;

	TSharedPtr<FUICommandInfo> Search;
	TSharedPtr<FUICommandInfo> NextOccurrence;
	TSharedPtr<FUICommandInfo> PreviousOccurrence;
	TSharedPtr<FUICommandInfo> Save;
	TSharedPtr<FUICommandInfo> ToggleComment;
};

/**
 * A multi-line text box for Verse source: Tab and Shift+Tab indent and outdent to four spaces, Enter keeps the
 * previous line's indentation, Ctrl+/ toggles `# ` on the selected lines, braces close themselves, Ctrl+F opens a
 * search bar with F3 and Shift+F3 to step through matches, and Alt+Enter asks the owner to save.
 */
class VERSECODEMODELTEXTEDITOR_API SVerseCodeEditorTextBox : public SCompoundWidget
{
public:
	DECLARE_DELEGATE(FOnSaveRequested);

	SLATE_BEGIN_ARGS(SVerseCodeEditorTextBox) {}
		SLATE_ATTRIBUTE(FText, Text)
		/** Unset takes the MessageLog style's font. */
		SLATE_ARGUMENT(TOptional<FSlateFontInfo>, Font)
		/** Handed to the inner text as is. Unset shows plain text. */
		SLATE_ARGUMENT(TSharedPtr<ITextLayoutMarshaller>, Marshaller)
		SLATE_ATTRIBUTE(bool, IsReadOnly)
		/** Fired for a user edit and for SetText alike, as SMultiLineEditableText does. */
		SLATE_EVENT(FOnTextChanged, OnTextChanged)
		SLATE_EVENT(FOnTextCommitted, OnTextCommitted)
		/** Alt+Enter, or Save in the context menu. */
		SLATE_EVENT(FOnSaveRequested, OnSaveRequested)
		/** Draws the border red while true. */
		SLATE_ATTRIBUTE(bool, HasErrors)
	SLATE_END_ARGS()

	SVerseCodeEditorTextBox();

	void Construct(const FArguments& InArgs);

	void SetText(const FText& InText);

	FText GetText() const;

	/**
	 * Replaces the whole text as one edit, which Ctrl+Z takes back, keeping the cursor where it was as far as the new text
	 * allows. Fires OnTextChanged as a user edit does. Unlike SetText, which starts the text over.
	 */
	void ReplaceText(const FString& NewText);

	/** Where the cursor is: its line, and its index into the line, zero-based. */
	FTextLocation GetCursorLocation() const;

	int32 GetLineCount() const;

	/** The text of the line at LineIndex; empty past the last. */
	FString GetLineText(int32 LineIndex) const;

	/**
	 * The line and column under a point of the screen, as far as the vertical scroll allows telling without the text's
	 * layout; unset off the text.
	 */
	TOptional<FTextLocation> FindLocationAt(const FVector2f& ScreenPosition) const;
	/** Selects the span, zero-based, scrolls its start into view and takes focus. */
	void GoToLocation(int32 StartLine, int32 StartColumn, int32 EndLine, int32 EndColumn);

	/** Puts the cursor at the location, zero-based, and scrolls its line to the top of the view; focus stays where it is. */
	void RevealLocation(int32 Line, int32 Column);

private:
	/** Preview, so the search bindings win over the text's own handling of the same keys. */
	virtual FReply OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	void RegisterCommands();

	void ShowSearchBar();

	/** @return Whether the bar was showing. Focus goes back to the text. */
	bool HideSearchBar();

	void OnTriggerSearch();

	/** The scroll of RevealLocation, once the text has a size to count its lines by. */
	EActiveTimerReturnType OnRevealTick(double InCurrentTime, float InDeltaTime);
	void OnSearchTextChanged(const FText& InTextToSearch);
	void OnSearchTextCommitted(const FText& InTextToSearch, ETextCommit::Type InCommitType);
	TOptional<SSearchBox::FSearchResultData> GetSearchResultData() const;
	void OnSearchResultNavigationButtonClicked(SSearchBox::SearchDirection InDirection);
	void OnGoToNextOccurrence();
	void OnGoToPreviousOccurrence();

	FReply OnTextKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) const;

	FReply OnTextKeyChar(const FGeometry& MyGeometry, const FCharacterEvent& InCharacterEvent) const;

	void OnSave() const;

	void OnToggleComment() const;

	/** After Enter: the previous line's indentation, one level more after an unclosed `{`. */
	void HandleAutoIndent() const;

	bool IsReadOnly() const;

	FSlateColor GetBorderBackgroundColor() const;

	TSharedPtr<SVerticalBox> Body;

	TSharedPtr<SMultiLineEditableText> Text;

	TSharedPtr<SScrollBar> VerticalScrollBar;

	/** The font the text is laid out in, which sets the line height. */
	FSlateFontInfo Font;

	/** Where RevealLocation is heading while the text waits for a size. */
	TOptional<FTextLocation> PendingReveal;

	/** Frames OnRevealTick has waited for a size. */
	int32 PendingRevealFrames = 0;

	TSharedPtr<SVerseCodeTextSearchWidget> SearchBar;

	bool bIsSearchBarHidden = true;

	/** Search and its navigation: processed on preview key down so they take priority over the text. */
	TSharedRef<FUICommandList> TopLevelCommandList;

	/** Save and comment toggling: processed by the text's own key down, so only while it has focus. */
	TSharedRef<FUICommandList> TextCommandList;

	FOnSaveRequested OnSaveRequested;

	TAttribute<bool> IsReadOnlyAttribute;

	TAttribute<bool> HasErrors;
};
