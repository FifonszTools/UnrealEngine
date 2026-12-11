// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

// TraceInsightsCore
#include "InsightsCore/Timing/ViewModels/TimingEventsTrack.h"

namespace TraceServices { struct FLoadTimeProfilerRequestEvent; }

namespace UE::Insights { class FFilterConfigurator; }

class FTimingEventSearchParameters;

namespace UE::Insights::LoadingProfiler
{

class FLoadingSharedState;

////////////////////////////////////////////////////////////////////////////////////////////////////
// FRequestGroupTrack
////////////////////////////////////////////////////////////////////////////////////////////////////

/** Shows the load request groups (TRACE_LOAD_TIME_REQUEST_GROUP_SCOPE). Overlapping groups are stacked on separate lanes. */
class FRequestGroupTrack : public FTimingEventsTrack
{
	INSIGHTS_DECLARE_RTTI(FRequestGroupTrack, FTimingEventsTrack)

public:
	explicit FRequestGroupTrack(const FString& InName, FLoadingSharedState& InSharedState);
	virtual ~FRequestGroupTrack() = default;

	virtual void BuildDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context) override;

	virtual void BuildFilteredDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context) override;

	virtual void InitTooltip(FTooltipDrawState& InOutTooltip, const ITimingEvent& InTooltipEvent) const override;

	virtual const TSharedPtr<const ITimingEvent> SearchEvent(const FTimingEventSearchParameters& InSearchParameters) const override;

	virtual void SetFilterConfigurator(TSharedPtr<UE::Insights::FFilterConfigurator> InFilterConfigurator) override;

	virtual TSharedPtr<ITimingEventFilter> GetFilterByEvent(const TSharedPtr<const ITimingEvent> InTimingEvent) const override;

protected:
	using FFoundRequestEventPredicate = TFunctionRef<void(double, double, uint32, const TraceServices::FLoadTimeProfilerRequestEvent&)>;

	bool FindLoadTimeProfilerRequestEvent(const FTimingEventSearchParameters& InParameters, FFoundRequestEventPredicate InFoundPredicate) const;
	bool FindLoadTimeProfilerRequestEvent(const ITimingEvent& InEvent, FFoundRequestEventPredicate InFoundPredicate) const;

	virtual bool HasCustomFilter() const override;

protected:
	FLoadingSharedState& SharedState;

	TSharedPtr<UE::Insights::FFilterConfigurator> FilterConfigurator;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler
