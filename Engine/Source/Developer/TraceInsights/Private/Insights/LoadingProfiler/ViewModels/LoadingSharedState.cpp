// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoadingSharedState.h"

#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"

// TraceServices
#include "TraceServices/Containers/Timelines.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/LoadTimeProfiler.h"
#include "TraceServices/Model/Threads.h"

// TraceInsights
#include "Insights/LoadingProfiler/Tracks/LoadingTimingTrack.h"
#include "Insights/LoadingProfiler/Tracks/RequestGroupTrack.h"
#include "Insights/LoadingProfiler/ViewModels/LoadingEventFilter.h"
#include "Insights/LoadingProfiler/ViewModels/LoadingTimingViewCommands.h"
#include "Insights/Widgets/STimingView.h"

// TraceInsights
#include "Insights/IUnrealInsightsModule.h"

#define LOCTEXT_NAMESPACE "UE::Insights::LoadingProfiler"

namespace UE::Insights::LoadingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

FLoadingSharedState::FLoadingSharedState(UE::Insights::TimingProfiler::STimingView* InTimingView)
	: TimingView(InTimingView)
	, bShowHideAllLoadingTracks(false)
	//, LoadingTracks
	, LoadTimeProfilerTimelineCount(0)
{
	check(TimingView != nullptr);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::OnBeginSession(UE::Insights::Timing::ITimingViewSession& InSession)
{
	if (&InSession != TimingView)
	{
		return;
	}

	if (TimingView->GetName() == FInsightsManagerTabs::LoadingProfilerTabId)
	{
		bShowHideAllLoadingTracks = true;
	}
	else
	{
		bShowHideAllLoadingTracks = false;
	}

	LoadingTracks.Reset();

	LoadTimeProfilerTimelineCount = 0;
	RequestsTimelineModCount = 0;

	SetColorSchema(ELoadingColorSchema::PackageName);

	RequestGroupTrack = MakeShared<FRequestGroupTrack>(TEXT("Load Requests"), *this);
	RequestGroupTrack->SetOrder(FTimingTrackOrder::Cpu - 3000);
	RequestGroupTrack->SetVisibilityFlag(bShowHideAllLoadingTracks);
	InSession.AddScrollableTrack(RequestGroupTrack);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::OnEndSession(UE::Insights::Timing::ITimingViewSession& InSession)
{
	if (&InSession != TimingView)
	{
		return;
	}

	bShowHideAllLoadingTracks = false;

	LoadingTracks.Reset();
	RequestGroupTrack.Reset();

	LoadTimeProfilerTimelineCount = 0;
	RequestsTimelineModCount = 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::Tick(const UE::Insights::Timing::FTimingViewExtenderTickParams& Params)
{
	if (!Params.AnalysisSession)
	{
		return;
	}

	UE::Insights::Timing::ITimingViewSession& InSession = Params.Session;
	const TraceServices::IAnalysisSession& InAnalysisSession = *Params.AnalysisSession;

	if (&InSession != TimingView)
	{
		return;
	}

	const TraceServices::ILoadTimeProfilerProvider* LoadTimeProfilerProvider = TraceServices::ReadLoadTimeProfilerProvider(InAnalysisSession);
	if (LoadTimeProfilerProvider)
	{
		TraceServices::FAnalysisSessionReadScope SessionReadScope(InAnalysisSession);

		const uint64 CurrentLoadTimeProfilerTimelineCount = LoadTimeProfilerProvider->GetTimelineCount();
		if (CurrentLoadTimeProfilerTimelineCount != LoadTimeProfilerTimelineCount)
		{
			LoadTimeProfilerTimelineCount = CurrentLoadTimeProfilerTimelineCount;

			// Iterate through threads.
			const TraceServices::IThreadProvider& ThreadProvider = TraceServices::ReadThreadProvider(InAnalysisSession);
			ThreadProvider.EnumerateThreads([this, &InSession, LoadTimeProfilerProvider](const TraceServices::FThreadInfo& ThreadInfo)
				{
					// Check available Asset Loading tracks.
					uint32 LoadingTimelineIndex;
					if (LoadTimeProfilerProvider->GetCpuThreadTimelineIndex(ThreadInfo.Id, LoadingTimelineIndex))
					{
						if (!LoadingTracks.Contains(LoadingTimelineIndex))
						{
							//const TCHAR* const GroupName = ThreadInfo.GroupName ? ThreadInfo.GroupName : ThreadInfo.Name;
							const FString TrackName(ThreadInfo.Name && *ThreadInfo.Name ? FString::Printf(TEXT("Loading - %s"), ThreadInfo.Name) : FString::Printf(TEXT("Loading - Thread %u"), ThreadInfo.Id));
							TSharedRef<FLoadingTimingTrack> LoadingThreadTrack = MakeShared<FLoadingTimingTrack>(*this, LoadingTimelineIndex, TrackName);
							static_assert(FTimingTrackOrder::GroupRange > 1000, "Order group range too small");
							LoadingThreadTrack->SetOrder(FTimingTrackOrder::Cpu - 1000 + LoadingTracks.Num() * 10);
							LoadingThreadTrack->SetVisibilityFlag(bShowHideAllLoadingTracks);
							InSession.AddScrollableTrack(LoadingThreadTrack);
							LoadingTracks.Add(LoadingTimelineIndex, LoadingThreadTrack);
						}
					}
				});
		}

		if (RequestGroupTrack)
		{
			// Request group events change after they are added (end time, request), so the track is redrawn when the timeline changes.
			LoadTimeProfilerProvider->ReadRequestsTimeline([this](const TraceServices::ILoadTimeProfilerProvider::RequestsTimeline& Timeline)
				{
					const uint64 ModCount = Timeline.GetModCount();
					if (ModCount != RequestsTimelineModCount)
					{
						RequestsTimelineModCount = ModCount;
						RequestGroupTrack->SetDirtyFlag();
					}
				});
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::ExtendOtherTracksFilterMenu(UE::Insights::Timing::ITimingViewSession& InSession, FMenuBuilder& InOutMenuBuilder)
{
	if (&InSession != TimingView)
	{
		return;
	}

	InOutMenuBuilder.BeginSection("Asset Loading", LOCTEXT("ContextMenu_Section_AssetLoading", "Asset Loading"));
	{
		InOutMenuBuilder.AddMenuEntry(FLoadingTimingViewCommands::Get().ShowHideAllLoadingTracks);
	}
	InOutMenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::BindCommands()
{
	FLoadingTimingViewCommands::Register();

	TSharedPtr<FUICommandList> CommandList = TimingView->GetCommandList();
	ensure(CommandList.IsValid());

	CommandList->MapAction(
		FLoadingTimingViewCommands::Get().ShowHideAllLoadingTracks,
		FExecuteAction::CreateSP(this, &FLoadingSharedState::ShowHideAllLoadingTracks),
		FCanExecuteAction(),
		FIsActionChecked::CreateSP(this, &FLoadingSharedState::IsAllLoadingTracksToggleOn));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::SetAllLoadingTracksToggle(bool bOnOff)
{
	bShowHideAllLoadingTracks = bOnOff;

	for (const auto& KV : LoadingTracks)
	{
		FLoadingTimingTrack& Track = *KV.Value;
		Track.SetVisibilityFlag(bShowHideAllLoadingTracks);
	}

	if (RequestGroupTrack)
	{
		RequestGroupTrack->SetVisibilityFlag(bShowHideAllLoadingTracks);
	}

	TimingView->HandleTrackVisibilityChanged();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* FLoadingSharedState::GetEventNameByEventType(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
{
	if (Event.Export)
	{
		return TraceServices::GetLoadTimeProfilerObjectEventTypeString(Event.EventType);
	}
	else
	{
		return TEXT("ProcessPackageHeader");
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* FLoadingSharedState::GetEventNameByPackageName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
{
	return Event.Package ? Event.Package->Name : TEXT("");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* FLoadingSharedState::GetEventNameByExportClassName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
{
	return Event.Export && Event.Export->Class ? Event.Export->Class->Name : TEXT("");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* FLoadingSharedState::GetEventNameByPackageAndExportClassName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
{
	if (Depth == 0)
	{
		if (Event.Package)
		{
			return Event.Package->Name;
		}
	}

	if (Event.Export && Event.Export->Class)
	{
		return Event.Export->Class->Name;
	}

	return TEXT("");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* FLoadingSharedState::GetEventName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const
{
	switch (ColorSchema)
	{
	case ELoadingColorSchema::EventType:
		return GetEventNameByEventType(Depth, Event);
	case ELoadingColorSchema::PackageName:
		return GetEventNameByPackageName(Depth, Event);
	case ELoadingColorSchema::ExportClassName:
		return GetEventNameByExportClassName(Depth, Event);
	case ELoadingColorSchema::PackageAndExportClassName:
		return GetEventNameByPackageAndExportClassName(Depth, Event);
	}
	return TEXT("");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FLoadingSharedState::SetColorSchema(ELoadingColorSchema Schema)
{
	ColorSchema = Schema;

	for (const auto& KV : LoadingTracks)
	{
		FLoadingTimingTrack& Track = *KV.Value;
		Track.SetDirtyFlag();
	}

	// A highlight created from a loading track event depends on the color schema, so it is recreated for the new one.
	const TSharedPtr<ITimingEventFilter> EventFilter = TimingView->GetEventFilter();
	if (EventFilter.IsValid() && EventFilter->Is<FLoadingEventFilter>())
	{
		const TSharedPtr<const ITimingEvent> SourceEvent = EventFilter->As<FLoadingEventFilter>().GetSourceEvent();
		if (SourceEvent.IsValid() && SourceEvent->GetTrack()->Is<FLoadingTimingTrack>())
		{
			TimingView->SetEventFilter(SourceEvent->GetTrack()->As<FLoadingTimingTrack>().MakeEventFilter(SourceEvent));
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FLoadingSharedState::IsEventFilterCreatedFrom(const ITimingEvent& InEvent) const
{
	const TSharedPtr<ITimingEventFilter> EventFilter = TimingView->GetEventFilter();
	return EventFilter.IsValid()
		&& EventFilter->Is<FLoadingEventFilter>()
		&& EventFilter->As<FLoadingEventFilter>().IsCreatedFrom(InEvent);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler

#undef LOCTEXT_NAMESPACE
