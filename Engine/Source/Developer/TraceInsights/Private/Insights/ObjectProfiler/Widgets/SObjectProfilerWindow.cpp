// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SObjectProfilerWindow.h"

#include "Features/IModularFeature.h"
#include "Features/IModularFeatures.h"
#include "Framework/Application/SlateApplication.h"
#include "Modules/ModuleManager.h"
#include "SlateOptMacros.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/SOverlay.h"

// TraceInsightsCore
#include "InsightsCore/Widgets/SSegmentedBarGraph.h"

// TraceInsights
#include "Insights/InsightsManager.h"
#include "Insights/InsightsStyle.h"
#include "Insights/IUnrealInsightsModule.h"
#include "Insights/ObjectProfiler/IObjectProfilerExtender.h"
#include "Insights/ObjectProfiler/ObjectProfilerManager.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByClassCategory.h"
#include "Insights/ObjectProfiler/Widgets/SObjectDetailsView.h"
#include "Insights/ObjectProfiler/Widgets/SObjectProfilerToolbar.h"
#include "Insights/Metrics/Widgets/SMetricsCollectionView.h"
#include "Insights/ObjectProfiler/Widgets/SObjectTableTreeView.h"

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler"

namespace UE::Insights::ObjectProfiler
{

const FName FObjectProfilerTabs::ObjectTableTreeViewId("ObjectTableTreeView");
const FName FObjectProfilerTabs::ObjectDetailsViewId("ObjectDetailsView");
const FName FObjectProfilerTabs::SnapshotMetricsViewId("SnapshotMetricsView");
const FName ObjectProfilerTabId("ObjectProfiler");
const FName ObjectProfilerExtenderFeatureName("ObjectProfilerExtender");

////////////////////////////////////////////////////////////////////////////////////////////////////

SObjectProfilerWindow::SObjectProfilerWindow()
	: SMajorTabWindow(ObjectProfilerTabId)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

SObjectProfilerWindow::~SObjectProfilerWindow()
{
	CloseAllOpenTabs();

	check(ObjectTableTreeView == nullptr);
	check(ObjectDetailsView == nullptr);
	check(SnapshotMetricsView == nullptr);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* SObjectProfilerWindow::GetAnalyticsEventName() const
{
	return TEXT("Insights.Usage.ObjectProfiler");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::Reset()
{
	SetSegments(TArray<TSharedPtr<IBarGraphSegment>>());

	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->Reset();
	}

	if (ObjectDetailsView)
	{
		ObjectDetailsView->Reset();
	}

	if (SnapshotMetricsView)
	{
		SnapshotMetricsView->Reset();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::SetAssetInfoProvider(TSharedPtr<IAssetInfoProvider> InAssetInfoProvider)
{
	AssetInfoProvider = InAssetInfoProvider;

	if (AssetInfoProvider)
	{
		if (ObjectTableTreeView)
		{
			ObjectTableTreeView->SetAssetInfoProvider(AssetInfoProvider);
		}

		if (ObjectDetailsView)
		{
			ObjectDetailsView->SetAssetInfoProvider(AssetInfoProvider);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SDockTab> SObjectProfilerWindow::SpawnTab_ObjectTableTreeView(const FSpawnTabArgs& Args)
{
	FObjectProfilerManager::Get()->SetObjectTableTreeViewVisible(true);

	check(ObjectTableTreeView == nullptr);
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.ShouldAutosize(false)
		.TabRole(ETabRole::PanelTab)
		[
			SAssignNew(ObjectTableTreeView, SObjectTableTreeView)
		];
	check(ObjectTableTreeView != nullptr);

	ObjectTableTreeView->SetLogListingName(FObjectProfilerManager::Get()->GetLogListingName());

	if (AssetInfoProvider)
	{
		ObjectTableTreeView->SetAssetInfoProvider(AssetInfoProvider);
	}

	if (ObjectDetailsView)
	{
		ObjectTableTreeView->SetObjectDetailsView(ObjectDetailsView);
	}

	if (SnapshotMetricsView)
	{
		ObjectTableTreeView->SetSnapshotMetricsView(SnapshotMetricsView);
	}

	//SharedState->BindCommands();

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateRaw(this, &SObjectProfilerWindow::OnTabClosed_ObjectTableTreeView));
	AddOpenTab(DockTab);

	return DockTab;
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::OnTabClosed_ObjectTableTreeView(TSharedRef<SDockTab> TabBeingClosed)
{
	FObjectProfilerManager::Get()->SetObjectTableTreeViewVisible(false);

	if (ObjectTableTreeView)
	{
		// Cancel and wait for the in-flight async operation while we still hold a reference,
		// so the tree view is always destroyed on the game thread.
		ObjectTableTreeView->OnClose();
		ObjectTableTreeView = nullptr;
	}

	if (SnapshotMetricsView)
	{
		SnapshotMetricsView->Reset();
	}

	RemoveOpenTab(TabBeingClosed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SDockTab> SObjectProfilerWindow::SpawnTab_ObjectDetailsView(const FSpawnTabArgs& Args)
{
	FObjectProfilerManager::Get()->SetObjectDetailsViewVisible(true);

	check(ObjectDetailsView == nullptr);
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.ShouldAutosize(false)
		.TabRole(ETabRole::PanelTab)
		[
			SAssignNew(ObjectDetailsView, SObjectDetailsView)
		];
	check(ObjectDetailsView != nullptr);

	if (AssetInfoProvider)
	{
		ObjectDetailsView->SetAssetInfoProvider(AssetInfoProvider);
	}

	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->SetObjectDetailsView(ObjectDetailsView);
	}

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateRaw(this, &SObjectProfilerWindow::OnTabClosed_ObjectDetailsView));
	AddOpenTab(DockTab);

	return DockTab;
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::OnTabClosed_ObjectDetailsView(TSharedRef<SDockTab> TabBeingClosed)
{
	FObjectProfilerManager::Get()->SetObjectDetailsViewVisible(false);

	if (ObjectDetailsView)
	{
		ObjectDetailsView = nullptr;
	}
	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->SetObjectDetailsView(nullptr);
	}

	RemoveOpenTab(TabBeingClosed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SDockTab> SObjectProfilerWindow::SpawnTab_SnapshotMetricsView(const FSpawnTabArgs& Args)
{
	FObjectProfilerManager::Get()->SetSnapshotMetricsViewVisible(true);

	check(SnapshotMetricsView == nullptr);
	const TSharedRef<SDockTab> DockTab = SNew(SDockTab)
		.ShouldAutosize(false)
		.TabRole(ETabRole::PanelTab)
		[
			SAssignNew(SnapshotMetricsView, Metrics::SMetricsCollectionView)
			.NoSelectionText(LOCTEXT("SnapshotMetricsNoSnapshot", "No snapshot selected."))
		];
	check(SnapshotMetricsView != nullptr);

	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->SetSnapshotMetricsView(SnapshotMetricsView);
	}

	DockTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateRaw(this, &SObjectProfilerWindow::OnTabClosed_SnapshotMetricsView));
	AddOpenTab(DockTab);

	return DockTab;
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::OnTabClosed_SnapshotMetricsView(TSharedRef<SDockTab> TabBeingClosed)
{
	FObjectProfilerManager::Get()->SetSnapshotMetricsViewVisible(false);

	SnapshotMetricsView = nullptr;
	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->SetSnapshotMetricsView(nullptr);
	}

	RemoveOpenTab(TabBeingClosed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& ConstructUnderMajorTab, const TSharedPtr<SWindow>& ConstructUnderWindow)
{
	TSharedPtr<FObjectProfilerManager> ObjectProfilerManager = FObjectProfilerManager::Get();
	ensure(ObjectProfilerManager.IsValid());

	SetCommandList(ObjectProfilerManager->GetCommandList());

	SMajorTabWindow::FArguments Args;
	SMajorTabWindow::Construct(Args, ConstructUnderMajorTab, ConstructUnderWindow);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<FWorkspaceItem> SObjectProfilerWindow::CreateWorkspaceMenuGroup()
{
	return GetTabManager()->AddLocalWorkspaceMenuCategory(LOCTEXT("ObjectProfilerMenuGroupName", "Object Insights"));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::RegisterTabSpawners()
{
	auto TabManagerPtr = GetTabManager();
	check(TabManagerPtr.IsValid());
	FTabManager& TabManagerRef = *TabManagerPtr.Get();

	check(GetWorkspaceMenuGroup().IsValid());
	const TSharedRef<FWorkspaceItem> Group = GetWorkspaceMenuGroup().ToSharedRef();

	IUnrealInsightsModule& InsightsModule = FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights");
	const FInsightsMajorTabConfig& Config = InsightsModule.FindMajorTabConfig(ObjectProfilerTabId);

	if (Config.ShouldRegisterMinorTab(FObjectProfilerTabs::ObjectTableTreeViewId))
	{
		TabManagerRef.RegisterTabSpawner(FObjectProfilerTabs::ObjectTableTreeViewId,
			FOnSpawnTab::CreateRaw(this, &SObjectProfilerWindow::SpawnTab_ObjectTableTreeView))
				.SetDisplayName(LOCTEXT("ObjectTableTreeViewTabTitle", "Objects"))
				.SetIcon(FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.ObjectTableTreeView"))
				.SetTooltipText(LOCTEXT("ObjectTableTreeViewTabToolTip", "Opens the Objects table/tree view."))
				.SetGroup(Group);
	}

	if (Config.ShouldRegisterMinorTab(FObjectProfilerTabs::ObjectDetailsViewId))
	{
		TabManagerRef.RegisterTabSpawner(FObjectProfilerTabs::ObjectDetailsViewId,
			FOnSpawnTab::CreateRaw(this, &SObjectProfilerWindow::SpawnTab_ObjectDetailsView))
				.SetDisplayName(LOCTEXT("ObjectDetailsViewTabTitle", "Object Details"))
				.SetIcon(FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.ObjectDetailsView"))
				.SetTooltipText(LOCTEXT("ObjectDetailsViewTabToolTip", "Opens the Object Details panel."))
				.SetGroup(Group);
	}

	if (Config.ShouldRegisterMinorTab(FObjectProfilerTabs::SnapshotMetricsViewId))
	{
		TabManagerRef.RegisterTabSpawner(FObjectProfilerTabs::SnapshotMetricsViewId,
			FOnSpawnTab::CreateRaw(this, &SObjectProfilerWindow::SpawnTab_SnapshotMetricsView))
				.SetDisplayName(LOCTEXT("SnapshotMetricsViewTabTitle", "Snapshot Metrics"))
				.SetIcon(FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.ObjectDetailsView"))
				.SetTooltipText(LOCTEXT("SnapshotMetricsViewTabToolTip", "Opens the Snapshot Metrics panel: process memory and device information captured with the snapshot."))
				.SetGroup(Group);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<FTabManager::FLayout> SObjectProfilerWindow::CreateDefaultTabLayout() const
{
	return FTabManager::NewLayout("InsightsObjectProfilerLayout_v1.2")
		->AddArea
		(
			FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Horizontal)
			->Split
			(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.65f)
				->SetHideTabWell(true)
				->AddTab(FObjectProfilerTabs::ObjectTableTreeViewId, ETabState::OpenedTab)
			)
			->Split
			(
				FTabManager::NewSplitter()
				->SetSizeCoefficient(0.35f)
				->SetOrientation(Orient_Vertical)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.5f)
					->SetHideTabWell(true)
					->AddTab(FObjectProfilerTabs::ObjectDetailsViewId, ETabState::OpenedTab)
				)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.5f)
					->SetHideTabWell(true)
					->AddTab(FObjectProfilerTabs::SnapshotMetricsViewId, ETabState::OpenedTab)
				)
			)
		);
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<SWidget> SObjectProfilerWindow::CreateToolbar(TSharedPtr<FExtender> Extender)
{
	IUnrealInsightsModule& InsightsModule = FModuleManager::LoadModuleChecked<IUnrealInsightsModule>("TraceInsights");
	const FInsightsMajorTabConfig& Config = InsightsModule.FindMajorTabConfig(ObjectProfilerTabId);

	return SNew(SBorder)
		.BorderImage(FAppStyle::Get().GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.014f, 0.014f, 0.014f, 1.0f))
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.Padding(FMargin(4.0f, 4.0f, 4.0f, 0.0f))
			.AutoHeight()
			[
				SNew(SObjectProfilerToolbar, Config)
			]

			+ SVerticalBox::Slot()
			.Padding(FMargin(4.0f, 4.0f, 4.0f, 0.0f))
			[
				SNew(STextBlock)
				.Text(LOCTEXT("SegmentedBarGraphTitle", "Estimated Memory Breakdown"))
			]

			+ SVerticalBox::Slot()
			.Padding(FMargin(4.0f, 2.0f, 4.0f, 4.0f))
			[
				SNew(SBox)
				.HeightOverride(22.0f)
				[
					SNew(SOverlay)

					+ SOverlay::Slot()
					[
						SAssignNew(SegmentedBarGraph, SSegmentedBarGraph)
						.Visibility(this, &SObjectProfilerWindow::GetSegmentedBarGraphVisibility)
						.SegmentsSource(&Segments)
						.OnSegmentClicked(this, &SObjectProfilerWindow::HandleSegmentClicked)
					]

					+ SOverlay::Slot()
					.VAlign(VAlign_Center)
					[
						SNew(SHorizontalBox)
						.Visibility(this, &SObjectProfilerWindow::GetSegmentedBarGraphHintVisibility)

						+ SHorizontalBox::Slot()
						.FillWidth(1.0f)
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.ColorAndOpacity(FSlateColor::UseSubduedForeground())
							.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							.Text(this, &SObjectProfilerWindow::GetSegmentedBarGraphHintText)
						]

						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(FMargin(8.0f, 0.0f, 0.0f, 0.0f))
						[
							SNew(SHyperlink)
							.Visibility(this, &SObjectProfilerWindow::GetClearCategoryFilterVisibility)
							.Text(LOCTEXT("ClearCategoryFilter", "Clear filter"))
							.ToolTipText(LOCTEXT("ClearCategoryFilterToolTip", "Removes the class category filter set from the Estimated Memory Breakdown bar."))
							.OnNavigate(this, &SObjectProfilerWindow::ClearCategoryFilter)
						]
					]
				]
			]
		];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::SetSegments(TArray<TSharedPtr<IBarGraphSegment>> InSegments)
{
	check(IsInGameThread());

	Segments = MoveTemp(InSegments);
	if (SegmentedBarGraph)
	{
		SegmentedBarGraph->RequestGraphRefresh();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EVisibility SObjectProfilerWindow::GetSegmentedBarGraphVisibility() const
{
	// Hidden while the table has no rows too: the grouping does not run then, so the segments would belong to the previous table.
	return (bIsSegmentedBarGraphVisible && ObjectTableTreeView && ObjectTableTreeView->CanFilterByCategory() && ObjectTableTreeView->HasRowsToShow()) ? EVisibility::Visible : EVisibility::Collapsed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EVisibility SObjectProfilerWindow::GetSegmentedBarGraphHintVisibility() const
{
	// Only when the layout is the reason the bar is hidden.
	return (bIsSegmentedBarGraphVisible && ObjectTableTreeView && !ObjectTableTreeView->CanFilterByCategory()) ? EVisibility::Visible : EVisibility::Collapsed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectProfilerWindow::GetSegmentedBarGraphHintText() const
{
	const TArray<FString> CategoryFilter = ObjectTableTreeView ? ObjectTableTreeView->GetCategoryFilter() : TArray<FString>();
	if (CategoryFilter.IsEmpty())
	{
		return LOCTEXT("SegmentedBarGraphInactiveHint", "Shown when the table is grouped by Class Category first, as in the Assets view.");
	}

	// The filter still applies to the table in this layout, so say so and name it.
	constexpr int32 MaxNamedCategories = 3;
	FString Names = FString::Join(TArrayView<const FString>(CategoryFilter.GetData(), FMath::Min(CategoryFilter.Num(), MaxNamedCategories)), TEXT(", "));
	if (CategoryFilter.Num() > MaxNamedCategories)
	{
		Names = FString::Printf(TEXT("%s and %d more"), *Names, CategoryFilter.Num() - MaxNamedCategories);
	}
	return FText::Format(LOCTEXT("SegmentedBarGraphInactiveHintFilteredFmt", "Category filter: {0}. The bar is shown when the table is grouped by Class Category first, as in the Assets view."), FText::FromString(Names));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EVisibility SObjectProfilerWindow::GetClearCategoryFilterVisibility() const
{
	return (ObjectTableTreeView && !ObjectTableTreeView->GetCategoryFilter().IsEmpty()) ? EVisibility::Visible : EVisibility::Collapsed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::ClearCategoryFilter()
{
	if (ObjectTableTreeView)
	{
		ObjectTableTreeView->SetCategoryFilter(TArray<FString>());
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::HandleSegmentClicked(int32 SegmentIndex)
{
	// The bar is collapsed while no grouping updates it; a click can still arrive in the same frame.
	if (!ObjectTableTreeView || !ObjectTableTreeView->CanFilterByCategory() || !Segments.IsValidIndex(SegmentIndex))
	{
		return;
	}

	const TArray<FString>& Categories = StaticCastSharedPtr<FObjClassBarGraphSegment>(Segments[SegmentIndex])->GetCategories();
	const TArray<FString> CategoryFilter = ObjectTableTreeView->GetCategoryFilter();
	const bool bSelected = Categories.ContainsByPredicate([&CategoryFilter](const FString& Category)
	{
		return CategoryFilter.Contains(Category);
	});

	TArray<FString> NewCategoryFilter;
	if (FSlateApplication::Get().GetModifierKeys().IsControlDown())
	{
		NewCategoryFilter = CategoryFilter;
		if (bSelected)
		{
			NewCategoryFilter.RemoveAll([&Categories](const FString& Category)
			{
				return Categories.Contains(Category);
			});
		}
		else
		{
			NewCategoryFilter.Append(Categories);
		}
	}
	else if (!bSelected)
	{
		NewCategoryFilter = Categories;
	}

	ObjectTableTreeView->SetCategoryFilter(MoveTemp(NewCategoryFilter));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectProfilerWindow::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	TArray<IObjectProfilerExtender*> Extenders = IModularFeatures::Get().GetModularFeatureImplementations<IObjectProfilerExtender>(ObjectProfilerExtenderFeatureName);
	for (IObjectProfilerExtender* Extender : Extenders)
	{
		if (Extender)
		{
			FObjectProfilerExtenderTickParams Params(FInsightsManager::Get()->GetSession().Get());
			Params.CurrentTime = InCurrentTime;
			Params.DeltaTime = InDeltaTime;
			Extender->Tick(Params);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
