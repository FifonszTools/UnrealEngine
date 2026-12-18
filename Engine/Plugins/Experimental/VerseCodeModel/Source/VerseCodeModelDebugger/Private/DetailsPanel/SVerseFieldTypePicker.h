// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Api/VerseCodeModelListing.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "Misc/EnumClassFlags.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseCodeModelValue;
class ITableRow;
class SSearchBox;
class STableViewBase;
class SWidget;
template <typename ItemType> class SListView;

/** The accent a value's kind is drawn in, shared by the type column and the picker. */
FSlateColor GetVerseTypeColor(const FVerseCodeModelValue& Value);

TSharedRef<SWidget> MakeVerseTypeSwatch(const FVerseCodeModelValue& Value);

/**
 * What the picker offers, and therefore what choosing an entry hands back.
 *
 * The two differ in more than the list: a member's type has to be instantiable and can be taken as an
 * array of itself, while a supertype is neither, so the modes also answer through different delegates.
 */
enum class EVerseTypePickerMode : uint8
{
	/** The literal types and every instantiable class, as a value of the type chosen. */
	FieldType = 0x1,
	/** Interfaces, as the Verse path of the one chosen. */
	Interface = 0x2,
	/**
	 * Classes a class may extend, as the Verse path of the one chosen. Structs are left out: nothing
	 * inherits one. Not to be combined with FieldType, whose classes answer a different question -
	 * construction rather than inheritance.
	 */
	Class = 0x4,

	/** What a class may name as a supertype: a class to extend or an interface to implement. */
	Supertype = Class | Interface,
	All = FieldType | Interface | Class
};

ENUM_CLASS_FLAGS(EVerseTypePickerMode);

/**
 * The listing a type picker searches, kept by what opens the picker so that it outlives each menu. An open listing is
 * what keeps the listings' shared index of the program (vce.CodeModel.EnableListingCache), so with one kept a menu
 * searches an index that is already there. One per mode, since the mode decides what is listed.
 */
struct FVerseTypePickerListing
{
	/** Null until a picker opens it, and while there is nothing to list. */
	TUniquePtr<FVerseCodeModelListing> Listing;

	/** The mode Listing was opened for. */
	EVerseTypePickerMode Mode = EVerseTypePickerMode::FieldType;

	/** Every class the code model knows, rather than only this project's. */
	bool bShowAllPaths = true;
};

/**
 * The type list behind the add button and the per-row type dropdown: the four literal types, then every
 * class the code model knows, each of which can be chosen as an array of it instead.
 *
 * The classes are a listing of the code model (FVerseCodeModel::Listings()), searched rather than browsed: a program
 * may hold a million of them. Before anything is typed the list is the types of the owning class's module; what is
 * typed goes into the listing's request, which hands back the first matches only. The rows are read over several
 * frames, the literal types showing at once, and follow the model by themselves. Verse access is asked only about
 * the rows drawn.
 */
class SVerseFieldTypePicker : public SCompoundWidget
{
public:
	/** Handed a value of the chosen type, which is what AddField and ChangeType both take. FieldType mode. */
	DECLARE_DELEGATE_OneParam(FOnTypeChosen, TSharedRef<FVerseCodeModelValue>);

	/** Handed the Verse path of the interface chosen. Interface mode. */
	DECLARE_DELEGATE_OneParam(FOnClassChosen, const UE::Core::FVersePath& /*VersePath*/);

	SLATE_BEGIN_ARGS(SVerseFieldTypePicker)
		: _Mode(EVerseTypePickerMode::FieldType)
		{}
		SLATE_ARGUMENT(EVerseTypePickerMode, Mode)

		/** Where the listing is kept between menus. Without one the picker keeps its own, read again by each menu. */
		SLATE_ARGUMENT(TSharedPtr<FVerseTypePickerListing>, KeptListing)

		SLATE_EVENT(FOnClassChosen, OnClassChosen)

		/**
		 * Kept out of the class list, and the root the narrowed list is taken from.
		 *
		 * A class cannot hold a member of its own type: the default would instantiate itself.
		 */
		SLATE_ARGUMENT(UE::Core::FVersePath, OwningClassVersePath)

		/** Left out of the list entirely: what the owning class already names as a supertype. */
		SLATE_ARGUMENT(TArray<UE::Core::FVersePath>, ExcludedVersePaths)

		/**
		 * When set, classes stay listed but disabled with this reason: what refuses them is the class
		 * being edited (a superclass already named, an interface open), not Verse access.
		 */
		SLATE_ARGUMENT(FText, ClassesDisabledReason)

		SLATE_EVENT(FOnTypeChosen, OnTypeChosen)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	enum class EEntryKind : uint8
	{
		Heading,
		Literal,
		/** A class to hold, chosen as a value. */
		Class,
		/** An interface to inherit, chosen as a Verse path. */
		Interface
	};

	struct FEntry
	{
		EEntryKind Kind = EEntryKind::Heading;

		FText Heading;

		/** What a literal entry is drawn from, and the prototype its value is copied from when chosen. */
		TSharedPtr<FVerseCodeModelValue> Prototype;

		UE::Core::FVersePath ClassVersePath;

		/** A literal's name. A class or an interface is drawn from its path. */
		FString Label;
	};

	void MakeLiteralEntries();

	/** Opens the listing of the classes, or asks it for them again as the mode and "show all Verse paths" now stand. */
	void UpdateListing();

	/**
	 * Why this entry cannot be chosen: the class being edited refuses it, or Verse access rules put it out of the
	 * owning class's reach. Empty when it can.
	 *
	 * Asked for the rows drawn and the one clicked, never for the whole list: on a large program the access checks
	 * cost more than reading the classes.
	 */
	FText FindDisabledReason(const FEntry& Entry) const;

	/** Takes the listing's rows as the class and interface sections, when they changed. */
	void HandleListingChanged();

	/** Rebuilds the visible list from Entries, dropping headings whose section filtered away. */
	void ApplyFilter();

	TSharedRef<ITableRow> OnGenerateRow(TSharedPtr<FEntry> Entry, const TSharedRef<STableViewBase>& OwnerTable);

	void OnEntryClicked(TSharedPtr<FEntry> Entry);

	void OnFilterTextChanged(const FText& NewText);

	ECheckBoxState GetShowAllPathsState() const;

	void OnShowAllPathsChanged(ECheckBoxState NewState);

	ECheckBoxState GetMakeArrayState() const;

	void OnMakeArrayChanged(ECheckBoxState NewState);

	FText GetCountText() const;

	/**
	 * Why the model refused this class, for the message line.
	 *
	 * Asked only about the class that was clicked: answering it needs the class extracted, which at this
	 * list's size is far too much work to do for every row up front.
	 */
	FText DescribeRefusal(const UE::Core::FVersePath& ClassVersePath) const;

	EVisibility GetRefusalVisibility() const;

	TSharedPtr<SListView<TSharedPtr<FEntry>>> ListView;

	TSharedPtr<SSearchBox> SearchBox;

	/**
	 * Never null once constructed. Its listing is null while there is no code model, and while only this project's
	 * classes are listed and it has no root Verse path.
	 */
	TSharedPtr<FVerseTypePickerListing> KeptListing;

	/** The listing's generation Entries was made from; INDEX_NONE while it was made from none. */
	int32 ShownGeneration = INDEX_NONE;

	/** How many of the listing's rows Entries was made from. */
	int32 ShownRowNum = 0;

	/** The heading and the literal types; empty unless the mode asks for field types. */
	TArray<TSharedPtr<FEntry>> LiteralEntries;

	/** LiteralEntries, then the listing's rows under a heading per section. */
	TArray<TSharedPtr<FEntry>> Entries;

	TArray<TSharedPtr<FEntry>> VisibleEntries;

	UE::Core::FVersePath OwningClassVersePath;

	TArray<UE::Core::FVersePath> ExcludedVersePaths;

	FText ClassesDisabledReason;

	FString Filter;

	/** Whether the listing was last asked for the owning class's module alone, as it is while nothing is typed. */
	bool bListsOwnModule = false;

	/** Shown under the list after a class the model will not instantiate was clicked. */
	FText Refusal;

	/** The chosen type is handed out as an empty array of it rather than as a value of it. */
	bool bMakeArray = false;

	FOnTypeChosen OnTypeChosen;

	FOnClassChosen OnClassChosen;

	EVerseTypePickerMode Mode = EVerseTypePickerMode::FieldType;
};
