// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/Widget.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/AudioDataRangeReceiverProxy.h"
#include "Interfaces/IAudioDataRangeProvider.h"
#include "Interfaces/IAudioToolkitUMGWidgetDataReceiver.h"
#include "Settings/AudioToolkitOscilloscopePanelWidgetSettings.h"
#include "Templates/SharedPointer.h"

#include "AudioToolkitOscilloscopePanelWidgetUMG.generated.h"

#define UE_API AUDIOWIDGETTOOLKIT_API

namespace UE::Audio::WidgetToolkit
{
	class SAudioToolkitOscilloscopePanelWidget;
}

class UMaterialInstanceDynamic;

UCLASS(MinimalAPI)
class UAudioToolkitOscilloscopePanelWidget : public UWidget, public IAudioToolkitUMGWidgetDataReceiver
{
	GENERATED_BODY()

public:
	// Settings
	UPROPERTY(EditAnywhere, BlueprintReadWrite, BlueprintSetter = "SetSettings", Category = "Settings", meta = (ShowOnlyInnerProperties))
	FAudioToolkitOscilloscopePanelWidgetSettings Settings;

	// Applies new settings and pushes them to the Slate widget immediately.
	UFUNCTION(BlueprintSetter, Category = "Audio Toolkit Oscilloscope Panel Widget")
	UE_API void SetSettings(const FAudioToolkitOscilloscopePanelWidgetSettings& InSettings);

	// Pushes an interleaved sample buffer to the oscilloscope.
	// With a trigger set, pass at least twice the time window of samples, so the trigger has room to find a crossing.
	UFUNCTION(BlueprintCallable, Category = "Audio Toolkit Oscilloscope Panel Widget")
	UE_API void SetData(const TArray<float>& InSamples, int32 InNumChannels, int32 InSampleRate);

	// IAudioToolkitUMGWidgetDataReceiver interface overrides
	UE_API virtual void AttachToProvider(const TSharedRef<UE::Audio::WidgetToolkit::IAudioDataProviderHandle>& InProvider) override;
	UE_API virtual void DetachProvider() override;

	// UWidget interface overrides
	UE_API virtual void SynchronizeProperties() override;

	// UVisual interface overrides
	UE_API virtual void ReleaseSlateResources(bool bInReleaseChildren) override;

	// UObject interface overrides
	UE_API virtual void BeginDestroy() override;

#if WITH_EDITOR
	UE_API virtual const FText GetPaletteCategory() override;
#endif

protected:
	// UWidget interface overrides
	UE_API virtual TSharedRef<SWidget> RebuildWidget() override;

	// Forwards the cached sample buffer to the Slate widget.
	UE_API void PushData();

	// Applies the current appearance to the slate widget, wrapping a material background brush in a per-widget dynamic instance.
	UE_API void UpdateWidgetAppearance();

	// Registers a fresh provider receiver forwarding to the current slate widget, replacing any previous one.
	UE_API void RegisterProviderReceiver();

	// Deregisters and releases the provider receiver, so the provider's deferred removal never reaches the slate widget.
	UE_API void UnregisterProviderReceiver();

	// Dynamic instance wrapping the assigned background material brush, so its scalar parameters can be driven per widget.
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Material")
	TObjectPtr<UMaterialInstanceDynamic> BackgroundDynamicMaterialInstance;

	TSharedPtr<UE::Audio::WidgetToolkit::SAudioToolkitOscilloscopePanelWidget> AudioToolkitOscilloscopePanelWidget;

	// Provider (e.g. an audio bus or submix tap) driving this widget, held as the typed interface.
	// Shared-owned to keep it alive; never stopped here.
	TSharedPtr<UE::Audio::WidgetToolkit::IAudioDataRangeProvider<UE::Audio::WidgetToolkit::FAudioToolkitFixedSampledSequenceView>> DataProvider;

	// Sole owner of the receiver registered with DataProvider, which holds it weakly.
	TSharedPtr<UE::Audio::WidgetToolkit::TAudioDataRangeReceiverProxy<UE::Audio::WidgetToolkit::FAudioToolkitFixedSampledSequenceView>> ProviderReceiver;

	// Cached copy of the most recently pushed samples, re-sent when the Slate widget is (re)built.
	TArray<float> SampleBuffer;
	int32 NumChannels = 0;
	int32 SampleRate = 0;
};

#undef UE_API
