// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AudioToolkitAxisGridWidgetSettings.h"
#include "AudioToolkitContextMenuLayoutSettings.h"
#include "AudioToolkitFillWidgetSettings.h"
#include "AudioToolkitRulerSettings.h"
#include "AudioToolkitWaveformViewerWidgetSettings.h"

#include "AudioToolkitOscilloscopePanelWidgetSettings.generated.h"

namespace UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults
{
	constexpr float MinTimeWindowMs = 1.0f;
	constexpr float TimeWindowMs = 10.0f;
	constexpr float MaxTimeWindowMs = 1000.0f;

	// Hard ceiling on the authored maximum time window; bounds worst-case capture memory.
	// Twice this must fit the samples provider's MaxWindowMs (10000), or a triggered window gets less than it asks for.
	constexpr float AbsoluteMaxTimeWindowMs = 5000.0f;

	constexpr int32 Channel = 1;
	constexpr EAudioToolkitWaveformTriggerMode TriggerMode = EAudioToolkitWaveformTriggerMode::None;
	constexpr float TriggerThreshold = 0.0f;
	constexpr bool bShowGrid = true;
	constexpr EAudioToolkitWaveformTimeUnit TimeUnit = EAudioToolkitWaveformTimeUnit::Milliseconds;
	constexpr EAudioToolkitWaveformAmplitudeUnit AmplitudeUnit = EAudioToolkitWaveformAmplitudeUnit::Linear;

	// Keeps the auto-spaced labels readable on a tall or wide plot.
	constexpr float RulerMinSpacing = 50.0f;

	constexpr bool bGridFollowsRulers = true;

	// Minor segments per gap between labelled time lines, as in the AudioWidgets oscilloscope; none on the amplitude axis.
	constexpr int32 TimeGridMinorDivisions = 5;
	constexpr int32 AmplitudeGridMinorDivisions = 0;

	// A black band behind the time ruler and none behind the amplitude ruler, as in the AudioWidgets oscilloscope.
	inline FLinearColor GetDefaultTimeRulerBackgroundColor()
	{
		return FLinearColor::Black;
	}

	inline FLinearColor GetDefaultAmplitudeRulerBackgroundColor()
	{
		return FLinearColor::Transparent;
	}

	// The amplitude ruler sits left of the plot and the time ruler above it, as in the AudioWidgets oscilloscope.
	// Both rulers show their units on their labels.
	inline FAudioToolkitRulerSettings GetDefaultAmplitudeRulerSettings()
	{
		FAudioToolkitRulerSettings Settings;
		Settings.MinSpacing = RulerMinSpacing;
		Settings.Side = EAudioToolkitRulerSide::LeftOrTop;
		Settings.bShowLabelUnits = true;

		return Settings;
	}

	inline FAudioToolkitRulerSettings GetDefaultTimeRulerSettings()
	{
		FAudioToolkitRulerSettings Settings;
		Settings.MinSpacing = RulerMinSpacing;
		Settings.Side = EAudioToolkitRulerSide::LeftOrTop;
		Settings.bShowLabelUnits = true;

		return Settings;
	}
}

// UMG / Persistence side structs
USTRUCT(BlueprintType)
struct FAudioToolkitOscilloscopePanelWidgetSettings
{
	GENERATED_BODY()

	// Settings for the background layer, drawn behind the waveform, grids and rulers.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Background")
	FAudioToolkitFillWidgetSettings BackgroundSettings;

	// Settings for the two grid overlays (time and amplitude axes).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Grid")
	FAudioToolkitAxisGridWidgetSettings GridSettings;

	// Whether the grid overlays are drawn.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Grid")
	bool bShowGrid = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::bShowGrid;

	// Whether the grid lines sit on the ruler hashes.
	// Off, they follow the grid's divide mode.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Grid")
	bool bGridFollowsRulers = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::bGridFollowsRulers;

	// Minor segments per gap between time grid lines, 0 or 1 for none; overrides the grid settings' value for the time axis.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Grid", meta = (ClampMin = "0", ClampMax = "10"))
	int32 TimeGridMinorDivisions = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::TimeGridMinorDivisions;

	// Minor segments per gap between amplitude grid lines, 0 or 1 for none; overrides the grid settings' value for the amplitude axis.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Grid", meta = (ClampMin = "0", ClampMax = "10"))
	int32 AmplitudeGridMinorDivisions = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::AmplitudeGridMinorDivisions;

	// Amplitude ruler, from -1 to 1.
	// Side: LeftOrTop puts it left of the plot, RightOrBottom right of it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	FAudioToolkitRulerSettings AmplitudeRulerSettings = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::GetDefaultAmplitudeRulerSettings();

	// Color of the band behind the amplitude ruler; transparent shows the panel background.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	FLinearColor AmplitudeRulerBackgroundColor = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::GetDefaultAmplitudeRulerBackgroundColor();

	// Labels of the amplitude ruler: the linear value, or the level in dB of its distance from zero.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	EAudioToolkitWaveformAmplitudeUnit AmplitudeUnit = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::AmplitudeUnit;

	// Time ruler, from 0 to the time window.
	// Side: LeftOrTop puts it above the plot, RightOrBottom below it.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	FAudioToolkitRulerSettings TimeRulerSettings = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::GetDefaultTimeRulerSettings();

	// Color of the band behind the time ruler; transparent shows the panel background.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	FLinearColor TimeRulerBackgroundColor = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::GetDefaultTimeRulerBackgroundColor();

	// Unit of the time ruler's labels.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rulers")
	EAudioToolkitWaveformTimeUnit TimeUnit = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::TimeUnit;

	// Settings for the waveform viewer.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Viewer")
	FAudioToolkitWaveformViewerWidgetSettings ViewerSettings;

	// Length of time the display spans, in milliseconds, capped at MaxTimeWindowMs.
	// The context menu overrides this live without writing back.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior", meta = (ClampMin = "1.0", ClampMax = "5000.0", UIMax = "1000.0"))
	float TimeWindowMs = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::TimeWindowMs;

	// Upper bound for TimeWindowMs.
	// The provider keeps twice this window, so a trigger has room to search, and lower values save memory.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior", meta = (ClampMin = "1.0", ClampMax = "5000.0"))
	float MaxTimeWindowMs = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::MaxTimeWindowMs;

	// 1-based channel to draw; clamped to the channels the source has.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior", meta = (ClampMin = "1", UIMin = "1"))
	int32 Channel = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::Channel;

	// Which threshold crossing the waveform starts at.
	// With a trigger, the panel requests twice the maximum time window to search in.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior")
	EAudioToolkitWaveformTriggerMode TriggerMode = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::TriggerMode;

	// Level the trigger crossing is detected at.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior", meta = (ClampMin = "-1.0", ClampMax = "1.0", EditCondition = "TriggerMode != EAudioToolkitWaveformTriggerMode::None"))
	float TriggerThreshold = UE::Audio::WidgetToolkit::OscilloscopePanelWidgetSettingsDefaults::TriggerThreshold;

	// Column widths of the right-click menu rows.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Context Menu")
	FAudioToolkitContextMenuLayoutSettings ContextMenuLayout;
};
