// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourcePillBar.h"

#include "ContentSourceItemFilter.h"
#include "ContentSourceSearch.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "SContentSourceFilterPopover.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "NavigableContentView"

namespace TedsContentBrowser::Private
{
	namespace PillLayout
	{
		// Pushes Content as a menu below Anchor
		static void PushMenuBelow(const TSharedRef<SWidget>& Anchor, const TSharedRef<SWidget>& Content)
		{
			const FGeometry& Geometry = Anchor->GetTickSpaceGeometry();
			FSlateApplication::Get().PushMenu(
				Anchor,
				FWidgetPath(),
				Content,
				Geometry.LocalToAbsolute(FVector2f(0.f, Geometry.GetLocalSize().Y)),
				FPopupTransitionEffect(FPopupTransitionEffect::ComboButton));
		}
	}

	void SContentSourcePillBar::Construct(const FArguments& InArgs, const TSharedRef<FContentSourceSearch>& InSearch)
	{
		Search = InSearch;
		InSearch->OnSearchBadgesChanged.AddSP(this, &SContentSourcePillBar::RebuildPills);
		if (InArgs._bVertical)
		{
			ChildSlot
			[
				SAssignNew(PillList, SVerticalBox)
			];
		}
		else
		{
			ChildSlot
			[
				SAssignNew(PillWrapBox, SWrapBox)
				.UseAllottedSize(true)
				.InnerSlotPadding(FVector2D(PillSpacing, 2.f))
			];
		}
		RebuildPills();
	}

	float SContentSourcePillBar::GetOneLineWidth() const
	{
		const SWidget* Pills = PillWrapBox ? static_cast<const SWidget*>(PillWrapBox.Get()) : static_cast<const SWidget*>(PillList.Get());
		if (!Pills)
		{
			return 0.f;
		}
		float Width = 0.f;
		FChildren* Children = const_cast<SWidget*>(Pills)->GetChildren();
		for (int32 Index = 0; Index < Children->Num(); ++Index)
		{
			Width += Children->GetChildAt(Index)->GetDesiredSize().X + (Index > 0 ? PillSpacing : 0.f);
		}
		return Width;
	}

	void SContentSourcePillBar::RebuildPills()
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		if (!PinnedSearch)
		{
			return;
		}
		TArray<TSharedRef<SWidget>> Widgets;
		for (const FSearchPill& Pill : PinnedSearch->GetSearchPills())
		{
			Widgets.Add(MakePill(Pill.Id));
		}
		// The Filters panel lists the badges itself
		ShownBadgeQueries.Reset();
		if (!PillList)
		{
			for (const FSearchBadgeQuery& Badge : PinnedSearch->GetSearchBadges())
			{
				ShownBadgeQueries.Add(Badge.ToString());
				Widgets.Add(MakeBadgePill(ShownBadgeQueries.Last()));
			}
		}
		if (PillList)
		{
			PillList->ClearChildren();
			for (const TSharedRef<SWidget>& Widget : Widgets)
			{
				// The padding of the rows of SContentSourceFiltersPanel
				PillList->AddSlot()
					.AutoHeight()
					.Padding(4.f, 2.f)
					[
						Widget
					];
			}
		}
		else if (PillWrapBox)
		{
			PillWrapBox->ClearChildren();
			for (const TSharedRef<SWidget>& Widget : Widgets)
			{
				PillWrapBox->AddSlot()
					.VAlign(VAlign_Center)
					[
						Widget
					];
			}
		}
	}

	TSharedRef<SWidget> SContentSourcePillBar::MakePill(int32 PillId)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		const FSearchPill* Pill = PinnedSearch ? PinnedSearch->FindSearchPill(PillId) : nullptr;
		if (!Pill)
		{
			return SNullWidget::NullWidget;
		}
		const bool bIsOn = Pill->bIsActive;
		// The color of the most specific query: a type, then a kind, then the first
		auto GetColorRank = [](const FSearchBadgeQuery& Query)
		{
			if (!Query.Filter || Query.bHidesRows)
			{
				return 3;
			}
			const bool bIsType = Query.Key.Equals(TEXT("type"), ESearchCase::IgnoreCase) || Query.Key.Equals(TEXT("asset"), ESearchCase::IgnoreCase)
				|| Query.Key.Equals(TEXT("component"), ESearchCase::IgnoreCase);
			return bIsType ? 0 : (Query.Key.Equals(TEXT("kind"), ESearchCase::IgnoreCase) ? 1 : 2);
		};
		const FSearchBadgeQuery* ColorQuery = nullptr;
		for (const FSearchBadgeQuery& Query : Pill->Queries)
		{
			if (!ColorQuery || GetColorRank(Query) < GetColorRank(*ColorQuery))
			{
				ColorQuery = &Query;
			}
		}
		const FLinearColor Color = ColorQuery && ColorQuery->Filter ? ColorQuery->Filter->GetColor() : FLinearColor::Gray;
		const FText ToolTip = FText::Format(
			LOCTEXT("PillToolTip", "{0}\nClick to turn it on or off. Ctrl+click for only this pill. Right-click to edit or delete it"),
			FText::FromString(FString::Join(Pill->GetQueryTexts(), TEXT(" "))));

		return MakeFilterToggle(Pill->Name, ToolTip, Color, bIsOn,
			[this, PillId]()
			{
				if (const TSharedPtr<FContentSourceSearch> ClickedSearch = Search.Pin())
				{
					if (FSlateApplication::Get().GetModifierKeys().IsControlDown())
					{
						ClickedSearch->ShowOnlySearchPill(PillId);
					}
					else
					{
						ClickedSearch->ToggleSearchPill(PillId);
					}
				}
			},
			[this, PillId](const TWeakPtr<SWidget>& WeakPillWidget)
			{
				return MakePillContextMenu(PillId, WeakPillWidget);
			});
	}

	TSharedRef<SWidget> SContentSourcePillBar::MakeBadgePill(const FString& Query)
	{
		const TSharedPtr<FContentSourceSearch> PinnedSearch = Search.Pin();
		const int32 BadgeIndex = PinnedSearch ? PinnedSearch->FindSearchBadge(Query) : INDEX_NONE;
		if (BadgeIndex == INDEX_NONE)
		{
			return SNullWidget::NullWidget;
		}
		const FSearchBadgeQuery& Badge = PinnedSearch->GetSearchBadges()[BadgeIndex];
		const FLinearColor Color = Badge.Filter && !Badge.bHidesRows ? Badge.Filter->GetColor() : FLinearColor::Gray;
		const FText ToolTip = FText::Format(LOCTEXT("BadgePillToolTip", "{0}\nClick to turn it on or off. Right-click to remove it"), FText::FromString(Query));
		// The badge is found by its query, as the badges before it can be removed while its menu shows
		auto WithBadge = [WeakSearch = Search, Query](TFunction<void(FContentSourceSearch&, int32)> Action)
		{
			const TSharedPtr<FContentSourceSearch> CurrentSearch = WeakSearch.Pin();
			const int32 Index = CurrentSearch ? CurrentSearch->FindSearchBadge(Query) : INDEX_NONE;
			if (Index != INDEX_NONE)
			{
				Action(*CurrentSearch, Index);
			}
		};
		return MakeFilterToggle(PinnedSearch->MakeSearchPillName({ Query }), ToolTip, Color, Badge.bIsActive,
			[WithBadge]()
			{
				WithBadge([](FContentSourceSearch& CurrentSearch, int32 Index) { CurrentSearch.ToggleSearchBadge(Index); });
			},
			[WithBadge](const TWeakPtr<SWidget>&)
			{
				FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
				MenuBuilder.AddMenuEntry(
					LOCTEXT("RemoveBadgePill", "Remove"),
					LOCTEXT("RemoveBadgePillToolTip", "Remove this filter"),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([WithBadge]()
					{
						WithBadge([](FContentSourceSearch& CurrentSearch, int32 Index) { CurrentSearch.RemoveSearchBadge(Index); });
					})));
				return MenuBuilder.MakeWidget();
			});
	}

	TSharedRef<SWidget> SContentSourcePillBar::MakeFilterToggle(const FString& Label, const FText& ToolTip, const FLinearColor& Color, bool bIsOn,
		TFunction<void()> OnClick, TFunction<TSharedRef<SWidget>(const TWeakPtr<SWidget>&)> MakeContextMenu)
	{
		// The filter pill of SBasicFilterBar::SFilter
		const TSharedRef<TWeakPtr<SCheckBox>> WeakCheckBox = MakeShared<TWeakPtr<SCheckBox>>();
		const TSharedRef<SCheckBox> CheckBox = SNew(SCheckBox)
			.Style(FAppStyle::Get(), "FilterBar.FilterButton")
			.ToolTipText(ToolTip)
			.IsChecked(bIsOn ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
			.OnCheckStateChanged_Lambda([OnClick = MoveTemp(OnClick)](ECheckBoxState)
			{
				OnClick();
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
						.Text(FText::FromString(Label))
						.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
						.IsEnabled(bIsOn)
					]
				]
			];
		*WeakCheckBox = CheckBox;

		const TSharedRef<SBorder> PillWidget = SNew(SBorder)
			.BorderImage(FAppStyle::GetNoBrush())
			.Padding(0.f)
			[
				CheckBox
			];
		const TWeakPtr<SWidget> WeakPillWidget = PillWidget;
		PillWidget->SetOnMouseButtonUp(FPointerEventHandler::CreateSPLambda(this,
			[this, WeakPillWidget, MakeContextMenu = MoveTemp(MakeContextMenu)](const FGeometry&, const FPointerEvent& MouseEvent)
		{
			if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
			{
				return FReply::Unhandled();
			}
			FSlateApplication::Get().PushMenu(
				AsShared(),
				MouseEvent.GetEventPath() ? *MouseEvent.GetEventPath() : FWidgetPath(),
				MakeContextMenu(WeakPillWidget),
				MouseEvent.GetScreenSpacePosition(),
				FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			return FReply::Handled();
		}));
		return PillWidget;
	}

	TSharedRef<SWidget> SContentSourcePillBar::MakePillContextMenu(int32 PillId, const TWeakPtr<SWidget>& WeakPillWidget)
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
		// The pill bar can be rebuilt while the menu shows, so the entries find the search and the anchor again
		auto WithPill = [WeakSearch = Search, WeakPillWidget](TFunction<void(const TSharedRef<FContentSourceSearch>&, const TSharedRef<SWidget>&)> Action)
		{
			return FUIAction(FExecuteAction::CreateLambda([WeakSearch, WeakPillWidget, Action = MoveTemp(Action)]()
			{
				const TSharedPtr<FContentSourceSearch> PinnedSearch = WeakSearch.Pin();
				const TSharedPtr<SWidget> PinnedWidget = WeakPillWidget.Pin();
				if (PinnedSearch && PinnedWidget)
				{
					Action(PinnedSearch.ToSharedRef(), PinnedWidget.ToSharedRef());
				}
			}));
		};
		MenuBuilder.AddMenuEntry(
			LOCTEXT("EditPill", "Edit…"),
			LOCTEXT("EditPillToolTip", "Change the filter values of this pill"),
			FSlateIcon(),
			WithPill([PillId](const TSharedRef<FContentSourceSearch>& MenuSearch, const TSharedRef<SWidget>& Anchor)
			{
				PillLayout::PushMenuBelow(Anchor, MakePillBuilder(MenuSearch, FString(), PillId));
			}));
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyPill", "Show Only This Pill"),
			LOCTEXT("ShowOnlyPillToolTip", "Turn this pill on and the other pills off"),
			FSlateIcon(),
			WithPill([PillId](const TSharedRef<FContentSourceSearch>& MenuSearch, const TSharedRef<SWidget>&)
			{
				MenuSearch->ShowOnlySearchPill(PillId);
			}));
		MenuBuilder.AddSeparator();
		MenuBuilder.AddMenuEntry(
			LOCTEXT("DeletePill", "Delete"),
			LOCTEXT("DeletePillToolTip", "Delete this pill"),
			FSlateIcon(),
			WithPill([PillId](const TSharedRef<FContentSourceSearch>& MenuSearch, const TSharedRef<SWidget>&)
			{
				MenuSearch->RemoveSearchPill(PillId);
			}));
		return MenuBuilder.MakeWidget();
	}

	TSharedRef<SWidget> MakePillBuilder(const TSharedRef<FContentSourceSearch>& Search, const FString& InitialKey, int32 PillId)
	{
		const TSharedRef<TArray<FString>> Queries = MakeShared<TArray<FString>>();
		if (const FSearchPill* Pill = Search->FindSearchPill(PillId))
		{
			*Queries = Pill->GetQueryTexts();
		}
		const TSharedRef<TWeakPtr<SWidget>> WeakPopover = MakeShared<TWeakPtr<SWidget>>();
		const TSharedRef<SWidget> Popover = SNew(SContentSourceFilterPopover, Search)
			.InitialKey(InitialKey)
			.EditedQueries(Queries)
			.DoneText(Search->FindSearchPill(PillId) ? LOCTEXT("SavePill", "Save") : FText())
			.OnDone_Lambda([WeakSearch = TWeakPtr<FContentSourceSearch>(Search), Queries, PillId, WeakPopover]()
			{
				if (const TSharedPtr<FContentSourceSearch> PinnedSearch = WeakSearch.Pin())
				{
					if (PinnedSearch->FindSearchPill(PillId))
					{
						PinnedSearch->EditSearchPill(PillId, *Queries);
					}
					else if (!Queries->IsEmpty())
					{
						PinnedSearch->AddSearchPill(*Queries);
					}
				}
				if (const TSharedPtr<SWidget> PinnedPopover = WeakPopover->Pin())
				{
					FSlateApplication::Get().DismissMenuByWidget(PinnedPopover.ToSharedRef());
				}
			});
		*WeakPopover = Popover;
		return Popover;
	}
}

#undef LOCTEXT_NAMESPACE
