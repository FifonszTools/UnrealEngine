// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"

// TraceServices
#include "TraceServices/Model/ObjectContentRule.h"

// TraceInsights
#include "Insights/ObjectProfiler/Common/ObjectOwnership.h"

namespace TraceServices
{
	class IAnalysisSession;
}

namespace UE::Insights::Metrics
{
	struct FExtraMetric;
	struct FMetricsViewInput;
}

namespace UE::Insights::ObjectProfiler
{

class IAssetInfoProvider;

/** The metrics the object table adds in simplified mode, besides the snapshot's own Snapshot.* values. */
namespace SnapshotViewMetricNames
{
	inline const TCHAR* const ProjectTotal = TEXT("Project.Total");
	inline const TCHAR* const ProjectUsedContent = TEXT("Project.UsedContent");
	inline const TCHAR* const ProjectUsedFreed = TEXT("Project.UsedFreed");
	inline const TCHAR* const ProjectUsedStillLoaded = TEXT("Project.UsedStillLoaded");
	inline const TCHAR* const ProjectUsedFreedNotInEditor = TEXT("Project.UsedFreedNotInEditor");
	inline const TCHAR* const ProjectOther = TEXT("Project.Other");
	inline const TCHAR* const ProjectTemporary = TEXT("Project.Temporary");
	inline const TCHAR* const LivenessEngineStartup = TEXT("Liveness.EngineStartup");
	inline const TCHAR* const LivenessContent = TEXT("Liveness.Content");
	inline const TCHAR* const LivenessHeldOnlyByContent = TEXT("Liveness.HeldOnlyByContent");
	inline const TCHAR* const LivenessHeldAnyway = TEXT("Liveness.HeldAnyway");
	inline const TCHAR* const LivenessReachable = TEXT("Liveness.Reachable");
	inline const TCHAR* const LivenessPendingGC = TEXT("Liveness.PendingGC");
	inline const TCHAR* const LivenessReferences = TEXT("Liveness.References");

	/** The Project row of a used-content sub-group, or null for None. */
	const TCHAR* GetUsedContentSubGroupName(ObjectOwnership::EUsedContentSubGroup SubGroup);
}

/** What the simplified view's Metrics panel shows about the table, computed while the table resyncs. */
struct FSnapshotViewSummary
{
	/** Ownership came from package mount points: the Project rows, from ObjectOwnership::ClassifyObjects. */
	bool bHasPackageOwnership = false;
	uint64 OwnedBytes = 0;
	uint64 OtherBytes = 0;
	uint64 RuntimeBytes = 0;
	/** Zero unless Hide External can keep the used-content group (SObjectTableTreeView::DoesHideExternalKeepUsedContent). */
	ObjectOwnership::FUsedContentSummary UsedContent;

	/** The permanent pool, which garbage collection never frees. Needs no references. */
	uint64 PermanentBytes = 0;

	bool bHasReferences = false;
	/** False for an editor capture, whose liveness isn't modelled (TraceServices::IsLivenessSupported). */
	bool bIsLivenessSupported = true;
	bool bHasContentRule = false;
	/** With references: the whole snapshot's exclusive bytes per liveness. */
	uint64 LivenessBytes[int32(TraceServices::EObjectLiveness::Count)] = {};
};

/** Adds the simplified view's metrics for a summary: the Project rows in the scope the table shows, and the whole snapshot's liveness. */
void AddSnapshotViewMetrics(const FSnapshotViewSummary& Summary, bool bHideExternalApplied, const IAssetInfoProvider* AssetInfoProvider, const FText& HowToCaptureReferencesText,
	TArray<Metrics::FExtraMetric>& OutMetrics);

/**
 * Gets what the metrics view shows for a snapshot: the metrics collection taken with it, plus Snapshot.* values computed
 * from its objects. Returns false if the session has no such snapshot.
 */
bool GetSnapshotMetricsInput(const TraceServices::IAnalysisSession& Session, uint32 SnapshotId, Metrics::FMetricsViewInput& OutInput);

} // namespace UE::Insights::ObjectProfiler
