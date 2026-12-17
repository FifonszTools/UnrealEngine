// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Math/IntPoint.h"
#include "MediaIOCoreDefinitions.h"
#include "Misc/FrameRate.h"
#include "Misc/Optional.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "MediaIOScriptTypes.generated.h"

#define UE_API MEDIAIOCORE_API

/** Whether a device provider can be used, and the library or driver behind it. */
USTRUCT(meta = (PythonType))
struct FMediaIOProviderStatus
{
	GENERATED_BODY()

	/** Whether the provider can list and open devices. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsReady = true;

	/** Why the provider is not ready. Empty when it is. */
	UPROPERTY(meta = (PythonReadOnly))
	FText Reason;

	/** File of the library or driver the provider uses. Empty when the provider does not know it. */
	UPROPERTY(meta = (PythonReadOnly))
	FString LibraryPath;

	/** Version of that library or driver. Empty when the provider does not know it. */
	UPROPERTY(meta = (PythonReadOnly))
	FString LibraryVersion;
};

/** Criteria to pick configurations out of the ones a device provider lists. A criterion that is not set matches any value. */
USTRUCT(meta = (PythonType))
struct FMediaIOConfigurationFilter
{
	GENERATED_BODY()

	/** Name of the device, as its provider lists it. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<FName> DeviceName;

	/** Identifier of the device. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<int32> DeviceIdentifier;

	/** Type of cable link. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<EMediaIOTransportType> TransportType;

	/** How a quad link carries the picture. Only quad link configurations are compared with it. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<EMediaIOQuadLinkTransportType> QuadTransportType;

	/** Port of the video channel on the device. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<int32> PortIdentifier;

	/** Image resolution of the video mode. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<FIntPoint> Resolution;

	/** Scanning type of the video mode. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<EMediaIOStandardType> Standard;

	/** Frame rate of the video mode as FMediaIOMode::FrameRate holds it, which for an interlaced mode is the field rate. Rates of equal value match, ex: 30000/1000 and 30/1. */
	UPROPERTY(meta = (PythonReadWrite))
	TOptional<FFrameRate> FrameRate;

	/** Whether a configuration meets every criterion that is set. */
	UE_API bool Matches(const FMediaIOConfiguration& InConfiguration) const;
};

#undef UE_API
