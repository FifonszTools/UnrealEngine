// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Map.h"
#include "Templates/SharedPointer.h"

// TraceInsightsCore
#include "InsightsCore/Timing/ViewModels/ITimingViewExtender.h"
#include "InsightsCore/Timing/ViewModels/ITimingViewSession.h"

class FMenuBuilder;
class ITimingEvent;

namespace TraceServices
{
	struct FLoadTimeProfilerCpuEvent;
	class IAnalysisSession;
}

namespace UE::Insights::TimingProfiler
{
	class STimingView;
}

namespace UE::Insights::LoadingProfiler
{

class FLoadingTimingTrack;
class FRequestGroupTrack;

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Selects how the events in the loading tracks are named and which events are highlighted together. */
enum class ELoadingColorSchema
{
	EventType,
	PackageName,
	ExportClassName,
	PackageAndExportClassName,
};

////////////////////////////////////////////////////////////////////////////////////////////////////

class FLoadingSharedState : public UE::Insights::Timing::ITimingViewExtender, public TSharedFromThis<FLoadingSharedState>
{
public:
	explicit FLoadingSharedState(UE::Insights::TimingProfiler::STimingView* InTimingView);
	virtual ~FLoadingSharedState() = default;

	//////////////////////////////////////////////////
	// ITimingViewExtender interface

	virtual void OnBeginSession(UE::Insights::Timing::ITimingViewSession& InSession) override;
	virtual void OnEndSession(UE::Insights::Timing::ITimingViewSession& InSession) override;
	virtual void Tick(const UE::Insights::Timing::FTimingViewExtenderTickParams& Params) override;
	virtual void ExtendOtherTracksFilterMenu(UE::Insights::Timing::ITimingViewSession& InSession, FMenuBuilder& InMenuBuilder) override;

	//////////////////////////////////////////////////

	void BindCommands();

	const TCHAR* GetEventName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const;
	void SetColorSchema(ELoadingColorSchema Schema);
	ELoadingColorSchema GetColorSchema() const { return ColorSchema; }

	/** Returns true if the timing view's event filter is a FLoadingEventFilter created from InEvent. */
	bool IsEventFilterCreatedFrom(const ITimingEvent& InEvent) const;

	TSharedPtr<FLoadingTimingTrack> GetLoadingTrack(uint32 InThreadId)
	{
		TSharedPtr<FLoadingTimingTrack>* TrackPtrPtr = LoadingTracks.Find(InThreadId);
		return TrackPtrPtr ? *TrackPtrPtr : nullptr;
	}

	bool IsAllLoadingTracksToggleOn() const { return bShowHideAllLoadingTracks; }
	void SetAllLoadingTracksToggle(bool bOnOff);
	void ShowAllLoadingTracks() { SetAllLoadingTracksToggle(true); }
	void HideAllLoadingTracks() { SetAllLoadingTracksToggle(false); }
	void ShowHideAllLoadingTracks() { SetAllLoadingTracksToggle(!IsAllLoadingTracksToggleOn()); }

private:
	const TCHAR* GetEventNameByEventType(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const;
	const TCHAR* GetEventNameByPackageName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const;
	const TCHAR* GetEventNameByExportClassName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const;
	const TCHAR* GetEventNameByPackageAndExportClassName(uint32 Depth, const TraceServices::FLoadTimeProfilerCpuEvent& Event) const;

private:
	UE::Insights::TimingProfiler::STimingView* TimingView;

	bool bShowHideAllLoadingTracks;
	ELoadingColorSchema ColorSchema = ELoadingColorSchema::PackageName;

	/** Maps thread id to track pointer. */
	TMap<uint32, TSharedPtr<FLoadingTimingTrack>> LoadingTracks;

	/** Shows the load request groups. */
	TSharedPtr<FRequestGroupTrack> RequestGroupTrack;

	/** The mod count of the requests timeline when the request group track was last marked dirty. */
	uint64 RequestsTimelineModCount = 0;

	uint64 LoadTimeProfilerTimelineCount;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::LoadingProfiler
