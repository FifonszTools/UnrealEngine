// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"

// TraceInsights
#include "Insights/TimingProfiler/Widgets/SFrameTrack.h"

namespace UE::Insights::FrameInsights
{

class SFrameInsightsWindow;

////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * The Frames graph of a Frame Insights tab.
 * It never reaches the Timing Insights window and never writes the Timing Insights thresholds.
 */
class SFrameInsightsGraph : public TimingProfiler::SFrameTrack
{
public:
	SLATE_BEGIN_ARGS(SFrameInsightsGraph)
	{
		_Clipping = EWidgetClipping::ClipToBounds;
	}
	SLATE_END_ARGS()

	/** Constructs this widget for the window that owns it. */
	void Construct(const FArguments& InArgs, TSharedRef<SFrameInsightsWindow> InWindow);

	/** Resets the graph for a new session. The frame type of the tab stays. */
	void ResetForSession();

	/** The content of the help button popover of the Frame Insights graph. */
	static FPanelHelpContent GetFrameInsightsPanelHelpContent();

	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

protected:
	virtual TSharedPtr<TimingProfiler::STimingView> GetTimingView() const override;
	virtual FPanelHelpContent GetHelpContent() const override;
	virtual void BuildContextMenu(FMenuBuilder& MenuBuilder) override;
	virtual void OnSelectedFrameTypeChanged() override;

private:
	/** Sets both thresholds to the largest value, so no limit lines and no bar tint are drawn. The vertical axis labels keep the tint of the lower threshold. */
	void ApplyFrameLimits();

private:
	TWeakPtr<SFrameInsightsWindow> WindowWeak;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::FrameInsights
