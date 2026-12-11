// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RequestGroupTrack.h"

#include "Math/UnrealMathUtility.h"

// TraceServices
#include "TraceServices/Containers/Timelines.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/LoadTimeProfiler.h"

// TraceInsightsCore
#include "InsightsCore/Common/TimeUtils.h"
#include "InsightsCore/Filter/ViewModels/FilterConfigurator.h"
#include "InsightsCore/Filter/ViewModels/Filters.h"
#include "InsightsCore/Timing/ViewModels/TimingEvent.h"
#include "InsightsCore/Timing/ViewModels/TimingEventSearch.h"
#include "InsightsCore/Timing/ViewModels/TimingTrackViewport.h"
#include "InsightsCore/Timing/ViewModels/TooltipDrawState.h"

// TraceInsights
#include "Insights/InsightsManager.h"
#include "Insights/LoadingProfiler/ViewModels/LoadingEventFilter.h"
#include "Insights/LoadingProfiler/ViewModels/LoadingSharedState.h"
#include "Insights/TimingProfiler/TimingProfilerManager.h"

#define LOCTEXT_NAMESPACE "UE::Insights::LoadingProfiler"

namespace UE::Insights::LoadingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////
// FRequestGroupTrackFilterContext
////////////////////////////////////////////////////////////////////////////////////////////////////

class FRequestGroupTrackFilterContext : public FBaseFilterContext
{
public:
	FRequestGroupTrackFilterContext(const FRequestGroupTrack& InTrack)
		: Track(InTrack)
	{
	}
	virtual ~FRequestGroupTrackFilterContext() = default;

	virtual bool HasData(int32 Key) const override
	{
		switch (Key)
		{
		case static_cast<int32>(EFilterField::StartTime):
		case static_cast<int32>(EFilterField::EndTime):
		case static_cast<int32>(EFilterField::Duration):
		case static_cast<int32>(EFilterField::TrackName):
			return true;
		default:
			return false;
		}
	}

	virtual EFilterDataType GetDataType(int32 Key) const override
	{
		switch (Key)
		{
		case static_cast<int32>(EFilterField::StartTime):
		case static_cast<int32>(EFilterField::EndTime):
		case static_cast<int32>(EFilterField::Duration):
			return EFilterDataType::Double;
		case static_cast<int32>(EFilterField::TrackName):
			return EFilterDataType::String;
		default:
			return EFilterDataType::Void;
		}
	}

	virtual double GetDataAsDouble(int32 Key) const override
	{
		if (Key == static_cast<int32>(EFilterField::StartTime))
		{
			return EventStartTime;
		}
		if (Key == static_cast<int32>(EFilterField::EndTime))
		{
			return EventEndTime;
		}
		if (Key == static_cast<int32>(EFilterField::Duration))
		{
			return EventEndTime - EventStartTime;
		}
		return 0.0;
	}

	virtual const FString& GetDataAsString(int32 Key) const override
	{
		if (Key == static_cast<int32>(EFilterField::TrackName))
		{
			return Track.GetName();
		}
		return EmptyString;
	}

	void SetEvent(double StartTime, double EndTime)
	{
		EventStartTime = StartTime;
		EventEndTime = EndTime;
	}

private:
	const FRequestGroupTrack& Track;
	double EventStartTime = 0.0;
	double EventEndTime = 0.0;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

static const TCHAR* GetRequestName(const TraceServices::FLoadRequest& Request)
{
	return Request.Name ? Request.Name : TEXT("(unnamed)");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// An open request group ends at +infinity in the timeline. It is shown as ending at the current session duration, like the open events of the other loading tracks.
static double GetDisplayedEndTime(double EndTime, double SessionDuration)
{
	return FMath::Min(EndTime, SessionDuration);
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FRequestGroupTrack
////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_RTTI(FRequestGroupTrack)

////////////////////////////////////////////////////////////////////////////////////////////////////

FRequestGroupTrack::FRequestGroupTrack(const FString& InName, FLoadingSharedState& InSharedState)
	: FTimingEventsTrack(InName)
	, SharedState(InSharedState)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FRequestGroupTrack::BuildDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context)
{
	using namespace TraceServices;

	TSharedPtr<const IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return;
	}

	const ILoadTimeProfilerProvider* LoadTimeProfilerProvider = ReadLoadTimeProfilerProvider(*Session.Get());
	if (!LoadTimeProfilerProvider)
	{
		return;
	}

	const FTimingTrackViewport& Viewport = Context.GetViewport();
	const uint32 MaxDepth = TimingProfiler::FTimingProfilerManager::Get()->GetEventDepthLimit();

	FAnalysisSessionReadScope SessionReadScope(*Session.Get());
	const double SessionDuration = Session->GetDurationSeconds();
	LoadTimeProfilerProvider->ReadRequestsTimeline(
		[&Builder, &Viewport, MaxDepth, SessionDuration]
		(const ILoadTimeProfilerProvider::RequestsTimeline& Timeline)
		{
			Timeline.EnumerateEvents(Viewport.GetStartTime(), Viewport.GetEndTime(),
				[&Builder, MaxDepth, SessionDuration]
				(double StartTime, double EndTime, uint32 Depth, const FLoadTimeProfilerRequestEvent& Event)
				{
					if (Event.Request && Depth < MaxDepth)
					{
						Builder.AddEvent(StartTime, GetDisplayedEndTime(EndTime, SessionDuration), Depth, GetRequestName(*Event.Request), Event.Request->Id, 0);
					}
					return EEventEnumerate::Continue;
				}); // EnumerateEvents
		}); // ReadRequestsTimeline
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FRequestGroupTrack::BuildFilteredDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context)
{
	using namespace TraceServices;

	TSharedPtr<const IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return;
	}

	const ILoadTimeProfilerProvider* LoadTimeProfilerProvider = ReadLoadTimeProfilerProvider(*Session.Get());
	if (!LoadTimeProfilerProvider)
	{
		return;
	}

	const TSharedPtr<ITimingEventFilter> EventFilter = Context.GetEventFilter();

	// A loading filter that doesn't apply to this track is ignored, so only the custom filter is applied.
	const FLoadingEventFilter* LoadingFilter =
		(EventFilter.IsValid() && EventFilter->Is<FLoadingEventFilter>() && EventFilter->FilterTrack(*this))
			? &EventFilter->As<FLoadingEventFilter>()
			: nullptr;

	const bool bHasUserFilter = HasCustomFilter();
	if (!LoadingFilter && !bHasUserFilter)
	{
		return;
	}

	FRequestGroupTrackFilterContext FilterContext(*this);
	const FTimingTrackViewport& Viewport = Context.GetViewport();
	const uint32 MaxDepth = TimingProfiler::FTimingProfilerManager::Get()->GetEventDepthLimit();

	FAnalysisSessionReadScope SessionReadScope(*Session.Get());
	const double SessionDuration = Session->GetDurationSeconds();
	LoadTimeProfilerProvider->ReadRequestsTimeline(
		[this, &Builder, &Viewport, &FilterContext, LoadingFilter, bHasUserFilter, MaxDepth, SessionDuration]
		(const ILoadTimeProfilerProvider::RequestsTimeline& Timeline)
		{
			Timeline.EnumerateEvents(Viewport.GetStartTime(), Viewport.GetEndTime(),
				[this, &Builder, &FilterContext, LoadingFilter, bHasUserFilter, MaxDepth, SessionDuration]
				(double StartTime, double TimelineEndTime, uint32 Depth, const FLoadTimeProfilerRequestEvent& Event)
				{
					if (!Event.Request || Depth >= MaxDepth)
					{
						return EEventEnumerate::Continue;
					}

					const double EndTime = GetDisplayedEndTime(TimelineEndTime, SessionDuration);
					const FRequestEventFilterContext RequestFilterContext{ .RequestId = Event.Request->Id };
					bool bIsFiltered = LoadingFilter && LoadingFilter->ApplyFilter(RequestFilterContext);

					if ((bIsFiltered || !LoadingFilter) && bHasUserFilter)
					{
						FilterContext.SetEvent(StartTime, EndTime);
						bIsFiltered = FilterConfigurator->ApplyFilters(FilterContext);
					}

					if (bIsFiltered)
					{
						Builder.AddEvent(StartTime, EndTime, Depth, GetRequestName(*Event.Request), Event.Request->Id, 0);
					}
					return EEventEnumerate::Continue;
				}); // EnumerateEvents
		}); // ReadRequestsTimeline
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FRequestGroupTrack::HasCustomFilter() const
{
	return FilterConfigurator.IsValid() && !FilterConfigurator->IsEmpty();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FRequestGroupTrack::FindLoadTimeProfilerRequestEvent(const ITimingEvent& InEvent, FFoundRequestEventPredicate InFoundPredicate) const
{
	if (!InEvent.CheckTrack(this) || !InEvent.Is<FTimingEvent>())
	{
		return false;
	}

	// The end time of an open request group changes until the group ends, so the event is matched by its lane and start time.
	auto MatchEvent = [&InEvent](double InStartTime, double InEndTime, uint32 InDepth)
	{
		return InDepth == InEvent.GetDepth()
			&& InStartTime == InEvent.GetStartTime();
	};

	FTimingEventSearchParameters SearchParameters(InEvent.GetStartTime(), InEvent.GetEndTime(), ETimingEventSearchFlags::StopAtFirstMatch, MatchEvent);
	return FindLoadTimeProfilerRequestEvent(SearchParameters, InFoundPredicate);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FRequestGroupTrack::FindLoadTimeProfilerRequestEvent(const FTimingEventSearchParameters& InParameters, FFoundRequestEventPredicate InFoundPredicate) const
{
	using namespace TraceServices;

	TSharedPtr<const IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return false;
	}

	// If the search time is larger than the end of the session, return false.
	{
		FAnalysisSessionReadScope SessionReadScope(*Session.Get());
		if (InParameters.StartTime > Session->GetDurationSeconds())
		{
			return false;
		}
	}

	FRequestGroupTrackFilterContext FilterContext(*this);
	const uint32 MaxDepth = TimingProfiler::FTimingProfilerManager::Get()->GetEventDepthLimit();

	return TTimingEventSearch<FLoadTimeProfilerRequestEvent>::Search(
		InParameters,

		// Search Predicate
		[&Session, MaxDepth]
		(TTimingEventSearch<FLoadTimeProfilerRequestEvent>::FContext& InContext)
		{
			const ILoadTimeProfilerProvider* LoadTimeProfilerProvider = ReadLoadTimeProfilerProvider(*Session.Get());
			if (!LoadTimeProfilerProvider)
			{
				return;
			}

			const FTimingEventSearchParameters& Params = InContext.GetParameters();

			FAnalysisSessionReadScope SessionReadScope(*Session.Get());
			const double SessionDuration = Session->GetDurationSeconds();
			LoadTimeProfilerProvider->ReadRequestsTimeline(
				[&InContext, &Params, MaxDepth, SessionDuration]
				(const ILoadTimeProfilerProvider::RequestsTimeline& Timeline)
				{
					// Events beyond the depth limit aren't drawn, so they aren't found either.
					auto Callback =
						[&InContext, MaxDepth, SessionDuration]
						(double EventStartTime, double EventEndTime, uint32 EventDepth, const FLoadTimeProfilerRequestEvent& Event)
						{
							if (Event.Request && EventDepth < MaxDepth)
							{
								InContext.Check(EventStartTime, GetDisplayedEndTime(EventEndTime, SessionDuration), EventDepth, Event);
							}
							return InContext.ShouldContinueSearching() ? EEventEnumerate::Continue : EEventEnumerate::Stop;
						};

					if (Params.SearchDirection == FTimingEventSearchParameters::ESearchDirection::Forward)
					{
						Timeline.EnumerateEvents(Params.StartTime, Params.EndTime, Callback);
					}
					else
					{
						Timeline.EnumerateEventsBackwards(Params.EndTime, Params.StartTime, Callback);
					}
				}); // ReadRequestsTimeline
		},

		// Filter Predicate
		[&InParameters, &FilterContext]
		(double EventStartTime, double EventEndTime, uint32 EventDepth, const FLoadTimeProfilerRequestEvent& Event)
		{
			if (!InParameters.FilterExecutor.IsValid())
			{
				return true;
			}

			FilterContext.SetEvent(EventStartTime, EventEndTime);
			return InParameters.FilterExecutor->ApplyFilters(FilterContext);
		},

		// Found Predicate
		InFoundPredicate,

		// Payload Matched Predicate
		TTimingEventSearch<FLoadTimeProfilerRequestEvent>::NoMatch);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TSharedPtr<const ITimingEvent> FRequestGroupTrack::SearchEvent(const FTimingEventSearchParameters& InSearchParameters) const
{
	TSharedPtr<const ITimingEvent> FoundEvent;

	FindLoadTimeProfilerRequestEvent(InSearchParameters,
		[this, &FoundEvent]
		(double InFoundStartTime, double InFoundEndTime, uint32 InFoundDepth, const TraceServices::FLoadTimeProfilerRequestEvent& InFoundEvent)
		{
			const uint64 RequestId = InFoundEvent.Request ? InFoundEvent.Request->Id : 0;
			FoundEvent = MakeShared<FTimingEvent>(SharedThis(this), InFoundStartTime, InFoundEndTime, InFoundDepth, RequestId);
		});

	return FoundEvent;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FRequestGroupTrack::SetFilterConfigurator(TSharedPtr<UE::Insights::FFilterConfigurator> InFilterConfigurator)
{
	if (FilterConfigurator != InFilterConfigurator)
	{
		FilterConfigurator = InFilterConfigurator;
		SetDirtyFlag();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FRequestGroupTrack::InitTooltip(FTooltipDrawState& InOutTooltip, const ITimingEvent& InTooltipEvent) const
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return;
	}

	FindLoadTimeProfilerRequestEvent(InTooltipEvent,
		[&InOutTooltip, &Session]
		(double InFoundStartTime, double InFoundEndTime, uint32 InFoundDepth, const TraceServices::FLoadTimeProfilerRequestEvent& InFoundEvent)
		{
			InOutTooltip.ResetContent();

			if (const TraceServices::FLoadRequest* Request = InFoundEvent.Request)
			{
				// The search has released the session lock when this runs, and the analysis can still add packages to the request.
				TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

				InOutTooltip.AddTitle(GetRequestName(*Request));
				InOutTooltip.AddNameValueTextLine(TEXT("Id:"), FString::Printf(TEXT("%llu"), Request->Id));
				InOutTooltip.AddNameValueTextLine(TEXT("Thread:"), FString::Printf(TEXT("%u"), Request->ThreadId));
				InOutTooltip.AddNameValueTextLine(TEXT("Packages:"), FString::Printf(TEXT("%d"), Request->Packages.Num()));
			}

			InOutTooltip.AddNameValueTextLine(TEXT("Duration:"), UE::Insights::FormatTimeAuto(InFoundEndTime - InFoundStartTime, 3));
			InOutTooltip.UpdateLayout();
		});
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<ITimingEventFilter> FRequestGroupTrack::GetFilterByEvent(const TSharedPtr<const ITimingEvent> InTimingEvent) const
{
	if (!InTimingEvent.IsValid() || !InTimingEvent->Is<FTimingEvent>() || !InTimingEvent->CheckTrack(this))
	{
		return nullptr;
	}

	if (SharedState.IsEventFilterCreatedFrom(*InTimingEvent))
	{
		return nullptr;
	}

	const uint64 RequestId = InTimingEvent->As<FTimingEvent>().GetType();

	TSharedRef<FLoadingEventFilter> EventFilter = MakeShared<FLoadingEventFilter>(
		[RequestId](const TraceServices::FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return Event.Package && Event.Package->RequestId == RequestId;
		},
		[RequestId](const FRequestEventFilterContext& Context) -> bool
		{
			return Context.RequestId == RequestId;
		});
	EventFilter->SetSourceEvent(InTimingEvent);
	return EventFilter;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler

#undef LOCTEXT_NAMESPACE
