// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Misc/EnumClassFlags.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SMultiLineEditableTextBox;
class SVerseTextEditor;
class SWidgetSwitcher;

/** Which view the middle panel is showing. */
enum class EVerseCodeTab : uint8
{
	Text,
	Ast,
	Vst,
	Model
};

/** The tree views whose text is older than the Verse path or the program they are printed from. */
enum class EVerseCodeStaleTrees : uint8
{
	None = 0,
	Ast = 1 << 0,
	Vst = 1 << 1,
	Model = 1 << 2,
	All = Ast | Vst | Model
};
ENUM_CLASS_FLAGS(EVerseCodeStaleTrees);

/**
 * The views of one Verse definition: its source text, its AST, its VST, and the code model's tree of its function bodies.
 *
 * Only the text view is editable: a tree view is printed again when it is shown after a selection or a build, and
 * nothing writes them back.
 */
class SVerseCodePanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseCodePanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Loads every view for a Verse path. An empty path clears them. */
	void SetVersePath(const UE::Core::FVersePath& InVersePath, const FString& InFilePath);

	/**
	 * Re-reads the text view from disk, discarding any unsaved edits in it.
	 *
	 * Only the text view: the AST and VST come from the compiled program, so a write does not change them.
	 * Call after something else rewrote the file - see ReloadTrees for the other half.
	 */
	void ReloadSourceText();

	/** Scrolls the text view to the location, zero-based, without taking focus. */
	void RevealLocation(int32 Line, int32 Column);

	/**
	 * Has the AST, VST and Model views printed again for the current Verse path: the one that is shown now, and each of
	 * the others when its tab is next opened. Printing them is not free, and a model change comes with every adoption.
	 */
	void ReloadTrees();

	/** Broadcast after the text view writes its buffer to disk: see SVerseTextEditor::FOnVerseFileSaved. */
	DECLARE_DELEGATE_TwoParams(FOnVerseFileSaved, const FString& /*FilePath*/, bool /*bWasReadByModel*/);
	void SetOnVerseFileSaved(FOnVerseFileSaved InDelegate);

	/** Whether the text view holds edits that are not on disk, and so would be lost by a write from elsewhere. */
	bool HasUnsavedTextEdits() const;

	/** See SVerseTextEditor::HasUnsavedEditsOutsideDocument. */
	bool HasUnsavedTextEditsOutsideDocument() const;

	/** See SVerseTextEditor::HasDocument. */
	bool HasTextDocument() const;

	/** Fired when HasUnsavedTextEdits changes. */
	DECLARE_DELEGATE(FOnUnsavedEditsChanged);
	void SetOnUnsavedEditsChanged(FOnUnsavedEditsChanged InDelegate);

	/** The text view shows InText, the code model's rendering of the file, read-only, until ClearModelPreview. */
	void SetModelPreview(const FString& InText, const FText& InNotice);

	void ClearModelPreview();

	/** A line under the text view's title. Empty hides it. */
	void SetNotice(const FText& InNotice);

	/** See SVerseTextEditor::IsTextReadByModel. */
	bool IsTextReadByModel() const;

	/** See SVerseTextEditor::GetTextProblem. */
	FText GetTextProblem() const;

	/** See SVerseTextEditor::SetOnTextStateChanged. */
	DECLARE_DELEGATE(FOnTextStateChanged);
	void SetOnTextStateChanged(FOnTextStateChanged InDelegate);

private:
	/** A tree view: read-only, monospaced, scrollable so long dumps can be inspected and copied. */
	TSharedRef<SMultiLineEditableTextBox> MakeTreeView(TSharedPtr<SMultiLineEditableTextBox>& OutTextBox);

	EVerseCodeTab GetActiveTab() const;
	int32 GetActiveTabIndex() const;
	void OnTabChanged(EVerseCodeTab NewTab);

	/** Prints the view of the active tab if it was not printed since the last ReloadTrees. */
	void ReloadShownTree();

	TSharedPtr<SWidgetSwitcher> ViewSwitcher;

	/** Verse path the views were loaded for. Kept so the trees can be reprinted without reselecting. */
	UE::Core::FVersePath VersePath;

	TSharedPtr<SVerseTextEditor> TextEditor;

	TSharedPtr<SMultiLineEditableTextBox> AstTextBox;

	TSharedPtr<SMultiLineEditableTextBox> VstTextBox;

	TSharedPtr<SMultiLineEditableTextBox> ModelTextBox;

	EVerseCodeTab ActiveTab = EVerseCodeTab::Text;

	EVerseCodeStaleTrees StaleTrees = EVerseCodeStaleTrees::All;
};
