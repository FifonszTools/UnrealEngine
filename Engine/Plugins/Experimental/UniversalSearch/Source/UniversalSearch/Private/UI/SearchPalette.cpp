// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/SearchPalette.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "DataStorage/Features.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/IMenu.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IMainFrameModule.h"
#include "Layout/WidgetPath.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "UI/ResultWidgets.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "UniversalSearchPalette"

namespace UE::UniversalSearch::UI
{
	using namespace UE::Editor::DataStorage;

	namespace Private
	{
		/** The palette's width, and the height it grows to as results come in. */
		static const FVector2D PaletteSize(960.0f, 600.0f);
		/** The palette takes at most this much of its window. */
		static constexpr float MaxWindowFraction = 0.9f;
		static constexpr float ActionsWidth = 280.0f;
		static constexpr float PalettePadding = 12.0f;
		static constexpr float ThumbnailSize = 36.0f;
		/** Every result row is this tall, so scrolling by rows is exact: the thumbnail and its padding. */
		static constexpr float ResultRowHeight = ThumbnailSize + 2.0f;

		/** Framed like the editor's menus, so it stands out from the panels under it. */
		static const FSlateRoundedBoxBrush PaletteBrush(FStyleColors::Dropdown, 0.0f, FStyleColors::DropdownOutline, 1.0f);
		/** Outlined only, so the key caps don't read as dark blocks on the palette. */
		static const FSlateRoundedBoxBrush KeyCapBrush(FStyleColors::Transparent, 3.0f, FStyleColors::Hover, 1.0f);
		static constexpr float KeyCapHeight = 18.0f;

		/** A large search field, as in a launcher such as Spotlight, with the small corners of the editor's other fields. */
		/** Rows without a background of their own, with light selected text like the editor's other lists. */
		static const FTableRowStyle& GetRowStyle()
		{
			static const FTableRowStyle Style = FTableRowStyle(FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("SimpleTableView.Row"))
				.SetSelectedTextColor(FStyleColors::ForegroundHover);
			return Style;
		}

		static const FSearchBoxStyle& GetSearchBoxStyle()
		{
			static const FSearchBoxStyle Style = []()
				{
					const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Regular", 16);
					FSearchBoxStyle LargeStyle = FAppStyle::Get().GetWidgetStyle<FSearchBoxStyle>("SearchBox");
					LargeStyle.TextBoxStyle.SetFont(Font).SetPadding(FMargin(12.0f, 10.0f))
						.SetBackgroundImageNormal(FSlateRoundedBoxBrush(FStyleColors::Input, 4.0f, FStyleColors::Secondary, 1.0f))
						.SetBackgroundImageHovered(FSlateRoundedBoxBrush(FStyleColors::Input, 4.0f, FStyleColors::Hover, 1.0f))
						.SetBackgroundImageFocused(FSlateRoundedBoxBrush(FStyleColors::Input, 4.0f, FStyleColors::Primary, 1.0f));
					LargeStyle.SetActiveFont(Font).SetImageSizeOverride(FVector2D(20.0f, 20.0f));
					return LargeStyle;
				}();
			return Style;
		}

		/** A key cap: square for a single key or icon, wider for a key name such as "Enter". */
		static TSharedRef<SWidget> MakeKeyCap(const TSharedRef<SWidget>& Content)
		{
			return SNew(SBox)
				.HeightOverride(KeyCapHeight)
				.MinDesiredWidth(KeyCapHeight)
				[
					SNew(SBorder)
					.BorderImage(&KeyCapBrush)
					.Padding(FMargin(5.0f, 0.0f))
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						Content
					]
				];
		}

		static TSharedRef<SWidget> MakeKeyText(const FText& Key)
		{
			return SNew(STextBlock)
				.Text(Key)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9));
		}

		/** For keys the font has no character for, such as the arrows. */
		static TSharedRef<SWidget> MakeKeyIcon(FName IconName)
		{
			return SNew(SImage)
				.Image(FAppStyle::Get().GetBrush(IconName))
				.DesiredSizeOverride(FVector2D(10.0f, 10.0f))
				.ColorAndOpacity(FSlateColor::UseForeground());
		}

		/** Key caps followed by what they do, such as "[Esc] close". */
		static TSharedRef<SWidget> MakeKeyHint(TArray<TSharedRef<SWidget>> Keys, const TAttribute<FText>& Label)
		{
			TSharedRef<SHorizontalBox> Hint = SNew(SHorizontalBox);
			for (const TSharedRef<SWidget>& Key : Keys)
			{
				Hint->AddSlot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.0f, 0.0f, 3.0f, 0.0f)
					[
						MakeKeyCap(Key)
					];
			}
			Hint->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(3.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(Label)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				];
			return Hint;
		}
	}

	TWeakPtr<IMenu> SSearchPalette::OpenMenu;
	TSet<FName> SSearchPalette::PillGroups;

	SSearchPalette::~SSearchPalette()
	{
		ClearSearch();
	}

	void SSearchPalette::Construct(const FArguments& InArgs, TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> InProviders)
	{
		OnRequestClose = InArgs._OnRequestClose;
		OnActionRun = InArgs._OnActionRun;
		Size = Private::PaletteSize;

		for (UUniversalSearchProviderFactory* Provider : InProviders)
		{
			if (!Provider)
			{
				continue;
			}
			TArray<FGroupDescription> ProviderGroups;
			Provider->GetGroups(ProviderGroups);
			FProviderInfo& Info = Providers.Add_GetRef(FProviderInfo{ .Provider = Provider });
			for (FGroupDescription& Group : ProviderGroups)
			{
				if (Group.bOnDemand)
				{
					OnDemandGroups.Add(Group.Id);
				}
				Info.Groups.Add(Group.Id);
				Groups.Add(MoveTemp(Group));
			}
		}

		const FTableViewStyle* ListStyle = &FAppStyle::Get().GetWidgetStyle<FTableViewStyle>("SimpleListView");
		ChildSlot
		[
			// Only the field and the pills until there's text; then it grows with the results, up to its full height.
			SNew(SBox)
			.WidthOverride_Lambda([this]() { return Size.X; })
			.MaxDesiredHeight_Lambda([this]() { return Size.Y; })
			[
				SNew(SBorder)
				.BorderImage(&Private::PaletteBrush)
				.Padding(Private::PalettePadding)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SAssignNew(SearchBox, SSearchBox)
						.Style(&Private::GetSearchBoxStyle())
						.HintText(LOCTEXT("SearchHint", "Search entities, prefabs, assets, Verse..."))
						.OnTextChanged(this, &SSearchPalette::OnSearchTextChanged)
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.0f, 10.0f, 0.0f, 0.0f)
					[
						MakeGroupPills()
					]
					+ SVerticalBox::Slot()
					.FillHeight(1.0f)
					.Padding(0.0f, 10.0f, 0.0f, 0.0f)
					[
						SNew(SHorizontalBox)
						.Visibility_Lambda([this]() { return SearchText.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						[
							SNew(SOverlay)
							+ SOverlay::Slot()
							[
								SAssignNew(ResultList, SListView<RowHandle>)
								.ListViewStyle(ListStyle)
								.SelectionMode(ESelectionMode::Single)
								.IsFocusable(false)
								.ListItemsSource(&Results)
								.OnGenerateRow(this, &SSearchPalette::MakeResultRow)
								.OnSelectionChanged_Lambda([this](RowHandle, ESelectInfo::Type SelectInfo)
									{
										bUserPickedResult = bUserPickedResult || SelectInfo == ESelectInfo::OnMouseClick;
										RefreshActions();
									})
								// Clicking the highlighted result changes no selection. The click also moved focus off the search box.
								.OnMouseButtonClick_Lambda([this](RowHandle)
									{
										bUserPickedResult = true;
										FocusSearchBox();
									})
								// For the whole row; the label handles both itself when it can.
								.OnMouseButtonDoubleClick_Lambda([this](RowHandle) { RunHighlighted(); })
								.OnContextMenuOpening_Lambda([this]() -> TSharedPtr<SWidget>
									{
										ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
										const RowHandle Row = GetHighlightedResult();
										return Storage && Row != InvalidRowHandle ? ResultActions::MakeMenu(*Storage, Row, nullptr) : nullptr;
									})
							]
							+ SOverlay::Slot()
							.Padding(6.0f, 4.0f)
							[
								SNew(STextBlock)
								.Text_Lambda([this]()
									{
										return SearchResults && SearchResults->HasPendingSearches()
											? LOCTEXT("Searching", "Searching...")
											: LOCTEXT("NoResults", "No results.");
									})
								.ColorAndOpacity(FSlateColor::UseSubduedForeground())
								.Visibility_Lambda([this]() { return Results.IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
							]
						]
						// The actions of the highlighted result, shown on Tab or from the footer.
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.Padding(12.0f, 0.0f, 0.0f, 0.0f)
						[
							SNew(SBox)
							.WidthOverride(Private::ActionsWidth)
							.Visibility_Lambda([this]() { return bActionsFocused ? EVisibility::Visible : EVisibility::Collapsed; })
							[
								SNew(SVerticalBox)
								+ SVerticalBox::Slot()
								.AutoHeight()
								.Padding(6.0f, 0.0f, 0.0f, 4.0f)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("ActionsHeader", "Actions"))
									.ColorAndOpacity(FSlateColor::UseSubduedForeground())
								]
								+ SVerticalBox::Slot()
								.FillHeight(1.0f)
								[
									SAssignNew(ActionList, SListView<FActionItem>)
									.ListViewStyle(ListStyle)
									.SelectionMode(ESelectionMode::Single)
									.IsFocusable(false)
									.ListItemsSource(&Actions)
									.OnGenerateRow(this, &SSearchPalette::MakeActionRow)
									.OnMouseButtonClick_Lambda([this](FActionItem Item)
										{
											if (Item && Item->bCanRun)
											{
												RunAction(*Item);
											}
											else
											{
												FocusSearchBox();
											}
										})
								]
							]
						]
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.0f, 10.0f, 0.0f, 0.0f)
					[
						MakeFooter()
					]
				]
			]
		];
	}

	TSharedRef<SWidget> SSearchPalette::MakeFooter()
	{
		constexpr float HintSpacing = 16.0f;
		return SNew(SHorizontalBox)
			.Visibility_Lambda([this]() { return Results.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, HintSpacing, 0.0f)
			[
				Private::MakeKeyHint({ Private::MakeKeyIcon("Icons.ArrowUp"), Private::MakeKeyIcon("Icons.ArrowDown") },
					LOCTEXT("SelectHint", "select"))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, HintSpacing, 0.0f)
			[
				Private::MakeKeyHint({ Private::MakeKeyText(LOCTEXT("EscKey", "Esc")) }, LOCTEXT("CloseHint", "close"))
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Center)
			[
				// As the Content Browser counts its items. On the left, where the Enter hint's length doesn't move it.
				SNew(STextBlock)
				.Text_Lambda([this]()
					{
						return Results.Num() == 1 ? LOCTEXT("OneResult", "1 result") : FText::Format(LOCTEXT("NumResults", "{0} results"), FText::AsNumber(Results.Num()));
					})
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, HintSpacing, 0.0f)
			[
				// What Enter runs: the default action, or the highlighted one in the actions.
				Private::MakeKeyHint({ Private::MakeKeyText(LOCTEXT("EnterKey", "Enter")) }, TAttribute<FText>::CreateLambda([this]()
					{
						const FActionItem Action = GetEnterAction();
						return Action ? Action->Label : LOCTEXT("NoDefaultAction", "no action");
					}))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SNew(SButton)
				.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
				.ContentPadding(0.0f)
				.IsFocusable(false)
				.ToolTipText(LOCTEXT("ActionsButtonToolTip", "Show every action of the highlighted result."))
				.OnClicked_Lambda([this]()
					{
						SetActionsFocused(!bActionsFocused);
						return FReply::Handled();
					})
				[
					Private::MakeKeyHint({ Private::MakeKeyText(LOCTEXT("TabKey", "Tab")) }, LOCTEXT("ActionsHint", "actions"))
				]
			];
	}

	bool SSearchPalette::Toggle(TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> InProviders)
	{
		if (TSharedPtr<IMenu> Menu = OpenMenu.Pin())
		{
			Menu->Dismiss();
			OpenMenu.Reset();
			return true;
		}
		return Open(InProviders);
	}

	bool SSearchPalette::Open(TConstArrayView<TObjectPtr<UUniversalSearchProviderFactory>> InProviders)
	{
		if (TSharedPtr<IMenu> Menu = OpenMenu.Pin())
		{
			Menu->Dismiss();
			OpenMenu.Reset();
		}
		if (!FSlateApplication::IsInitialized())
		{
			return false;
		}
		TSharedPtr<SWindow> ParentWindow = FSlateApplication::Get().GetActiveTopLevelRegularWindow();
		if (!ParentWindow && FModuleManager::Get().IsModuleLoaded("MainFrame"))
		{
			ParentWindow = IMainFrameModule::Get().GetParentWindow();
		}
		if (!ParentWindow)
		{
			return false;
		}

		TSharedRef<SSearchPalette> Palette = SNew(SSearchPalette, InProviders)
			.OnRequestClose_Lambda([]()
				{
					if (TSharedPtr<IMenu> Menu = OpenMenu.Pin())
					{
						Menu->Dismiss();
					}
					OpenMenu.Reset();
				});

		// The window is in screen pixels and the palette in Slate units, so scale the palette by the window's DPI.
		const FVector2f WindowPosition = ParentWindow->GetPositionInScreen();
		const FVector2f WindowSize = ParentWindow->GetSizeInScreen();
		const float DPIScale = ParentWindow->GetDPIScaleFactor();
		Palette->Size = FVector2D(FVector2f(Private::PaletteSize).ComponentMin(WindowSize * Private::MaxWindowFraction / DPIScale));
		// Placed where it's centered at its full height: it starts small and grows down as results come in.
		const FVector2f PaletteSize = FVector2f(Palette->Size) * DPIScale;
		const FVector2f Position = WindowPosition + (WindowSize - PaletteSize) * 0.5f;

		TSharedPtr<IMenu> Menu = FSlateApplication::Get().PushMenu(ParentWindow.ToSharedRef(), FWidgetPath(), Palette, Position,
			FPopupTransitionEffect(FPopupTransitionEffect::None), /*bFocusImmediately*/ true);
		if (!Menu)
		{
			return false;
		}
		OpenMenu = Menu;
		FSlateApplication::Get().SetKeyboardFocus(Palette->SearchBox, EFocusCause::SetDirectly);
		return true;
	}

	bool SSearchPalette::IsOpen()
	{
		return OpenMenu.IsValid();
	}

#if WITH_AUTOMATION_TESTS
	bool SSearchPalette::IsResultShownForTesting(RowHandle Row) const
	{
		const TSharedPtr<ITableRow> RowWidget = ResultList ? ResultList->WidgetFromItem(Row) : nullptr;
		if (!RowWidget)
		{
			return false;
		}
		const FSlateRect List = ResultList->GetPaintSpaceGeometry().GetLayoutBoundingRect();
		const FSlateRect Item = RowWidget->AsWidget()->GetPaintSpaceGeometry().GetLayoutBoundingRect();
		constexpr float Tolerance = 1.0f;
		return Item.Top >= List.Top - Tolerance && Item.Bottom <= List.Bottom + Tolerance;
	}

	float SSearchPalette::GetResultHeightForTesting(RowHandle Row) const
	{
		const TSharedPtr<ITableRow> RowWidget = ResultList ? ResultList->WidgetFromItem(Row) : nullptr;
		return RowWidget ? RowWidget->AsWidget()->GetPaintSpaceGeometry().GetLocalSize().Y : 0.0f;
	}
#endif

	void SSearchPalette::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
		UpdateResults();
		if (RevealFramesLeft > 0)
		{
			RevealFramesLeft = RevealHighlightedRow() ? 0 : RevealFramesLeft - 1;
		}
	}

	FReply SSearchPalette::OnPreviewKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
	{
		return HandleKey(InKeyEvent.GetKey(), InKeyEvent.IsShiftDown()) ? FReply::Handled() : FReply::Unhandled();
	}

	bool SSearchPalette::HandleKey(const FKey& Key, bool bShift)
	{
		if (Key == EKeys::Escape)
		{
			OnRequestClose.ExecuteIfBound();
			return true;
		}
		if (Key == EKeys::Up || Key == EKeys::Down)
		{
			MoveHighlight(Key == EKeys::Up ? -1 : 1);
			return true;
		}
		if (Key == EKeys::Tab)
		{
			SetActionsFocused(!bShift && !bActionsFocused);
			return true;
		}
		if (Key == EKeys::Enter)
		{
			RunHighlighted();
			return true;
		}
		return false;
	}

	void SSearchPalette::OnSearchTextChanged(const FText& Text)
	{
		const FString NewText = Text.ToString().TrimStartAndEnd();
		if (NewText != SearchText)
		{
			SearchText = NewText;
			bUserPickedResult = false;
			ExecuteSearch();
		}
	}

	TSharedRef<SWidget> SSearchPalette::MakeGroupPills()
	{
		// Wraps at the palette's width, known before the first layout. Wrapping at the allotted width put each pill on its own line for the
		// first frame, so the palette opened tall and then shrank.
		TSharedRef<SWrapBox> Pills = SNew(SWrapBox)
			.PreferredSize_Lambda([this]() { return static_cast<float>(Size.X) - 2.0f * Private::PalettePadding; })
			.InnerSlotPadding(FVector2D(4.0f, 4.0f));
		for (const FGroupDescription& Group : Groups)
		{
			const FName GroupId = Group.Id;
			const FSlateBrush* Icon = FSlateIcon(Group.IconStyleSetName.IsNone() ? FAppStyle::GetAppStyleSetName() : Group.IconStyleSetName,
				Group.IconName).GetIcon();
			Pills->AddSlot()
			[
				SNew(SCheckBox)
				.Style(&FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("FilterBar.BasicFilterButton"))
				.Padding(FMargin(10.0f, 4.0f))
				.ToolTipText(FText::Format(LOCTEXT("PillTooltip", "Search only {0}. Turn on several to search them together."), Group.Name))
				.IsChecked_Lambda([GroupId]() { return PillGroups.Contains(GroupId) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this, GroupId](ECheckBoxState)
					{
						ToggleGroupPill(GroupId);
						FocusSearchBox();
					})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SImage)
						.Image(Icon)
						.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(Group.Name)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
					]
				]
			];
		}
		return Pills;
	}

	bool SSearchPalette::IsGroupSearched(FName GroupId) const
	{
		return PillGroups.Contains(GroupId) || (PillGroups.IsEmpty() && !OnDemandGroups.Contains(GroupId));
	}

	void SSearchPalette::ToggleGroupPill(FName GroupId)
	{
		if (PillGroups.Remove(GroupId) == 0)
		{
			PillGroups.Add(GroupId);
		}
		bUserPickedResult = false;
		ExecuteSearch();
	}

	void SSearchPalette::ExecuteSearch()
	{
		ClearSearch();
		if (!SearchText.IsEmpty())
		{
			SearchResults = MakeShared<FSearchResults>();
			SearchStartTime = FPlatformTime::Seconds();
			for (FProviderInfo& Info : Providers)
			{
				TArray<FName> SearchedGroups = Info.Groups.FilterByPredicate([this](FName GroupId) { return IsGroupSearched(GroupId); });
				if (UUniversalSearchProviderFactory* Provider = Info.Provider.Get(); Provider && !SearchedGroups.IsEmpty())
				{
					SearchResults->AddSearchProvider();
					Provider->TimedSearch(SearchResults, SearchedGroups, SearchText);
				}
			}
		}
		UpdateResults();
	}

	void SSearchPalette::ClearSearch()
	{
		if (SearchResults)
		{
			for (FProviderInfo& Info : Providers)
			{
				if (UUniversalSearchProviderFactory* Provider = Info.Provider.Get())
				{
					Provider->ClearSearch(SearchResults);
				}
			}
			SearchResults->MarkInactive();
			SearchResults.Reset();
		}
		ResultsRevision = 0;
	}

	void SSearchPalette::UpdateResults(bool bForce)
	{
		if (!SearchResults)
		{
			if (!Results.IsEmpty())
			{
				Results.Reset();
				ResultGroups.Reset();
				ResultList->ClearSelection();
				ResultList->RequestListRefresh();
				RefreshActions();
			}
			return;
		}

		const uint32 Revision = SearchResults->GetRevision();
		if (!bForce && Revision == ResultsRevision && ShownResults.HasSameObject(SearchResults.Get()))
		{
			return;
		}
		// Keeps the previous results while typing, so the list doesn't empty and refill on every key.
		constexpr double HoldSeconds = 0.3;
		if (!bForce && SearchResults->HasPendingSearches() && FPlatformTime::Seconds() - SearchStartTime < HoldSeconds)
		{
			return;
		}
		ResultsRevision = Revision;
		ShownResults = SearchResults;

		const RowHandle Highlighted = GetHighlightedResult();
		Results.Reset();
		ResultGroups.Reset();
		for (const FGroupDescription& Group : Groups)
		{
			if (!IsGroupSearched(Group.Id) || !SearchResults->HasGroup(Group.Id))
			{
				continue;
			}
			FSearchResults::FScopedDataGroup Data = SearchResults->GetResultsFor(Group.Id);
			for (RowHandle Row : Data.GetData().GetRows())
			{
				if (!ResultGroups.Contains(Row))
				{
					Results.Add(Row);
					ResultGroups.Add(Row, Group.Id);
				}
			}
		}
		ResultList->RequestListRefresh();

		// Groups fill in at different times, so a result that came first can end up further down.
		const RowHandle NewHighlight = bUserPickedResult && Results.Contains(Highlighted)
			? Highlighted
			: (Results.IsEmpty() ? InvalidRowHandle : Results[0]);
		if (NewHighlight != Highlighted)
		{
			ResultList->ClearSelection();
			if (NewHighlight != InvalidRowHandle)
			{
				ResultList->SetSelection(NewHighlight, ESelectInfo::Direct);
				ResultList->RequestScrollIntoView(NewHighlight);
			}
			RefreshActions();
		}
	}

	void SSearchPalette::RefreshActions()
	{
		Actions.Reset();
		bActionsFocused = false;

		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const RowHandle Row = GetHighlightedResult();
		if (Storage && Row != InvalidRowHandle)
		{
			TArray<ResultActions::FEntry> Entries;
			ResultActions::GetEntries(Entries, *Storage, Row);
			for (ResultActions::FEntry& Entry : Entries)
			{
				// When there's a choice, each way to carry out the action replaces it, e.g. Open in Verse Class Editor or in Code Editor.
				// The first is what the action runs, so it keeps its default.
				TArray<FActionItem> ChoiceItems;
				for (const ResultActions::FChoice& Choice : Entry.Choices)
				{
					if (Choice.bCanRun)
					{
						ChoiceItems.Add(MakeShared<ResultActions::FEntry>(ResultActions::FEntry{
							.Action = Entry.Action,
							.Label = FText::Format(LOCTEXT("ActionInChoice", "{0} in {1}"), Entry.Label, Choice.Label),
							.Tooltip = Choice.Tooltip,
							.Icon = Entry.Icon,
							.bCanRun = true,
							.bIsDefault = ChoiceItems.IsEmpty() && Entry.bIsDefault,
							.Operation = Choice.Operation }));
					}
				}
				if (ChoiceItems.Num() > 1)
				{
					Actions.Append(ChoiceItems);
				}
				else
				{
					Actions.Add(MakeShared<ResultActions::FEntry>(MoveTemp(Entry)));
				}
			}
		}
		ActionList->ClearSelection();
		ActionList->RequestListRefresh();
	}

	void SSearchPalette::MoveHighlight(int32 Delta)
	{
		if (bActionsFocused)
		{
			if (!Actions.IsEmpty())
			{
				const int32 Current = Actions.IndexOfByKey(GetHighlightedAction());
				const int32 Next = FMath::Clamp(Current + Delta, 0, Actions.Num() - 1);
				ActionList->SetSelection(Actions[Next], ESelectInfo::OnNavigation);
				ActionList->RequestScrollIntoView(Actions[Next]);
			}
		}
		else if (!Results.IsEmpty())
		{
			bUserPickedResult = true;
			const int32 Current = Results.IndexOfByKey(GetHighlightedResult());
			const int32 Next = FMath::Clamp(Current + Delta, 0, Results.Num() - 1);
			ResultList->SetSelection(Results[Next], ESelectInfo::OnNavigation);
			ResultList->RequestScrollIntoView(Results[Next]);
			// The list counts a row cut off at its edge as in view and doesn't scroll to it, e.g. the last result.
			RevealFramesLeft = 10;
		}
	}

	bool SSearchPalette::RevealHighlightedRow()
	{
		const TSharedPtr<ITableRow> RowWidget = ResultList ? ResultList->WidgetFromItem(GetHighlightedResult()) : nullptr;
		if (!RowWidget)
		{
			// Not generated yet: RequestScrollIntoView brings it in.
			return false;
		}
		const FGeometry& ListGeometry = ResultList->GetTickSpaceGeometry();
		const FGeometry& RowGeometry = RowWidget->AsWidget()->GetTickSpaceGeometry();
		const float RowHeight = RowGeometry.GetLocalSize().Y;
		if (RowHeight <= 0.0f)
		{
			return false;
		}
		const float RowTop = ListGeometry.AbsoluteToLocal(RowGeometry.GetAbsolutePosition()).Y;
		const float Below = RowTop + RowHeight - ListGeometry.GetLocalSize().Y;
		constexpr float Tolerance = 0.5f;
		// The scroll offset counts rows, which are all ResultRowHeight tall.
		const float Rows = Below > Tolerance ? Below / RowHeight : (RowTop < -Tolerance ? RowTop / RowHeight : 0.0f);
		if (Rows == 0.0f)
		{
			return true;
		}
		ResultList->SetScrollOffset(ResultList->GetScrollOffset() + Rows);
		return false;
	}

	void SSearchPalette::SetActionsFocused(bool bFocused)
	{
		bActionsFocused = bFocused && !Actions.IsEmpty();
		ActionList->ClearSelection();
		if (bActionsFocused)
		{
			// Keeps later results from moving the highlight off the result whose actions these are.
			bUserPickedResult = true;
			const FActionItem* Runnable = Actions.FindByPredicate([](const FActionItem& Item) { return Item->bCanRun; });
			ActionList->SetSelection(Runnable ? *Runnable : Actions[0], ESelectInfo::OnNavigation);
		}
	}

	void SSearchPalette::RunHighlighted()
	{
		// The previous search's results are still shown for a moment after typing; Enter is for the current one.
		if (SearchResults && !ShownResults.HasSameObject(SearchResults.Get()))
		{
			UpdateResults(/*bForce*/ true);
		}
		if (FActionItem Action = GetEnterAction())
		{
			RunAction(*Action);
		}
	}

	void SSearchPalette::RunAction(const ResultActions::FEntry& Entry)
	{
		const RowHandle Row = GetHighlightedResult();
		const RowHandle Action = Entry.Action;
		if (Row == InvalidRowHandle)
		{
			return;
		}
		// Close first: the action may open an editor or move focus, and the palette shouldn't stay over it.
		OnRequestClose.ExecuteIfBound();
		OnActionRun.ExecuteIfBound();
		ResultActions::RunAfterMenus(Action, Row, Entry.Operation);
	}

	SSearchPalette::FActionItem SSearchPalette::GetEnterAction() const
	{
		if (bActionsFocused)
		{
			const FActionItem Action = GetHighlightedAction();
			return Action && Action->bCanRun ? Action : FActionItem();
		}
		// Failing defaults still run, so their notification says why.
		const FActionItem* Default = Actions.FindByPredicate([](const FActionItem& Item) { return Item->bIsDefault; });
		return Default ? *Default : FActionItem();
	}

	void SSearchPalette::FocusSearchBox()
	{
		if (SearchBox && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().SetKeyboardFocus(SearchBox, EFocusCause::SetDirectly);
		}
	}

	RowHandle SSearchPalette::GetHighlightedResult() const
	{
		TArray<RowHandle> Selected = ResultList ? ResultList->GetSelectedItems() : TArray<RowHandle>();
		return Selected.IsEmpty() ? InvalidRowHandle : Selected[0];
	}

	SSearchPalette::FActionItem SSearchPalette::GetHighlightedAction() const
	{
		TArray<FActionItem> Selected = ActionList ? ActionList->GetSelectedItems() : TArray<FActionItem>();
		return Selected.IsEmpty() ? FActionItem() : Selected[0];
	}

	TSharedRef<ITableRow> SSearchPalette::MakeResultRow(RowHandle Row, const TSharedRef<STableViewBase>& Owner)
	{
		const FName* GroupId = ResultGroups.Find(Row);
		const FGroupDescription* Group = GroupId
			? Groups.FindByPredicate([GroupId](const FGroupDescription& Entry) { return Entry.Id == *GroupId; })
			: nullptr;

		return SNew(STableRow<RowHandle>, Owner)
			.Style(&Private::GetRowStyle())
			.Padding(FMargin(6.0f, 3.0f))
			.OnDragDetected_Lambda([Row](const FGeometry&, const FPointerEvent&)
				{
					ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
					const TSharedPtr<FDragDropOperation> Drag = Storage ? ResultActions::MakePlaceDragDrop(*Storage, Row) : nullptr;
					return Drag ? FReply::Handled().BeginDragDrop(Drag.ToSharedRef()) : FReply::Unhandled();
				})
			[
				// The label widgets bring their own icon, so the group only shows as text.
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 1.0f, 8.0f, 1.0f)
				[
					MakeResultThumbnail(Row, Private::ThumbnailSize)
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					// A long name is cut at the category rather than drawn under it, and a tall label at the row's height.
					SNew(SBox)
					.HeightOverride(Private::ResultRowHeight)
					.VAlign(VAlign_Center)
					.Clipping(EWidgetClipping::ClipToBounds)
					[
						MakeResultLabel(Row)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(Group ? Group->Name : FText::GetEmpty())
					.Font(GetResultFont())
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
			];
	}

	TSharedRef<ITableRow> SSearchPalette::MakeActionRow(FActionItem Item, const TSharedRef<STableViewBase>& Owner)
	{
		return SNew(STableRow<FActionItem>, Owner)
			.Style(&Private::GetRowStyle())
			.Padding(FMargin(6.0f, 3.0f))
			.ToolTipText(Item->Tooltip)
			[
				SNew(SHorizontalBox)
				.IsEnabled(Item->bCanRun)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SImage)
					.Image(Item->Icon.GetOptionalIcon())
					.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(Item->Label)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("EnterHint", "Enter"))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Visibility_Lambda([this, Item]()
						{
							return GetEnterAction() == Item ? EVisibility::Visible : EVisibility::Hidden;
						})
				]
			];
	}

#if WITH_AUTOMATION_TESTS
	void SSearchPalette::SetSearchTextForTesting(const FText& Text)
	{
		SearchBox->SetText(Text);
		OnSearchTextChanged(Text);
	}

	bool SSearchPalette::IsSearchingForTesting() const
	{
		return SearchResults && SearchResults->HasPendingSearches();
	}

	TArray<ResultActions::FEntry> SSearchPalette::GetActionsForTesting() const
	{
		TArray<ResultActions::FEntry> Entries;
		for (const FActionItem& Item : Actions)
		{
			Entries.Add(*Item);
		}
		return Entries;
	}

	bool SSearchPalette::HandleKeyForTesting(const FKey& Key, bool bShift)
	{
		return HandleKey(Key, bShift);
	}
#endif
} // namespace UE::UniversalSearch::UI

#undef LOCTEXT_NAMESPACE
