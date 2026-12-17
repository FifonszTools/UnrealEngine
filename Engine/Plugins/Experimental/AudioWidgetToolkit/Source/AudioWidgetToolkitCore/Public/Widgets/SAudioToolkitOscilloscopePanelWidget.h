// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/AudioThreadSafeDataRangeReceiver.h"
#include "Layout/Margin.h"
#include "Layout/Visibility.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Settings/AudioToolkitOscilloscopePanelWidgetSettings.h"
#include "Styling/SlateColor.h"
#include "Widgets/SCompoundWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class FMenuBuilder;
class SGridPanel;

namespace UE::Audio::WidgetToolkit
{
	class IAudioToolkitProceduralFill;
	class SAudioToolkitAxisGridWidget;
	class SAudioToolkitFillWidget;
	class SAudioToolkitRulerWidget;
	class SAudioToolkitWaveformViewerWidget;

	/**
	 * Composes a waveform viewer with two grid overlays, an amplitude ruler beside it and a time ruler above or below it.
	 * Data pushed to the panel is forwarded to the viewer.
	 * The panel requests its time window from the provider, and twice its maximum time window while a trigger is set so the viewer has room to find a crossing.
	 */
	class SAudioToolkitOscilloscopePanelWidget : public SCompoundWidget, public TAudioThreadSafeDataRangeReceiver<FAudioToolkitFixedSampledSequenceView>
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitOscilloscopePanelWidget)
			: _BackgroundColor(FillPainterSettingsDefaults::GetDefaultFillColor())
			, _ShowGrid(OscilloscopePanelWidgetSettingsDefaults::bShowGrid)
			, _TimeWindowMs(OscilloscopePanelWidgetSettingsDefaults::TimeWindowMs)
			, _MaxTimeWindowMs(OscilloscopePanelWidgetSettingsDefaults::MaxTimeWindowMs)
			, _Channel(OscilloscopePanelWidgetSettingsDefaults::Channel)
			, _TriggerMode(OscilloscopePanelWidgetSettingsDefaults::TriggerMode)
			, _TriggerThreshold(OscilloscopePanelWidgetSettingsDefaults::TriggerThreshold)
		{}
			// Style
			SLATE_ATTRIBUTE(FLinearColor, BackgroundColor)
			SLATE_ATTRIBUTE(bool, ShowGrid)

			// Behavior
			SLATE_ARGUMENT(float, TimeWindowMs)
			SLATE_ARGUMENT(float, MaxTimeWindowMs)
			SLATE_ARGUMENT(int32, Channel)
			SLATE_ARGUMENT(EAudioToolkitWaveformTriggerMode, TriggerMode)
			SLATE_ARGUMENT(float, TriggerThreshold)

			// Context menu
			SLATE_ARGUMENT(FAudioToolkitContextMenuLayoutSettings, ContextMenuLayout)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the aggregate settings, forwarding each part to the child widgets.
		UE_API void SetSettings(const FAudioToolkitOscilloscopePanelWidgetSettings& InSettings);

		// IAudioDataReceiver interface overrides
		UE_API virtual void SetData(const FAudioToolkitFixedSampledSequenceView& InData) override;

		// IAudioDataRangeReceiver interface overrides
		UE_API virtual FOnViewRequestChanged& OnViewRequestChanged() override;

		// The current view request, for passing to a provider at registration.
		UE_API FAudioToolkitViewRequest GetViewRequest() const;

		// SWidget interface overrides
		UE_API virtual FReply OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
		UE_API virtual void Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

		// Sets the displayed time window, clamped to MaxTimeWindowMs.
		// Broadcasts on change so an attached provider re-sizes.
		UE_API void SetTimeWindowMs(const float InDesiredMs);

		// Sets the maximum time window, clamped to AbsoluteMaxTimeWindowMs.
		// Re-clamps the current window and broadcasts on change.
		UE_API void SetMaxTimeWindowMs(const float InMaxMs);

		// 1-based channel to draw.
		UE_API void SetChannel(const int32 InChannel);

		// Sets the trigger mode.
		// Broadcasts when a trigger is turned on or off, since that doubles or halves the requested window.
		UE_API void SetTriggerMode(const EAudioToolkitWaveformTriggerMode InTriggerMode);

		// Sets the trigger threshold, clamped to -1..1.
		UE_API void SetTriggerThreshold(const float InTriggerThreshold);

		// Sets the unit of the time ruler's labels.
		UE_API void SetTimeUnit(const EAudioToolkitWaveformTimeUnit InTimeUnit);

		// Sets the unit of the amplitude ruler's labels.
		UE_API void SetAmplitudeUnit(const EAudioToolkitWaveformAmplitudeUnit InAmplitudeUnit);

		// Marks the background brush fill as animated, forwarded to the background widget.
		UE_API void SetAnimatedFill(bool bInAnimatedFill);

		// Injects procedural background content, forwarded to the background widget.
		UE_API void SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill);

	private:
		// Builds the right-click context menu exposing the channel, trigger, axes and style controls, each resettable to AuthoredSettings.
		TSharedRef<SWidget> BuildContextMenu();

		// Add the rows of one context menu section.
		void AddTriggerMenuEntries(FMenuBuilder& OutMenuBuilder);
		void AddTimeAxisMenuEntries(FMenuBuilder& OutMenuBuilder);
		void AddAmplitudeAxisMenuEntries(FMenuBuilder& OutMenuBuilder);
		void AddGridMenuEntries(FMenuBuilder& OutMenuBuilder);

		// How many of TimeUnit make one millisecond, so the menu can show the time window in the time unit.
		double GetTimeUnitsPerMs() const;

		// Clamps and stores both time windows, broadcasting once when either changed.
		void ApplyTimeWindows(const float InMaxMs, const float InDesiredMs);

		// Points the time ruler at 0..DesiredTimeWindowMs in TimeUnit, with the matching units text.
		void UpdateTimeRuler();

		// Stores and pushes the ruler settings, re-placing the rulers when a side changed.
		void ApplyRulerSettings(const FAudioToolkitRulerSettings& InAmplitudeSettings, const FAudioToolkitRulerSettings& InTimeSettings);

		// Places the plot and the two rulers in the layout grid, each ruler on the side its settings name.
		void RebuildLayout();

		// Pushes GridSettings to both overlays with their axis, minor divisions and, when following, the ruler hashes.
		void ApplyGridSettings();

		// Places both overlays' lines on the ruler hashes while bGridFollowsRulers, else splits the plot evenly.
		// Leaves their style alone.
		void ApplyGridLineSources();

		// Ruler band colors the band borders bind to.
		FSlateColor GetAmplitudeRulerBackgroundColor() const;
		FSlateColor GetTimeRulerBackgroundColor() const;

		// Room around the content for ruler labels that paint past the ends of their rulers.
		FMargin GetContentPadding() const;

		// Visibility both grid overlays bind to, driven by bShowGrid.
		EVisibility GetGridVisibility() const;

		// Amplitude grid style attributes bind to these, following the time grid.
		FSlateColor GetFollowGridColor() const;
		float GetFollowGridThickness() const;

		TSharedPtr<SGridPanel> LayoutGrid;
		TSharedPtr<SWidget> AmplitudeRulerBand;
		TSharedPtr<SWidget> TimeRulerBand;
		TSharedPtr<SWidget> PlotWidget;
		TSharedPtr<SAudioToolkitFillWidget> BackgroundWidget;
		TSharedPtr<SAudioToolkitWaveformViewerWidget> WaveformViewerWidget;
		TSharedPtr<SAudioToolkitAxisGridWidget> GridWidgetTime;
		TSharedPtr<SAudioToolkitAxisGridWidget> GridWidgetAmplitude;
		TSharedPtr<SAudioToolkitRulerWidget> AmplitudeRulerWidget;
		TSharedPtr<SAudioToolkitRulerWidget> TimeRulerWidget;

		// Authored maximum time window in milliseconds; sizes the provider's capture buffer to twice this window.
		float MaxTimeWindowMs = OscilloscopePanelWidgetSettingsDefaults::MaxTimeWindowMs;

		// Live time window driving the provider, the viewer, the time ruler and the menu spin box.
		float DesiredTimeWindowMs = OscilloscopePanelWidgetSettingsDefaults::TimeWindowMs;

		int32 Channel = OscilloscopePanelWidgetSettingsDefaults::Channel;
		EAudioToolkitWaveformTriggerMode TriggerMode = OscilloscopePanelWidgetSettingsDefaults::TriggerMode;
		float TriggerThreshold = OscilloscopePanelWidgetSettingsDefaults::TriggerThreshold;

		FAudioToolkitRulerSettings AmplitudeRulerSettings = OscilloscopePanelWidgetSettingsDefaults::GetDefaultAmplitudeRulerSettings();
		FAudioToolkitRulerSettings TimeRulerSettings = OscilloscopePanelWidgetSettingsDefaults::GetDefaultTimeRulerSettings();
		EAudioToolkitWaveformTimeUnit TimeUnit = OscilloscopePanelWidgetSettingsDefaults::TimeUnit;
		EAudioToolkitWaveformAmplitudeUnit AmplitudeUnit = OscilloscopePanelWidgetSettingsDefaults::AmplitudeUnit;
		FLinearColor AmplitudeRulerBackgroundColor = OscilloscopePanelWidgetSettingsDefaults::GetDefaultAmplitudeRulerBackgroundColor();
		FLinearColor TimeRulerBackgroundColor = OscilloscopePanelWidgetSettingsDefaults::GetDefaultTimeRulerBackgroundColor();

		FAudioToolkitAxisGridWidgetSettings GridSettings;
		bool bGridFollowsRulers = OscilloscopePanelWidgetSettingsDefaults::bGridFollowsRulers;
		int32 TimeGridMinorDivisions = OscilloscopePanelWidgetSettingsDefaults::TimeGridMinorDivisions;
		int32 AmplitudeGridMinorDivisions = OscilloscopePanelWidgetSettingsDefaults::AmplitudeGridMinorDivisions;

		// Sample rate the time ruler was last built for; a Samples axis rebuilds when the data's rate differs.
		uint32 TimeRulerSampleRate = 0;

		// Ruler sides the layout grid was last built for; unset before the first build.
		TOptional<EAudioToolkitRulerSide> BuiltAmplitudeRulerSide;
		TOptional<EAudioToolkitRulerSide> BuiltTimeRulerSide;

		// When caller-bound, SetSettings leaves it alone and the context-menu toggle is hidden.
		TAttribute<bool> bShowGrid = OscilloscopePanelWidgetSettingsDefaults::bShowGrid;

		// Column widths of the context menu rows, passed on to the child widgets' entries.
		FAudioToolkitContextMenuLayoutSettings ContextMenuLayout;

		// Values the context menu resets to: the last ones constructed or pushed through the settings.
		FAudioToolkitOscilloscopePanelWidgetSettings AuthoredSettings;

		FOnViewRequestChanged ViewRequestChangedDelegate;
	};
}

#undef UE_API
