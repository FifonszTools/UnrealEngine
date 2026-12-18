// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseDefinitionPicker.h"

#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseDefinitionPicker, Log, All);

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseDefinitionPickerPrivate
{

static FText GetListingProgressText(const FVerseCodeModelListing& Listing)
{
	if (Listing.GetState() == EVerseCodeModelListingState::Ready)
	{
		return FText::GetEmpty();
	}

	const FVerseCodeModelListingProgress Progress = Listing.GetProgress();
	if (Progress.TotalNum == 0)
	{
		return LOCTEXT("ListingProgressStarting", "Reading...");
	}

	if (Progress.ReadNum == Progress.TotalNum)
	{
		return FText::Format(LOCTEXT("ListingProgressSorting", "{0} paths read, sorting..."), FText::AsNumber(Progress.TotalNum));
	}

	return FText::Format(LOCTEXT("ListingProgressReading", "{0} / {1} paths read"), FText::AsNumber(Progress.ReadNum), FText::AsNumber(Progress.TotalNum));
}

}

void SVerseDefinitionPicker::Construct(const FArguments& InArgs)
{
	ListedKinds = InArgs._ListedKinds;
	ListedHeading = InArgs._ListedHeading;
	ProjectRootVersePaths = InArgs._ProjectRootVersePaths;
	OnGatherEntries = InArgs._OnGatherEntries;
	OnCheckListedPath = InArgs._OnCheckListedPath;
	OnCheckTypedPath = InArgs._OnCheckTypedPath;
	OnDefinitionChosen = InArgs._OnDefinitionChosen;

	PopulateEntries();

	ChildSlot
	[
		SNew(SBox)
		.WidthOverride(420.0f)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SAssignNew(SearchBox, SSearchBox)
				.HintText(LOCTEXT("FilterDefinitionsHint", "Search, or type a full Verse path"))
				.OnTextChanged(this, &SVerseDefinitionPicker::OnFilterTextChanged)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBox)
				.MaxDesiredHeight(400.0f)
				[
					SAssignNew(ListView, SListView<TSharedPtr<FVerseDefinitionPickerEntry>>)
					.ListItemsSource(&VisibleEntries)
					.SelectionMode(ESelectionMode::Single)
					.OnGenerateRow(this, &SVerseDefinitionPicker::OnGenerateRow)
					.OnMouseButtonClick(this, &SVerseDefinitionPicker::OnEntryClicked)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f, 2.0f)
			[
				SNew(STextBlock)
				.Visibility_Lambda([this]() { return Refusal.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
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
				SNew(SWrapBox)
				.UseAllottedSize(true)
				.InnerSlotPadding(FVector2D(8.0f, 2.0f))

				+ SWrapBox::Slot()
				.VAlign(VAlign_Center)
				[
					InArgs._ExtraOptions.Widget
				]

				+ SWrapBox::Slot()
				.VAlign(VAlign_Center)
				[
					SNew(SCheckBox)
					.IsChecked(this, &SVerseDefinitionPicker::GetShowAllPathsState)
					.OnCheckStateChanged(this, &SVerseDefinitionPicker::OnShowAllPathsChanged)
					.ToolTipText(LOCTEXT("ShowAllDefinitionPathsToolTip", "List what every Verse path holds, not just this project's. Includes the engine's Verse API."))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ShowAllDefinitionPaths", "Show all Verse paths"))
					]
				]

				+ SWrapBox::Slot()
				.VAlign(VAlign_Center)
				[
					SNew(SCheckBox)
					.IsChecked(this, &SVerseDefinitionPicker::GetShowInaccessibleState)
					.OnCheckStateChanged(this, &SVerseDefinitionPicker::OnShowInaccessibleChanged)
					.ToolTipText(LOCTEXT("ShowInaccessibleDefinitionsToolTip", "List the definitions that cannot be chosen here, disabled, with the reason as their tooltip."))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ShowInaccessibleDefinitions", "Show inaccessible"))
					]
				]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &SVerseDefinitionPicker::GetCountText)
					.ColorAndOpacity(FStyleColors::Foreground)
				]
			]
		]
	];

	// The menu focuses its content as a whole rather than the search box inside it.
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

void SVerseDefinitionPicker::PopulateEntries()
{
	TArray<FVerseDefinitionPickerEntry> Gathered;
	OnGatherEntries.ExecuteIfBound(bShowAllPaths, Gathered);

	OwnerEntries.Reset(Gathered.Num());
	for (FVerseDefinitionPickerEntry& Entry : Gathered)
	{
		OwnerEntries.Add(MakeShared<FVerseDefinitionPickerEntry>(MoveTemp(Entry)));
	}

	UpdateListing();
	RebuildEntries();
}

void SVerseDefinitionPicker::UpdateListing()
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();

	TArray<UE::Core::FVersePath> RootVersePaths;
	if (!bShowAllPaths)
	{
		RootVersePaths = ProjectRootVersePaths.Get();
	}

	// Trap: a request with no root lists the whole program, which is not what a project with no root Verse path shows.
	if (ListedKinds == EVerseCodeModelListingKinds::None
		|| CodeModelSubsystem == nullptr
		|| (!bShowAllPaths && RootVersePaths.IsEmpty()))
	{
		Listing.Reset();
		return;
	}

	FVerseCodeModelListingRequest Request;
	Request.Kinds = ListedKinds;
	Request.RootVersePaths = MoveTemp(RootVersePaths);
	Request.Sort = EVerseCodeModelListingSort::Name;

	if (Listing.IsValid())
	{
		Listing->SetRequest(MoveTemp(Request));
		return;
	}

	Listing = CodeModelSubsystem->GetCodeModel().Listings().Open(MoveTemp(Request));

	// The owner's check goes through the row filter so that it runs a few rows per frame, not for every row at once.
	// Every row passes: one that cannot be chosen is listed, disabled, with the reason.
	// The listing is this widget's and runs the filter only while it is there, so the filter may hold the widget.
	Listing->SetRowFilter([this](const UE::Core::FVersePath& ListedVersePath)
		{
			FText Reason = OnCheckListedPath.IsBound() ? OnCheckListedPath.Execute(ListedVersePath) : FText::GetEmpty();

			// Trap: removed when there is none. A read that follows an edit asks again about paths this map may hold.
			if (Reason.IsEmpty())
			{
				ListedDisabledReasons.Remove(ListedVersePath);
			}
			else
			{
				ListedDisabledReasons.Add(ListedVersePath, MoveTemp(Reason));
			}

			return true;
		});
	Listing->OnChanged().AddSP(this, &SVerseDefinitionPicker::HandleListingChanged);
}

void SVerseDefinitionPicker::HandleListingChanged()
{
	if (Listing.IsValid() && Listing->GetGeneration() != ShownGeneration)
	{
		RebuildEntries();
	}
}

void SVerseDefinitionPicker::RebuildEntries()
{
	const double StartSeconds = FPlatformTime::Seconds();

	// Choice: an entry per row, all made here, since the list view takes its items as an array. What that costs on a
	// large program is not measured yet: the log line below gives it.
	const int32 RowNum = Listing.IsValid() ? Listing->Num() : 0;
	Entries.Reset(OwnerEntries.Num() + RowNum + 1);
	Entries.Append(OwnerEntries);

	if (RowNum > 0)
	{
		FVerseDefinitionPickerEntry Heading;
		Heading.Label = ListedHeading.ToString();
		Entries.Add(MakeShared<FVerseDefinitionPickerEntry>(MoveTemp(Heading)));
	}

	for (int32 RowIndex = 0; RowIndex < RowNum; ++RowIndex)
	{
		TSharedPtr<FVerseDefinitionPickerEntry> Entry = MakeShared<FVerseDefinitionPickerEntry>();
		Entry->VersePath = Listing->GetVersePath(RowIndex);
		Entry->Label = GetVersePathLeaf(Entry->VersePath);
		Entry->Detail = GetVersePathParent(Entry->VersePath).ToString();
		if (const FText* Reason = ListedDisabledReasons.Find(Entry->VersePath))
		{
			Entry->DisabledReason = *Reason;
		}

		Entries.Add(MoveTemp(Entry));
	}

	ShownGeneration = Listing.IsValid() ? Listing->GetGeneration() : INDEX_NONE;

	const double EntriesSeconds = FPlatformTime::Seconds() - StartSeconds;

	ApplyFilter();

	UE_CLOGF(Listing.IsValid(), LogVerseDefinitionPicker, Log,
		"Definition picker showing %d listed path(s) after %d of its owner's (%ls) at generation %d of its listing: entries made in %.3f s, %.3f s with the filter.",
		RowNum, OwnerEntries.Num(), bShowAllPaths ? TEXT("all Verse paths") : TEXT("this project only"), ShownGeneration,
		EntriesSeconds, FPlatformTime::Seconds() - StartSeconds);
}

void SVerseDefinitionPicker::ApplyFilter()
{
	VisibleEntries.Reset();

	int32 SectionStart = INDEX_NONE;
	bool bTypedPathListed = false;

	UE::Core::FVersePath TypedPath;
	const bool bFilterIsPath = Filter.StartsWith(TEXT("/")) && UE::Core::FVersePath::TryMake(TypedPath, Filter);

	for (const TSharedPtr<FVerseDefinitionPickerEntry>& Entry : Entries)
	{
		if (Entry->IsHeading())
		{
			if (SectionStart != INDEX_NONE && VisibleEntries.Num() == SectionStart)
			{
				VisibleEntries.Pop();
			}

			VisibleEntries.Add(Entry);
			SectionStart = VisibleEntries.Num();
			continue;
		}

		if (!bShowInaccessible && !Entry->DisabledReason.IsEmpty())
		{
			continue;
		}

		// Choice: a text that starts as a path is looked for in the path, any other in the name, which is what a row shows.
		const bool bHoldsFilter = Filter.StartsWith(TEXT("/"))
			? Entry->VersePath.ToString().Contains(Filter, ESearchCase::IgnoreCase)
			: Entry->Label.Contains(Filter, ESearchCase::IgnoreCase);
		if (!Filter.IsEmpty() && !bHoldsFilter)
		{
			continue;
		}

		bTypedPathListed |= bFilterIsPath && Entry->VersePath == TypedPath;
		VisibleEntries.Add(Entry);
	}

	if (SectionStart != INDEX_NONE && VisibleEntries.Num() == SectionStart)
	{
		VisibleEntries.Pop();
	}

	// The list only holds what the owner could enumerate; a full path reaches anything else the program declares.
	if (bFilterIsPath && !bTypedPathListed)
	{
		FVerseDefinitionPickerEntry Heading;
		Heading.Label = LOCTEXT("TypedPathHeading", "Typed path").ToString();
		VisibleEntries.Add(MakeShared<FVerseDefinitionPickerEntry>(MoveTemp(Heading)));

		FVerseDefinitionPickerEntry Typed;
		Typed.VersePath = TypedPath;
		Typed.Label = Filter;
		Typed.DisabledReason = OnCheckTypedPath.IsBound() ? OnCheckTypedPath.Execute(TypedPath) : FText::GetEmpty();
		VisibleEntries.Add(MakeShared<FVerseDefinitionPickerEntry>(MoveTemp(Typed)));
	}

	if (ListView.IsValid())
	{
		ListView->RequestListRefresh();
	}
}

TSharedRef<ITableRow> SVerseDefinitionPicker::OnGenerateRow(
	TSharedPtr<FVerseDefinitionPickerEntry> Entry,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	if (!Entry.IsValid() || Entry->IsHeading())
	{
		return SNew(STableRow<TSharedPtr<FVerseDefinitionPickerEntry>>, OwnerTable)
			.ShowSelection(false)
			[
				SNew(SBox)
				.Padding(FMargin(4.0f, 4.0f, 4.0f, 2.0f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(Entry.IsValid() ? Entry->Label : FString()))
					.TextStyle(FAppStyle::Get(), "SmallText")
					.ColorAndOpacity(FStyleColors::Hover)
				]
			];
	}

	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	if (Entry->Color.IsSet())
	{
		Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SColorBlock)
				.Size(FVector2D(10.0f, 4.0f))
				.Color(Entry->Color.GetValue())
			];
	}

	Row->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Entry->Label))
		];

	if (!Entry->Detail.IsEmpty())
	{
		Row->AddSlot()
			.FillWidth(1.0f)
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			.Padding(8.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Entry->Detail))
				.TextStyle(FAppStyle::Get(), "SmallText")
				.ColorAndOpacity(FStyleColors::Hover)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			];
	}

	// Disabled on the content, not the row: a disabled row would also swallow the tooltip saying why.
	const bool bDisabled = !Entry->DisabledReason.IsEmpty();
	Row->SetEnabled(!bDisabled);

	return SNew(STableRow<TSharedPtr<FVerseDefinitionPickerEntry>>, OwnerTable)
		.ToolTipText(bDisabled
			? FText::Format(LOCTEXT("DisabledDefinitionToolTip", "{0}\n{1}"), Entry->DisabledReason, Entry->VersePath.AsText())
			: Entry->VersePath.AsText())
		[
			Row
		];
}

void SVerseDefinitionPicker::OnEntryClicked(TSharedPtr<FVerseDefinitionPickerEntry> Entry)
{
	if (!Entry.IsValid() || Entry->IsHeading())
	{
		return;
	}

	// The disabled row does not stop the list's click.
	if (!Entry->DisabledReason.IsEmpty())
	{
		Refusal = Entry->DisabledReason;
		return;
	}

	// Copied before dismissing: closing the menu releases this widget, and the delegate lives on it.
	const FOnDefinitionChosen Chosen = OnDefinitionChosen;
	const UE::Core::FVersePath ChosenVersePath = Entry->VersePath;

	FSlateApplication::Get().DismissAllMenus();
	Chosen.ExecuteIfBound(ChosenVersePath);
}

void SVerseDefinitionPicker::OnFilterTextChanged(const FText& NewText)
{
	Filter = NewText.ToString().TrimStartAndEnd();
	Refusal = FText::GetEmpty();
	ApplyFilter();
}

ECheckBoxState SVerseDefinitionPicker::GetShowAllPathsState() const
{
	return bShowAllPaths ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SVerseDefinitionPicker::OnShowAllPathsChanged(ECheckBoxState NewState)
{
	bShowAllPaths = NewState == ECheckBoxState::Checked;
	PopulateEntries();
}

ECheckBoxState SVerseDefinitionPicker::GetShowInaccessibleState() const
{
	return bShowInaccessible ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SVerseDefinitionPicker::OnShowInaccessibleChanged(ECheckBoxState NewState)
{
	bShowInaccessible = NewState == ECheckBoxState::Checked;
	ApplyFilter();
}

FText SVerseDefinitionPicker::GetCountText() const
{
	int32 Count = 0;
	for (const TSharedPtr<FVerseDefinitionPickerEntry>& Entry : VisibleEntries)
	{
		if (!Entry->IsHeading())
		{
			++Count;
		}
	}

	if (Listing.IsValid() && Listing->GetState() == EVerseCodeModelListingState::Reading)
	{
		return FText::Format(LOCTEXT("DefinitionCountReading", "{0} items, {1}"), Count, VerseDefinitionPickerPrivate::GetListingProgressText(*Listing));
	}

	return FText::Format(LOCTEXT("DefinitionCount", "{0} items"), Count);
}

#undef LOCTEXT_NAMESPACE
