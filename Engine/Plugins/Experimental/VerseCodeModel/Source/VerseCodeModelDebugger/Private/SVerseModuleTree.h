// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseCodeModel;
class ITableRow;
class STableViewBase;
class SWidget;
template <typename ItemType> class STreeView;

enum class EVerseModuleTreeItemKind : uint8
{
	Module,
	Class,
	Struct,
	Interface,
	Field,
	Function,
	File
};

/** One row of the module tree. */
struct FVerseModuleTreeItem
{
	EVerseModuleTreeItemKind Kind = EVerseModuleTreeItemKind::Module;

	/** The path of what the row names; for a file, the path of the module the file belongs to. */
	UE::Core::FVersePath VersePath;

	/** For a file only. */
	FString FilePath;

	FText Label;

	/** The model holds an edit of it that no save wrote. Never set for a class, struct or interface: asking would extract it. */
	bool bIsModified = false;

	TArray<TSharedPtr<FVerseModuleTreeItem>> Children;
};

/** A row was picked. VersePath is the path of what it names; for a file row, FilePath names the file and VersePath its module. */
DECLARE_DELEGATE_TwoParams(FOnVerseModuleTreePathPicked, const UE::Core::FVersePath& /*VersePath*/, const FString& /*FilePath*/);

/**
 * The outline of one module as the code model has it: its submodules, each with an outline of its own, its classes,
 * structs and interfaces, its own data members and functions, and the files it is spread over.
 *
 * Built from paths and from the modules' own members, so showing it extracts no class. Rebuilt when the model or
 * its program changes, after a save, and after an edit made in an edit scope; an edit of a module's members made
 * outside one raises no event, which is what the refresh button is for.
 */
class SVerseModuleTree : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseModuleTree) {}
		SLATE_EVENT(FOnVerseModuleTreePathPicked, OnPathPicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVerseModuleTree() override;

	/** Outlines the module at InVersePath. An invalid path empties the tree. */
	void SetRootModule(const UE::Core::FVersePath& InVersePath);

	const UE::Core::FVersePath& GetRootModule() const;

	/** Rebuilds the rows, keeping what was expanded and selected where it is still there. */
	void Refresh();

	/** Selects the row of the definition at InVersePath without broadcasting; clears the selection when there is none. */
	void SelectVersePath(const UE::Core::FVersePath& InVersePath);

private:
	using FItemPtr = TSharedPtr<FVerseModuleTreeItem>;

	FItemPtr MakeModuleItem(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath) const;

	/** What tells a row from every other, across rebuilds. */
	static FString MakeItemKey(const FVerseModuleTreeItem& Item);

	/** The rows from From down to the first one Predicate accepts, that one last. False, and nothing added, when there is none. */
	static bool FindItemChain(const FItemPtr& From, TFunctionRef<bool(const FVerseModuleTreeItem&)> Predicate, TArray<FItemPtr>& OutChain);

	TSharedRef<ITableRow> OnGenerateRow(FItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable);
	void OnGetChildren(FItemPtr Item, TArray<FItemPtr>& OutChildren);
	void OnSelectionChanged(FItemPtr Item, ESelectInfo::Type SelectInfo);

	/** The menu of a file row; null, so no menu, for any other row. */
	TSharedPtr<SWidget> OnContextMenuOpening();

	void OnVersePathSaved(const UE::Core::FVersePath& VersePath);

	/** A class or a module was edited: the rows are rebuilt once on the next frame, however many an action announces. */
	void OnVersePathEdited(const UE::Core::FVersePath& VersePath);
	FReply OnRefreshClicked();
	FText GetRootText() const;

	UE::Core::FVersePath RootVersePath;

	/** The root module's row alone, or nothing. */
	TArray<FItemPtr> RootItems;

	TSharedPtr<STreeView<FItemPtr>> TreeView;

	FOnVerseModuleTreePathPicked OnPathPicked;

	/** Set while a rebuild waits for its frame. */
	FTSTicker::FDelegateHandle PendingRefreshHandle;
};

namespace UE::VerseCodeModelDebugger
{

/**
 * The toggle that shows and hides the module panel, for the toggle row of a view hosting it. The choice is one for
 * the whole debugger: it is kept across the views made for each path shown.
 */
TSharedRef<SWidget> MakeModulePanelToggle();

/** ModulePanel in the frame of a view's panels, collapsed while the module panel is hidden. */
TSharedRef<SWidget> MakeModulePanelFrame(const TSharedRef<SWidget>& ModulePanel);

} // namespace UE::VerseCodeModelDebugger
