// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "STimingView.h"

#include "DesktopPlatformModule.h"
#include "Features/IModularFeatures.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Text/STextBlock.h"

// TraceAnalysis
#include "Trace/DataStream.h"
#include "Trace/OutDataStream.h"
#include "Trace/StoreClient.h"

// TraceServices
#include "Common/ProviderLock.h"
#include "TraceServices/Model/Regions.h"
#include "TraceServices/TraceTrimmer.h"

// TraceInsightsCore
#include "InsightsCore/Common/Log.h"
#include "InsightsCore/Common/Stopwatch.h"
#include "InsightsCore/Common/TimeUtils.h"
#include "InsightsCore/Filter/ViewModels/FilterConfigurator.h"
#include "InsightsCore/Filter/ViewModels/TimeFilterValueConverter.h"
#include "InsightsCore/Timing/ViewModels/BaseTimingTrack.h"
#include "InsightsCore/Timing/ViewModels/GraphSeries.h"
#include "InsightsCore/Timing/ViewModels/GraphTrack.h"
#include "InsightsCore/Timing/ViewModels/ITimingViewExtender.h"
#include "InsightsCore/Timing/ViewModels/TimingEvent.h"

// TraceInsights
#include "Insights/Common/InsightsAnalytics.h"
#include "Insights/InsightsManager.h"
#include "Insights/InsightsSettings.h"
#include "Insights/InsightsStyle.h"
#include "Insights/IUnrealInsightsModule.h"
#include "Insights/LoadingProfiler/ViewModels/LoadingSharedState.h"
#include "Insights/TimingProfiler/GraphTracks/TimingGraphTrack.h"
#include "Insights/TimingProfiler/Models/UserAnnotation.h"
#include "Insights/TimingProfiler/Models/UserAnnotationStore.h"
#include "Insights/TimingProfiler/TimingProfilerManager.h"
#include "Insights/TimingProfiler/Tracks/MarkersTimingTrack.h"
#include "Insights/TimingProfiler/Tracks/RegionsTimingTrack.h"
#include "Insights/TimingProfiler/Tracks/ThreadTimingTrack.h"
#include "Insights/TimingProfiler/UserAnnotationsTimingViewExtender.h"
#include "Insights/TimingProfiler/ViewModels/FileActivitySharedState.h"
#include "Insights/TimingProfiler/ViewModels/FrameTimingTrack.h"
#include "Insights/TimingProfiler/ViewModels/ThreadTimingSharedState.h"
#include "Insights/TimingProfiler/ViewModels/TimerFilters.h"
#include "Insights/TimingProfiler/ViewModels/TimingRegionsSharedState.h"
#include "Insights/TimingProfiler/ViewModels/VerseTimerName.h"
#include "Insights/TimingProfiler/Widgets/GoToFrameTimingViewFeature.h"
#include "Insights/TimingProfiler/Widgets/STimersView.h"
#include "Insights/TimingProfiler/Widgets/STimingProfilerWindow.h"
#include "Insights/TimingProfilerCommon.h"
#include "Insights/TraceInsightsModule.h"
#include "Insights/ViewModels/ThreadTrackEvent.h"
#include "Insights/Widgets/SLogView.h"
#include "Insights/Widgets/SPanelHelpButton.h"
#include "Insights/Widgets/TimingViewServices.h"

#include <functional>
#include <limits>

#define LOCTEXT_NAMESPACE "UE::Insights::TimingProfiler::STimingView"

////////////////////////////////////////////////////////////////////////////////////////////////////

class FScopedLog
{
public:
	FScopedLog(const TCHAR* InName, double InMinDuration = 0.001)
		: Name(InName), MinDuration(InMinDuration)
	{
		Stopwatch.Start();
	}

	~FScopedLog()
	{
		Stopwatch.Stop();
		const double Duration = Stopwatch.GetAccumulatedTime();
		if (Duration > MinDuration)
		{
			UE_LOGF(LogInsights, Log, "%ls took %.3f seconds.", Name, Duration);
		}
	}

private:
	UE::Insights::FStopwatch Stopwatch;
	const TCHAR* Name;
	double MinDuration = 0.0;
};

#define INSIGHTS_SCOPED_LOG(Name) \
	FScopedLog ScopedLog(TEXT(#Name));

////////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE::Insights::TimingProfiler
{

////////////////////////////////////////////////////////////////////////////////////////////////////

STimingView::STimingView()
	: FrameSharedState(MakeShared<FFrameSharedState>(this))
	, ThreadTimingSharedState(MakeShared<FThreadTimingSharedState>(this))
	, LoadingSharedState(MakeShared<LoadingProfiler::FLoadingSharedState>(this))
	, FileActivitySharedState(MakeShared<FFileActivitySharedState>(this))
	, TimingRegionsSharedState(MakeShared<FTimingRegionsSharedState>(this))
	, MarkersTrack(MakeShared<FMarkersTimingTrack>())
{
	IModularFeatures::Get().RegisterModularFeature(Timing::TimingViewExtenderFeatureName, FrameSharedState.Get());
	IModularFeatures::Get().RegisterModularFeature(Timing::TimingViewExtenderFeatureName, ThreadTimingSharedState.Get());
	IModularFeatures::Get().RegisterModularFeature(Timing::TimingViewExtenderFeatureName, LoadingSharedState.Get());
	IModularFeatures::Get().RegisterModularFeature(Timing::TimingViewExtenderFeatureName, FileActivitySharedState.Get());
	IModularFeatures::Get().RegisterModularFeature(Timing::TimingViewExtenderFeatureName, TimingRegionsSharedState.Get());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

STimingView::~STimingView()
{
	ShutdownSession();

	IModularFeatures::Get().UnregisterModularFeature(Timing::TimingViewExtenderFeatureName, TimingRegionsSharedState.Get());
	IModularFeatures::Get().UnregisterModularFeature(Timing::TimingViewExtenderFeatureName, FileActivitySharedState.Get());
	IModularFeatures::Get().UnregisterModularFeature(Timing::TimingViewExtenderFeatureName, LoadingSharedState.Get());
	IModularFeatures::Get().UnregisterModularFeature(Timing::TimingViewExtenderFeatureName, ThreadTimingSharedState.Get());
	IModularFeatures::Get().UnregisterModularFeature(Timing::TimingViewExtenderFeatureName, FrameSharedState.Get());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetParentTab(const TWeakPtr<SDockTab>& InParentTab)
{
	if (FallbackHelpButton.IsValid())
	{
		FallbackHelpButton->SetParentTab(InParentTab);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FPanelHelpContent STimingView::GetPanelHelpContent()
{
	FPanelHelpContent Content;
	Content.Title = NSLOCTEXT("InsightsPanelHelp", "TimingView_Title", "Timing View");

	Content.WhatLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_What1", "A box is a timing event. Its width is how much time it took."));
	Content.WhatLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_What2", "Time runs left to right. Each track contains many timing events from one source, usually a thread."));
	Content.WhatLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_What3", "A timing event displayed below another timing event is running in the scope of the parent timing event."));

	Content.WhyLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Why1", "It shows which timing events occurred in a frame. Use the <PanelHelp.b>Timers</> panel to view the ranked totals."));
	Content.WhyLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Why2", "One wide timing event means a single expensive call."));
	Content.WhyLines.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Why3", "Many small timing events side by side mean the cost is spread out."));

	Content.Interactions.Add({
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Drag_Input", "Click+Drag time ruler"),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Drag_Effect", "Selects a time range. The <PanelHelp.b>Timers</>, <PanelHelp.b>Callers</> and <PanelHelp.b>Callees</> panels add up their numbers for that range.") });

	Content.Interactions.Add({
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Click_Input", "Click a box"),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Click_Effect", "Selects that timing event.") });

	Content.Interactions.Add({
		FText::Format(NSLOCTEXT("InsightsPanelHelp", "TimingView_How_CtrlClick_Input", "{0}+Click a box"), GetCtrlKeyLabel()),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_CtrlClick_Effect", "Selects the time range spanning from the previously selected timer to the clicked one.") });

	Content.Interactions.Add({
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Enter_Input", "Enter"),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Enter_Effect", "Narrows the selected time range to that timing event.") });

	Content.Interactions.Add({
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_F_Input", "F"),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_F_Effect", "Zooms to the selected timing event or time range.") });

	Content.Interactions.Add({
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Wheel_Input", "Mouse wheel"),
		NSLOCTEXT("InsightsPanelHelp", "TimingView_How_Wheel_Effect", "Zooms around the cursor.") });

	Content.WorkflowSteps.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Flow1", "Select a slow frame from the <PanelHelp.b>Frames</> panel."));
	Content.WorkflowSteps.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Flow2", "Find the widest timing event on each track: that is where the time went."));
	Content.WorkflowSteps.Add(NSLOCTEXT("InsightsPanelHelp", "TimingView_Flow3", "Select that timing event and press Enter, then read the <PanelHelp.b>Timers</> and <PanelHelp.b>Callees</> panels to see what it was made of."));

	TSharedPtr<FInsightsManager> InsightsManager = FInsightsManager::Get();
	const bool bUEFN = InsightsManager.IsValid() && InsightsManager->IsInSimplifiedMode();
	Content.DocsUrl = bUEFN
		? TEXT("https://dev.epicgames.com/documentation/fortnite/timing-insights-in-fortnite")
		: TEXT("https://dev.epicgames.com/documentation/en-us/unreal-engine/timing-insights-in-unreal-engine-5");
	return Content;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::Construct(const FArguments& InArgs, FName InViewName)
{
	AddFeature(MakeShared<FGoToFrameTimingViewFeature>(
		FGoToFrameTimingViewFeature::FOnShowFrameTrack::CreateSP(this, &STimingView::ShowFrameTrack)));

	SBaseTimingView::Construct(
		SBaseTimingView::FArguments()
		.SimplifiedMode(FInsightsManager::Get()->IsInSimplifiedMode()),
		InViewName);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FGraphTrack> STimingView::CreateMainGraphTrack()
{
	TSharedRef<FTimingGraphTrack> MainGraphTrack = MakeShared<FTimingGraphTrack>(SharedThis(this));
	MainGraphTrack->SetName(TEXT("Main Graph"));
	return MainGraphTrack;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ExtendToolbars(FToolBarBuilder& LeftToolbar, FToolBarBuilder& RightToolbar)
{
	// The help content describes this view as hosted by the Timing Profiler.
	if (GetName() == FInsightsManagerTabs::TimingProfilerTabId)
	{
		RightToolbar.BeginSection("PanelHelp");
		RightToolbar.AddWidget(
			SAssignNew(FallbackHelpButton, SPanelHelpButton)
			.OnGetContent_Static(&STimingView::GetPanelHelpContent)
			.bVisibleOnlyWhenTabWellHidden(true));
		RightToolbar.EndSection();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FFilterConfigurator> STimingView::MakeCustomFilterConfigurator(uint32 TimerId, double IntervalStart, double IntervalEnd)
{
	if (CustomFilterConfigurator.IsValid())
	{
		CustomFilterConfigurator.Reset();
	}

	CustomFilterConfigurator = MakeShared<FFilterConfigurator>();

	CustomFilterConfigurator->Add(MakeShared<FFilter>(
		static_cast<int32>(EFilterField::StartTime),
		LOCTEXT("StartTime", "Start Time"),
		LOCTEXT("StartTime", "Start Time"),
		EFilterDataType::Double,
		MakeShared<FTimeFilterValueConverter>(),
		FFilterService::Get()->GetDoubleOperators()));

	CustomFilterConfigurator->Add(MakeShared<FFilter>(
		static_cast<int32>(EFilterField::EndTime),
		LOCTEXT("EndTime", "End Time"),
		LOCTEXT("EndTime", "End Time"),
		EFilterDataType::Double,
		MakeShared<FTimeFilterValueConverter>(),
		FFilterService::Get()->GetDoubleOperators()));

	CustomFilterConfigurator->Add(MakeShared<FFilter>(
		static_cast<int32>(EFilterField::TimerId),
		LOCTEXT("TimerId", "Timer Id"),
		LOCTEXT("TimerId", "Timer Id"),
		EFilterDataType::Int64,
		nullptr,
		FFilterService::Get()->GetIntegerOperators()));

	FFilterConfiguratorNodePtr StartTimeNode = MakeShared<FFilterConfiguratorNode>(false);
	StartTimeNode->SetSelectedFilter(CustomFilterConfigurator->GetRootNode()->GetAvailableFilters()->GetData()[0]);
	StartTimeNode->SetTextBoxValue(FString::SanitizeFloat(IntervalStart));
	StartTimeNode->SetSelectedFilterOperator(MakeShared<FFilterOperator<double>>(EFilterOperator::Gte, TEXT(""), std::greater_equal<>()));

	FFilterConfiguratorNodePtr EndTimeNode = MakeShared<FFilterConfiguratorNode>(false);
	EndTimeNode->SetSelectedFilter(CustomFilterConfigurator->GetRootNode()->GetAvailableFilters()->GetData()[1]);
	EndTimeNode->SetTextBoxValue(FString::SanitizeFloat(IntervalEnd));

	EndTimeNode->SetSelectedFilterOperator(MakeShared<FFilterOperator<double>>(EFilterOperator::Lte, TEXT(""), std::less_equal<>()));
	FFilterConfiguratorNodePtr TimerIdNode = MakeShared<FFilterConfiguratorNode>(false);
	TimerIdNode->SetSelectedFilter(CustomFilterConfigurator->GetRootNode()->GetAvailableFilters()->GetData()[2]);
	TimerIdNode->SetTextBoxValue(FString::FromInt(TimerId));

	CustomFilterConfigurator->GetRootNode()->AddChildAndSetParent(StartTimeNode);
	CustomFilterConfigurator->GetRootNode()->AddChildAndSetParent(EndTimeNode);
	CustomFilterConfigurator->GetRootNode()->AddChildAndSetParent(TimerIdNode);
	CustomFilterConfigurator->GetRootNode()->ProcessFilter();

	return CustomFilterConfigurator;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::HideAllDefaultTracks()
{
	FrameSharedState->HideAllFrameTracks();
	LoadingSharedState->HideAllLoadingTracks();
	FileActivitySharedState->HideAllIoTracks();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddDefaultTracks()
{
	MarkersTrack->Reset();
	AddTopDockedTrack(MarkersTrack);

	if (GraphTrack.IsValid())
	{
		GraphTrack->Reset();
		GraphTrack->SetOrder(FTimingTrackOrder::First);
		constexpr double GraphTrackHeight = 200.0;
		GraphTrack->SetHeight(static_cast<float>(GraphTrackHeight));
		GraphTrack->GetSharedValueViewport().SetBaselineY(GraphTrackHeight - 1.0);
		GraphTrack->GetSharedValueViewport().SetScaleY(GraphTrackHeight / 0.1); // 100ms
		GetMainTimingGraphTrack()->AddDefaultFrameSeries();
		GraphTrack->SetVisibilityFlag(false);
		AddTopDockedTrack(GraphTrack);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::GetExtraDebugInfoLines(TArray<FString>& OutLines) const
{
	// Display time markers stats.
	if (MarkersTrack->IsVisible())
	{
		OutLines.Add(FString::Format(TEXT("{0} logs : {1} boxes, {2} texts"),
		{
			FText::AsNumber(MarkersTrack->GetNumLogMessages()).ToString(),
			FText::AsNumber(MarkersTrack->GetNumBoxes()).ToString(),
			FText::AsNumber(MarkersTrack->GetNumTexts()).ToString(),
		}));
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

int32 STimingView::GetExtraDebugInfoLineCount() const
{
	return 1;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::OnTimingEventClicked(const TSharedPtr<const ITimingEvent>& InEvent, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetModifierKeys().IsShiftDown())
	{
		ToggleGraphSeries(InEvent);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

double STimingView::SnapScrubbingTime(double Time, double ScaleX) const
{
	const double SnapTolerance = 5.0 / ScaleX; // +/- 5 pixels

	// Snap to markers.
	const bool bSnapTimeMarkers = MarkersTrack->IsVisible();
	if (bSnapTimeMarkers)
	{
		Time = MarkersTrack->Snap(Time, SnapTolerance);
	}

	// Snap to user annotations.
	{
		FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
		if (AnnotationExt)
		{
			Time = AnnotationExt->Snap(*this, Time, SnapTolerance);
		}
	}

	return Time;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FReply STimingView::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::B)
	{
		if (!InKeyEvent.GetModifierKeys().IsControlDown() && !InKeyEvent.GetModifierKeys().IsShiftDown())
		{
			// Toggle Bookmarks.
			if (MarkersTrack->IsVisible())
			{
				if (!MarkersTrack->IsBookmarksTrack())
				{
					SetDrawOnlyBookmarks(true);
				}
				else
				{
					SetTimeMarkersVisible(false);
				}
			}
			else
			{
				SetTimeMarkersVisible(true);
				SetDrawOnlyBookmarks(true);
			}
			return FReply::Handled();
		}
	}
	else if (InKeyEvent.GetKey() == EKeys::M)
	{
		if (!InKeyEvent.GetModifierKeys().IsControlDown() && !InKeyEvent.GetModifierKeys().IsShiftDown())
		{
			// Toggle Time Markers.
			if (MarkersTrack->IsVisible())
			{
				if (MarkersTrack->IsBookmarksTrack())
				{
					SetDrawOnlyBookmarks(false);
				}
				else
				{
					SetTimeMarkersVisible(false);
				}
			}
			else
			{
				SetTimeMarkersVisible(true);
				SetDrawOnlyBookmarks(false);
			}

			return FReply::Handled();
		}
	}
	else if (InKeyEvent.GetKey() == EKeys::One)
	{
		LoadingSharedState->SetColorSchema(LoadingProfiler::ELoadingColorSchema::EventType);
		Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::Two)
	{
		LoadingSharedState->SetColorSchema(LoadingProfiler::ELoadingColorSchema::PackageName);
		Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::Three)
	{
		LoadingSharedState->SetColorSchema(LoadingProfiler::ELoadingColorSchema::ExportClassName);
		Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::Four)
	{
		LoadingSharedState->SetColorSchema(LoadingProfiler::ELoadingColorSchema::PackageAndExportClassName);
		Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
		return FReply::Handled();
	}
	else if (InKeyEvent.GetKey() == EKeys::X)
	{
		ChooseNextEventDepthLimitMax();
		return FReply::Handled();
	}

	return SBaseTimingView::OnKeyDown(MyGeometry, InKeyEvent);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ExtendContextMenu(TSharedRef<FExtender> Extender)
{
	Extender->AddMenuExtension("GoToTime", EExtensionHook::After, nullptr, FMenuExtensionDelegate::CreateSP(this, &STimingView::AddScrollLogViewMenuEntry));
	Extender->AddMenuExtension("TimingViewMisc", EExtensionHook::After, nullptr, FMenuExtensionDelegate::CreateSP(this, &STimingView::AddTrimAndSaveAsMenuEntry));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddScrollLogViewMenuEntry(FMenuBuilder& MenuBuilder)
{
	TSharedPtr<SLogView> LogView = GetLogView();
	const double MousePosTime = Viewport.SlateUnitsToTime(static_cast<float>(GetMousePosition().X));
	const FText MousePosTimeText = FText::FromString(FormatTimeAuto(MousePosTime, 2));
	const FText Label = FText::Format(LOCTEXT("ContextMenu_ScrollLogView_Fmt", "Scroll Log View (\u2192 {0})"), MousePosTimeText);
	MenuBuilder.AddMenuEntry(
		Label,
		FText::Format(LOCTEXT("ContextMenu_ScrollLogView_Desc_Fmt", "Scrolls the Log View at the message with the closest timestamp to the time of the current mouse position ({0})."), MousePosTimeText),
		FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.LogView"),
		FUIAction(
			FExecuteAction::CreateLambda([LogView, MousePosTime]()
			{
				if (LogView.IsValid())
				{
					LogView->SelectLogMessageByClosestTime(MousePosTime);
				}
			}),
			FCanExecuteAction::CreateLambda([LogView]() -> bool
			{
				return LogView.IsValid();
			})),
		NAME_None,
		EUserInterfaceActionType::Button
	);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddTrimAndSaveAsMenuEntry(FMenuBuilder& MenuBuilder)
{
	const FTimingViewCommands& Commands = FTimingViewCommands::Get();

	MenuBuilder.AddMenuEntry(Commands.TrimAndSaveAs,
		FName("TrimAndSaveAs"),
		TAttribute<FText>(),
		TAttribute<FText>(),
		FSlateIcon(FInsightsStyle::GetStyleSetName(), "Icons.Save"));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::BindCommands()
{
	SBaseTimingView::BindCommands();

	FTimingViewCommands::Register();

	const FTimingViewCommands& Commands = FTimingViewCommands::Get();

	CommandList->MapAction(
		Commands.TrimAndSaveAs,
		FExecuteAction::CreateSP(this, &STimingView::TrimAndSaveAs_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::TrimAndSaveAs_CanExecute));

	// User Annotation shortcuts
	CommandList->MapAction(
		Commands.AddPointAnnotation,
		FExecuteAction::CreateSP(this, &STimingView::AddPointAnnotation_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::AddPointAnnotation_CanExecute));

	CommandList->MapAction(
		Commands.AddRangeAnnotation,
		FExecuteAction::CreateSP(this, &STimingView::AddRangeAnnotation_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::AddRangeAnnotation_CanExecute));

	CommandList->MapAction(
		Commands.AddEventAnnotation,
		FExecuteAction::CreateSP(this, &STimingView::AddEventAnnotation_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::AddEventAnnotation_CanExecute));

	CommandList->MapAction(
		Commands.ToggleAllAnnotationVisibility,
		FExecuteAction::CreateSP(this, &STimingView::ToggleAllAnnotationVisibility_Execute),
		FCanExecuteAction(),
		FIsActionChecked::CreateSP(this, &STimingView::ToggleAllAnnotationVisibility_IsChecked));

	CommandList->MapAction(
		Commands.NextAnnotation,
		FExecuteAction::CreateSP(this, &STimingView::NextAnnotation_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::HasAnyAnnotations));

	CommandList->MapAction(
		Commands.PrevAnnotation,
		FExecuteAction::CreateSP(this, &STimingView::PrevAnnotation_Execute),
		FCanExecuteAction::CreateSP(this, &STimingView::HasAnyAnnotations));

	CommandList->MapAction(
		Commands.ToggleFloatingAnnotations,
		FExecuteAction::CreateSP(this, &STimingView::ToggleFloatingAnnotations_Execute),
		FCanExecuteAction(),
		FIsActionChecked::CreateSP(this, &STimingView::ToggleFloatingAnnotations_IsChecked));

	CommandList->MapAction(Commands.FindPreviousInstance,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstance_Execute, ESelectEventType::Previous),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstance_CanExecute));
	CommandList->MapAction(Commands.FindNextInstance,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstance_Execute, ESelectEventType::Next),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstance_CanExecute));
	CommandList->MapAction(Commands.FindMaxInstance,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstance_Execute, ESelectEventType::Max),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstance_CanExecute));
	CommandList->MapAction(Commands.FindPreviousInstanceInSelection,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_Execute, ESelectEventType::Previous),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_CanExecute));
	CommandList->MapAction(Commands.FindNextInstanceInSelection,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_Execute, ESelectEventType::Next),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_CanExecute));
	CommandList->MapAction(Commands.FindMaxInstanceInSelection,
		FExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_Execute, ESelectEventType::Max),
		FCanExecuteAction::CreateSP(this, &STimingView::FindEventInstanceInSelection_CanExecute));

	FrameSharedState->BindCommands();
	ThreadTimingSharedState->BindCommands();
	LoadingSharedState->BindCommands();
	FileActivitySharedState->BindCommands();
	TimingRegionsSharedState->BindCommands();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

double STimingView::AlignAutoScrollStartTime(double DefaultStartTime) const
{
	return AlignAutoScrollStartTimeToFrame(Viewport, AutoScrollFrameAlignment, AutoScrollViewportOffsetPercent, DefaultStartTime);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SnapTimeInterval(double& StartTime, double& EndTime) const
{
	if (GetFrameTypeToSnapTo() != ETraceFrameType::TraceFrameType_Count && IsInTimingProfiler())
	{
		SnapToFrameBound(StartTime, EndTime);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SnapToFrameBound(double& StartTime, double& EndTime) const
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();

	if (!Session.IsValid())
	{
		return;
	}

	TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
	const TraceServices::IFrameProvider& FramesProvider = TraceServices::ReadFrameProvider(*Session.Get());

	ETraceFrameType FrameTypeToSnapTo = GetFrameTypeToSnapTo();
	uint32 FrameNum = FramesProvider.GetFrameNumberForTimestamp(FrameTypeToSnapTo, StartTime);
	const TraceServices::FFrame* StartFrame = FramesProvider.GetFrame(FrameTypeToSnapTo, FrameNum);

	if (StartFrame == nullptr)
	{
		return;
	}

	if (StartFrame->EndTime < StartTime)
	{
		if (FrameNum + 1 < FramesProvider.GetFrameCount(FrameTypeToSnapTo))
		{
			StartFrame = FramesProvider.GetFrame(FrameTypeToSnapTo, FrameNum + 1);
		}
	}

	FrameNum = FramesProvider.GetFrameNumberForTimestamp(FrameTypeToSnapTo, EndTime);
	const TraceServices::FFrame* EndFrame = FramesProvider.GetFrame(FrameTypeToSnapTo, FrameNum);

	if (EndFrame == nullptr)
	{
		EndFrame = FramesProvider.GetFrame(FrameTypeToSnapTo, FrameNum - 1);
		if (EndFrame == nullptr)
		{
			return;
		}
	}

	// If the interval is before the first frame or after the last frame.
	if (StartFrame->StartTime > EndTime || EndFrame->EndTime < StartTime)
	{
		return;
	}

	// If the interval is between frames.
	if (EndFrame->Index < StartFrame->Index)
	{
		return;
	}

	StartTime = StartFrame->StartTime;
	EndTime = FMath::Min(EndFrame->EndTime, Session->GetDurationSeconds());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetTimeMarkersVisible(bool bIsMarkersTrackVisible)
{
	if (MarkersTrack->IsVisible() != bIsMarkersTrackVisible)
	{
		MarkersTrack->SetVisibilityFlag(bIsMarkersTrackVisible);

		if (MarkersTrack->IsVisible())
		{
			if (Viewport.GetScrollPosY() != 0.0f)
			{
				UE_LOGF(LogTimingProfiler, Log, "SetTimeMarkersVisible!!!");
				Viewport.SetScrollPosY(Viewport.GetScrollPosY() + MarkersTrack->GetHeight());
			}

			MarkersTrack->SetDirtyFlag();
		}
		else
		{
			UE_LOGF(LogTimingProfiler, Log, "SetTimeMarkersVisible!!!");
			Viewport.SetScrollPosY(Viewport.GetScrollPosY() - MarkersTrack->GetHeight());
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetDrawOnlyBookmarks(bool bIsBookmarksTrack)
{
	if (MarkersTrack->IsBookmarksTrack() != bIsBookmarksTrack)
	{
		const float PrevHeight = MarkersTrack->GetHeight();
		MarkersTrack->SetBookmarksTrackFlag(bIsBookmarksTrack);

		if (MarkersTrack->IsVisible())
		{
			if (Viewport.GetScrollPosY() != 0.0f)
			{
				UE_LOGF(LogTimingProfiler, Log, "SetDrawOnlyBookmarks!!!");
				Viewport.SetScrollPosY(Viewport.GetScrollPosY() + MarkersTrack->GetHeight() - PrevHeight);
			}

			MarkersTrack->SetDirtyFlag();
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<FTimingGraphTrack> STimingView::GetMainTimingGraphTrack()
{
	return StaticCastSharedPtr<FTimingGraphTrack>(GraphTrack);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::OnTimingEventSelected(const ITimingEvent& InEvent)
{
	// Analytics is recorded only in simplified (UEFN) mode; check the mode up front to avoid the timer lookup otherwise.
	if (bIsSimplifiedMode && InEvent.Is<FThreadTrackEvent>())
	{
		TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
		const TraceServices::ITimingProfilerProvider* TimingProfilerProvider =
			Session.IsValid() ? TraceServices::ReadTimingProfilerProvider(*Session.Get()) : nullptr;
		if (TimingProfilerProvider)
		{
			TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session.Get());
			const TraceServices::ITimingProfilerTimerReader& TimerReader = TimingProfilerProvider->GetTimerReader();
			const FThreadTrackEvent& ThreadTrackEvent = InEvent.As<FThreadTrackEvent>();
			const TraceServices::FTimingProfilerTimer* Timer = TimerReader.GetTimer(ThreadTrackEvent.GetTimerIndex());
			if (Timer)
			{
				FInsightsAnalytics::FireEvent_TimingProfilerTimerSelected(
					TEXTVIEW("TimingView"),
					Timer->Name != nullptr ? Timer->Name : TEXT(""),
					InEvent.GetDuration());
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ToggleGraphSeries(const TSharedPtr<const ITimingEvent> InEvent)
{
	if (InEvent.Get() && InEvent.Get()->Is<FThreadTrackEvent>() && IsInTimingProfiler())
	{
		const FThreadTrackEvent& TrackEvent = InEvent.Get()->As<FThreadTrackEvent>();

		using namespace UE::Insights::TimingProfiler;
		FTimingProfilerManager::Get()->ToggleTimingViewMainGraphEventSeries(TrackEvent.GetTimerId());
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ToggleEventFilterByEventType(const uint64 EventType)
{
	if (IsFilterByEventType(EventType))
	{
		SetEventFilter(nullptr); // reset filter
	}
	else
	{
		LLM_SCOPE_BYTAG(Insights);
		TSharedRef<FTimingEventFilterByEventType> NewEventFilter = MakeShared<FTimingEventFilterByEventType>(EventType);
		NewEventFilter->SetFilterByTrackTypeName(true);
		NewEventFilter->SetTrackTypeName(FThreadTimingTrack::GetStaticTypeName());
		SetEventFilter(NewEventFilter); // set new filter
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ExtendViewModeMenu(FMenuBuilder& MenuBuilder)
{
	CreateDepthLimitMenu(MenuBuilder);

	CreateCpuThreadTrackColoringModeMenu(MenuBuilder);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::CreateDepthLimitMenu(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("TrackDepthLimits", LOCTEXT("ContextMenu_Section_TrackDepthLimits", "Track Depth Limits"));
	{
		MenuBuilder.AddMenuEntry(
			FUIAction(),
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.HAlign(HAlign_Left)
			.VAlign(VAlign_Center)
			.AutoWidth()
			.Padding(FMargin(-32.0f, 0.0f, 0.0f, 0.0f))
			[
				SNew(STextBlock)
				.MinDesiredWidth(34.0f)
				.Text(LOCTEXT("TrackDepthLimitMax_Text", "Max"))
			]
			+ SHorizontalBox::Slot()
			.HAlign(HAlign_Left)
			.AutoWidth()
			.Padding(FMargin(0.0f, 0.0f, 4.0f, 0.0f))
			[
				SNew(SSegmentedControl<uint32>)
				.Value_Lambda([this]
				{
					return FTimingProfilerManager::Get()->GetEventDepthLimitMax();
				})
				.OnValueChanged_Lambda([this](uint32 InValue)
				{
					SetEventDepthLimitMax(InValue);
				})
				+ SSegmentedControl<uint32>::Slot(1000u)
				[
					SNew(STextBlock)
					.Margin(FMargin(0.0f, -1.0f, 0.0f, 0.0f))
					.Text(LOCTEXT("DepthLimitMax_Unlimited", "\u221E"))
				]
				+ SSegmentedControl<uint32>::Slot(1u)
				.Text(FText::FromString("1"))
				+ SSegmentedControl<uint32>::Slot(2u)
				.Text(FText::FromString("2"))
				+ SSegmentedControl<uint32>::Slot(4u)
				.Text(FText::FromString("4"))
				+ SSegmentedControl<uint32>::Slot(8u)
				.Text(FText::FromString("8"))
				+ SSegmentedControl<uint32>::Slot(16u)
				.Text(FText::FromString("16"))
			]
			+ SHorizontalBox::Slot()
			.HAlign(HAlign_Left)
			.AutoWidth()
			.Padding(FMargin(0.0f, 0.0f, 4.0f, 0.0f))
			[
				SNew(SSpinBox<uint32>)
				.MinValue(TOptional<uint32>(1))
				.MaxValue(TOptional<uint32>(1000))
				.MinSliderValue(TOptional<uint32>(1))
				.MaxSliderValue(TOptional<uint32>(16))
				.Delta(1)
				.MinDesiredWidth(60.0f)
				.Value_Lambda([this]() -> uint32
				{
					return FTimingProfilerManager::Get()->GetEventDepthLimitMax();
				})
				.OnValueChanged_Lambda([this](uint32 InValue)
				{
					SetEventDepthLimitMax(InValue);
				})
			]
			+ SHorizontalBox::Slot()
			.Padding(FMargin(4.0f, 0.0f))
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			.FillWidth(1.0f)
			[
				SNew(STextBlock)
				.TextStyle(FAppStyle::Get(), "Menu.Keybinding")
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(LOCTEXT("TrackDepthLimitMax_Keybinding", "X"))
			],
			NAME_None,
			LOCTEXT("TrackDepthLimitMax_Tooltip", "The maximum depth (number of lanes) for a Timing Events track (like a CPU Thread track).\nValid values: [1 .. 1000]\nThis option is persistent to the UnrealInsightsSettings.ini file."),
			EUserInterfaceActionType::None
		);
	}
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

uint32 STimingView::GetNextEventDepthLimitMax(uint32 DepthLimit) const
{
	// Cycles between: 1, 2, 4, 8, 16, Unlimited
	if (DepthLimit == FTimingProfilerManager::UnlimitedEventDepth)
	{
		return 1;
	}
	DepthLimit = FMath::RoundUpToPowerOfTwo(DepthLimit * 2);
	return (DepthLimit <= 16) ? DepthLimit : FTimingProfilerManager::UnlimitedEventDepth;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ChooseNextEventDepthLimitMax()
{
	const uint32 CurrentDepthLimit = FTimingProfilerManager::Get()->GetEventDepthLimitMax();
	const uint32 NextDepthLimit = GetNextEventDepthLimitMax(CurrentDepthLimit);
	FTimingProfilerManager::Get()->SetEventDepthLimitMax(NextDepthLimit);
	Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetEventDepthLimitMax(uint32 InDepthLimitMax)
{
	FTimingProfilerManager::Get()->SetEventDepthLimitMax(InDepthLimitMax);
	Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::CreateCpuThreadTrackColoringModeMenu(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("CpuThreadTrackColoringMode", LOCTEXT("ContextMenu_Section_CpuThreadTrackColoringMode", "Coloring Mode (CPU Thread Tracks)"));
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerName", "By Timer Name"),
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerName_Desc", "Assign a color to CPU/GPU timing events based on their timer name."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerName),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerName)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerNameAndMetadata", "By Timer Name And Metadata"),
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerNameAndMetadata_Desc", "Assign a color to CPU/GPU timing events based on their combined timer name and metadata values."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerNameAndMetadata),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerNameAndMetadata)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerId", "By Timer Id"),
			LOCTEXT("CpuThreadTrackColoringMode_ByTimerId_Desc", "Assign a color to CPU/GPU timing events based on their timer id."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerId),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByTimerId)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_BySourceFile", "By Source File"),
			LOCTEXT("CpuThreadTrackColoringMode_BySourceFile_Desc", "Assign a color to CPU/GPU timing events based on their source file."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::BySourceFile),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::BySourceFile)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_ByDuration", "By Duration"),
			LOCTEXT("CpuThreadTrackColoringMode_ByDuration_Desc", "Assign a color to CPU/GPU timing events based on their duration (inclusive time).\n\t≥ 10ms : red\n\t≥ 1ms : yellow\n\t≥ 100μs : green\n\t≥ 10μs : cyan\n\t≥ 1μs : blue\n\t< 1μs : gray"),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByDuration),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByDuration)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CpuThreadTrackColoringMode_ByFrame", "By Frame"),
			LOCTEXT("CpuThreadTrackColoringMode_ByFrame_Desc", "Assign a color to CPU timing events based on the frame they belong to. Events with an unknown frame are gray."),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateSP(this, &STimingView::SetCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByFrame),
				FCanExecuteAction(),
				FIsActionChecked::CreateSP(this, &STimingView::CheckCpuThreadTrackColoringMode, ETimingEventsColoringMode::ByFrame)),
			NAME_None,
			EUserInterfaceActionType::RadioButton
		);
	}
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetCpuThreadTrackColoringMode(UE::Insights::ETimingEventsColoringMode Mode)
{
	FTimingProfilerManager::Get()->SetColoringMode(Mode);
	Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::CheckCpuThreadTrackColoringMode(UE::Insights::ETimingEventsColoringMode Mode)
{
	return Mode == FTimingProfilerManager::Get()->GetColoringMode();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::CreateVerseTimerNameModeMenu(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.AddMenuEntry(
		LOCTEXT("VerseTimerNameMode_Full", "Full Qualified Name"),
		LOCTEXT("VerseTimerNameMode_Full_Desc", "Show the whole decorated name of a Verse timer, module path included.\nThis option is persistent to the UnrealInsightsSettings.ini file."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateSP(this, &STimingView::SetVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::Full),
			FCanExecuteAction(),
			FIsActionChecked::CreateSP(this, &STimingView::CheckVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::Full)),
		NAME_None,
		EUserInterfaceActionType::RadioButton
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("VerseTimerNameMode_FunctionAndSignature", "Function And Signature"),
		LOCTEXT("VerseTimerNameMode_FunctionAndSignature_Desc", "Show a Verse timer as the executed function and its parameters, and its module path in the tooltip.\nThis option is persistent to the UnrealInsightsSettings.ini file."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateSP(this, &STimingView::SetVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::FunctionAndSignature),
			FCanExecuteAction(),
			FIsActionChecked::CreateSP(this, &STimingView::CheckVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::FunctionAndSignature)),
		NAME_None,
		EUserInterfaceActionType::RadioButton
	);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("VerseTimerNameMode_FunctionOnly", "Function Name Only"),
		LOCTEXT("VerseTimerNameMode_FunctionOnly_Desc", "Show a Verse timer as the executed function alone, and its module path in the tooltip.\nThis option is persistent to the UnrealInsightsSettings.ini file."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateSP(this, &STimingView::SetVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::FunctionOnly),
			FCanExecuteAction(),
			FIsActionChecked::CreateSP(this, &STimingView::CheckVerseTimerNameDisplayMode, EVerseTimerNameDisplayMode::FunctionOnly)),
		NAME_None,
		EUserInterfaceActionType::RadioButton
	);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SetVerseTimerNameDisplayMode(EVerseTimerNameDisplayMode Mode)
{
	FInsightsSettings& Settings = FInsightsManager::Get()->GetSettings();
	if (Settings.GetVerseTimerNameDisplayMode() == Mode)
	{
		return;
	}
	Settings.SetAndSaveVerseTimerNameDisplayMode(Mode);

	Viewport.AddDirtyFlags(ETimingTrackViewportDirtyFlags::HInvalidated);

	// The Timers view caches a display name per node, so those nodes have to be built again.
	TSharedPtr<STimingProfilerWindow> ProfilerWindow = FTimingProfilerManager::Get()->GetProfilerWindow();
	if (ProfilerWindow.IsValid())
	{
		TSharedPtr<STimersView> TimersView = ProfilerWindow->GetTimersView();
		if (TimersView.IsValid())
		{
			TimersView->RebuildTree(true);
		}
	}
	FTimingProfilerManager::Get()->UpdateCallersAndCallees();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::CheckVerseTimerNameDisplayMode(EVerseTimerNameDisplayMode Mode)
{
	return Mode == FInsightsManager::Get()->GetSettings().GetVerseTimerNameDisplayMode();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ExtendQuickFindFilters(FFilterConfigurator& InOutFilterConfigurator)
{
	InOutFilterConfigurator.Add(MakeShared<FFilter>(
		static_cast<int32>(EFilterField::TimerId),
		LOCTEXT("TimerId", "Timer Id"),
		LOCTEXT("TimerId", "Timer Id"),
		EFilterDataType::Int64,
		nullptr,
		FFilterService::Get()->GetIntegerOperators()));

	InOutFilterConfigurator.Add(MakeShared<FTimerNameFilter>());
	InOutFilterConfigurator.Add(MakeShared<FMetadataFilter>());

	TSharedRef<FFilterWithSuggestions> RegionNameFilter = MakeShared<FFilterWithSuggestions>(
		static_cast<int32>(EFilterField::RegionName),
		LOCTEXT("RegionName", "Region Name"),
		LOCTEXT("RegionName", "Region Name"),
		EFilterDataType::String,
		nullptr,
		FFilterService::Get()->GetStringOperators());
	RegionNameFilter->SetCallback([this](const FString& Text, TArray<FString>& OutSuggestions)
	{
		this->PopulateRegionNameSuggestionList(Text, OutSuggestions);
	});
	InOutFilterConfigurator.Add(RegionNameFilter);

	TSharedRef<FFilterWithSuggestions> RegionCategoryFilter = MakeShared<FFilterWithSuggestions>(
		static_cast<int32>(EFilterField::RegionCategory),
		LOCTEXT("RegionCategory", "Region Category"),
		LOCTEXT("RegionCategory", "Region Category"),
		EFilterDataType::String,
		nullptr,
		FFilterService::Get()->GetStringOperators());
	RegionCategoryFilter->SetCallback([this](const FString& Text, TArray<FString>& OutSuggestions)
	{
		this->PopulateRegionCategorySuggestionList(Text, OutSuggestions);
	});
	InOutFilterConfigurator.Add(RegionCategoryFilter);

	InOutFilterConfigurator.Add(MakeShared<FFilter>(
		static_cast<int32>(EFilterField::FrameNumber),
		LOCTEXT("FrameNumber", "Frame Number"),
		LOCTEXT("FrameNumber", "Frame Number"),
		EFilterDataType::Int64,
		nullptr,
		FFilterService::Get()->GetIntegerOperators()));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ShowFrameTrack(ETraceFrameType FrameType)
{
	// When navigating to a Game Frame, ensure Game Frames track is visible. Same for Render Frames.
	if (TSharedPtr<FFrameSharedState> FrameState = GetFrameSharedState())
	{
		if (TSharedPtr<FFrameTimingTrack> Track = FrameState->GetFrameTrack((uint32)FrameType))
		{
			if (!Track->IsVisible())
			{
				Track->Show();
				HandleTrackVisibilityChanged();
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::TrimAndSaveAs_CanExecute() const
{
	if (GetSelectionStartTime() >= GetSelectionEndTime())
	{
		return false;
	}

	TSharedPtr<FInsightsManager> InsightsManager = FInsightsManager::Get();

	ETraceStreamType TraceStreamType = InsightsManager->GetTraceStreamType();
	if (TraceStreamType != ETraceStreamType::TraceFile &&
		TraceStreamType != ETraceStreamType::TraceStore)
	{
		return false;
	}

	TSharedPtr<const TraceServices::IAnalysisSession> Session = InsightsManager->GetSession();
	if (!Session)
	{
		return false;
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::TrimAndSaveAs_Execute()
{
	if (GetSelectionStartTime() >= GetSelectionEndTime())
	{
		return;
	}

	TraceServices::FTrimParameters TrimParams;
	TrimParams.StartTime = GetSelectionStartTime();
	TrimParams.EndTime = GetSelectionEndTime();

	//////////////////////////////////////////////////

	TSharedPtr<FInsightsManager> InsightsManager = FInsightsManager::Get();

	TSharedPtr<const TraceServices::IAnalysisSession> Session = InsightsManager->GetSession();
	if (!Session)
	{
		UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Invalid session!");
		return;
	}

	//////////////////////////////////////////////////
	// InputDataStream

	TUniquePtr<UE::Trace::IInDataStream> InputDataStream;
	FString InputTraceName;

	ETraceStreamType TraceStreamType = InsightsManager->GetTraceStreamType();
	if (TraceStreamType == ETraceStreamType::TraceFile)
	{
		InputTraceName = Session->GetName();
		FPaths::NormalizeFilename(InputTraceName);

		InputDataStream = MakeUnique<UE::Trace::FFileDataStream>();
		UE::Trace::FFileDataStream* FileDataStream = (UE::Trace::FFileDataStream*)InputDataStream.Get();
		if (!FileDataStream->Open(*InputTraceName))
		{
			UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Cannot open the input trace file ('%ls')!", *InputTraceName);
			return;
		}
	}
	else if (TraceStreamType == ETraceStreamType::TraceStore)
	{
		InputTraceName = Session->GetName();
		FPaths::NormalizeFilename(InputTraceName);

		const uint32 TraceId = Session->GetTraceId();

		UE::Trace::FStoreClient* StoreClient = InsightsManager->GetStoreClient();
		if (StoreClient)
		{
			InputDataStream = StoreClient->ReadTrace(TraceId);
		}

		if (!InputDataStream)
		{
			UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Cannot open the input trace stream ('%ls')!", *InputTraceName);
			return;
		}
	}
	else
	{
		UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Unsupported input trace stream ('%ls')!", *InsightsManager->GetTraceName());
		return;
	}

	//////////////////////////////////////////////////
	// Choose the output trace file

	TArray<FString> SaveFilenames;
	bool bDialogResult = false;

	if (IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get())
	{
		const FString DefaultPath = FPaths::ProjectSavedDir();
		const FString DefaultFile = FPaths::GetBaseFilename(InputTraceName) + TEXT("_trim.utrace");

		bDialogResult = DesktopPlatform->SaveFileDialog(
			FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
			LOCTEXT("SaveTrimmedTraceAs", "Save Trimmed Trace As").ToString(),
			DefaultPath,
			DefaultFile,
			TEXT("Trace Files (*.utrace)|*.utrace|All Files (*.*)|*.*"),
			EFileDialogFlags::None,
			SaveFilenames
		);
	}

	if (!bDialogResult || SaveFilenames.Num() == 0)
	{
		return;
	}

	const FString& OutputTraceFile = SaveFilenames[0];

	//////////////////////////////////////////////////
	// OutputDataStream

	TUniquePtr<UE::Trace::FFileOutDataStream> OutputDataStream = MakeUnique<UE::Trace::FFileOutDataStream>();
	if (!OutputDataStream->Open(*OutputTraceFile))
	{
		UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Cannot write the output trace file ('%ls')!", *OutputTraceFile);
		return;
	}

	//////////////////////////////////////////////////
	// Trim

	int32 Result = TraceServices::Trim(TrimParams, *InputDataStream, *OutputDataStream);
	if (Result == 0)
	{
		UE_LOGF(LogTimingProfiler, Log, "[TraceTrimmer] Success!");
	}
	else
	{
		UE_LOGF(LogTimingProfiler, Error, "[TraceTrimmer] Failed!");
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::HandleTrackVisibilityChanged()
{
	SBaseTimingView::HandleTrackVisibilityChanged();

	FTimingProfilerManager::Get()->OnThreadFilterChanged();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<const FBaseTimingTrack> STimingView::GetPriorityTrackForFilter(const FFilter& Filter) const
{
	if (Filter.GetKey() == static_cast<int32>(EFilterField::RegionName) ||
		Filter.GetKey() == static_cast<int32>(EFilterField::RegionCategory))
	{
		for (auto& Entry : GetAllTracks())
		{
			if (Entry.Value->IsVisible() &&
				Entry.Value->Is<FTimingRegionsTrack>())
			{
				return Entry.Value;
			}
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::PopulateRegionNameSuggestionList(const FString& Text, TArray<FString>& OutSuggestions)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (Session.IsValid())
	{
		const TraceServices::IRegionProvider& RegionProvider = TraceServices::ReadRegionProvider(*Session);
		TraceServices::FProviderReadScopeLock RegionProviderScopedLock(RegionProvider);

		RegionProvider.EnumerateTimers(
			[&Text, &OutSuggestions]
			(const TraceServices::FRegionTimer& Timer) -> bool
			{
				if (Timer.Name && (FCString::Stristr(Timer.Name, *Text) || Text.IsEmpty()))
				{
					OutSuggestions.Add(Timer.Name);
				}
				return true;
			});
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::PopulateRegionCategorySuggestionList(const FString& Text, TArray<FString>& OutSuggestions)
{
	TSharedPtr<const TraceServices::IAnalysisSession> Session = FInsightsManager::Get()->GetSession();
	if (Session.IsValid())
	{
		const TraceServices::IRegionProvider& RegionProvider = TraceServices::ReadRegionProvider(*Session);
		TraceServices::FProviderReadScopeLock RegionProviderScopedLock(RegionProvider);

		RegionProvider.EnumerateCategories(
			[&Text, &OutSuggestions]
			(const TraceServices::FRegionCategory& Category) -> bool
			{
				if (Category.Name && (FCString::Stristr(Category.Name, *Text) || Text.IsEmpty()))
				{
					OutSuggestions.Add(Category.Name);
				}
				return true;
			});
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ETraceFrameType STimingView::GetFrameTypeToSnapTo() const
{
	if (IsInTimingProfiler())
	{
		TSharedPtr<STimingProfilerWindow> TimingWindow = FTimingProfilerManager::Get()->GetProfilerWindow();
		if (TimingWindow.IsValid())
		{
			switch (TimingWindow->GetAggregationMode())
			{
			case ETimerAggregationMode::GameFrame:
				return ETraceFrameType::TraceFrameType_Game;
			case ETimerAggregationMode::RenderingFrame:
				return ETraceFrameType::TraceFrameType_Rendering;
			}
		}
	}

	return ETraceFrameType::TraceFrameType_Count; // no frame snap
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::FindEventInstance_CanExecute() const
{
	return SelectedEvent.IsValid() && SelectedEvent->Is<FThreadTrackEvent>();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::FindEventInstance_Execute(ESelectEventType EventType)
{
	if (!FindEventInstance_CanExecute())
	{
		return;
	}
	const FThreadTrackEvent ThreadTrackEvent = SelectedEvent->As<FThreadTrackEvent>();
	SelectEventInstance(ThreadTrackEvent.GetTimerId(), EventType, false);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::FindEventInstanceInSelection_CanExecute() const
{
	return FindEventInstance_CanExecute() && GetSelectionEndTime() > GetSelectionStartTime();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::FindEventInstanceInSelection_Execute(ESelectEventType EventType)
{
	if (!FindEventInstanceInSelection_CanExecute())
	{
		return;
	}

	const FThreadTrackEvent ThreadTrackEvent = SelectedEvent->As<FThreadTrackEvent>();
	SelectEventInstance(ThreadTrackEvent.GetTimerId(), EventType, true);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SelectEventInstance(uint32 TimerId, ESelectEventType Type, bool bUseSelection)
{
	INSIGHTS_SCOPED_LOG(FindEvent);

	double IntervalStart = 0.0;
	double IntervalEnd = std::numeric_limits<double>::max();

	if (bUseSelection && GetSelectionEndTime() > GetSelectionStartTime())
	{
		IntervalStart = GetSelectionStartTime();
		IntervalEnd = GetSelectionEndTime();
	}

	const double MaxValidTime = Viewport.GetMaxValidTime();

	TSharedPtr<const ITimingEvent> TimingEvent;

	// Create a temporary filter object using the TimerId and search range as filter criteria
	MakeCustomFilterConfigurator(TimerId, IntervalStart, IntervalEnd);

	switch (Type)
	{
	case ESelectEventType::First:
		FindFirstEvent(true);
		TimingEvent = SelectedEvent;
		break;
	case ESelectEventType::Previous:
		FindPrevEvent(true);
		TimingEvent = SelectedEvent;
		break;
	case ESelectEventType::Next:
		FindNextEvent(true);
		TimingEvent = SelectedEvent;
		break;
	case ESelectEventType::Last:
		FindLastEvent(true);
		TimingEvent = SelectedEvent;
		break;
	case ESelectEventType::Min:
		SelectTimingEvent(nullptr, false, false);
		TimingEvent = ThreadTimingSharedState->FindMinEventInstance(TimerId, IntervalStart, IntervalEnd, MaxValidTime);
		break;
	case ESelectEventType::Max:
		SelectTimingEvent(nullptr, false, false);
		TimingEvent = ThreadTimingSharedState->FindMaxEventInstance(TimerId, IntervalStart, IntervalEnd, MaxValidTime);
		break;
	}

	PostFindEvent(TimingEvent);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::IsInTimingProfiler() const
{
	return GetName() == FInsightsManagerTabs::TimingProfilerTabId;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::ShouldAutoNavigateToFirstData() const
{
	return IsInTimingProfiler();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<SLogView> STimingView::GetLogView() const
{
	if (IsInTimingProfiler())
	{
		TSharedPtr<STimingProfilerWindow> TimingWindow = FTimingProfilerManager::Get()->GetProfilerWindow();
		if (TimingWindow.IsValid())
		{
			return TimingWindow->GetLogView();
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<const TraceServices::IAnalysisSession> STimingView::GetAnalysisSession() const
{
	return FInsightsManager::Get()->GetSession();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::IsDebugInfoEnabled() const
{
	return FInsightsManager::Get()->IsDebugInfoEnabled();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FName STimingView::GetLogListingName() const
{
	return FTimingProfilerManager::Get()->GetLogListingName();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::LoadSettings(FSettings& OutSettings) const
{
	LoadTimingViewSettings(OutSettings);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SaveSetting(ESetting Setting, const FSettings& Settings)
{
	SaveTimingViewSetting(Setting, Settings);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::LoadGoToTimeSettings(FGoToTimeSettings& OutSettings) const
{
	LoadTimingViewGoToTimeSettings(OutSettings);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::SaveGoToTimeSettings(const FGoToTimeSettings& Settings)
{
	SaveTimingViewGoToTimeSettings(Settings);
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// User Annotation shortcut handlers
////////////////////////////////////////////////////////////////////////////////////////////////////

FUserAnnotationsTimingViewExtender* STimingView::FindAnnotationExtender() const
{
	// Cache the result — module is process-lifetime and the extender lives as a member of the
	// module, so the pointer is stable. Hot path (CanExecute predicates fire many times per frame).
	if (CachedAnnotationExtender)
	{
		return CachedAnnotationExtender;
	}
	FTraceInsightsModule* Module = static_cast<FTraceInsightsModule*>(
		FModuleManager::GetModulePtr<IUnrealInsightsModule>("TraceInsights"));
	if (Module)
	{
		CachedAnnotationExtender = &Module->GetUserAnnotationsExtender();
	}
	return CachedAnnotationExtender;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddPointAnnotation_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (!AnnotationExt)
	{
		return;
	}

	TSharedPtr<FUserAnnotationStore> Store = AnnotationExt->GetAnnotationStoreForCurrentSession();
	if (!Store.IsValid())
	{
		return;
	}

	const double Time = Viewport.SlateUnitsToTime(static_cast<float>(GetMousePosition().X));
	FUserAnnotationsTimingViewExtender::FAnnotationContext Ctx =
		FUserAnnotationsTimingViewExtender::BuildPointContext(*this, Time);
	AnnotationExt->ShowAnnotationDialog(Store, Ctx);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool STimingView::AddPointAnnotation_CanExecute() const
{
	if (GetSelectionEndTime() > GetSelectionStartTime()) // Only when no range selection active
	{
		return false;
	}
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	return AnnotationExt
		&& AnnotationExt->IsAnnotationsTrackVisible(*this)
		&& AnnotationExt->CanPersistAnnotations(*this);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddRangeAnnotation_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (!AnnotationExt)
	{
		return;
	}

	TSharedPtr<FUserAnnotationStore> Store = AnnotationExt->GetAnnotationStoreForCurrentSession();
	if (!Store.IsValid())
	{
		return;
	}

	FUserAnnotationsTimingViewExtender::FAnnotationContext Ctx =
		FUserAnnotationsTimingViewExtender::BuildRangeContext(*this, GetSelectionStartTime(), GetSelectionEndTime());
	AnnotationExt->ShowAnnotationDialog(Store, Ctx);
}

bool STimingView::AddRangeAnnotation_CanExecute() const
{
	if (GetSelectionEndTime() <= GetSelectionStartTime())
	{
		return false;
	}
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	return AnnotationExt
		&& AnnotationExt->IsAnnotationsTrackVisible(*this)
		&& AnnotationExt->CanPersistAnnotations(*this);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::AddEventAnnotation_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (!AnnotationExt)
	{
		return;
	}

	TSharedPtr<FUserAnnotationStore> Store = AnnotationExt->GetAnnotationStoreForCurrentSession();
	if (!Store.IsValid())
	{
		return;
	}

	if (!HoveredEvent.IsValid() || !HoveredEvent->Is<FThreadTrackEvent>())
	{
		return;
	}

	FUserAnnotationsTimingViewExtender::FAnnotationContext Ctx =
		FUserAnnotationsTimingViewExtender::BuildEventContext(*this, *HoveredEvent);
	AnnotationExt->ShowAnnotationDialog(Store, Ctx);
}

bool STimingView::AddEventAnnotation_CanExecute() const
{
	if (!HoveredEvent.IsValid() || !HoveredEvent->Is<FThreadTrackEvent>())
	{
		return false;
	}
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	return AnnotationExt
		&& AnnotationExt->IsAnnotationsTrackVisible(*this)
		&& AnnotationExt->CanPersistAnnotations(*this);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ToggleAllAnnotationVisibility_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (AnnotationExt)
	{
		AnnotationExt->ToggleAllAnnotationVisibility();
	}
}

bool STimingView::ToggleAllAnnotationVisibility_IsChecked() const
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (!AnnotationExt)
	{
		return false;
	}

	TSharedPtr<FUserAnnotationStore> Store = AnnotationExt->GetAnnotationStoreForCurrentSession();
	if (!Store.IsValid())
	{
		return false;
	}

	// Returns true if any annotations are currently visible
	for (const FUserAnnotation& Annotation : Store->GetAllAnnotations())
	{
		if (Annotation.bVisible)
		{
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::NextAnnotation_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (AnnotationExt)
	{
		AnnotationExt->NavigateToNextAnnotation(*this, /*bForward=*/true);
	}
}

void STimingView::PrevAnnotation_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (AnnotationExt)
	{
		AnnotationExt->NavigateToNextAnnotation(*this, /*bForward=*/false);
	}
}

bool STimingView::HasAnyAnnotations() const
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (!AnnotationExt)
	{
		return false;
	}

	TSharedPtr<FUserAnnotationStore> Store = AnnotationExt->GetAnnotationStoreForCurrentSession();
	return Store.IsValid() && Store->GetAllAnnotations().Num() > 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void STimingView::ToggleFloatingAnnotations_Execute()
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	if (AnnotationExt)
	{
		AnnotationExt->ToggleFloatingAnnotations();
	}
}

bool STimingView::ToggleFloatingAnnotations_IsChecked() const
{
	FUserAnnotationsTimingViewExtender* AnnotationExt = FindAnnotationExtender();
	return AnnotationExt ? AnnotationExt->GetShowFloatingAnnotations() : true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::TimingProfiler

#undef INSIGHTS_SCOPED_LOG
#undef LOCTEXT_NAMESPACE