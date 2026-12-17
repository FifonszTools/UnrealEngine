// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Math/Color.h"
#include "Settings/AudioToolkitContextMenuLayoutSettings.h"
#include "Settings/AudioToolkitWaveformViewerWidgetSettings.h"
#include "Widgets/SLeafWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class FMenuBuilder;

namespace UE::Audio::WidgetToolkit
{
	/**
	 * Draws one channel of interleaved sample data as a waveform over a time window, +1 at the top and -1 at the bottom.
	 * With a trigger mode set, the trace starts at the latest threshold crossing that leaves a full window after it, so a periodic signal stands still.
	 * The view should then hold at least twice the time window, and a longer view holds slower signals still.
	 * Without a trigger mode, the newest samples are drawn with the most recent at the right edge.
	 */
	class SAudioToolkitWaveformViewerWidget : public SLeafWidget, public IAudioDataReceiver<FAudioToolkitFixedSampledSequenceView>
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitWaveformViewerWidget)
			: _LineColor(WaveformViewerWidgetSettingsDefaults::GetDefaultLineColor())
			, _LineThickness(WaveformViewerWidgetSettingsDefaults::LineThickness)
			, _DesiredSize(WaveformViewerWidgetSettingsDefaults::GetDefaultDesiredSize())
			, _ShowZeroLine(WaveformViewerWidgetSettingsDefaults::bShowZeroLine)
			, _ZeroLineColor(WaveformViewerWidgetSettingsDefaults::GetDefaultZeroLineColor())
			, _ZeroLineThickness(WaveformViewerWidgetSettingsDefaults::ZeroLineThickness)
			, _ShowTriggerLine(WaveformViewerWidgetSettingsDefaults::bShowTriggerLine)
			, _TriggerLineColor(WaveformViewerWidgetSettingsDefaults::GetDefaultTriggerLineColor())
			, _TriggerLineThickness(WaveformViewerWidgetSettingsDefaults::TriggerLineThickness)
			, _TimeWindowMs(10.0f)
			, _Channel(1)
			, _TriggerMode(EAudioToolkitWaveformTriggerMode::None)
			, _TriggerThreshold(0.0f)
		{}
			// Style
			SLATE_ATTRIBUTE(FSlateColor, LineColor)
			SLATE_ATTRIBUTE(float, LineThickness)
			SLATE_ATTRIBUTE(FVector2D, DesiredSize)
			SLATE_ATTRIBUTE(bool, ShowZeroLine)
			SLATE_ATTRIBUTE(FSlateColor, ZeroLineColor)
			SLATE_ATTRIBUTE(float, ZeroLineThickness)
			SLATE_ATTRIBUTE(bool, ShowTriggerLine)
			SLATE_ATTRIBUTE(FSlateColor, TriggerLineColor)
			SLATE_ATTRIBUTE(float, TriggerLineThickness)

			// Behavior
			SLATE_ARGUMENT(float, TimeWindowMs)
			SLATE_ARGUMENT(int32, Channel)
			SLATE_ARGUMENT(EAudioToolkitWaveformTriggerMode, TriggerMode)
			SLATE_ARGUMENT(float, TriggerThreshold)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the style fields from a settings struct.
		// Only overwrites fields that are not caller-bound.
		UE_API void SetSettings(const FAudioToolkitWaveformViewerWidgetSettings& InSettings);

		// Appends this widget's editable style options to a context menu, skipping caller-bound settings.
		// The caller adds the menu sections.
		// Each option resets to the value last constructed or pushed through the settings.
		UE_API void AddContextMenuEntries(FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

		// Length of time the display spans, in milliseconds.
		UE_API void SetTimeWindowMs(float InTimeWindowMs);

		// 1-based channel to draw; clamped to the channels the data has.
		UE_API void SetChannel(int32 InChannel);

		UE_API void SetTriggerMode(EAudioToolkitWaveformTriggerMode InTriggerMode);
		UE_API void SetTriggerThreshold(float InTriggerThreshold);

		// Channel count of the latest data; 0 before any data arrives.
		UE_API int32 GetNumChannels() const;

		// Sample rate of the latest data; 0 before any data arrives.
		UE_API uint32 GetSampleRate() const;

		// IAudioDataReceiver interface overrides
		UE_API virtual void SetData(const FAudioToolkitFixedSampledSequenceView& InData) override;

		// SWidget interface overrides
		UE_API virtual int32 OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const override;
		UE_API virtual FVector2D ComputeDesiredSize(float InLayoutScaleMultiplier) const override;
		UE_API virtual bool ComputeVolatility() const override;

	private:
		// Context-menu handlers.
		void HandleLineColorChanged(const FLinearColor InNewColor);
		void HandleLineThicknessChanged(const float InNewValue);

		void HandleShowZeroLineChanged(const bool bInShowZeroLine);
		bool IsShowZeroLineChecked() const;
		void HandleZeroLineColorChanged(const FLinearColor InNewColor);
		void HandleZeroLineThicknessChanged(const float InNewValue);
		void HandleShowTriggerLineChanged(const bool bInShowTriggerLine);
		bool IsShowTriggerLineChecked() const;
		void HandleTriggerLineColorChanged(const FLinearColor InNewColor);
		void HandleTriggerLineThicknessChanged(const float InNewValue);

		// Live values the menu rows bind to.
		float GetLineThickness() const;
		float GetZeroLineThickness() const;
		float GetTriggerLineThickness() const;

		// Live colours the menu swatches bind to.
		FLinearColor GetLineColor() const;
		FLinearColor GetZeroLineColor() const;
		FLinearColor GetTriggerLineColor() const;

		FAudioToolkitWaveformViewerWidgetSettingsSlate Settings;

		// Values the context menu resets to: the last ones constructed or pushed through the settings.
		FAudioToolkitWaveformViewerWidgetSettings AuthoredSettings;

		float TimeWindowMs = 10.0f;
		int32 Channel = 1;
		EAudioToolkitWaveformTriggerMode TriggerMode = EAudioToolkitWaveformTriggerMode::None;
		float TriggerThreshold = 0.0f;

		FAudioToolkitFixedSampledSequenceView View;

		// Reused across paints, so building the points allocates only when the display grows.
		// Each line draw still copies the points it is given.
		mutable TArray<FVector2f> PointsToDraw;
	};
}

#undef UE_API
