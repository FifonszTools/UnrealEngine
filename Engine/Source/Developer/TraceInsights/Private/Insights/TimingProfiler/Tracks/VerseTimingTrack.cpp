// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseTimingTrack.h"

// TraceInsightsCore
#include "InsightsCore/Common/TimeUtils.h"
#include "InsightsCore/Timing/ViewModels/TimingTrackViewport.h"
#include "InsightsCore/Timing/ViewModels/TooltipDrawState.h"

// TraceServices
#include "TraceServices/Model/AnalysisSession.h"

// TraceInsights
#include "Insights/InsightsManager.h"
#include "Insights/TimingProfiler/ViewModels/ThreadTimingSharedState.h"
#include "Insights/TimingProfiler/ViewModels/VerseCallSites.h"
#include "Insights/ViewModels/ThreadTrackEvent.h"
#include "Insights/Widgets/STimingView.h"

#define LOCTEXT_NAMESPACE "UE::Insights::TimingProfiler::VerseTimingTrack"

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////
// FVerseTimingTrack
////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_RTTI(FVerseTimingTrack)

////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseTimingTrack::PreUpdate(const ITimingTrackUpdateContext& Context)
{
	// Read before the base class rebuilds the draw state, so a mode change applies on the same update.
	VerseTimerNameMode = FInsightsManager::Get()->GetSettings().GetVerseTimerNameDisplayMode();

	FThreadTimingTrackImpl::PreUpdate(Context);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FStringView FVerseTimingTrack::GetTimerDisplayName(const TraceServices::FTimingProfilerTimer& Timer) const
{
	if (Timer.Name == nullptr)
	{
		return FStringView();
	}

	return GetVerseTimerDisplayName(Timer.Name, VerseTimerNameMode);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseTimingTrack::PreInitTooltip(FTooltipDrawState& InOutTooltip, const TraceServices::FTimingProfilerTimer& Timer) const
{
	// The scope path is dropped from the title in the shortened modes, so surface it here.
	FVerseNameParts NameParts;
	if (VerseTimerNameMode != EVerseTimerNameDisplayMode::Full &&
		Timer.Name != nullptr &&
		SplitQualifiedVerseName(Timer.Name, NameParts))
	{
		InOutTooltip.AddNameValueTextLine(TEXTVIEW("Verse Path:"), NameParts.ScopePath);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const TraceServices::FTimingProfilerTimer* FVerseTimingTrack::FindParentTimer(const TraceServices::ITimingProfilerTimerReader& TimerReader, const FThreadTrackEvent& Event) const
{
	const TraceServices::FTimingProfilerTimer* ParentTimer = nullptr;
	if (Event.GetDepth() > 0)
	{
		ReadTimeline([&Event, &TimerReader, &ParentTimer](const TraceServices::ITimingProfilerProvider::Timeline& Timeline)
		{
			TimelineEventInfo ParentInfo;
			if (Timeline.GetEventInfo((Event.GetStartTime() + Event.GetEndTime()) / 2, 0, Event.GetDepth() - 1, ParentInfo))
			{
				ParentTimer = TimerReader.GetTimer(ParentInfo.Event.TimerIndex);
			}
		});
	}
	return ParentTimer;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FVerseTimingTrack::FindEventCallSite(const TraceServices::ITimingProfilerProvider& TimingProfilerProvider, const FThreadTrackEvent& Event, FVerseSpanCallSite& OutCallSite) const
{
	const TraceServices::ITimingProfilerTimerReader& TimerReader = TimingProfilerProvider.GetTimerReader();
	const TraceServices::FTimingProfilerTimer* Timer = TimerReader.GetTimer(Event.GetTimerId());
	if (!Timer)
	{
		return false;
	}
	// The native of a ">native" leaf is the event above it. Matching the native's depth leaves out the native's calls from the callbacks
	// it runs, including recursive calls from the same caller.
	if (IsVerseNativeLeaf(*Timer) && Event.GetDepth() > 0)
	{
		OutCallSite = FindVerseCallSiteInSpan(TimingProfilerProvider, Event.GetStartTime(), Event.GetEndTime(), Event.GetDepth() - 1);
	}
	else if (IsVerseNativeTimer(TimingProfilerProvider, Timer->Id))
	{
		OutCallSite = FindVerseCallSiteInSpan(TimingProfilerProvider, Event.GetStartTime(), Event.GetEndTime(), Event.GetDepth());
	}
	return OutCallSite.CallSite.IsSet() || OutCallSite.bSampleLimitReached;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FVerseTimingTrack::FindEventSource(const TraceServices::ITimingProfilerTimerReader& TimerReader, const FThreadTrackEvent& Event, FVerseSourceLocation& OutLocation) const
{
	const TraceServices::FTimingProfilerTimer* Timer = TimerReader.GetTimer(Event.GetTimerId());
	if (!Timer || IsVerseNativeLeaf(*Timer))
	{
		return false;
	}

	// A ">bytecode" leaf opens the function above it at the sampled line.
	const bool bIsBytecodeLeaf = IsVerseBytecodeLeaf(*Timer);
	const TraceServices::FTimingProfilerTimer* Function = bIsBytecodeLeaf ? FindParentTimer(TimerReader, Event) : Timer;
	if (!Function)
	{
		return false;
	}
	const uint32 SampleLine = bIsBytecodeLeaf ? ReadVerseSampleLine(TimerReader.GetMetadata(Event.GetTimerIndex())) : 0;

	OutLocation.FunctionName = FString(GetTimerDisplayName(*Function));
	OutLocation.File = Function->File ? Function->File : TEXT("");
	OutLocation.Line = SampleLine != 0 ? SampleLine : Function->Line;
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseTimingTrack::PostInitTooltip(FTooltipDrawState& InOutTooltip, const FThreadTrackEvent& TooltipEvent, const TraceServices::IAnalysisSession& Session, const TCHAR* TimerName) const
{
	const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = TraceServices::ReadTimingProfilerProvider(Session);
	if (!TimingProfilerProvider)
	{
		return;
	}

	FVerseSpanCallSite CallSite;
	if (!FindEventCallSite(*TimingProfilerProvider, TooltipEvent, CallSite))
	{
		return;
	}
	const FString CalledFrom = GetVerseSpanCallSiteText(*TimingProfilerProvider, CallSite);
	if (!CalledFrom.IsEmpty())
	{
		InOutTooltip.AddNameValueTextLine(TEXTVIEW("Called from:"), CalledFrom);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseTimingTrack::BuildContextMenu(FMenuBuilder& MenuBuilder)
{
	FThreadTimingTrackImpl::BuildContextMenu(MenuBuilder);

	const STimingView* TimingView = GetSharedState().GetTimingView();
	const TSharedPtr<const ITimingEvent> HoveredEvent = TimingView ? TimingView->GetHoveredEvent() : nullptr;
	if (!HoveredEvent.IsValid() || !HoveredEvent->CheckTrack(this) || !HoveredEvent->Is<FThreadTrackEvent>())
	{
		return;
	}

	bool bHasCallSite = false;
	FVerseSpanCallSite CallSite;
	bool bHasSource = false;
	FVerseSourceLocation Source;
	ReadTimers([this, &bHasCallSite, &CallSite, &bHasSource, &Source, &Event = HoveredEvent->As<FThreadTrackEvent>()](const TraceServices::ITimingProfilerProvider& TimingProfilerProvider, const TraceServices::ITimingProfilerTimerReader& TimerReader)
	{
		bHasCallSite = FindEventCallSite(TimingProfilerProvider, Event, CallSite);
		bHasSource = !bHasCallSite && FindEventSource(TimerReader, Event, Source);
	});

	if (bHasCallSite)
	{
		AddVerseSpanCallSiteMenuSection(MenuBuilder, CallSite);
	}
	else if (bHasSource)
	{
		AddVerseSourceMenuSection(MenuBuilder, Source);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FVerseSamplePointsTrackBuilder
////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseSamplePointsTrackBuilder::AddSamplePoint(double Time, TraceServices::EVerseSampleType Type)
{
	constexpr FLinearColor BytecodeSampleColor = MakeTimePointColor(0x7FD65CFF); // Green
	constexpr FLinearColor NativeSampleColor = MakeTimePointColor(0xFFA24BFF); // Orange

	AddTimePoint(Time, Type == TraceServices::EVerseSampleType::Bytecode ? BytecodeSampleColor : NativeSampleColor);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FString FVerseSamplePointsTrackBuilder::MakeLabel(double NextPointTime) const
{
	if (NextPointTime < 0.0)
	{
		return FString();
	}

	return FormatTimeMs(NextPointTime - GetLastPointTime(), 3, true);
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FVerseSamplePointsTimingTrack
////////////////////////////////////////////////////////////////////////////////////////////////////

INSIGHTS_IMPLEMENT_RTTI(FVerseSamplePointsTimingTrack)

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FVerseSamplePointsTimingTrack::AreLinesExtended(const FTimingTrackViewport& Viewport) const
{
	constexpr double MaxViewportSizeForExtendedLines = 0.5;
	return GetSharedState().AreVerseSamplePointsExtendedLinesVisible() &&
		Viewport.GetDuration() < MaxViewportSizeForExtendedLines;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FVerseSamplePointsTimingTrack::PreUpdate(const ITimingTrackUpdateContext& Context)
{
	const FTimingTrackViewport& Viewport = Context.GetViewport();
	if (IsDirty() || Viewport.IsHorizontalViewportDirty())
	{
		ClearDirtyFlag();

		TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
		if (Session.IsValid())
		{
			const TraceServices::ITimingProfilerProvider* TimingProfilerProvider = TraceServices::ReadTimingProfilerProvider(*Session.Get());
			if (TimingProfilerProvider)
			{
				TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());

				FVerseSamplePointsTrackBuilder Builder(*this, Viewport, Context.GetGeometry().Scale);

				// Look one sample point past the viewport, to measure the gap after the last visible one.
				const double ViewportEndTime = Viewport.GetEndTime();
				double NextSampleTime = -1.0;

				TimingProfilerProvider->EnumerateVerseSamplePoints(Viewport.GetStartTime(), Viewport.GetMaxValidTime(),
					[&Builder, &NextSampleTime, ViewportEndTime](const TraceServices::FVerseSamplePoint& SamplePoint)
					{
						if (SamplePoint.Time > ViewportEndTime)
						{
							NextSampleTime = SamplePoint.Time;
							return TraceServices::EEnumerateResult::Stop;
						}

						Builder.AddSamplePoint(SamplePoint.Time, SamplePoint.Type);
						return TraceServices::EEnumerateResult::Continue;
					});

				Builder.Flush(NextSampleTime);
			}
		}

		SetNumLanes(Boxes.Num() ? 1 : 0);
	}

	UpdateTrackHeight(Context);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler

#undef LOCTEXT_NAMESPACE
