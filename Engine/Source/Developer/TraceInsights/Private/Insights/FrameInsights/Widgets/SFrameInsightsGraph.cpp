// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SFrameInsightsGraph.h"

#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Internationalization/Internationalization.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"

// TraceInsightsCore
#include "InsightsCore/Common/PaintUtils.h"

// TraceInsights
#include "Insights/FrameInsights/Widgets/SFrameInsightsWindow.h"
#include "Insights/TimingProfiler/ViewModels/FrameTypeViewModel.h"
#include "Insights/Widgets/SPanelHelpButton.h"

#define LOCTEXT_NAMESPACE "UE::Insights::FrameInsights::SFrameInsightsGraph"

namespace UE::Insights::FrameInsights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsGraph::Construct(const FArguments& InArgs, TSharedRef<SFrameInsightsWindow> InWindow)
{
	WindowWeak = InWindow;

	TimingProfiler::SFrameTrack::Construct(TimingProfiler::SFrameTrack::FArguments());

	SetSelectedFrameType(InWindow->GetFrameType());
	ApplyFrameLimits();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsGraph::ResetForSession()
{
	Reset();
	ApplyFrameLimits();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsGraph::ApplyFrameLimits()
{
	// Reset() reads the shared Timing Insights thresholds, which this graph never shows or saves.
	// Both thresholds stay at the largest value instead: no limit lines and no bar tint.
	bShowUpperThresholdLine = false;
	bShowLowerThresholdLine = false;
	UpperThresholdTime = TNumericLimits<double>::Max();
	LowerThresholdTime = TNumericLimits<double>::Max();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FPanelHelpContent SFrameInsightsGraph::GetFrameInsightsPanelHelpContent()
{
	FPanelHelpContent Content;
	Content.Title = LOCTEXT("FrameInsightsFrames_Title", "Frames");

	Content.WhatLines.Add(LOCTEXT("FrameInsightsFrames_What1", "Each bar is a frame of the selected frame type. The taller the bar, the more time that frame took."));
	Content.WhatLines.Add(LOCTEXT("FrameInsightsFrames_What2", "When zoomed out, one bar represents several frames and shows the slowest of them."));
	Content.WhatLines.Add(LOCTEXT("FrameInsightsFrames_What3", "One frame type is shown at a time."));

	Content.WhyLines.Add(LOCTEXT("FrameInsightsFrames_Why1", "Compare the frame times of one frame type to find its slowest frames."));

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_Hover_Input", "Hover a bar"),
		LOCTEXT("FrameInsightsFrames_How_Hover_Effect", "Shows the frame number, when it started, how long it took, and the frame rate.") });

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_Drag_Input", "Click+Drag"),
		LOCTEXT("FrameInsightsFrames_How_Drag_Effect", "Drags the view sideways.") });

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_Wheel_Input", "Mouse wheel"),
		LOCTEXT("FrameInsightsFrames_How_Wheel_Effect", "Zooms horizontally.") });

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_ShiftWheel_Input", "Shift+Mouse wheel"),
		LOCTEXT("FrameInsightsFrames_How_ShiftWheel_Effect", "Stretches or compresses the bar heights.") });

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_Type_Input", "Frame type dropdown"),
		LOCTEXT("FrameInsightsFrames_How_Type_Effect", "Selects the frame type shown.") });

	Content.Interactions.Add({
		LOCTEXT("FrameInsightsFrames_How_Rmb_Input", "Right-click"),
		LOCTEXT("FrameInsightsFrames_How_Rmb_Effect", "More actions: toggle Auto Zoom.") });

	return Content;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FPanelHelpContent SFrameInsightsGraph::GetHelpContent() const
{
	return GetFrameInsightsPanelHelpContent();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<TimingProfiler::STimingView> SFrameInsightsGraph::GetTimingView() const
{
	// This graph has no Timing view to follow, so a click on it never moves Timing Insights and it draws no Timing view range.
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsGraph::BuildContextMenu(FMenuBuilder& MenuBuilder)
{
	MenuBuilder.BeginSection("Zoom", LOCTEXT("ContextMenu_Section_Zoom", "Zoom"));
	{
		BuildAutoZoomMenuEntry(MenuBuilder, LOCTEXT("ContextMenu_AutoZoom_Desc", "Enables auto zoom. Fits the graph to all frames of the session."));
	}
	MenuBuilder.EndSection();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SFrameInsightsGraph::OnSelectedFrameTypeChanged()
{
	if (TSharedPtr<SFrameInsightsWindow> Window = WindowWeak.Pin())
	{
		Window->SetFrameType(GetSelectedFrameType());
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

int32 SFrameInsightsGraph::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	int32 MaxLayerId = TimingProfiler::SFrameTrack::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

	// The base poll of the session counts the frames. Nothing is said before it has read a session.
	const TOptional<int32> NumFramesOfSelectedType = GetLastFrameCount(GetSelectedFrameType());
	const TimingProfiler::FFrameTypeViewModel* ViewModel = TimingProfiler::FFrameTypeCollectionViewModel::Find(GetSelectedFrameType());
	if (ViewModel && NumFramesOfSelectedType.IsSet() && NumFramesOfSelectedType.GetValue() == 0)
	{
		const bool bEnabled = ShouldBeEnabled(bParentEnabled);
		const ESlateDrawEffect DrawEffects = bEnabled ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
		int32 PaintLayerId = MaxLayerId + 1;
		FDrawContext DrawContext(AllottedGeometry, MyCullingRect, InWidgetStyle, DrawEffects, OutDrawElements, PaintLayerId);

		const FText& Message = ViewModel->NoFramesMessage;
		const FSlateFontInfo Font = FAppStyle::Get().GetFontStyle("SmallFont");
		const TSharedRef<FSlateFontMeasure> FontMeasureService = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const float FontScale = DrawContext.Geometry.Scale;
		const FVector2f TextSize(FontMeasureService->Measure(Message, Font, FontScale) / FontScale);
		const float X = FMath::RoundToFloat((static_cast<float>(AllottedGeometry.GetLocalSize().X) - TextSize.X) / 2.0f);
		const float Y = FMath::RoundToFloat((static_cast<float>(AllottedGeometry.GetLocalSize().Y) - TextSize.Y) / 2.0f);
		DrawContext.DrawText(X, Y, Message.ToString(), Font, FLinearColor(0.7f, 0.7f, 0.7f, 1.0f));
		MaxLayerId = PaintLayerId + 1;
	}

	return MaxLayerId;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights

#undef LOCTEXT_NAMESPACE
