// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"
#include "Math/Vector2D.h"
#include "Misc/Attribute.h"
#include "Styling/SlateColor.h"

#include "AudioToolkitWaveformViewerWidgetSettings.generated.h"

// Which crossing of the trigger threshold the waveform starts at.
// None shows the newest samples.
UENUM(BlueprintType)
enum class EAudioToolkitWaveformTriggerMode : uint8
{
	None,
	Rising,
	Falling
};

// Unit of the time axis labels.
UENUM(BlueprintType)
enum class EAudioToolkitWaveformTimeUnit : uint8
{
	Milliseconds,
	Seconds,
	Samples
};

// Unit of the amplitude axis labels.
// Decibels label each hash with the level of its distance from zero.
UENUM(BlueprintType)
enum class EAudioToolkitWaveformAmplitudeUnit : uint8
{
	Linear,
	Decibels
};

namespace UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults
{
	// The AudioWidgets oscilloscope's line thickness.
	constexpr float LineThickness = 2.0f;
	constexpr float TriggerLineThickness = 2.0f;
	constexpr bool bShowTriggerLine = true;
	constexpr bool bShowZeroLine = true;
	constexpr float ZeroLineThickness = 1.0f;

	// The AudioWidgets oscilloscope's line color.
	inline FSlateColor GetDefaultLineColor()
	{
		return FSlateColor(FLinearColor(0.1f, 1.0f, 0.55f));
	}

	// The AudioWidgets oscilloscope's zero line color.
	inline FSlateColor GetDefaultZeroLineColor()
	{
		return FSlateColor(FLinearColor(0.3f, 0.3f, 0.3f));
	}

	// The AudioWidgets oscilloscope's trigger line color.
	inline FSlateColor GetDefaultTriggerLineColor()
	{
		return FSlateColor(FLinearColor(1.0f, 0.91f, 0.34f));
	}

	inline FVector2D GetDefaultDesiredSize()
	{
		return FVector2D(720.0, 360.0);
	}
}

// The struct pairs below are parallel and MUST be kept in sync.

// SWidget side structs
namespace UE::Audio::WidgetToolkit
{
	struct FAudioToolkitWaveformViewerWidgetSettingsSlate
	{
		// Style
		TAttribute<FSlateColor> LineColor = WaveformViewerWidgetSettingsDefaults::GetDefaultLineColor();
		TAttribute<float> LineThickness = WaveformViewerWidgetSettingsDefaults::LineThickness;
		TAttribute<FVector2D> DesiredSize = WaveformViewerWidgetSettingsDefaults::GetDefaultDesiredSize();
		TAttribute<bool> bShowZeroLine = WaveformViewerWidgetSettingsDefaults::bShowZeroLine;
		TAttribute<FSlateColor> ZeroLineColor = WaveformViewerWidgetSettingsDefaults::GetDefaultZeroLineColor();
		TAttribute<float> ZeroLineThickness = WaveformViewerWidgetSettingsDefaults::ZeroLineThickness;
		TAttribute<bool> bShowTriggerLine = WaveformViewerWidgetSettingsDefaults::bShowTriggerLine;
		TAttribute<FSlateColor> TriggerLineColor = WaveformViewerWidgetSettingsDefaults::GetDefaultTriggerLineColor();
		TAttribute<float> TriggerLineThickness = WaveformViewerWidgetSettingsDefaults::TriggerLineThickness;
	};
}


// UMG / Persistence side structs
USTRUCT(BlueprintType)
struct FAudioToolkitWaveformViewerWidgetSettings
{
	GENERATED_BODY()

	// Color of the waveform line.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	FSlateColor LineColor = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::GetDefaultLineColor();

	// Thickness of the waveform line, in slate units.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (ClampMin = "0.1", ClampMax = "10.0"))
	float LineThickness = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::LineThickness;

	// Desired size of the widget, in slate units.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	FVector2D DesiredSize = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::GetDefaultDesiredSize();

	// Whether a line is drawn at zero amplitude, behind the waveform.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	bool bShowZeroLine = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::bShowZeroLine;

	// Color of the zero line.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (EditCondition = "bShowZeroLine"))
	FSlateColor ZeroLineColor = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::GetDefaultZeroLineColor();

	// Thickness of the zero line, in slate units.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (ClampMin = "0.1", ClampMax = "10.0", EditCondition = "bShowZeroLine"))
	float ZeroLineThickness = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::ZeroLineThickness;

	// Whether the trigger threshold line is drawn while a trigger mode is set.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	bool bShowTriggerLine = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::bShowTriggerLine;

	// Color of the trigger threshold line.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (EditCondition = "bShowTriggerLine"))
	FSlateColor TriggerLineColor = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::GetDefaultTriggerLineColor();

	// Thickness of the trigger threshold line, in slate units.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (ClampMin = "0.1", ClampMax = "10.0", EditCondition = "bShowTriggerLine"))
	float TriggerLineThickness = UE::Audio::WidgetToolkit::WaveformViewerWidgetSettingsDefaults::TriggerLineThickness;
};
