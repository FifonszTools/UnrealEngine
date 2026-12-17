// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AjaDeviceProvider.h"
#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "MediaIOCoreDefinitions.h"
#include "Subsystems/EngineSubsystem.h"
#include "Templates/SharedPointer.h"

#include "AjaMediaSubsystem.generated.h"

/** What the AJA driver reports about a device, beyond what the device lists say. */
USTRUCT(meta = (PythonType))
struct FAjaMediaDeviceInfo
{
	GENERATED_BODY()

	/** Whether Unreal Engine can use the device. The other values are zero when it cannot. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsSupported = false;

	/** Number of SDI inputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumSdiInputs = 0;

	/** Number of SDI outputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumSdiOutputs = 0;

	/** Number of HDMI inputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumHdmiInputs = 0;

	/** Number of HDMI outputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumHdmiOutputs = 0;

	/** Number of LTC inputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumLtcInputs = 0;

	/** Number of LTC outputs. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 NumLtcOutputs = 0;

	/** Whether LTC can be read on the reference input. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bCanReadLtcOnReferenceInput = false;
};

/** Result of UAjaMediaSubsystem::DetectInputConfiguration. */
UCLASS(MinimalAPI)
class UAjaMediaDetectedConfigurationResult : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	/** Completes the result with what was detected. Game thread only. */
	AJAMEDIA_API bool SetValue(const FMediaIOConfiguration& InValue, EMediaIOTimecodeFormat InTimecodeFormat);

	/** The input configuration of the signal, as the device provider lists it: the connection that was asked for, with the video mode found on it. */
	UPROPERTY(meta = (PythonReadOnly))
	FMediaIOConfiguration Value;

	/** The timecode found in the signal. */
	UPROPERTY(meta = (PythonReadOnly))
	EMediaIOTimecodeFormat TimecodeFormat = EMediaIOTimecodeFormat::None;
};

/** Script access to what the AJA driver knows about its devices and the Media IO device lists do not give. */
UCLASS(MinimalAPI)
class UAjaMediaSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	//~ Begin USubsystem interface
	AJAMEDIA_API virtual void Deinitialize() override;
	//~ End USubsystem interface

	/**
	 * Version of the AJA driver installed on this machine.
	 *
	 * @return The version, or an empty string when the driver cannot be asked: no AJA device is present, or AJA cards cannot
	 *   be used in this process.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "AJA")
	AJAMEDIA_API FString GetDriverVersion() const;

	/**
	 * What the driver reports about a device: its numbers of inputs and outputs, and whether it can be used.
	 * A script error is raised when AJA cards cannot be used in this process, or when no device has this identifier.
	 *
	 * @param InDevice A device of the AJA device provider. Only its identifier is read.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "AJA")
	AJAMEDIA_API FAjaMediaDeviceInfo GetDeviceInfo(const FMediaIODevice& InDevice) const;

	/**
	 * The timecode references an AJA timecode provider can read, as its picker lists them: each LTC input of each device, at
	 * each frame rate. Empty when AJA cards cannot be used in this process.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "AJA")
	AJAMEDIA_API TArray<FAjaMediaTimecodeReference> ListTimecodeReferences() const;

	/**
	 * Detects the video mode of the signal on one SDI input, without a media player. Only that input is looked at. On a device
	 * whose SDI connectors are bidirectional, the connector is set to receive, which ends an output running on it.
	 * A script error is raised when AJA cards cannot be used in this process, or when the connection is not a single-link SDI
	 * input of an AJA device.
	 *
	 * @param InConnection The device and the SDI port to look at.
	 * @return Completes with the configuration found. Fails when there is no signal, or when the signal is not in a
	 *   configuration the device lists for this input. Null when a script error is raised.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "AJA")
	AJAMEDIA_API UAjaMediaDetectedConfigurationResult* DetectInputConfiguration(const FMediaIOConnection& InConnection);

private:
	class FPendingDetection;

	/** The detections in progress. */
	TArray<TSharedPtr<FPendingDetection>> PendingDetections;
};
