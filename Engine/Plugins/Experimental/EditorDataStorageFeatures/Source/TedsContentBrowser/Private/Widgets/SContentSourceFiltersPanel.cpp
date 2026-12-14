// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourceFiltersPanel.h"

#include "ContentSourceItemFilter.h"
#include "ContentSourceSearch.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "SContentSourcePillBar.h"
#include "SNavigableContentView.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "NavigableContentView"

namespace TedsContentBrowser::Private
{
	void SContentSourceFiltersPanel::Construct(const FArguments& InArgs, const TSharedRef<SNavigableContentView>& InView)
	{
		View = InView;
		const TSharedRef<FContentSourceSearch> InSearch = InView->GetSearch();
		Search = InSearch;
		InSearch->OnSearchBadgesChanged.AddSP(this, &SContentSourceFiltersPanel::RebuildFilters);
		InView->OnPinnedQueriesChanged.AddSP(this, &SContentSourceFiltersPanel::RebuildFilters);

		ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Right)
			.Padding(2.f)
			[
				SNew(SComboButton)
				.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButtonWithIcon"))
				.HasDownArrow(false)
				.ToolTipText(LOCTEXT("PinFilterToolTip", "Pin filters to this panel"))
				.OnGetMenuContent(InView, &SNavigableContentView::MakePinnedFilterMenu)
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.Plus"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				SNew(SScrollBox)
				// The pills, then the filters
				+ SScrollBox::Slot()
				[
					SNew(SContentSourcePillBar, InSearch)
					.bVertical(true)
				]
				+ SScrollBox::Slot()
				[
					SAssignNew(FilterList, SVerticalBox)
				]
			]
		];
		RebuildFilters();
	}

	TArray<FString> SContentSourceFiltersPanel::GetFilterQueries() const
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedView || !PinnedSearch)
		{
			return {};
		}
		TArray<FString> Queries(PinnedView->GetPinnedQueries());
		for (const FSearchBadgeQuery& Badge : PinnedSearch->GetSearchBadges())
		{
			if (!PinnedView->IsQueryPinned(Badge.GetQueryText()))
			{
				Queries.Add(Badge.GetQueryText());
			}
		}
		return Queries;
	}

	void SContentSourceFiltersPanel::RebuildFilters()
	{
		if (!FilterList)
		{
			return;
		}
		FilterList->ClearChildren();
		const TArray<FString> Queries = GetFilterQueries();
		if (Queries.IsEmpty())
		{
			FilterList->AddSlot()
				.AutoHeight()
				.Padding(6.f)
				[
					SNew(STextBlock)
					.AutoWrapText(true)
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text(LOCTEXT("NoFilters", "Pin filters with +, or add them in the filter menu of the search box."))
				];
			return;
		}
		for (const FString& Query : Queries)
		{
			FilterList->AddSlot()
				.AutoHeight()
				// The padding of the vertical filter box of SBasicFilterBar
				.Padding(4.f, 2.f)
				[
					MakeFilterRow(Query)
				];
		}
	}

	TSharedRef<SWidget> SContentSourceFiltersPanel::MakeFilterRow(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return SNullWidget::NullWidget;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(Query);
		const FSearchBadgeQuery* Badge = PinnedSearch->GetSearchBadges().IsValidIndex(BadgeIndex) ? &PinnedSearch->GetSearchBadges()[BadgeIndex] : nullptr;
		const bool bIsOn = Badge && Badge->bIsActive;
		const FLinearColor Color = Badge && Badge->Filter ? Badge->Filter->GetColor() : FLinearColor::Gray;
		const FText BaseToolTip = Badge && Badge->Filter ? Badge->Filter->GetToolTipText() : FText::GetEmpty();
		const FText ToolTip = FText::Format(
			LOCTEXT("FilterToolTip", "{0}\nClick to turn it on or off. Ctrl+click for only this filter. Alt+click to show or to hide its items"),
			BaseToolTip.IsEmpty() ? FText::FromString(Query) : BaseToolTip);
		const FText Label = FText::FromString(Badge ? Badge->ToString() : Query);

		// The filter pill of SBasicFilterBar::SFilter, in its Default style. Its text moves down while pressed
		const TSharedRef<TWeakPtr<SCheckBox>> WeakCheckBox = MakeShared<TWeakPtr<SCheckBox>>();
		const TSharedRef<SCheckBox> CheckBox = SNew(SCheckBox)
			.Style(FAppStyle::Get(), "FilterBar.FilterButton")
			.ToolTipText(ToolTip)
			.CheckBoxContentUsesAutoWidth(false)
			.IsChecked(bIsOn ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
			.OnCheckStateChanged_Lambda([this, Query](ECheckBoxState)
			{
				OnFilterClicked(Query);
			})
			[
				SNew(SBorder)
				.Padding(1.f)
				.BorderImage(FAppStyle::Get().GetBrush("FilterBar.FilterBackground"))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("FilterBar.FilterImage"))
						.ColorAndOpacity(bIsOn ? FSlateColor(Color) : FAppStyle::Get().GetSlateColor("Colors.Recessed"))
					]
					+ SHorizontalBox::Slot()
					.Padding(TAttribute<FMargin>::CreateLambda([WeakCheckBox]()
					{
						const TSharedPtr<SCheckBox> PinnedCheckBox = WeakCheckBox->Pin();
						return PinnedCheckBox && PinnedCheckBox->IsPressed() ? FMargin(4.f, 2.f, 4.f, 0.f) : FMargin(4.f, 1.f, 4.f, 1.f);
					}))
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(Label)
						.IsEnabled(bIsOn)
					]
				]
			];
		*WeakCheckBox = CheckBox;

		return SNew(SBorder)
			.BorderImage(FAppStyle::GetNoBrush())
			.Padding(0.f)
			.OnMouseButtonUp_Lambda([this, Query](const FGeometry&, const FPointerEvent& MouseEvent)
			{
				if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
				{
					return FReply::Unhandled();
				}
				if (const TSharedPtr<SWidget> Menu = MakeFilterContextMenu(Query))
				{
					FSlateApplication::Get().PushMenu(
						AsShared(),
						MouseEvent.GetEventPath() ? *MouseEvent.GetEventPath() : FWidgetPath(),
						Menu.ToSharedRef(),
						MouseEvent.GetScreenSpacePosition(),
						FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
				}
				return FReply::Handled();
			})
			[
				CheckBox
			];
	}

	void SContentSourceFiltersPanel::OnFilterClicked(const FString& Query)
	{
		const FModifierKeysState Modifiers = FSlateApplication::Get().GetModifierKeys();
		if (Modifiers.IsAltDown())
		{
			InvertFilter(Query);
		}
		else if (Modifiers.IsControlDown())
		{
			ShowOnlyFilter(Query);
		}
		else
		{
			ToggleFilter(Query);
		}
	}

	void SContentSourceFiltersPanel::TurnOnFilter(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(Query);
		if (BadgeIndex == INDEX_NONE)
		{
			PinnedSearch->AddSearchBadge(Query);
		}
		else if (!PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
		{
			PinnedSearch->ToggleSearchBadge(BadgeIndex);
		}
	}

	void SContentSourceFiltersPanel::ToggleFilter(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(Query);
		if (BadgeIndex == INDEX_NONE)
		{
			PinnedSearch->AddSearchBadge(Query);
		}
		else
		{
			// The badge stays when turned off, so the filter keeps its place and whether it hides its items
			PinnedSearch->ToggleSearchBadge(BadgeIndex);
		}
	}

	void SContentSourceFiltersPanel::InvertFilter(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 BadgeIndex = PinnedSearch->FindSearchBadge(Query);
		if (BadgeIndex == INDEX_NONE)
		{
			PinnedSearch->AddSearchBadge(FString::Printf(TEXT("not(%s)"), *Query));
			return;
		}
		if (!PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
		{
			PinnedSearch->ToggleSearchBadge(BadgeIndex);
		}
		PinnedSearch->InvertSearchBadge(BadgeIndex);
	}

	static void TurnOffPills(FContentSourceSearch& InSearch)
	{
		TArray<int32> ActivePillIds;
		for (const FSearchPill& Pill : InSearch.GetSearchPills())
		{
			if (Pill.bIsActive)
			{
				ActivePillIds.Add(Pill.Id);
			}
		}
		for (const int32 PillId : ActivePillIds)
		{
			InSearch.ToggleSearchPill(PillId);
		}
	}

	void SContentSourceFiltersPanel::ShowOnlyFilter(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		const int32 OnlyIndex = PinnedSearch->FindSearchBadge(Query);
		for (int32 BadgeIndex = 0; BadgeIndex < PinnedSearch->GetSearchBadges().Num(); ++BadgeIndex)
		{
			if (BadgeIndex != OnlyIndex && PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
			{
				PinnedSearch->ToggleSearchBadge(BadgeIndex);
			}
		}
		TurnOffPills(*PinnedSearch);
		TurnOnFilter(Query);
	}

	void SContentSourceFiltersPanel::TurnOffAllFilters()
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		for (int32 BadgeIndex = 0; BadgeIndex < PinnedSearch->GetSearchBadges().Num(); ++BadgeIndex)
		{
			if (PinnedSearch->GetSearchBadges()[BadgeIndex].bIsActive)
			{
				PinnedSearch->ToggleSearchBadge(BadgeIndex);
			}
		}
		TurnOffPills(*PinnedSearch);
	}

	TSharedPtr<SWidget> SContentSourceFiltersPanel::MakeFilterContextMenu(const FString& Query)
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView)
		{
			return nullptr;
		}
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyFilter", "Show Only This Filter"),
			LOCTEXT("ShowOnlyFilterToolTip", "Turn this filter on and the others off"),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this, Query]() { ShowOnlyFilter(Query); })));
		MenuBuilder.AddMenuEntry(
			LOCTEXT("InvertFilter", "Invert"),
			LOCTEXT("InvertFilterToolTip", "Hide the items of this filter instead of showing them, and back"),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this, Query]() { InvertFilter(Query); })));
		MenuBuilder.AddMenuEntry(
			LOCTEXT("TurnOffAllFilters", "Turn Off All Filters"),
			LOCTEXT("TurnOffAllFiltersToolTip", "Turn off every filter of the panel"),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &SContentSourceFiltersPanel::TurnOffAllFilters)));
		MenuBuilder.AddSeparator();
		if (PinnedView->IsQueryPinned(Query))
		{
			MenuBuilder.AddMenuEntry(
				LOCTEXT("UnpinFilter", "Unpin"),
				LOCTEXT("UnpinFilterToolTip", "Remove this filter from the panel and from the search"),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Query]()
				{
					if (const TSharedPtr<SNavigableContentView> MenuView = View.Pin())
					{
						MenuView->UnpinFilter(Query);
					}
				})));
		}
		else
		{
			MenuBuilder.AddMenuEntry(
				LOCTEXT("PinFilter", "Pin"),
				LOCTEXT("PinFilterEntryToolTip", "Keep this filter in the panel when it is off"),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Query]()
				{
					if (const TSharedPtr<SNavigableContentView> MenuView = View.Pin())
					{
						MenuView->PinFilter(Query);
					}
				})));
			MenuBuilder.AddMenuEntry(
				LOCTEXT("RemoveFilter", "Remove"),
				LOCTEXT("RemoveFilterToolTip", "Remove this filter from the search"),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Query]()
				{
					if (const TSharedPtr<FContentSourceSearch> MenuSearch = Search.Pin())
					{
						MenuSearch->RemoveSearchBadge(MenuSearch->FindSearchBadge(Query));
					}
				})));
		}
		return MenuBuilder.MakeWidget();
	}
}

#undef LOCTEXT_NAMESPACE
