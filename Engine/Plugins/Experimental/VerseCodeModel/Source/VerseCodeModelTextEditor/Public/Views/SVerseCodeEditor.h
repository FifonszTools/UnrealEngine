// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/SlateDelegates.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelTextColumn.h"
#include "Views/SVerseCodeEditorTextBox.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

#define UE_API VERSECODEMODELTEXTEDITOR_API

class FVerseCodeEditorMarshaller;
class FVerseSourceDocument;
class ITableRow;
class STableViewBase;

/**
 * A view of a Verse source document (FVerseSourceDocument) as editable text: syntax highlighting, Tab as four spaces
 * and the other keys of SVerseCodeEditorTextBox. What is typed goes to the document, whose workspace compiles it after
 * each pause, with the text of the other documents open; the compile's errors are underlined in the text and listed under it, each a link to its place, and F8 and Shift+F8
 * step through them; a small indicator shows while a compile is due or running. Text the document takes from elsewhere,
 * another view of the file say, is shown as an edit Ctrl+Z takes back.
 *
 * The view owns nothing of the file: the text and its saving are the document's, its compiles the workspace's. Saving is asked for on
 * OnSaveRequested.
 *
 * Usable from any editor module.
 */
class SVerseCodeEditor : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseCodeEditor) {}
		/** Unset takes the editor's monospaced font. */
		SLATE_ARGUMENT(TOptional<FSlateFontInfo>, Font)
		SLATE_ATTRIBUTE(bool, IsReadOnly)
		/** Fired for a user edit and for SetDocument and SetPreviewText alike, as SMultiLineEditableText does. */
		SLATE_EVENT(FOnTextChanged, OnTextChanged)
		/** Alt+Enter, or Save in the context menu. */
		SLATE_EVENT(SVerseCodeEditorTextBox::FOnSaveRequested, OnSaveRequested)
	SLATE_END_ARGS()

	UE_API void Construct(const FArguments& InArgs);

	UE_API virtual ~SVerseCodeEditor() override;

	/**
	 * Shows InDocument's text and what its last compile reported, and follows both from now on; what is typed here is
	 * the document's text. Null shows nothing.
	 */
	UE_API void SetDocument(const TSharedPtr<FVerseSourceDocument>& InDocument);

	/** The document shown; null in a preview. */
	const TSharedPtr<FVerseSourceDocument>& GetDocument() const
	{
		return Document;
	}

	/**
	 * Shows Text, which is no document's and is not compiled, such as what a save would write or a file that cannot be
	 * edited: the document is let go of, and the diagnostics go.
	 */
	UE_API void SetPreviewText(const FString& Text);

	UE_API FText GetText() const;

	/**
	 * Replaces the text as an edit of it, which Ctrl+Z takes back and which goes to the document like a typed one: for
	 * what a tool writes into the text.
	 */
	UE_API void ReplaceText(const FString& Text);

	/** Puts the cursor at the location, zero-based, and scrolls its line to the top of the view; focus stays where it is. */
	UE_API void RevealLocation(int32 Line, int32 Column);

	/** Selects the span, zero-based by string index, scrolls to it and takes focus. */
	UE_API void GoToLocation(int32 StartLine, int32 StartColumn, int32 EndLine, int32 EndColumn);

private:
	/** One line of the diagnostics list. */
	struct FDiagnosticRow
	{
		FVerseCodeModelDiagnostic Diagnostic;

		/** Where the diagnostic is in the text compiled, by string index; unset for one about another file. */
		TOptional<FVerseCodeModelLineSpan> Span;
	};

	/** F8 and Shift+F8 step through the diagnostics before the text sees the key. */
	UE_API virtual FReply OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	void OnTextBoxChanged(const FText& InText);

	void OnDocumentTextChanged(const void* Source);

	void OnDocumentTextUpdatedFromHostModel();

	/** Puts the document's text in the text box, which does not give it back to the document as typed text. */
	void ShowDocumentText();

	void OnDocumentCompiled();

	void ReleaseDocument();

	/** Lists what the workspace's last compile reported, and underlines what is this file's in the text it compiled. */
	void RefreshDiagnostics();

	void ClearDiagnostics();

	/** The messages of the diagnostics under the mouse, for the text's tooltip; empty off every squiggle. */
	FText GetHoveredDiagnosticText() const;

	/** Selects the span, clamped to the text as it is now. */
	void SelectSpan(const FVerseCodeModelLineSpan& Span);

	/** Selects the next diagnostic of this file after the cursor, or the one before it; false when there is none. */
	bool GoToNextDiagnostic(bool bBackward);

	TSharedRef<ITableRow> OnGenerateDiagnosticRow(TSharedPtr<FDiagnosticRow> Row, const TSharedRef<STableViewBase>& OwnerTable);

	void OnDiagnosticClicked(TSharedPtr<FDiagnosticRow> Row);

	bool HasErrors() const;

	FText GetStatusText() const;

	EVisibility GetCompilingVisibility() const;

	EVisibility GetDiagnosticsVisibility() const;

	TSharedPtr<SVerseCodeEditorTextBox> TextBox;

	TSharedPtr<FVerseCodeEditorMarshaller> Marshaller;

	TSharedPtr<SListView<TSharedPtr<FDiagnosticRow>>> DiagnosticsList;

	TArray<TSharedPtr<FDiagnosticRow>> DiagnosticRows;

	TSharedPtr<FVerseSourceDocument> Document;

	/** Set while the text is replaced from code, whose change event is no edit to give the document. */
	bool bIsSettingText = false;

	FOnTextChanged OnTextChanged;
};

#undef UE_API
