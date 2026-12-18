// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Settings/AudioToolkitContextMenuLayoutSettings.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Settings/AudioToolkitFillWidgetSettings.h"
#include "Widgets/SLeafWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class FMenuBuilder;

namespace UE::Audio::WidgetToolkit
{
	class IAudioToolkitProceduralFill;

	/**
	 * A stretchable fill layer painted through the shared fill painter: the composite widgets' background and value layers, and the standalone fill widget.
	 * Supports solid, gradient, brush, and injected procedural fills, with optional rounded corners.
	 * Reports a zero desired size, so it sizes purely from its parent slot.
	 */
	class SAudioToolkitFillWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitFillWidget)
			: _Color(FillWidgetSettingsDefaults::GetDefaultColor())
			, _CornerRadius(FillWidgetSettingsDefaults::CornerRadius)
			, _FillAmount(FillWidgetSettingsDefaults::FillAmount)
			, _FillMode(EAudioWidgetToolkitFillMode::Solid)
			, _FillOrientation(Orient_Vertical)
			, _GradientEndpoint(1.0f)
			, _GradientMode(EAudioWidgetToolkitGradientMode::Auto)
			, _ShowFill(FillPainterSettingsDefaults::bShowFill)
		{}
			// Style
			SLATE_ARGUMENT(FSlateBrush, Brush)
			SLATE_ATTRIBUTE(FLinearColor, Color)
			SLATE_ATTRIBUTE(float, CornerRadius)
			SLATE_ATTRIBUTE(float, FillAmount)
			SLATE_ATTRIBUTE(EAudioWidgetToolkitFillMode, FillMode)
			SLATE_ATTRIBUTE(TEnumAsByte<EOrientation>, FillOrientation)
			SLATE_ATTRIBUTE(float, GradientEndpoint)
			SLATE_ATTRIBUTE(EAudioWidgetToolkitGradientMode, GradientMode)
			SLATE_ATTRIBUTE(TArray<FAudioWidgetToolkitGradientStop>, GradientStops) // A bound getter must supply stops pre-sorted in ascending Position order.
			SLATE_ATTRIBUTE(bool, ShowFill)

			// Fired once an edit made through this widget's context menu entries is done: when the color picker closes.
			SLATE_EVENT(FSimpleDelegate, OnContextMenuEditFinished)
		SLATE_END_ARGS()

		// Defined out of line so builds that merge modules into shared DLLs always have them to export: other modules import them, and the implicit versions can be inlined away.
		UE_API SAudioToolkitFillWidget();
		UE_API virtual ~SAudioToolkitFillWidget() override;

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the style fields from a settings struct.
		// Only overwrites settings that are not bound attributes.
		UE_API void SetSettings(const FAudioToolkitFillWidgetSettings& InSettings);

		// Updates the fill from a settings struct.
		// Only overwrites settings that are not bound attributes.
		UE_API void SetFillPainterSettings(const FAudioToolkitFillPainterSettings& InFillPainterSettings);

		// The settings the context menu's reset buttons restore; the color is the one setting the menu edits.
		UE_API void SetResetSettings(const FAudioToolkitFillWidgetSettings& InResetSettings);

		// Appends this widget's editable options to a context menu, skipping caller-bound settings. Sections are the caller's responsibility.
		// The color resets to the SetResetSettings color, else to the last one constructed or pushed through the settings.
		UE_API void AddContextMenuEntries(FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout = {});

		// Sets the fill color (solid mode).
		// No-op while the color is caller-bound.
		UE_API void SetColor(const FLinearColor& InColor);

		// Sets the 0..1 portion of the travel the fill covers.
		// No-op while the fill amount is caller-bound.
		UE_API void SetFillAmount(const float InFillAmount);

		// Sets the 0..1 position along the travel the fill starts from, so it spans from there to the fill amount; 0 fills from the travel start.
		UE_API void SetFillStart(const float InFillStart);

		// Sets the fill orientation.
		// No-op while the orientation is caller-bound.
		UE_API void SetFillOrientation(const EOrientation InFillOrientation);

		// Sets the corner radius of the fill's rounded silhouette, in slate units.
		// No-op while the radius is caller-bound.
		UE_API void SetCornerRadius(const float InCornerRadius);

		// Marks the background as animated (e.g. a material rather than a solid fill/static texture), so the widget repaints continuously.
		UE_API void SetAnimatedFill(const bool bInAnimatedFill);

		// Injects the procedural fill content, driven on a timer while FillMode is Procedural.
		// Null disengages it.
		UE_API void SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill);

		UE_API FLinearColor GetColor() const;
		UE_API EAudioWidgetToolkitFillMode GetFillMode() const;
		UE_API bool IsShowingFill() const;

		// SWidget interface overrides
		UE_API virtual int32 OnPaint(const FPaintArgs& InArgs, const FGeometry& InAllottedGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutDrawElements, int32 InLayerId, const FWidgetStyle& InWidgetStyle, bool bInParentEnabled) const override;
		UE_API virtual FVector2D ComputeDesiredSize(float InLayoutScaleMultiplier) const override;
		UE_API virtual bool ComputeVolatility() const override;

	private:
		// Context-menu handler.
		UE_API void HandleColorChanged(const FLinearColor InNewColor);

		// Procedural fill: the content is owned by the injected implementation; the widget only drives it on a timer.
		UE_API EActiveTimerReturnType UpdateProceduralTexture(const double InCurrentTime, const float InDeltaTime);
		UE_API bool ShouldRunProceduralTimer() const;
		UE_API void UpdateProceduralTimer();
		UE_API void StartProceduralTimer();
		UE_API void StopProceduralTimer();

		FAudioToolkitFillWidgetSettingsSlate Settings;

		// Color the context menu resets to until SetResetSettings sets one.
		FLinearColor AuthoredColor = FLinearColor::White;
		TOptional<FLinearColor> ResetColor;

		TSharedPtr<IAudioToolkitProceduralFill> ProceduralFill;
		TSharedPtr<FActiveTimerHandle> ProceduralTimerHandle;
		mutable FIntPoint CachedPixelSize = FIntPoint::ZeroValue;

		// A runtime position set by code (a range bar's lower bound), so it lives beside the settings rather than in them.
		float FillStart = 0.0f;

		bool bAnimatedFill = false;

		FSimpleDelegate OnContextMenuEditFinished;
	};
}

#undef UE_API
