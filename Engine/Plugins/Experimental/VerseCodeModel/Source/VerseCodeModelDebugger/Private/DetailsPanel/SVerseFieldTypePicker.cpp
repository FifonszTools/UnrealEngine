// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseFieldTypePicker.h"

#include "Api/VerseCodeModelListing.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseProjectPaths.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

FSlateColor GetVerseTypeColor(const FVerseCodeModelValue& Value)
{
	if (Value.IsA<FVerseCodeModelLogicValue>())
	{
		return FStyleColors::AccentRed;
	}

	if (Value.IsA<FVerseCodeModelIntValue>() || Value.IsA<FVerseCodeModelRationalValue>())
	{
		return FStyleColors::AccentBlue;
	}

	if (Value.IsA<FVerseCodeModelFloatValue>())
	{
		return FStyleColors::AccentGreen;
	}

	if (Value.IsA<FVerseCodeModelStringValue>() || Value.IsA<FVerseCodeModelChar8Value>() || Value.IsA<FVerseCodeModelChar32Value>())
	{
		return FStyleColors::AccentPurple;
	}

	if (Value.IsA<FVerseCodeModelArchetypeValue>())
	{
		return FStyleColors::AccentOrange;
	}

	if (Value.IsA<FVerseCodeModelAssetValue>())
	{
		return FStyleColors::AccentYellow;
	}

	if (Value.IsA<FVerseCodeModelReferenceValue>())
	{
		return FStyleColors::AccentPink;
	}

	return FStyleColors::AccentGray;
}

TSharedRef<SWidget> MakeVerseTypeSwatch(const FVerseCodeModelValue& Value)
{
	return SNew(SImage)
		.Image(FAppStyle::GetBrush(Value.IsA<FVerseCodeModelArrayValue>() ? "Kismet.VariableList.ArrayTypeIcon" : "Kismet.VariableList.TypeIcon"))
		.ColorAndOpacity(GetVerseTypeColor(Value))
		.DesiredSizeOverride(FVector2D(12.0f, 12.0f));
}

namespace SVerseFieldTypePickerPrivate
{
	/** The path without its last step: the module a class is declared in. */
	static FString GetModulePath(const UE::Core::FVersePath& VersePath)
	{
		return GetVersePathParent(VersePath).ToString();
	}

	static FString GetSimpleName(const UE::Core::FVersePath& VersePath)
	{
		return GetVersePathLeaf(VersePath);
	}

	/**
	 * Choice: more rows than anyone reads before typing another letter, and few enough that making an entry for each
	 * costs nothing on any program.
	 */
	static constexpr int32 MaxListedNum = 200;
}

void SVerseFieldTypePicker::Construct(const FArguments& InArgs)
{
	OwningClassVersePath = InArgs._OwningClassVersePath;
	ExcludedVersePaths = InArgs._ExcludedVersePaths;
	ClassesDisabledReason = InArgs._ClassesDisabledReason;
	OnTypeChosen = InArgs._OnTypeChosen;
	OnClassChosen = InArgs._OnClassChosen;
	Mode = InArgs._Mode;
	KeptListing = InArgs._KeptListing;
	if (!KeptListing.IsValid())
	{
		KeptListing = MakeShared<FVerseTypePickerListing>();
	}

	MakeLiteralEntries();
	Entries = LiteralEntries;
	ApplyFilter();
	UpdateListing();

	ChildSlot
	[
		SNew(SBox)
		// Wide enough for the bottom row's two checkboxes and the count beside each other.
		.WidthOverride(420.0f)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText(LOCTEXT("FilterTypesHint", "Search"))
					.OnTextChanged(this, &SVerseFieldTypePicker::OnFilterTextChanged)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SCheckBox)
					// Only field types can be taken as an array: an interface is inherited, not held.
					.Visibility(EnumHasAnyFlags(Mode, EVerseTypePickerMode::FieldType)
						? EVisibility::Visible
						: EVisibility::Collapsed)
					.IsChecked(this, &SVerseFieldTypePicker::GetMakeArrayState)
					.OnCheckStateChanged(this, &SVerseFieldTypePicker::OnMakeArrayChanged)
					.ToolTipText(LOCTEXT("MakeArrayToolTip", "Choose an array of the type instead. It starts empty; add elements from its row."))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("MakeArray", "Array"))
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBox)
				.MaxDesiredHeight(400.0f)
				[
					SAssignNew(ListView, SListView<TSharedPtr<FEntry>>)
					.ListItemsSource(&VisibleEntries)
					.SelectionMode(ESelectionMode::Single)
					.OnGenerateRow(this, &SVerseFieldTypePicker::OnGenerateRow)
					.OnMouseButtonClick(this, &SVerseFieldTypePicker::OnEntryClicked)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f, 2.0f)
			[
				SNew(STextBlock)
				.Visibility(this, &SVerseFieldTypePicker::GetRefusalVisibility)
				.Text_Lambda([this]() { return Refusal; })
				.ColorAndOpacity(FStyleColors::Warning)
				.AutoWrapText(true)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SCheckBox)
					.IsChecked(this, &SVerseFieldTypePicker::GetShowAllPathsState)
					.OnCheckStateChanged(this, &SVerseFieldTypePicker::OnShowAllPathsChanged)
					.ToolTipText(LOCTEXT("ShowAllTypePathsToolTip", "List every class the code model knows, not just this project's. Includes the engine's Verse API, whose classes are digest-loaded and have no editable source."))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ShowAllTypePaths", "Show all Verse paths"))
						// The one label in a flexible slot: clipped rather than painted over its neighbour.
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &SVerseFieldTypePicker::GetCountText)
					.ColorAndOpacity(FStyleColors::Foreground)
				]
			]
		]
	];

	// The point of a searchable picker is typing straight into it, and the menu gives focus to its
	// content as a whole rather than to a widget inside it.
	RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
		[WeakSearchBox = TWeakPtr<SSearchBox>(SearchBox)](double, float)
		{
			if (const TSharedPtr<SSearchBox> Box = WeakSearchBox.Pin())
			{
				FSlateApplication::Get().SetKeyboardFocus(Box);
			}

			return EActiveTimerReturnType::Stop;
		}));
}

void SVerseFieldTypePicker::MakeLiteralEntries()
{
	LiteralEntries.Reset();

	// Nothing can inherit a logic or an int, so the literal section is a field type's alone.
	if (!EnumHasAnyFlags(Mode, EVerseTypePickerMode::FieldType))
	{
		return;
	}

	FEntry TypeHeading;
	TypeHeading.Heading = LOCTEXT("LiteralTypeHeading", "Type");
	LiteralEntries.Add(MakeShared<FEntry>(MoveTemp(TypeHeading)));

	const TArray<TSharedRef<FVerseCodeModelValue>> Literals =
	{
		FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(false),
		FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0),
		FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0),
		FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational()),
		FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString()),
		// Space rather than code unit 0, the default the model gives a char: a new member's value is written by
		// the next save, and `' '` reads better there than `0o00`.
		FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>(' ')),
		FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(' '))
	};

	for (const TSharedRef<FVerseCodeModelValue>& Literal : Literals)
	{
		FEntry Entry;
		Entry.Kind = EEntryKind::Literal;
		Entry.Prototype = Literal;
		Entry.Label = Literal->GetDeclaredType().ToDisplayText();
		LiteralEntries.Add(MakeShared<FEntry>(MoveTemp(Entry)));
	}
}

void SVerseFieldTypePicker::UpdateListing()
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();

	// Choice: before anything is typed, the types declared beside the class being edited, which are the likeliest to
	// be wanted. The first names of the whole program, by alphabet, would be of no use to anyone.
	bListsOwnModule = Filter.IsEmpty() && OwningClassVersePath.IsValid();

	TArray<UE::Core::FVersePath> RootVersePaths;
	if (bListsOwnModule)
	{
		RootVersePaths.Add(GetVersePathParent(OwningClassVersePath));
	}
	else if (!KeptListing->bShowAllPaths)
	{
		RootVersePaths = VerseCodeModelDebugger::GetProjectRootVersePaths();
	}

	// Trap: a request with no root lists the whole program, which is not what a project with no root Verse path shows.
	if (CodeModelSubsystem == nullptr || (!bListsOwnModule && !KeptListing->bShowAllPaths && RootVersePaths.IsEmpty()))
	{
		KeptListing->Listing.Reset();
		HandleListingChanged();
		return;
	}

	const bool bWantFieldTypes = EnumHasAnyFlags(Mode, EVerseTypePickerMode::FieldType);
	const bool bWantClasses = EnumHasAnyFlags(Mode, EVerseTypePickerMode::Class);
	const bool bWantInterfaces = EnumHasAnyFlags(Mode, EVerseTypePickerMode::Interface);

	FVerseCodeModelListingRequest Request;
	Request.Kinds = EVerseCodeModelListingKinds::None;
	if (bWantFieldTypes || bWantClasses)
	{
		Request.Kinds |= EVerseCodeModelListingKinds::Class;
	}
	// Nothing inherits a struct.
	if (bWantFieldTypes && !bWantClasses)
	{
		Request.Kinds |= EVerseCodeModelListingKinds::Struct;
	}
	if (bWantInterfaces)
	{
		Request.Kinds |= EVerseCodeModelListingKinds::Interface;
	}
	Request.RootVersePaths = MoveTemp(RootVersePaths);

	// By simple name, since that is what the declaration spells and what the search matches first. Same
	// names from different modules then sit together, told apart by the module beside them.
	Request.Sort = EVerseCodeModelListingSort::Name;

	// The search is the listing's, and the listing hands back the first matches only: the picker never holds the
	// program's classes, however many there are.
	Request.TextFilter = Filter;
	// Choice: in the name, which is what a row shows: a class is not a match for the name of the module it is in.
	Request.TextMatch = EVerseCodeModelListingTextMatch::Name;
	// Choice: the rows come as they are found, the first match of a search without waiting for the last.
	Request.FirstRowNum = 1;

	// The row filter below is the mode's, and a listing's filter cannot be changed without reading again.
	if (KeptListing->Listing.IsValid() && KeptListing->Mode != Mode)
	{
		KeptListing->Listing.Reset();
	}

	if (KeptListing->Listing.IsValid())
	{
		KeptListing->Listing->SetRequest(MoveTemp(Request));
	}
	else
	{
		KeptListing->Listing = CodeModelSubsystem->GetCodeModel().Listings().Open(MoveTemp(Request));
		KeptListing->Mode = Mode;

		// Classes are held, not inherited, only when the mode asks for field types and not for classes to extend.
		if (bWantFieldTypes && !bWantClasses)
		{
			// Trap: the listing outlives this widget, so the filter holds nothing of it, and nothing of the class being
			// edited either: what that class excludes is taken out in HandleListingChanged.
			KeptListing->Listing->SetRowFilter([bWantInterfaces](const UE::Core::FVersePath& ClassVersePath)
				{
					const UVerseCodeModelSubsystem* const Subsystem = UVerseCodeModelSubsystem::Get();
					if (Subsystem == nullptr)
					{
						return false;
					}

					const FVerseCodeModel& CodeModel = Subsystem->GetCodeModel();

					// Not asked of an interface: an interface is never instantiable, which is exactly what makes it
					// the thing you inherit rather than the thing you hold.
					if (bWantInterfaces && CodeModel.Query().GetVersePathKind(ClassVersePath) == EVersePathKind::Interface)
					{
						return true;
					}

					// Offered as a member's type only if it can actually be one. Asked of every class rather than of
					// the rows drawn, because it decides whether the class is listed at all, and it reads
					// declarations only.
					return CodeModel.Validation().CanInstantiateClass(ClassVersePath);
				});
		}
	}

	// Trap: a kept listing may still hold what an earlier menu of the same owner bound.
	KeptListing->Listing->OnChanged().RemoveAll(this);
	KeptListing->Listing->OnChanged().AddSP(this, &SVerseFieldTypePicker::HandleListingChanged);

	HandleListingChanged();
}

FText SVerseFieldTypePicker::FindDisabledReason(const FEntry& Entry) const
{
	if (Entry.Kind != EEntryKind::Class && Entry.Kind != EEntryKind::Interface)
	{
		return FText::GetEmpty();
	}

	if (Entry.Kind == EEntryKind::Class && !ClassesDisabledReason.IsEmpty())
	{
		return ClassesDisabledReason;
	}

	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return FText::GetEmpty();
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	// The same gates the model's mutators apply, so a row that cannot work is disabled rather than refused
	// on click. A class no build has seen is left enabled: the model skips it the same way.
	// Not while the model is degraded: every check would refuse with the state, and the panel is read-only then anyway.
	if (!OwningClassVersePath.IsValid()
		|| CodeModel.GetState() != EVerseCodeModelState::Available
		|| !CodeModel.Program().HasVersePath(Entry.ClassVersePath))
	{
		return FText::GetEmpty();
	}

	const bool bIsHeld = Entry.Kind == EEntryKind::Class
		&& EnumHasAnyFlags(Mode, EVerseTypePickerMode::FieldType)
		&& !EnumHasAnyFlags(Mode, EVerseTypePickerMode::Class);

	const FVerseCodeModelAccessCheck Access = bIsHeld
		? CodeModel.Validation().CanConstruct(OwningClassVersePath, Entry.ClassVersePath)
		: CodeModel.Validation().CanInherit(OwningClassVersePath, Entry.ClassVersePath);

	return Access.bAllowed ? FText::GetEmpty() : FText::FromString(Access.Reason);
}

void SVerseFieldTypePicker::HandleListingChanged()
{
	const FVerseCodeModelListing* const Listing = KeptListing->Listing.Get();

	// Choice: only the listing's first rows get an entry; the count line tells the user to narrow the search for the rest.
	const int32 RowNum = Listing != nullptr ? FMath::Min(Listing->Num(), SVerseFieldTypePickerPrivate::MaxListedNum) : 0;

	// The rows come a few at a time, behind the ones there: the entries are made again while they are few.
	const int32 Generation = Listing != nullptr ? Listing->GetGeneration() : INDEX_NONE;
	if (Generation == ShownGeneration && RowNum == ShownRowNum)
	{
		return;
	}

	const double StartSeconds = FPlatformTime::Seconds();

	// Gathered into their own lists first: the rows are by name, with classes and interfaces mixed, and each
	// section lists its own.
	TArray<TSharedPtr<FEntry>> ClassEntries;
	TArray<TSharedPtr<FEntry>> InterfaceEntries;

	for (int32 RowIndex = 0; RowIndex < RowNum; ++RowIndex)
	{
		UE::Core::FVersePath RowVersePath = Listing->GetVersePath(RowIndex);

		// Neither a member of its own type nor a supertype of itself: the first would instantiate the
		// class inside itself, the second is inheritance from itself.
		if (RowVersePath == OwningClassVersePath || ExcludedVersePaths.Contains(RowVersePath))
		{
			continue;
		}

		const bool bIsInterface = Listing->GetVersePathKind(RowIndex) == EVersePathKind::Interface;

		TSharedPtr<FEntry> Entry = MakeShared<FEntry>();
		Entry->Kind = bIsInterface ? EEntryKind::Interface : EEntryKind::Class;
		Entry->ClassVersePath = MoveTemp(RowVersePath);

		TArray<TSharedPtr<FEntry>>& Section = bIsInterface ? InterfaceEntries : ClassEntries;
		Section.Add(MoveTemp(Entry));
	}

	ShownGeneration = Generation;
	ShownRowNum = RowNum;

	Entries.Reset(LiteralEntries.Num() + RowNum + 2);
	Entries.Append(LiteralEntries);

	if (!ClassEntries.IsEmpty())
	{
		FEntry ClassHeading;
		ClassHeading.Heading = LOCTEXT("ClassTypeHeading", "Class");
		Entries.Add(MakeShared<FEntry>(MoveTemp(ClassHeading)));
		Entries.Append(ClassEntries);
	}

	if (!InterfaceEntries.IsEmpty())
	{
		FEntry InterfaceHeading;
		InterfaceHeading.Heading = LOCTEXT("InterfaceTypeHeading", "Interface");
		Entries.Add(MakeShared<FEntry>(MoveTemp(InterfaceHeading)));
		Entries.Append(InterfaceEntries);
	}

	const double EntriesSeconds = FPlatformTime::Seconds() - StartSeconds;

	ApplyFilter();

	UE_LOGF(LogVerseCodeModelDebugger, Log,
		"Type picker showing %d class(es) and %d interface(s) (%ls) at generation %d of its listing: entries made in %.3f s, %.3f s with the filter.",
		ClassEntries.Num(), InterfaceEntries.Num(), KeptListing->bShowAllPaths ? TEXT("all Verse paths") : TEXT("this project only"),
		ShownGeneration, EntriesSeconds, FPlatformTime::Seconds() - StartSeconds);
}

void SVerseFieldTypePicker::ApplyFilter()
{
	VisibleEntries.Reset();

	// Index the entry after the last heading, so a section that filtered away takes its heading with it.
	int32 SectionStart = INDEX_NONE;

	for (const TSharedPtr<FEntry>& Entry : Entries)
	{
		if (Entry->Kind == EEntryKind::Heading)
		{
			if (SectionStart != INDEX_NONE && VisibleEntries.Num() == SectionStart)
			{
				VisibleEntries.Pop();
			}

			VisibleEntries.Add(Entry);
			SectionStart = VisibleEntries.Num();
			continue;
		}

		const FString Name = Entry->Kind == EEntryKind::Literal ? Entry->Label : SVerseFieldTypePickerPrivate::GetSimpleName(Entry->ClassVersePath);
		if (!Filter.IsEmpty() && !Name.Contains(Filter, ESearchCase::IgnoreCase))
		{
			continue;
		}

		VisibleEntries.Add(Entry);
	}

	if (SectionStart != INDEX_NONE && VisibleEntries.Num() == SectionStart)
	{
		VisibleEntries.Pop();
	}

	if (ListView.IsValid())
	{
		ListView->RequestListRefresh();
	}
}

TSharedRef<ITableRow> SVerseFieldTypePicker::OnGenerateRow(
	TSharedPtr<FEntry> Entry,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	if (!Entry.IsValid() || Entry->Kind == EEntryKind::Heading)
	{
		return SNew(STableRow<TSharedPtr<FEntry>>, OwnerTable)
			.ShowSelection(false)
			[
				SNew(SBox)
				.Padding(FMargin(4.0f, 4.0f, 4.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(Entry.IsValid() ? Entry->Heading : FText::GetEmpty())
					.TextStyle(FAppStyle::Get(), "SmallText")
					.ColorAndOpacity(FStyleColors::Hover)
				]
			];
	}

	using namespace SVerseFieldTypePickerPrivate;

	const FString Label = Entry->Kind == EEntryKind::Literal ? Entry->Label : GetSimpleName(Entry->ClassVersePath);
	const FString ModuleLabel = Entry->ClassVersePath.IsValid() ? GetModulePath(Entry->ClassVersePath) : FString();

	// An interface is never taken as an array, so the array toggle must not dress one up as `[]name`: it
	// would be offering something a click on that row cannot produce.
	const bool bCanBeArray = Entry->Kind != EEntryKind::Interface;

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(SImage)
			.Image_Lambda([this, bCanBeArray]()
				{
					return FAppStyle::GetBrush(bMakeArray && bCanBeArray
						? "Kismet.VariableList.ArrayTypeIcon"
						: "Kismet.VariableList.TypeIcon");
				})
			.ColorAndOpacity(Entry->Prototype.IsValid() ? GetVerseTypeColor(*Entry->Prototype) : FStyleColors::AccentOrange)
			.DesiredSizeOverride(FVector2D(12.0f, 12.0f))
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(6.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text_Lambda([this, bCanBeArray, Label]()
				{
					return FText::FromString(bMakeArray && bCanBeArray ? TEXT("[]") + Label : Label);
				})
		];

	if (!ModuleLabel.IsEmpty())
	{
		// The module beside the name, because the declaration is written with the bare simple name and
		// several modules can declare that same name.
		Row->AddSlot()
			.FillWidth(1.0f)
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			.Padding(8.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(ModuleLabel))
				.TextStyle(FAppStyle::Get(), "SmallText")
				.ColorAndOpacity(FStyleColors::Hover)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			];
	}

	// Disabled on the content, not the row: a disabled row would also swallow the tooltip saying why.
	const FText DisabledReason = FindDisabledReason(*Entry);
	const bool bInaccessible = !DisabledReason.IsEmpty();
	Row->SetEnabled(!bInaccessible);

	return SNew(STableRow<TSharedPtr<FEntry>>, OwnerTable)
		.ToolTipText(bInaccessible
			? FText::Format(LOCTEXT("InaccessibleRowToolTip", "{0}\n{1}"), DisabledReason, Entry->ClassVersePath.AsText())
			: Entry->ClassVersePath.AsText())
		[
			Row
		];
}

void SVerseFieldTypePicker::OnEntryClicked(TSharedPtr<FEntry> Entry)
{
	if (!Entry.IsValid() || Entry->Kind == EEntryKind::Heading)
	{
		return;
	}

	// The disabled row does not stop the list's click; said in the message line as well as the tooltip.
	if (FText DisabledReason = FindDisabledReason(*Entry); !DisabledReason.IsEmpty())
	{
		Refusal = MoveTemp(DisabledReason);
		return;
	}

	// The entry decides, not the mode: a mask can ask for interfaces and field types at once, and the two
	// are chosen as different things - a Verse path to inherit, a value to hold. A mode asking for classes
	// as supertypes inherits them too, so they are handed back as a path the same way.
	if (Entry->Kind == EEntryKind::Interface
		|| (Entry->Kind == EEntryKind::Class && EnumHasAnyFlags(Mode, EVerseTypePickerMode::Class)))
	{
		// Copied before dismissing: closing the menu releases this widget, and the delegate lives on it.
		const FOnClassChosen Chosen = OnClassChosen;
		const UE::Core::FVersePath ChosenVersePath = Entry->ClassVersePath;

		FSlateApplication::Get().DismissAllMenus();
		Chosen.ExecuteIfBound(ChosenVersePath);
		return;
	}

	TSharedPtr<FVerseCodeModelValue> Value;
	if (Entry->Kind == EEntryKind::Class)
	{
		UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		Value = CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().MakeValueForClass(Entry->ClassVersePath) : nullptr;

		if (!Value.IsValid())
		{
			// Said in the popup rather than only in the log: a click that does nothing is the one outcome
			// a picker must never have.
			Refusal = DescribeRefusal(Entry->ClassVersePath);
			return;
		}
	}
	else if (Entry->Prototype.IsValid())
	{
		// A fresh value per choice: the one chosen is handed to the field, which then owns it.
		Value = FVerseCodeModelDefaultValue(Entry->Prototype.ToSharedRef()).MakeInstance();
	}

	if (!Value.IsValid())
	{
		return;
	}

	if (bMakeArray && Value->IsA<FVerseCodeModelChar8Value>())
	{
		// An array of char is a string, the one form the model has for it: never an array value over chars.
		Value = FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString());
	}
	else if (bMakeArray)
	{
		// The chosen value becomes the prototype every added element is copied from.
		Value = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>(),
			FVerseCodeModelDefaultValue(Value.ToSharedRef()),
			FVerseCodeModelType::ArrayOf(Value->GetDeclaredType()));
	}

	// Copied before dismissing: closing the menu releases this widget, and the delegate lives on it.
	const FOnTypeChosen Chosen = OnTypeChosen;
	FSlateApplication::Get().DismissAllMenus();
	Chosen.ExecuteIfBound(Value.ToSharedRef());
}

void SVerseFieldTypePicker::OnFilterTextChanged(const FText& NewText)
{
	Filter = NewText.ToString();
	Refusal = FText::GetEmpty();

	// Trap: both. The listing answers over frames, and until it does the entries are those of the search before, which
	// ApplyFilter narrows to the new text at once.
	UpdateListing();
	ApplyFilter();
}

ECheckBoxState SVerseFieldTypePicker::GetShowAllPathsState() const
{
	return KeptListing->bShowAllPaths ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SVerseFieldTypePicker::OnShowAllPathsChanged(ECheckBoxState NewState)
{
	KeptListing->bShowAllPaths = NewState == ECheckBoxState::Checked;
	UpdateListing();
}

ECheckBoxState SVerseFieldTypePicker::GetMakeArrayState() const
{
	return bMakeArray ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SVerseFieldTypePicker::OnMakeArrayChanged(ECheckBoxState NewState)
{
	bMakeArray = NewState == ECheckBoxState::Checked;
}

FText SVerseFieldTypePicker::DescribeRefusal(const UE::Core::FVersePath& ClassVersePath) const
{
	using namespace SVerseFieldTypePickerPrivate;

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModelSubsystem != nullptr
		? CodeModelSubsystem->GetCodeModel().FindClass(ClassVersePath).Pin()
		: nullptr;

	const FText Name = FText::FromString(GetSimpleName(ClassVersePath));

	if (!Class.IsValid())
	{
		return FText::Format(LOCTEXT("RefusalNotAClass", "{0} is not a class."), Name);
	}

	if (Class->GetClassKind() == EVerseCodeModelClassKind::Interface)
	{
		return FText::Format(
			LOCTEXT("RefusalInterface", "{0} is an interface, which cannot be instantiated."), Name);
	}

	return FText::Format(
		LOCTEXT("RefusalNotInstantiable", "{0} has a member with no default that can be supplied here, so it cannot be a member's type."),
		Name);
}

EVisibility SVerseFieldTypePicker::GetRefusalVisibility() const
{
	return Refusal.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
}

FText SVerseFieldTypePicker::GetCountText() const
{
	int32 Count = 0;
	for (const TSharedPtr<FEntry>& Entry : VisibleEntries)
	{
		if (Entry->Kind != EEntryKind::Heading)
		{
			++Count;
		}
	}

	if (KeptListing->Listing.IsValid() && KeptListing->Listing->GetState() == EVerseCodeModelListingState::Reading)
	{
		return FText::Format(LOCTEXT("TypeCountReading", "{0} items, {1}"), Count, UE::VerseCodeModelDebugger::GetListingProgressText(*KeptListing->Listing));
	}

	if (KeptListing->Listing.IsValid() && KeptListing->Listing->Num() > SVerseFieldTypePickerPrivate::MaxListedNum)
	{
		return FText::Format(LOCTEXT("TypeCountMore", "First {0} items, type to narrow"), Count);
	}

	if (bListsOwnModule)
	{
		return FText::Format(LOCTEXT("TypeCountOwnModule", "{0} items in this module, type to search"), Count);
	}

	return FText::Format(LOCTEXT("TypeCount", "{0} items"), Count);
}

#undef LOCTEXT_NAMESPACE
