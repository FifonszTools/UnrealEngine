// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/Pickers/AssetPicker/STedsAssetPickerContext.h"

#include "QueryStack/TedsAssetClassRowNode.h"
#include "TedsAssetDataColumns.h"
#include "TedsAssetDataHelper.h"
#include "TedsAssetDataWidgetColumns.h"
#include "Widgets/Pickers/TedsPickerConfig.h"

#include "AssetThumbnail.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Features.h"
#include "Elements/Framework/TypedElementQueryContext.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "TedsQueryStackExecutor.h"
#include "TedsRowFilterNode.h"
#include "TedsTableViewerWidgetColumns.h"
#include "UObject/NameTypes.h"
#include "Widgets/STedsTableViewer.h"

#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Views/ITypedTableView.h"
#include "HAL/IConsoleManager.h"
#include "Input/Events.h"
#include "Layout/Visibility.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "Textures/SlateIcon.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "STedsAssetPickerContext"

namespace UE::Editor::AssetData
{
	using namespace UE::Editor::DataStorage;

	namespace Private
	{
		static const FTimespan PickerFilterFrameDuration = FTimespan::FromMilliseconds(5);
		static const FTimespan PickerFilterPublishInterval = FTimespan::FromMilliseconds(100);

		static float ProgressBarDelaySeconds = 0.1f;
		static FAutoConsoleVariableRef CVarProgressBarDelay(
			TEXT("TEDS.AssetPicker.ProgressBarDelay"),
			ProgressBarDelaySeconds,
			TEXT("Seconds an asset picker has to be filtering before its progress bar shows, so filtering that finishes quickly doesn't flash the bar."));
	} // namespace Private

	void STedsAssetPickerContext::Construct(const FArguments& InArgs)
	{
		using namespace UE::Editor::DataStorage::Queries;

		TRACE_CPUPROFILER_EVENT_SCOPE(STedsAssetPickerContext::Construct);

		Storage = GetMutableDataStorageFeature<ICoreProvider>(UE::Editor::DataStorage::StorageFeatureName);
		if (!ensureMsgf(Storage, TEXT("Cannot create a TEDS asset picker context widget before TEDS is initialized")))
		{
			ChildSlot
				[
					SNew(STextBlock)
						.Text(LOCTEXT("AssetPickerErrorText", "Unable to show assets. Check the Output Log for details."))
				];
			return;
		}

		OnSelectionChanged = InArgs._OnSelectionChanged;
		CurrentThumbnailSize = EThumbnailSize::Medium;
		bGenerateRowToolTips = InArgs._GenerateRowToolTips;
		const bool bSearchingEnabled = !InArgs._AutohideSearchBar;
		ProgressBarDelayOverride = InArgs._ProgressBarDelayOverride;

		SaveSettingsName = InArgs._SaveSettingsName;
		if (!SaveSettingsName.IsNone())
		{
			UTedsPickerConfig::Initialize();
		}

		TSharedPtr<QueryStack::IRowNode> RowSource = MakeShared<FAssetClassRowNode>(*Storage, InArgs._RootClasses);

		// The caller's asset filter; the delegate reports rows to filter out while the node keeps rows its filter accepts, hence the inversion.
		if (InArgs._OnShouldFilterAsset.IsBound())
		{
			AssetFilterNode = MakeShared<QueryStack::FRowFilterNode>(Storage, RowSource,
				[OnShouldFilterAsset = InArgs._OnShouldFilterAsset](Queries::TConstQueryContext<Queries::CurrentRowInfo> Context)
				{
					return !OnShouldFilterAsset.Execute(Context.GetCurrentRow());
				});
			AssetFilterNode->SetMaxFrameDuration(Private::PickerFilterFrameDuration);
			AssetFilterNode->SetPublishInterval(Private::PickerFilterPublishInterval);
			RowSource = AssetFilterNode;
		}

		ViewerRowsNode = RowSource;
		if (bSearchingEnabled)
		{
			SearchFilterNode = MakeSearchFilterNode(RowSource.ToSharedRef());
			ViewerRowsNode = SearchFilterNode;
		}

		const TSharedRef<SWidget> TableViewerWidget = MakeTableViewer(ViewerRowsNode);
		RestoreThumbnailSize();
		InitializeTooltipExpansion(InArgs._ExpandToolTipsByDefault);

		ChildSlot
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(4.0f, 4.0f)
				[
					MakeToolbar(bSearchingEnabled)
				]

				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SBox)
					.HeightOverride(2.0f)
					.Visibility(this, &STedsAssetPickerContext::GetFilterProgressVisibility)
					[
						SNew(SProgressBar)
						.Percent(this, &STedsAssetPickerContext::GetFilterProgress)
						.BorderPadding(FVector2D::ZeroVector)
					]
				]

				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					TableViewerWidget
				]

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(8.0f, 2.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(this, &STedsAssetPickerContext::GetItemCountText)
				]
			];
	}

	TSharedRef<SWidget> STedsAssetPickerContext::MakeTableViewer(const TSharedPtr<QueryStack::IRowNode>& InViewerRowsNode)
	{
		const IUiProvider::FPurposeID CellWidgetPurpose =
			IUiProvider::FPurposeInfo("ContentBrowser", "RowLabel", NAME_None).GeneratePurposeID();

		SAssignNew(TableViewer, STedsTableViewer)
			.QueryStack(InViewerRowsNode)
			.Columns({ FAssetNameColumn::StaticStruct(), FAssetTag::StaticStruct(), FAssetClassColumn::StaticStruct() })
			.CellWidgetPurpose(CellWidgetPurpose)
			.GenerateRowToolTip(bGenerateRowToolTips)
			.OnSelectionChanged(STedsTableViewer::FOnSelectionChanged::CreateSP(
				this, &STedsAssetPickerContext::OnAssetPickerSelectionChanged));

		return TableViewer.ToSharedRef();
	}

	TSharedRef<SWidget> STedsAssetPickerContext::MakeToolbar(bool bSearchingEnabled)
	{
		TSharedRef<SWidget> SearchWidget = SNullWidget::NullWidget;
		if (bSearchingEnabled)
		{
			SearchWidget = SNew(SSearchBox)
				.OnTextChanged(this, &STedsAssetPickerContext::OnSearchTextChanged)
				.DelayChangeNotificationsWhileTyping(false);
		}

		// Search bar on the same row as the View Options gear.
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SearchWidget
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			[
				SNew(SComboButton)
				.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
				.HasDownArrow(false)
				.OnGetMenuContent(this, &STedsAssetPickerContext::MakeViewOptionsMenu)
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Settings"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
	}

	TSharedRef<SWidget> STedsAssetPickerContext::MakeViewOptionsMenu()
	{
		FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/false, nullptr);
		AddThumbnailSizeSection(MenuBuilder);
		AddTooltipExpansionSection(MenuBuilder);
		return MenuBuilder.MakeWidget();
	}

	void STedsAssetPickerContext::AddThumbnailSizeSection(FMenuBuilder& MenuBuilder)
	{
		MenuBuilder.BeginSection(NAME_None, NSLOCTEXT("STedsAssetPickerView", "ThumbnailSizeSection", "Thumbnail Size"));
		for (int32 EnumValue = static_cast<int32>(EThumbnailSize::Tiny); EnumValue < static_cast<int32>(EThumbnailSize::MAX); ++EnumValue)
		{
			const EThumbnailSize Size = static_cast<EThumbnailSize>(EnumValue);
			MenuBuilder.AddMenuEntry(
				TedsAssetDataHelper::ThumbnailSizeToDisplayName(Size),
				FText::GetEmpty(),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateSP(this, &STedsAssetPickerContext::SetThumbnailSize, Size),
					FCanExecuteAction(),
					FIsActionChecked::CreateSP(this, &STedsAssetPickerContext::IsThumbnailSizeChecked, Size)),
				NAME_None,
				EUserInterfaceActionType::RadioButton);
		}
		MenuBuilder.EndSection();
	}

	void STedsAssetPickerContext::AddTooltipExpansionSection(FMenuBuilder& MenuBuilder)
	{
		if (!bGenerateRowToolTips)
		{
			return;
		}

		MenuBuilder.BeginSection(NAME_None, NSLOCTEXT("STedsAssetPickerView", "AssetDetailsSection", "Asset Details"));
		MenuBuilder.AddMenuEntry(
			NSLOCTEXT("STedsAssetPickerView", "AlwaysExpandTooltips", "Always Expand Tooltips"),
			NSLOCTEXT("STedsAssetPickerView", "AlwaysExpandTooltipsToolTip", "Toggle asset tooltip expansion default state"),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STedsAssetPickerContext::ToggleExpandToolTips),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STedsAssetPickerContext::AreToolTipsExpanded)),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
		MenuBuilder.EndSection();
	}

	void STedsAssetPickerContext::RestoreThumbnailSize()
	{
		// Thumbnail size is driven by columns on the table-viewer widget row.
		if (!SaveSettingsName.IsNone())
		{
			CurrentThumbnailSize = UTedsPickerConfig::Get()->GetInstanceConfig(SaveSettingsName).View.GetThumbnailSize();
		}
		const RowHandle ViewerRow = TableViewer->GetWidgetRowHandle();
		if (Storage->IsRowAvailable(ViewerRow))
		{
			Storage->AddColumn(ViewerRow, FThumbnailSizeColumn_Experimental{ .ThumbnailSize = CurrentThumbnailSize });
			Storage->AddColumn(ViewerRow, FSizeValueColumn_Experimental{ .SizeValue = TedsAssetDataHelper::ThumbnailSizeToBoxSize(CurrentThumbnailSize, ETableViewMode::List) });
			Storage->AddColumn(ViewerRow, FWidgetPaddingColumn_Experimental{ .Padding = TedsAssetDataHelper::ThumbnailSizeToPadding(CurrentThumbnailSize) });
			Storage->AddColumn(ViewerRow, FThumbnailEditModeColumn_Experimental{ .IsEditModeToggled = false });

			// Trigger a List Refresh on the table viewer because sizes have changed.
			TableViewer->RequestListRefresh();
		}
	}

	void STedsAssetPickerContext::SetThumbnailSize(EThumbnailSize NewSize)
	{
		CurrentThumbnailSize = NewSize;

		// Persist the size for this picker instance so it survives recreation.
		if (!SaveSettingsName.IsNone())
		{
			UTedsPickerConfig::Get()->SetThumbnailSize(SaveSettingsName, NewSize);
		}

		// Mutate the existing columns in place; the thumbnail cell widgets read these each layout, so the viewer picks up the new size without being rebuilt.
		const RowHandle ViewerRow = TableViewer->GetWidgetRowHandle();
		if (Storage->IsRowAvailable(ViewerRow))
		{
			if (FThumbnailSizeColumn_Experimental* ThumbnailSizeColumn = Storage->GetColumn<FThumbnailSizeColumn_Experimental>(ViewerRow))
			{
				ThumbnailSizeColumn->ThumbnailSize = NewSize;
			}
			if (FSizeValueColumn_Experimental* SizeValueColumn = Storage->GetColumn<FSizeValueColumn_Experimental>(ViewerRow))
			{
				SizeValueColumn->SizeValue = TedsAssetDataHelper::ThumbnailSizeToBoxSize(NewSize, ETableViewMode::List);
			}
			if (FWidgetPaddingColumn_Experimental* PaddingColumn = Storage->GetColumn<FWidgetPaddingColumn_Experimental>(ViewerRow))
			{
				PaddingColumn->Padding = TedsAssetDataHelper::ThumbnailSizeToPadding(NewSize);
			}

			// Trigger a List Refresh on the table viewer because sizes have changed.
			TableViewer->RequestListRefresh();
		}
	}

	// Ctrl+wheel adjusts thumbnail size without scrolling the list.
	FReply STedsAssetPickerContext::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		if (MouseEvent.IsControlDown() && TableViewer)
		{
			if (MouseEvent.GetWheelDelta() == 0.0f)
			{
				return FReply::Handled();
			}

			const int32 Delta = MouseEvent.GetWheelDelta() > 0 ? 1 : -1;
			const EThumbnailSize DesiredThumbnailSize = static_cast<EThumbnailSize>(
				FMath::Clamp<int32>(static_cast<int32>(CurrentThumbnailSize) + Delta, static_cast<int32>(EThumbnailSize::Tiny), static_cast<int32>(EThumbnailSize::MAX) - 1));
			if (DesiredThumbnailSize != CurrentThumbnailSize)
			{
				SetThumbnailSize(DesiredThumbnailSize);
			}
			// Consume the event even at the ends so the list never scrolls while Ctrl is held.
			return FReply::Handled();
		}
		return FReply::Unhandled();
	}

	void STedsAssetPickerContext::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		if (!GetFilterProgress().IsSet())
		{
			FilterProgressStartTime.Reset();
			bHasProgressBarDelayElapsed = false;
			return;
		}

		if (!FilterProgressStartTime.IsSet())
		{
			FilterProgressStartTime = InCurrentTime;
		}
		const float ProgressBarDelay = ProgressBarDelayOverride.Get(Private::ProgressBarDelaySeconds);
		bHasProgressBarDelayElapsed = InCurrentTime - FilterProgressStartTime.GetValue() >= ProgressBarDelay;
	}

	bool STedsAssetPickerContext::IsThumbnailSizeChecked(EThumbnailSize Size) const
	{
		return CurrentThumbnailSize == Size;
	}

	void STedsAssetPickerContext::InitializeTooltipExpansion(bool bExpandToolTips)
	{
		if (!SaveSettingsName.IsNone())
		{
			bExpandToolTips = UTedsPickerConfig::Get()->GetInstanceConfig(SaveSettingsName).View.GetExpandToolTips(bExpandToolTips);
		}
		const RowHandle ViewerRow = TableViewer->GetWidgetRowHandle();
		if (!bExpandToolTips && Storage->IsRowAvailable(ViewerRow))
		{
			Storage->AddColumn<FCollapsedRowToolTipsTag>(ViewerRow);
		}
	}

	void STedsAssetPickerContext::ToggleExpandToolTips()
	{
		// Flip the tag; the row tooltips re-resolve it on their next opening.
		const RowHandle ViewerRow = TableViewer->GetWidgetRowHandle();
		if (!Storage->IsRowAvailable(ViewerRow))
		{
			return;
		}

		// A currently collapsed row flips to expanded, and vice versa.
		const bool bNewExpandToolTips = Storage->HasColumns<FCollapsedRowToolTipsTag>(ViewerRow);
		if (bNewExpandToolTips)
		{
			Storage->RemoveColumn<FCollapsedRowToolTipsTag>(ViewerRow);
		}
		else
		{
			Storage->AddColumn<FCollapsedRowToolTipsTag>(ViewerRow);
		}

		// Persist the state for this picker instance.
		if (!SaveSettingsName.IsNone())
		{
			UTedsPickerConfig::Get()->SetExpandToolTips(SaveSettingsName, bNewExpandToolTips);
		}
	}

	bool STedsAssetPickerContext::AreToolTipsExpanded() const
	{
		// Mirrors SRowToolTip: an unavailable row reads as expanded.
		const RowHandle ViewerRow = TableViewer->GetWidgetRowHandle();
		return !Storage->IsRowAvailable(ViewerRow) || !Storage->HasColumns<FCollapsedRowToolTipsTag>(ViewerRow);
	}

	TSharedRef<QueryStack::FRowFilterNode> STedsAssetPickerContext::MakeSearchFilterNode(const TSharedRef<QueryStack::IRowNode>& InRowSource)
	{
		using namespace UE::Editor::DataStorage::Queries;

		TSharedRef<QueryStack::FRowFilterNode> Node = MakeShared<QueryStack::FRowFilterNode>(Storage, InRowSource,
			[PickerContext = SharedThis(this).ToWeakPtr()](TConstQueryContext<CurrentRowInfo> /*Context*/, const FVirtualPathColumn_Experimental& VirtualPathColumn)
			{
				if (const TSharedPtr<STedsAssetPickerContext> PickerContextPtr = PickerContext.Pin())
				{
					return PickerContextPtr->MatchesSearchText(VirtualPathColumn);
				}
				return true;
			});
		Node->SetMaxFrameDuration(Private::PickerFilterFrameDuration);
		Node->SetPublishInterval(Private::PickerFilterPublishInterval);
		return Node;
	}

	bool STedsAssetPickerContext::MatchesSearchText(const FVirtualPathColumn_Experimental& VirtualPathColumn) const
	{
		if (SearchTokens.IsEmpty())
		{
			return true;
		}

		const FNameBuilder VirtualPath(VirtualPathColumn.VirtualPath);
		for (const FString& SearchToken : SearchTokens)
		{
			if (!VirtualPath.ToView().Contains(SearchToken, ESearchCase::IgnoreCase))
			{
				return false;
			}
		}
		return true;
	}

	void STedsAssetPickerContext::OnSearchTextChanged(const FText& InSearchText)
	{
		InSearchText.ToString().ParseIntoArrayWS(SearchTokens);
		if (SearchFilterNode)
		{
			SearchFilterNode->ForceRefresh();
		}
	}

	TOptional<float> STedsAssetPickerContext::GetFilterProgress() const
	{
		// The search filters the asset filter's rows, so it only reports once the asset filter is done.
		if (AssetFilterNode)
		{
			if (const TOptional<float> AssetFilterProgress = AssetFilterNode->GetFilterProgress(); AssetFilterProgress.IsSet())
			{
				return AssetFilterProgress;
			}
		}
		return SearchFilterNode ? SearchFilterNode->GetFilterProgress() : TOptional<float>();
	}

	EVisibility STedsAssetPickerContext::GetFilterProgressVisibility() const
	{
		return bHasProgressBarDelayElapsed ? EVisibility::SelfHitTestInvisible : EVisibility::Collapsed;
	}

	FText STedsAssetPickerContext::GetItemCountText() const
	{
		const int32 NumItems = ViewerRowsNode ? ViewerRowsNode->GetRows().Num() : 0;

		int32 NumSelected = 0;
		if (TableViewer)
		{
			TableViewer->ForEachSelectedRow([&NumSelected](RowHandle) { ++NumSelected; });
		}

		if (NumSelected == 0)
		{
			return NumItems == 1
				? LOCTEXT("ItemCountSingular", "1 item")
				: FText::Format(LOCTEXT("ItemCountPlural", "{0} items"), FText::AsNumber(NumItems));
		}
		return NumItems == 1
			? FText::Format(LOCTEXT("ItemCountSingularPlusSelection", "1 item ({0} selected)"), FText::AsNumber(NumSelected))
			: FText::Format(LOCTEXT("ItemCountPluralPlusSelection", "{0} items ({1} selected)"), FText::AsNumber(NumItems), FText::AsNumber(NumSelected));
	}

	void STedsAssetPickerContext::OnAssetPickerSelectionChanged(RowHandle Row, ESelectInfo::Type SelectInfo)
	{
		OnSelectionChanged.ExecuteIfBound(Row, SelectInfo);
	}
} // namespace UE::Editor::AssetData

#undef LOCTEXT_NAMESPACE
