// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SnapshotMetrics.h"

// TraceServices
#include "Common/ProviderLock.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/ObjectProvider.h"

// TraceInsights
#include "Insights/Metrics/ViewModels/MetricsTable.h"
#include "Insights/Metrics/Widgets/SMetricsCollectionView.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectGroupingFlat.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectReferencesModel.h"

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler::SnapshotMetrics"

namespace UE::Insights::ObjectProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

bool GetSnapshotMetricsInput(const TraceServices::IAnalysisSession& Session, uint32 SnapshotId, Metrics::FMetricsViewInput& OutInput)
{
	using Metrics::EMetricFormat;
	using Metrics::FExtraMetric;

	const TraceServices::IObjectProvider* ObjectProvider = TraceServices::ReadObjectProvider(Session);
	if (!ObjectProvider)
	{
		return false;
	}

	TraceServices::FProviderReadScopeLock ProviderReadScope(*ObjectProvider);
	const TraceServices::IObjectSnapshot* Snapshot = ObjectProvider->GetSnapshot(SnapshotId);
	if (!Snapshot)
	{
		return false;
	}

	OutInput.CollectionId = Snapshot->GetMetricsCollectionId();

	const uint64 EstimatedSystemBytes = Snapshot->GetSystemMemoryBytesSum();
	const uint64 EstimatedVideoBytes = Snapshot->GetVideoMemoryBytesSum();

	OutInput.ExtraMetrics.Add(FExtraMetric{ TEXT("Snapshot.ObjectCount"), double(Snapshot->GetObjectCount()), EMetricFormat::Count });
	OutInput.ExtraMetrics.Add(FExtraMetric{ TEXT("Snapshot.CaptureSeconds"), Snapshot->GetEndTime() - Snapshot->GetStartTime(), EMetricFormat::Seconds });
	OutInput.ExtraMetrics.Add(FExtraMetric{ TEXT("Snapshot.EstimatedSystem"), double(EstimatedSystemBytes), EMetricFormat::Bytes });
	OutInput.ExtraMetrics.Add(FExtraMetric{ TEXT("Snapshot.EstimatedVideo"), double(EstimatedVideoBytes), EMetricFormat::Bytes });
	OutInput.ExtraMetrics.Add(FExtraMetric{ TEXT("Snapshot.EstimatedTotal"), double(EstimatedSystemBytes + EstimatedVideoBytes), EMetricFormat::Bytes });
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* SnapshotViewMetricNames::GetUsedContentSubGroupName(ObjectOwnership::EUsedContentSubGroup SubGroup)
{
	switch (SubGroup)
	{
	case ObjectOwnership::EUsedContentSubGroup::Freed: return ProjectUsedFreed;
	case ObjectOwnership::EUsedContentSubGroup::StillLoaded: return ProjectUsedStillLoaded;
	case ObjectOwnership::EUsedContentSubGroup::FreedNotInEditor: return ProjectUsedFreedNotInEditor;
	case ObjectOwnership::EUsedContentSubGroup::None: return nullptr;
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddSnapshotViewMetrics(const FSnapshotViewSummary& Summary, bool bHideExternalApplied, const IAssetInfoProvider* AssetInfoProvider, const FText& HowToCaptureReferencesText,
	TArray<Metrics::FExtraMetric>& OutMetrics)
{
	using Metrics::EMetricFormat;
	using Metrics::FExtraMetric;
	using TraceServices::EObjectLiveness;
	namespace Names = SnapshotViewMetricNames;

	const auto AddBytes = [&OutMetrics](const TCHAR* Name, uint64 Bytes, const FText& GroupLabel, const FText& Label, const FText& ToolTip)
	{
		FExtraMetric& Metric = OutMetrics.Emplace_GetRef();
		Metric.Name = Name;
		Metric.Value = double(Bytes);
		Metric.Format = EMetricFormat::Bytes;
		Metric.GroupLabel = GroupLabel;
		Metric.Label = Label;
		Metric.ToolTip = ToolTip;
	};

	const bool bTableShowsProjectGroups = Summary.bHasPackageOwnership && bHideExternalApplied;

	if (Summary.bHasPackageOwnership)
	{
		const FText ProjectLabel = LOCTEXT("YourProject", "Your Project");
		if (bTableShowsProjectGroups)
		{
			const FText GroupLabel = LOCTEXT("ShownInTableGroup", "Shown in the Table");
			const FUsedContentGroupText GroupText = FUsedContentGroupText::Get(AssetInfoProvider);
			const uint64 UsedBytes = Summary.UsedContent.GroupBytes;
			// The table builds the group only when something qualifies.
			const bool bHasUsedContentRows = UsedBytes > 0;
			AddBytes(Names::ProjectTotal, Summary.OwnedBytes + UsedBytes, GroupLabel, ProjectLabel,
				bHasUsedContentRows
					? FText::Format(LOCTEXT("ProjectTotalWithUsedContent_TT", "Your project's packages and \"{0}\": what the table shows with Hide External on. Search and the other filters can make it show less."), GroupText.Name)
					: LOCTEXT("ProjectTotal_TT", "Your project's packages: what the table shows with Hide External on. Search and the other filters can make it show less."));
			if (bHasUsedContentRows)
			{
				AddBytes(Names::ProjectUsedContent, UsedBytes, GroupLabel, GroupText.Name, GroupText.Description);
				for (int32 Index = 0; Index < ObjectOwnership::NumUsedContentSubGroups; ++Index)
				{
					// The table shows only the sub-groups that have rows.
					if (Summary.UsedContent.SubGroupBytes[Index] > 0)
					{
						AddBytes(Names::GetUsedContentSubGroupName(ObjectOwnership::EUsedContentSubGroup(Index)), Summary.UsedContent.SubGroupBytes[Index], GroupLabel, GroupText.SubGroupNames[Index],
							FText::Format(LOCTEXT("SubGroup_TT", "{0}: {1}\nPart of \"{2}\"."), GroupText.SubGroupNames[Index], GroupText.SubGroupDescriptions[Index], GroupText.Name));
					}
				}
			}
			AddBytes(Names::ProjectOther, Summary.OtherBytes - UsedBytes, GroupLabel, LOCTEXT("OtherHidden", "Other Packages (Hidden)"),
				LOCTEXT("OtherHidden_TT", "Objects in packages outside your project, such as game, engine and code packages, that Hide External hides. Turning it off shows much less than this, because Hide objects with No Referencing Actors, on by default, hides most of them too."));
			AddBytes(Names::ProjectTemporary, Summary.RuntimeBytes, GroupLabel, LOCTEXT("TemporaryHidden", "Temporary Packages (Hidden)"),
				LOCTEXT("TemporaryHidden_TT", "Objects in the engine's temporary packages (/Engine/Transient, /Transient, /Temp, /Memory), which Hide External hides."));
		}
		else
		{
			const FText GroupLabel = LOCTEXT("PackagesGroup", "Packages");
			AddBytes(Names::ProjectTotal, Summary.OwnedBytes, GroupLabel, ProjectLabel,
				LOCTEXT("ProjectTotalShown_TT", "Objects in your project's packages. Objects created at runtime inside a level, such as spawned actors, count toward that level's package."));
			AddBytes(Names::ProjectOther, Summary.OtherBytes, GroupLabel, LOCTEXT("OtherPackages", "Other Packages"),
				LOCTEXT("OtherPackages_TT", "Objects in packages outside your project, such as game, engine and code packages."));
			AddBytes(Names::ProjectTemporary, Summary.RuntimeBytes, GroupLabel, LOCTEXT("TemporaryPackages", "Temporary Packages"),
				LOCTEXT("TemporaryPackages_TT", "Objects in the engine's temporary packages (/Engine/Transient, /Transient, /Temp, /Memory): objects the game creates for itself, such as the engine and game instance objects. Your gameplay can create some of them too."));
		}
	}

	const FText WholeSnapshot = LOCTEXT("WholeSnapshotGroup", "Whole Snapshot");
	const TArray<EObjectLiveness> ShowOnlyLivenesses = Summary.bHasReferences ? ObjectOwnership::GetShowOnlyLivenesses(Summary.bHasContentRule) : TArray<EObjectLiveness>();
	const auto AddLiveness = [&AddBytes, &WholeSnapshot, &ShowOnlyLivenesses, AssetInfoProvider](const TCHAR* Name, EObjectLiveness Liveness, uint64 Bytes)
	{
		const FText Description = GetLivenessDescription(AssetInfoProvider, Liveness);
		AddBytes(Name, Bytes, WholeSnapshot, GetLivenessDisplayName(AssetInfoProvider, Liveness),
			ShowOnlyLivenesses.Contains(Liveness) ? FText::Format(LOCTEXT("LivenessShowOnly_TT", "{0}\nShow Only in the Filters menu lists these objects."), Description) : Description);
	};
	AddLiveness(Names::LivenessEngineStartup, EObjectLiveness::Permanent, Summary.PermanentBytes);
	if (!Summary.bHasReferences)
	{
		FExtraMetric& Metric = OutMetrics.Emplace_GetRef();
		Metric.Name = Names::LivenessReferences;
		Metric.Format = EMetricFormat::Text;
		Metric.Label = LOCTEXT("RuntimeReferences", "Runtime References");
		Metric.TextValue = LOCTEXT("ReferencesNotTraced", "Not traced").ToString();
		Metric.ToolTip = HowToCaptureReferencesText;
		Metric.GroupLabel = WholeSnapshot;
		return;
	}
	if (!Summary.bIsLivenessSupported)
	{
		FExtraMetric& Metric = OutMetrics.Emplace_GetRef();
		Metric.Name = Names::LivenessReferences;
		Metric.Format = EMetricFormat::Text;
		Metric.Label = LOCTEXT("RuntimeReferences", "Runtime References");
		Metric.TextValue = LOCTEXT("LivenessEditorCapture", "Editor capture: no liveness").ToString();
		Metric.ToolTip = LOCTEXT("LivenessEditorCapture_TT", "Liveness and what-if model a cooked game. An editor keeps other objects alive, such as standalone assets and external packages, so take the snapshot on a game or client.");
		Metric.GroupLabel = WholeSnapshot;
		return;
	}
	// Over the whole snapshot, the content buckets would count rows the table hides.
	if (!bTableShowsProjectGroups)
	{
		if (Summary.bHasContentRule)
		{
			AddLiveness(Names::LivenessContent, EObjectLiveness::Content, Summary.LivenessBytes[int32(EObjectLiveness::Content)]);
			AddLiveness(Names::LivenessHeldOnlyByContent, EObjectLiveness::HeldOnlyByContent, Summary.LivenessBytes[int32(EObjectLiveness::HeldOnlyByContent)]);
			AddLiveness(Names::LivenessHeldAnyway, EObjectLiveness::HeldAnyway, Summary.LivenessBytes[int32(EObjectLiveness::HeldAnyway)]);
		}
		else
		{
			AddLiveness(Names::LivenessReachable, EObjectLiveness::Reachable, Summary.LivenessBytes[int32(EObjectLiveness::Reachable)]);
		}
	}
	AddLiveness(Names::LivenessPendingGC, EObjectLiveness::PendingGC, Summary.LivenessBytes[int32(EObjectLiveness::PendingGC)]);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
