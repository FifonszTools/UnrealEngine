// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"
#include "Settings/AudioToolkitKnobWidgetSettings.h"
#include "Styling/SlateColor.h"
#include "Widgets/SAudioToolkitValueControlWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit
{
	class IAudioToolkitProceduralFill;
	class SAudioToolkitKnobDialWidget;

	/**
	 * A rotary audio knob: custom-painted dial (body, indicator, value arc with fill modes) on the shared
	 * value-control back-end (see SAudioToolkitValueControlWidget for the value spaces, the editable
	 * readout, and the provider fan-out). Drags are vertical and anchored: up increases.
	 */
	class SAudioToolkitKnobWidget : public SAudioToolkitValueControlWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitKnobWidget)
			: _NormalizedValue(0.0f)
		{}
			SLATE_ARGUMENT(FAudioToolkitKnobWidgetSettings, Settings)

			// Style: bindable per-layer colors; a bound color survives later SetSettings pushes.
			SLATE_ATTRIBUTE(FLinearColor, BackgroundColor)
			SLATE_ATTRIBUTE(FLinearColor, TrackBackgroundColor)
			SLATE_ATTRIBUTE(FLinearColor, FillColor)
			SLATE_ATTRIBUTE(FLinearColor, BodyColor)
			SLATE_ATTRIBUTE(FLinearColor, IndicatorColor)
			SLATE_ATTRIBUTE(FSlateColor, TitleColor)
			SLATE_ATTRIBUTE(FSlateColor, LabelTextColor)

			SLATE_ARGUMENT(float, NormalizedValue)

			// Owner-driven normalized value; when set it replaces NormalizedValue. Bound, it is read back every frame, so the
			// owner writes in OnValueChanged and undo or external edits show up.
			SLATE_ATTRIBUTE(float, Value)

			// Owner-supplied readout text shown instead of the formatted value (units hidden). It can show a value the dial cannot reach.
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

			// Fired when a mouse drag captures the dial.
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
		UE_API void SetSettings(const FAudioToolkitKnobWidgetSettings& InSettings);

		// Marks the dial's brushes as animated materials, so the dial repaints continuously (the background is marked through SetBackgroundAnimated). Set by the UMG wrapper, which is the only side that can tell a material from a texture.
		UE_API void SetAnimatedFill(bool bInAnimatedFill);

		// Injects the dial's procedural fill content, driven while FillMode is Procedural. Null disengages it.
		UE_API void SetProceduralFill(const TSharedPtr<IAudioToolkitProceduralFill>& InProceduralFill);

	protected:
		// SAudioToolkitValueControlWidget interface overrides
		UE_API virtual void SetElementNormalizedValue(float InNormalizedValue) override;

		// The painted dial, which a subclass can expand on
		TSharedPtr<SAudioToolkitKnobDialWidget> KnobDial;

	private:
		FAudioToolkitKnobWidgetSettingsSlate Settings;
	};
}

#undef UE_API
