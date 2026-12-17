// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MediaIOCoreSubsystem.h"
#include "AudioDeviceManager.h"
#include "IMediaIOCoreDeviceProvider.h"
#include "IMediaIOCoreModule.h"
#include "Kismet/KismetSystemLibrary.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MediaIOCoreSubsystem)

namespace UE::MediaIOCore::Private
{
	static const IMediaIOCoreDeviceProvider* GetDeviceProviderOrRaise(FName ProviderName)
	{
		const IMediaIOCoreDeviceProvider* Provider = IMediaIOCoreModule::Get().GetDeviceProvider(ProviderName);
		if (!Provider)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No Media IO device provider is named '%s'."), *ProviderName.ToString()));
		}
		return Provider;
	}

	static const FMediaIOConfiguration& GetMediaConfiguration(const FMediaIOConfiguration& Configuration)
	{
		return Configuration;
	}

	static const FMediaIOConfiguration& GetMediaConfiguration(const FMediaIOOutputConfiguration& Configuration)
	{
		return Configuration.MediaConfiguration;
	}

	static const FMediaIOConfiguration& GetMediaConfiguration(const FMediaIOVideoTimecodeConfiguration& Configuration)
	{
		return Configuration.MediaConfiguration;
	}

	template <typename ConfigurationType>
	static TArray<ConfigurationType> FilterConfigurations(TArray<ConfigurationType> Configurations, const FMediaIOConfigurationFilter& Filter)
	{
		Configurations.RemoveAll([&Filter](const ConfigurationType& Configuration)
		{
			return !Filter.Matches(GetMediaConfiguration(Configuration));
		});
		return Configurations;
	}
}

void UMediaIOCoreSubsystem::Initialize(FSubsystemCollectionBase& InCollection)
{
	DeviceDestroyedHandle = FAudioDeviceManagerDelegates::OnAudioDeviceDestroyed.AddUObject(this, &UMediaIOCoreSubsystem::OnAudioDeviceDestroyed);
}

void UMediaIOCoreSubsystem::Deinitialize()
{
	FAudioDeviceManagerDelegates::OnAudioDeviceDestroyed.Remove(DeviceDestroyedHandle);
}

TSharedPtr<FMediaIOAudioOutput> UMediaIOCoreSubsystem::CreateAudioOutput(const FCreateAudioOutputArgs& InArgs)
{
	TSharedPtr<FMediaIOAudioCapture> MediaIOAudioCapture;
	using FOnAudioCaptured = FMediaIOAudioCapture::FOnAudioCaptured;

	if (InArgs.AudioDeviceHandle.IsValid())
	{
		if (const TSharedPtr<FMediaIOAudioCapture, ESPMode::ThreadSafe>* FoundMediaIOAudioCapture = MediaIOAudioCaptures.Find(InArgs.AudioDeviceHandle.GetDeviceID()))
		{
			MediaIOAudioCapture = *FoundMediaIOAudioCapture;
		}
		else
		{
			const FOnAudioCaptured OnAudioCapturedDelegate = FOnAudioCaptured::CreateUObject(this, &UMediaIOCoreSubsystem::OnBufferReceivedByCapture, InArgs.AudioDeviceHandle.GetDeviceID());
			MediaIOAudioCapture = MediaIOAudioCaptures.Add(InArgs.AudioDeviceHandle.GetDeviceID(), MakeShared<FMediaIOAudioCapture>());
			MediaIOAudioCapture->Initialize(InArgs.AudioDeviceHandle, OnAudioCapturedDelegate);
		}
	}
	else
	{
		// Fallback using the main audio device.
		if (!MainMediaIOAudioCapture)
		{
			const FOnAudioCaptured OnAudioCapturedDelegate = FOnAudioCaptured::CreateUObject(this, &UMediaIOCoreSubsystem::OnBufferReceivedByCapture, InArgs.AudioDeviceHandle.GetDeviceID());
			MainMediaIOAudioCapture = MakeShared<FMainMediaIOAudioCapture>();
			MainMediaIOAudioCapture->Initialize(OnAudioCapturedDelegate);
		}
		MediaIOAudioCapture = MainMediaIOAudioCapture;
	}	

	return MediaIOAudioCapture->CreateAudioOutput(InArgs.NumOutputChannels, InArgs.TargetFrameRate, InArgs.MaxSampleLatency, InArgs.OutputSampleRate);
}

TArray<FName> UMediaIOCoreSubsystem::ListDeviceProviders() const
{
	TArray<FName> ProviderNames;
	for (IMediaIOCoreDeviceProvider* Provider : IMediaIOCoreModule::Get().GetDeviceProviders())
	{
		ProviderNames.Add(Provider->GetFName());
	}
	return ProviderNames;
}

FMediaIOProviderStatus UMediaIOCoreSubsystem::GetProviderStatus(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetProviderStatus() : FMediaIOProviderStatus();
}

TArray<FMediaIODevice> UMediaIOCoreSubsystem::ListDevices(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetDevices() : TArray<FMediaIODevice>();
}

TArray<FMediaIOMode> UMediaIOCoreSubsystem::ListDeviceModes(FName ProviderName, const FMediaIODevice& Device, bool bOutput) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetModes(Device, bOutput) : TArray<FMediaIOMode>();
}

TArray<FMediaIOConnection> UMediaIOCoreSubsystem::ListConnections(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetConnections() : TArray<FMediaIOConnection>();
}

TArray<FMediaIOConfiguration> UMediaIOCoreSubsystem::ListInputConfigurations(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetConfigurations(true, false) : TArray<FMediaIOConfiguration>();
}

TArray<FMediaIOConfiguration> UMediaIOCoreSubsystem::FindInputConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const
{
	return UE::MediaIOCore::Private::FilterConfigurations(ListInputConfigurations(ProviderName), Filter);
}

TArray<FMediaIOOutputConfiguration> UMediaIOCoreSubsystem::ListOutputConfigurations(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetOutputConfigurations() : TArray<FMediaIOOutputConfiguration>();
}

TArray<FMediaIOOutputConfiguration> UMediaIOCoreSubsystem::FindOutputConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const
{
	return UE::MediaIOCore::Private::FilterConfigurations(ListOutputConfigurations(ProviderName), Filter);
}

TArray<FMediaIOVideoTimecodeConfiguration> UMediaIOCoreSubsystem::ListTimecodeConfigurations(FName ProviderName) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->GetTimecodeConfigurations() : TArray<FMediaIOVideoTimecodeConfiguration>();
}

TArray<FMediaIOVideoTimecodeConfiguration> UMediaIOCoreSubsystem::FindTimecodeConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const
{
	return UE::MediaIOCore::Private::FilterConfigurations(ListTimecodeConfigurations(ProviderName), Filter);
}

FText UMediaIOCoreSubsystem::GetConfigurationText(FName ProviderName, const FMediaIOConfiguration& Configuration) const
{
	const IMediaIOCoreDeviceProvider* Provider = UE::MediaIOCore::Private::GetDeviceProviderOrRaise(ProviderName);
	return Provider ? Provider->ToText(Configuration) : FText::GetEmpty();
}

int32 UMediaIOCoreSubsystem::GetNumAudioInputChannels() const
{
	if (MainMediaIOAudioCapture)
	{
		return MainMediaIOAudioCapture->GetNumInputChannels();
	}
	return 0;
}

void UMediaIOCoreSubsystem::OnAudioDeviceDestroyed(Audio::FDeviceId InAudioDeviceId)
{
	if (MediaIOAudioCaptures.Contains(InAudioDeviceId))
	{
		MediaIOAudioCaptures.Remove(InAudioDeviceId);
	}
}

void UMediaIOCoreSubsystem::OnBufferReceivedByCapture(float* Data, int32 NumSamples, Audio::FDeviceId AudioDeviceID) const
{
	BufferReceivedDelegate.Broadcast(AudioDeviceID, Data, NumSamples);
}
