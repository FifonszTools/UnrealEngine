// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseSourceDocument;
class SVerseCodeEditor;

/**
 * Shows a Verse source file as monospaced text, titled with the file name, with a Save button.
 *
 * A file that can be written is shown through its document (UVerseSourceDocumentSubsystem), which holds the text,
 * compiles what is typed and saves it: the text typed here is every other view's of the file too, and outlives this
 * widget until saved. Source without a file is shown read-only.
 */
class SVerseTextEditor : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseTextEditor) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual ~SVerseTextEditor() override;

	/**
	 * Displays the source of a file: its document's text when the file can be written, InSourceText otherwise.
	 *
	 * @param InFilePath	Where Save writes. Empty clears the editor.
	 * @param InSourceText	The compiler's snippet rather than the contents of a file: what is shown for source that
	 *						cannot be edited. Empty with a non-empty path means the snippet had no text.
	 * @param bInIsEditable	False for source with no file behind it - Save is hidden.
	 */
	void SetVerseSource(const FString& InFilePath, const FString& InSourceText, bool bInIsEditable);

	/**
	 * Re-reads the current file from disk, discarding any unsaved edits: the document's too, and so every view's.
	 */
	void ReloadFromDisk();

	/** Scrolls the buffer to the location, zero-based, without taking focus. */
	void RevealLocation(int32 Line, int32 Column);

	/** Broadcast after the buffer is written to disk, with whether the code model read the buffer before it was (IsTextReadByModel). */
	DECLARE_DELEGATE_TwoParams(FOnVerseFileSaved, const FString& /*FilePath*/, bool /*bWasReadByModel*/);
	void SetOnVerseFileSaved(FOnVerseFileSaved InDelegate);

	/** Whether the buffer holds edits that are not on disk, and so would be lost by a write from elsewhere. */
	bool HasUnsavedEdits() const;

	/**
	 * Whether the buffer holds edits that go with this view: those of source shown without a document. A document
	 * keeps its unsaved text, which the next view of its file shows.
	 */
	bool HasUnsavedEditsOutsideDocument() const;

	/** Whether the buffer is a document's text, which takes the code model's edits as they are made. False for a file that is not on disk yet. */
	bool HasDocument() const;

	/** Fired when HasUnsavedEdits changes. */
	DECLARE_DELEGATE(FOnUnsavedEditsChanged);
	void SetOnUnsavedEditsChanged(FOnUnsavedEditsChanged InDelegate);

	/**
	 * Shows InText read-only in place of the file: what the code model would write for it. The file is shown again by
	 * ClearModelPreview. The document keeps its text meanwhile.
	 */
	void SetModelPreview(const FString& InText, const FText& InNotice);

	/** Back to the file. Nothing happens when no preview is shown. */
	void ClearModelPreview();

	/** A line under the title saying why the buffer is what it is. Empty hides it. */
	void SetNotice(const FText& InNotice);

	/**
	 * Whether the code model reads the file as the buffer has it: the buffer is the file's text, or its edits compiled
	 * and the model adopted them, or the model wrote it from its own edits. What lets the code model be edited beside
	 * the text.
	 */
	bool IsTextReadByModel() const;

	/** Why IsTextReadByModel is false, in the compiler's words when a compile failed; empty when it is true. */
	FText GetTextProblem() const;

	/** Fired after every edit of the text, every compile of it and every save: what IsTextReadByModel answers may have changed. */
	DECLARE_DELEGATE(FOnTextStateChanged);
	void SetOnTextStateChanged(FOnTextStateChanged InDelegate);

private:
	FText GetTitleText() const;
	FText GetMessageText() const;
	EVisibility GetTitleVisibility() const;
	EVisibility GetTextBoxVisibility() const;
	EVisibility GetMessageVisibility() const;
	EVisibility GetSaveButtonVisibility() const;

	/** Bound as an attribute so the text box follows bIsEditable without being rebuilt. */
	bool IsReadOnly() const;

	EVisibility GetReadOnlyPillVisibility() const;
	FText GetNoticeText() const;
	EVisibility GetNoticeVisibility() const;
	/** The one place the flag changes, so the change is announced. */
	void SetUnsavedEdits(bool bInHasUnsavedEdits);
	FText GetReadOnlyToolTipText() const;

	/**
	 * Source without a document is still compared with what was loaded. The view is read-only then, so only a test types
	 * into it, except when the file may be edited and could not be read: what is typed there goes with the view.
	 */
	void OnTextChanged(const FText& InText);
	FReply OnSaveClicked();
	FReply OnCopyFilePathClicked();

	/** Alt+Enter in the text box: a save only when the Save button would be offered. */
	void OnSaveRequested();

	/** False when the file changed under us and the user declined to overwrite it. */
	bool ConfirmOverwriteIfChangedOnDisk() const;

	/** Shows the file in the code editor: its document, or ContentsOnDisk for source without one. */
	void ShowFile();

	void ReleaseDocument();

	void OnDocumentStateChanged();

	TSharedPtr<SVerseCodeEditor> CodeEditor;

	/** The file's document; null for source that cannot be edited, and when the file could not be read. */
	TSharedPtr<FVerseSourceDocument> Document;

	FString FilePath;

	/**
	 * What is shown for source without a document: the compiler's snippet, or the file as last read, with line endings
	 * normalized to the form the text layout hands back.
	 */
	FString ContentsOnDisk;

	/** Set when the file could not be read; shown in place of the text box. */
	FText LoadError;

	/** Whether the document holds text the file does not. Surfaced as an asterisk on the title. */
	bool bHasUnsavedEdits = false;

	/** Whether the displayed source is backed by a file that can be written. */
	bool bIsEditable = false;

	FOnVerseFileSaved OnVerseFileSaved;

	FOnUnsavedEditsChanged OnUnsavedEditsChanged;

	FOnTextStateChanged OnTextStateChanged;

	FText Notice;

	/** Whether the text box shows the code model's rendering of the file rather than the file. Read-only while it does. */
	bool bIsModelPreview = false;

	/** The load error the preview hid, put back when the preview clears. */
	FText LoadErrorBeforePreview;
};
