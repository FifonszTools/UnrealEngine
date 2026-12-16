// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"
#include "Settings/AudioToolkitSliderWidgetSettings.h"
#include "Styling/SlateColor.h"
#include "Widgets/SAudioToolkitValueControlWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit
{
	class IAudioToolkitProceduralFill;
	class SAudioToolkitSliderBarWidget;

	/**
	 * A draggable audio slider: custom-painted bar (fill modes, shaped handle) on the shared
	 * value-control back-end (see SAudioToolkitValueControlWidget for the value spaces, the editable
	 * readout, and the provider fan-out).
	 */
	class SAudioToolkitSliderWidget : public SAudioToolkitValueControlWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitSliderWidget)
			: _NormalizedValue(0.0f)
		{}
			SLATE_ARGUMENT(FAudioToolkitSliderWidgetSettings, Settings)

			// Style: bindable per-layer colors; a bound color survives later SetSettings pushes.
			SLATE_ATTRIBUTE(FLinearColor, BackgroundColor)
			SLATE_ATTRIBUTE(FLinearColor, BackplateColor)
			SLATE_ATTRIBUTE(FLinearColor, TrackBackgroundColor)
			SLATE_ATTRIBUTE(FLinearColor, FillColor)
			SLATE_ATTRIBUTE(FLinearColor, HandleColor)
			SLATE_ATTRIBUTE(FSlateColor, TitleColor)
			SLATE_ATTRIBUTE(FSlateColor, LabelTextColor)

			SLATE_ARGUMENT(float, NormalizedValue)

			// Owner-driven normalized value; when set it replaces NormalizedValue. Bound, it is read back every frame, so the
			// owner writes in OnValueChanged and undo or external edits show up.
			SLATE_ATTRIBUTE(float, Value)

			// Owner-supplied readout text shown instead of the formatted value (units hidden). It can show a value the bar cannot reach.
			SLATE_ATTRIBUTE(FText, ValueText)

			// Fired with the typed readout text on an edited commit, instead of parsing it into a value.
			SLATE_EVENT(FOnAudioToolkitValueTextRawCommitted, OnValueTextCommitted)

			// Provider this widget publishes into. Supply one owned by a persistent object (the UMG
			// wrapper passes its own) so receiver registrations survive Slate rebuilds; when null, the
			// widget creates its own (standalone convenience).
			SLATE_ARGUMENT(TSharedPtr<TAudioToolkitValueProvider<float>>, ValueProvider)

			// Fired with the normalized value while the user drags, wheels, or commits text.
			SLATE_EVENT(FOnAudioToolkitValueControlWidgetValueChanged, OnValueChanged)

			// Fired with the normalized value at gesture end: a mouse release that changed the value, wheel notch, text commit.
			SLATE_EVENT(FOnAudioToolkitValueControlWidgetValueChanged, OnValueCommitted)

			// Fired when a mouse drag captures the bar.
			SLATE_EVENT(FSimpleDelegate, OnMouseCaptureBegin)

			// Fired when the captured drag releases.
			SLATE_EVENT(FSimpleDelegate, OnMouseCaptureEnd)

			// Fired by a Ctrl+click (released without dragging) in place of the ResetValue setting; the owner writes the value.
			SLATE_EVENT(FSimpleDelegate, OnResetToDefault)

			// When bound, a right-click opens the returned widget as a context menu.
			SLATE_EVENT(FOnContextMenuOpening, OnContextMenuOpening)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the style + behavior fields from a settings struct.
		// Caller-bound attributes are preserved; everything else is overwritten.
		UE_API void SetSettings(const FAudioToolkitSliderWidgetSettings& InSettings);

		// Marks the bar's fill layer brushes as animated materials, so those layers repaint continuously (the background is marked through SetBackgroundAnimated). Set by the UMG wrapper, which is the only side that can tell a material from a texture.
		UE_API void SetAnimatedFill(bool bInAnimatedFill);

		// Marks the handle brush as an animated material, so the bar repaints continuously. Set by the UMG wrapper, like SetAnimatedFill.
		UE_API void SetAnimatedHandle(bool bInAnimatedHandle);

		// Injects the bar's procedural fill content, driven while FillMode is Procedural. Null disengages it.
		UE_API void SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill);

	protected:
		// SAudioToolkitValueControlWidget interface overrides
		UE_API virtual void SetElementNormalizedValue(float InNormalizedValue) override;
		UE_API virtual void OnMappingChanged(const FAudioToolkitValueMapper& InMapper) override;

	private:
		FAudioToolkitSliderWidgetSettingsSlate Settings;
		TSharedPtr<SAudioToolkitSliderBarWidget> SliderBar;
	};
}

#undef UE_API
