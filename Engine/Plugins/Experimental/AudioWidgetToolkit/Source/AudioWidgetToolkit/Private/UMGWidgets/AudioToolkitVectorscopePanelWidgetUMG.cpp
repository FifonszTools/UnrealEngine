// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UMGWidgets/AudioToolkitVectorscopePanelWidgetUMG.h"

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Utils/AudioToolkitUMGMaterialHelpers.h"
#include "Widgets/SAudioToolkitVectorscopePanelWidget.h"

using namespace UE::Audio::WidgetToolkit;

#define LOCTEXT_NAMESPACE "AudioToolkitVectorscopePanelWidget"

#if WITH_EDITOR
const FText UAudioToolkitVectorscopePanelWidget::GetPaletteCategory()
{
	return LOCTEXT("PaletteCategory", "AudioWidgetToolkit");
}
#endif

void UAudioToolkitVectorscopePanelWidget::SetData(const TArray<float>& InSamples, int32 InNumChannels, int32 InSampleRate)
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

void UAudioToolkitVectorscopePanelWidget::SetSettings(const FAudioToolkitVectorscopePanelWidgetSettings& InSettings)
{
	Settings = InSettings;

	if (AudioToolkitVectorscopePanelWidget.IsValid())
	{
		UpdateWidgetAppearance();
	}
}

void UAudioToolkitVectorscopePanelWidget::UpdateWidgetAppearance()
{
	using namespace UE::Audio::WidgetToolkit::UMGMaterialHelpers;

	// A brush that is not painted (hidden, or a mode other than Brush) gets no dynamic instance, so it never forces per-frame repaints.
	if (Settings.BackgroundSettings.FillPainterSettings.bShowFill && Settings.BackgroundSettings.FillPainterSettings.FillMode == EAudioWidgetToolkitFillMode::Brush)
	{
		// A material brush repaints to animate and can be parameter-driven; a plain texture is static.
		// Core is Engine-free and cannot tell them apart, so wrap the material in a per-widget dynamic instance here.
		FAudioToolkitVectorscopePanelWidgetSettings EffectiveSettings = Settings;
		BackgroundDynamicMaterialInstance = WrapBrushMaterial(EffectiveSettings.BackgroundSettings.FillPainterSettings.Brush, BackgroundDynamicMaterialInstance, this);
		SetHorizontalMaterialParameter({ BackgroundDynamicMaterialInstance }, Orient_Vertical);

		AudioToolkitVectorscopePanelWidget->SetSettings(EffectiveSettings);
	}
	else
	{
		BackgroundDynamicMaterialInstance = nullptr;
		AudioToolkitVectorscopePanelWidget->SetSettings(Settings);
	}

	// The options menu's reset buttons go back to the designer's settings.
	AudioToolkitVectorscopePanelWidget->SetResetSettings(Settings);

	AudioToolkitVectorscopePanelWidget->SetAnimatedFill(BackgroundDynamicMaterialInstance != nullptr);
}

void UAudioToolkitVectorscopePanelWidget::AttachToProvider(const TSharedRef<IAudioDataProviderHandle>& InProvider)
{
	if (!ensureMsgf(InProvider->GetDataTypeId() == TAudioDataTypeId<FAudioToolkitFixedSampledSequenceView>::Get() && InProvider->GetProviderKind() == EAudioDataProviderKind::Range, TEXT("Cannot attach provider '%s' to a vector scope widget expecting a range provider of '%s'."), *InProvider->GetDataTypeId().ToString(), *TAudioDataTypeId<FAudioToolkitFixedSampledSequenceView>::Get().ToString()))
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

void UAudioToolkitVectorscopePanelWidget::DetachProvider()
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

void UAudioToolkitVectorscopePanelWidget::RegisterProviderReceiver()
{
	UnregisterProviderReceiver();

	if (!DataProvider.IsValid() || !AudioToolkitVectorscopePanelWidget.IsValid())
	{
		return;
	}

	ProviderReceiver = TAudioDataRangeReceiverProxy<FAudioToolkitFixedSampledSequenceView>::Make(AudioToolkitVectorscopePanelWidget.ToSharedRef());
	DataProvider->AddRangeReceiver(ProviderReceiver.ToSharedRef(), AudioToolkitVectorscopePanelWidget->GetViewRequest());
}

void UAudioToolkitVectorscopePanelWidget::UnregisterProviderReceiver()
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

void UAudioToolkitVectorscopePanelWidget::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (AudioToolkitVectorscopePanelWidget.IsValid())
	{
		SetSettings(Settings);

		// When a data provider is driving the widget, leave the samples to it; only the manual SetData path uses the cached buffer.
		if (!DataProvider.IsValid())
		{
			PushData();
		}

		// No view revoke needed here: DetachProvider and ReleaseSlateResources revoke the provider's borrowed view.
	}
}

void UAudioToolkitVectorscopePanelWidget::ReleaseSlateResources(bool bInReleaseChildren)
{
	Super::ReleaseSlateResources(bInReleaseChildren);

	UnregisterProviderReceiver();

	if (AudioToolkitVectorscopePanelWidget.IsValid())
	{
		// Revoke the borrowed view in AudioToolkitVectorscopePanelWidget - in case the view has been provided by the manual SetData path
		AudioToolkitVectorscopePanelWidget->SetData(FAudioToolkitFixedSampledSequenceView());
	}

	AudioToolkitVectorscopePanelWidget.Reset();
}

void UAudioToolkitVectorscopePanelWidget::BeginDestroy()
{
	DetachProvider();

	// Super::BeginDestroy calls ReleaseSlateResources, which revokes any manual SetData view.
	Super::BeginDestroy();
}

TSharedRef<SWidget> UAudioToolkitVectorscopePanelWidget::RebuildWidget()
{
	AudioToolkitVectorscopePanelWidget = SNew(SAudioToolkitVectorscopePanelWidget)
		.PersistenceMs(Settings.PersistenceMs)
		.MaxPersistenceMs(Settings.MaxPersistenceMs);

	RegisterProviderReceiver();

	return AudioToolkitVectorscopePanelWidget.ToSharedRef();
}

void UAudioToolkitVectorscopePanelWidget::PushData()
{
	if (AudioToolkitVectorscopePanelWidget.IsValid())
	{
		FAudioToolkitFixedSampledSequenceView View;
		View.SampleData    = SampleBuffer;
		View.NumDimensions = static_cast<uint32>(NumChannels);
		View.SampleRate    = static_cast<uint32>(SampleRate);

		AudioToolkitVectorscopePanelWidget->SetData(View);
	}
}

#undef LOCTEXT_NAMESPACE
