// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UMGWidgets/AudioToolkitOscilloscopePanelWidgetUMG.h"

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Utils/AudioToolkitUMGMaterialHelpers.h"
#include "Widgets/SAudioToolkitOscilloscopePanelWidget.h"

using namespace UE::Audio::WidgetToolkit;

#define LOCTEXT_NAMESPACE "AudioToolkitOscilloscopePanelWidget"

#if WITH_EDITOR
const FText UAudioToolkitOscilloscopePanelWidget::GetPaletteCategory()
{
	return LOCTEXT("PaletteCategory", "AudioWidgetToolkit");
}
#endif

void UAudioToolkitOscilloscopePanelWidget::SetData(const TArray<float>& InSamples, int32 InNumChannels, int32 InSampleRate)
{
	if (!ensureMsgf(!DataProvider.IsValid(), TEXT("SetData called while a data provider is attached - rejected as the provider drives this widget's samples.")))
	{
		return;
	}

	if (!ensureMsgf(InNumChannels > 0 && InSampleRate > 0, TEXT("SetData called with num channels %d and sample rate %d - rejected as both should be greater than 0."), InNumChannels, InSampleRate))
	{
		return;
	}

	SampleBuffer = InSamples;
	NumChannels  = InNumChannels;
	SampleRate   = InSampleRate;

	PushData();
}

void UAudioToolkitOscilloscopePanelWidget::SetSettings(const FAudioToolkitOscilloscopePanelWidgetSettings& InSettings)
{
	Settings = InSettings;

	if (AudioToolkitOscilloscopePanelWidget.IsValid())
	{
		UpdateWidgetAppearance();
	}
}

void UAudioToolkitOscilloscopePanelWidget::UpdateWidgetAppearance()
{
	using namespace UE::Audio::WidgetToolkit::UMGMaterialHelpers;

	// A brush that is not painted (hidden, or a mode other than Brush) gets no dynamic instance, so it never forces per-frame repaints.
	if (Settings.BackgroundSettings.FillPainterSettings.bShowFill && Settings.BackgroundSettings.FillPainterSettings.FillMode == EAudioWidgetToolkitFillMode::Brush)
	{
		// A material brush repaints to animate and can be parameter-driven; a plain texture is static.
		// Core is Engine-free and cannot tell them apart, so wrap the material in a per-widget dynamic instance here.
		FAudioToolkitOscilloscopePanelWidgetSettings EffectiveSettings = Settings;
		BackgroundDynamicMaterialInstance = WrapBrushMaterial(EffectiveSettings.BackgroundSettings.FillPainterSettings.Brush, BackgroundDynamicMaterialInstance, this);
		SetHorizontalMaterialParameter({ BackgroundDynamicMaterialInstance }, EffectiveSettings.BackgroundSettings.FillOrientation);

		AudioToolkitOscilloscopePanelWidget->SetSettings(EffectiveSettings);
	}
	else
	{
		BackgroundDynamicMaterialInstance = nullptr;
		AudioToolkitOscilloscopePanelWidget->SetSettings(Settings);
	}

	AudioToolkitOscilloscopePanelWidget->SetAnimatedFill(BackgroundDynamicMaterialInstance != nullptr);
}

void UAudioToolkitOscilloscopePanelWidget::AttachToProvider(const TSharedRef<IAudioDataProviderHandle>& InProvider)
{
	if (!ensureMsgf(InProvider->GetDataTypeId() == TAudioDataTypeId<FAudioToolkitFixedSampledSequenceView>::Get() && InProvider->GetProviderKind() == EAudioDataProviderKind::Range, TEXT("Cannot attach provider '%s' to an oscilloscope widget expecting a range provider of '%s'."), *InProvider->GetDataTypeId().ToString(), *TAudioDataTypeId<FAudioToolkitFixedSampledSequenceView>::Get().ToString()))
	{
		return;
	}

	// Detach from any previous provider without stopping it; it may be shared with other widgets.
	DetachProvider();

	// The provider owns the displayed samples from here - discard any manual SetData cache.
	SampleBuffer.Empty();
	NumChannels = 0;
	SampleRate  = 0;
	PushData();

	// The data type id and provider kind match guarantee the dynamic type.
	DataProvider = StaticCastSharedRef<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>>(InProvider);

	RegisterProviderReceiver();

	DataProvider->Start();
}

void UAudioToolkitOscilloscopePanelWidget::DetachProvider()
{
	if (!DataProvider.IsValid())
	{
		return;
	}

	UnregisterProviderReceiver();
	DataProvider.Reset();

	// Revoke the provider's borrowed view now; the cache is empty while a provider is attached.
	PushData();
}

void UAudioToolkitOscilloscopePanelWidget::RegisterProviderReceiver()
{
	UnregisterProviderReceiver();

	if (!DataProvider.IsValid() || !AudioToolkitOscilloscopePanelWidget.IsValid())
	{
		return;
	}

	ProviderReceiver = TAudioDataRangeReceiverProxy<FAudioToolkitFixedSampledSequenceView>::Make(AudioToolkitOscilloscopePanelWidget.ToSharedRef());
	DataProvider->AddRangeReceiver(ProviderReceiver.ToSharedRef(), AudioToolkitOscilloscopePanelWidget->GetViewRequest());
}

void UAudioToolkitOscilloscopePanelWidget::UnregisterProviderReceiver()
{
	if (!ProviderReceiver.IsValid())
	{
		return;
	}

	if (DataProvider.IsValid())
	{
		DataProvider->RemoveReceiver(ProviderReceiver.ToSharedRef());
	}

	ProviderReceiver.Reset();
}

void UAudioToolkitOscilloscopePanelWidget::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (!AudioToolkitOscilloscopePanelWidget.IsValid())
	{
		return;
	}

	SetSettings(Settings);

	// When a data provider is driving the widget, leave the samples to it; only the manual SetData path uses the cached buffer.
	if (!DataProvider.IsValid())
	{
		PushData();
	}
}

void UAudioToolkitOscilloscopePanelWidget::ReleaseSlateResources(bool bInReleaseChildren)
{
	Super::ReleaseSlateResources(bInReleaseChildren);

	UnregisterProviderReceiver();

	if (AudioToolkitOscilloscopePanelWidget.IsValid())
	{
		// Revoke the borrowed view, whether it came from the provider or the manual SetData path.
		AudioToolkitOscilloscopePanelWidget->SetData(FAudioToolkitFixedSampledSequenceView());
	}

	AudioToolkitOscilloscopePanelWidget.Reset();
}

void UAudioToolkitOscilloscopePanelWidget::BeginDestroy()
{
	DetachProvider();

	// Super::BeginDestroy calls ReleaseSlateResources, which revokes any manual SetData view.
	Super::BeginDestroy();
}

TSharedRef<SWidget> UAudioToolkitOscilloscopePanelWidget::RebuildWidget()
{
	AudioToolkitOscilloscopePanelWidget = SNew(SAudioToolkitOscilloscopePanelWidget)
		.TimeWindowMs(Settings.TimeWindowMs)
		.MaxTimeWindowMs(Settings.MaxTimeWindowMs)
		.Channel(Settings.Channel)
		.TriggerMode(Settings.TriggerMode)
		.TriggerThreshold(Settings.TriggerThreshold);

	RegisterProviderReceiver();

	return AudioToolkitOscilloscopePanelWidget.ToSharedRef();
}

void UAudioToolkitOscilloscopePanelWidget::PushData()
{
	if (!AudioToolkitOscilloscopePanelWidget.IsValid())
	{
		return;
	}

	FAudioToolkitFixedSampledSequenceView View;
	View.SampleData    = SampleBuffer;
	View.NumDimensions = static_cast<uint32>(NumChannels);
	View.SampleRate    = static_cast<uint32>(SampleRate);

	AudioToolkitOscilloscopePanelWidget->SetData(View);
}

#undef LOCTEXT_NAMESPACE
