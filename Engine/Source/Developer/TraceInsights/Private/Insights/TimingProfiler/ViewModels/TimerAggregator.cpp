// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TimerAggregator.h"

// TraceServices
#include "Common/ProviderLock.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"
#include "TraceServices/Model/StackSamples.h"

// TraceInsights
#include "Insights/TimingProfiler/TimingProfilerManager.h"
#include "Insights/TimingProfiler/ViewModels/ThreadTimingSharedState.h"
#include "Insights/TimingProfiler/ViewModels/VerseCallSites.h"
#include "Insights/TimingProfiler/Widgets/STimingProfilerWindow.h"
#include "Insights/Widgets/STimingView.h"

#define LOCTEXT_NAMESPACE "UE::Insights::TimingProfiler::TimerAggregator"

namespace UE::Insights::TimingProfiler
{

struct FTimerAggregationParams
{
	double StartTime = 0.0;
	double EndTime = -1.0;

	TSet<uint32> GpuQueues;
	bool bIncludeOldGpu1 = false;
	bool bIncludeOldGpu2 = false;

	bool bIncludeVerseSampling = false;

	TSet<uint32> CpuThreads;  // [Thread Id]
	TSet<uint32> CpuSamplingThreads; // [System Thread Id]

	ETimerAggregationMode AggregationMode = ETimerAggregationMode::Instance;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
// FTimerAggregationWorker
////////////////////////////////////////////////////////////////////////////////////////////////////

class FTimerAggregationWorker : public IStatsAggregationWorker
{
public:
	FTimerAggregationWorker(TSharedPtr<const TraceServices::IAnalysisSession> InSession, const FTimerAggregationParams& InParams)
		: Session(InSession)
		, StartTime(InParams.StartTime)
		, EndTime(InParams.EndTime)
		, GpuQueues(InParams.GpuQueues)
		, bIncludeOldGpu1(InParams.bIncludeOldGpu1)
		, bIncludeOldGpu2(InParams.bIncludeOldGpu2)
		, bIncludeVerseSampling(InParams.bIncludeVerseSampling)
		, CpuThreads(InParams.CpuThreads)
		, CpuSamplingThreads(InParams.CpuSamplingThreads)
		, AggregationMode(InParams.AggregationMode)
	{
	}

	virtual ~FTimerAggregationWorker()
	{
	}

	virtual void DoWork(TSharedPtr<TraceServices::FCancellationToken> CancellationToken) override;

	const TraceServices::ITable<TraceServices::FTimingProfilerAggregatedStats>* GetResultTable() const
	{
		return ResultAggregation.IsValid() ? &ResultAggregation->GetTable() : nullptr;
	}

	const FVerseCallSiteTable* GetResultVerseCallSites() const
	{
		return ResultVerseCallSites.GetPtrOrNull();
	}

	void ResetResults()
	{
		ResultAggregation.Reset();
		ResultVerseCallSites.Reset();
	}

	TOptional<uint32> GetAggregatedFrameCount() const
	{
		return AggregatedFrameCount;
	}

private:
	TSharedPtr<const TraceServices::IAnalysisSession> Session;
	double StartTime;
	double EndTime;
	TSet<uint32> GpuQueues;
	bool bIncludeOldGpu1;
	bool bIncludeOldGpu2;
	bool bIncludeVerseSampling;
	TSet<uint32> CpuThreads; // [Thread Id]
	TSet<uint32> CpuSamplingThreads; // [System Thread Id]
	ETimerAggregationMode AggregationMode;
	TOptional<uint32> AggregatedFrameCount; // only set when aggregating per frame
	TUniquePtr<TraceServices::ITimingProfilerAggregation> ResultAggregation;
	TOptional<FVerseCallSiteTable> ResultVerseCallSites;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

void FTimerAggregationWorker::DoWork(TSharedPtr<TraceServices::FCancellationToken> CancellationToken)
{
	if (!Session.IsValid())
	{
		return;
	}

	const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = TraceServices::ReadTimingProfilerProvider(*Session.Get());
	if (!TimingProfilerProvider)
	{
		return;
	}

	TraceServices::FCreateAggregationParams Params;
	Params.IntervalStart = StartTime;
	Params.IntervalEnd = EndTime;
	Params.GpuQueueFilter = [this](uint32 QueueId) { return GpuQueues.Contains(QueueId); };
	Params.bIncludeOldGpu1 = bIncludeOldGpu1;
	Params.bIncludeOldGpu2 = bIncludeOldGpu2;
	Params.bIncludeVerseSampling = bIncludeVerseSampling;
	Params.CpuThreadFilter = [this](uint32 ThreadId) { return CpuThreads.Contains(ThreadId); };
	Params.FrameType = FAggregatorUtils::ToTraceFrameType(AggregationMode);
	Params.CancellationToken = CancellationToken;

	bool bHasCpuSamplingTimelines = false;
	if (CpuSamplingThreads.Num() > 0)
	{
		const TraceServices::IStackSamplesProvider* StackSamplesProvider = TraceServices::ReadStackSamplesProvider(*Session.Get());
		if (StackSamplesProvider)
		{
			TraceServices::FProviderReadScopeLock _(*StackSamplesProvider);
			for (uint32 SystemThreadId : CpuSamplingThreads)
			{
				const TraceServices::FStackSampleTimeline* Timeline = StackSamplesProvider->GetTimeline(SystemThreadId);
				if (Timeline)
				{
					Params.CustomTimelines.Add(Timeline);
					bHasCpuSamplingTimelines = true;
				}
			}
			// Aggregation needs to execute under the read locks of both Session and StackSamplesProvider.
			if (bHasCpuSamplingTimelines)
			{
				TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
				ResultAggregation = TimingProfilerProvider->CreateTimerAggregation(Params);
			}
		}
	}
	if (!bHasCpuSamplingTimelines)
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
		ResultAggregation = TimingProfilerProvider->CreateTimerAggregation(Params);
	}

	// An unset frame count means the stats were not aggregated per frame.
	if (ResultAggregation.IsValid())
	{
		AggregatedFrameCount = ResultAggregation->GetFrameCount();
	}

	if (bIncludeVerseSampling && !CancellationToken->ShouldCancel())
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
		ResultVerseCallSites.Emplace(FVerseCallSiteTable::Build(*TimingProfilerProvider, StartTime, EndTime));
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FFrameStatsAggregator
////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameStatsAggregator::SetAggregationMode(ETimerAggregationMode InAggregationMode)
{
	if (InAggregationMode == AggregationMode)
	{
		return;
	}

	AggregationMode = InAggregationMode;

	// The frame counts were read for the previous mode, so they say nothing about the new one.
	TotalAvailableFrameCount.Reset();
	AggregatedFrameCount.Reset();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameStatsAggregator::OnStartAggregation(TSharedPtr<const TraceServices::IAnalysisSession> InSession)
{
	// The results of the previous aggregation no longer describe what is about to be displayed.
	AggregatedFrameCount.Reset();

	// The total number of frames does not depend on the aggregated interval, so it is read here, once per aggregation.
	TotalAvailableFrameCount.Reset();
	const ETraceFrameType FrameType = FAggregatorUtils::ToTraceFrameType(AggregationMode);
	if (InSession.IsValid() && FrameType != ETraceFrameType::TraceFrameType_Count)
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(*InSession.Get());

		const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(*InSession.Get());
		TotalAvailableFrameCount = FrameProvider.GetFrameCount(FrameType);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FFrameStatsAggregator::OnReset()
{
	TotalAvailableFrameCount.Reset();
	AggregatedFrameCount.Reset();
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FTimerAggregator
////////////////////////////////////////////////////////////////////////////////////////////////////

IStatsAggregationWorker* FTimerAggregator::CreateWorker(TSharedPtr<const TraceServices::IAnalysisSession> InSession)
{
	FTimerAggregationParams Params;

	Params.StartTime = GetIntervalStartTime();
	Params.EndTime = GetIntervalEndTime();
	Params.AggregationMode = GetAggregationMode();

	TSharedPtr<STimingProfilerWindow> Wnd = FTimingProfilerManager::Get()->GetProfilerWindow();
	if (Wnd.IsValid())
	{
		TSharedPtr<STimingView> TimingView = Wnd->GetTimingView();
		if (TimingView.IsValid())
		{
			TSharedPtr<FThreadTimingSharedState> ThreadTimingSharedState = TimingView->GetThreadTimingSharedState();
			if (ThreadTimingSharedState.IsValid())
			{
				ThreadTimingSharedState->GetVisibleGpuQueues(Params.GpuQueues);
				Params.bIncludeOldGpu1 = ThreadTimingSharedState->IsOldGpu1TrackVisible();
				Params.bIncludeOldGpu2 = ThreadTimingSharedState->IsOldGpu2TrackVisible();
				Params.bIncludeVerseSampling = ThreadTimingSharedState->IsVerseSamplingTrackVisible();
				ThreadTimingSharedState->GetVisibleCpuThreads(Params.CpuThreads);
				ThreadTimingSharedState->GetVisibleCpuSamplingThreads(Params.CpuSamplingThreads);
			}
		}
	}

	return new FTimerAggregationWorker(InSession, Params);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TraceServices::ITable<TraceServices::FTimingProfilerAggregatedStats>* FTimerAggregator::GetResultTable() const
{
	// It can only be called from OnFinishedCallback.
	check(IsFinished());

	FTimerAggregationWorker* Worker = (FTimerAggregationWorker*)GetWorker();
	check(Worker != nullptr);

	return Worker->GetResultTable();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FVerseCallSiteTable* FTimerAggregator::GetResultVerseCallSites() const
{
	// It can only be called from OnFinishedCallback.
	check(IsFinished());

	FTimerAggregationWorker* Worker = (FTimerAggregationWorker*)GetWorker();
	check(Worker != nullptr);

	return Worker->GetResultVerseCallSites();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FTimerAggregator::ResetResults()
{
	// It can only be called from OnFinishedCallback.
	check(IsFinished());

	FTimerAggregationWorker* Worker = (FTimerAggregationWorker*)GetWorker();
	check(Worker != nullptr);

	Worker->ResetResults();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FTimerAggregator::OnFinishAggregation()
{
	FTimerAggregationWorker* Worker = (FTimerAggregationWorker*)GetWorker();
	check(Worker != nullptr);

	// The worker is destroyed as soon as the aggregation is reaped, so the count is copied out here.
	SetAggregatedFrameCount(Worker->GetAggregatedFrameCount());
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FAggregatorUtils
////////////////////////////////////////////////////////////////////////////////////////////////////

FText FAggregatorUtils::ToText(const ETimerAggregationMode InAggregationMode)
{
	static_assert(static_cast<int32>(ETimerAggregationMode::Count) == 3, "Not all cases are handled in switch below!?");
	switch (InAggregationMode)
	{
		case ETimerAggregationMode::Instance:		return LOCTEXT("InstanceMode", "Instance");
		case ETimerAggregationMode::GameFrame:		return LOCTEXT("GameFrameMode", "Game Frame");
		case ETimerAggregationMode::RenderingFrame:	return LOCTEXT("RenderingFrameMode", "Rendering Frame");
		default:									return FText();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ETraceFrameType FAggregatorUtils::ToTraceFrameType(const ETimerAggregationMode InAggregationMode)
{
	static_assert(static_cast<int32>(ETimerAggregationMode::Count) == 3, "Not all cases are handled in switch below!?");
	switch (InAggregationMode)
	{
		case ETimerAggregationMode::GameFrame:		return ETraceFrameType::TraceFrameType_Game;
		case ETimerAggregationMode::RenderingFrame:	return ETraceFrameType::TraceFrameType_Rendering;
		default:									return ETraceFrameType::TraceFrameType_Count;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

EStatusBarState FAggregatorUtils::GetStatusBarState(const FFrameStatsAggregator& InAggregator, const bool bHasNoValidInput)
{
	// A trace with no frames at all is reported first, as it explains the empty stats whatever is selected.
	if (InAggregator.HasNoAvailableFrames())
	{
		return EStatusBarState::NoFramesInTrace;
	}

	if (bHasNoValidInput)
	{
		return EStatusBarState::NoSelection;
	}

	if (InAggregator.HasNoAggregatedFrames())
	{
		return EStatusBarState::NoFramesInSelection;
	}

	return EStatusBarState::None;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText FAggregatorUtils::GetStatusBarText(const EStatusBarState InStatusBarState, const ETimerAggregationMode InAggregationMode, const FText& InNoSelectionText)
{
	static_assert(static_cast<int32>(ETimerAggregationMode::Count) == 3, "Not all cases are handled in switch below!?");
	switch (InStatusBarState)
	{
		case EStatusBarState::NoFramesInTrace:
			switch (InAggregationMode)
			{
				case ETimerAggregationMode::GameFrame:		return LOCTEXT("NoGameFramesNote", "This trace has no game frames!");
				case ETimerAggregationMode::RenderingFrame:	return LOCTEXT("NoRenderingFramesNote", "This trace has no rendering frames!");
				default:									return FText::GetEmpty();
			}

		case EStatusBarState::NoSelection:
			return InNoSelectionText;

		case EStatusBarState::NoFramesInSelection:
			switch (InAggregationMode)
			{
				case ETimerAggregationMode::GameFrame:		return LOCTEXT("NoGameFramesInSelectionNote", "The selected time range has no game frames!");
				case ETimerAggregationMode::RenderingFrame:	return LOCTEXT("NoRenderingFramesInSelectionNote", "The selected time range has no rendering frames!");
				default:									return FText::GetEmpty();
			}

		default:
			return FText::GetEmpty();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText FAggregatorUtils::GetStatusBarTooltipText(const EStatusBarState InStatusBarState, const ETimerAggregationMode InAggregationMode)
{
	static_assert(static_cast<int32>(ETimerAggregationMode::Count) == 3, "Not all cases are handled in switch below!?");
	switch (InStatusBarState)
	{
		case EStatusBarState::NoFramesInTrace:
			switch (InAggregationMode)
			{
				case ETimerAggregationMode::GameFrame:
					return LOCTEXT("NoGameFramesTooltip", "The aggregated statistics are empty because this trace contains no game frames.\n\nChange the Mode to \"Instance\" to aggregate per event instance instead, or capture a new trace with the \"frame\" trace channel enabled.");
				case ETimerAggregationMode::RenderingFrame:
					return LOCTEXT("NoRenderingFramesTooltip", "The aggregated statistics are empty because this trace contains no rendering frames.\n\nChange the Mode to \"Instance\" to aggregate per event instance instead, or capture a new trace with the \"frame\" trace channel enabled.");
				default:
					return FText::GetEmpty();
			}

		case EStatusBarState::NoFramesInSelection:
			switch (InAggregationMode)
			{
				case ETimerAggregationMode::GameFrame:
					return LOCTEXT("NoGameFramesInSelectionTooltip", "The aggregated statistics are empty because the selected time range contains no game frames, even though this trace has some.\n\nSelect a time range that covers at least one frame, or change the Mode to \"Instance\" to aggregate per event instance instead.");
				case ETimerAggregationMode::RenderingFrame:
					return LOCTEXT("NoRenderingFramesInSelectionTooltip", "The aggregated statistics are empty because the selected time range contains no rendering frames, even though this trace has some.\n\nSelect a time range that covers at least one frame, or change the Mode to \"Instance\" to aggregate per event instance instead.");
				default:
					return FText::GetEmpty();
			}

		default:
			return FText::GetEmpty();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FAggregatorUtils::ShouldShowStatusBar(const EStatusBarState InStatusBarState, const bool bIsAggregationRunning)
{
	// The trace having no frames does not depend on the aggregation in progress, so it is reported right away.
	if (InStatusBarState == EStatusBarState::NoFramesInTrace)
	{
		return true;
	}

	return InStatusBarState != EStatusBarState::None && !bIsAggregationRunning;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler

#undef LOCTEXT_NAMESPACE
