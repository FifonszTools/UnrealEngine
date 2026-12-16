// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/Widget.h"
#include "Settings/AudioToolkitValueControlSettings.h"

#include "AudioToolkitValueControlWidgetUMG.generated.h"

#define UE_API AUDIOWIDGETTOOLKIT_API

namespace UE::Audio::WidgetToolkit
{
	class SAudioToolkitValueControlWidget;

	template <typename T>
	class TAudioToolkitValueProvider;
}

class UAudioToolkitDataProviderHandle;
class UCurveFloat;
class UMaterialInstanceDynamic;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnAudioToolkitValueControlValueChangedEvent, float, NormalizedValue);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnAudioToolkitValueControlMouseCaptureBeginEvent);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnAudioToolkitValueControlMouseCaptureEndEvent);

/**
 * Shared UMG back-end for the value control widgets (slider, knob): the normalized Value property, the
 * interaction events, the value/step Blueprint API, the persistent value provider, and the mapping-curve
 * resolution. A derived widget owns its settings struct (with the embedded Behavior block), builds its
 * slate widget in RebuildWidget (assigning ValueControlWidget), and pushes its style in an
 * UpdateWidgetAppearance override.
 */
UCLASS(Abstract, MinimalAPI)
class UAudioToolkitValueControlWidget : public UWidget
{
	GENERATED_BODY()

public:
	// Normalized 0..1 travel position, matching the AudioWidgets slider. The mapped value in units is
	// available through GetOutputValue.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, BlueprintSetter = "SetValue", Category = "Value", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Value = 0.0f;

	// Fired with the normalized value while the user drags, wheels, or edits the readout.
	UPROPERTY(BlueprintAssignable, Category = "Audio Toolkit Value Control")
	FOnAudioToolkitValueControlValueChangedEvent OnValueChanged;

	// Fired with the normalized value at gesture end: a mouse release that changed the value, wheel notch, text commit.
	UPROPERTY(BlueprintAssignable, Category = "Audio Toolkit Value Control")
	FOnAudioToolkitValueControlValueChangedEvent OnValueCommitted;

	// Fired when a mouse drag captures the interactive element.
	UPROPERTY(BlueprintAssignable, Category = "Audio Toolkit Value Control")
	FOnAudioToolkitValueControlMouseCaptureBeginEvent OnMouseCaptureBegin;

	// Fired when the captured drag releases.
	UPROPERTY(BlueprintAssignable, Category = "Audio Toolkit Value Control")
	FOnAudioToolkitValueControlMouseCaptureEndEvent OnMouseCaptureEnd;

	// Sets the normalized 0..1 value (snapped to the step grid when discrete). Does not broadcast events.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API void SetValue(float InValue);

	// Returns the value in mapping units (dB, Hz, ...).
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API float GetOutputValue() const;

	// Sets the value in mapping units (snapped to the step grid when discrete). Does not broadcast events.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API void SetOutputValue(float InOutputValue);

	// Grid index of the current value, counted from travel start; INDEX_NONE when continuous.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API int32 GetStepIndex() const;

	// Jumps to a grid index, clamped to the grid. Does not broadcast events.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API void SetStepIndex(int32 InStepIndex);

	// Number of grid points; 0 when continuous.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API int32 GetNumSteps() const;

	// Handle to the provider fanning out this control's normalized value; connect receiver widgets with
	// AddWidgetToDataProvider. The same handle is returned on every call.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Value Control")
	UE_API UAudioToolkitDataProviderHandle* GetDataProviderHandle();

	// UWidget interface overrides
	UE_API virtual void SynchronizeProperties() override;

	// UVisual interface overrides
	UE_API virtual void ReleaseSlateResources(bool bInReleaseChildren) override;

#if WITH_EDITOR
	UE_API virtual const FText GetPaletteCategory() override;
#endif

protected:
	// The derived widget's embedded Behavior block, read for fallback queries before the slate widget
	// exists and for the mapping-curve resolution.
	virtual const FAudioToolkitValueControlBehaviorSettings& GetBehaviorSettings() const
		PURE_VIRTUAL(UAudioToolkitValueControlWidget::GetBehaviorSettings, static const FAudioToolkitValueControlBehaviorSettings DefaultBehaviorSettings; return DefaultBehaviorSettings;);

	// Applies settings to the slate widget on every property sync. The base resolves the Behavior block's
	// CustomMappingCurve and adapts it into the slate-side mapping function; a derived override pushes its
	// settings struct and brush materials first, then calls Super.
	UE_API virtual void UpdateWidgetAppearance();

	// Forwards the slate widget's events to the dynamic delegates.
	UE_API void HandleValueChanged(float InNormalizedValue);
	UE_API void HandleValueCommitted(float InNormalizedValue);
	UE_API void HandleMouseCaptureBegin();
	UE_API void HandleMouseCaptureEnd();

	// The persistent value provider, created on first use and injected into every rebuilt slate widget.
	UE_API TSharedRef<UE::Audio::WidgetToolkit::TAudioToolkitValueProvider<float>> GetOrCreateValueProvider();

	// Dynamic instance wrapping an assigned fill material brush, so parameter changes stay isolated per widget.
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Material")
	TObjectPtr<UMaterialInstanceDynamic> FillDynamicMaterialInstance;

	// Pins the curve resolved from the Behavior block's CustomMappingCurve so GC cannot collect it while in use.
	UPROPERTY(Transient)
	TObjectPtr<const UCurveFloat> LoadedMappingCurve;

	// Path last handed to TryLoad, so a broken path is not re-load-attempted on every sync.
	FSoftObjectPath AttemptedMappingCurvePath;

	// Kept alive here so repeated Blueprint calls share one handle to the persistent provider.
	UPROPERTY(Transient)
	TObjectPtr<UAudioToolkitDataProviderHandle> DataProviderHandle;

	// Owned here rather than by the slate widget, so receiver registrations survive Slate rebuilds
	// (the same pattern as the meter's envelope provider). Injected into every rebuilt slate widget.
	TSharedPtr<UE::Audio::WidgetToolkit::TAudioToolkitValueProvider<float>> ValueProvider;

	// The derived widget's slate control, assigned by its RebuildWidget alongside the derived typed pointer.
	TSharedPtr<UE::Audio::WidgetToolkit::SAudioToolkitValueControlWidget> ValueControlWidget;
};

#undef UE_API
