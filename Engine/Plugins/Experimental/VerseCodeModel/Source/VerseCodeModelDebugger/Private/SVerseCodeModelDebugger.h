// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"
#include "VersePathHistory.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FUICommandList;

struct FSolBuildResults;

struct FVersePathEntry;

class SBox;
class SVerseClassView;
class SVerseCodeModelMemoryReport;
class SVerseModuleTree;
class SVerseModuleView;
class SVersePathPicker;
class SWidget;

/**
 * Root widget of the Verse Code Model Debugger tab: the Verse path picker across the top; under it the view of the
 * path picked, which hosts the outline of a module as its first panel; the code model's memory report as a footer.
 *
 * A class, struct or interface is shown as an SVerseClassView, the code panel beside the details panel; a module as
 * an SVerseModuleView. Picking a Verse path shows it, as do a row of the outline and a class link in the details
 * panel. Back and Forward buttons beside the picker step through the paths shown. The view left is discarded, with
 * any text edits it had not saved.
 *
 * The outline is of the module picked, or of the module around the class picked, and stays on that module while
 * what is shown is in it.
 */
class SVerseCodeModelDebugger : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseCodeModelDebugger) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVerseCodeModelDebugger() override;

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

private:
	/**
	 * Shows the module or the class at VersePath in place of the view shown; a module's own data member or function is
	 * shown by the view of its module. FilePath, for a module, is the file its text is scrolled to.
	 */
	void ShowPath(const UE::Core::FVersePath& VersePath, const FString& FilePath = FString());

	/**
	 * Has the outline follow what is shown: it moves to the module of VersePath when VersePath is outside the module
	 * outlined, or when bRootAtModule asks for it, and selects VersePath's row.
	 */
	void SyncModuleTree(const UE::Core::FVersePath& VersePath, bool bRootAtModule);

	/** Has the picker show VersePath as selected, without it broadcasting; the module of VersePath when that is a module's member. */
	void SelectInPicker(const UE::Core::FVersePath& VersePath);

	/** A row of the outline. FilePath is set for a file row, whose VersePath is the file's module. */
	void OnModuleTreePathPicked(const UE::Core::FVersePath& VersePath, const FString& FilePath);

	void OnVersePathSelected(const FVersePathEntry& Entry);

	/** A class link in the view shown: the picker follows, which a pick from the picker itself does not need. */
	void OnNavigateToClass(const UE::Core::FVersePath& VersePath);

	FReply OnBackClicked();
	FReply OnForwardClicked();

	/** Shows a class the history already holds: the picker follows and the history records nothing. */
	void ShowHistoryPath(const UE::Core::FVersePath& VersePath);

	bool CanGoBack() const;
	bool CanGoForward() const;

	FText GetBackToolTipText() const;
	FText GetForwardToolTipText() const;

	void OnSourceFileWritten(const FString& FilePath);

	void OnClassSourceSaved(const UE::Core::FVersePath& VersePath);
	void OnVerseBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults);

	/** Repopulates the picker. Driven by the code model rather than the build, so its data is ready. */
	void OnCodeModelChanged();

	FText GetStatusText() const;
	FText GetStatusToolTipText() const;

	/** Hidden rather than Collapsed, so the status bar's row keeps its height when there is nothing to say. */
	EVisibility GetStatusVisibility() const;

	TSharedPtr<SVersePathPicker> VersePathPicker;

	TSharedPtr<SVerseCodeModelMemoryReport> MemoryReport;

	/** Owned here and handed to each view as its module panel, so that what it has expanded outlives the view. */
	TSharedPtr<SVerseModuleTree> ModuleTree;

	/** Holds ClassView or ModuleView, or a hint while no path has been picked. */
	TSharedPtr<SBox> ClassViewBox;

	/** At most one of the two is set. */
	TSharedPtr<SVerseClassView> ClassView;
	TSharedPtr<SVerseModuleView> ModuleView;

	FVersePathHistory History;

	/** Undo and redo, mapped onto the editor's transaction buffer, which records the details panel's edits. */
	TSharedPtr<FUICommandList> CommandList;

	/** Source on disk has changed since the last successful Verse build. */
	bool bNeedsVerseCompile = false;

	FDelegateHandle OnBuildCompleteHandle;

	FDelegateHandle OnModelChangedHandle;

	FDelegateHandle OnClassSavedHandle;
	FDelegateHandle OnModuleSavedHandle;
};
