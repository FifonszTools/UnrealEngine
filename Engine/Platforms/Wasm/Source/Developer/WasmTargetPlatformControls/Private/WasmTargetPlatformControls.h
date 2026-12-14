// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Misc/ConfigCacheIni.h"
#include "Common/TargetPlatformControlsBase.h"
#include "Interfaces/ITargetPlatform.h"
#include "Common/TargetPlatformBase.h"
#include "WasmPlatformProperties.h"
#include "WasmTargetDevice.h"

#if WITH_ENGINE
#include "StaticMeshResources.h"
#endif // WITH_ENGINE

class UTextureLODSettings;

/**
 * Implements the Wasm target platform.
 */
class FWasmTargetPlatformControls : public TNonDesktopTargetPlatformControlsBase<FWasmPlatformProperties>

{
public:

	/**
	 * Default constructor.
	 */
	FWasmTargetPlatformControls(bool bInIsClient, ITargetPlatformSettings* TargetPlatformSettings);

	void RefreshWasmSetup();

	//~ Begin ITargetPlatform Interface

	virtual void EnableDeviceCheck(bool OnOff) override {}

	virtual void GetAllDevices( TArray<ITargetDevicePtr>& OutDevices ) const override;

	virtual bool GenerateStreamingInstallManifest(const TMultiMap<FString, int32>& PakchunkMap, const TSet<int32>& PakchunkIndicesInUse) const override
	{
		return true;
	}

	virtual ITargetDevicePtr GetDefaultDevice( ) const override;

	virtual ITargetDevicePtr GetDevice( const FTargetDeviceId& DeviceId ) override;

	virtual bool IsSdkInstalled(bool bProjectHasCode, FString& OutDocumentationPath) const override;

#if WITH_ENGINE

	virtual void GetTextureFormats( const UTexture* InTexture, TArray< TArray<FName> >& OutFormats) const override;

#endif // WITH_ENGINE

	//~ End ITargetPlatform Interface

private:

	// Holds the local device.
	TMap<FString, FWasmTargetDevicePtr> Devices;

	// Holds an event delegate that is executed when a new target device has been discovered.
	FOnTargetDeviceDiscovered DeviceDiscoveredEvent;

	// Holds an event delegate that is executed when a target device has been lost, i.e. disconnected or timed out.
	FOnTargetDeviceLost DeviceLostEvent;

	// The name of the default device
	FString DefaultDeviceName;

	// UWasmTargetSettings::bCompressVolumeTextures, read once; incremental cooks do not track it, so a change needs a full recook
	bool bCompressVolumeTextures = false;

	// Holds a critical section for locking access to the collection of devices.
	static FCriticalSection DevicesCriticalSection;

	void PopulateDevices(TArray<FString>& DeviceMaps, FString prefix);

};
