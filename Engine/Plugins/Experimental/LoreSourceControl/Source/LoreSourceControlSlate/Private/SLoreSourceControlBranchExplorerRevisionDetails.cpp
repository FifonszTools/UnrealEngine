// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SLoreSourceControlBranchExplorerRevisionDetails.h"
#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Framework/Application/IMenu.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformApplicationMisc.h"
#include "ILoreSourceControlBranchExplorerController.h"
#include "ILoreSourceControlBranchExplorerRevisionDetailsController.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Internationalization/Text.h"
#include "Layout/Geometry.h"
#include "Math/Color.h"
#include "Misc/PackageName.h"
#include "RevisionControlStyle/RevisionControlStyle.h"
#include "SAvatar.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Styling/StyleDefaults.h"
#include "Textures/SlateIcon.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Images/SThrobber.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SClassPill.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SHeaderRow.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "SLoreSourceControlBranchExplorerRevisionDetails"

namespace BranchExplorerRevisionDetailsDefs
{
	const FName ColumnID_Title("Title");
	const FName ColumnID_Asset("Asset");
	const FName ColumnID_State("State");

	/** Shared by the header and the file rows, which draw their own State cell */
	constexpr float StateColumnWidth = 52.f;

	/** Rows paint their own background, inset from the panel edges */
	const FTableRowStyle& GetPlainRowStyle()
	{
		static const FTableRowStyle PlainRowStyle = FTableRowStyle(FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row"))
			.SetEvenRowBackgroundBrush(FSlateNoResource())
			.SetOddRowBackgroundBrush(FSlateNoResource());
		return PlainRowStyle;
	}
}

/** What an entry of the Revision Details list shows */
enum class ELoreBranchExplorerRevisionDetailsEntryType : uint8
{
	/** Author, date, description, change counts and the asset toolbar, which scroll along with the files */
	Details,
	File,
	/** A throbber while the files load, or why none is listed */
	FilesStatus,
};

struct FLoreBranchExplorerRevisionDetailsEntry
{
	ELoreBranchExplorerRevisionDetailsEntryType Type = ELoreBranchExplorerRevisionDetailsEntryType::File;
	TSharedPtr<FLoreBranchExplorerRevisionFileData> File;
};

/** Opens up the clipped widget reveal, which scrolls by the widget's geometry rather than by item index */
class SLoreBranchExplorerRevisionDetailsListView : public SListView<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>
{
public:
	using SListView<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>::ScrollNestedClippedWidgetIntoView;
};

/** Row of the files changed by the shown revision */
class SLoreBranchExplorerRevisionFileRow : public STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>
{
public:
	SLATE_BEGIN_ARGS(SLoreBranchExplorerRevisionFileRow) {}
		SLATE_ARGUMENT(TSharedPtr<FLoreBranchExplorerRevisionFileData>, Item)
		SLATE_ARGUMENT(TSharedPtr<ILoreSourceControlBranchExplorerRevisionDetailsController>, DetailsController)
		/** The revision that changed the file */
		SLATE_ARGUMENT(FString, RevisionId)
		SLATE_ARGUMENT(int64, RevisionNumber)
		/** The focus actions only show on a branch the project can be synced to */
		SLATE_ATTRIBUTE(bool, IsSyncableBranch)
		SLATE_ATTRIBUTE(bool, IsSyncedRevision)
		SLATE_ATTRIBUTE(bool, CanSyncToRevision)
		/** Searched text, highlighted in the name */
		SLATE_ATTRIBUTE(FText, HighlightText)
		/** Keyboard navigation moved the focus to this row */
		SLATE_EVENT(FSimpleDelegate, OnNavigatedTo)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& InOwnerTableView)
	{
		Item = InArgs._Item;
		DetailsController = InArgs._DetailsController;
		RevisionId = InArgs._RevisionId;
		RevisionNumber = InArgs._RevisionNumber;
		IsSyncableBranch = InArgs._IsSyncableBranch;
		IsSyncedRevision = InArgs._IsSyncedRevision;
		CanSyncToRevision = InArgs._CanSyncToRevision;
		HighlightText = InArgs._HighlightText;
		OnNavigatedTo = InArgs._OnNavigatedTo;

		FocusButtonStyle = FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton");
		FocusButtonStyle.SetNormalPadding(FMargin(1.f, 1.f, 1.f, 1.f));
		FocusButtonStyle.SetPressedPadding(FMargin(1.f, 2.f, 1.f, 0.f));

		STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>::Construct(
			STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>::FArguments()
			.Style(&BranchExplorerRevisionDetailsDefs::GetPlainRowStyle())
			.ShowSelection(false)
			.Padding(FMargin(12.f, 0.f))
			.Content()
			[
				SNew(SBorder)
				.BorderImage(this, &SLoreBranchExplorerRevisionFileRow::GetBackgroundBrush)
				.Padding(0.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						MakeAssetCell()
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SBox)
						.WidthOverride(BranchExplorerRevisionDetailsDefs::StateColumnWidth)
						.HAlign(HAlign_Center)
						.VAlign(VAlign_Center)
						[
							MakeStateIcon()
						]
					]
				]
			],
			InOwnerTableView);
	}

	/** Focusable so keyboard navigation can reach the focus actions, which only show on a hovered or navigated row */
	virtual bool SupportsKeyboardFocus() const override
	{
		return true;
	}

	virtual FReply OnFocusReceived(const FGeometry& MyGeometry, const FFocusEvent& InFocusEvent) override
	{
		// Arrows only reach rows already built, so revealing a clipped row builds the next one; a click must not scroll
		if (InFocusEvent.GetCause() == EFocusCause::Navigation)
		{
			OnNavigatedTo.ExecuteIfBound();
		}
		return STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>::OnFocusReceived(MyGeometry, InFocusEvent);
	}

private:
	TSharedRef<SWidget> MakeAssetCell()
	{
		// Follows the foreground so highlighted matches keep their own text color
		static const FTextBlockStyle NameTextStyle = FTextBlockStyle(FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"))
			.SetColorAndOpacity(FSlateColor::UseForeground())
			.SetHighlightColor(FStyleColors::Background);

		return SNew(SBox)
			.HeightOverride(22.f)
			.ToolTipText(FText::FromString(Item->RelativeFilePath))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f)
				[
					SNew(SClassPill)
					.ClassName(Item->AssetType)
					.ToolTipText(FText::FromString(Item->AssetType))
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				[
					SNew(SBorder)
					.BorderImage(FStyleDefaults::GetNoBrush())
					.Padding(0.f)
					.ForegroundColor(this, &SLoreBranchExplorerRevisionFileRow::GetNameColor)
					[
						SNew(STextBlock)
						.TextStyle(&NameTextStyle)
						.Text(FText::FromString(Item->Name))
						.HighlightText(HighlightText)
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				[
					MakeFocusButton(
						ELoreBranchExplorerFocusTarget::Viewport,
#if WITH_EDITOR
						FAppStyle::GetBrush("Icons.FrameActor"),
#else
						FAppStyle::GetBrush("Icons.box-perspective"),
#endif
						NSLOCTEXT("SLoreSourceControlConflictResolution", "Button_FocusViewport_ToolTip", "Focus on this actor in the Level Viewport."))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				[
					MakeFocusButton(
						ELoreBranchExplorerFocusTarget::ContentBrowser,
#if WITH_EDITOR
						FAppStyle::GetBrush("Icons.BrowseContent"),
#else
						FAppStyle::GetBrush("Icons.Search"),
#endif
						NSLOCTEXT("SLoreSourceControlConflictResolution", "Button_FocusContentBrowser_ToolTip", "Find this asset in the Content Browser."))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f)
				[
					MakeFocusButton(
						ELoreBranchExplorerFocusTarget::ReferenceViewer,
						FAppStyle::GetBrush("Icons.Link"),
						NSLOCTEXT("SLoreSourceControlConflictResolution", "Button_FocusReferenceViewer_ToolTip", "See what other content uses or refers to this asset."))
				]
			];
	}

	TSharedRef<SWidget> MakeStateIcon()
	{
		FName StateBrushName;
		FText StateToolTip;
		switch (Item->State)
		{
		case ELoreBranchExplorerFileState::Added:
			StateBrushName = "RevisionControl.BranchHistory.Added";
			StateToolTip = LOCTEXT("FileState_Added", "Added");
			break;
		case ELoreBranchExplorerFileState::Removed:
			StateBrushName = "RevisionControl.BranchHistory.Removed";
			StateToolTip = LOCTEXT("FileState_Deleted", "Deleted");
			break;
		case ELoreBranchExplorerFileState::Modified:
			StateBrushName = "RevisionControl.BranchHistory.Modified";
			StateToolTip = LOCTEXT("FileState_Modified", "Modified");
			break;
		}

		return SNew(SImage)
			.Image(FRevisionControlStyleManager::Get().GetBrush(StateBrushName))
			.DesiredSizeOverride(FVector2D(12.f, 12.f))
			.ToolTipText(StateToolTip);
	}

	const FSlateBrush* GetBackgroundBrush() const
	{
		// Through FLinearColor, as the brush would otherwise take the sRGB FColor as linear and paint it far lighter
		static const FSlateColorBrush FirstFileBrush(FLinearColor(FColor(0x1F, 0x1F, 0x1F)));
		static const FSlateColorBrush SecondFileBrush(FStyleColors::Panel);
		// The details entry comes first, so the files start at index 1
		return IndexInList % 2 == 1 ? &FirstFileBrush : &SecondFileBrush;
	}

	TSharedRef<SWidget> MakeFocusButton(ELoreBranchExplorerFocusTarget InTarget, const FSlateBrush* InIcon, const FText& InToolTip)
	{
		return SNew(SButton)
			.ButtonStyle(&FocusButtonStyle)
			.ContentPadding(0.f)
			.ToolTipText(InToolTip)
			.Visibility(this, &SLoreBranchExplorerRevisionFileRow::GetFocusButtonVisibility)
			.IsEnabled(this, &SLoreBranchExplorerRevisionFileRow::IsFocusEnabled, InTarget)
			.OnClicked(this, &SLoreBranchExplorerRevisionFileRow::OnFocusClicked, InTarget)
			[
				SNew(SImage)
				.Image(InIcon)
				.DesiredSizeOverride(FVector2D(12.f, 12.f))
				.ColorAndOpacity(FSlateColor::UseForeground())
			];
	}

	EVisibility GetFocusButtonVisibility() const
	{
		// Collapsed so the name takes the whole column until the row is hovered
		return (IsSyncableBranch.Get() && (IsHovered() || FocusMenu.IsValid() || IsNavigatedTo())) ? EVisibility::Visible : EVisibility::Collapsed;
	}

	/** Whether keyboard navigation left the focus on this row or its actions; a click also focuses them, but must not keep the actions shown */
	bool IsNavigatedTo() const
	{
		const TSharedPtr<FSlateUser> User = FSlateApplication::Get().GetUser(FSlateApplication::Get().GetUserIndexForKeyboard());
		return User.IsValid() && User->IsWidgetInFocusPath(AsShared()) && User->ShouldShowFocus(User->GetFocusedWidget());
	}

	FSlateColor GetNameColor() const
	{
		if (IsHovered())
		{
			return FStyleColors::ForegroundHover;
		}
		return Item->State == ELoreBranchExplorerFileState::Removed ? FStyleColors::Hover : FStyleColors::Foreground;
	}

	bool IsFocusEnabled(ELoreBranchExplorerFocusTarget InTarget) const
	{
		// Slate still evaluates this while hidden, and a focusability check can load packages
		if (GetFocusButtonVisibility() != EVisibility::Visible)
		{
			return false;
		}
		if (IsFocusable(InTarget))
		{
			return true;
		}
		// Not focusable as synced, but the menu can still sync to the shown revision where the asset exists
		return !IsSyncedRevision.Get() && CanSyncToRevisionAndFocus() && FPackageName::IsPackageFilename(Item->AbsoluteFilePath);
	}

	bool IsFocusable(ELoreBranchExplorerFocusTarget InTarget) const
	{
		return DetailsController->IsFocusable(InTarget, Item->AbsoluteFilePath);
	}

	bool CanSyncToRevisionAndFocus() const
	{
		return CanSyncToRevision.Get() && Item->State != ELoreBranchExplorerFileState::Removed;
	}

	void Focus(ELoreBranchExplorerFocusTarget InTarget)
	{
		DetailsController->Focus(InTarget, Item->AbsoluteFilePath);
	}

	void SyncToRevisionAndFocus(ELoreBranchExplorerFocusTarget InTarget)
	{
		DetailsController->SyncToRevisionAndFocus(RevisionId, InTarget, Item->AbsoluteFilePath);
	}

	FReply OnFocusClicked(ELoreBranchExplorerFocusTarget InTarget)
	{
		if (IsSyncedRevision.Get())
		{
			Focus(InTarget);
		}
		else
		{
			ShowFocusMenu(InTarget);
		}
		return FReply::Handled();
	}

	void ShowFocusMenu(ELoreBranchExplorerFocusTarget InTarget)
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);

		// Same texts as the legacy Branch History, so their translations are reused
		MenuBuilder.AddMenuEntry(
			FText::Format(NSLOCTEXT("SLoreSourceControlBranchHistory", "Button_Sync", "Sync to Revision {0}"), RevisionNumber),
			NSLOCTEXT("SLoreSourceControlBranchHistory", "Button_Sync_ToolTip", "View the version of the asset that exists in the revision you selected."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.ArrowDown"),
			FUIAction(
				FExecuteAction::CreateSP(this, &SLoreBranchExplorerRevisionFileRow::SyncToRevisionAndFocus, InTarget),
				FCanExecuteAction::CreateSP(this, &SLoreBranchExplorerRevisionFileRow::CanSyncToRevisionAndFocus)));

		MenuBuilder.AddMenuEntry(
			NSLOCTEXT("SLoreSourceControlBranchHistory", "Button_View", "View in current Revision"),
			NSLOCTEXT("SLoreSourceControlBranchHistory", "Button_View_ToolTip", "View the version of the asset that exists in your current revision."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.ArrowRight"),
			FUIAction(
				FExecuteAction::CreateSP(this, &SLoreBranchExplorerRevisionFileRow::Focus, InTarget),
				FCanExecuteAction::CreateSP(this, &SLoreBranchExplorerRevisionFileRow::IsFocusable, InTarget)));

		FocusMenu = FSlateApplication::Get().PushMenu(
			AsShared(),
			FWidgetPath(),
			MenuBuilder.MakeWidget(),
			FSlateApplication::Get().GetCursorPos(),
			FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));

		if (FocusMenu.IsValid())
		{
			FocusMenu->GetOnMenuDismissed().AddSP(this, &SLoreBranchExplorerRevisionFileRow::OnFocusMenuDismissed);
		}
	}

	void OnFocusMenuDismissed(TSharedRef<IMenu> InMenu)
	{
		FocusMenu.Reset();
	}

	TSharedPtr<FLoreBranchExplorerRevisionFileData> Item;
	TSharedPtr<ILoreSourceControlBranchExplorerRevisionDetailsController> DetailsController;
	FString RevisionId;
	int64 RevisionNumber = 0;
	TAttribute<bool> IsSyncableBranch;
	TAttribute<bool> IsSyncedRevision;
	TAttribute<bool> CanSyncToRevision;
	TAttribute<FText> HighlightText;
	FSimpleDelegate OnNavigatedTo;
	FButtonStyle FocusButtonStyle;
	/** Keeps the focus buttons shown while their menu is open */
	TSharedPtr<IMenu> FocusMenu;
};

void SLoreSourceControlBranchExplorerRevisionDetails::Construct(const FArguments& InArgs)
{
	Controller = InArgs._Controller;
	check(Controller.IsValid());
	DetailsController = Controller->GetRevisionDetailsController();
	Layout = InArgs._Layout;
	OnShowRevisionInOtherViewDelegate = InArgs._OnShowRevisionInOtherView;
	OnFollowRevisionLinkDelegate = InArgs._OnFollowRevisionLink;
	BackToolTip = InArgs._BackToolTip;
	OnGoBackDelegate = InArgs._OnGoBack;

	FilesStatusEntry = MakeShared<FLoreBranchExplorerRevisionDetailsEntry>();
	FilesStatusEntry->Type = ELoreBranchExplorerRevisionDetailsEntryType::FilesStatus;

	Controller->OnRevisionSelected().AddSP(this, &SLoreSourceControlBranchExplorerRevisionDetails::OnRevisionSelected);
	DetailsController->OnRevisionDetailsChanged().AddSP(this, &SLoreSourceControlBranchExplorerRevisionDetails::OnRevisionDetailsChanged);

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
		.Padding(0.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				MakeHeader()
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					SNew(SVerticalBox)
					.Visibility_Lambda([this]() { return Revision.IsValid() ? EVisibility::Visible : EVisibility::Collapsed; })
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(12.f, 8.f)
					[
						SAssignNew(TitleBox, SBox)
					]
					+ SVerticalBox::Slot()
					.FillHeight(1.f)
					[
						// The whole details scroll as entries of this list, so its files stay virtualized
						SAssignNew(ListView, SLoreBranchExplorerRevisionDetailsListView)
						.ListViewStyle(&FAppStyle::Get().GetWidgetStyle<FTableViewStyle>("SimpleListView"))
						.ListItemsSource(&ListEntries)
						.OnGenerateRow(this, &SLoreSourceControlBranchExplorerRevisionDetails::OnGenerateListRow)
						.SelectionMode(ESelectionMode::None)
						// Without selection the list can't track a row to move from, so arrows move focus between rows instead
						.HandleDirectionalNavigation(false)
						// Scrolls a navigated row just enough to show it, instead of centering it
						.ScrollIntoViewAlignment(EScrollIntoViewAlignment::IntoView)
					]
				]
				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					SNew(SThrobber)
					.Visibility_Lambda([this]() { return IsLoadingRevision() ? EVisibility::Visible : EVisibility::Collapsed; })
				]
			]
		]
	];

	OnRevisionSelected(Controller->GetSelectedRevisionBranchId(), Controller->GetSelectedRevisionId());
}

SLoreSourceControlBranchExplorerRevisionDetails::~SLoreSourceControlBranchExplorerRevisionDetails()
{
	if (!IsEngineExitRequested())
	{
		Controller->OnRevisionSelected().RemoveAll(this);
		DetailsController->OnRevisionDetailsChanged().RemoveAll(this);
	}
}

void SLoreSourceControlBranchExplorerRevisionDetails::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	// Requested here so nothing is fetched while the panel is collapsed
	if (bIsDetailsRequestPending)
	{
		bIsDetailsRequestPending = false;
		DetailsController->RequestRevisionDetails(BranchId, RevisionId);
	}
}

void SLoreSourceControlBranchExplorerRevisionDetails::RefreshDetails()
{
	bIsDetailsRequestPending = true;
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeHeader()
{
	static const FHeaderRowStyle HeaderStyle = FHeaderRowStyle(FAppStyle::Get().GetWidgetStyle<FHeaderRowStyle>("TableView.Header"))
		.SetHorizontalSeparatorThickness(1.f);

	// Only the foreground reacts to hover, with no background
	static const FButtonStyle BackButtonStyle = FButtonStyle(FAppStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
		.SetNormalForeground(FStyleColors::Foreground)
		.SetHoveredForeground(FStyleColors::ForegroundHover)
		.SetPressedForeground(FStyleColors::ForegroundHover)
		.SetNormalPadding(FMargin(0.f))
		.SetPressedPadding(FMargin(0.f));

	return SNew(SHeaderRow)
		.Style(&HeaderStyle)
		+ SHeaderRow::Column(BranchExplorerRevisionDetailsDefs::ColumnID_Title)
		.HeaderContentPadding(FMargin(12.f, 0.f))
		.HeaderContent()
		[
			// With the separator below, 32px tall
			SNew(SBox)
			.HeightOverride(31.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("Header", "Revision Details"))
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				[
					SNew(SButton)
					.ButtonStyle(&BackButtonStyle)
					.ContentPadding(FMargin(0.f))
					.Visibility_Lambda([this]() { return BackToolTip.Get().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
					.ToolTipText(BackToolTip)
					.OnClicked_Lambda([this]()
					{
						OnGoBackDelegate.ExecuteIfBound();
						return FReply::Handled();
					})
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SNew(SImage)
							.Image(FAppStyle::Get().GetBrush("Icons.ArrowLeft"))
							.DesiredSizeOverride(FVector2D(14.f, 14.f))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(4.f, 0.f, 0.f, 0.f)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("Back", "Back"))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]
					]
				]
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeTitle()
{
	if (!Revision.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	const FText Title = FText::Format(
		LOCTEXT("Title", "{0}@{1}"),
		Controller->GetBranchDisplayName(Controller->GetRepositoryRoot(), Revision->BranchId),
		FText::FromString(FString::Printf(TEXT("%" INT64_FMT), Revision->Number)));

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(Title)
			.ToolTipText(Title)
			.Font(FAppStyle::Get().GetFontStyle("NormalFontBold"))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.f, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Visibility(this, &SLoreSourceControlBranchExplorerRevisionDetails::GetHoverActionVisibility)
			.ContentPadding(FMargin(-7.f, 2.f)) // Intentional negative padding
			.ToolTipText_Lambda([this]()
			{
				return Controller->GetCurrentView() == ELoreBranchExplorerView::RevisionHistory
					? LOCTEXT("OpenInGraph_ToolTip", "Open revision in Graph")
					: LOCTEXT("OpenInHistory_ToolTip", "Open revision in Revision History");
			})
			.OnClicked_Lambda([this]()
			{
				OnShowRevisionInOtherViewDelegate.ExecuteIfBound(Revision->BranchId, Revision->Id);
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.BranchExplorer.RevisionChangeView"))
			]
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(2.f, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Visibility(this, &SLoreSourceControlBranchExplorerRevisionDetails::GetSyncButtonVisibility)
			.IsEnabled_Lambda([this]()
			{
				return Controller->CanSyncToRevision(RevisionId);
			})
			.ContentPadding(FMargin(-7.f, 2.f)) // Intentional negative padding
			.ToolTipText_Lambda([this, RevisionNumber = Revision->Number]()
			{
				FText ErrorMessage;
				if (!Controller->CanSyncToRevision(RevisionId, &ErrorMessage))
				{
					return ErrorMessage;
				}
				return FText::Format(LOCTEXT("Sync_ToolTip", "Sync your local copy of the project to revision {0}."), RevisionNumber);
			})
			.OnClicked_Lambda([this]()
			{
				Controller->SyncToRevision(RevisionId);
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.StatusBar.NotAtLatestRevision"))
			]
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(2.f, 0.f, 0.f, 0.f)
		[
			SNew(SButton)
			.Visibility(this, &SLoreSourceControlBranchExplorerRevisionDetails::GetRestoreAsLatestButtonVisibility)
			.ContentPadding(FMargin(-7.f, 2.f)) // Intentional negative padding
			.ToolTipText(LOCTEXT("RestoreAsLatest_ToolTip", "Restore this copy of the project as the latest revision."))
			.OnClicked_Lambda([this]()
			{
				Controller->RestoreAsLatest(RevisionId);
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.StatusBar.Promote"))
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeSummary()
{
	if (!Revision.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	const FSlateFontInfo SmallFont = FAppStyle::Get().GetFontStyle("SmallFont");

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SAvatar)
				.Identifier(Revision->CreatedBy.Id.Replace(TEXT("-"), TEXT("")))
				.Description(Revision->CreatedBy.DisplayName)
				.ToolTipText(FText::FromString(Revision->CreatedBy.DisplayName))
			]
			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Revision->CreatedBy.DisplayName))
				.Font(SmallFont)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.f, 4.f, 0.f, 0.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Calendar"))
				.DesiredSizeOverride(FVector2D(12.f, 12.f))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(FText::AsDateTime(Revision->CreatedAt, EDateTimeStyle::Medium, EDateTimeStyle::Short))
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.f, 0.f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("|")))
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.File"))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return GetCountText(Files.Num()); })
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			MakeBranchedFrom()
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.f, 8.f, 0.f, 0.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			[
				SNew(SBox)
				.MaxDesiredHeight(126.f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SNew(SMultiLineEditableText)
						.Text(FText::FromString(Revision->Message))
						.IsReadOnly(true)
						.AutoWrapText(true)
						.SelectWordOnMouseDoubleClick(true)
					]
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Top)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.Visibility(this, &SLoreSourceControlBranchExplorerRevisionDetails::GetHoverActionVisibility)
				.ContentPadding(FMargin(2.f))
				.ToolTipText(LOCTEXT("CopyDescription_ToolTip", "Copy revision description."))
				.OnClicked_Lambda([this]()
				{
					if (Revision.IsValid())
					{
						FPlatformApplicationMisc::ClipboardCopy(*Revision->Message);
					}
					return FReply::Handled();
				})
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("GenericCommands.Copy"))
				]
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeBranchedFrom()
{
	// Revision History lists the branch point among a child branch's revisions, where it stands for the start of the branch
	const TSharedPtr<FLoreBranchExplorerBranchData> ShownBranch = Controller->GetBranchData(BranchId);
	if (!Revision.IsValid() || !ShownBranch.IsValid() || !ShownBranch->HasParent() || ShownBranch->BranchPoint != Revision->Id)
	{
		return SNullWidget::NullWidget;
	}

	// Ancestors are listed even when archived, so a missing parent means its info couldn't be fetched
	const TSharedPtr<FLoreBranchExplorerBranchData> ParentBranch = Controller->GetBranchData(ShownBranch->ParentId);
	if (!ParentBranch.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	static const FHyperlinkStyle LinkStyle = []()
	{
		FHyperlinkStyle Style = FAppStyle::Get().GetWidgetStyle<FHyperlinkStyle>("HoverOnlyHyperlink");
		Style.TextStyle
			.SetFont(FAppStyle::Get().GetFontStyle("SmallFont"))
			.SetColorAndOpacity(FSlateColor::UseForeground());
		Style.UnderlineStyle.Hovered.TintColor = FStyleColors::ForegroundHover;
		return Style;
	}();

	// Read on every paint, as the parent can be archived or unarchived while its branch point is shown
	const auto GetParentRef =[this, ParentBranchId = ParentBranch->Id, RevisionNumber = static_cast<uint64>(Revision->Number)]()
	{
		const TSharedPtr<FLoreBranchExplorerBranchData> Parent = Controller->GetBranchData(ParentBranchId);
		return Controller->FormatRevisionRef(
			Controller->GetBranchDisplayName(Controller->GetRepositoryRoot(), ParentBranchId),
			RevisionNumber,
			Parent.IsValid() && Parent->bDeletedRemote);
	};

	const TSharedRef<SHyperlink> ParentLink = SNew(SHyperlink)
		.Style(&LinkStyle)
		.Text_Lambda(GetParentRef)
		.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		.ToolTipText_Lambda([this, GetParentRef]()
		{
			return Controller->GetCurrentView() == ELoreBranchExplorerView::RevisionHistory
				? FText::Format(LOCTEXT("BranchedFrom_HistoryToolTip", "View {0} in Revision History"), GetParentRef())
				: FText::Format(LOCTEXT("BranchedFrom_GraphToolTip", "View {0} in Branch Graph"), GetParentRef());
		})
		.OnNavigate_Lambda([this, ParentBranchId = ParentBranch->Id, BranchPointId = Revision->Id]()
		{
			OnFollowRevisionLinkDelegate.ExecuteIfBound(ParentBranchId, BranchPointId);
		});

	const FSlateFontInfo SmallFont = FAppStyle::Get().GetFontStyle("SmallFont");
	return SNew(SBox)
		.Padding(FMargin(0.f, 4.f, 0.f, 0.f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(FRevisionControlStyleManager::Get().GetBrush("RevisionControl.BranchExplorer.BranchList.Branch"))
				.DesiredSizeOverride(FVector2D(12.f, 12.f))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("BranchedFrom_Label", "Branched from:"))
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			// Shrinks rather than grows, so a long name ends in an ellipsis and the link stays as wide as its text
			+ SHorizontalBox::Slot()
			.FillContentWidth(0.f, 1.f)
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(SBorder)
				.BorderImage(FStyleDefaults::GetNoBrush())
				.Padding(0.f)
				.ForegroundColor_Lambda([WeakParentLink = TWeakPtr<SHyperlink>(ParentLink)]()
				{
					const TSharedPtr<SHyperlink> Link = WeakParentLink.Pin();
					return Link.IsValid() && Link->IsHovered() ? FStyleColors::ForegroundHover : FStyleColors::Foreground;
				})
				[
					ParentLink
				]
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeChangeCounts()
{
	const FSlateFontInfo SmallFont = FAppStyle::Get().GetFontStyle("SmallFont");
	const auto MakeCount = [&SmallFont](TFunction<FText()> InGetCountText, const FSlateColor& InCountColor, const FText& InLabel) -> TSharedRef<SWidget>
	{
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda(MoveTemp(InGetCountText))
				.Font(SmallFont)
				.ColorAndOpacity(InCountColor)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(InLabel)
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	};

	static const FSlateRoundedBoxBrush BackgroundBrush(FStyleColors::Header, 4.f);
	return SNew(SBorder)
		.BorderImage(&BackgroundBrush)
		.Padding(0.f, 6.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			[
				MakeCount([this]() { return GetCountText(NumModified); }, FStyleColors::Warning, LOCTEXT("Count_Modified", "Modified"))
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
				MakeCount(
					[this]() { return NumRemoved > 0 ? FText::Format(LOCTEXT("Count_RemovedValue", "-{0}"), NumRemoved) : GetCountText(NumRemoved); },
					FStyleColors::Error,
					LOCTEXT("Count_Removed", "Deleted"))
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
				MakeCount(
					[this]() { return NumAdded > 0 ? FText::Format(LOCTEXT("Count_AddedValue", "+{0}"), NumAdded) : GetCountText(NumAdded); },
					FStyleColors::AccentBlue,
					LOCTEXT("Count_Added", "Added"))
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeAssetToolbar()
{
	static const FSlateRoundedBoxBrush FilterActiveDotBrush(FStyleColors::AccentRed, 3.f);

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Brushes.Header"))
			.Padding(4.f, 0.f)
			[
				SNew(SBox)
				.HeightOverride(29.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(SComboButton)
						.ButtonStyle(FAppStyle::Get(), "SimpleButton")
						.ToolTipText(LOCTEXT("StateFilter_ToolTip", "Filter assets by state"))
						.OnGetMenuContent(this, &SLoreSourceControlBranchExplorerRevisionDetails::MakeStateFilterMenu)
						.ButtonContent()
						[
							SNew(SOverlay)
							+ SOverlay::Slot()
							[
								SNew(SImage)
								.Image(FAppStyle::Get().GetBrush("Icons.Filter"))
								.ColorAndOpacity(FSlateColor::UseForeground())
							]
							+ SOverlay::Slot()
							.HAlign(HAlign_Right)
							.VAlign(VAlign_Top)
							[
								SNew(SImage)
								.Visibility_Lambda([this]() { return HiddenStates.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
								.Image(&FilterActiveDotBrush)
								.DesiredSizeOverride(FVector2D(6.f, 6.f))
							]
						]
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.VAlign(VAlign_Center)
					.Padding(4.f, 0.f, 0.f, 0.f)
					[
						SNew(SBox)
						.HeightOverride(22.f)
						[
							SAssignNew(SearchBox, SSearchBox)
							.InitialText(SearchText)
							.HintText(LOCTEXT("Search_Hint", "Search"))
							.OnTextChanged(this, &SLoreSourceControlBranchExplorerRevisionDetails::OnSearchTextChanged)
							.OnKeyDownHandler(this, &SLoreSourceControlBranchExplorerRevisionDetails::OnSearchKeyDown)
						]
					]
				]
			]
		]
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBox)
			.HeightOverride(1.f)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Brushes.Recessed"))
			]
		];
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeStateFilterMenu()
{
	// Stays open so several states can be toggled in a row
	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/false, nullptr);

	MenuBuilder.BeginSection(NAME_None, LOCTEXT("StateFilter_Header", "Filter by state"));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ResetFilters_Label", "Reset filters"),
		LOCTEXT("ResetFilters_ToolTip", "Show assets in every state"),
		FSlateIcon(FRevisionControlStyleManager::Get().GetStyleSetName(), "RevisionControl.Filter.ResetToDefault"),
		FUIAction(FExecuteAction::CreateSP(this, &SLoreSourceControlBranchExplorerRevisionDetails::ResetStateFilter)));

	const auto AddStateEntry = [this, &MenuBuilder](ELoreBranchExplorerFileState InState, const FText& InLabel)
	{
		MenuBuilder.AddMenuEntry(
			InLabel,
			FText::GetEmpty(),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &SLoreSourceControlBranchExplorerRevisionDetails::ToggleStateShown, InState),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &SLoreSourceControlBranchExplorerRevisionDetails::IsStateShown, InState)),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	};
	AddStateEntry(ELoreBranchExplorerFileState::Modified, LOCTEXT("StateFilter_Modified", "Modified Assets"));
	AddStateEntry(ELoreBranchExplorerFileState::Removed, LOCTEXT("StateFilter_Deleted", "Deleted Assets"));
	AddStateEntry(ELoreBranchExplorerFileState::Added, LOCTEXT("StateFilter_Added", "Added Assets"));

	MenuBuilder.EndSection();

	return MenuBuilder.MakeWidget();
}

TSharedRef<SWidget> SLoreSourceControlBranchExplorerRevisionDetails::MakeAssetColumnsHeader()
{
	return SNew(SHeaderRow)
		+ SHeaderRow::Column(BranchExplorerRevisionDetailsDefs::ColumnID_Asset)
		.DefaultLabel(LOCTEXT("ColumnLabel_Asset", "Asset"))
		.FillWidth(1.f)
		+ SHeaderRow::Column(BranchExplorerRevisionDetailsDefs::ColumnID_State)
		.DefaultLabel(LOCTEXT("ColumnLabel_State", "State"))
		.FixedWidth(BranchExplorerRevisionDetailsDefs::StateColumnWidth)
		.HAlignHeader(HAlign_Center);
}

TSharedRef<ITableRow> SLoreSourceControlBranchExplorerRevisionDetails::OnGenerateListRow(TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry> InEntry, const TSharedRef<STableViewBase>& InOwnerTable)
{
	switch (InEntry->Type)
	{
	case ELoreBranchExplorerRevisionDetailsEntryType::Details:
		return SNew(STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>, InOwnerTable)
			.Style(&BranchExplorerRevisionDetailsDefs::GetPlainRowStyle())
			.ShowSelection(false)
			.Padding(FMargin(12.f, 0.f))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeSummary()
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 8.f)
				[
					MakeChangeCounts()
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeAssetToolbar()
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeAssetColumnsHeader()
				]
			];

	case ELoreBranchExplorerRevisionDetailsEntryType::FilesStatus:
		return SNew(STableRow<TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>>, InOwnerTable)
			.Style(&BranchExplorerRevisionDetailsDefs::GetPlainRowStyle())
			.ShowSelection(false)
			.Padding(FMargin(20.f, 20.f))
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				[
					SNew(SThrobber)
					.Visibility_Lambda([this]() { return IsLoadingFiles() ? EVisibility::Visible : EVisibility::Collapsed; })
				]
				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				[
					SNew(STextBlock)
					.Visibility_Lambda([this]()
					{
						// A failed fetch leaves the files unknown, which is neither message
						return Revision.IsValid() && Revision->Files.IsSet() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
					})
					.Text_Lambda([this]()
					{
						return Files.IsEmpty()
							? LOCTEXT("NoAssetsChanged", "No assets changed in this revision.")
							: LOCTEXT("NoAssetsMatch", "No assets match your filters.");
					})
					.ColorAndOpacity(FStyleColors::Hover2)
				]
			];

	case ELoreBranchExplorerRevisionDetailsEntryType::File:
	default:
		return SNew(SLoreBranchExplorerRevisionFileRow, InOwnerTable)
			.Item(InEntry->File)
			.DetailsController(DetailsController)
			.RevisionId(Revision->Id)
			.RevisionNumber(Revision->Number)
			.IsSyncableBranch(this, &SLoreSourceControlBranchExplorerRevisionDetails::IsSyncableBranch)
			.IsSyncedRevision(this, &SLoreSourceControlBranchExplorerRevisionDetails::IsSyncedRevision)
			.CanSyncToRevision_Lambda([this]() { return Controller->CanSyncToRevision(RevisionId); })
			.HighlightText_Lambda([this]() { return SearchText; })
			.OnNavigatedTo_Lambda([this, InEntry]()
			{
				// By the row's geometry, as scrolling to an item index assumes even entries and the details entry is far taller
				if (const TSharedPtr<ITableRow> Row = ListView->WidgetFromItem(InEntry))
				{
					ListView->ScrollNestedClippedWidgetIntoView(*Row->AsWidget());
				}
			});
	}
}

void SLoreSourceControlBranchExplorerRevisionDetails::OnRevisionSelected(const FString& InBranchId, const FString& InRevisionId)
{
	// Not in UpdateDetailsView, which also runs when the shown revision finishes loading
	if (InRevisionId != RevisionId)
	{
		ResetAssetFilters();

		// The details are the list's first entry, so the new revision starts with them in view
		ListView->ScrollToTop();
	}

	// Rebuilt even for the same revision, as the branch point only links its parent when shown from the child branch
	if (InBranchId != BranchId)
	{
		Revision.Reset();
	}

	BranchId = InBranchId;
	RevisionId = InRevisionId;
	RefreshDetails();
	UpdateDetailsView();
}

void SLoreSourceControlBranchExplorerRevisionDetails::OnRevisionDetailsChanged(const FString& InRevisionId)
{
	if (InRevisionId == RevisionId)
	{
		UpdateDetailsView();
	}
}

void SLoreSourceControlBranchExplorerRevisionDetails::UpdateDetailsView()
{
	const TSharedPtr<FLoreBranchExplorerRevisionData> NewRevision = DetailsController->FindRevision(BranchId, RevisionId);
	if (NewRevision != Revision)
	{
		Revision = NewRevision;
		TitleBox->SetContent(MakeTitle());

		// A new entry, so the list builds the details of this revision instead of reusing the previous row
		DetailsEntry = MakeShared<FLoreBranchExplorerRevisionDetailsEntry>();
		DetailsEntry->Type = ELoreBranchExplorerRevisionDetailsEntryType::Details;
	}

	Files = Revision.IsValid() && Revision->Files.IsSet() ? Revision->Files.GetValue() : TArray<TSharedPtr<FLoreBranchExplorerRevisionFileData>>();

	// Kept across filter changes, so the list reuses the rows of files that stay shown
	FileEntries.Reset(Files.Num());
	for (const TSharedPtr<FLoreBranchExplorerRevisionFileData>& File : Files)
	{
		TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry> FileEntry = MakeShared<FLoreBranchExplorerRevisionDetailsEntry>();
		FileEntry->File = File;
		FileEntries.Add(MoveTemp(FileEntry));
	}

	UpdateShownFiles();
}

void SLoreSourceControlBranchExplorerRevisionDetails::UpdateShownFiles()
{
	ListEntries.Reset();
	NumModified = 0;
	NumRemoved = 0;
	NumAdded = 0;

	if (!Revision.IsValid())
	{
		ListView->RequestListRefresh();
		return;
	}

	ListEntries.Add(DetailsEntry);

	const FString SearchString = SearchText.ToString();
	for (const TSharedPtr<FLoreBranchExplorerRevisionDetailsEntry>& FileEntry : FileEntries)
	{
		const FLoreBranchExplorerRevisionFileData& File = *FileEntry->File;
		if (HiddenStates.Contains(File.State))
		{
			continue;
		}

		// The path reaches a folder, like a level's external actors, and the type a class, like every Static Mesh
		if (!SearchString.IsEmpty()
			&& !File.Name.Contains(SearchString, ESearchCase::IgnoreCase)
			&& !File.RelativeFilePath.Contains(SearchString, ESearchCase::IgnoreCase)
			&& !File.AssetType.Contains(SearchString, ESearchCase::IgnoreCase))
		{
			continue;
		}

		ListEntries.Add(FileEntry);
		switch (File.State)
		{
		case ELoreBranchExplorerFileState::Modified:
			++NumModified;
			break;
		case ELoreBranchExplorerFileState::Removed:
			++NumRemoved;
			break;
		case ELoreBranchExplorerFileState::Added:
			++NumAdded;
			break;
		}
	}

	if (ListEntries.Num() == 1)
	{
		ListEntries.Add(FilesStatusEntry);
	}

	ListView->RequestListRefresh();
}

void SLoreSourceControlBranchExplorerRevisionDetails::OnSearchTextChanged(const FText& InText)
{
	SearchText = InText;
	UpdateShownFiles();
}

FReply SLoreSourceControlBranchExplorerRevisionDetails::OnSearchKeyDown(const FGeometry& InGeometry, const FKeyEvent& InKeyEvent)
{
	// The search box would revert to the text it had when focused, rather than clear it
	if (InKeyEvent.GetKey() == EKeys::Escape && !SearchBox->GetText().IsEmpty())
	{
		SearchBox->SetText(FText::GetEmpty());
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

bool SLoreSourceControlBranchExplorerRevisionDetails::IsStateShown(ELoreBranchExplorerFileState InState) const
{
	return !HiddenStates.Contains(InState);
}

void SLoreSourceControlBranchExplorerRevisionDetails::ToggleStateShown(ELoreBranchExplorerFileState InState)
{
	if (HiddenStates.Remove(InState) == 0)
	{
		HiddenStates.Add(InState);
	}
	UpdateShownFiles();
}

void SLoreSourceControlBranchExplorerRevisionDetails::ResetStateFilter()
{
	HiddenStates.Reset();
	UpdateShownFiles();
}

void SLoreSourceControlBranchExplorerRevisionDetails::ResetAssetFilters()
{
	HiddenStates.Reset();
	SearchText = FText::GetEmpty();
	// None until the list first builds the details entry
	if (SearchBox.IsValid())
	{
		SearchBox->SetText(FText::GetEmpty());
	}
}

bool SLoreSourceControlBranchExplorerRevisionDetails::IsLoadingRevision() const
{
	return !Revision.IsValid() && !RevisionId.IsEmpty() && (bIsDetailsRequestPending || DetailsController->IsRevisionLoading(RevisionId));
}

bool SLoreSourceControlBranchExplorerRevisionDetails::IsLoadingFiles() const
{
	// A revision fetched on its own has its files fetched once it arrives
	return !RevisionId.IsEmpty()
		&& !(Revision.IsValid() && Revision->Files.IsSet())
		&& (bIsDetailsRequestPending || DetailsController->IsRevisionLoading(RevisionId) || DetailsController->IsRevisionFilesLoading(RevisionId));
}

bool SLoreSourceControlBranchExplorerRevisionDetails::IsSyncedRevision() const
{
	const FString RepositoryRoot = Controller->GetRepositoryRoot();
	// On a personal branch, it is synced to its own revision apart from the one of the local branch
	return RevisionId == Controller->GetCurrentLocalRevisionId(RepositoryRoot) || RevisionId == Controller->GetRevisionId(RepositoryRoot);
}

bool SLoreSourceControlBranchExplorerRevisionDetails::IsSyncableBranch() const
{
	const FString RepositoryRoot = Controller->GetRepositoryRoot();
	// Only the local branch and the personal branch backing it up are synced to
	return BranchId == Controller->GetLocalBranchId(RepositoryRoot) || BranchId == Controller->GetBranchId(RepositoryRoot);
}

EVisibility SLoreSourceControlBranchExplorerRevisionDetails::GetSyncButtonVisibility() const
{
	return !IsSyncedRevision() && IsSyncableBranch() ? GetHoverActionVisibility() : EVisibility::Collapsed;
}

EVisibility SLoreSourceControlBranchExplorerRevisionDetails::GetRestoreAsLatestButtonVisibility() const
{
	const bool bIsRewoundRevision = Controller->IsRewound() && RevisionId == Controller->GetCurrentLocalRevisionId(Controller->GetRepositoryRoot());
	return bIsRewoundRevision && Controller->GetNumConflictsRemaining() == 0 ? GetHoverActionVisibility() : EVisibility::Collapsed;
}

EVisibility SLoreSourceControlBranchExplorerRevisionDetails::GetHoverActionVisibility() const
{
	// Hidden rather than collapsed so the title and description don't reflow on hover
	return IsHovered() ? EVisibility::Visible : EVisibility::Hidden;
}

FText SLoreSourceControlBranchExplorerRevisionDetails::GetCountText(int32 InCount) const
{
	return IsLoadingFiles() ? FText::FromString(TEXT("-")) : FText::AsNumber(InCount);
}

#undef LOCTEXT_NAMESPACE
