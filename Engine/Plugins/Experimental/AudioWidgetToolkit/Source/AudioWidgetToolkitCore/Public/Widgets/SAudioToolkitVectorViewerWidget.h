// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Math/Color.h"
#include "Settings/AudioToolkitVectorViewerWidgetSettings.h"
#include "Widgets/SLeafWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class FMenuBuilder;

namespace UE::Audio::WidgetToolkit
{
	/**
	 * Draws an X/Y (Lissajous) trace from interleaved sample data. Mono plots (sample, 0); stereo/multi plots the first two channels as (L, R).
	 */
	class SAudioToolkitVectorViewerWidget : public SLeafWidget, public IAudioDataReceiver<FAudioToolkitFixedSampledSequenceView>
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitVectorViewerWidget)
			: _LineColor(VectorViewerWidgetSettingsDefaults::GetDefaultLineColor())
			, _LineThickness(VectorViewerWidgetSettingsDefaults::LineThickness)
			, _DesiredSize(VectorViewerWidgetSettingsDefaults::GetDefaultDesiredSize())
			, _ScaleFactor(VectorViewerWidgetSettingsDefaults::ScaleFactor)
		{}
			// Style
			SLATE_ATTRIBUTE(FSlateColor, LineColor)
			SLATE_ATTRIBUTE(float, LineThickness)
			SLATE_ATTRIBUTE(FVector2D, DesiredSize)

			// Behavior
			SLATE_ATTRIBUTE(float, ScaleFactor)

			// Fired once an edit made through this widget's context menu entries is done: a committed number, or when the
			// color picker closes.
			SLATE_EVENT(FSimpleDelegate, OnContextMenuEditFinished)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the style + behavior fields from a settings struct (used by the UMG wrapper). Only overwrites fields that are not caller-bound.
		UE_API void SetSettings(const FAudioToolkitVectorViewerWidgetSettings& InSettings);

		// The settings the context menu's reset buttons restore; the struct defaults until set.
		UE_API void SetResetSettings(const FAudioToolkitVectorViewerWidgetSettings& InResetSettings);

		// Appends this widget's editable options to a context menu, skipping caller-bound settings. Sections are the caller's responsibility.
		UE_API void AddContextMenuEntries(FMenuBuilder& OutMenuBuilder);

		// Current line color.
		UE_API FSlateColor GetLineColor() const;

		// Current trace thickness, in slate units, and scale.
		UE_API float GetLineThickness() const;
		UE_API float GetScaleFactor() const;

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
		void HandleScaleChanged(const float InNewValue);

		// Live color the menu swatch binds to.
		FLinearColor GetLineLinearColor() const;

		FAudioToolkitVectorViewerWidgetSettingsSlate Settings;

		FAudioToolkitVectorViewerWidgetSettings ResetSettings;

		FAudioToolkitFixedSampledSequenceView View;

		// Reused across paints to avoid a per-frame allocation on the audio-rate paint path.
		mutable TArray<FVector2f> PointsToDraw;

		FSimpleDelegate OnContextMenuEditFinished;
	};
}

#undef UE_API
