// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourceFilterPopover.h"

#include "Algo/StableSort.h"
#include "ContentSourceSearch.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "ContentSourceFilterPopover"

namespace TedsContentBrowser::Private
{
	namespace FilterPopoverLayout
	{
		constexpr float Width = 560.f;
		constexpr float KeyListWidth = 160.f;
		constexpr float ListHeight = 300.f;
	}

	void SContentSourceFilterPopover::Construct(const FArguments& InArgs, const TSharedRef<FContentSourceSearch>& InSearch)
	{
		Search = InSearch;
		bHidesRows = InArgs._bHidesRows;
		EditedQueries = InArgs._EditedQueries;
		OnDone = InArgs._OnDone;
		SelectedKey = InArgs._InitialKey;
		InSearch->UpdateQueryKeys();

		SAssignNew(KeyList, SListView<TSharedPtr<FString>>)
			.ListItemsSource(&KeyItems)
			.SelectionMode(ESelectionMode::Single)
			.OnGenerateRow(this, &SContentSourceFilterPopover::MakeKeyRow)
			.OnSelectionChanged_Lambda([this](TSharedPtr<FString> Key, ESelectInfo::Type)
			{
				if (Key && *Key != SelectedKey)
				{
					SelectedKey = *Key;
					UpdateValues();
				}
			});
		// Up and Down move the selected value, which Space toggles
		SAssignNew(ValueList, SListView<TSharedPtr<FString>>)
			.ListItemsSource(&ValueItems)
			.SelectionMode(ESelectionMode::Single)
			.OnGenerateRow(this, &SContentSourceFilterPopover::MakeValueRow)
			.OnKeyDownHandler(this, &SContentSourceFilterPopover::HandleValueListKeyDown);

		ChildSlot
		[
			SNew(SBox)
			.WidthOverride(FilterPopoverLayout::Width)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(6.f)
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText_Lambda([this]()
					{
						return SelectedKey.IsEmpty()
							? LOCTEXT("SearchHint", "Search filters")
							: FText::Format(LOCTEXT("SearchKeyValuesHint", "Search {0} values"), FText::FromString(SelectedKey));
					})
					.OnTextChanged_Lambda([this](const FText& Text)
					{
						SetFilterText(Text.ToString());
					})
					// The search box handles Enter, so OnKeyDown never sees it
					.OnTextCommitted_Lambda([this](const FText&, ETextCommit::Type CommitType)
					{
						if (CommitType == ETextCommit::OnEnter)
						{
							Close();
						}
					})
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.HeightOverride(FilterPopoverLayout::ListHeight)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							SNew(SBox)
							.WidthOverride(FilterPopoverLayout::KeyListWidth)
							[
								KeyList.ToSharedRef()
							]
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							SNew(SSeparator)
							.Orientation(Orient_Vertical)
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						[
							ValueList.ToSharedRef()
						]
					]
				]
				// Clear <key> on the left, Done on the right
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(6.f, 4.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.Text_Lambda([this]()
						{
							return FText::Format(LOCTEXT("ClearKeyButton", "Clear {0}"), FText::FromString(SelectedKey));
						})
						.IsEnabled_Lambda([this]()
						{
							return CountActiveValues(SelectedKey) > 0;
						})
						.OnClicked_Lambda([this]()
						{
							ClearSelectedKey();
							return FReply::Handled();
						})
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.HAlign(HAlign_Right)
					.VAlign(VAlign_Center)
					.Padding(8.f, 0.f)
					[
						SNew(STextBlock)
						.Text(LOCTEXT("PopoverKeysHint", "Up/Down move · Space toggle · Alt+Space exclude · Enter done"))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Font(FAppStyle::GetFontStyle("SmallFont"))
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton"))
						.Text(InArgs._DoneText.IsEmpty() ? LOCTEXT("DoneButton", "Done") : InArgs._DoneText)
						.OnClicked_Lambda([this]()
						{
							Close();
							return FReply::Handled();
						})
					]
				]
			]
		];
		UpdateKeys();
		// A content source can read its values over several frames, so the lists read them again for a few seconds
		RegisterActiveTimer(0.5f, FWidgetActiveTimerDelegate::CreateSPLambda(this, [this, RefreshesLeft = 20](double, float) mutable
		{
			const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
			if (!PinnedSearch || --RefreshesLeft <= 0)
			{
				return EActiveTimerReturnType::Stop;
			}
			auto CountValues = [&PinnedSearch]()
			{
				int32 Count = 0;
				for (const FQueryKeySuggestions& QueryKey : PinnedSearch->GetQueryKeys())
				{
					Count += QueryKey.Values.Num();
				}
				return Count;
			};
			// The lists keep their scroll and selection until the values change
			const int32 LastCount = CountValues();
			PinnedSearch->UpdateQueryKeys();
			if (CountValues() != LastCount)
			{
				UpdateKeys();
			}
			return EActiveTimerReturnType::Continue;
		}));
	}

	FReply SContentSourceFilterPopover::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
	{
		// From the search text: Down or Up moves to the values, and Enter is Done
		const FKey Key = InKeyEvent.GetKey();
		if ((Key == EKeys::Down || Key == EKeys::Up) && !ValueItems.IsEmpty())
		{
			const TSharedPtr<FString> Item = Key == EKeys::Down ? ValueItems[0] : ValueItems.Last();
			ValueList->SetSelection(Item, ESelectInfo::OnNavigation);
			ValueList->RequestScrollIntoView(Item);
			return FReply::Handled().SetUserFocus(ValueList.ToSharedRef(), EFocusCause::Navigation);
		}
		if (Key == EKeys::Enter)
		{
			Close();
			return FReply::Handled();
		}
		return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
	}

	FReply SContentSourceFilterPopover::HandleValueListKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
	{
		const TArray<TSharedPtr<FString>> Selected = ValueList->GetSelectedItems();
		if (InKeyEvent.GetKey() == EKeys::SpaceBar && !Selected.IsEmpty())
		{
			ToggleValue(SelectedKey, *Selected[0], InKeyEvent.IsAltDown());
			return FReply::Handled();
		}
		if (InKeyEvent.GetKey() == EKeys::Enter)
		{
			Close();
			return FReply::Handled();
		}
		return FReply::Unhandled();
	}

	void SContentSourceFilterPopover::ClearSelectedKey()
	{
		if (EditedQueries)
		{
			EditedQueries->RemoveAll([this](const FString& Query) { return IsEditedQueryOfKey(Query, SelectedKey); });
			return;
		}
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		for (int32 Index = PinnedSearch->GetSearchBadges().Num() - 1; Index >= 0; --Index)
		{
			if (PinnedSearch->GetSearchBadges()[Index].Key.Equals(SelectedKey, ESearchCase::IgnoreCase))
			{
				PinnedSearch->RemoveSearchBadge(Index);
			}
		}
	}

	void SContentSourceFilterPopover::Close()
	{
		if (OnDone.IsBound())
		{
			OnDone.Execute();
			return;
		}
		FSlateApplication::Get().DismissMenuByWidget(SharedThis(this));
	}

	int32 SContentSourceFilterPopover::FindEditedQuery(const FString& Key, const FString& Value, bool bInHidesRows) const
	{
		if (!EditedQueries)
		{
			return INDEX_NONE;
		}
		// The text only, as the check boxes ask on every frame
		const FString Query = FSearchBadgeQuery{ .Key = Key, .Value = Value, .bHidesRows = bInHidesRows }.ToString();
		return EditedQueries->IndexOfByPredicate([&Query](const FString& Edited) { return Edited.Equals(Query, ESearchCase::IgnoreCase); });
	}

	bool SContentSourceFilterPopover::IsEditedQueryOfKey(const FString& Query, const FString& Key) const
	{
		return Query.StartsWith(TEXT("not(") + Key + TEXT(":"), ESearchCase::IgnoreCase) || Query.StartsWith(Key + TEXT(":"), ESearchCase::IgnoreCase);
	}

	FReply SContentSourceFilterPopover::OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent)
	{
		// The menu focuses its content as it opens, so the user can type a search at once
		return FReply::Handled().SetUserFocus(SearchBox.ToSharedRef(), InFocusEvent.GetCause());
	}

	void SContentSourceFilterPopover::SetFilterText(const FString& Text)
	{
		FilterText = Text.TrimStartAndEnd();
		UpdateKeys();
	}

	void SContentSourceFilterPopover::SelectKey(const FString& Key)
	{
		SelectedKey = Key;
		UpdateKeys();
	}

	TArray<FString> SContentSourceFilterPopover::GetShownKeys() const
	{
		TArray<FString> Keys;
		for (const TSharedPtr<FString>& Key : KeyItems)
		{
			Keys.Add(*Key);
		}
		return Keys;
	}

	TArray<FString> SContentSourceFilterPopover::GetShownValues() const
	{
		TArray<FString> Values;
		for (const TSharedPtr<FString>& Value : ValueItems)
		{
			Values.Add(*Value);
		}
		return Values;
	}

	FString SContentSourceFilterPopover::MakeKeyLabel(const FString& Key)
	{
		FString Label = Key.Replace(TEXT("<"), TEXT("")).Replace(TEXT(">"), TEXT(""));
		if (!Label.IsEmpty())
		{
			Label[0] = FChar::ToUpper(Label[0]);
		}
		return Label;
	}

	int32 SContentSourceFilterPopover::FindBadge(const FString& Key, const FString& Value) const
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return INDEX_NONE;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value }.ToString());
		return BadgeIndex != INDEX_NONE && PinnedSearch->GetSearchBadges()[BadgeIndex].bHidesRows == bHidesRows ? BadgeIndex : INDEX_NONE;
	}

	TOptional<bool> SContentSourceFilterPopover::GetValueSign(const FString& Key, const FString& Value) const
	{
		if (EditedQueries)
		{
			if (FindEditedQuery(Key, Value, false) != INDEX_NONE)
			{
				return false;
			}
			return FindEditedQuery(Key, Value, true) != INDEX_NONE ? TOptional<bool>(true) : TOptional<bool>();
		}
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		const int32 BadgeIndex = PinnedSearch ? PinnedSearch->FindSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value }.ToString()) : INDEX_NONE;
		return BadgeIndex != INDEX_NONE ? TOptional<bool>(PinnedSearch->GetSearchBadges()[BadgeIndex].bHidesRows) : TOptional<bool>();
	}

	void SContentSourceFilterPopover::SetValueSign(const FString& Key, const FString& Value, TOptional<bool> bHides)
	{
		if (EditedQueries)
		{
			for (const bool bSign : { false, true })
			{
				const int32 Index = FindEditedQuery(Key, Value, bSign);
				if (Index != INDEX_NONE)
				{
					EditedQueries->RemoveAt(Index);
				}
			}
			if (bHides.IsSet())
			{
				EditedQueries->Add(FSearchBadgeQuery{ .Key = Key, .Value = Value, .bHidesRows = bHides.GetValue() }.ToString());
			}
			return;
		}
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value }.ToString());
		if (!bHides.IsSet())
		{
			if (BadgeIndex != INDEX_NONE)
			{
				PinnedSearch->RemoveSearchBadge(BadgeIndex);
			}
			return;
		}
		if (BadgeIndex == INDEX_NONE)
		{
			PinnedSearch->AddSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value, .bHidesRows = bHides.GetValue() }.ToString());
			return;
		}
		if (PinnedSearch->GetSearchBadges()[BadgeIndex].bHidesRows != bHides.GetValue())
		{
			PinnedSearch->InvertSearchBadge(BadgeIndex);
		}
		if (!PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
		{
			PinnedSearch->ToggleSearchBadge(BadgeIndex);
		}
	}

	void SContentSourceFilterPopover::ToggleValue(const FString& Key, const FString& Value, bool bExcludes)
	{
		const bool bSign = bExcludes != bHidesRows;
		TOptional<bool> Current = GetValueSign(Key, Value);
		// A badge turned off counts as off
		if (Current.IsSet() && !EditedQueries)
		{
			const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
			const int32 BadgeIndex = PinnedSearch ? PinnedSearch->FindSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value }.ToString()) : INDEX_NONE;
			Current = BadgeIndex != INDEX_NONE && PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive ? Current : TOptional<bool>();
		}
		// A click turns any value off, an Alt+click only an excluded one
		const bool bTurnsOff = Current.IsSet() && (!bExcludes || Current.GetValue() == bSign);
		SetValueSign(Key, Value, bTurnsOff ? TOptional<bool>() : TOptional<bool>(bSign));
	}

	ECheckBoxState SContentSourceFilterPopover::GetValueState(const FString& Key, const FString& Value) const
	{
		if (EditedQueries)
		{
			return FindEditedQuery(Key, Value, bHidesRows) != INDEX_NONE ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
		}
		const int32 BadgeIndex = FindBadge(Key, Value);
		if (BadgeIndex == INDEX_NONE)
		{
			return ECheckBoxState::Unchecked;
		}
		return Search.Pin()->GetSearchBadges()[BadgeIndex].bIsActive ? ECheckBoxState::Checked : ECheckBoxState::Undetermined;
	}

	void SContentSourceFilterPopover::SetValueChecked(const FString& Key, const FString& Value, bool bChecked)
	{
		if (EditedQueries)
		{
			// One sign for each value: a check replaces the query of the other sign
			for (const bool bSign : { false, true })
			{
				const int32 Index = FindEditedQuery(Key, Value, bSign);
				if (Index != INDEX_NONE && (!bChecked || bSign != bHidesRows))
				{
					EditedQueries->RemoveAt(Index);
				}
			}
			if (bChecked && FindEditedQuery(Key, Value, bHidesRows) == INDEX_NONE)
			{
				EditedQueries->Add(FSearchBadgeQuery{ .Key = Key, .Value = Value, .bHidesRows = bHidesRows }.ToString());
			}
			return;
		}
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 BadgeIndex = FindBadge(Key, Value);
		if (!bChecked)
		{
			if (BadgeIndex != INDEX_NONE)
			{
				PinnedSearch->RemoveSearchBadge(BadgeIndex);
			}
		}
		else if (BadgeIndex == INDEX_NONE)
		{
			// Replaces a badge of the other sign
			PinnedSearch->AddSearchBadge(FSearchBadgeQuery{ .Key = Key, .Value = Value, .bHidesRows = bHidesRows }.ToString());
		}
		else if (!PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
		{
			PinnedSearch->ToggleSearchBadge(BadgeIndex);
		}
	}

	int32 SContentSourceFilterPopover::CountActiveValues(const FString& Key) const
	{
		int32 Count = 0;
		if (EditedQueries)
		{
			for (const FString& Query : *EditedQueries)
			{
				Count += IsEditedQueryOfKey(Query, Key) ? 1 : 0;
			}
		}
		else if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
		{
			for (const FSearchBadgeQuery& Badge : PinnedSearch->GetSearchBadges())
			{
				Count += (Badge.bIsActive && Badge.Key.Equals(Key, ESearchCase::IgnoreCase)) ? 1 : 0;
			}
		}
		return Count;
	}

	void SContentSourceFilterPopover::UpdateKeys()
	{
		KeyItems.Reset();
		TSharedPtr<FString> SelectedItem;
		if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
		{
			for (const FQueryKeySuggestions& QueryKey : PinnedSearch->GetQueryKeys())
			{
				// A key with no value, such as path, is typed in the search box
				if (QueryKey.Values.IsEmpty())
				{
					continue;
				}
				const bool bMatches = FilterText.IsEmpty() || QueryKey.Key.Contains(FilterText)
					|| QueryKey.Values.ContainsByPredicate([this](const FString& Value) { return Value.Contains(FilterText); });
				if (!bMatches)
				{
					continue;
				}
				const TSharedPtr<FString>& Item = KeyItems.Add_GetRef(MakeShared<FString>(QueryKey.Key));
				if (QueryKey.Key.Equals(SelectedKey, ESearchCase::IgnoreCase))
				{
					SelectedItem = Item;
				}
			}
		}
		if (!SelectedItem && !KeyItems.IsEmpty())
		{
			SelectedItem = KeyItems[0];
		}
		SelectedKey = SelectedItem ? *SelectedItem : FString();
		KeyList->RequestListRefresh();
		if (SelectedItem)
		{
			KeyList->SetSelection(SelectedItem, ESelectInfo::Direct);
		}
		UpdateValues();
	}

	void SContentSourceFilterPopover::UpdateValues()
	{
		ValueItems.Reset();
		if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
		{
			for (const FQueryKeySuggestions& QueryKey : PinnedSearch->GetQueryKeys())
			{
				if (!QueryKey.Key.Equals(SelectedKey, ESearchCase::IgnoreCase))
				{
					continue;
				}
				// A key which matches the search shows all its values, and the values which start with the search come first
				const bool bKeyMatches = FilterText.IsEmpty() || QueryKey.Key.Contains(FilterText);
				TArray<TPair<int32, FString>> RankedValues;
				for (const FString& Value : QueryKey.Values)
				{
					if (bKeyMatches || Value.Contains(FilterText))
					{
						RankedValues.Emplace(FilterText.IsEmpty() || Value.StartsWith(FilterText) ? 0 : 1, Value);
					}
				}
				Algo::StableSortBy(RankedValues, [](const TPair<int32, FString>& Ranked) { return Ranked.Key; });
				for (const TPair<int32, FString>& Ranked : RankedValues)
				{
					ValueItems.Add(MakeShared<FString>(Ranked.Value));
				}
			}
		}
		ValueList->RequestListRefresh();
	}

	TSharedRef<ITableRow> SContentSourceFilterPopover::MakeKeyRow(TSharedPtr<FString> Key, const TSharedRef<STableViewBase>& OwnerTable)
	{
		return SNew(STableRow<TSharedPtr<FString>>, OwnerTable)
			.Padding(FMargin(6.f, 3.f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(MakeKeyLabel(*Key)))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.Text_Lambda([this, Key]()
					{
						const int32 Count = CountActiveValues(*Key);
						return Count > 0 ? FText::AsNumber(Count) : FText::GetEmpty();
					})
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			];
	}

	TSharedRef<ITableRow> SContentSourceFilterPopover::MakeValueRow(TSharedPtr<FString> Value, const TSharedRef<STableViewBase>& OwnerTable)
	{
		return SNew(STableRow<TSharedPtr<FString>>, OwnerTable)
			.Padding(FMargin(6.f, 2.f))
			[
				MakeValueCheckBox(SelectedKey, *Value, SNew(STextBlock).Text(FText::FromString(*Value)))
			];
	}

	TSharedRef<SWidget> SContentSourceFilterPopover::MakeValueCheckBox(const FString& Key, const FString& Value, const TSharedRef<SWidget>& Label)
	{
		auto IsExcluded = [this, Key, Value]()
		{
			const TOptional<bool> Sign = GetValueSign(Key, Value);
			return Sign.IsSet() && Sign.GetValue();
		};
		return SNew(SBorder)
			.BorderImage(FAppStyle::GetNoBrush())
			.Padding(0.f)
			.OnMouseButtonUp_Lambda([this, Key, Value, IsExcluded](const FGeometry&, const FPointerEvent& MouseEvent)
			{
				if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
				{
					return FReply::Unhandled();
				}
				FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
				MenuBuilder.AddMenuEntry(
					LOCTEXT("ExcludeValue", "Exclude"),
					LOCTEXT("ExcludeValueToolTip", "Hide the items of this value instead of showing them (Alt+click)"),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.X"),
					FUIAction(
						FExecuteAction::CreateLambda([this, Key, Value]() { ToggleValue(Key, Value, /*bExcludes*/ !bHidesRows); }),
						FCanExecuteAction(),
						FIsActionChecked::CreateLambda([IsExcluded]() { return IsExcluded(); })),
					NAME_None,
					EUserInterfaceActionType::ToggleButton);
				FSlateApplication::Get().PushMenu(
					AsShared(),
					MouseEvent.GetEventPath() ? *MouseEvent.GetEventPath() : FWidgetPath(),
					MenuBuilder.MakeWidget(),
					MouseEvent.GetScreenSpacePosition(),
					FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
				return FReply::Handled();
			})
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					SNew(SCheckBox)
					.ToolTipText(LOCTEXT("ValueCheckBoxToolTip", "Click to show these items. Alt+click or right-click to exclude them"))
					.IsChecked_Lambda([this, Key, Value, IsExcluded]()
					{
						// An excluded value shows the X instead of the check mark
						return IsExcluded() ? ECheckBoxState::Unchecked : GetValueState(Key, Value);
					})
					.OnCheckStateChanged_Lambda([this, Key, Value](ECheckBoxState)
					{
						ToggleValue(Key, Value, FSlateApplication::Get().GetModifierKeys().IsAltDown());
					})
					[
						Label
					]
				]
				// Over the box of the check box, which is 16 wide in its style
				+ SOverlay::Slot()
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(16.f)
					.HAlign(HAlign_Center)
					.Visibility_Lambda([IsExcluded]() { return IsExcluded() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
					[
						SNew(SImage)
						.Image(FAppStyle::GetBrush("Icons.X"))
						.DesiredSizeOverride(FVector2D(12.f, 12.f))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
			];
	}
}

#undef LOCTEXT_NAMESPACE
