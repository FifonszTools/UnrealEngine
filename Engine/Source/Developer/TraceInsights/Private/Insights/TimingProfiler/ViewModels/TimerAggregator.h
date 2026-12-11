// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "ProfilingDebugging/MiscTrace.h" // for ETraceFrameType

// TraceServices
#include "TraceServices/Containers/Tables.h"
#include "TraceServices/Model/TimingProfiler.h"

// TraceInsights
#include "Insights/TimingProfiler/ViewModels/StatsAggregator.h"

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE::Insights::TimingProfiler
{

class FVerseCallSiteTable;

////////////////////////////////////////////////////////////////////////////////////////////////////

enum class ETimerAggregationMode
{
	Instance,
	GameFrame,
	RenderingFrame,

	Count
};

////////////////////////////////////////////////////////////////////////////////////////////////////

/** What the status bar of a view showing aggregated stats reports, in the order the cases are tested. */
enum class EStatusBarState
{
	/** The displayed stats describe what was asked for; there is nothing to report. */
	None,

	/** The current mode aggregates per frame, but the analysis session has no frames of that type. */
	NoFramesInTrace,

	/** There is nothing to aggregate, because the view has no valid input selected. */
	NoSelection,

	/** The aggregated time interval contains no frames of the type the current mode aggregates. */
	NoFramesInSelection,
};

////////////////////////////////////////////////////////////////////////////////////////////////////

class FFrameStatsAggregator;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Helper functions shared by the aggregators that aggregate per frame, and by the views showing their results. */
struct FAggregatorUtils
{
	/**
	 * @param InAggregationMode - The value to get the text for.
	 *
	 * @return text representation of the specified ETimerAggregationMode value.
	 */
	static FText ToText(const ETimerAggregationMode InAggregationMode);

	/**
	 * @param InAggregationMode - The value to get the frame type for.
	 *
	 * @return the type of frames the specified mode aggregates over; TraceFrameType_Count means the
	 *         stats are aggregated per event instance, not per frame.
	 */
	static ETraceFrameType ToTraceFrameType(const ETimerAggregationMode InAggregationMode);

	/** @return true if the specified mode aggregates per frame, so it needs frames to produce any stats. */
	static bool NeedsFrames(const ETimerAggregationMode InAggregationMode)
	{
		return ToTraceFrameType(InAggregationMode) != ETraceFrameType::TraceFrameType_Count;
	}

	/**
	 * Determines what the status bar of a view showing aggregated stats reports. It is the single place
	 * defining which case wins when more than one applies.
	 *
	 * @param InAggregator     - The aggregator producing the displayed stats.
	 * @param bHasNoValidInput - Whether the view has nothing selected to aggregate. What makes the input
	 *                           valid is up to the view (a time range, a time range and a timer, ...).
	 *
	 * @return the state to report, EStatusBarState::None if there is nothing to report.
	 */
	static EStatusBarState GetStatusBarState(const FFrameStatsAggregator& InAggregator, const bool bHasNoValidInput);

	/**
	 * @param InStatusBarState   - The state to get the message for.
	 * @param InAggregationMode  - The mode the stats were aggregated with.
	 * @param InNoSelectionText  - The message to report for EStatusBarState::NoSelection, which is up to
	 *                             the view, as only it knows what it expects to be selected.
	 *
	 * @return the message the status bar reports, empty if there is nothing to report.
	 */
	static FText GetStatusBarText(const EStatusBarState InStatusBarState, const ETimerAggregationMode InAggregationMode, const FText& InNoSelectionText);

	/** @return the message explaining the reported state in more detail, empty if there is nothing to explain. */
	static FText GetStatusBarTooltipText(const EStatusBarState InStatusBarState, const ETimerAggregationMode InAggregationMode);

	/** @return true if the status bar reporting the specified state should be visible. */
	static bool ShouldShowStatusBar(const EStatusBarState InStatusBarState, const bool bIsAggregationRunning);
};

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Base for the aggregators that, depending on their ETimerAggregationMode, aggregate stats per frame. */
class FFrameStatsAggregator : public FStatsAggregator
{
public:
	explicit FFrameStatsAggregator(const FString InLogName) : FStatsAggregator(InLogName) {}
	virtual ~FFrameStatsAggregator() = default;

	/** @return true if the current mode aggregates per frame, so it needs frames to produce any stats. */
	bool NeedsFrames() const { return FAggregatorUtils::NeedsFrames(AggregationMode); }

	/**
	 * The number of frames available in the analysis session, for the frame type of the current mode.
	 * It is read once, when an aggregation starts.
	 * @return unset if the current mode does not aggregate per frame, or if no aggregation started for it yet.
	 */
	TOptional<uint64> GetTotalAvailableFrameCount() const { return TotalAvailableFrameCount; }

	/**
	 * The number of frames intersecting the aggregated time interval that the last completed aggregation
	 * was computed over.
	 * @return unset if no completed aggregation is displayed, or if it did not aggregate per frame.
	 */
	TOptional<uint32> GetAggregatedFrameCount() const { return AggregatedFrameCount; }

	/** @return true if the current mode aggregates per frame but the analysis session has no frames of that type. */
	bool HasNoAvailableFrames() const { return TotalAvailableFrameCount.IsSet() && TotalAvailableFrameCount.GetValue() == 0; }

	/** @return true if the last completed aggregation aggregated per frame but its time interval contained none. */
	bool HasNoAggregatedFrames() const { return AggregatedFrameCount.IsSet() && AggregatedFrameCount.GetValue() == 0; }

	ETimerAggregationMode GetAggregationMode() const { return AggregationMode; }
	void SetAggregationMode(ETimerAggregationMode InAggregationMode);

protected:
	virtual void OnStartAggregation(TSharedPtr<const TraceServices::IAnalysisSession> InSession) override;
	virtual void OnReset() override;

	// The number of frames the aggregation that just completed was computed over. A derived aggregator
	// reports it from OnFinishAggregation, where its worker is still alive to be asked for it.
	void SetAggregatedFrameCount(const TOptional<uint32> InAggregatedFrameCount) { AggregatedFrameCount = InAggregatedFrameCount; }

private:
	ETimerAggregationMode AggregationMode = ETimerAggregationMode::Instance;

	TOptional<uint64> TotalAvailableFrameCount;
	TOptional<uint32> AggregatedFrameCount;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

class FTimerAggregator : public FFrameStatsAggregator
{
public:
	FTimerAggregator() : FFrameStatsAggregator(TEXT("Timers")) {}
	virtual ~FTimerAggregator() = default;

	const TraceServices::ITable<TraceServices::FTimingProfilerAggregatedStats>* GetResultTable() const;
	/** The Verse native call sites of the aggregated interval; null when the Verse track isn't aggregated. */
	const FVerseCallSiteTable* GetResultVerseCallSites() const;
	void ResetResults();

protected:
	virtual IStatsAggregationWorker* CreateWorker(TSharedPtr<const TraceServices::IAnalysisSession> InSession) override;
	virtual void OnFinishAggregation() override;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler
