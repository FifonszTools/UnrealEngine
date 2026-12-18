// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SObjectTableTreeView.h"

#include "DesktopPlatformModule.h"
#include "Features/IModularFeatures.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformTime.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Misc/StringBuilder.h"
#include "SlateOptMacros.h"
#include "Tasks/Task.h"
#include "Styling/StarshipCoreStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

// TraceServices
#include "Common/ProviderLock.h"
#include "TraceServices/Model/ObjectContentRule.h"
#include "TraceServices/Model/ObjectProvider.h"

// TraceInsightsCore
#include "InsightsCore/Common/Stopwatch.h"
#include "InsightsCore/Common/TimeUtils.h"
#include "InsightsCore/Filter/ViewModels/FilterConfigurator.h"
#include "InsightsCore/Table/ViewModels/Table.h"
#include "InsightsCore/Widgets/SSegmentedBarGraph.h"

// TraceInsights
#include "Insights/InsightsManager.h"
#include "Insights/InsightsSettings.h"
#include "Insights/InsightsStyle.h"
#include "Insights/Metrics/Widgets/SMetricsCollectionView.h"
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"
#include "Insights/ObjectProfiler/IAssetInfoProvider.h"
#include "Insights/ObjectProfiler/IObjectProfilerExtender.h"
#include "Insights/ObjectProfiler/ObjectProfilerManager.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByClassCategory.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByObjectName.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingFlat.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingByOuter.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectNode.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectTable.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectTableViewPresets.h"
#include "Insights/ObjectProfiler/ViewModels/SnapshotMetrics.h"
#include "Insights/ObjectProfiler/Widgets/SObjectDetailsView.h"

#define INSIGHTS_SHOW_FOOTER 0

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler::SObjectTableTreeView"

static bool GMaskAssetNames = false;
static FAutoConsoleVariableRef CVarMaskAssetNames(
	TEXT("Insights.MaskAssetNames"),
	GMaskAssetNames,
	TEXT("If enabled, internal asset names and paths are masked in the Object Insights tree view (UEFN simplified mode only)."),
	ECVF_Default
);

static bool GSkipScriptPackageActorAttribution = true;
static FAutoConsoleVariableRef CVarSkipScriptPackageActorAttribution(
	TEXT("Insights.MemorySnapshot.SkipScriptPackageActorAttribution"),
	GSkipScriptPackageActorAttribution,
	TEXT("If enabled, script packages (/Script/*) are excluded from actor attribution.")
	TEXT(" Script packages contain native C++ reflection metadata (UClass, UScriptStruct, UEnum)")
	TEXT(" which is matched at the package level, losing the individual type information.")
	TEXT(" Most actors reference these packages, producing expensive and uninformative reference chain searches."),
	ECVF_Default
);

static bool GSkipTransientPackageActorAttribution = true;
static FAutoConsoleVariableRef CVarSkipTransientPackageActorAttribution(
	TEXT("Insights.MemorySnapshot.SkipTransientPackageActorAttribution"),
	GSkipTransientPackageActorAttribution,
	TEXT("If enabled, engine transient packages (/Engine/Transient) are excluded from actor attribution.")
	TEXT(" The transient package contains a large number of temporary objects in memory,")
	TEXT(" few of which will match between the profiled target and the local target,")
	TEXT(" producing massive and unreliable reference chain searches."),
	ECVF_Default
);

static bool GSkipVersePackageActorAttribution = true;
static FAutoConsoleVariableRef CVarSkipVersePackageActorAttribution(
	TEXT("Insights.MemorySnapshot.SkipVersePackageActorAttribution"),
	GSkipVersePackageActorAttribution,
	TEXT("If enabled, Verse packages (/_Verse/*) are excluded from actor attribution.")
	TEXT(" Verse packages are generally referenced from entities rather than actors,")
	TEXT(" making actor attribution ineffective and expensive for these packages."),
	ECVF_Default
);

static bool GUseTracedTotals = false;
static FAutoConsoleVariableRef CVarUseTracedTotals(
	TEXT("Insights.MemorySnapshot.UseTracedTotals"),
	GUseTracedTotals,
	TEXT("If enabled, the Total columns of a snapshot traced with totals (obj.TraceSnapshot totals) show the totals the runtime traced.")
	TEXT(" If disabled, or for a snapshot without them, they show the inclusive sizes the analyzer sums up the outer chains.")
	TEXT(" Takes effect the next time a snapshot is loaded."),
	ECVF_Default
);

static bool ShouldSkipActorAttribution(const FAssetData& Data)
{
	if (Data.PackageName.IsNone())
	{
		return false;
	}

	FNameBuilder PackageNameView(Data.PackageName);

	if (GSkipScriptPackageActorAttribution && FPackageName::IsScriptPackage(PackageNameView))
	{
		return true;
	}
	if (GSkipTransientPackageActorAttribution && FPackageName::IsInEngineTransientPackages(PackageNameView))
	{
		return true;
	}
	if (GSkipVersePackageActorAttribution && FPackageName::IsVersePackage(PackageNameView))
	{
		return true;
	}

	return false;
}

static FText GetProjectObjectsFilteredOutText()
{
	return LOCTEXT("ProjectObjectsFilteredOut", "All objects from the open project are filtered out. Check the other filters.");
}

namespace UE::Insights::ObjectProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

SObjectTableTreeView::SObjectTableTreeView()
{
	bRunInAsyncMode = true;

	MaxNodesToAutoExpand = 8;
	MaxDepthToAutoExpand = 1;
	MaxNodesToExpand = 1000000;
	MaxDepthToExpand = 100;

#if WITH_EDITOR
	bHideObjectsWithZeroReferencingActors = true;
	bCanShowReferencingActors = true;
#else
	bShowAdvancedUI = true;
	bIsViewPresetsDropDownVisible = true;
	bIsAdvancedFilterConfiguratorVisible = true;
	bIsHierarchyBreadcrumbTrailVisible = true;
#endif

	bIsSimplifiedMode = FInsightsManager::Get()->IsInSimplifiedMode();
	if (bIsSimplifiedMode)
	{
		bShowAdvancedUI = false;
		bIsViewPresetsDropDownVisible = false;
		bIsAdvancedFilterConfiguratorVisible = false;
		bIsHierarchyBreadcrumbTrailVisible = false;
		bHideObjectsExternalToProject = true;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

SObjectTableTreeView::~SObjectTableTreeView()
{
	TArray<IObjectProfilerExtender*> Extenders = IModularFeatures::Get().GetModularFeatureImplementations<IObjectProfilerExtender>(ObjectProfilerExtenderFeatureName);
	for (IObjectProfilerExtender* Extender : Extenders)
	{
		if (Extender)
		{
			Extender->OnEndSession(*this);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::Construct(const FArguments& InArgs)
{
	// The runner is owned here, so its callback can't outlive this view.
	WhatIfRunner = MakeShared<FObjectWhatIfRunner>([this]()
		{
			if (TSharedPtr<SObjectDetailsView> DetailsView = WeakObjectDetailsView.Pin())
			{
				DetailsView->OnWhatIfChanged();
			}
		});

	TSharedRef<FObjectTable> TablePtr = MakeShared<FObjectTable>(bIsSimplifiedMode, bCanShowReferencingActors);
	TablePtr->Reset();
	TablePtr->SetDisplayName(LOCTEXT("ObjectsTableName", "Objects"));

	ConstructWidget(TablePtr);

	// Apply the default preset.
	check(GetAvailableViewPresets() != nullptr);
	check(GetAvailableViewPresets()->Num() > 0);
	ApplyViewPreset(*(*GetAvailableViewPresets())[0]);

	UpdateSelectionStatsText();

	TArray<IObjectProfilerExtender*> Extenders = IModularFeatures::Get().GetModularFeatureImplementations<IObjectProfilerExtender>(ObjectProfilerExtenderFeatureName);
	for (IObjectProfilerExtender* Extender : Extenders)
	{
		if (Extender)
		{
			Extender->OnBeginSession(*this);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
void SObjectTableTreeView::ConstructHeaderArea(TSharedRef<SVerticalBox> InHostBox)
{
	//////////////////////////////////////////////////
	// Snapshot & View Preset

	TSharedRef<SHorizontalBox> TopLine = SNew(SHorizontalBox);
	ConstructSnapshotSelector(TopLine);
	TopLine->AddSlot()
		.FillWidth(1.0f)
		.Padding(0.0f, 0.0f, 6.0f, 0.0f)
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
		];
	ConstructViewPreset(TopLine, 140.0f);

	InHostBox->AddSlot()
		.AutoHeight()
		.Padding(4.0f, 6.0f, 4.0f, 0.0f)
		[
			SNew(SBox)
			.Visibility_Lambda([this]() { return bIsViewPresetsDropDownVisible ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				TopLine
			]
		];

	//////////////////////////////////////////////////
	// Filters

	InHostBox->AddSlot()
		.AutoHeight()
		.Padding(4.0f, 6.0f, 4.0f, 2.0f)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, 2.0f, 0.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SComboButton)
				.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
				.OnGetMenuContent(this, &SObjectTableTreeView::MakeFiltersMenu)
				.ToolTipText(LOCTEXT("FiltersMenuToolTip", "Filters"))
				.ContentPadding(FMargin(0.0f, 1.0f))
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FInsightsStyle::GetBrush("Icons.Filter.ToolBar"))
				]
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				ConstructSearchBox()
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.Visibility_Lambda([this]() { return bIsAdvancedFilterConfiguratorVisible ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					ConstructFilterConfiguratorButton()
				]
			]

#if 0
			// Visibility toggle for the Object Details panel
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			.VAlign(VAlign_Center)
			[
				SNew(SButton)
				.ContentPadding(FMargin(0.0f, 0.0f, 0.0f, 0.0f))
				.OnClicked_Lambda([this]() -> FReply
					{
						ToggleObjectDetailsViewVisibility();
						return FReply::Handled();
					})
				[
					SNew(SImage)
					.Image_Lambda([this]() -> const FSlateBrush*
						{
							if (IsObjectDetailsViewVisible())
							{
								return FInsightsStyle::Get().GetBrush("Icons.FindPrevious.ToolBar");
							}
							else
							{
								return FInsightsStyle::Get().GetBrush("Icons.FindNext.ToolBar");
							}
						})
				]
			]
#endif
		];

	//////////////////////////////////////////////////
	// Grouping

	InHostBox->AddSlot()
		.AutoHeight()
		.Padding(4.0f, 2.0f, 4.0f, 4.0f)
		[
			SNew(SBox)
			.Visibility_Lambda([this]() { return bIsHierarchyBreadcrumbTrailVisible ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				ConstructHierarchyBreadcrumbTrail()
			]
		];
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedPtr<SWidget> SObjectTableTreeView::ConstructFooter()
{
	// Built once, before the first resync, so visibility follows the state of the current tree.
	if (bIsSimplifiedMode)
	{
		// Says when Hide External's project rows are all filtered out: a banner would cover the used-content group's rows.
		return SNew(SBox)
			.Padding(FMargin(4.0f, 0.0f, 4.0f, 2.0f))
			.Visibility_Lambda([this]()
				{
					return IsFooterVisible() ? EVisibility::Visible : EVisibility::Collapsed;
				})
			[
				SNew(STextBlock)
				.Text(GetProjectObjectsFilteredOutText())
				.AutoWrapText(true)
			];
	}

#if INSIGHTS_SHOW_FOOTER
	return SNew(SHorizontalBox)

	+ SHorizontalBox::Slot()
	.FillWidth(1.0f)

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(this, &SObjectTableTreeView::GetNumSelectedObjectsText)
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(4.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(this, &SObjectTableTreeView::GetSelectedObjectsText)
		.ColorAndOpacity(FSlateColor(EStyleColor::White25))
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(FText::FromString(TEXT(" (StructSize: ")))
		.ColorAndOpacity(FSlateColor(EStyleColor::White25))
		.Visibility_Lambda([this]() { return !NumSelectedObjectsText.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(this, &SObjectTableTreeView::GetSelectionStructSizeText)
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(FText::FromString(TEXT(", SystemMemSize: ")))
		.ColorAndOpacity(FSlateColor(EStyleColor::White25))
		.Visibility_Lambda([this]() { return !NumSelectedObjectsText.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(this, &SObjectTableTreeView::GetSelectionSystemMemSizeText)
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(FText::FromString(TEXT(", VideoMemSize: ")))
		.ColorAndOpacity(FSlateColor(EStyleColor::White25))
		.Visibility_Lambda([this]() { return !NumSelectedObjectsText.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(this, &SObjectTableTreeView::GetSelectionVideoMemSizeText)
	]

	+ SHorizontalBox::Slot()
	.AutoWidth()
	.Padding(0.0f, 2.0f, 0.0f, 2.0f)
	[
		SNew(STextBlock)
		.Text(FText::FromString(TEXT(")")))
		.ColorAndOpacity(FSlateColor(EStyleColor::White25))
		.Visibility_Lambda([this]() { return !NumSelectedObjectsText.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
	]

	+ SHorizontalBox::Slot()
	.FillWidth(1.0f);
#else // INSIGHTS_SHOW_FOOTER
	return nullptr;
#endif // INSIGHTS_SHOW_FOOTER
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////
// Tree View
////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateSelectionStatsText()
{
	TArray<FTableTreeNodePtr> SelectedNodes;
	const int32 NumSelectedNodes = TreeView->GetSelectedItems(SelectedNodes);

#if INSIGHTS_SHOW_FOOTER
	if (NumSelectedNodes > 0)
	{
		int64 TotalCount = 0;
		int64 TotalStructSize = 0;
		int64 TotalSystemMemSize = 0;
		int64 TotalVideoMemSize = 0;
		for (const FTableTreeNodePtr& SelectedNode : SelectedNodes)
		{
			if (SelectedNode->Is<FObjectNode>())
			{
				const FObjectNode& ObjectNode = SelectedNode->As<FObjectNode>();
				++TotalCount;
				TotalStructSize += ObjectNode.GetStructureSize();
				TotalSystemMemSize += ObjectNode.GetSystemMemorySize();
				TotalVideoMemSize += ObjectNode.GetVideoMemorySize();
			}
		}

		FNumberFormattingOptions FormattingOptionsMem;
		FormattingOptionsMem.MaximumFractionalDigits = 2;

		NumSelectedObjectsText = FText::AsNumber(TotalCount);
		SelectedObjectsText = FText::Format(LOCTEXT("SelectionStatsFmt", "selected {0}|plural(one=object,other=objects)"), FText::AsNumber(TotalCount));
		SelectionStructSizeText = TotalStructSize == 0 ? FText::FromString(TEXT("0")) : FText::AsMemory(TotalStructSize, &FormattingOptionsMem);
		SelectionSystemMemSizeText = TotalSystemMemSize == 0 ? FText::FromString(TEXT("0")) : FText::AsMemory(TotalSystemMemSize, &FormattingOptionsMem);
		SelectionVideoMemSizeText = TotalVideoMemSize == 0 ? FText::FromString(TEXT("0")) : FText::AsMemory(TotalVideoMemSize, &FormattingOptionsMem);
	}
	else
	{
		NumSelectedObjectsText = FText::GetEmpty();
		SelectedObjectsText = LOCTEXT("NoSelectionStats", "No object selected");
		SelectionStructSizeText = FText::GetEmpty();
		SelectionSystemMemSizeText = FText::GetEmpty();
		SelectionVideoMemSizeText = FText::GetEmpty();
	}
#endif // INSIGHTS_SHOW_FOOTER

	if (TSharedPtr<SObjectDetailsView> ObjectDetailsView = WeakObjectDetailsView.Pin())
	{
		ObjectDetailsView->SetTableTreeView(SharedThis(this));
		ObjectDetailsView->SetSelectedNodes(SelectedNodes);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::TreeView_OnSelectionChanged(FTableTreeNodePtr SelectedItem, ESelectInfo::Type SelectInfo)
{
	UpdateSelectionStatsText();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::OnPreAsyncUpdate()
{
	// Every regrouping makes a new group node, which starts the way the current one was left: the node's flag follows the
	// expansion arrow, Expand/Collapse Subtree and the search, so it is read here rather than tracked through callbacks.
	// This runs on the game thread with no update in progress, so the tree is safe to read.
	const FBaseTreeNodePtr UsedContentGroup = Root.IsValid() ? FObjectGroupingFlat::FindUsedContentGroup(*Root) : FBaseTreeNodePtr();
	TArray<FString> ExpandedSubGroups;
	if (bResetUsedContentGroupState)
	{
		bResetUsedContentGroupState = false;
		bIsUsedContentGroupExpanded.store(false, std::memory_order_relaxed);
		bIsEveryOwnedRowFilteredOut.store(false, std::memory_order_relaxed);

		// An update cancelled before it regroups leaves the previous snapshot's tree in Root, and the next update reads the group from there.
		if (UsedContentGroup.IsValid())
		{
			UsedContentGroup->SetExpansion(false);
			for (const FBaseTreeNodePtr& Child : UsedContentGroup->GetChildren())
			{
				Child->SetExpansion(false);
			}
		}
	}
	else if (UsedContentGroup.IsValid())
	{
		bIsUsedContentGroupExpanded.store(UsedContentGroup->IsExpanded(), std::memory_order_relaxed);
		for (const FBaseTreeNodePtr& Child : UsedContentGroup->GetChildren())
		{
			if (Child->Is<FUsedContentSubGroupNode>() && Child->IsExpanded())
			{
				ExpandedSubGroups.Add(Child->GetDisplayName().ToString());
			}
		}
	}
	else
	{
		// A liveness filter removes the group for a while; its sub-groups reopen as they were when it comes back.
		ExpandedSubGroups = MoveTemp(UsedContentGroupText.ExpandedSubGroups);
	}
	// Copied here too, with no update running: the provider can be replaced on the game thread while one runs.
	UsedContentGroupText = FUsedContentGroupText::Get(WeakAssetInfoProvider.Pin().Get());
	UsedContentGroupText.ExpandedSubGroups = MoveTemp(ExpandedSubGroups);
	if (TSharedPtr<FObjectTable> ObjectTable = StaticCastSharedPtr<FObjectTable>(GetTable()))
	{
		TArray<FText> LivenessNames;
		for (uint8 Liveness = 0; Liveness < uint8(TraceServices::EObjectLiveness::Count); ++Liveness)
		{
			LivenessNames.Add(GetLivenessDisplayName(TraceServices::EObjectLiveness(Liveness)));
		}
		ObjectTable->SetLivenessDisplayNames(MoveTemp(LivenessNames));
	}

	if (TSharedPtr<SObjectDetailsView> DetailsView = WeakObjectDetailsView.Pin())
	{
		DetailsView->OnTableUpdateStarted();
	}

	SSessionTableTreeView::OnPreAsyncUpdate();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::TreeView_OnMouseButtonDoubleClick(FTableTreeNodePtr NodePtr)
{
	if (NodePtr->IsGroup())
	{
		const bool bIsGroupExpanded = TreeView->IsItemExpanded(NodePtr);
		TreeView->SetItemExpansion(NodePtr, !bIsGroupExpanded);
	}
	else if (NodePtr->Is<FObjectNode>())
	{
		FObjectNode& ObjectNode = NodePtr->As<FObjectNode>();
		//...
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Snapshot
////////////////////////////////////////////////////////////////////////////////////////////////////

void FObjectSnapshotInfo::UpdateText(bool bUseTracedTotals)
{
	const FText TimestampText = FText::FromString(*UE::Insights::FormatTimeAuto(StartTime));
	const FText ObjectCountText = FText::AsNumber(ObjectCount);

	const bool bShowsTracedTotals = bUseTracedTotals && bHasTracedTotals;
	Name = FText::Format(LOCTEXT("SnapshotNameFmt", "{0} ({1} objects) -- {2}"),
		TimestampText,
		ObjectCountText,
		bShowsTracedTotals ? LOCTEXT("SnapshotHasTracedTotals", "with traced totals") : LOCTEXT("SnapshotHasInclusiveTotals", "with inclusive totals"));

	FText TotalMemoryText = LOCTEXT("SnapshotHasInclusiveTotals2", "inclusive sizes, summed from the objects' exclusive sizes up the outer chains");
	if (bShowsTracedTotals)
	{
		TotalMemoryText = LOCTEXT("SnapshotShowsTracedTotals", "traced by the runtime; Insights.MemorySnapshot.UseTracedTotals 0 shows the inclusive sizes once this snapshot is loaded again (select another snapshot, then this one, or reopen the trace)");
	}
	else if (bHasTracedTotals)
	{
		TotalMemoryText = LOCTEXT("SnapshotHidesTracedTotals", "inclusive sizes, summed from the objects' exclusive sizes up the outer chains; Insights.MemorySnapshot.UseTracedTotals 1 shows the totals this snapshot traced once it is loaded again (select another snapshot, then this one, or reopen the trace)");
	}

	ToolTip = FText::Format(LOCTEXT("SnapshotToolTipFmt", "Snapshot Id: {0}\nTimestamp: {1}\nObjects: {2}\nTotal Memory: {3}"),
		Id,
		TimestampText,
		ObjectCountText,
		TotalMemoryText);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateAvailableSnapshots()
{
	const FObjectSnapshotInfo* PreviousSelectedSnapshot = SelectedSnapshot.Get();
	uint32 AvailableSnapshotCount = 0;

	if (Session.IsValid())
	{
		const TraceServices::IObjectProvider* ObjectProvider = TraceServices::ReadObjectProvider(*Session.Get());
		if (ObjectProvider)
		{
			TraceServices::FProviderReadScopeLock ProviderReadScope(*ObjectProvider);

			AvailableSnapshotCount = ObjectProvider->GetNumSnapshots();

			if (AvailableSnapshotCount != uint32(AvailableSnapshots.Num()))
			{
				check(AvailableSnapshotCount > uint32(AvailableSnapshots.Num()));
				for (uint32 SnapshotId = AvailableSnapshots.Num(); SnapshotId < AvailableSnapshotCount; ++SnapshotId)
				{
					TSharedRef<FObjectSnapshotInfo> SnapshotInfo = MakeShared<FObjectSnapshotInfo>();
					SnapshotInfo->Id = SnapshotId;
					const TraceServices::IObjectSnapshot* Snapshot = ObjectProvider->GetSnapshot(SnapshotId);
					if (Snapshot)
					{
						SnapshotInfo->StartTime = Snapshot->GetStartTime();
						SnapshotInfo->EndTime = Snapshot->GetEndTime();
						SnapshotInfo->ObjectCount = Snapshot->GetObjectCount();
						SnapshotInfo->bHasTracedTotals = Snapshot->HasTracedTotalMemorySizes();
					}
					SnapshotInfo->UpdateText(bUseTracedTotals);
					AvailableSnapshots.Add(MoveTemp(SnapshotInfo));
				}
				check(AvailableSnapshotCount == uint32(AvailableSnapshots.Num()));
			}
		}
	}

	if (AvailableSnapshotCount == 0)
	{
		AvailableSnapshots.Reset();
		SelectedSnapshot.Reset();
	}
	else if (!SelectedSnapshot)
	{
		check(AvailableSnapshotCount == AvailableSnapshots.Num());
		SelectedSnapshot = AvailableSnapshots[0];
	}

	if (SelectedSnapshot.Get() != PreviousSelectedSnapshot)
	{
		RebuildTree(true);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
void SObjectTableTreeView::ConstructSnapshotSelector(TSharedPtr<SHorizontalBox> Box)
{
	Box->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("Snapshot", "Snapshot:"))
		];

	Box->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.MinDesiredWidth(100.0f)
			[
				SAssignNew(SnapshotComboBox, SComboBox<TSharedRef<FObjectSnapshotInfo>>)
				.ToolTipText(this, &SObjectTableTreeView::Snapshot_GetSelectedToolTipText)
				.OptionsSource(&AvailableSnapshots)
				.OnSelectionChanged(this, &SObjectTableTreeView::Snapshot_OnSelectionChanged)
				.OnGenerateWidget(this, &SObjectTableTreeView::Snapshot_OnGenerateWidget)
				[
					SNew(STextBlock)
					.Text(this, &SObjectTableTreeView::Snapshot_GetSelectedText)
				]
			]
		];
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::Snapshot_OnSelectionChanged(TSharedPtr<FObjectSnapshotInfo> InSnapshot, ESelectInfo::Type SelectInfo)
{
	SelectedSnapshot = InSnapshot;
	RebuildTree(false);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

BEGIN_SLATE_FUNCTION_BUILD_OPTIMIZATION
TSharedRef<SWidget> SObjectTableTreeView::Snapshot_OnGenerateWidget(TSharedRef<FObjectSnapshotInfo> InSnapshot)
{
	return SNew(STextBlock)
		.Text_Lambda([InSnapshot]() { return InSnapshot->GetName(); })
		.ToolTipText_Lambda([InSnapshot]() { return InSnapshot->GetToolTip(); })
		.Margin(2.0f);
}
END_SLATE_FUNCTION_BUILD_OPTIMIZATION

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::Snapshot_GetSelectedText() const
{
	return SelectedSnapshot ? SelectedSnapshot->GetName() : LOCTEXT("NoSnapshot", "N/A");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::Snapshot_GetSelectedToolTipText() const
{
	return SelectedSnapshot ? SelectedSnapshot->GetToolTip() : LOCTEXT("NoSnapshot_ToolTip", "No Snapshot Available");
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Details View
////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsObjectDetailsViewVisible() const
{
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ToggleObjectDetailsViewVisibility()
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Filters
////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetHideObjectsExternalToProject(bool bHide)
{
	// While a Show-only filter is on, this is also the value to restore when the last one is turned off.
	if (SavedShowOnlyFilterFlags.bIsSaved)
	{
		SavedShowOnlyFilterFlags.bHideObjectsExternalToProject = bHide;
	}

	if (bHideObjectsExternalToProject != bHide)
	{
		bHideObjectsExternalToProject = bHide;
		OnNodeFilteringChanged();
		UpdateFilterDependentMetrics();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetShowOnlyPersistentLevelObjects(bool bShowOnly)
{
	if (bShowOnlyPersistentLevelObjects != bShowOnly)
	{
		const bool bWasAnyShowOnlyOn = bShowOnlyPersistentLevelObjects || bShowOnlySceneGraphObjects;
		bShowOnlyPersistentLevelObjects = bShowOnly;
		ApplyShowOnlyFilterTransition(bShowOnly, bWasAnyShowOnlyOn);

		OnNodeFilteringChanged();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetShowOnlySceneGraphObjects(bool bShowOnly)
{
	if (bShowOnlySceneGraphObjects != bShowOnly)
	{
		const bool bWasAnyShowOnlyOn = bShowOnlyPersistentLevelObjects || bShowOnlySceneGraphObjects;
		bShowOnlySceneGraphObjects = bShowOnly;
		ApplyShowOnlyFilterTransition(bShowOnly, bWasAnyShowOnlyOn);

		OnNodeFilteringChanged();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetExternalOperationStatusProvider(TSharedPtr<IAsyncOperationStatusProvider> InStatusProvider)
{
	ExternalStatusProvider = InStatusProvider;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<IAsyncOperationStatusProvider> SObjectTableTreeView::GetRunningExternalStatusProvider() const
{
	TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = ExternalStatusProvider.Pin();
	return StatusProvider.IsValid() && StatusProvider->IsRunning() ? StatusProvider : nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsRunning() const
{
	return GetRunningExternalStatusProvider().IsValid() || SSessionTableTreeView::IsRunning();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

double SObjectTableTreeView::GetAllOperationsDuration()
{
	const TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = GetRunningExternalStatusProvider();
	return StatusProvider.IsValid() ? StatusProvider->GetAllOperationsDuration() : SSessionTableTreeView::GetAllOperationsDuration();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

double SObjectTableTreeView::GetCurrentOperationDuration()
{
	const TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = GetRunningExternalStatusProvider();
	return StatusProvider.IsValid() ? StatusProvider->GetCurrentOperationDuration() : SSessionTableTreeView::GetCurrentOperationDuration();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

uint32 SObjectTableTreeView::GetOperationCount() const
{
	const TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = GetRunningExternalStatusProvider();
	return StatusProvider.IsValid() ? StatusProvider->GetOperationCount() : SSessionTableTreeView::GetOperationCount();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::GetCurrentOperationName() const
{
	const TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = GetRunningExternalStatusProvider();
	return StatusProvider.IsValid() ? StatusProvider->GetCurrentOperationName() : SSessionTableTreeView::GetCurrentOperationName();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TOptional<float> SObjectTableTreeView::GetCurrentOperationProgress() const
{
	const TSharedPtr<IAsyncOperationStatusProvider> StatusProvider = GetRunningExternalStatusProvider();
	return StatusProvider.IsValid() ? StatusProvider->GetCurrentOperationProgress() : SSessionTableTreeView::GetCurrentOperationProgress();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ApplyShowOnlyFilterTransition(bool bFilterTurnedOn, bool bWasAnyShowOnlyOn)
{
	ObjectOwnership::FShowOnlyFilterFlags Flags;
	Flags.bHideObjectsExternalToProject = bHideObjectsExternalToProject;
	Flags.bHideObjectsWithZeroReferencingActors = bHideObjectsWithZeroReferencingActors;
	Flags.bHideSubObjects = bHideSubObjects;

	const bool bIsAnyShowOnlyOn = bShowOnlyPersistentLevelObjects || bShowOnlySceneGraphObjects;
	// Only simplified mode hides the "Hide sub-objects" menu entry; elsewhere the user's own choice stays.
	const TOptional<bool> HideSubObjectsByPreset = bIsSimplifiedMode ? TOptional<bool>(IsHideSubObjectsWantedByViewPreset()) : TOptional<bool>();
	ObjectOwnership::ApplyShowOnlyTransition(bFilterTurnedOn, bWasAnyShowOnlyOn, bIsAnyShowOnlyOn, HideSubObjectsByPreset, Flags, SavedShowOnlyFilterFlags);

	bHideObjectsExternalToProject = Flags.bHideObjectsExternalToProject;
	bHideObjectsWithZeroReferencingActors = Flags.bHideObjectsWithZeroReferencingActors;
	bHideSubObjects = Flags.bHideSubObjects;
	// The metrics' scope follows Hide External, which a Show-only filter turns off and back on.
	UpdateFilterDependentMetrics();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsAssetsViewPresetSelected() const
{
	// By object rather than by the preset's localized name. The Assets preset is the first one InitAvailableViewPresets adds.
	const TArray<TSharedRef<ITableTreeViewPreset>>* ViewPresets = GetAvailableViewPresets();
	const TSharedPtr<ITableTreeViewPreset> SelectedPreset = GetSelectedViewPreset();
	return ViewPresets && ViewPresets->Num() > 0 && SelectedPreset.Get() == &(*ViewPresets)[0].Get();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsHideSubObjectsWantedByViewPreset() const
{
	// The rule PostApplyAssetsViewPreset applies.
	return IsAssetsViewPresetSelected() && bHasTotalEstimatedMemory;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsFooterVisible() const
{
	return bUsePackageOwnership && IsHideExternalApplied() && bIsEveryOwnedRowFilteredOut.load(std::memory_order_relaxed);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TArray<FString> SObjectTableTreeView::GetCategoryFilter() const
{
	return ClassCategoryGrouping ? ClassCategoryGrouping->GetCategoryFilter() : TArray<FString>();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetCategoryFilter(TArray<FString> InCategoryFilter)
{
	check(IsInGameThread());

	if (!ClassCategoryGrouping || ClassCategoryGrouping->GetCategoryFilter() == InCategoryFilter)
	{
		return;
	}

	ClassCategoryGrouping->SetCategoryFilter(MoveTemp(InCategoryFilter));
	// The filter is applied while grouping, so the node filtering pass does not need to run again.
	OnGroupingChanged();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::CanFilterByCategory() const
{
	// Same rule as the grouping: it updates the bar only at the top of the hierarchy, first or right after the flat "All" grouping.
	const int32 Index = CurrentGroupings.IndexOfByPredicate([](const TSharedPtr<FTreeNodeGrouping>& Grouping)
	{
		return Grouping->Is<FObjectGroupingByClass>() && Grouping->As<FObjectGroupingByClass>().ShouldTryUpdateSegmentedBarGraph();
	});
	return Index == 0 || (Index == 1 && CurrentGroupings[0]->Is<FTreeNodeGroupingFlat>());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsUsedContentGroupEnabled() const
{
	return IsHideExternalApplied() && DoesHideExternalKeepUsedContent();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsHideExternalApplied() const
{
	return ObjectOwnership::IsHideExternalApplied(bHideObjectsExternalToProject, LivenessFilter);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::DoesHideExternalKeepUsedContent() const
{
	// Without the project's objects, the actors (from the open editor world) would describe another project. Without actor
	// matching, no object has referencing actors, so the group would never be built.
	return bCanShowReferencingActors && bUsePackageOwnership && NumOwnedObjects > 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::GetHideObjectsExternalToProjectToolTip() const
{
	return DoesHideExternalKeepUsedContent()
		? HideExternalKeepsUsedContentToolTipText
		: LOCTEXT("HideObjectsExternalToProject_TT", "Hides objects that are not part of the current project.");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedRef<SWidget> SObjectTableTreeView::MakeFiltersMenu()
{
	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);
	MenuBuilder.SetSearchable(false);

	MenuBuilder.BeginSection("Filters", LOCTEXT("ContextMenu_Section_Filters", "Filters"));

	if (bIsSimplifiedMode)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsExternalToProject", "Hide objects External to the Project"),
			GetHideObjectsExternalToProjectToolTip(),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						SetHideObjectsExternalToProject(!bHideObjectsExternalToProject);
					}),
				FCanExecuteAction::CreateLambda(
					[this]() -> bool
					{
						return !bShowOnlyPersistentLevelObjects && !bShowOnlySceneGraphObjects;
					}),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsExternalToProject;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	if (bCanShowReferencingActors)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithZeroReferencingActors", "Hide objects with No Referencing Actors"),
			bUsePackageOwnership
				? LOCTEXT("HideObjectsWithZeroReferencingActorsExceptProject_TT", "Hides the objects that are not referenced by any Actor. It never hides objects in the project's packages, so it only affects objects outside the project.")
				: LOCTEXT("HideObjectsWithZeroReferencingActors_TT", "Hides the objects that are not referenced by any Actor."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithZeroReferencingActors = !bHideObjectsWithZeroReferencingActors;
						// While a Show-only filter is on, this is also the value to restore when the last one is turned off.
						if (SavedShowOnlyFilterFlags.bIsSaved)
						{
							SavedShowOnlyFilterFlags.bHideObjectsWithZeroReferencingActors = bHideObjectsWithZeroReferencingActors;
						}
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithZeroReferencingActors;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	if (!bIsSimplifiedMode || !bHasTotalEstimatedMemory)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithZeroEstimatedMemory", "Hide objects with No Estimated Memory"),
			LOCTEXT("HideObjectsWithZeroEstimatedMemory_TT", "Hides the objects with no estimated memory (System + Video)."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithZeroEstimatedMemory = !bHideObjectsWithZeroEstimatedMemory;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithZeroEstimatedMemory;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithLowEstimatedMemory", "Hide objects with Low Estimated Memory"),
			LOCTEXT("HideObjectsWithLowEstimatedMemory_TT", "Hides the objects with exclusive estimated memory (system + video) < 1 MiB."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithLowEstimatedMemory = !bHideObjectsWithLowEstimatedMemory;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithLowEstimatedMemory;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithLowImpact", "Hide objects with Low Impact"),
			LOCTEXT("HideObjectsWithLowImpact_TT", "Hides the objects with impact % < 1%."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithLowImpact = !bHideObjectsWithLowImpact;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithLowImpact;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	if (!bIsSimplifiedMode || bHasTotalEstimatedMemory)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithZeroTotalEstimatedMemory", "Hide objects with No Total Estimated Memory"),
			LOCTEXT("HideObjectsWithZeroTotalEstimatedMemory_TT", "Hides the objects with no total estimated memory (System + Video)."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithZeroTotalEstimatedMemory = !bHideObjectsWithZeroTotalEstimatedMemory;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction::CreateLambda(
					[this]
					{
						return bHasTotalEstimatedMemory;
					}),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithZeroTotalEstimatedMemory;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithLowTotalEstimatedMemory", "Hide objects with Low Total Estimated Memory"),
			LOCTEXT("HideObjectsWithLowTotalEstimatedMemory_TT", "Hides the objects with total estimated memory (system + video) < 1 MiB."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithLowTotalEstimatedMemory = !bHideObjectsWithLowTotalEstimatedMemory;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction::CreateLambda(
					[this]
					{
						return bHasTotalEstimatedMemory;
					}),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithLowTotalEstimatedMemory;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideObjectsWithLowTotalImpact", "Hide objects with Low Total Impact"),
			LOCTEXT("HideObjectsWithLowTotalImpact_TT", "Hides the objects with total impact % < 1%."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideObjectsWithLowTotalImpact = !bHideObjectsWithLowTotalImpact;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction::CreateLambda(
					[this]
					{
						return bHasTotalEstimatedMemory;
					}),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideObjectsWithLowTotalImpact;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	if (!bIsSimplifiedMode)
	{
		MenuBuilder.AddMenuSeparator();

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HidePackages", "Hide packages"),
			LOCTEXT("HidePackages_TT", "Hides the UPackage objects."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHidePackages = !bHidePackages;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHidePackages;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("HideSubObjects", "Hide sub-objects"),
			LOCTEXT("HideSubObjects_TT", "Hides the sub-objects."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bHideSubObjects = !bHideSubObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bHideSubObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	MenuBuilder.AddMenuSeparator();

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ShowOnlyPersistentLevelObjects", "Show only the Persistent Level objects"),
		LOCTEXT("ShowOnlyPersistentLevelObjects_TT", "Shows only the objects that live in the Persistent Level package. Objects from other packages are excluded."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda(
				[this]
				{
					SetShowOnlyPersistentLevelObjects(!bShowOnlyPersistentLevelObjects);
				}),
			FCanExecuteAction(),
			FIsActionChecked::CreateLambda(
				[this]() -> bool
				{
					return bShowOnlyPersistentLevelObjects;
				})),
		NAME_None,
		EUserInterfaceActionType::ToggleButton);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ShowOnlySceneGraphObjects", "Show only the Scene Graph objects"),
		LOCTEXT("ShowOnlySceneGraphObjects_TT", "Shows only the Scene Graph objects (the entities and the components)."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda(
				[this]
				{
					SetShowOnlySceneGraphObjects(!bShowOnlySceneGraphObjects);
				}),
			FCanExecuteAction(),
			FIsActionChecked::CreateLambda(
				[this]() -> bool
				{
					return bShowOnlySceneGraphObjects;
				})),
		NAME_None,
		EUserInterfaceActionType::ToggleButton);

	if (!bIsSimplifiedMode && bShowAdvancedUI)
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyFieldObjects", "Show only the UField objects"),
			LOCTEXT("ShowOnlyFieldObjects_TT", "Shows only the UField objects (including UStruct objects)."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bShowOnlyFieldObjects = !bShowOnlyFieldObjects;
						bFilterByClassType = bShowOnlyFieldObjects || bShowOnlyStructObjects || bShowOnlyClassObjects || bShowOnlyFunctionObjects || bShowOnlyPackageObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowOnlyFieldObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyStructObjects", "Show only the UStruct objects"),
			LOCTEXT("ShowOnlyStructObjects_TT", "Shows only the UStruct objects (including UClass and UFunction objects)."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bShowOnlyStructObjects = !bShowOnlyStructObjects;
						bFilterByClassType = bShowOnlyFieldObjects || bShowOnlyStructObjects || bShowOnlyClassObjects || bShowOnlyFunctionObjects || bShowOnlyPackageObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowOnlyStructObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyClassObjects", "Show only the UClass objects"),
			LOCTEXT("ShowOnlyClassObjects_TT", "Shows only the UClass objects."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bShowOnlyClassObjects = !bShowOnlyClassObjects;
						bFilterByClassType = bShowOnlyFieldObjects || bShowOnlyStructObjects || bShowOnlyClassObjects || bShowOnlyFunctionObjects || bShowOnlyPackageObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowOnlyClassObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyFunctionObjects", "Show only the UFunction objects"),
			LOCTEXT("ShowOnlyFunctionObjects_TT", "Shows only the UFunction objects."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bShowOnlyFunctionObjects = !bShowOnlyFunctionObjects;
						bFilterByClassType = bShowOnlyFieldObjects || bShowOnlyStructObjects || bShowOnlyClassObjects || bShowOnlyFunctionObjects || bShowOnlyPackageObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowOnlyFunctionObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowOnlyPackageObjects", "Show only the UPackage objects"),
			LOCTEXT("ShowOnlyPackageObjects_TT", "Shows only the UPackage objects."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						bShowOnlyPackageObjects = !bShowOnlyPackageObjects;
						bFilterByClassType = bShowOnlyFieldObjects || bShowOnlyStructObjects || bShowOnlyClassObjects || bShowOnlyFunctionObjects || bShowOnlyPackageObjects;
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowOnlyPackageObjects;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	if (!bIsSimplifiedMode)
	{
		MenuBuilder.AddMenuSeparator();

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ShowAdvancedUI", "Show Advanced UI"),
			LOCTEXT("ShowAdvancedUI_TT", "Shows the advanced UI options (ex.: the advanced filter configurator and the grouping breadcrumb trail)."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda(
					[this]
					{
						if (bShowAdvancedUI)
						{
							bShowAdvancedUI = false;
							bIsViewPresetsDropDownVisible = false;
							bIsAdvancedFilterConfiguratorVisible = false;
							bIsHierarchyBreadcrumbTrailVisible = false;
						}
						else
						{
							bShowAdvancedUI = true;
							bIsViewPresetsDropDownVisible = true;
							bIsAdvancedFilterConfiguratorVisible = true;
							bIsHierarchyBreadcrumbTrailVisible = true;
						}
						OnNodeFilteringChanged();
					}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda(
					[this]() -> bool
					{
						return bShowAdvancedUI;
					})),
			NAME_None,
			EUserInterfaceActionType::ToggleButton);
	}

	MenuBuilder.EndSection();

	BuildRuntimeReferencesFilterMenu(MenuBuilder);

	return MenuBuilder.MakeWidget();
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// Grouping
////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::InternalCreateGroupings()
{
	STableTreeView::InternalCreateGroupings();

	AvailableGroupings.RemoveAll(
		[](TSharedPtr<FTreeNodeGrouping>& Grouping)
		{
			if (Grouping->Is<FTreeNodeGroupingByUniqueValue>())
			{
				const FName ColumnId = Grouping->As<FTreeNodeGroupingByUniqueValue>().GetColumnId();
				return (ColumnId == FObjectTableColumns::ObjectIdColumnId);
			}
			return false;
		});

	// The view presets expect a Flat grouping first; this one can also split the used-content group off "All".
	if (ensure(!AvailableGroupings.IsEmpty() && AvailableGroupings[0]->Is<FTreeNodeGroupingFlat>()))
	{
		const TWeakPtr<SObjectTableTreeView> WeakThis = SharedThis(this);
		AvailableGroupings[0] = MakeShared<FObjectGroupingFlat>(
			[WeakThis]()
			{
				const TSharedPtr<SObjectTableTreeView> View = WeakThis.Pin();
				return View && View->IsUsedContentGroupEnabled();
			},
			[WeakThis]()
			{
				const TSharedPtr<SObjectTableTreeView> View = WeakThis.Pin();
				return View && View->IsUsedContentGroupExpanded();
			},
			[WeakThis]()
			{
				const TSharedPtr<SObjectTableTreeView> View = WeakThis.Pin();
				return View ? View->GetUsedContentGroupText() : FUsedContentGroupText::Get(nullptr);
			});
	}

	int32 Index = 1; // after the Flat ("All") grouping

	ClassCategoryGrouping = MakeShared<FObjectGroupingByClassCategory>(SharedThis(this));
	ClassCategoryGrouping->SetShouldHideObjectBaseClass(true);
	ClassCategoryGrouping->SetShouldTryUpdateSegmentedBarGraph(true);
	AvailableGroupings.Insert(ClassCategoryGrouping, Index++);

	auto ClassHierarchyGrouping = MakeShared<FObjectGroupingByClassHierarchy>(SharedThis(this));
	ClassHierarchyGrouping->SetShouldHideObjectBaseClass(true);
	ClassHierarchyGrouping->SetShouldTryUpdateSegmentedBarGraph(false);
	AvailableGroupings.Insert(ClassHierarchyGrouping, Index++);

	AvailableGroupings.Insert(MakeShared<FObjectGroupingByObjectName>(), Index++);
	AvailableGroupings.Insert(MakeShared<FObjectGroupingByOuter>(), Index++);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::InitAvailableViewPresets()
{
	// The Assets preset must stay first: it is the default, and IsAssetsViewPresetSelected looks for it there.
	AvailableViewPresets.Add(FObjectTableViewPresets::CreateAssetViewPreset(*this));
	AvailableViewPresets.Add(FObjectTableViewPresets::CreateObjectViewPreset(*this));
	AvailableViewPresets.Add(FObjectTableViewPresets::CreateClassViewPreset(*this));
	AvailableViewPresets.Add(FObjectTableViewPresets::CreateOuterViewPreset(*this));

	SelectedViewPreset = AvailableViewPresets[0];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::PostApplyAssetsViewPreset()
{
	check(IsInGameThread());

	if (bHasTotalEstimatedMemory)
	{
		bHideObjectsWithZeroEstimatedMemory = false;
		bHideObjectsWithLowEstimatedMemory = false;
		bHideObjectsWithLowImpact = false;

		bHideObjectsWithZeroTotalEstimatedMemory = true;
		bHideObjectsWithLowTotalEstimatedMemory = false;
		bHideObjectsWithLowTotalImpact = false;

		bHidePackages = true;
		// Must not undo the value set by Scene Graph or Persistent Level filtering
		if (!bShowOnlyPersistentLevelObjects && !bShowOnlySceneGraphObjects)
		{
			bHideSubObjects = true;
		}

		HideColumn(FObjectTableColumns::EstimatedSizeColumnId);
		HideColumn(FObjectTableColumns::ImpactColumnId);
		ShowColumn(FObjectTableColumns::TotalEstimatedSizeColumnId);
		ShowColumn(FObjectTableColumns::TotalImpactColumnId);

		ColumnBeingSorted = FObjectTableColumns::TotalEstimatedSizeColumnId;
		ColumnSortMode = EColumnSortMode::Descending;
		UpdateCurrentSortingByColumn();
	}
	else
	{
		bHideObjectsWithZeroEstimatedMemory = true;
		bHideObjectsWithLowEstimatedMemory = false;
		bHideObjectsWithLowImpact = false;

		bHideObjectsWithZeroTotalEstimatedMemory = false;
		bHideObjectsWithLowTotalEstimatedMemory = false;
		bHideObjectsWithLowTotalImpact = false;

		bHidePackages = false;
		bHideSubObjects = false;

		ShowColumn(FObjectTableColumns::EstimatedSizeColumnId);
		ShowColumn(FObjectTableColumns::ImpactColumnId);
		HideColumn(FObjectTableColumns::TotalEstimatedSizeColumnId);
		HideColumn(FObjectTableColumns::TotalImpactColumnId);

		ColumnBeingSorted = FObjectTableColumns::EstimatedSizeColumnId;
		ColumnSortMode = EColumnSortMode::Descending;
		UpdateCurrentSortingByColumn();
	}

	UpdateTree();

	ApplyRuntimeReferenceColumnsVisibility();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::Reset()
{
	CurrentSnapshotId = uint32(-1);
	bHasRowsToShow = false;
	bIsEveryOwnedRowFilteredOut = false;
	NextTimestamp = 0;
	AvailableSnapshots.Empty();
	ReferencesModel.Reset();
	WhatIfRunner->Reset();
	LivenessFilter = TraceServices::EObjectLiveness::None;
	ViewSummary = FSnapshotViewSummary();
	STableTreeView::Reset();
	UpdateSnapshotMetricsView();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	STableTreeView::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	// We need to check if the list of UObject snapshots has changed.
	// But, ensure we do not check too often.
	uint64 Time = FPlatformTime::Cycles64();
	if (Time > NextTimestamp && !bIsUpdateRunning)
	{
		UpdateAvailableSnapshots();

		const uint64 WaitTime = static_cast<uint64>(3.0 / FPlatformTime::GetSecondsPerCycle64()); // 3 seconds
		NextTimestamp = Time + WaitTime;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::RebuildTree(bool bResync)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SObjectTableTreeView::RebuildTree);

	FStopwatch Stopwatch;
	Stopwatch.Start();

	FStopwatch SyncStopwatch;
	SyncStopwatch.Start();

	bool bListHasChanged = false;

	const uint32 PendingSnapshotId = SelectedSnapshot ? SelectedSnapshot->Id : InvalidSnapshotId;
	if (bResync || PendingSnapshotId != CurrentSnapshotId)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RebuildTree_Resync);

		// The labels say which totals are shown, and Insights.MemorySnapshot.UseTracedTotals is read again on every resync.
		bUseTracedTotals = GUseTracedTotals;
		for (const TSharedRef<FObjectSnapshotInfo>& SnapshotInfo : AvailableSnapshots)
		{
			SnapshotInfo->UpdateText(bUseTracedTotals);
		}

		bListHasChanged = true;
		ObjectNodes.Empty();
		Classes.Empty();
		Packages.Empty();
		TableRowNodes.Empty();
		if (PendingSnapshotId != CurrentSnapshotId)
		{
			if (ClassCategoryGrouping)
			{
				ClassCategoryGrouping->SetCategoryFilter(TArray<FString>()); // the tree update below regroups
			}
			// The previous tree may still be in use by a running update here, so the reset waits for OnPreAsyncUpdate.
			bResetUsedContentGroupState = true;
		}
		CurrentSnapshotId = PendingSnapshotId;
		bHasTotalEstimatedMemory = false;
		const bool bIsPackageOwnershipEnabled = ObjectOwnership::IsPackageOwnershipEnabled();
		bUsePackageOwnership = false;
		NumOwnedObjects = 0;
		ViewSummary = FSnapshotViewSummary();
		HideExternalKeepsUsedContentToolTipText = FText::GetEmpty();

		if (Session.IsValid())
		{
			const TraceServices::IObjectProvider* ObjectProvider = TraceServices::ReadObjectProvider(*Session.Get());
			if (ObjectProvider)
			{
				TraceServices::FProviderReadScopeLock ProviderReadScope(*ObjectProvider);

				const TraceServices::IObjectSnapshot* Snapshot = ObjectProvider->GetSnapshot(PendingSnapshotId);
				if (Snapshot)
				{
					// The runtime references build on a worker while the nodes are made, and are waited for before the first
					// update. The worker reads the published snapshot without the provider lock, which this thread holds while
					// it waits: taking the lock there could deadlock behind the analysis thread's write lock.
					ReferencesModel.Reset();
					// Before the selection is restored below: its object ids index the new snapshot.
					WhatIfRunner->Reset();
					ReferencesWaitSeconds = 0.0;
					UE::Tasks::TTask<TSharedPtr<FObjectReferencesModel>> ReferencesTask;
					if (Snapshot->HasReferences())
					{
						const bool bLivenessSupported = TraceServices::IsLivenessSupported(*Session);
						ReferencesTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Snapshot, bLivenessSupported]() { return FObjectReferencesModel::Build(*Snapshot, bLivenessSupported); });
					}
					const auto WaitForReferencesModel = [this, &ReferencesTask]()
					{
						if (ReferencesTask.IsValid())
						{
							const double WaitStartTime = FPlatformTime::Seconds();
							ReferencesModel = ReferencesTask.GetResult();
							ReferencesTask = UE::Tasks::TTask<TSharedPtr<FObjectReferencesModel>>();
							ReferencesWaitSeconds += FPlatformTime::Seconds() - WaitStartTime;
						}
					};
					bHasTotalEstimatedMemory = Snapshot->HasTotalMemorySizes();

					const uint32 ObjectCount = Snapshot->GetObjectArrayNum();
					ObjectNodes.AddDefaulted(ObjectCount); // index == object id

					uint32 ValidObjectCount = 0;
					uint32 PackageCount = 0;
					uint32 FunctionCount = 0;
					uint32 ClassCount = 0;
					uint32 StructCount = 0;
					uint32 FieldCount = 0;

					{
						TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_CreateNodes);

						TSharedPtr<FObjectTable> ObjectTable = StaticCastSharedPtr<FObjectTable>(GetTable());
						for (uint32 ObjectId = 0; ObjectId < ObjectCount; ++ObjectId)
						{
							const TraceServices::FObjectInfo* Object = Snapshot->GetObject(ObjectId);
							if (Object && Object->Id == ObjectId)
							{
								TSharedPtr<FObjectNode> ObjectNode;
								if (EnumHasAnyFlags(Object->FlagsEx, TraceServices::EObjectInfoFlags::IsPackage))
								{
									auto PackageNode = MakeShared<FPackageObjectNode>(ObjectTable, *Object);
									Packages.Add(PackageNode);
									ObjectNode = PackageNode;
									++PackageCount;
								}
								else if (EnumHasAnyFlags(Object->FlagsEx, TraceServices::EObjectInfoFlags::IsFunction))
								{
									auto FunctionNode = MakeShared<FFunctionObjectNode>(ObjectTable, *Object);
									ObjectNode = FunctionNode;
									++FunctionCount;
								}
								else if (EnumHasAnyFlags(Object->FlagsEx, TraceServices::EObjectInfoFlags::IsClass))
								{
									auto ClassNode = MakeShared<FClassObjectNode>(ObjectTable, *Object);
									Classes.Add(ClassNode);
									ObjectNode = ClassNode;
									++ClassCount;
								}
								else if (EnumHasAnyFlags(Object->FlagsEx, TraceServices::EObjectInfoFlags::IsStruct))
								{
									auto StructNode = MakeShared<FStructObjectNode>(ObjectTable, *Object);
									ObjectNode = StructNode;
									++StructCount;
								}
								else if (EnumHasAnyFlags(Object->FlagsEx, TraceServices::EObjectInfoFlags::IsField))
								{
									auto FieldNode = MakeShared<FFieldObjectNode>(ObjectTable, *Object);
									ObjectNode = FieldNode;
									++FieldCount;
								}
								else
								{
									ObjectNode = MakeShared<FObjectNode>(ObjectTable, *Object);
								}
								ObjectNodes[ObjectId] = ObjectNode;
								++ValidObjectCount;
							}
						}
					}

					UE_LOGF(LogObjectProfiler, Log, "[Obj] Created nodes for %u objects (%u packages, %u functions, %u classes, %u structs, %u fields)",
						ValidObjectCount, PackageCount, FunctionCount, ClassCount, StructCount, FieldCount);

					const bool bShowTracedTotals = bUseTracedTotals && Snapshot->HasTracedTotalMemorySizes();
					if (bShowTracedTotals)
					{
						for (const TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
						{
							if (NodePtr.IsValid())
							{
								NodePtr->SetTotalMemorySizes(0, 0);
							}
						}
						for (const TraceServices::FObjectTracedTotal& TracedTotal : Snapshot->GetTracedTotalMemorySizes())
						{
							ObjectNodes[TracedTotal.ObjectId]->SetTotalMemorySizes(int64(TracedTotal.SystemMemoryBytes), int64(TracedTotal.VideoMemoryBytes));
						}
					}

					{
						TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_UpdateTableRowNodes);

						TableRowNodes.Reserve(ValidObjectCount);

						// All object nodes are created...
						for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
						{
							if (!NodePtr.IsValid())
							{
								continue;
							}

							// ...Now we can resolve pointers to class and outer objects.
							NodePtr->SetClass(GetObjectNode(NodePtr->GetClassId()));
							NodePtr->SetOuter(GetObjectNode(NodePtr->GetOuterId()));

							// Also add the valid pointers to the tree view's list of nodes.
							TableRowNodes.Add(NodePtr);
						}

						// A loop of its own: a node's role reads its outer's outer, so every outer must be set first.
						const ObjectOwnership::EOuterMissingRole OuterMissingRole = bShowTracedTotals ? ObjectOwnership::EOuterMissingRole::Root : ObjectOwnership::EOuterMissingRole::TopLevel;
						for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
						{
							if (NodePtr.IsValid())
							{
								NodePtr->UpdateOuterRole(OuterMissingRole);
							}
						}
					}

					{
						TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_UpdateObjectPaths);

						// The outer objects are set...
						for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
						{
							if (!NodePtr.IsValid())
							{
								continue;
							}

							// ...Now we can init the object paths.
							NodePtr->InitObjectPath();
						}
					}

					{
						TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_SetIsPersistentLevelObject);
						UpdatePersistentLevelObjects(ObjectNodes);
					}

					{
						TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_SetIsSceneGraph);
						UpdateSceneGraphObjects(ObjectNodes);
					}

					TSharedPtr<IAssetInfoProvider> AssetInfoProvider = WeakAssetInfoProvider.Pin();
					if (AssetInfoProvider.IsValid())
					{
						TSet<FName> PackageNamesSet;
						int32 NumStreamingCellWorlds = 0;

						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_ConvertObjectPaths);

							// Cell worlds are flagged before asset matching, which maps them to their source map.
							static const FName WorldClassName(TEXT("World"));
							TStringBuilder<512> SourceWorldPath;
							for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
							{
								if (!NodePtr.IsValid())
								{
									continue;
								}

								NodePtr->ConvertObjectPath(AssetInfoProvider);

								// The cvar also covers cell flagging, in every mode, not only with package ownership.
								if (bIsPackageOwnershipEnabled && NodePtr->GetClassName() == WorldClassName)
								{
									if (NodePtr->IsTopLevel() && ObjectOwnership::TryGetStreamingCellSourceWorldPath(NodePtr->GetObjectPath(), NodePtr->GetObjectName(), SourceWorldPath))
									{
										NodePtr->SetIsStreamingCellWorld(true);
										++NumStreamingCellWorlds;
									}
								}
							}
						}

						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_UpdateAssetData);

							for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
							{
								if (!NodePtr.IsValid())
								{
									continue;
								}

								if (NodePtr->GetEstimatedMemorySize() == 0 &&
									NodePtr->GetTotalEstimatedMemorySize() == 0)
								{
									continue;
								}

								if (bHasTotalEstimatedMemory && !NodePtr->IsTopLevel())
								{
									continue;
								}

								FAssetData Data;
								{
									TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_GetAssetData);
									AssetInfoProvider->GetAssetData(*NodePtr, Data);
								}
								if (Data.IsValid() && !Data.PackageName.IsNone())
								{
									if (!ShouldSkipActorAttribution(Data))
									{
										PackageNamesSet.Add(Data.PackageName);
									}
									NodePtr->SetMatchedAsset(MoveTemp(Data));
								}
							}
						}

						TMap<FName, TSharedRef<FActorSet>> NameToActorMap;

						FStopwatch MatchStopwatch;
						MatchStopwatch.Start();
						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_MatchNamesToActors);
							TArray<FName> PackageNames = PackageNamesSet.Array();
							NameToActorMap = AssetInfoProvider->MatchNamesToActors(PackageNames);
						}
						MatchStopwatch.Stop();
						UE_LOGF(LogObjectProfiler, Log,
							"[Obj] MatchNamesToActors: %d packages, %d actors matched in %.4fs",
							PackageNamesSet.Num(), NameToActorMap.Num(), MatchStopwatch.GetAccumulatedTime());

						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_UpdateMatchedActors);

							for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
							{
								if (!NodePtr.IsValid())
								{
									continue;
								}

								if (NodePtr->GetEstimatedMemorySize() == 0 &&
									NodePtr->GetTotalEstimatedMemorySize() == 0)
								{
									continue;
								}

								if (bHasTotalEstimatedMemory && !NodePtr->IsTopLevel())
								{
									continue;
								}

								// A streaming cell is matched to its source map for the thumbnail and browse-to only; the actors referencing the map aren't the cell's.
								const FAssetData& MatchedAsset = NodePtr->GetMatchedAsset();
								if (!MatchedAsset.PackageName.IsNone() && !NodePtr->IsStreamingCellWorld())
								{
									TSharedRef<FActorSet>* ActorSet = NameToActorMap.Find(MatchedAsset.PackageName);
									if (ActorSet)
									{
										NodePtr->SetMatchedActors(*ActorSet);
									}
								}
							}
						}

						if (bIsSimplifiedMode && bIsPackageOwnershipEnabled)
						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_ClassifyOwnership);

							// The Project metrics add what the Assets view preset's All row adds, so the two agree. With Hide External
							// on, All holds the project's objects and the used-content group, which "Your Project" adds up.
							const ObjectOwnership::ESummarySize SummarySize = bHasTotalEstimatedMemory ? ObjectOwnership::ESummarySize::TopLevelTotal : ObjectOwnership::ESummarySize::Exclusive;

							TArray<ObjectOwnership::FObjectOwnershipInput> OwnershipInputs;
							OwnershipInputs.SetNum(ObjectNodes.Num());
							for (int32 ObjectId = 0; ObjectId < ObjectNodes.Num(); ++ObjectId)
							{
								const TSharedPtr<FObjectNode>& NodePtr = ObjectNodes[ObjectId];
								if (!NodePtr.IsValid())
								{
									continue;
								}

								const bool bIsTopLevel = NodePtr->IsTopLevel();

								ObjectOwnership::FObjectOwnershipInput& Input = OwnershipInputs[ObjectId];
								Input.bIsValid = true;
								Input.OuterId = NodePtr->GetOuterId();
								Input.PackagePath = NodePtr->IsPackage() ? FStringView(NodePtr->GetObjectPath()) : FStringView();
								Input.SummaryBytes = ObjectOwnership::GetSummaryBytes(SummarySize, bIsTopLevel, uint64(NodePtr->GetEstimatedMemorySize()), uint64(NodePtr->GetTotalEstimatedMemorySize()));
								Input.NumReferencingActors = NodePtr->GetNumReferences();
							}

							const ObjectOwnership::FObjectOwnershipResult Ownership = ObjectOwnership::ClassifyObjects(OwnershipInputs,
								[&AssetInfoProvider](FStringView PackagePath) -> bool
								{
									// The provider decides by the mount point of PackagePath, which needs a real package path.
									const FAssetData PackageAsset(PackagePath, PackagePath, FTopLevelAssetPath());
									return AssetInfoProvider->IsAssetOwnedByCurrentProject(PackageAsset);
								});

							for (int32 ObjectId = 0; ObjectId < ObjectNodes.Num(); ++ObjectId)
							{
								const TSharedPtr<FObjectNode>& NodePtr = ObjectNodes[ObjectId];
								if (NodePtr.IsValid())
								{
									NodePtr->SetOwnedByCurrentProject(Ownership.IsOwned[ObjectId]);
									NodePtr->SetIsInOtherPackage(Ownership.IsInOtherPackage[ObjectId]);
								}
							}

							// The project's objects are known now, so the runtime references can tell its content apart.
							WaitForReferencesModel();
							TConstArrayView<TraceServices::EObjectLiveness> ContentLiveness;
							if (ReferencesModel)
							{
								const double ContentRuleStartTime = FPlatformTime::Seconds();
								TBitArray<> OwnedObjects(false, Ownership.IsOwned.Num());
								for (int32 ObjectId = 0; ObjectId < Ownership.IsOwned.Num(); ++ObjectId)
								{
									OwnedObjects[ObjectId] = Ownership.IsOwned[ObjectId];
								}
								ReferencesModel->ApplyContentRule(*Snapshot, OwnedObjects);
								if (ReferencesModel->HasContentRule())
								{
									ContentLiveness = ReferencesModel->GetLiveness().Liveness;
								}
								ReferencesWaitSeconds += FPlatformTime::Seconds() - ContentRuleStartTime;
							}

							bUsePackageOwnership = true;
							NumOwnedObjects = Ownership.NumOwnedObjects;

							const FUsedContentGroupText GroupText = FUsedContentGroupText::Get(AssetInfoProvider.Get());
							ViewSummary.bHasPackageOwnership = true;
							ViewSummary.OwnedBytes = Ownership.OwnedBytes;
							ViewSummary.OtherBytes = Ownership.OtherBytes;
							ViewSummary.RuntimeBytes = Ownership.RuntimeBytes;
							// Counted only where Hide External can show the group, so the metrics and the table agree.
							// With runtime references, the group also holds what only the project's content keeps loaded.
							if (DoesHideExternalKeepUsedContent())
							{
								ViewSummary.UsedContent = ObjectOwnership::ComputeUsedContentSummary(OwnershipInputs, Ownership.IsInOtherPackage, ContentLiveness);
							}
							const uint64 UsedBytes = ViewSummary.UsedContent.GroupBytes;

							HideExternalKeepsUsedContentToolTipText = FText::Format(LOCTEXT("HideObjectsExternalToProjectKeepUsed_TT", "Hides objects that are not part of the current project. The assets its actors use, and in a snapshot with references what only its content keeps loaded, stay in view, in \"{0}\"."), GroupText.Name);

							constexpr double BytesPerMiB = 1024.0 * 1024.0;
							UE_LOGF(LogObjectProfiler, Log,
								"[Obj] Ownership: %d streaming cell worlds; %d of %d mounts owned; %d packages and %d objects owned; owned %.2f MiB, runtime %.2f MiB, other %.2f MiB (used %.2f MiB) (%s)",
								NumStreamingCellWorlds, Ownership.NumMountsOwned, Ownership.NumMountsAsked, Ownership.NumOwnedPackages, Ownership.NumOwnedObjects,
								double(Ownership.OwnedBytes) / BytesPerMiB, double(Ownership.RuntimeBytes) / BytesPerMiB, double(Ownership.OtherBytes) / BytesPerMiB, double(UsedBytes) / BytesPerMiB,
								SummarySize == ObjectOwnership::ESummarySize::TopLevelTotal ? "top-level totals" : "exclusive sizes");
						}
						else
						{
							if (bIsSimplifiedMode)
							{
								TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_SetOwnedByCurrentProject);

								for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
								{
									if (!NodePtr.IsValid())
									{
										continue;
									}

									const FAssetData& MatchedAsset = NodePtr->GetMatchedAsset();
									if (MatchedAsset.IsValid())
									{
										NodePtr->SetOwnedByCurrentProject(AssetInfoProvider->IsAssetOwnedByCurrentProject(MatchedAsset));
									}
								}
							}

							if (bIsPackageOwnershipEnabled)
							{
								UE_LOGF(LogObjectProfiler, Log, "[Obj] Ownership: %d streaming cell worlds; package ownership n/a", NumStreamingCellWorlds);
							}
						}

						if (bIsSimplifiedMode && GMaskAssetNames)
						{
							TRACE_CPUPROFILER_EVENT_SCOPE(ResyncTree_UpdateIdentity);

							for (TSharedPtr<FObjectNode>& NodePtr : ObjectNodes)
							{
								if (!NodePtr.IsValid())
								{
									continue;
								}

								const FAssetData& MatchedAsset = NodePtr->GetMatchedAsset();

								ObjectOwnership::FMaskIdentityInputs MaskInputs;
								MaskInputs.bIsField = NodePtr->IsField();
								MaskInputs.bIsInNativeTypePackage = MaskInputs.bIsField && ObjectOwnership::IsInNativeTypePackage(NodePtr->GetObjectPath());
								MaskInputs.bIsOwnedByCurrentProject = NodePtr->IsOwnedByCurrentProject();
								MaskInputs.bHasMatchedAsset = MatchedAsset.IsValid();

								NodePtr->SetIdentityMasked(ObjectOwnership::ShouldMaskIdentity(MaskInputs,
									[&AssetInfoProvider, &MatchedAsset]()
									{
										return AssetInfoProvider->ShouldMaskAssetIdentity(MatchedAsset);
									}));
							}
						}
					}

					WaitForReferencesModel();
					if (ReferencesModel)
					{
						for (int32 ObjectId = 0; ObjectId < ObjectNodes.Num(); ++ObjectId)
						{
							if (const TSharedPtr<FObjectNode>& NodePtr = ObjectNodes[ObjectId])
							{
								NodePtr->SetReferenceData(ReferencesModel->GetRetainedBytes(uint32(ObjectId)), ReferencesModel->GetLiveness(uint32(ObjectId)));
							}
						}
						UE_LOGF(LogObjectProfiler, Log, "[Obj] Runtime references: model built in %.3fs (waited %.3fs), %u nodes, content rule %ls",
							ReferencesModel->GetBuildSeconds(), ReferencesWaitSeconds, ReferencesModel->GetGraph().GetNumNodes(), ReferencesModel->HasContentRule() ? TEXT("resolved") : TEXT("not resolved"));
					}
					const bool bCanKeepLivenessFilter = ReferencesModel.IsValid() && ReferencesModel->IsLivenessSupported()
						&& ObjectOwnership::GetShowOnlyLivenesses(ReferencesModel->HasContentRule()).Contains(LivenessFilter);
					if (LivenessFilter != TraceServices::EObjectLiveness::None && !bCanKeepLivenessFilter)
					{
						LivenessFilter = TraceServices::EObjectLiveness::None;
					}
					UpdateViewSummaryLiveness(*Snapshot);
				}
			}
		}
	}

	SyncStopwatch.Stop();

	if (bListHasChanged)
	{
		// Save selection.
		TArray<FTableTreeNodePtr> SelectedItems;
		TreeView->GetSelectedItems(SelectedItems);

		if (IsAssetsViewPresetSelected())
		{
			PostApplyAssetsViewPreset();
		}
		else
		{
			UpdateTree();
		}
		ApplyRuntimeReferenceColumnsVisibility();

		TreeView->RebuildList();

		// Restore selection.
		if (SelectedItems.Num() > 0)
		{
			TreeView->ClearSelection();
			for (FTableTreeNodePtr& NodePtr : SelectedItems)
			{
				if (!NodePtr->Is<FObjectNode>())
				{
					NodePtr.Reset();
					continue;
				}
				NodePtr = GetObjectNode(NodePtr->As<FObjectNode>().GetObjectId());
			}
			SelectedItems.RemoveAll([](const FTableTreeNodePtr& NodePtr) { return !NodePtr.IsValid(); });
			if (SelectedItems.Num() > 0)
			{
				TreeView->SetItemSelection(SelectedItems, true);
				TreeView->RequestScrollIntoView(SelectedItems.Last());
			}
		}
	}

	Stopwatch.Stop();
	const double TotalTime = Stopwatch.GetAccumulatedTime();
	if (TotalTime > 0.01)
	{
		const double SyncTime = SyncStopwatch.GetAccumulatedTime();
		UE_LOGF(LogObjectProfiler, Log, "[Obj] Tree view rebuilt in %.4fs (sync: %.4fs + update: %.4fs) --> %d objects",
			TotalTime, SyncTime, TotalTime - SyncTime, TableRowNodes.Num());
	}

	if (bListHasChanged)
	{
		UpdateSnapshotMetricsView();
		if (TSharedPtr<SObjectDetailsView> DetailsView = WeakObjectDetailsView.Pin())
		{
			DetailsView->OnReferencesModelChanged();
		}
	}

	TArray<IObjectProfilerExtender*> Extenders = IModularFeatures::Get().GetModularFeatureImplementations<IObjectProfilerExtender>(ObjectProfilerExtenderFeatureName);
	for (IObjectProfilerExtender* Extender : Extenders)
	{
		if (Extender)
		{
			FOnSnapshotTreeRebuiltParams Params;
			Params.SnapshotId = CurrentSnapshotId;
			Params.RebuildDurationSeconds = TotalTime;
			Params.bHasReferences = ReferencesModel.IsValid();
			Params.bContentRuleResolved = ReferencesModel.IsValid() && ReferencesModel->HasContentRule();
			Params.ReferencesWaitSeconds = ReferencesWaitSeconds;
			Extender->OnSnapshotTreeRebuilt(Params);
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetSnapshotMetricsView(TWeakPtr<Metrics::SMetricsCollectionView> InSnapshotMetricsView)
{
	WeakSnapshotMetricsView = InSnapshotMetricsView;
	UpdateSnapshotMetricsView();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateSnapshotMetricsView()
{
	TSharedPtr<Metrics::SMetricsCollectionView> SnapshotMetricsView = WeakSnapshotMetricsView.Pin();
	if (!SnapshotMetricsView)
	{
		return;
	}

	Metrics::FMetricsViewInput Input;
	if (Session.IsValid() && GetSnapshotMetricsInput(*Session, CurrentSnapshotId, Input))
	{
		// UnrealInsightsMCP mirrors the full view's metrics, which this leaves as they are.
		if (bIsSimplifiedMode)
		{
			AddSnapshotViewMetrics(ViewSummary, IsHideExternalApplied(), GetAssetInfoProvider().Get(), GetHowToCaptureReferencesText(), Input.ExtraMetrics);
		}
		SnapshotMetricsView->SetInput(MoveTemp(Input));
	}
	else
	{
		SnapshotMetricsView->Reset();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateFilterDependentMetrics()
{
	if (bIsSimplifiedMode)
	{
		UpdateSnapshotMetricsView();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdatePersistentLevelObjects(TArray<TSharedPtr<FObjectNode>>& Nodes)
{
	TArray<uint32, TInlineAllocator<16>> VisitedObjectIds;
	TMap<uint32, bool> IsPersistentLevelObjectByObjectId;

	for (TSharedPtr<FObjectNode>& NodePtr : Nodes)
	{
		constexpr int32 MaxOuterChainLength = 32;
		if (!NodePtr.IsValid())
		{
			continue;
		}

		VisitedObjectIds.Reset();
		bool bIsPersistentLevelObject = false;
		uint32 CurrentId = NodePtr->GetObjectId();

		while (CurrentId != FObjectNode::InvalidObjectId && (VisitedObjectIds.Num() < MaxOuterChainLength))
		{
			// Check if we've seen this object before.
			if (const bool* bSeen = IsPersistentLevelObjectByObjectId.Find(CurrentId))
			{
				bIsPersistentLevelObject = *bSeen;
				break;
			}

			const TSharedPtr<FObjectNode> ObjectNode = GetObjectNode(CurrentId);
			if (!ObjectNode.IsValid())
			{
				break;
			}

			const TCHAR* ObjectName = ObjectNode->GetObjectName();
			if (ObjectName && FCString::Strcmp(ObjectName, TEXT("PersistentLevel")) == 0)
			{
				// Ignore this object if it's exactly a 'PersistentLevel' Object
				bIsPersistentLevelObject = !VisitedObjectIds.IsEmpty();
				break;
			}

			VisitedObjectIds.Add(CurrentId);

			// Go up the chain
			CurrentId = ObjectNode->GetOuterId();
		}

		for (const uint32 Id : VisitedObjectIds)
		{
			IsPersistentLevelObjectByObjectId.Add(Id, bIsPersistentLevelObject);
		}

		NodePtr->SetIsPersistentLevelObject(bIsPersistentLevelObject);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateSceneGraphObjects(TArray<TSharedPtr<FObjectNode>>& Nodes)
{
	TArray<uint32, TInlineAllocator<16>> VisitedClassIds;
	TMap<uint32, bool> IsSceneGraphByClassId;

	for (TSharedPtr<FObjectNode>& NodePtr : Nodes)
	{
		constexpr int32 MaxParentChainLength = 32;
		if (!NodePtr.IsValid())
		{
			continue;
		}

		VisitedClassIds.Reset();
		bool bIsSceneGraph = false;
		uint32 CurrentId = NodePtr->GetClassId();

		while (CurrentId != FObjectNode::InvalidObjectId && (VisitedClassIds.Num() < MaxParentChainLength))
		{
			// Check if we've seen this class before.
			if (const bool* bSeen = IsSceneGraphByClassId.Find(CurrentId))
			{
				bIsSceneGraph = *bSeen;
				break;
			}

			const TSharedPtr<FObjectNode> ClassNode = GetObjectNode(CurrentId);
			if (!ClassNode.IsValid())
			{
				break;
			}

			VisitedClassIds.Add(CurrentId);

			const FString& ClassPath = ClassNode->GetObjectPath();
			if (ClassPath == TEXT("/Script/Entity.BaseEntity") || ClassPath == TEXT("/Script/Entity.BaseComponent"))
			{
				bIsSceneGraph = true;
				break;
			}

			// Go up the chain
			CurrentId = ClassNode->Is<FStructObjectNode>() ? ClassNode->As<FStructObjectNode>().GetSuperId() : FObjectNode::InvalidObjectId;
		}

		for (const uint32 Id : VisitedClassIds)
		{
			IsSceneGraphByClassId.Add(Id, bIsSceneGraph);
		}

		NodePtr->SetIsSceneGraph(bIsSceneGraph);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ExtendMenu(TSharedRef<FExtender> Extender)
{
	Extender->AddMenuExtension("Misc", EExtensionHook::Before, nullptr, FMenuExtensionDelegate::CreateSP(this, &SObjectTableTreeView::ExtendMenuBeforeMisc));
	Extender->AddMenuExtension("Misc", EExtensionHook::After, nullptr, FMenuExtensionDelegate::CreateSP(this, &SObjectTableTreeView::ExtendMenuAfterMisc));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ExtendMenuBeforeMisc(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("UObject1", LOCTEXT("ContextMenu_Section_UObject1", "UObject 1"));
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("ContextMenu_WhatIf", "What Would Removing These Free?"),
			LOCTEXT("ContextMenu_WhatIf_Desc", "Predicts the memory freed if the selected objects went away, with the objects outered to them and the actors they spawned or own, from the snapshot's runtime references. It shows in the details panel's Potential Savings tab, which follows the selection. Predictions are for this snapshot: streaming can move sizes between sessions."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda([this]()
					{
						ShowWhatIfForSelection();
					}),
				FCanExecuteAction::CreateLambda([this]()
					{
						return ReferencesModel.IsValid() && ReferencesModel->IsLivenessSupported() && TreeView->GetNumItemsSelected() > 0;
					})),
			NAME_None,
			EUserInterfaceActionType::Button);
	}
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ExtendMenuAfterMisc(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("UObject2", LOCTEXT("ContextMenu_Section_UObject2", "UObject 2"));
	{
	}
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::HasCustomNodeFilter() const
{
	return bFilterByClassType
		|| bHideObjectsWithZeroReferencingActors
		|| bHideObjectsWithZeroEstimatedMemory
		|| bHideObjectsWithLowEstimatedMemory
		|| bHideObjectsWithLowImpact
		|| bHideObjectsWithZeroTotalEstimatedMemory
		|| bHideObjectsWithLowTotalEstimatedMemory
		|| bHideObjectsWithLowTotalImpact
		|| bHidePackages
		|| bHideSubObjects
		|| bHideObjectsExternalToProject
		|| LivenessFilter != TraceServices::EObjectLiveness::None
		|| bShowOnlyPersistentLevelObjects
		|| bShowOnlySceneGraphObjects;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::FilterNodeCustom(const FTableTreeNode& InNode) const
{
	if (InNode.Is<FObjectNode>())
	{
		const FObjectNode& ObjectNode = InNode.As<FObjectNode>();

		// A liveness filter overrides the others, so its rows' exclusive sizes add up to its Whole Snapshot metric.
		if (LivenessFilter != TraceServices::EObjectLiveness::None)
		{
			return ObjectOwnership::IsShownByLivenessFilter(ObjectNode.HasReferenceData(), ObjectNode.GetLiveness(), LivenessFilter);
		}

		if (bShowOnlyPersistentLevelObjects && !ObjectNode.IsPersistentLevelObject())
		{
			return false;
		}

		if (bShowOnlySceneGraphObjects && !ObjectNode.IsSceneGraph())
		{
			return false;
		}

		if (bHideObjectsExternalToProject && !ObjectNode.IsOwnedByCurrentProject() &&
			!(IsUsedContentGroupEnabled() && ObjectOwnership::IsUsedExternalContent(ObjectNode.IsInOtherPackage(), ObjectNode.GetNumReferences(), FObjectGroupingFlat::IsHeldOnlyByContent(ObjectNode))))
		{
			return false;
		}

		if (bFilterByClassType)
		{
			if (bShowOnlyFieldObjects)
			{
				if (!ObjectNode.Is<FFieldObjectNode>())
				{
					return false;
				}
			}
			if (bShowOnlyStructObjects)
			{
				if (!ObjectNode.Is<FStructObjectNode>())
				{
					return false;
				}
			}
			if (bShowOnlyClassObjects)
			{
				if (!ObjectNode.Is<FClassObjectNode>())
				{
					return false;
				}
			}
			if (bShowOnlyFunctionObjects)
			{
				if (!ObjectNode.Is<FFunctionObjectNode>())
				{
					return false;
				}
			}
			if (bShowOnlyPackageObjects)
			{
				if (!ObjectNode.Is<FPackageObjectNode>())
				{
					return false;
				}
			}
		}

		if (bHideObjectsWithZeroReferencingActors && !ObjectOwnership::IsExemptFromReferencingActorsFilter(bUsePackageOwnership, ObjectNode.IsOwnedByCurrentProject())
			&& !(ObjectNode.IsInOtherPackage() && FObjectGroupingFlat::IsHeldOnlyByContent(ObjectNode)))
		{
			const uint32 NumReferences = ObjectNode.GetNumReferences();
			if (NumReferences == 0)
			{
				return false;
			}
		}

		if (bHideObjectsWithZeroEstimatedMemory)
		{
			const int64 EstimatedMemSize = ObjectNode.GetEstimatedMemorySize();
			if (EstimatedMemSize == 0)
			{
				return false;
			}
		}
		if (bHideObjectsWithLowEstimatedMemory)
		{
			const int64 EstimatedMemSize = ObjectNode.GetEstimatedMemorySize();
			if (EstimatedMemSize < 1024 * 1024)
			{
				return false;
			}
		}
		if (bHideObjectsWithLowImpact)
		{
			TOptional<double> EstimatedImpact = ObjectNode.GetEstimatedMemoryImpact();
			if (!EstimatedImpact.IsSet() || EstimatedImpact.GetValue() < 0.01)
			{
				return false;
			}
		}

		if (bHideObjectsWithZeroTotalEstimatedMemory)
		{
			const int64 EstimatedMemSize = ObjectNode.GetTotalEstimatedMemorySize();
			if (EstimatedMemSize == 0)
			{
				return false;
			}
		}
		if (bHideObjectsWithLowTotalEstimatedMemory)
		{
			const int64 EstimatedMemSize = ObjectNode.GetTotalEstimatedMemorySize();
			if (EstimatedMemSize < 1024 * 1024)
			{
				return false;
			}
		}
		if (bHideObjectsWithLowTotalImpact)
		{
			TOptional<double> EstimatedImpact = ObjectNode.GetTotalEstimatedMemoryImpact();
			if (!EstimatedImpact.IsSet() || EstimatedImpact.GetValue() < 0.01)
			{
				return false;
			}
		}

		if (bHidePackages && ObjectNode.GetOuterRole() == ObjectOwnership::EOuterRole::Root)
		{
			return false;
		}
		if (bHideSubObjects && ObjectNode.GetOuterRole() == ObjectOwnership::EOuterRole::SubObject)
		{
			return false;
		}
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateBannerText()
{
	const bool bHasRows = FilteredNodesPtr ? FilteredNodesPtr->Num() > 0 : TableRowNodes.Num() > 0;
	bHasRowsToShow.store(bHasRows, std::memory_order_relaxed);

	// Hide External also keeps the used content, so the project's rows can all be filtered out while the group remains, and
	// the footer says so. A cancelled update filtered only part of the rows, so the update that follows sets the flag.
	if (!AsyncOperationProgress.ShouldCancelAsyncOp())
	{
		const bool bIsEveryOwnedRowGone = bHasRows && FilteredNodesPtr && IsUsedContentGroupEnabled() &&
			!FilteredNodesPtr->ContainsByPredicate([](const FTableTreeNodePtr& Node)
				{
					return Node->Is<FObjectNode>() && Node->As<FObjectNode>().IsOwnedByCurrentProject();
				});
		bIsEveryOwnedRowFilteredOut.store(bIsEveryOwnedRowGone, std::memory_order_relaxed);
	}

	ObjectOwnership::FBannerInputs BannerInputs;
	BannerInputs.bAllRowsFilteredOut = FilteredNodesPtr && FilteredNodesPtr->Num() == 0 && TableRowNodes.Num() > 0;
	BannerInputs.bUsePackageOwnership = bUsePackageOwnership;
	BannerInputs.bHideObjectsExternalToProject = bHideObjectsExternalToProject;
	BannerInputs.bHideObjectsWithZeroReferencingActors = bHideObjectsWithZeroReferencingActors;
	BannerInputs.bShowOnlySceneGraphObjects = bShowOnlySceneGraphObjects;
	BannerInputs.bShowOnlyPersistentLevelObjects = bShowOnlyPersistentLevelObjects;
	BannerInputs.NumOwnedObjects = NumOwnedObjects;
	BannerInputs.LivenessFilter = LivenessFilter;
	// The configurator this update filtered with: the live one can change on the game thread meanwhile.
	const FFilterConfigurator* UsedFilterConfigurator = bRunInAsyncMode ? CurrentAsyncOpFilterConfigurator : FilterConfigurator.Get();
	BannerInputs.bHasFilterConfiguratorConditions = UsedFilterConfigurator && !UsedFilterConfigurator->IsEmpty();

	switch (ObjectOwnership::ChooseBanner(BannerInputs))
	{
	case ObjectOwnership::EObjectTableBanner::LivenessRowsFilteredOut:
		TreeViewBannerText = LOCTEXT("NoLivenessObjectsFound", "This snapshot has no objects of this kind. Choose Show All Objects in the Filters menu.");
		return;
	case ObjectOwnership::EObjectTableBanner::NoProjectObjects:
		TreeViewBannerText = LOCTEXT("NoProjectObjectsFound", "No objects from the open project were found in this snapshot. It may come from another project. To see everything, turn off 'Hide External' in the toolbar and 'Hide objects with No Referencing Actors' in the Filters menu.");
		return;
	case ObjectOwnership::EObjectTableBanner::ProjectObjectsFilteredOut:
		TreeViewBannerText = GetProjectObjectsFilteredOutText();
		return;
	case ObjectOwnership::EObjectTableBanner::ExternalObjectsFilteredOut:
		TreeViewBannerText = LOCTEXT("OnlyExternalObjectsFound", "All objects have been filtered out. Uncheck 'Hide External Objects' in the toolbar.");
		return;
	case ObjectOwnership::EObjectTableBanner::NoSceneGraphObjects:
		TreeViewBannerText = LOCTEXT("NoSceneGraphObjectsFound", "No Scene Graph objects found. Uncheck 'Show only the Scene Graph objects' in the Filters menu.");
		return;
	case ObjectOwnership::EObjectTableBanner::NoPersistentLevelObjects:
		TreeViewBannerText = LOCTEXT("NoPersistentLevelObjectsFound", "No Persistent Level objects found. Uncheck 'Show only the Persistent Level objects' in the Filters menu.");
		return;
	case ObjectOwnership::EObjectTableBanner::ReferencingActorsFilteredOut:
		TreeViewBannerText = LOCTEXT("ReferencingActorsFilteredOut", "All objects are filtered out. Try turning off 'Hide objects with No Referencing Actors' in the Filters menu, and check the other filters.");
		return;
	case ObjectOwnership::EObjectTableBanner::Default:
		break;
	}

	STableTreeView::UpdateBannerText();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetObjectDetailsView(TWeakPtr<SObjectDetailsView> InObjectDetailsView)
{
	WeakObjectDetailsView = InObjectDetailsView;
	if (TSharedPtr<SObjectDetailsView> DetailsView = WeakObjectDetailsView.Pin())
	{
		DetailsView->SetTableTreeView(StaticCastSharedRef<SObjectTableTreeView>(AsShared()));
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FObjectNode> SObjectTableTreeView::GetObjectNode(uint32 ObjectId)
{
	return (ObjectId < uint32(ObjectNodes.Num())) ? ObjectNodes[ObjectId] :  nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SelectObjectNode(uint32 ObjectId)
{
	TSharedPtr<FObjectNode> NodePtr = GetObjectNode(ObjectId);
	if (NodePtr)
	{
		TreeView->SetSelection(NodePtr);
		TreeView->RequestScrollIntoView(NodePtr);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////////////////////////
// Runtime references
////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::IsIdentityMaskingEnabled() const
{
	return bIsSimplifiedMode && GMaskAssetNames;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::GetLivenessDisplayName(TraceServices::EObjectLiveness Liveness) const
{
	return ObjectProfiler::GetLivenessDisplayName(WeakAssetInfoProvider.Pin().Get(), Liveness);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::GetLivenessDescription(TraceServices::EObjectLiveness Liveness) const
{
	return ObjectProfiler::GetLivenessDescription(WeakAssetInfoProvider.Pin().Get(), Liveness);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText SObjectTableTreeView::GetHowToCaptureReferencesText() const
{
	if (TSharedPtr<IAssetInfoProvider> Provider = WeakAssetInfoProvider.Pin())
	{
		FText Text = Provider->GetHowToCaptureReferencesText();
		if (!Text.IsEmpty())
		{
			return Text;
		}
	}
	return LOCTEXT("HowToCaptureReferences", "Take a snapshot with references: obj.TraceSnapshot refs (add gc to collect garbage first).");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FTableTreeNode> SObjectTableTreeView::FindVisibleObjectNode(uint32 ObjectId) const
{
	if (bIsUpdateRunning || !Root.IsValid())
	{
		return nullptr;
	}

	// The Outer view shows clones of the object nodes, so the tree is searched rather than ObjectNodes.
	TArray<FBaseTreeNodePtr> Stack;
	Stack.Append(Root->GetFilteredChildren());
	while (!Stack.IsEmpty())
	{
		const FBaseTreeNodePtr Node = Stack.Pop(EAllowShrinking::No);
		if (Node->Is<FObjectNode>() && Node->As<FObjectNode>().GetObjectId() == ObjectId)
		{
			return StaticCastSharedPtr<FTableTreeNode>(Node);
		}
		Stack.Append(Node->GetFilteredChildren());
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::RevealObjectNode(uint32 ObjectId)
{
	const TSharedPtr<FTableTreeNode> NodePtr = FindVisibleObjectNode(ObjectId);
	if (!NodePtr.IsValid())
	{
		return false;
	}
	for (FBaseTreeNodePtr ParentNode = NodePtr->GetParent(); ParentNode.IsValid(); ParentNode = ParentNode->GetParent())
	{
		TreeView->SetItemExpansion(StaticCastSharedPtr<FTableTreeNode>(ParentNode), true);
	}
	TreeView->SetSelection(NodePtr);
	TreeView->RequestScrollIntoView(NodePtr);
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool SObjectTableTreeView::RevealObjectNodeForWhatIf(uint32 ObjectId)
{
	TGuardValue<bool> RevealingGuard(bIsRevealingForWhatIf, true);
	return RevealObjectNode(ObjectId);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::RequestWhatIf(TArray<uint32> ObjectIds)
{
	WhatIfRunner->Request(ReferencesModel.IsValid() && ReferencesModel->IsLivenessSupported() ? ReferencesModel : nullptr, MoveTemp(ObjectIds));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ShowWhatIfForSelection()
{
	if (TSharedPtr<SObjectDetailsView> DetailsView = WeakObjectDetailsView.Pin())
	{
		DetailsView->ShowWhatIf();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::SetLivenessFilter(TraceServices::EObjectLiveness InLivenessFilter)
{
	if (LivenessFilter == InLivenessFilter || bIsUpdateRunning)
	{
		return;
	}
	LivenessFilter = InLivenessFilter;
	UpdateFilterDependentMetrics();
	// The rows of a bucket add up to its whole-snapshot metric in the exclusive size column, which the Assets preset hides when it shows totals.
	if (LivenessFilter != TraceServices::EObjectLiveness::None)
	{
		ShowColumn(FObjectTableColumns::EstimatedSizeColumnId);
	}
	else if (IsAssetsViewPresetSelected() && bHasTotalEstimatedMemory)
	{
		HideColumn(FObjectTableColumns::EstimatedSizeColumnId);
	}
	UpdateTree();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::ApplyRuntimeReferenceColumnsVisibility()
{
	const bool bShow = ReferencesModel.IsValid() && FInsightsManager::Get()->GetSettings().IsObjectTableRuntimeReferenceColumnsEnabled();
	for (const FName ColumnId : { FObjectTableColumns::RetainedSizeColumnId, FObjectTableColumns::LivenessColumnId })
	{
		if (bShow)
		{
			ShowColumn(ColumnId);
		}
		else
		{
			HideColumn(ColumnId);
			if (ColumnBeingSorted == ColumnId)
			{
				ColumnBeingSorted = IsColumnVisible(FObjectTableColumns::TotalEstimatedSizeColumnId) ? FObjectTableColumns::TotalEstimatedSizeColumnId : FObjectTableColumns::EstimatedSizeColumnId;
				ColumnSortMode = EColumnSortMode::Descending;
				UpdateCurrentSortingByColumn();
			}
		}
	}
	if (LivenessFilter != TraceServices::EObjectLiveness::None)
	{
		ShowColumn(FObjectTableColumns::EstimatedSizeColumnId);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::BuildRuntimeReferencesFilterMenu(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("RuntimeReferences", LOCTEXT("ContextMenu_Section_RuntimeReferences", "Runtime References"));

	MenuBuilder.AddMenuEntry(
		LOCTEXT("ShowRuntimeReferenceColumns", "Show Runtime Reference Columns"),
		LOCTEXT("ShowRuntimeReferenceColumns_Desc", "Shows the Freed If Removed Alone and Liveness columns for snapshots taken with runtime references."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda([this]()
				{
					FInsightsSettings& Settings = FInsightsManager::Get()->GetSettings();
					Settings.SetAndSaveObjectTableRuntimeReferenceColumnsEnabled(!Settings.IsObjectTableRuntimeReferenceColumnsEnabled());
					ApplyRuntimeReferenceColumnsVisibility();
				}),
			FCanExecuteAction(),
			FIsActionChecked::CreateLambda([]()
				{
					return FInsightsManager::Get()->GetSettings().IsObjectTableRuntimeReferenceColumnsEnabled();
				})),
		NAME_None,
		EUserInterfaceActionType::ToggleButton);

	TArray<TraceServices::EObjectLiveness> Buckets = { TraceServices::EObjectLiveness::None };
	if (!ReferencesModel.IsValid() || ReferencesModel->IsLivenessSupported())
	{
		Buckets.Append(ObjectOwnership::GetShowOnlyLivenesses(ReferencesModel.IsValid() && ReferencesModel->HasContentRule()));
	}
	for (const TraceServices::EObjectLiveness Bucket : Buckets)
	{
		const FText Label = Bucket == TraceServices::EObjectLiveness::None
			? LOCTEXT("ShowOnlyLiveness_All", "Show All Objects")
			: FText::Format(LOCTEXT("ShowOnlyLivenessFmt", "Show Only: {0}"), GetLivenessDisplayName(Bucket));
		const FText ToolTip = Bucket == TraceServices::EObjectLiveness::None
			? LOCTEXT("ShowOnlyLiveness_All_Desc", "Shows the objects the other filters let through.")
			: bIsSimplifiedMode
				? FText::Format(LOCTEXT("ShowOnlyLivenessDescFmt", "{0} Every such object in the snapshot is a row, whatever Hide External and the other filters say. Their Estimated Size adds up to the Whole Snapshot metric."), GetLivenessDescription(Bucket))
				: FText::Format(LOCTEXT("ShowOnlyLivenessDescNoFooterFmt", "{0} Every such object is a row, whatever the other filters say."), GetLivenessDescription(Bucket));
		MenuBuilder.AddMenuEntry(
			Label,
			ToolTip,
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda([this, Bucket]()
					{
						SetLivenessFilter(Bucket);
					}),
				FCanExecuteAction::CreateLambda([this]()
					{
						return ReferencesModel.IsValid() && !bIsUpdateRunning;
					}),
				FIsActionChecked::CreateLambda([this, Bucket]()
					{
						return LivenessFilter == Bucket;
					})),
			NAME_None,
			EUserInterfaceActionType::RadioButton);
	}

	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectTableTreeView::UpdateViewSummaryLiveness(const TraceServices::IObjectSnapshot& Snapshot)
{
	// The permanent pool needs no references: it is the snapshot's lowest object ids.
	ViewSummary.PermanentBytes = 0;
	const uint32 NumPermanent = FMath::Min(Snapshot.GetTracedObjectArrayNumPermanent(), Snapshot.GetObjectArrayNum());
	for (uint32 ObjectId = 0; ObjectId < NumPermanent; ++ObjectId)
	{
		if (const TraceServices::FObjectInfo* Object = Snapshot.GetObject(ObjectId))
		{
			ViewSummary.PermanentBytes += Object->SystemMemoryBytes + Object->VideoMemoryBytes;
		}
	}

	ViewSummary.bHasReferences = ReferencesModel.IsValid();
	ViewSummary.bIsLivenessSupported = !ReferencesModel.IsValid() || ReferencesModel->IsLivenessSupported();
	ViewSummary.bHasContentRule = ReferencesModel.IsValid() && ReferencesModel->HasContentRule();
	for (int32 Index = 0; Index < int32(TraceServices::EObjectLiveness::Count); ++Index)
	{
		const TraceServices::FObjectLivenessResult::FTotal Total = ReferencesModel.IsValid()
			? ReferencesModel->GetLiveness().GetTotal(TraceServices::EObjectLiveness(Index))
			: TraceServices::FObjectLivenessResult::FTotal();
		ViewSummary.LivenessBytes[Index] = Total.SystemMemoryBytes + Total.VideoMemoryBytes;
	}
}

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
#undef INSIGHTS_SHOW_FOOTER
