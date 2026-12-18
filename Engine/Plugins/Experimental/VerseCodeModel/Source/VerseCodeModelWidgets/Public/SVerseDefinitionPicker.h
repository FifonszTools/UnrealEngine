// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelListing.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Misc/Optional.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class ITableRow;
class SSearchBox;
class STableViewBase;
class SWidget;
template <typename ItemType> class SListView;

/** One line of an SVerseDefinitionPicker: a definition to choose, or the heading of the section after it. */
struct FVerseDefinitionPickerEntry
{
	/** Unset for a heading. */
	UE::Core::FVersePath VersePath;

	/** The simple name, or the heading's text. */
	FString Label;

	/** Shown beside the name, so definitions sharing a simple name can be told apart. */
	FString Detail;

	/** Why choosing it would be refused; empty when it would not. */
	FText DisabledReason;

	/** Swatch drawn before the label when set. */
	TOptional<FLinearColor> Color;

	bool IsHeading() const { return !VersePath.IsValid(); }
};

/**
 * A searchable list of definitions, disabled with the reason where one cannot be chosen, plus an entry for a full Verse
 * path typed into the search. The owner supplies the checks, which depend on the slot being filled, and the entries
 * it can enumerate at once. The picker can add a section of its own after those: the modules or classes of a listing
 * of the code model (FVerseCodeModel::Listings()), read and checked over several frames, which follows the model.
 */
class SVerseDefinitionPicker : public SCompoundWidget
{
public:
	/**
	 * Fills OutEntries in display order, headings included, with what the owner lists by itself: called when the picker
	 * opens and when "show all Verse paths" changes, so it has to be quick. bShowAllPaths asks for every path rather
	 * than this project's.
	 */
	DECLARE_DELEGATE_TwoParams(FOnGatherEntries, bool /*bShowAllPaths*/, TArray<FVerseDefinitionPickerEntry>& /*OutEntries*/);

	/** Why a Verse path typed into the search box cannot be chosen; empty when it can. */
	DECLARE_DELEGATE_RetVal_OneParam(FText, FOnCheckTypedPath, const UE::Core::FVersePath& /*VersePath*/);

	/**
	 * Why a definition of the listed section cannot be chosen; empty when it can. Asked of each one as the section is
	 * read, a few per frame, and again after the model changes.
	 */
	DECLARE_DELEGATE_RetVal_OneParam(FText, FOnCheckListedPath, const UE::Core::FVersePath& /*VersePath*/);

	DECLARE_DELEGATE_OneParam(FOnDefinitionChosen, const UE::Core::FVersePath& /*VersePath*/);

	SLATE_BEGIN_ARGS(SVerseDefinitionPicker)
		: _ListedKinds(EVerseCodeModelListingKinds::None)
		{}
		SLATE_EVENT(FOnGatherEntries, OnGatherEntries)

		/** The kinds of the listed section, which comes after the owner's entries. None for no such section. */
		SLATE_ARGUMENT(EVerseCodeModelListingKinds, ListedKinds)

		SLATE_ARGUMENT(FText, ListedHeading)

		/** What the listed section is limited to while only this project's paths show; none lists nothing then. */
		SLATE_ATTRIBUTE(TArray<UE::Core::FVersePath>, ProjectRootVersePaths)

		SLATE_EVENT(FOnCheckListedPath, OnCheckListedPath)
		SLATE_EVENT(FOnCheckTypedPath, OnCheckTypedPath)
		SLATE_EVENT(FOnDefinitionChosen, OnDefinitionChosen)
		/** Owner's options, drawn in the footer before Show all Verse paths. */
		SLATE_NAMED_SLOT(FArguments, ExtraOptions)
	SLATE_END_ARGS()

	VERSECODEMODELWIDGETS_API void Construct(const FArguments& InArgs);

private:
	/** Asks the owner for its entries and the listing for the listed section, as "show all Verse paths" now stands. */
	void PopulateEntries();

	/** Opens the listing of the listed section, or asks it for its rows again. */
	void UpdateListing();

	void HandleListingChanged();

	/** Makes Entries from the owner's entries and the listing's rows. */
	void RebuildEntries();

	/** Drops headings whose section filtered away, and offers the typed path when no entry has it. */
	void ApplyFilter();

	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FVerseDefinitionPickerEntry> Entry, const TSharedRef<STableViewBase>& OwnerTable);

	void OnEntryClicked(TSharedPtr<FVerseDefinitionPickerEntry> Entry);

	void OnFilterTextChanged(const FText& NewText);

	ECheckBoxState GetShowAllPathsState() const;

	void OnShowAllPathsChanged(ECheckBoxState NewState);

	ECheckBoxState GetShowInaccessibleState() const;

	void OnShowInaccessibleChanged(ECheckBoxState NewState);

	FText GetCountText() const;

	TSharedPtr<SListView<TSharedPtr<FVerseDefinitionPickerEntry>>> ListView;

	TSharedPtr<SSearchBox> SearchBox;

	/** Null with no listed section, with no code model, and while only this project's paths are listed and it has no root Verse path. */
	TUniquePtr<FVerseCodeModelListing> Listing;

	/** The listing's generation Entries was made from; INDEX_NONE while it was made from none. */
	int32 ShownGeneration = INDEX_NONE;

	/** Why a row of the listing cannot be chosen, as OnCheckListedPath last answered. */
	TMap<UE::Core::FVersePath, FText> ListedDisabledReasons;

	TArray<TSharedPtr<FVerseDefinitionPickerEntry>> OwnerEntries;

	/** OwnerEntries, then the listing's rows under ListedHeading. */
	TArray<TSharedPtr<FVerseDefinitionPickerEntry>> Entries;

	TArray<TSharedPtr<FVerseDefinitionPickerEntry>> VisibleEntries;

	FString Filter;

	/** Shown under the list after a disabled entry was clicked. */
	FText Refusal;

	bool bShowAllPaths = false;

	bool bShowInaccessible = true;

	EVerseCodeModelListingKinds ListedKinds = EVerseCodeModelListingKinds::None;

	FText ListedHeading;

	TAttribute<TArray<UE::Core::FVersePath>> ProjectRootVersePaths;

	FOnGatherEntries OnGatherEntries;

	FOnCheckListedPath OnCheckListedPath;

	FOnCheckTypedPath OnCheckTypedPath;

	FOnDefinitionChosen OnDefinitionChosen;
};
