// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVersePathPicker.h"

#include "Api/VerseCodeModelListing.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "Layout/Margin.h"
#include "InputCoreTypes.h"
#include "Layout/WidgetPath.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Textures/SlateIcon.h"
#include "Types/VerseCodeModelListingRequest.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseProjectPaths.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace SVersePathPickerPrivate
{
	/** Choice: the rows the list is given at a time. Not measured: the picker's log lines give what a page costs. */
	static constexpr int32 PageRowNum = 2048;

	/** Choice: the next page is asked for once the list is scrolled this close to its last row. */
	static constexpr int32 ScrollMarginRowNum = 64;
}

void SVersePathPicker::Construct(const FArguments& InArgs)
{
	const FComboBoxStyle& ComboBoxStyle = FAppStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox");

	TSharedRef<SWidget> MenuContent =
		SNew(SBox)
		.MaxDesiredHeight(450.0f)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText(LOCTEXT("FilterVersePathsHint", "Search"))
					// The focus comes back after the checkbox is toggled, where selecting the filter would have the
					// next key replace it.
					.SelectAllTextWhenFocused(false)
					.OnTextChanged(this, &SVersePathPicker::OnFilterTextChanged)
					.OnTextCommitted(this, &SVersePathPicker::OnFilterTextCommitted)
					.OnKeyDownHandler(this, &SVersePathPicker::OnSearchBoxKeyDown)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(8.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SCheckBox)
					.IsChecked(this, &SVersePathPicker::GetShowAllPathsState)
					.OnCheckStateChanged(this, &SVersePathPicker::OnShowAllPathsChanged)
					.ToolTipText(LOCTEXT("ShowAllPathsToolTip", "List every class the code model knows, not just this project's, and the modules above them. Includes the engine's Verse API, whose classes are digest-loaded and have no editable source."))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("ShowAllPaths", "Show all Verse paths"))
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f, 0.0f, 4.0f, 4.0f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					MakeKindToggle(EVersePathKind::Module, LOCTEXT("ShowModules", "Modules"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					MakeKindToggle(EVersePathKind::Class, LOCTEXT("ShowClasses", "Classes"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					MakeKindToggle(EVersePathKind::Struct, LOCTEXT("ShowStructs", "Structs"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					MakeKindToggle(EVersePathKind::Interface, LOCTEXT("ShowInterfaces", "Interfaces"))
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f, 0.0f, 4.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text(this, &SVersePathPicker::GetReadingStatusText)
				.Visibility(this, &SVersePathPicker::GetReadingStatusVisibility)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.0f, 0.0f, 4.0f, 4.0f)
			[
				SNew(SBox)
				.HeightOverride(4.0f)
				.Visibility(this, &SVersePathPicker::GetReadingStatusVisibility)
				[
					SNew(SProgressBar)
					.Percent(this, &SVersePathPicker::GetReadingFraction)
				]
			]

			+ SVerticalBox::Slot()
			[
				SAssignNew(ListView, SListView<TSharedPtr<FVersePathEntry>>)
				.ListItemsSource(&VersePaths)
				.SelectionMode(ESelectionMode::Single)
				.OnGenerateRow(this, &SVersePathPicker::OnGenerateRow)
				.OnMouseButtonClick(this, &SVersePathPicker::OnEntryClicked)
				.OnKeyDownHandler(this, &SVersePathPicker::OnListKeyDown)
				.OnListViewScrolled(this, &SVersePathPicker::OnListScrolled)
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
					SNew(STextBlock)
					.Text(this, &SVersePathPicker::GetCountText)
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					// Scrolling to the end of the list does the same: this is for when it does not.
					SNew(SHyperlink)
					.Text(LOCTEXT("ShowMoreVersePaths", "Show more"))
					.Visibility(this, &SVersePathPicker::GetShowMoreVisibility)
					.OnNavigate(this, &SVersePathPicker::ShowMoreRows)
				]
			]
		];

	ChildSlot
	[
		SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 8.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("VersePathLabel", "Verse Path"))
		]

		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		[
			SAssignNew(ComboButton, SComboButton)
			.ComboButtonStyle(&ComboBoxStyle.ComboButtonStyle)
			.OnMenuOpenChanged(this, &SVersePathPicker::OnMenuOpenChanged)
			.ButtonContent()
			[
				SNew(STextBlock)
				.Text(this, &SVersePathPicker::GetSelectedPathText)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
			.MenuContent()
			[
				MenuContent
			]
		]
	];

	ComboButton->SetMenuContentWidgetToFocus(SearchBox);

	Refresh();
}

void SVersePathPicker::Refresh()
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();

	ListedRootVersePaths.Reset();
	if (!bShowAllPaths)
	{
		ListedRootVersePaths = VerseCodeModelDebugger::GetProjectRootVersePaths();
	}

	// Trap: a request with no root lists the whole program, which is not what a project with no root Verse path shows.
	if (CodeModelSubsystem == nullptr || (!bShowAllPaths && ListedRootVersePaths.IsEmpty()))
	{
		Listing.Reset();
		HandleListingChanged();
		return;
	}

	FVerseCodeModelListingRequest Request;
	Request.Kinds = EVerseCodeModelListingKinds::None;
	for (const EVersePathKind Kind : { EVersePathKind::Module, EVersePathKind::Class, EVersePathKind::Struct, EVersePathKind::Interface })
	{
		if (!HiddenKinds.Contains(Kind))
		{
			Request.Kinds |= ToListingKinds(Kind);
		}
	}
	Request.RootVersePaths = ListedRootVersePaths;
	Request.Sort = EVerseCodeModelListingSort::VersePath;
	// Choice: the rows come as they are found, the first match of a search without waiting for the last.
	Request.FirstRowNum = 1;

	Request.TextFilter = Filter.TrimStartAndEnd();

	if (Listing.IsValid() && Request == ListedRequest)
	{
		return;
	}

	ListedRequest = Request;
	WantedRowNum = SVersePathPickerPrivate::PageRowNum;

	// The rows shown until the new ones come are those of the request before: Enter must not pick one of them.
	ListView->ClearSelection();

	if (Listing.IsValid())
	{
		Listing->SetRequest(MoveTemp(Request));
	}
	else
	{
		Listing = CodeModelSubsystem->GetCodeModel().Listings().Open(MoveTemp(Request));
		Listing->OnChanged().AddSP(this, &SVersePathPicker::HandleListingChanged);
	}
}

EVerseCodeModelListingKinds SVersePathPicker::ToListingKinds(EVersePathKind Kind)
{
	if (Kind == EVersePathKind::Module)
	{
		return EVerseCodeModelListingKinds::Module;
	}

	if (Kind == EVersePathKind::Class)
	{
		return EVerseCodeModelListingKinds::Class;
	}

	if (Kind == EVersePathKind::Struct)
	{
		return EVerseCodeModelListingKinds::Struct;
	}

	if (Kind == EVersePathKind::Interface)
	{
		return EVerseCodeModelListingKinds::Interface;
	}

	checkf(false, TEXT("The picker lists no Verse path of kind %d"), static_cast<int32>(Kind));
	return EVerseCodeModelListingKinds::None;
}

void SVersePathPicker::HandleListingChanged()
{
	const int32 Generation = Listing.IsValid() ? Listing->GetGeneration() : INDEX_NONE;
	if (Generation == ShownGeneration)
	{
		// Rows added behind the ones shown.
		AddEntries();
		return;
	}

	const double StartSeconds = FPlatformTime::Seconds();

	VersePaths.Reset();
	ShownGeneration = Generation;
	AddEntries();

	// Choice: the selection outlives a list that does not hold it, a search say. It goes when the model no longer has it.
	if (SelectedVersePath.IsValid())
	{
		if (const TSharedPtr<FVersePathEntry> Listed = FindEntry(SelectedVersePath->VersePath))
		{
			SelectedVersePath = Listed;
		}
		else if (FindListedKind(SelectedVersePath->VersePath) == EVersePathKind::Unknown)
		{
			SelectedVersePath.Reset();
		}
	}

	UpdateHighlight();

	UE_LOGF(LogVerseCodeModelDebugger, Log,
		"Verse path picker showing %d of %d path(s) (%ls, filter '%ls') at generation %d of its listing: entries made in %.3f s.",
		VersePaths.Num(), Listing.IsValid() ? Listing->Num() : 0, bShowAllPaths ? TEXT("all Verse paths") : TEXT("this project only"), *Filter,
		ShownGeneration, FPlatformTime::Seconds() - StartSeconds);
}

void SVersePathPicker::AddEntries()
{
	const int32 RowNum = Listing.IsValid() ? FMath::Min(Listing->Num(), WantedRowNum) : 0;
	if (VersePaths.Num() >= RowNum)
	{
		if (RowNum == 0)
		{
			ListView->RequestListRefresh();
		}
		return;
	}

	const double StartSeconds = FPlatformTime::Seconds();
	const int32 FirstRowIndex = VersePaths.Num();

	VersePaths.Reserve(RowNum);
	for (int32 RowIndex = FirstRowIndex; RowIndex < RowNum; ++RowIndex)
	{
		TSharedPtr<FVersePathEntry> Entry = MakeShared<FVersePathEntry>();
		Entry->VersePath = Listing->GetVersePath(RowIndex);
		Entry->Kind = Listing->GetVersePathKind(RowIndex);
		VersePaths.Add(MoveTemp(Entry));
	}

	ListView->RequestListRefresh();

	UE_CLOGF(FirstRowIndex > 0, LogVerseCodeModelDebugger, Log, "Verse path picker added %d path(s) in %.3f s: %d of %d shown.",
		RowNum - FirstRowIndex, FPlatformTime::Seconds() - StartSeconds, VersePaths.Num(), Listing->Num());
}

void SVersePathPicker::ShowMoreRows()
{
	if (!Listing.IsValid() || VersePaths.Num() >= Listing->Num())
	{
		return;
	}

	WantedRowNum = VersePaths.Num() + SVersePathPickerPrivate::PageRowNum;
	AddEntries();
}

void SVersePathPicker::OnListScrolled(double ScrollOffset)
{
	if (ScrollOffset >= static_cast<double>(VersePaths.Num() - SVersePathPickerPrivate::ScrollMarginRowNum))
	{
		ShowMoreRows();
	}
}

EVersePathKind SVersePathPicker::FindListedKind(const UE::Core::FVersePath& VersePath)
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const EVersePathKind Kind = CodeModelSubsystem != nullptr
		? CodeModelSubsystem->GetCodeModel().Query().GetVersePathKind(VersePath)
		: EVersePathKind::Unknown;
	const bool bListed = Kind == EVersePathKind::Module || Kind == EVersePathKind::Class || Kind == EVersePathKind::Struct || Kind == EVersePathKind::Interface;
	return bListed ? Kind : EVersePathKind::Unknown;
}

bool SVersePathPicker::IsReading() const
{
	return Listing.IsValid() && Listing->GetState() != EVerseCodeModelListingState::Ready;
}

bool SVersePathPicker::IsInListingScope(const UE::Core::FVersePath& VersePath) const
{
	if (bShowAllPaths)
	{
		return true;
	}

	for (const UE::Core::FVersePath& RootVersePath : ListedRootVersePaths)
	{
		if (RootVersePath.IsBaseOf(VersePath))
		{
			return true;
		}
	}

	return false;
}

TSharedPtr<FVersePathEntry> SVersePathPicker::FindEntry(const UE::Core::FVersePath& InVersePath) const
{
	// Trap: a row index is good for one generation, and the entries are those of ShownGeneration. The rows past the
	// pages shown have no entry.
	if (!Listing.IsValid() || Listing->GetGeneration() != ShownGeneration)
	{
		return nullptr;
	}

	const int32 RowIndex = Listing->FindRow(InVersePath);
	return VersePaths.IsValidIndex(RowIndex) ? VersePaths[RowIndex] : nullptr;
}

bool SVersePathPicker::TrySelectVersePath(const UE::Core::FVersePath& InVersePath)
{
	TSharedPtr<FVersePathEntry> Match = FindEntry(InVersePath);

	if (!Match.IsValid())
	{
		// Not among the rows shown, or not read yet: the model is asked about this one path instead of waiting for the list.
		const EVersePathKind Kind = FindListedKind(InVersePath);
		if (Kind == EVersePathKind::Unknown)
		{
			return false;
		}

		Match = MakeShared<FVersePathEntry>();
		Match->VersePath = InVersePath;
		Match->Kind = Kind;

		// The checkbox is bound to bShowAllPaths, so it shows what happened.
		if (!bShowAllPaths && !IsInListingScope(InVersePath))
		{
			bShowAllPaths = true;
			Refresh();
		}
	}

	SelectedVersePath = Match;

	return true;
}

UE::Core::FVersePath SVersePathPicker::GetSelectedVersePath() const
{
	return SelectedVersePath.IsValid() ? SelectedVersePath->VersePath : UE::Core::FVersePath();
}

void SVersePathPicker::UpdateHighlight()
{
	// Enter picks the highlighted row, so a typed filter always highlights its first match.
	if (Filter.IsEmpty())
	{
		// Trap: the selection may be an entry of its own, which the list view does not hold.
		HighlightEntry(SelectedVersePath.IsValid() ? FindEntry(SelectedVersePath->VersePath) : nullptr);
	}
	else if (VersePaths.IsEmpty())
	{
		HighlightEntry(nullptr);
	}
	else
	{
		HighlightEntry(VersePaths[0]);
	}
}

void SVersePathPicker::PickEntry(const TSharedPtr<FVersePathEntry>& Entry)
{
	if (!Entry.IsValid())
	{
		return;
	}

	ComboButton->SetIsOpen(false);

	// By path: the selection may be an entry of its own for the same path.
	if (SelectedVersePath.IsValid() && SelectedVersePath->VersePath == Entry->VersePath)
	{
		return;
	}

	SelectedVersePath = Entry;

	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const FString FilePath = CodeModelSubsystem != nullptr && Entry->Kind != EVersePathKind::Module
		? CodeModelSubsystem->GetCodeModel().Source().GetClassSourceFilePath(Entry->VersePath)
		: FString();
	UE_LOGF(LogVerseCodeModelDebugger, Log, "Verse path selected: '%ls' -> '%ls'", *SelectedVersePath->VersePath, *FilePath);

	OnVersePathSelected.ExecuteIfBound(*SelectedVersePath);
}

TSharedPtr<FVersePathEntry> SVersePathPicker::GetHighlightedEntry() const
{
	const TArray<TSharedPtr<FVersePathEntry>> Highlighted = ListView->GetSelectedItems();
	if (Highlighted.IsEmpty())
	{
		return nullptr;
	}

	return Highlighted[0];
}

void SVersePathPicker::HighlightEntry(const TSharedPtr<FVersePathEntry>& Entry)
{
	if (!Entry.IsValid())
	{
		ListView->ClearSelection();
		return;
	}

	ListView->SetSelection(Entry, ESelectInfo::OnNavigation);
	ListView->RequestScrollIntoView(Entry);
}

void SVersePathPicker::MoveHighlight(int32 Offset)
{
	if (VersePaths.IsEmpty())
	{
		return;
	}

	// With nothing highlighted the index is INDEX_NONE, which either direction clamps onto the first row.
	const int32 Index = VersePaths.IndexOfByKey(GetHighlightedEntry());

	HighlightEntry(VersePaths[FMath::Clamp(Index + Offset, 0, VersePaths.Num() - 1)]);
}

void SVersePathPicker::OnMenuOpenChanged(bool bIsOpen)
{
	if (!bIsOpen)
	{
		return;
	}

	Filter.Reset();
	SearchBox->SetText(FText::GetEmpty());

	Refresh();
	UpdateHighlight();
}

TSharedRef<ITableRow> SVersePathPicker::OnGenerateRow(TSharedPtr<FVersePathEntry> Entry, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(STableRow<TSharedPtr<FVersePathEntry>>, OwnerTable)
		.Style(&FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("ComboBox.Row"))
		.Padding(FAppStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox").MenuRowPadding)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(STextBlock)
				.Text(Entry.IsValid() ? Entry->VersePath.AsText() : FText::GetEmpty())
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(12.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Text(Entry.IsValid() ? UE::VerseCodeModelDebugger::GetVersePathKindText(Entry->Kind) : FText::GetEmpty())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		];
}

void SVersePathPicker::OnEntryClicked(TSharedPtr<FVersePathEntry> Entry)
{
	PickEntry(Entry);
}

void SVersePathPicker::OnFilterTextChanged(const FText& NewText)
{
	Filter = NewText.ToString();
	Refresh();
}

void SVersePathPicker::OnFilterTextCommitted(const FText& NewText, ETextCommit::Type CommitType)
{
	if (CommitType == ETextCommit::OnEnter)
	{
		PickEntry(GetHighlightedEntry());
	}
}

FReply SVersePathPicker::OnSearchBoxKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent)
{
	if (KeyEvent.GetKey() == EKeys::Down)
	{
		MoveHighlight(1);
		return FReply::Handled();
	}

	if (KeyEvent.GetKey() == EKeys::Up)
	{
		MoveHighlight(-1);
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

FReply SVersePathPicker::OnListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent)
{
	if (KeyEvent.GetKey() == EKeys::Enter)
	{
		PickEntry(GetHighlightedEntry());
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

ECheckBoxState SVersePathPicker::GetShowAllPathsState() const
{
	return bShowAllPaths ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

void SVersePathPicker::OnShowAllPathsChanged(ECheckBoxState NewState)
{
	bShowAllPaths = NewState == ECheckBoxState::Checked;
	Refresh();

	// The click gave the checkbox the keyboard focus; typing should go on filtering.
	FSlateApplication::Get().SetKeyboardFocus(SearchBox);
}

TSharedRef<SWidget> SVersePathPicker::MakeKindToggle(EVersePathKind Kind, const FText& Label)
{
	return SNew(SCheckBox)
		.Padding(FMargin(4.0f, 0.0f, 12.0f, 0.0f))
		.IsChecked(this, &SVersePathPicker::GetKindState, Kind)
		.OnCheckStateChanged(this, &SVersePathPicker::OnKindChanged, Kind)
		[
			SNew(STextBlock)
			.Text(Label)
		];
}

ECheckBoxState SVersePathPicker::GetKindState(EVersePathKind Kind) const
{
	return HiddenKinds.Contains(Kind) ? ECheckBoxState::Unchecked : ECheckBoxState::Checked;
}

void SVersePathPicker::OnKindChanged(ECheckBoxState NewState, EVersePathKind Kind)
{
	if (NewState == ECheckBoxState::Checked)
	{
		HiddenKinds.Remove(Kind);
	}
	else
	{
		HiddenKinds.Add(Kind);
	}

	Refresh();

	// As for the show-all checkbox: typing should go on filtering.
	FSlateApplication::Get().SetKeyboardFocus(SearchBox);
}

FReply SVersePathPicker::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton || !SelectedVersePath.IsValid())
	{
		return FReply::Unhandled();
	}

	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("CopyVersePath", "Copy Verse Path"),
		LOCTEXT("CopyVersePathToolTip", "Copy the selected Verse path to the clipboard"),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy"),
		FUIAction(FExecuteAction::CreateSP(this, &SVersePathPicker::CopySelectedVersePath)));

	FSlateApplication::Get().PushMenu(
		AsShared(),
		MouseEvent.GetEventPath() != nullptr ? *MouseEvent.GetEventPath() : FWidgetPath(),
		MenuBuilder.MakeWidget(),
		MouseEvent.GetScreenSpacePosition(),
		FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));

	return FReply::Handled();
}

void SVersePathPicker::CopySelectedVersePath() const
{
	if (SelectedVersePath.IsValid())
	{
		FPlatformApplicationMisc::ClipboardCopy(*SelectedVersePath->VersePath.ToString());
	}
}

void SVersePathPicker::SetOnVersePathSelected(FOnVersePathSelected InDelegate)
{
	OnVersePathSelected = MoveTemp(InDelegate);
}

FText SVersePathPicker::GetSelectedPathText() const
{
	if (SelectedVersePath.IsValid())
	{
		return SelectedVersePath->VersePath.AsText();
	}

	if (VersePaths.IsEmpty() && IsReading())
	{
		return LOCTEXT("ReadingVersePaths", "Reading the Verse paths...");
	}

	// An empty list says nothing of the program while a filter or a kind toggle narrows it.
	return VersePaths.IsEmpty() && Filter.IsEmpty() && HiddenKinds.IsEmpty()
		? LOCTEXT("NoVersePaths", "No Verse paths - build Verse to populate them")
		: LOCTEXT("SelectVersePath", "Select a Verse path");
}

FText SVersePathPicker::GetCountText() const
{
	if (!Listing.IsValid())
	{
		return FText::GetEmpty();
	}

	const FText ShownNum = FText::AsNumber(VersePaths.Num());
	const FText RowNum = FText::AsNumber(Listing->Num());
	switch (Listing->GetState())
	{
	case EVerseCodeModelListingState::Reading:
		return FText::Format(LOCTEXT("VersePathCountReading", "{0} shown, of the list before"), ShownNum);

	case EVerseCodeModelListingState::ReadingMore:
		return FText::Format(LOCTEXT("VersePathCountCounting", "{0} of {1} shown, counting..."), ShownNum, RowNum);

	case EVerseCodeModelListingState::Ready:
		return VersePaths.Num() < Listing->Num()
			? FText::Format(LOCTEXT("VersePathCountSome", "{0} of {1} shown"), ShownNum, RowNum)
			: FText::Format(LOCTEXT("VersePathCountAll", "{0} Verse paths"), ShownNum);
	}

	checkf(false, TEXT("Unhandled listing state %d"), static_cast<int32>(Listing->GetState()));
	return FText::GetEmpty();
}

EVisibility SVersePathPicker::GetShowMoreVisibility() const
{
	return Listing.IsValid() && VersePaths.Num() < Listing->Num() ? EVisibility::Visible : EVisibility::Collapsed;
}

FText SVersePathPicker::GetReadingStatusText() const
{
	return Listing.IsValid() ? UE::VerseCodeModelDebugger::GetListingProgressText(*Listing) : FText::GetEmpty();
}

TOptional<float> SVersePathPicker::GetReadingFraction() const
{
	return Listing.IsValid() ? UE::VerseCodeModelDebugger::GetListingProgressFraction(*Listing) : TOptional<float>();
}

EVisibility SVersePathPicker::GetReadingStatusVisibility() const
{
	return IsReading() ? EVisibility::Visible : EVisibility::Collapsed;
}

#undef LOCTEXT_NAMESPACE
