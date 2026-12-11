// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoadingTimingTrack.h"

#include "Containers/Array.h"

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

#define LOCTEXT_NAMESPACE "UE::Insights::LoadingProfiler"

namespace UE::Insights::LoadingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////
// FLoadingTimingTrackFilterContext
////////////////////////////////////////////////////////////////////////////////////////////////////

class FLoadingTimingTrackFilterContext : public FBaseFilterContext
{
public:
	FLoadingTimingTrackFilterContext(const FLoadingTimingTrack& InTrack)
		: Track(InTrack)
	{
	}
	virtual ~FLoadingTimingTrackFilterContext() = default;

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

	void SetEvent(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& InEvent)
	{
		EventStartTime = StartTime;
		EventEndTime = EndTime;
		EventDepth = Depth;
		Event = &InEvent;
	}

private:
	const FLoadingTimingTrack& Track;
	double EventStartTime = 0.0;
	double EventEndTime = 0.0;
	uint32 EventDepth = 0;
	const TraceServices::FLoadTimeProfilerCpuEvent* Event = nullptr;
};

////////////////////////////////////////////////////////////////////////////////////////////////////
// FLoadingTimingTrack
////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_RTTI(FLoadingTimingTrack)

////////////////////////////////////////////////////////////////////////////////////////////////////

FLoadingTimingTrack::FLoadingTimingTrack(FLoadingSharedState& InSharedState, uint32 InTimelineIndex, const FString& InName)
	: FTimingEventsTrack(InName)
	, SharedState(InSharedState)
	, TimelineIndex(InTimelineIndex)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingTimingTrack::BuildDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return;
	}

	if (const TraceServices::ILoadTimeProfilerProvider* LoadTimeProfilerProvider = TraceServices::ReadLoadTimeProfilerProvider(*Session.Get()))
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

		const FTimingTrackViewport& Viewport = Context.GetViewport();

		LoadTimeProfilerProvider->ReadTimeline(TimelineIndex,
			[this, &Builder, &Viewport]
			(const TraceServices::ILoadTimeProfilerProvider::CpuTimeline& Timeline)
			{
				if (FTimingEventsTrack::bUseDownSampling)
				{
					const double SecondsPerPixel = 1.0 / Viewport.GetScaleX();
					Timeline.EnumerateEventsDownSampled(Viewport.GetStartTime(), Viewport.GetEndTime(), SecondsPerPixel,
						[this, &Builder]
						(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
						{
							if (Event.Package)
							{
								const TCHAR* Name = SharedState.GetEventName(Depth, Event);
								const uint64 Type = static_cast<uint64>(Event.EventType);
								const uint32 Color = 0;
								Builder.AddEvent(StartTime, EndTime, Depth, Name, Type, Color);
							}
							return TraceServices::EEventEnumerate::Continue;
						});
				}
				else
				{
					Timeline.EnumerateEvents(Viewport.GetStartTime(), Viewport.GetEndTime(),
						[this, &Builder]
						(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
						{
							if (Event.Package)
							{
								const TCHAR* Name = SharedState.GetEventName(Depth, Event);
								const uint64 Type = static_cast<uint64>(Event.EventType);
								const uint32 Color = 0;
								Builder.AddEvent(StartTime, EndTime, Depth, Name, Type, Color);
							}
							return TraceServices::EEventEnumerate::Continue;
						});
				}
			}); // ReadTimeline
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingTimingTrack::BuildFilteredDrawState(ITimingEventsTrackDrawStateBuilder& Builder, const ITimingTrackUpdateContext& Context)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return;
	}

	const TraceServices::ILoadTimeProfilerProvider* LoadTimeProfilerProvider = TraceServices::ReadLoadTimeProfilerProvider(*Session.Get());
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

	FLoadingTimingTrackFilterContext FilterContext(*this);
	const FTimingTrackViewport& Viewport = Context.GetViewport();

	auto AddFilteredEvent = [this, &Builder, &FilterContext, bHasUserFilter]
		(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
		{
			if (bHasUserFilter)
			{
				FilterContext.SetEvent(StartTime, EndTime, Depth, Event);
				if (!FilterConfigurator->ApplyFilters(FilterContext))
				{
					return;
				}
			}

			const TCHAR* Name = SharedState.GetEventName(Depth, Event);
			const uint64 Type = static_cast<uint64>(Event.EventType);
			const uint32 Color = 0;
			Builder.AddEvent(StartTime, EndTime, Depth, Name, Type, Color);
		};

	TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
	LoadTimeProfilerProvider->ReadTimeline(TimelineIndex,
		[&Viewport, LoadingFilter, &AddFilteredEvent]
		(const TraceServices::ILoadTimeProfilerProvider::CpuTimeline& Timeline)
		{
			if (!LoadingFilter)
			{
				Timeline.EnumerateEvents(Viewport.GetStartTime(), Viewport.GetEndTime(),
					[&AddFilteredEvent]
					(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
					{
						if (Event.Package)
						{
							AddFilteredEvent(StartTime, EndTime, Depth, Event);
						}
						return TraceServices::EEventEnumerate::Continue;
					}); // EnumerateEvents
				return;
			}

			// Filtering has to check every event (no downsampling), so the loading filter runs on worker threads, like the event type filter of the CPU thread tracks.
			struct FFilteredEvent
			{
				double StartTime;
				double EndTime;
				uint32 Depth;
				TraceServices::FLoadTimeProfilerCpuEvent Event;
			};
			TArray<TArray<FFilteredEvent>> FilteredEventsPerTask;

			TraceServices::ILoadTimeProfilerProvider::CpuTimeline::EnumerateAsyncParams Params;
			Params.IntervalStart = Viewport.GetStartTime();
			Params.IntervalEnd = Viewport.GetEndTime();
			Params.Resolution = 0.0;
			Params.SetupCallback = [&FilteredEventsPerTask](uint32 NumTasks)
			{
				FilteredEventsPerTask.AddDefaulted(NumTasks);
			};
			Params.EventRangeCallback = [LoadingFilter, &FilteredEventsPerTask]
				(double StartTime, double EndTime, uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event, uint32 TaskIndex)
				{
					if (Event.Package && LoadingFilter->ApplyFilter(Event))
					{
						FilteredEventsPerTask[TaskIndex].Add(FFilteredEvent{ StartTime, EndTime, Depth, Event });
					}
					return TraceServices::EEventEnumerate::Continue;
				};
			Timeline.EnumerateEventsDownSampledAsync(Params);

			for (const TArray<FFilteredEvent>& FilteredEvents : FilteredEventsPerTask)
			{
				for (const FFilteredEvent& FilteredEvent : FilteredEvents)
				{
					AddFilteredEvent(FilteredEvent.StartTime, FilteredEvent.EndTime, FilteredEvent.Depth, FilteredEvent.Event);
				}
			}
		}); // ReadTimeline
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingTimingTrack::InitTooltip(FTooltipDrawState& InOutTooltip, const ITimingEvent& InTooltipEvent) const
{
	if (InTooltipEvent.CheckTrack(this) && InTooltipEvent.Is<FTimingEvent>())
	{
		const FTimingEvent& TooltipEvent = InTooltipEvent.As<FTimingEvent>();

		auto MatchEvent = [&TooltipEvent](double InStartTime, double InEndTime, uint32 InDepth)
		{
			return InDepth == TooltipEvent.GetDepth()
				&& InStartTime == TooltipEvent.GetStartTime()
				&& InEndTime == TooltipEvent.GetEndTime();
		};

		FTimingEventSearchParameters SearchParameters(TooltipEvent.GetStartTime(), TooltipEvent.GetEndTime(), ETimingEventSearchFlags::StopAtFirstMatch, MatchEvent);
		FindLoadTimeProfilerCpuEvent(SearchParameters, [this, &InOutTooltip, &TooltipEvent](double InFoundStartTime, double InFoundEndTime, uint32 InFoundDepth, const TraceServices::FLoadTimeProfilerCpuEvent& InFoundEvent)
		{
			InOutTooltip.ResetContent();

			InOutTooltip.AddTitle(SharedState.GetEventName(TooltipEvent.GetDepth(), InFoundEvent));

			const TraceServices::FPackageExportInfo* Export = InFoundEvent.Export;
			const TraceServices::FPackageInfo* Package = InFoundEvent.Export ? InFoundEvent.Export->Package : InFoundEvent.Package;

			InOutTooltip.AddNameValueTextLine(TEXT("Duration:"), UE::Insights::FormatTimeAuto(TooltipEvent.GetDuration()));
			InOutTooltip.AddNameValueTextLine(TEXT("Depth:"), FString::Printf(TEXT("%d"), TooltipEvent.GetDepth()));

			if (Package)
			{
				InOutTooltip.AddNameValueTextLine(TEXT("Package Name:"), Package->Name);
				InOutTooltip.AddNameValueTextLine(TEXT("Header Size:"), FString::Printf(TEXT("%s bytes"), *FText::AsNumber(Package->Summary.TotalHeaderSize).ToString()));
				InOutTooltip.AddNameValueTextLine(TEXT("Package Summary:"), FString::Printf(TEXT("%d imports, %d exports"), Package->Summary.ImportCount, Package->Summary.ExportCount));
				InOutTooltip.AddNameValueTextLine(TEXT("Request Priority:"), FString::Printf(TEXT("%d"), Package->Summary.Priority));
				if (!Export)
				{
					InOutTooltip.AddNameValueTextLine(TEXT("Event:"), TEXT("ProcessPackageSummary"));
				}
			}

			if (Export)
			{
				InOutTooltip.AddNameValueTextLine(TEXT("Event:"), FString::Printf(TEXT("%s"), TraceServices::GetLoadTimeProfilerObjectEventTypeString(InFoundEvent.EventType)));
				InOutTooltip.AddNameValueTextLine(TEXT("Export Class:"), Export->Class ? Export->Class->Name : TEXT("N/A"));
				InOutTooltip.AddNameValueTextLine(TEXT("Serial Size:"), FString::Printf(TEXT("%s bytes"), *FText::AsNumber(Export->SerialSize).ToString()));
			}

			InOutTooltip.UpdateLayout();
		});
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TSharedPtr<const ITimingEvent> FLoadingTimingTrack::SearchEvent(const FTimingEventSearchParameters& InSearchParameters) const
{
	TSharedPtr<const ITimingEvent> FoundEvent;

	FindLoadTimeProfilerCpuEvent(InSearchParameters,
		[this, &FoundEvent]
		(double InFoundStartTime, double InFoundEndTime, uint32 InFoundDepth, const TraceServices::FLoadTimeProfilerCpuEvent& InFoundEvent)
		{
			FoundEvent = MakeShared<FTimingEvent>(SharedThis(this), InFoundStartTime, InFoundEndTime, InFoundDepth);
		});

	return FoundEvent;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FLoadingTimingTrack::FindLoadTimeProfilerCpuEvent(
	const FTimingEventSearchParameters& InParameters,
	TFunctionRef<void(double, double, uint32, const TraceServices::FLoadTimeProfilerCpuEvent&)> InFoundPredicate) const
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return false;
	}

	FLoadingTimingTrackFilterContext FilterContext(*this);

	return TTimingEventSearch<TraceServices::FLoadTimeProfilerCpuEvent>::Search(

		InParameters,

		// Search Predicate
		[this]
		(TTimingEventSearch<TraceServices::FLoadTimeProfilerCpuEvent>::FContext& InContext)
		{
			TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
			if (Session.IsValid())
			{
				if (const TraceServices::ILoadTimeProfilerProvider* LoadTimeProfilerProvider = TraceServices::ReadLoadTimeProfilerProvider(*Session.Get()))
				{
					TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

					LoadTimeProfilerProvider->ReadTimeline(TimelineIndex,
						[&InContext]
						(const TraceServices::ILoadTimeProfilerProvider::CpuTimeline& Timeline)
						{
							auto Callback =
								[&InContext]
								(double EventStartTime, double EventEndTime, uint32 EventDepth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
								{
									if (!Event.Package)
									{
										return TraceServices::EEventEnumerate::Continue;
									}
									InContext.Check(EventStartTime, EventEndTime, EventDepth, Event);
									return InContext.ShouldContinueSearching() ?
										TraceServices::EEventEnumerate::Continue :
										TraceServices::EEventEnumerate::Stop;
								};

							if (InContext.GetParameters().SearchDirection == FTimingEventSearchParameters::ESearchDirection::Forward)
							{
								Timeline.EnumerateEvents(InContext.GetParameters().StartTime, InContext.GetParameters().EndTime, Callback);
							}
							else
							{
								Timeline.EnumerateEventsBackwards(InContext.GetParameters().EndTime, InContext.GetParameters().StartTime, Callback);
							}
						}); // ReadTimeline
				}
			}
		},

		// Filter Predicate
		[&FilterContext, &InParameters]
		(double EventStartTime, double EventEndTime, uint32 EventDepth, const TraceServices::FLoadTimeProfilerCpuEvent& Event)
		{
			if (!InParameters.FilterExecutor.IsValid())
			{
				return true;
			}

			FilterContext.SetEvent(EventStartTime, EventEndTime, EventDepth, Event);
			return InParameters.FilterExecutor->ApplyFilters(FilterContext);
		},

		// Found Predicate
		InFoundPredicate,

		// Payload Matched Predicate
		TTimingEventSearch<TraceServices::FLoadTimeProfilerCpuEvent>::NoMatch

	); // Search
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FLoadingTimingTrack::HasCustomFilter() const
{
	return FilterConfigurator.IsValid() && !FilterConfigurator->IsEmpty();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingTimingTrack::SetFilterConfigurator(TSharedPtr<FFilterConfigurator> InFilterConfigurator)
{
	if (FilterConfigurator != InFilterConfigurator)
	{
		FilterConfigurator = InFilterConfigurator;
		SetDirtyFlag();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TOptional<TraceServices::FLoadTimeProfilerCpuEvent> FLoadingTimingTrack::GetLoadTimeProfilerCpuEvent(const TSharedPtr<const ITimingEvent> InSelectedEvent) const
{
	if (!InSelectedEvent.IsValid())
	{
		return {};
	}

	// The end time of an open event grows as the analysis advances, so the event can end later than the selected one.
	auto MatchEvent = [&InSelectedEvent](double InStartTime, double InEndTime, uint32 InDepth)
	{
		return InDepth == InSelectedEvent->GetDepth()
			&& InStartTime == InSelectedEvent->GetStartTime()
			&& InEndTime >= InSelectedEvent->GetEndTime();
	};

	FTimingEventSearchParameters SearchParameters(InSelectedEvent->GetStartTime(), InSelectedEvent->GetEndTime(), ETimingEventSearchFlags::StopAtFirstMatch, MatchEvent);

	TOptional<TraceServices::FLoadTimeProfilerCpuEvent> FoundCpuEvent;
	FindLoadTimeProfilerCpuEvent(SearchParameters,
		[&FoundCpuEvent]
		(double InFoundStartTime, double InFoundEndTime, uint32 InFoundDepth, const TraceServices::FLoadTimeProfilerCpuEvent& InFoundEvent)
		{
			FoundCpuEvent = InFoundEvent;
		});

	return FoundCpuEvent;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// Each load of a package has its own FPackageInfo. The names are stored in the session's string store, so equal names have equal pointers.
static bool IsSamePackageName(const TraceServices::FPackageInfo* A, const TraceServices::FPackageInfo* B)
{
	if (A == B)
	{
		return true;
	}
	return A && B && A->Name && A->Name == B->Name;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// Classes with the same name can have separate FClassInfo records, but their names are in the session's string store, so equal names have equal pointers.
// The analysis sets the class of an export when its creation ends, so it is read when the predicate runs.
static const TCHAR* GetExportClassName(const TraceServices::FPackageExportInfo* Export)
{
	return Export && Export->Class ? Export->Class->Name : nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static FLoadingEventFilter::FLoadingTrackPredicate GetEventPredicate(const TraceServices::FLoadTimeProfilerCpuEvent& InEvent, ELoadingColorSchema Schema)
{
	using namespace TraceServices;

	switch (Schema)
	{
	case ELoadingColorSchema::EventType:
		return [Type = InEvent.EventType](const FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return Event.EventType == Type;
		};
	case ELoadingColorSchema::PackageName:
		return [Package = InEvent.Package](const FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return IsSamePackageName(Event.Package, Package);
		};
	case ELoadingColorSchema::ExportClassName:
		return [Export = InEvent.Export](const FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return GetExportClassName(Event.Export) == GetExportClassName(Export);
		};
	case ELoadingColorSchema::PackageAndExportClassName:
		return [Package = InEvent.Package, Export = InEvent.Export](const FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return IsSamePackageName(Event.Package, Package)
				&& GetExportClassName(Event.Export) == GetExportClassName(Export);
		};
	default:
		return [](const FLoadTimeProfilerCpuEvent& Event) -> bool
		{
			return true;
		};
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<ITimingEventFilter> FLoadingTimingTrack::GetFilterByEvent(const TSharedPtr<const ITimingEvent> InTimingEvent) const
{
	if (InTimingEvent.IsValid() && SharedState.IsEventFilterCreatedFrom(*InTimingEvent))
	{
		return nullptr;
	}
	return MakeEventFilter(InTimingEvent);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FLoadingEventFilter> FLoadingTimingTrack::MakeEventFilter(const TSharedPtr<const ITimingEvent>& InTimingEvent) const
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (!Session.IsValid())
	{
		return nullptr;
	}

	if (!InTimingEvent.IsValid() || !InTimingEvent->CheckTrack(this))
	{
		return nullptr;
	}

	TOptional<TraceServices::FLoadTimeProfilerCpuEvent> CpuEvent = GetLoadTimeProfilerCpuEvent(InTimingEvent);
	if (!CpuEvent.IsSet())
	{
		return nullptr;
	}

	TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

	const ELoadingColorSchema Schema = SharedState.GetColorSchema();

	// The request group track is highlighted only when the events are matched by package.
	FLoadingEventFilter::FRequestTrackPredicate RequestPredicate;
	if (CpuEvent->Package && (Schema == ELoadingColorSchema::PackageName || Schema == ELoadingColorSchema::PackageAndExportClassName))
	{
		RequestPredicate = [RequestId = CpuEvent->Package->RequestId](const FRequestEventFilterContext& Context) -> bool
		{
			return Context.RequestId == RequestId;
		};
	}

	TSharedRef<FLoadingEventFilter> EventFilter = MakeShared<FLoadingEventFilter>(GetEventPredicate(CpuEvent.GetValue(), Schema), MoveTemp(RequestPredicate));
	EventFilter->SetSourceEvent(InTimingEvent);
	return EventFilter;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler

#undef LOCTEXT_NAMESPACE
