// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SNetReplicationHotspots.h"

#include "Async/Async.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Insights/InsightsStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SExpanderArrow.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "UE::Insights::NetworkingProfiler::SNetReplicationHotspots"

namespace UE::Insights::NetworkingProfiler
{

namespace SNetReplicationHotspots_Private
{

namespace HotspotColumn
{
	static const FName Name(TEXT("Name"));
	static const FName Count(TEXT("Count"));
	static const FName Total(TEXT("Total"));
	static const FName Parent(TEXT("Parent"));
	static const FName Root(TEXT("Root"));
	static const FName Self(TEXT("Self"));
	static const FName Rate(TEXT("Rate"));
	static const FName SelfShare(TEXT("SelfShare"));
	static const FName Average(TEXT("Average"));
	static const FName Max(TEXT("Max"));
}

double GetHotspotValue(const FNetReplicationHotspot& Row, FName Column, double Duration, uint64 RootBits)
{
	const FNetReplicationNodeStats& Stats = Row.Stats;
	double Value = 0.0;
	if (Column == HotspotColumn::Total)
	{
		Value = double(Stats.TotalInclusive);
	}
	else if (Column == HotspotColumn::Self)
	{
		Value = double(Stats.TotalExclusive);
	}
	else if (Column == HotspotColumn::SelfShare)
	{
		Value = RootBits > 0 ? 100.0 * double(Stats.TotalExclusive) / double(RootBits) : 0.0;
	}
	else if (Column == HotspotColumn::Parent || Column == HotspotColumn::Root)
	{
		const uint64 Denominator = Column == HotspotColumn::Parent ? Row.ParentBits : RootBits;
		Value = Denominator > 0 ? 100.0 * double(Stats.TotalInclusive) / double(Denominator) : 0.0;
	}
	else if (Column == HotspotColumn::Count)
	{
		Value = double(Stats.InstanceCount);
	}
	else if (Column == HotspotColumn::Rate)
	{
		Value = Duration > 0.0 ? double(Stats.InstanceCount) / Duration : 0.0;
	}
	else if (Column == HotspotColumn::Average)
	{
		Value = Stats.InstanceCount > 0 ? double(Stats.TotalInclusive) / double(Stats.InstanceCount) : 0.0;
	}
	else if (Column == HotspotColumn::Max)
	{
		Value = double(Stats.MaxInclusive);
	}
	return Value;
}

FLinearColor GetHeatColor(float Heat, bool bIcon)
{
	const FLinearColor Low = bIcon ? FLinearColor(0.55f, 0.55f, 0.55f) : FLinearColor::Transparent;
	const FLinearColor Middle = bIcon ? FLinearColor(1.0f, 0.6f, 0.15f) : FLinearColor(0.3f, 0.1f, 0.0f);
	const FLinearColor High = bIcon ? FLinearColor(1.0f, 0.3f, 0.3f) : FLinearColor(0.3f, 0.0f, 0.0f);
	return Heat < 0.5f ? FMath::Lerp(Low, Middle, FMath::Clamp(Heat * 2.0f, 0.0f, 1.0f))
		: FMath::Lerp(Middle, High, FMath::Clamp(Heat * 2.0f - 1.0f, 0.0f, 1.0f));
}

class SNetHotspotRow : public SMultiColumnTableRow<FNetReplicationHotspotPtr>
{
public:
	SLATE_BEGIN_ARGS(SNetHotspotRow) {}
		SLATE_ARGUMENT(FNetReplicationHotspotPtr, Item)
		SLATE_ARGUMENT(double, Duration)
		SLATE_ARGUMENT(uint64, RootBits)
		SLATE_ARGUMENT(bool, ShowFlames)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& Owner)
	{
		Item = InArgs._Item;
		Duration = InArgs._Duration;
		RootBits = InArgs._RootBits;
		bShowFlames = InArgs._ShowFlames;
		SMultiColumnTableRow<FNetReplicationHotspotPtr>::Construct(FSuperRowType::FArguments(), Owner);
	}

	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& Column) override
	{
		TSharedPtr<SWidget> CellContent;
		if (Column == HotspotColumn::Name)
		{
			FNumberFormattingOptions ShareFormat;
			ShareFormat.MaximumFractionalDigits = 2;
			const FText ContributionTooltip = FText::Format(
				LOCTEXT("PayloadContributionHint", "{0} exclusive bits: {1} of the selected payload.\nAmber: at least 5% and below 10%. Red: at least 10%.\nChild bits are excluded; unassigned serializer overhead remains included.\nFlags large bandwidth contributions to investigate, not proven redundant replication."),
				FText::AsNumber(double(Item->Stats.TotalExclusive), &ShareFormat),
				FText::AsPercent(RootBits > 0 ? double(Item->Stats.TotalExclusive) / double(RootBits) : 0.0, &ShareFormat));
			CellContent = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[SNew(SExpanderArrow, SharedThis(this))]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[SNew(SImage).Image(FInsightsStyle::GetBrush("Icons.HotPath.TreeItem"))
					.Visibility(bShowFlames ? (Item->Heat > 0.0f ? EVisibility::Visible : EVisibility::Hidden) : EVisibility::Collapsed)
					.ColorAndOpacity_Lambda([this]() { return GetHeatColor(Item->Heat, true); })
					.ToolTipText(ContributionTooltip)]
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(2.0f, 0.0f)
				[SNew(STextBlock).Text(FText::FromString(Item->Name))
					.ToolTipText(FText::FromString(Item->OwnerKey.IsEmpty() ? Item->Name : Item->OwnerKey + TEXT(" / ") + Item->Name))];
		}
		else
		{
			const bool bMissingRate = Duration <= 0.0 && Column == HotspotColumn::Rate;
			FNumberFormattingOptions Format;
			Format.MaximumFractionalDigits = Column == HotspotColumn::Count ? 0 : 2;
			const FText Value = bMissingRate ? LOCTEXT("Unavailable", "—") : FText::AsNumber(GetHotspotValue(*Item, Column, Duration, RootBits), &Format);
			CellContent = SNew(STextBlock).Text(Value).ToolTipText(Value).Justification(ETextJustify::Right).Margin(FMargin(4.0f, 1.0f));
		}
		return SNew(SOverlay)
			+ SOverlay::Slot()
			[SNew(SImage).Image(FInsightsStyle::GetBrush("TreeTable.RowBackground"))
				.ColorAndOpacity_Lambda([this]() { return Item->Heat < 0.0f || IsSelected() || IsHovered() ? FLinearColor::Transparent : GetHeatColor(Item->Heat, false); })]
			+ SOverlay::Slot()[CellContent.ToSharedRef()];
	}

private:
	FNetReplicationHotspotPtr Item;
	double Duration = 0.0;
	uint64 RootBits = 0;
	bool bShowFlames = false;
};

} // namespace SNetReplicationHotspots_Private

namespace HotspotColumn = SNetReplicationHotspots_Private::HotspotColumn;

void SNetReplicationHotspots::Construct(const FArguments& InArgs)
{
	SortColumns[OverviewPanel] = HotspotColumn::Total;
	SortColumns[PayloadPanel] = HotspotColumn::SelfShare;

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4.0f)
		[
			SNew(STextBlock).Text(this, &SNetReplicationHotspots::GetSummary).AutoWrapText(true)
				.ToolTipText(LOCTEXT("SelectionSummaryHint", "Follows the selected game instance, connections, traffic direction, and graph range. With no graph selection, includes all packets on the selected connections. Counts include each destination. Bits are serialized payload, including decoded logical sizes for committed payloads; transport envelopes are excluded. Overview heat is relative total payload, from neutral through orange to red; group rows remain neutral. Legacy RPC identification requires explicit LegacyRPC trace markers."))
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[
			SNew(SSplitter).Orientation(Orient_Vertical)
			+ SSplitter::Slot().Value(0.6f)[MakeTable(OverviewPanel)]
			+ SSplitter::Slot().Value(0.4f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(4.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.0f, 0.0f)
					[SNew(SImage).Image(FInsightsStyle::GetBrush("Icons.HotPath.TreeItem"))]
					+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
					[SNew(STextBlock).Text_Lambda([this]() { return SelectedMember ? FText::Format(LOCTEXT("PayloadSelection", "Payload breakdown / {0}"), FText::FromString(SelectedMember->Name)) : LOCTEXT("Payload", "Payload breakdown"); })]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(8.0f, 0.0f, 8.0f, 4.0f)
				[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]()
				{
					if (!SelectedMember)
					{
						return LOCTEXT("SelectMember", "Select a replicated property or RPC above to inspect its payload.");
					}
					return FText::Format(LOCTEXT("SelectedPayloadOwner", "{0} | {1} | Selected scope{2}"),
						FText::FromString(SelectedMember->OwnerName), SelectedMember->bIsRPC ? LOCTEXT("RPC", "RPC") : LOCTEXT("Property", "Replicated property"),
						SelectedMember->Node->GetChildren().IsEmpty() ? LOCTEXT("NoFields", " | No nested field scopes recorded") : FText::GetEmpty());
				})]
				+ SVerticalBox::Slot().FillHeight(1.0f)[MakeTable(PayloadPanel)]
			]
		]
	];
}

SNetReplicationHotspots::~SNetReplicationHotspots()
{
	if (Cancelled)
	{
		*Cancelled = true;
	}
}

TSharedRef<SWidget> SNetReplicationHotspots::MakeTable(EPanel Panel)
{
	TSharedRef<SHeaderRow> Header = SNew(SHeaderRow);
	const auto AddColumn = [this, Panel, &Header](FName Id, FText Label, FText Hint, float Width)
	{
		Header->AddColumn(SHeaderRow::Column(Id).DefaultLabel(Label).DefaultTooltip(Hint).FillWidth(Width)
			.InitialSortMode(Id == HotspotColumn::Name ? EColumnSortMode::Ascending : EColumnSortMode::Descending)
			.SortMode_Lambda([this, Id, Panel]() { return SortColumns[Panel] == Id ? SortModes[Panel] : EColumnSortMode::None; })
			.OnSort(this, &SNetReplicationHotspots::SortByColumn, Panel));
	};
	AddColumn(HotspotColumn::Name, Panel == OverviewPanel ? LOCTEXT("Name", "Name") : LOCTEXT("Field", "Field / parameter"), LOCTEXT("NameHint", "Recorded type, property, RPC, or payload field. Hover for owner identity."), 5.0f);
	AddColumn(HotspotColumn::Count, LOCTEXT("Count", "Count"), LOCTEXT("CountHint", "Serialized occurrences, including each destination. Array fields can occur more than once per property write."), 0.9f);
	AddColumn(HotspotColumn::Total, LOCTEXT("Total", "Incl bits"), LOCTEXT("TotalHint", "Serialized bits including child fields. Parent and child totals overlap; do not add hierarchy levels."), 1.0f);
	if (Panel == PayloadPanel)
	{
		AddColumn(HotspotColumn::Parent, LOCTEXT("ParentShare", "% Parent"), LOCTEXT("ParentHint", "Share of the immediate parent field's inclusive bits."), 0.8f);
		AddColumn(HotspotColumn::Root, LOCTEXT("RootShare", "% Root"), LOCTEXT("RootHint", "Share of the selected property or RPC's inclusive bits, independent of the heat metric."), 0.8f);
	}
	AddColumn(HotspotColumn::Self, LOCTEXT("Self", "Excl bits"), LOCTEXT("SelfHint", "Bits not covered by visible child fields, including hidden serializer framing and RPC headers."), 0.9f);
	if (Panel == OverviewPanel)
	{
		AddColumn(HotspotColumn::Rate, LOCTEXT("Rate", "Count/s"), LOCTEXT("RateHint", "Serialized occurrences per second over the common analysis interval."), 0.9f);
	}
	else
	{
		AddColumn(HotspotColumn::SelfShare, LOCTEXT("SelfShare", "Self %"), LOCTEXT("SelfShareHint", "Exclusive bits as a percentage of the selected payload. Drives highlights: amber at 5%, red at 10%. Child bits are excluded so each bit is counted once."), 0.8f);
		AddColumn(HotspotColumn::Average, LOCTEXT("Average", "Avg bits"), LOCTEXT("AverageHint", "Average inclusive payload bits per serialized occurrence."), 0.9f);
	}
	AddColumn(HotspotColumn::Max, LOCTEXT("Max", "Max bits"), LOCTEXT("MaxHint", "Largest recorded inclusive payload in bits for one occurrence."), 0.9f);
	return SAssignNew(Tables[Panel], STreeView<FNetReplicationHotspotPtr>)
		.TreeItemsSource(&Items[Panel]).SelectionMode(ESelectionMode::Single)
		.OnGetChildren(this, &SNetReplicationHotspots::GetRowChildren, Panel)
		.OnGenerateRow(this, &SNetReplicationHotspots::GenerateRow, Panel)
		.OnContextMenuOpening(this, &SNetReplicationHotspots::MakeContextMenu, Panel)
		.OnSelectionChanged_Lambda([this, Panel](FNetReplicationHotspotPtr Row, ESelectInfo::Type SelectInfo)
		{
			if (Panel == OverviewPanel)
			{
				SelectedMember = Row && Row->Node ? Row : nullptr;
				if (SelectInfo != ESelectInfo::Direct)
				{
					// Direct changes come from RebuildRanking clearing and restoring the selection, so only user changes update the key.
					SelectedMemberKey.Reset();
					if (SelectedMember)
					{
						SelectedMemberKey.Emplace(FMemberKey{ SelectedMember->OwnerKey, SelectedMember->Name, SelectedMember->bIsRPC });
					}
					RebuildDetails();
				}
			}
		})
		.HeaderRow(Header);
}

void SNetReplicationHotspots::GetRowChildren(FNetReplicationHotspotPtr Row, TArray<FNetReplicationHotspotPtr>& Children, EPanel Panel) const
{
	if (!Row)
	{
		return;
	}
	for (const FNetReplicationHotspotPtr& Child : Row->Children)
	{
		if (Panel == PayloadPanel || VisibleRows.Contains(Child.Get()))
		{
			Children.Add(Child);
		}
	}
}

TSharedRef<ITableRow> SNetReplicationHotspots::GenerateRow(FNetReplicationHotspotPtr Row, const TSharedRef<STableViewBase>& Owner, EPanel Panel)
{
	return SNew(SNetReplicationHotspots_Private::SNetHotspotRow, Owner).Item(Row).Duration(Result.Duration)
		.RootBits(SelectedMember ? SelectedMember->Stats.TotalInclusive : 0).ShowFlames(Panel == PayloadPanel);
}

void SNetReplicationHotspots::SetSession(TSharedPtr<const TraceServices::IAnalysisSession> InSession)
{
	if (Session != InSession)
	{
		Session = MoveTemp(InSession);
		bQueryWasComplete = false;
		RequestRefresh();
	}
}

void SNetReplicationHotspots::SetActive(bool bInActive)
{
	bActive = bInActive;
}

void SNetReplicationHotspots::SetScope(const FNetReplicationHotspotQuery& InScope)
{
	if (Scope != InScope)
	{
		Scope = InScope;
		RequestRefresh();
	}
}

void SNetReplicationHotspots::SetSearchText(const FText& Text)
{
	SearchText = Text.ToString();
	RebuildRanking();
}

void SNetReplicationHotspots::RequestRefresh()
{
	if (Cancelled)
	{
		*Cancelled = true;
	}
	bRefreshRequested = true;
	Result = {};
	RebuildRanking();
}

void SNetReplicationHotspots::Tick(const FGeometry& AllottedGeometry, double InCurrentTime, float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	if (PendingResult.IsValid() && PendingResult.IsReady())
	{
		FNetReplicationHotspotResult Completed = PendingResult.Get();
		PendingResult = {};
		if (!*Cancelled)
		{
			Result = MoveTemp(Completed);
			RebuildRanking();
		}
	}
	if (bActive && Session && !Scope.ConnectionIndices.IsEmpty() && !PendingResult.IsValid())
	{
		// While analysis runs, re-query unselected scopes as packets arrive; the previous result stays visible until the new one is ready.
		if (!bQueryWasComplete && !bRefreshRequested)
		{
			const bool bCoversAllPackets = Scope.StartIndex >= Scope.EndIndex && !Scope.PacketRanges.IsSet();
			if (Session->IsAnalysisComplete())
			{
				bRefreshRequested = true;
			}
			else if (bCoversAllPackets && InCurrentTime - LastLiveCheckTime >= LiveRefreshIntervalSeconds)
			{
				LastLiveCheckTime = InCurrentTime;
				bRefreshRequested = GetScopeChangeCount() != QueriedChangeCount;
			}
		}
		if (bRefreshRequested)
		{
			bRefreshRequested = false;
			bQueryWasComplete = Session->IsAnalysisComplete();
			QueriedChangeCount = GetScopeChangeCount();
			LastLiveCheckTime = InCurrentTime;
			Cancelled = MakeShared<FThreadSafeBool>(false);

			PendingResult = Async(EAsyncExecution::ThreadPool,
				[AnalysisSession = Session, Query = Scope, Cancellation = Cancelled]
				()
				{
					return QueryReplicationHotspots(*AnalysisSession, Query, *Cancellation);
				});
		}
	}
}

bool SNetReplicationHotspots::HasNoReplicationData() const
{
	const bool bCoversAllPackets = Scope.StartIndex >= Scope.EndIndex && !Scope.PacketRanges.IsSet();
	return bQueryWasComplete && bCoversAllPackets && !bRefreshRequested && !PendingResult.IsValid() && Result.Roots.IsEmpty();
}

uint64 SNetReplicationHotspots::GetScopeChangeCount() const
{
	uint64 ChangeCount = 0;
	TraceServices::FAnalysisSessionReadScope ReadScope(*Session);
	if (const TraceServices::INetProfilerProvider* Provider = TraceServices::ReadNetProfilerProvider(*Session))
	{
		for (const uint32 ConnectionIndex : Scope.ConnectionIndices)
		{
			ChangeCount += Provider->GetPacketChangeCount(ConnectionIndex, Scope.Mode);
			ChangeCount += Provider->GetPacketContentEventChangeCount(ConnectionIndex, Scope.Mode);
		}
	}
	return ChangeCount;
}

void SNetReplicationHotspots::RebuildRanking()
{
	VisibleRows.Reset();
	TFunction<bool(const FNetReplicationHotspotPtr&, bool)> Filter = [this, &Filter](const FNetReplicationHotspotPtr& Row, bool bParentMatches)
	{
		const bool bMatches = bParentMatches || SearchText.IsEmpty() || Row->Name.Contains(SearchText) || Row->OwnerName.Contains(SearchText);
		bool bVisible = bMatches;
		for (const FNetReplicationHotspotPtr& Child : Row->Children)
		{
			bVisible |= Filter(Child, bMatches);
		}
		if (bVisible)
		{
			VisibleRows.Add(Row.Get());
		}
		return bVisible;
	};
	Items[OverviewPanel].Reset();
	for (const FNetReplicationHotspotPtr& Root : Result.Roots)
	{
		if (Filter(Root, false))
		{
			Items[OverviewPanel].Add(Root);
		}
	}
	SortItems(OverviewPanel);
	Tables[OverviewPanel]->ClearSelection();
	Tables[OverviewPanel]->RebuildList();
	for (const FNetReplicationHotspotPtr& Root : Items[OverviewPanel])
	{
		Tables[OverviewPanel]->SetItemExpansion(Root, bExpandOverview);
		for (const FNetReplicationHotspotPtr& Owner : Root->Children)
		{
			Tables[OverviewPanel]->SetItemExpansion(Owner, bExpandOverview);
			if (SelectedMemberKey.IsSet())
			{
				for (const FNetReplicationHotspotPtr& Member : Owner->Children)
				{
					if (VisibleRows.Contains(Member.Get()) && Member->OwnerKey == SelectedMemberKey->OwnerKey && Member->Name == SelectedMemberKey->Name && Member->bIsRPC == SelectedMemberKey->bIsRPC)
					{
						// Keep the restored selection visible when the rows are collapsed.
						Tables[OverviewPanel]->SetItemExpansion(Root, true);
						Tables[OverviewPanel]->SetItemExpansion(Owner, true);
						Tables[OverviewPanel]->SetSelection(Member);
					}
				}
			}
		}
	}
	RebuildDetails();
}

void SNetReplicationHotspots::RebuildDetails()
{
	Items[PayloadPanel].Reset();
	Tables[PayloadPanel]->ClearSelection();
	Tables[PayloadPanel]->ClearExpandedItems();
	const FNetReplicationHotspotPtr Root = MakeReplicationPayloadTree(SelectedMember);
	if (Root)
	{
		Items[PayloadPanel].Add(Root);
		TArray<FNetReplicationHotspotPtr> Pending{Root};
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			const FNetReplicationHotspotPtr Row = Pending[Index];
			Tables[PayloadPanel]->SetItemExpansion(Row, Row->bHasPayloadHotspot || Row == Root);
			Pending.Append(Row->Children);
		}
	}
	SortItems(PayloadPanel);
	Tables[PayloadPanel]->RebuildList();
}

TSharedPtr<SWidget> SNetReplicationHotspots::MakeContextMenu(EPanel Panel)
{
	FMenuBuilder MenuBuilder(true, nullptr);
	MenuBuilder.AddMenuEntry(LOCTEXT("ExpandAll", "Expand All"), LOCTEXT("ExpandAllHint", "Expands every row."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SNetReplicationHotspots::SetAllRowsExpanded, Panel, true)));
	MenuBuilder.AddMenuEntry(LOCTEXT("CollapseAll", "Collapse All"), LOCTEXT("CollapseAllHint", "Collapses every row."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &SNetReplicationHotspots::SetAllRowsExpanded, Panel, false)));
	return MenuBuilder.MakeWidget();
}

void SNetReplicationHotspots::SetAllRowsExpanded(EPanel Panel, bool bExpanded)
{
	if (Panel == OverviewPanel)
	{
		bExpandOverview = bExpanded;
	}
	Tables[Panel]->ClearExpandedItems();
	if (bExpanded)
	{
		TArray<FNetReplicationHotspotPtr> Pending = Items[Panel];
		for (int32 Index = 0; Index < Pending.Num(); ++Index)
		{
			Tables[Panel]->SetItemExpansion(Pending[Index], true);
			Pending.Append(Pending[Index]->Children);
		}
	}
	Tables[Panel]->RequestTreeRefresh();
}

void SNetReplicationHotspots::SortItems(EPanel Panel)
{
	const uint64 RootBits = SelectedMember ? SelectedMember->Stats.TotalInclusive : 0;
	TFunction<void(TArray<FNetReplicationHotspotPtr>&)> Sort = [this, Panel, RootBits, &Sort](TArray<FNetReplicationHotspotPtr>& Rows)
	{
		Rows.Sort(
			[this, Panel, RootBits]
			(const FNetReplicationHotspotPtr& Left, const FNetReplicationHotspotPtr& Right)
			{
				const FName Column = SortColumns[Panel];
				const double LeftValue = SNetReplicationHotspots_Private::GetHotspotValue(*Left, Column, Result.Duration, RootBits);
				const double RightValue = SNetReplicationHotspots_Private::GetHotspotValue(*Right, Column, Result.Duration, RootBits);
				int32 Compare = Left->Name.Compare(Right->Name);
				if (Column != HotspotColumn::Name && LeftValue != RightValue)
				{
					Compare = LeftValue < RightValue ? -1 : 1;
				}
				return SortModes[Panel] == EColumnSortMode::Ascending ? Compare < 0 : Compare > 0;
			});
		for (const FNetReplicationHotspotPtr& Row : Rows)
		{
			Sort(Row->Children);
		}
	};
	Sort(Items[Panel]);
}

void SNetReplicationHotspots::SortByColumn(EColumnSortPriority::Type Priority, const FName& Column, EColumnSortMode::Type Mode, EPanel Panel)
{
	SortColumns[Panel] = Column;
	SortModes[Panel] = Mode;
	SortItems(Panel);
	Tables[Panel]->RebuildList();
}

FText SNetReplicationHotspots::GetSummary() const
{
	if (!Session)
	{
		return LOCTEXT("NoSession", "Open a trace with replicated property or RPC content events.");
	}
	if (Scope.ConnectionIndices.IsEmpty())
	{
		return LOCTEXT("SelectConnection", "Select a game instance and connection to inspect replicated properties and RPCs.");
	}
	if ((PendingResult.IsValid() || bRefreshRequested) && Result.Roots.IsEmpty())
	{
		return LOCTEXT("LoadingSelection", "Aggregating properties and RPCs in the selected scope…");
	}
	if (Result.Roots.IsEmpty())
	{
		return LOCTEXT("NoSelectedMembers", "No recognized properties or RPCs in the selected scope. Replication Breakdown needs Iris replication captured at property detail level. Use Group By to switch to another view.");
	}
	return FText::Format(LOCTEXT("SelectionSummary", "{0} selected {0}|plural(one=connection,other=connections) | {1} | {2} {2}|plural(one=packet,other=packets) | {3} s"),
		FText::AsNumber(Scope.ConnectionIndices.Num()), Scope.Mode == TraceServices::ENetProfilerConnectionMode::Incoming ? LOCTEXT("Received", "Received") : LOCTEXT("Sent", "Sent"),
		FText::AsNumber(Result.PacketCount), FText::AsNumber(Result.Duration));
}

} // namespace UE::Insights::NetworkingProfiler

#undef LOCTEXT_NAMESPACE
