// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelListing.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Types/SlateEnums.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Types/VerseCodeModelPath.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class ITableRow;
class SComboButton;
class SSearchBox;
class STableViewBase;
class SWidget;
struct FGeometry;
struct FKeyEvent;
struct FPointerEvent;
template <typename ItemType> class SListView;

/** One Verse path the picker lists: a module, a class, a struct or an interface. */
struct FVersePathEntry
{
	/** E.g. "/Publisher.com/Project/Module/thing". */
	UE::Core::FVersePath VersePath;

	/** Module, Class, Struct or Interface. */
	EVersePathKind Kind = EVersePathKind::Unknown;
};

/**
 * Dropdown of the modules, classes, structs and interfaces the code model knows, listed by Verse path: those under
 * the current Verse project's root Verse paths, or all of them. The dropdown holds a search box and, beside it, the
 * choice between the two; under them, one toggle per kind listed.
 *
 * The list is a listing of the code model (FVerseCodeModel::Listings()): it is read over several frames, follows the
 * model by itself, and no module or class node is made for it. The search and the kind toggles are part of what the
 * listing is asked, so each change reads again; until the new rows come the list shown is the one of the read before,
 * empty the first time.
 *
 * The list holds a page of the listing's rows, and a page more each time it is scrolled to its end: an entry is never
 * made for a row the user has not scrolled to.
 */
class SVersePathPicker : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVersePathPicker) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/**
	 * Asks for the Verse paths as the project's root Verse paths, the search and the kind toggles now scope them, which
	 * reads them again only when one of those changed: the listing follows edits and builds by itself. The selection
	 * is kept, and dropped when new rows come if the model no longer has it.
	 */
	void Refresh();

	/**
	 * Selects InVersePath without broadcasting, listed yet or not: the code model is asked what it names.
	 * Enables "show all Verse paths" when the path is outside the project.
	 * @return False when the path names no module, class, struct or interface, leaving the selection alone.
	 */
	bool TrySelectVersePath(const UE::Core::FVersePath& InVersePath);

	/** The Verse path selected; invalid while none is. */
	UE::Core::FVersePath GetSelectedVersePath() const;

	/**
	 * Broadcast when the user picks a Verse path.
	 */
	DECLARE_DELEGATE_OneParam(FOnVersePathSelected, const FVersePathEntry& /*Entry*/);
	void SetOnVersePathSelected(FOnVersePathSelected InDelegate);

	/** A right click offers to copy the selected Verse path. */
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
	void CopySelectedVersePath() const;

	/** Takes the first page of the listing's rows as the list shown when the rows were replaced, and adds to it when rows were added. */
	void HandleListingChanged();

	/** Makes the entries of the rows the list should hold and does not: those up to WantedRowNum that the listing has. */
	void AddEntries();

	/** Has the list hold a page more of the listing's rows. */
	void ShowMoreRows();

	void OnListScrolled(double ScrollOffset);

	static EVerseCodeModelListingKinds ToListingKinds(EVersePathKind Kind);

	/** Module, Class, Struct or Interface as the model has VersePath; Unknown for anything the picker does not list. */
	static EVersePathKind FindListedKind(const UE::Core::FVersePath& VersePath);

	bool IsReading() const;

	/** Whether the listing is asked for VersePath: any path when it lists all of them, else one at or under a project root. */
	bool IsInListingScope(const UE::Core::FVersePath& VersePath) const;

	/** The entry of the list shown at InVersePath; null when there is none. */
	TSharedPtr<FVersePathEntry> FindEntry(const UE::Core::FVersePath& InVersePath) const;

	/** Highlights the first entry while there is a filter, else the selected entry when the list holds it. */
	void UpdateHighlight();

	/** Closes the dropdown. An entry other than the selected one becomes the selection and is broadcast. */
	void PickEntry(const TSharedPtr<FVersePathEntry>& Entry);

	TSharedPtr<FVersePathEntry> GetHighlightedEntry() const;

	/** Null clears the highlight. */
	void HighlightEntry(const TSharedPtr<FVersePathEntry>& Entry);

	/** Highlights the entry Offset rows from the highlighted one, stopping at either end of the list. */
	void MoveHighlight(int32 Offset);

	void OnMenuOpenChanged(bool bIsOpen);

	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FVersePathEntry> Entry, const TSharedRef<STableViewBase>& OwnerTable);
	void OnEntryClicked(TSharedPtr<FVersePathEntry> Entry);

	void OnFilterTextChanged(const FText& NewText);
	void OnFilterTextCommitted(const FText& NewText, ETextCommit::Type CommitType);

	FReply OnSearchBoxKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent);
	FReply OnListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent);

	ECheckBoxState GetShowAllPathsState() const;
	void OnShowAllPathsChanged(ECheckBoxState NewState);

	TSharedRef<SWidget> MakeKindToggle(EVersePathKind Kind, const FText& Label);
	ECheckBoxState GetKindState(EVersePathKind Kind) const;
	void OnKindChanged(ECheckBoxState NewState, EVersePathKind Kind);

	FText GetSelectedPathText() const;

	EVisibility GetReadingStatusVisibility() const;

	FText GetReadingStatusText() const;

	TOptional<float> GetReadingFraction() const;

	FText GetCountText() const;

	EVisibility GetShowMoreVisibility() const;

	TSharedPtr<SComboButton> ComboButton;

	TSharedPtr<SSearchBox> SearchBox;

	/** Its selection is the highlight the arrow keys move and Enter picks, not the picker's selection. */
	TSharedPtr<SListView<TSharedPtr<FVersePathEntry>>> ListView;

	/** Null while there is no code model, and while only this project's paths are listed and it has no root Verse path. */
	TUniquePtr<FVerseCodeModelListing> Listing;

	/** The listing's generation VersePaths was made from; INDEX_NONE while it was made from none. */
	int32 ShownGeneration = INDEX_NONE;

	/** The list shown: one entry per row of the listing at ShownGeneration, in the rows' order, for its first rows only. */
	TArray<TSharedPtr<FVersePathEntry>> VersePaths;

	/** How many of the listing's rows the list should hold: a page, and a page more each time the user asks. */
	int32 WantedRowNum = 0;

	/** What the listing was last asked. */
	FVerseCodeModelListingRequest ListedRequest;

	/** One of VersePaths, or an entry of its own for a path selected while the list does not hold it. */
	TSharedPtr<FVersePathEntry> SelectedVersePath;

	/** The project's roots as the listing was last asked with them; empty while bShowAllPaths. */
	TArray<UE::Core::FVersePath> ListedRootVersePaths;

	FString Filter;

	/** Off: only this project's paths. On: every class the code model knows, engine API included, and the modules above them. */
	bool bShowAllPaths = false;

	/** The kinds the user turned off. The selected entry stays selected when its kind is. */
	TSet<EVersePathKind> HiddenKinds;

	FOnVersePathSelected OnVersePathSelected;
};
