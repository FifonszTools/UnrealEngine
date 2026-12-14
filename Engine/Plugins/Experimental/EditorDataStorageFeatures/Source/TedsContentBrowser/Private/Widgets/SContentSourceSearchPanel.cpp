// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourceSearchPanel.h"

#include "Algo/AnyOf.h"
#include "ContentBrowserToolBar.h"
#include "ContentSourceItemFilter.h"
#include "ContentSourceSearch.h"
#include "Layout/WidgetPath.h"
#include "SContentSourcePillBar.h"
#include "SContentSourceSearchBox.h"
#include "SNavigableContentView.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SLayeredImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"

#define LOCTEXT_NAMESPACE "NavigableContentView"

namespace TedsContentBrowser::Private
{
	namespace SearchPanelLayout
	{
		// The minimum and maximum widths of the search box of SContentBrowser
		constexpr float SearchBoxMinWidth = 180.f;
		constexpr float SearchBoxMaxWidth = 640.f;

		// The filter icon, with the badge of the filter button of SBasicFilterBar while a badge or a pill is on
		static TSharedRef<SWidget> MakeFilterImage(const TWeakPtr<FContentSourceSearch>& WeakSearch)
		{
			const TSharedRef<SLayeredImage> FilterImage = SNew(SLayeredImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Filter"))
				.ColorAndOpacity(FSlateColor::UseForeground());
			FilterImage->AddLayer(TAttribute<const FSlateBrush*>::CreateLambda([WeakSearch]() -> const FSlateBrush*
			{
				if (const TSharedPtr<FContentSourceSearch> PinnedSearch = WeakSearch.Pin())
				{
					const bool bHasActiveBadge = Algo::AnyOf(PinnedSearch->GetSearchBadges(), [](const FSearchBadgeQuery& Badge) { return Badge.bIsActive; });
					const bool bHasActivePill = Algo::AnyOf(PinnedSearch->GetSearchPills(), [](const FSearchPill& Pill) { return Pill.bIsActive; });
					if (bHasActiveBadge || bHasActivePill)
					{
						return FAppStyle::Get().GetBrush("Icons.BadgeModified");
					}
				}
				return nullptr;
			}));
			return FilterImage;
		}
	}

	void SContentSourceSearchPanel::Construct(const FArguments& InArgs, const TSharedRef<SNavigableContentView>& InView)
	{
		const TSharedRef<FContentSourceSearch> InSearch = InView->GetSearch();
		Search = InSearch;
		View = InView;
		InSearch->OnSearchBadgesChanged.AddSP(this, &SContentSourceSearchPanel::ShowSearchBadges);
		InView->OnFiltersPanelShownChanged.AddSP(this, &SContentSourceSearchPanel::ShowSearchBadges);
		InSearch->OnSearchTextChanged.AddSP(this, &SContentSourceSearchPanel::ShowSearchText);

		SAssignNew(SearchBox, SContentSourceSearchBox)
			.HintText(InView, &SNavigableContentView::GetSearchHintText)
			.OnTextChanged_Lambda([this](const FText& Text)
			{
				if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
				{
					const FString RemainingText = PinnedSearch->SetSearchText(Text);
					if (RemainingText != Text.ToString())
					{
						SearchBox->SetText(FText::FromString(RemainingText));
					}
				}
			})
			.OnTextCommitted_Lambda([this](const FText& Text, ETextCommit::Type)
			{
				if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
				{
					const FString RemainingText = PinnedSearch->CommitSearchText(Text);
					if (RemainingText != Text.ToString())
					{
						SearchBox->SetText(FText::FromString(RemainingText));
					}
				}
			})
			.OnGetSuggestions(InSearch, &FContentSourceSearch::GetSearchSuggestions)
			.OnRecentSearchChosen_Lambda([this](const FRecentSearch& RecentSearch)
			{
				const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
				const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
				// While the Filters panel shows the filters, the box records no badge, so a recent search with no badge keeps the filters
				if (PinnedSearch && PinnedView && !PinnedView->ShowsFiltersPanel() && !RecentSearch.Badges.IsEmpty())
				{
					TArray<FString> Queries;
					for (const FSearchBoxBadge& Badge : RecentSearch.Badges)
					{
						Queries.Add(Badge.Query);
					}
					// The badges which are off stay, as the box doesn't show them
					PinnedSearch->SetActiveSearchBadges(Queries);
				}
			});

		// The filter button of SContentBrowser, whose popover builds a pill
		const TSharedRef<SWidget> FilterButton = SNew(SComboButton)
			.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButtonWithIcon"))
			.ForegroundColor(FSlateColor::UseStyle())
			.ToolTipText(LOCTEXT("AddFilterToolTip", "Add a filter pill"))
			.OnGetMenuContent_Lambda([this]()
			{
				const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
				return PinnedSearch ? MakePillBuilder(PinnedSearch.ToSharedRef(), FString()) : SNullWidget::NullWidget;
			})
			.ContentPadding(FMargin(1.f, 0.f))
			.ButtonContent()
			[
				SearchPanelLayout::MakeFilterImage(InSearch)
			];

		// The search row of the toolbar of SContentBrowser: the pills follow the buttons after the search box, or go below
		FContentBrowserToolBarBuilder ToolBar;

		ToolBar.BeginSection("Filter", /*bSectionShouldHaveSeparator*/ false, FContentBrowserToolBarBuilder::MakeSectionResizeParams(10, false));
		{
			FMenuEntryStyleParams StyleParams;
			StyleParams.HorizontalAlignment = HAlign_Left;
			StyleParams.SizeRule = FSizeParam::SizeRule_Auto;
			ToolBar.AddWidget(
				SAssignNew(FilterButtonBox, SBox)
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Center)
				.Padding(0.f, 0.f, 4.f, 0.f)
				[
					FilterButton
				],
				StyleParams, NAME_None, /*bInSearchable*/ false, FNewMenuDelegate(),
				// An attribute, because OnFocusChanging reads the query keys of the content source again
				TAttribute<EVisibility>::CreateSPLambda(this, [this]()
				{
					const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
					return (PinnedSearch && PinnedSearch->HasQueryKeys()) ? EVisibility::Visible : EVisibility::Collapsed;
				}));
		}
		ToolBar.EndSection();

		ToolBar.BeginSection("Search", /*bSectionShouldHaveSeparator*/ false, FContentBrowserToolBarBuilder::MakeSectionResizeParams(10, true));
		{
			FMenuEntryStyleParams StyleParams;
			StyleParams.SizeRule = FSizeParam::SizeRule_StretchContent;
			StyleParams.FillSize = 1.f;
			StyleParams.MinimumSize = SearchPanelLayout::SearchBoxMinWidth;
			StyleParams.MaximumSize = SearchPanelLayout::SearchBoxMaxWidth;
			StyleParams.DesiredWidthOverride = FOptionalSize(SearchPanelLayout::SearchBoxMaxWidth);
			ToolBar.AddWidget(SearchBox.ToSharedRef(), StyleParams, NAME_None, /*bInSearchable*/ false);
		}
		ToolBar.EndSection();

		ToolBar.BeginSection("Sort", /*bSectionShouldHaveSeparator*/ false, FContentBrowserToolBarBuilder::MakeSectionResizeParams(10, false));
		SearchButtons = InView->MakeSearchButtons();
		ToolBar.AddWidget(SearchButtons.ToSharedRef(), NAME_None, /*bInSearchable*/ false);
		ToolBar.EndSection();

		SAssignNew(PillBar, SContentSourcePillBar, InSearch);
		ToolBar.BeginSection("Filters", /*bSectionShouldHaveSeparator*/ false, FContentBrowserToolBarBuilder::MakeSectionResizeParams(20, true));
		{
			// Its desired width, so the search box stretches into the rest
			FMenuEntryStyleParams StyleParams;
			StyleParams.HorizontalAlignment = HAlign_Left;
			StyleParams.SizeRule = FSizeParam::SizeRule_Auto;
			ToolBar.AddWidget(
				SAssignNew(InlinePillsBox, SBox)
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				// On the search line the pills keep one line
				.MinDesiredWidth_Lambda([this]()
				{
					// The minimum includes the padding, and a pixel for the rounding of the layout
					return FOptionalSize(PillBar ? PillBar->GetOneLineWidth() + 5.f : 0.f);
				})
				[
					PillBar.ToSharedRef()
				],
				StyleParams, NAME_None, /*bInSearchable*/ false, FNewMenuDelegate(),
				// The Filters panel shows the pills instead
				TAttribute<EVisibility>::CreateSPLambda(this, [this]()
				{
					return ShowsPills() && bPillsInline ? EVisibility::Visible : EVisibility::Collapsed;
				}));
		}
		ToolBar.EndSection();

		ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				ToolBar.MakeWidget()
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(4.f, 2.f, 0.f, 2.f)
			[
				SAssignNew(BelowPillsBox, SBox)
				.Visibility_Lambda([this]()
				{
					return ShowsPills() && !bPillsInline ? EVisibility::Visible : EVisibility::Collapsed;
				})
			]
		];
		// The view loads the saved badges and the search text of the session before the search box exists
		ShowSearchBadges();
		SearchBox->SetText(InSearch->GetSearchText());
		ShowSearchText();
	}

	bool SContentSourceSearchPanel::ShowsPills() const
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		return PinnedSearch && (!PinnedSearch->GetSearchPills().IsEmpty() || !PinnedSearch->GetSearchBadges().IsEmpty())
			&& !(PinnedView && PinnedView->ShowsFiltersPanel());
	}

	void SContentSourceSearchPanel::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
		if (!PillBar || !InlinePillsBox || !BelowPillsBox)
		{
			return;
		}
		// As in SContentBrowser, the search box keeps its full width and the pills go below when they don't fit beside it.
		// The padding of the inline box and the toolbar
		constexpr float LinePadding = 16.f;
		const float LineWidth = (FilterButtonBox && FilterButtonBox->GetVisibility().IsVisible() ? FilterButtonBox->GetDesiredSize().X : 0.f)
			+ SearchPanelLayout::SearchBoxMaxWidth + (SearchButtons ? SearchButtons->GetDesiredSize().X : 0.f) + PillBar->GetOneLineWidth() + LinePadding;
		const bool bInline = LineWidth <= AllottedGeometry.GetLocalSize().X;
		if (bInline != bPillsInline)
		{
			bPillsInline = bInline;
			(bInline ? BelowPillsBox : InlinePillsBox)->SetContent(SNullWidget::NullWidget);
			(bInline ? InlinePillsBox : BelowPillsBox)->SetContent(PillBar.ToSharedRef());
		}
	}

	void SContentSourceSearchPanel::OnFocusChanging(const FWeakWidgetPath& PreviousFocusPath, const FWidgetPath& NewWidgetPath, const FFocusEvent& InFocusEvent)
	{
		SCompoundWidget::OnFocusChanging(PreviousFocusPath, NewWidgetPath, InFocusEvent);
		// The query keys of the content source change rarely, so the search reads them once each time the focus enters the panel
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (PinnedSearch && NewWidgetPath.ContainsWidget(this) && !PreviousFocusPath.ContainsWidget(this))
		{
			PinnedSearch->UpdateQueryKeys();
		}
	}

	void SContentSourceSearchPanel::ShowSearchBadges()
	{
		// The pill row shows the badges, so the search box holds only text
		SearchBox->SetBadges({});
	}

	void SContentSourceSearchPanel::ShowSearchText()
	{
		if (const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin())
		{
			// The view can also change the search text on its own
			if (!SearchBox->GetText().EqualTo(PinnedSearch->GetSearchText()))
			{
				SearchBox->SetText(PinnedSearch->GetSearchText());
			}
			SearchBox->SetError(PinnedSearch->GetSearchError());
		}
	}
}

#undef LOCTEXT_NAMESPACE
