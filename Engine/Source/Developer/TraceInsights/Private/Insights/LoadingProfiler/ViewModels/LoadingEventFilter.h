// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"

// TraceInsightsCore
#include "InsightsCore/Common/SimpleRtti.h"
#include "InsightsCore/Timing/ViewModels/ITimingEvent.h"

namespace TraceServices { struct FLoadTimeProfilerCpuEvent; }

namespace UE::Insights::LoadingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Data of a load request group event, as seen by FLoadingEventFilter. */
struct FRequestEventFilterContext
{
	uint64 RequestId = 0;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
// FLoadingEventFilter
////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * Event filter used to highlight related events in the loading tracks and in the request group track.
 * A track kind is only filtered if a predicate is set for it. The loading track predicate is called from worker threads.
 */
class FLoadingEventFilter : public ITimingEventFilter
{
	INSIGHTS_DECLARE_RTTI(FLoadingEventFilter, ITimingEventFilter)

public:
	using FLoadingTrackPredicate = TFunction<bool(const TraceServices::FLoadTimeProfilerCpuEvent&)>;
	using FRequestTrackPredicate = TFunction<bool(const FRequestEventFilterContext&)>;

	explicit FLoadingEventFilter(FLoadingTrackPredicate&& InLoadingPredicate, FRequestTrackPredicate&& InRequestPredicate)
		: LoadingPredicate(MoveTemp(InLoadingPredicate))
		, RequestPredicate(MoveTemp(InRequestPredicate))
	{
	}

	virtual ~FLoadingEventFilter() = default;

	virtual bool FilterTrack(const FBaseTimingTrack& InTrack) const override;
	virtual bool FilterEvent(const ITimingEvent& InEvent) const override { return true; }
	virtual bool FilterEvent(double InEventStartTime, double InEventEndTime, uint32 InEventDepth, const TCHAR* InEventName, uint64 InEventType, uint32 InEventColor) const override { return true; }
	virtual uint32 GetChangeNumber() const override { return 0; }

	bool ApplyFilter(const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
	{
		return LoadingPredicate && LoadingPredicate(Event);
	}

	bool ApplyFilter(const FRequestEventFilterContext& Context) const
	{
		return RequestPredicate && RequestPredicate(Context);
	}

	/** The timing event the filter was created from (by double-clicking it), if any. */
	const TSharedPtr<const ITimingEvent>& GetSourceEvent() const { return SourceEvent; }
	void SetSourceEvent(const TSharedPtr<const ITimingEvent>& InSourceEvent) { SourceEvent = InSourceEvent; }

	/** The end time isn't compared, since the end time of an open event changes as the analysis advances. */
	bool IsCreatedFrom(const ITimingEvent& InEvent) const
	{
		return SourceEvent.IsValid()
			&& SourceEvent->GetTrack() == InEvent.GetTrack()
			&& SourceEvent->GetDepth() == InEvent.GetDepth()
			&& SourceEvent->GetStartTime() == InEvent.GetStartTime();
	}

private:
	FLoadingTrackPredicate LoadingPredicate;
	FRequestTrackPredicate RequestPredicate;
	TSharedPtr<const ITimingEvent> SourceEvent;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler
