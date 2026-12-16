// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Framework/SlateDelegates.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioDataValueProvider.h"
#include "Layout/Margin.h"
#include "Math/Color.h"
#include "Misc/Attribute.h"
#include "Misc/Optional.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Settings/AudioToolkitValueControlSettings.h"
#include "Styling/SlateColor.h"
#include "Templates/Function.h"
#include "Types/SlateEnums.h"
#include "Utils/AudioToolkitValueMapper.h"
#include "Widgets/SAudioToolkitValueTextWidget.h"
#include "Widgets/SCompoundWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class STextBlock;

namespace UE::Audio::WidgetToolkit
{
	class SAudioToolkitFillWidget;

	template <typename T>
	class TAudioToolkitValueProvider;

	DECLARE_DELEGATE_OneParam(FOnAudioToolkitValueControlWidgetValueChanged, float);

	/**
	 * Shared back-end for draggable value controls (slider, knob): the value mapper, quantization, the
	 * editable value/units readout, wheel/text/drag event policy, and the value-provider fan-out. Two
	 * value spaces, matching the AudioWidgets slider: Value is the normalized 0..1 travel position
	 * (state, delegates, and the data-provider pipeline); OutputValue is the user-facing number in
	 * mapping units (dB, Hz, ...) shown by the readout.
	 *
	 * A derived widget owns the painted interactive element (slider bar, knob dial) and its visual
	 * settings, and constructs in three phases: ConstructValueControl (delegates, provider, label),
	 * its own SetSettings (behavior through SetBehaviorSettings, style into the element), then
	 * SetInitialValue.
	 */
	class SAudioToolkitValueControlWidget : public SCompoundWidget, public IAudioDataReceiver<float>
	{
	public:
		// Normalized 0..1 value accessors. The setter quantize-snaps through the mapper and never broadcasts delegates.
		UE_API void SetValue(float InNormalizedValue);
		UE_API float GetValue() const;

		// Mapped value accessors, in mapping units (dB, Hz, ...). The setter snaps to the step grid and never broadcasts delegates.
		UE_API void SetOutputValue(float InOutputValue);
		UE_API float GetOutputValue() const;

		// Custom-mode mapping function of travel f: [0,1] -> value, whose output defines the value range; the
		// standalone entry point for custom non-linearity (the UMG wrapper adapts its curve asset through this).
		// Direction-changing functions degrade to their monotonic envelope with a warning. Null resets to the identity mapping.
		UE_API void SetCustomMapping(TFunction<float(float)> InMappingFunction);

		// Step grid access, counted from travel start; see FAudioToolkitValueMapper for the contract.
		UE_API int32 GetStepIndex() const;
		UE_API void SetStepIndex(int32 InStepIndex);
		UE_API int32 GetNumSteps() const;

		// Provider fanning out the NormalizedValue whenever it actually changes; register receivers to be
		// driven by this control. Game-thread producer: receivers on other threads must register through
		// the cross-thread inbox path (see AudioDataProviderBase.h).
		UE_API TSharedRef<IAudioDataValueProvider<float>> GetValueProvider() const;

		// Marks the background's brush as an animated material, so it repaints continuously. Set by the UMG wrapper, which is the only side that can tell a material from a texture.
		UE_API void SetBackgroundAnimated(bool bInAnimated);

		// IAudioDataReceiver interface overrides
		virtual void SetData(const float& InValue) override { SetValue(InValue); }

		// SWidget interface overrides
		UE_API virtual void Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
		UE_API virtual FReply OnMouseButtonDown(const FGeometry& InMyGeometry, const FPointerEvent& InMouseEvent) override;
		UE_API virtual FReply OnMouseButtonUp(const FGeometry& InMyGeometry, const FPointerEvent& InMouseEvent) override;

	protected:
		struct FValueControlArgs
		{
			// Provider this widget publishes into. Supply one owned by a persistent object (the UMG
			// wrapper passes its own) so receiver registrations survive Slate rebuilds; when null, the
			// widget creates its own (standalone convenience).
			TSharedPtr<TAudioToolkitValueProvider<float>> ValueProvider;

			// Owner-driven normalized value. When set it supplies the initial value; when bound it is polled every
			// frame and applied as a programmatic value, so the owner writes in OnValueChanged and the widget reads it back.
			TAttribute<float> Value;

			// Fired with the normalized value while the user drags, wheels, or commits text.
			FOnAudioToolkitValueControlWidgetValueChanged OnValueChanged;

			// Fired with the normalized value at gesture end: a mouse release that changed the value, wheel notch, text commit.
			FOnAudioToolkitValueControlWidgetValueChanged OnValueCommitted;

			// Fired when a mouse drag captures the interactive element.
			FSimpleDelegate OnMouseCaptureBegin;

			// Fired when the captured drag releases.
			FSimpleDelegate OnMouseCaptureEnd;

			// Fired by a Ctrl+click in place of the ResetValue setting; the owner writes the value.
			FSimpleDelegate OnResetToDefault;

			// When bound, a right-click opens the returned widget as a context menu.
			FOnContextMenuOpening OnContextMenuOpening;

			// Owner-supplied readout text and its raw commit; see SAudioToolkitValueTextWidget's ValueText and OnValueTextCommitted.
			TAttribute<FText> ValueText;
			FOnAudioToolkitValueTextRawCommitted OnValueTextCommitted;

			// Bindable color of the whole-widget background; a bound color survives later SetBackground pushes.
			TAttribute<FLinearColor> BackgroundColor;

			// Bindable title and label text colors; a bound color survives later SetBehaviorSettings pushes.
			TAttribute<FSlateColor> TitleColor;
			TAttribute<FSlateColor> LabelTextColor;
		};

		// Construction phase 1: stores the delegates, adopts or creates the provider, and creates the
		// label next to the given interactive element. The derived Construct follows with its SetSettings
		// (phase 2) and SetInitialValue (phase 3).
		UE_API void ConstructValueControl(const FValueControlArgs& InArgs, const TSharedRef<SWidget>& InInteractiveWidget);

		// Pushes the shared behavior fields: configures the mapper, re-slots the layout, updates the
		// label, and re-derives the displayed value under the new mapping, range, and grid. The derived
		// SetSettings assigns LayoutOrientation first, then calls this, then pushes its style.
		UE_API void SetBehaviorSettings(const FAudioToolkitValueControlBehaviorSettingsSlate& InBehaviorSettings);

		// Pushes the whole-widget background: a fill layer behind the element and the label, with InPadding of room
		// between its edges and them. The derived SetSettings calls this with its Background fields.
		UE_API void SetBackground(const FAudioToolkitFillPainterSettings& InFill, float InCornerRadius, const FMargin& InPadding);

		// Construction phase 3: applies the initial value and issues the first publish unconditionally, so an
		// injected provider reflects this widget's value even when it matches the default. Value publishes are
		// held until this runs, so construction's intermediate re-derives never reach the provider's receivers.
		// A set Value argument (FValueControlArgs) takes precedence over InNormalizedValue.
		UE_API void SetInitialValue(float InNormalizedValue);

		// Pushes the snapped value into the interactive element for display (the base only sees an
		// SWidget). Display only; fires no events.
		virtual void SetElementNormalizedValue(float InNormalizedValue) = 0;

		// Called right after the mapper is reconfigured (behavior push or custom mapping), so markings that follow the
		// mapping (the slider's ruler) can take a copy.
		virtual void OnMappingChanged(const FAudioToolkitValueMapper& InMapper) {}

		// Interaction handlers the derived widget binds to its interactive element's delegates.
		UE_API void HandleDragStarted();
		UE_API void HandleDragged(float InRawNormalizedValue);
		UE_API void HandleDragFinished();

		// Returns false while the wheel is turned off, so the element passes the event on.
		UE_API bool HandleWheel(float InWheelDelta, float InStepMultiplier);

		// Ctrl+click: fires OnResetToDefault when bound, otherwise applies the ResetValue setting when set.
		UE_API void HandleResetRequested();

		// Axis the element-plus-label layout stacks against, assigned by the derived widget before
		// SetBehaviorSettings: the slider forwards its orientation setting, the knob stays vertical.
		TAttribute<TEnumAsByte<EOrientation>> LayoutOrientation = TEnumAsByte<EOrientation>(Orient_Vertical);

	private:
		enum class EValueSetSource : uint8
		{
			Interaction,
			Programmatic
		};

		// Single choke point for every value change: quantize-snaps through the mapper, updates the
		// element and the label, and fires OnValueChanged for interactions. Returns true when the
		// (quantized) value actually changed.
		bool ApplyNormalizedValue(float InRawNormalizedValue, EValueSetSource InSource);

		// Re-slots the background, the interactive element, the title, and the label for the current orientation, title and
		// label positions, and background padding; skips the rebuild when all match what ChildSlot was last built for.
		void RebuildLayout();

		// Refreshes the label's step grid and width for the mapper's effective range, then re-derives the
		// displayed value under the current mapping, range, and grid.
		void RefreshLabelGridAndValue();

		void HandleTextCommitted(float InTypedValue);

		// A right-button event the context menu hook claims: bound and enabled.
		bool IsContextMenuClick(const FPointerEvent& InMouseEvent) const;

		EVisibility GetLabelVisibility() const;

		FAudioToolkitValueControlBehaviorSettingsSlate BehaviorSettings;

		// Layout inputs the current ChildSlot arrangement was built for; unset until the first build.
		TOptional<EOrientation> BuiltLayoutOrientation;
		EAudioToolkitValueControlLabelPosition BuiltLabelPosition = EAudioToolkitValueControlLabelPosition::Head;
		EAudioToolkitValueControlLabelPosition BuiltTitlePosition = EAudioToolkitValueControlLabelPosition::Head;
		FMargin BuiltBackgroundPadding;

		// Whole-widget background layer, hit-test invisible, and the room it leaves around the element and the label.
		TSharedPtr<SAudioToolkitFillWidget> BackgroundFill;
		FMargin BackgroundPadding;

		FAudioToolkitValueMapper Mapper;

		// The derived widget's painted, interactive element (slider bar, knob dial). It reports raw
		// normalized input through the Handle* methods and receives the snapped value back for display.
		TSharedPtr<SWidget> InteractiveWidget;

		TSharedPtr<SAudioToolkitValueTextWidget> ValueLabel;

		// Caption beside the element, collapsed while the Title setting is empty.
		TSharedPtr<STextBlock> TitleText;

		// Fans the normalized value out to registered receivers (e.g. a meter driven by this control).
		TSharedPtr<TAudioToolkitValueProvider<float>> ValueProvider;

		// Owner-driven normalized value; polled in Tick while bound.
		TAttribute<float> ValueAttribute;

		float CurrentNormalizedValue = 0.0f;
		float CurrentOutputValue = 0.0f;

		// Set by SetInitialValue (construction phase 3); value publishes are held while it is false.
		bool bValueInitialized = false;

		// Set while the interactive element reports a captured drag; keeps the hover-only label visible while
		// the cursor wanders outside the widget's bounds (the capturing widget may be a descendant of the element).
		bool bDragInProgress = false;

		// The value when the current drag started; a drag that ends on it commits nothing.
		float DragStartNormalizedValue = 0.0f;

		FOnAudioToolkitValueControlWidgetValueChanged OnValueChanged;
		FOnAudioToolkitValueControlWidgetValueChanged OnValueCommitted;
		FSimpleDelegate OnMouseCaptureBegin;
		FSimpleDelegate OnMouseCaptureEnd;
		FSimpleDelegate OnResetToDefault;
		FOnContextMenuOpening OnContextMenuOpening;
	};
}

#undef UE_API
