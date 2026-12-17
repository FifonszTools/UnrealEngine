// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Insights/NetworkingProfiler/ViewModels/NetReplicationHotspots.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"

namespace UE::Insights::NetworkingProfiler
{

class SNetReplicationHotspots : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SNetReplicationHotspots) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SNetReplicationHotspots() override;
	virtual void Tick(const FGeometry& AllottedGeometry, double InCurrentTime, float InDeltaTime) override;
	void SetSession(TSharedPtr<const TraceServices::IAnalysisSession> InSession);
	void SetActive(bool bInActive);
	void SetScope(const FNetReplicationHotspotQuery& InScope);
	void SetSearchText(const FText& Text);

	/** True when a query over every packet of a fully analyzed session found no replicated properties or RPCs. */
	bool HasNoReplicationData() const;

private:
	enum EPanel : int32
	{
		OverviewPanel,
		PayloadPanel,
		PanelCount
	};

	TSharedRef<SWidget> MakeTable(EPanel Panel);
	TSharedRef<ITableRow> GenerateRow(FNetReplicationHotspotPtr Row, const TSharedRef<STableViewBase>& Owner, EPanel Panel);
	void GetRowChildren(FNetReplicationHotspotPtr Row, TArray<FNetReplicationHotspotPtr>& Children, EPanel Panel) const;
	void RebuildDetails();
	void RequestRefresh();
	void RebuildRanking();
	uint64 GetScopeChangeCount() const;
	TSharedPtr<SWidget> MakeContextMenu(EPanel Panel);
	void SetAllRowsExpanded(EPanel Panel, bool bExpanded);
	void SortItems(EPanel Panel);
	void SortByColumn(EColumnSortPriority::Type Priority, const FName& Column, EColumnSortMode::Type Mode, EPanel Panel);
	FText GetSummary() const;

	TSharedPtr<const TraceServices::IAnalysisSession> Session;
	TFuture<FNetReplicationHotspotResult> PendingResult;
	TSharedPtr<FThreadSafeBool> Cancelled;
	FNetReplicationHotspotResult Result;
	TArray<FNetReplicationHotspotPtr> Items[PanelCount];
	TSharedPtr<STreeView<FNetReplicationHotspotPtr>> Tables[PanelCount];
	TSet<const FNetReplicationHotspot*> VisibleRows;
	FNetReplicationHotspotPtr SelectedMember;

	/** Identifies the member the user selected, so the selection survives query results that rebuild every row. */
	struct FMemberKey
	{
		FString OwnerKey;
		FString Name;
		bool bIsRPC = false;
	};
	TOptional<FMemberKey> SelectedMemberKey;

	FNetReplicationHotspotQuery Scope;
	FString SearchText;
	FName SortColumns[PanelCount];
	EColumnSortMode::Type SortModes[PanelCount] = { EColumnSortMode::Descending, EColumnSortMode::Descending };
	/** The overview rows stay expanded or collapsed across query refreshes, as the user last chose with Expand All or Collapse All. */
	bool bExpandOverview = true;
	bool bActive = false;
	bool bRefreshRequested = true;
	bool bQueryWasComplete = false;

	static constexpr double LiveRefreshIntervalSeconds = 2.0;
	double LastLiveCheckTime = 0.0;
	uint64 QueriedChangeCount = 0;
};

} // namespace UE::Insights::NetworkingProfiler
