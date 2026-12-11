// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Framework/Commands/Commands.h"
#include "Misc/Optional.h"

// TraceInsightsCore
#include "InsightsCore/Timing/ViewModels/TimingEventsTrack.h"

namespace TraceServices { struct FLoadTimeProfilerCpuEvent; }

namespace UE::Insights { class FFilterConfigurator; }

class FTimingEventSearchParameters;

namespace UE::Insights::LoadingProfiler
{

class FLoadingEventFilter;
class FLoadingSharedState;
class STimingView;

////////////////////////////////////////////////////////////////////////////////////////////////////

class FLoadingTimingTrack : public FTimingEventsTrack
{
	INSIGHTS_DECLARE_RTTI(FLoadingTimingTrack, FTimingEventsTrack)

public:
	explicit FLoadingTimingTrack(FLoadingSharedState& InSharedState, uint32 InTimelineIndex, const FString& InName);
	virtual ~FLoadingTimingTrack() = default;

	virtual void BuildDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context) override;

	virtual void BuildFilteredDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context) override;

	virtual void InitTooltip(FTooltipDrawState& InOutTooltip, const ITimingEvent& InTooltipEvent) const override;

	virtual const TSharedPtr<const ITimingEvent> SearchEvent(const FTimingEventSearchParameters& InSearchParameters) const override;

	virtual void SetFilterConfigurator(TSharedPtr<UE::Insights::FFilterConfigurator> InFilterConfigurator) override;

	virtual TSharedPtr<ITimingEventFilter> GetFilterByEvent(const TSharedPtr<const ITimingEvent> InTimingEvent) const override;

	TSharedPtr<FLoadingEventFilter> MakeEventFilter(const TSharedPtr<const ITimingEvent>& InTimingEvent) const;

	TOptional<TraceServices::FLoadTimeProfilerCpuEvent> GetLoadTimeProfilerCpuEvent(TSharedPtr<const ITimingEvent> InSelectedEvent) const;

protected:
	// Helper function to find an event given search parameters
	bool FindLoadTimeProfilerCpuEvent(const FTimingEventSearchParameters& InParameters, TFunctionRef<void(double, double, uint32, const TraceServices::FLoadTimeProfilerCpuEvent&)> InFoundPredicate) const;

	virtual bool HasCustomFilter() const override;

protected:
	FLoadingSharedState& SharedState;
	uint32 TimelineIndex;

	TSharedPtr<UE::Insights::FFilterConfigurator> FilterConfigurator;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler
