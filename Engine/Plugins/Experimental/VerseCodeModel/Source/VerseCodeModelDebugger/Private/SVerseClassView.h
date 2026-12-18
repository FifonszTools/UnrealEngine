// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Internationalization/Text.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SBorder;
class SHorizontalBox;
class SSplitter;
class SVerseCodePanel;
class SVerseDetailsPanel;

/**
 * A view into a class via a verse path: the code panel and the details panel, with the widget of every
 * class view extension claiming the class laid out before them and the module panel, when one is given, before
 * those, under a row of toggles that show and hide each panel.
 */
class SVerseClassView : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseClassView) {}
		/** Verse path of the class to show. */
		SLATE_ARGUMENT(UE::Core::FVersePath, VersePath)

		/** Laid out as the first panel. The view only hosts it: its owner keeps it across the views it makes. */
		SLATE_ARGUMENT(TSharedPtr<SWidget>, ModulePanel)

		/** Asked to show another class in place of this view. Unbound means class links do nothing. */
		SLATE_EVENT(FOnNavigateToVerseClass, OnNavigateToClass)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVerseClassView() override;

private:
	/** A class link in the details panel or in an extension's widget. Asks first when the text view holds unsaved edits, which the view shown next will not have. */
	void OnNavigateToClass(const UE::Core::FVersePath& InVersePath);

	/** The view is keyed by the path of the class it shows, which names no class once that class is renamed. */
	void OnClassRenamed(const UE::Core::FVersePath& InOldVersePath, const UE::Core::FVersePath& InNewVersePath);

	/** Asks to show the class where a rename left it. On the tick after the rename: the action that renamed is whole by then, or put back. */
	void FollowRename();

	void OnVerseFileSaved(const FString& InFilePath, bool bWasReadByModel);

	/** The details panel wrote the class's source file, so the loaded classes no longer match it. */
	void OnClassSaved(const UE::Core::FVersePath& InVersePath);

	/**
	 * Gate on a details-panel save. False cancels it.
	 *
	 * A save there of text the code model reads goes through the file's document, which writes the text with the
	 * model's edits. Text the model does not read, which does not compile say, would be written over by the file
	 * regenerated from the last compiled syntax tree: the user is the only one who can choose which edit to keep.
	 */
	bool ConfirmDetailsSave(const UE::Core::FVersePath& InVersePath);

	/** A view - this one included - wrote a file; if it is this view's file, the text view may no longer match the disk. */
	void OnAnySourceFileWritten(const FString& InFilePath);

	/** The code model wrote a class's file, from this editor or from a script; same handling as a view's write. */
	void OnClassSourceSaved(const UE::Core::FVersePath& InVersePath);

	/** A script edited the class in memory; the details rows are built from the model, so rebuild them. */
	void OnClassEdited(const UE::Core::FVersePath& InVersePath);

	void OnCodeModelChanged();

	/** An undo or redo put a class back. Only the model changed: the details are rebuilt, and the editing state and the extensions looked at again. */
	void OnTransactionHistoryApplied();

	/**
	 * Puts the widget of every extension claiming the class in front of the default panels.
	 *
	 * Asked again after each Verse build, each edit of a class of the file and each undo or redo, since any of
	 * them can give the class a supertype or take one away. A widget whose extension still claims the class is
	 * kept, so its own state survives. The widget of a hidden panel is not made.
	 */
	void RefreshExtensions();

	FVerseClassViewExtensionArgs MakeExtensionArgs();

	/** Rebuilds the toggle row: one toggle per panel in the order they are laid out, Extensions being those shown. */
	void RefreshPanelToggles(const TArray<FVerseClassViewExtension>& Extensions);

	EVisibility GetPanelVisibility(FName PanelName) const;

	/** The user showed or hid the panel: an extension's widget is let go while its panel is hidden. */
	void OnPanelToggled(FName PanelName);

	/**
	 * Scrolls the text view to the class's declaration, which a file of several classes, a state machine's for one,
	 * does not show from the top. By the last build's parse, else by the declaration line found in the text.
	 */
	void RevealClassDeclaration();

	/** Whether the class at InVersePath is declared in the file this view shows. */
	bool IsInThisFile(const UE::Core::FVersePath& InVersePath) const;

	/**
	 * With compile-as-you-type, both sides edit the file through its text: typed text that compiles is adopted by the
	 * model, and a model edit is written into the text by the file's document, which compiles it back in. The model's
	 * edits are locked only while the text does not compile, with the compiler's message as the reason. Without it, or
	 * for a file that cannot be edited as text, one side at a time owns the file: the model's unsaved edits turn the
	 * text view into a read-only preview of what Save writes, and the text view's unsaved edits, or a text write no
	 * build has seen, lock the edits of the model.
	 */
	void RefreshEditingState();

	bool AreStructuralEditsLocked() const;

	FText GetStructuralLockReason() const;

	/** Whether the text saved to the file is what the model reads before any build: the model adopted it. */
	bool IsSavedTextReadByModel() const;

	/** Computes the lock and its reason, and hands them to the details panel and the extensions. */
	void RefreshLock();

	bool IsLocked() const;

	FText GetLockReason() const;

	void OnProgramChanged();

	UE::Core::FVersePath VersePath;

	/** Where the class shown is now: VersePath until a rename moves it. */
	UE::Core::FVersePath CurrentVersePath;

	FTSTicker::FDelegateHandle PendingFollowHandle;

	/** The view asked for another class to be shown and is being replaced: it does not ask again after a rename. */
	bool bIsBeingReplaced = false;

	FOnNavigateToVerseClass NavigateToClassDelegate;

	/** The class's source file, which is what both panels write. */
	FString FilePath;

	TSharedPtr<SHorizontalBox> PanelToggles;

	/** Null when the view was given none. */
	TSharedPtr<SWidget> ModulePanel;

	/** One slot per panel, in the order of the toggles: the module panel when there is one, the extensions, the code panel, the details panel. */
	TSharedPtr<SSplitter> Splitter;

	TSharedPtr<SVerseCodePanel> VerseCodePanel;

	TSharedPtr<SVerseDetailsPanel> VerseDetailsPanel;

	bool bIsLocked = false;

	FText LockReason;

	/** An extension claiming the class, and its place in the splitter. */
	struct FExtensionSlot
	{
		FName Name;

		/** Null while the panel is hidden: the widget is made when the panel is shown and let go when it is hidden. */
		TSharedPtr<SWidget> Widget;

		TSharedPtr<SBorder> Frame;
	};

	/** The extensions shown, in slot order: they follow the module panel's slot, when there is one. */
	TArray<FExtensionSlot> ExtensionSlots;
};
