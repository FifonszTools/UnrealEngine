// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AudioDeviceHandle.h"
#include "MediaIOCoreAudioOutput.h"
#include "MediaIOCoreDefinitions.h"
#include "MediaIOScriptTypes.h"
#include "Subsystems/EngineSubsystem.h"

#include "MediaIOCoreSubsystem.generated.h"

#define UE_API MEDIAIOCORE_API

UCLASS(MinimalAPI)
class UMediaIOCoreSubsystem : public UEngineSubsystem
{
public:
	DECLARE_TS_MULTICAST_DELEGATE_ThreeParams(FOnBufferReceived, Audio::FDeviceId /* DeviceId */, float* /* Data */, int32 /* NumSamples */)
	
	struct FCreateAudioOutputArgs
	{
		uint32 NumOutputChannels = 0;
		FFrameRate TargetFrameRate; 
		uint32 MaxSampleLatency = 0;
		uint32 OutputSampleRate = 0;
		FAudioDeviceHandle AudioDeviceHandle;
	};

public:
	GENERATED_BODY()

	//~ Begin UEngineSubsystem Interface
	UE_API virtual void Initialize(FSubsystemCollectionBase& InCollection) override;
	UE_API virtual void Deinitialize() override;
	//~ End UEngineSubsystem Interface

	/**
	 * Create an audio output that allows getting audio that was accumulated during the last frame. 
	 */
	UE_API TSharedPtr<FMediaIOAudioOutput> CreateAudioOutput(const FCreateAudioOutputArgs& InArgs);

	/**
	 * Get the number of audio channels used by the main audio device.
	 **/
	UE_API int32 GetNumAudioInputChannels() const;

	/** Names of the registered device providers, one per kind of capture device or network source. */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Devices")
	UE_API TArray<FName> ListDeviceProviders() const;

	/**
	 * Whether a provider can be used now, and the library or driver it uses. A provider that does not report its state is given as ready.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Devices")
	UE_API FMediaIOProviderStatus GetProviderStatus(FName ProviderName) const;

	/**
	 * Devices a provider finds on this machine.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Devices")
	UE_API TArray<FMediaIODevice> ListDevices(FName ProviderName) const;

	/**
	 * Video modes a device supports.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 * @param Device A device from ListDevices.
	 * @param bOutput Whether to list the modes for output, or for input.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Devices")
	UE_API TArray<FMediaIOMode> ListDeviceModes(FName ProviderName, const FMediaIODevice& Device, bool bOutput = false) const;

	/**
	 * Connections of a provider's devices: device, link type and port.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Devices")
	UE_API TArray<FMediaIOConnection> ListConnections(FName ProviderName) const;

	/**
	 * Every combination of device, connection and video mode a provider offers for input, as the configuration picker of a
	 * media source lists them. Assign one to the configuration property of a media source or a custom time step.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOConfiguration> ListInputConfigurations(FName ProviderName) const;

	/**
	 * The input configurations of a provider that meet a filter. The result is empty when none does.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 * @param Filter Criteria on the device, connection and video mode. A criterion that is not set matches any value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOConfiguration> FindInputConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const;

	/**
	 * Every output configuration a provider offers, as the configuration picker of a media output lists them: device, connection
	 * and video mode, each with its choices of fill or fill and key, and of reference. Assign one to the output configuration
	 * property of a media output.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOOutputConfiguration> ListOutputConfigurations(FName ProviderName) const;

	/**
	 * The output configurations of a provider that meet a filter. The result is empty when none does. It holds one entry for
	 * each choice of key and reference the device has for the same connection and video mode.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 * @param Filter Criteria on the device, connection and video mode. A criterion that is not set matches any value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOOutputConfiguration> FindOutputConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const;

	/**
	 * Every configuration a provider offers to read timecode from a video input, as the picker of a timecode provider lists them.
	 * Assign one to the timecode configuration property of a timecode provider.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOVideoTimecodeConfiguration> ListTimecodeConfigurations(FName ProviderName) const;

	/**
	 * The timecode configurations of a provider that meet a filter. The result is empty when none does.
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 * @param Filter Criteria on the device, connection and video mode. A criterion that is not set matches any value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API TArray<FMediaIOVideoTimecodeConfiguration> FindTimecodeConfigurations(FName ProviderName, const FMediaIOConfigurationFilter& Filter) const;

	/**
	 * The text the editor's pickers show for a configuration, ex: "In - Card [device1/single2/1080p30]".
	 *
	 * @param ProviderName A name from ListDeviceProviders. A script error is raised for any other name.
	 * @param Configuration A configuration of that provider.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Media IO|Configurations")
	UE_API FText GetConfigurationText(FName ProviderName, const FMediaIOConfiguration& Configuration) const;

	/**
	 * @Note: Called from the audio thread.
	 */
	FOnBufferReceived& OnBufferReceived_AudioThread()
	{
		return BufferReceivedDelegate;
	}

private:
	UE_API void OnAudioDeviceDestroyed(Audio::FDeviceId InAudioDeviceId);
	UE_API void OnBufferReceivedByCapture(float* Data, int32 NumSamples, Audio::FDeviceId AudioDeviceID) const;

private:
	TSharedPtr<FMainMediaIOAudioCapture> MainMediaIOAudioCapture;
	
	TMap<Audio::FDeviceId, TSharedPtr<FMediaIOAudioCapture, ESPMode::ThreadSafe>> MediaIOAudioCaptures;

	FDelegateHandle DeviceDestroyedHandle;

	/** Delegate called from the audio thread when a buffer is received. Must be thread safe. */
	FOnBufferReceived BufferReceivedDelegate;
};

#undef UE_API
