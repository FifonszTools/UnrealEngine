// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Interfaces/TargetDeviceId.h"
#include "Interfaces/ITargetDevice.h"
#include "Interfaces/ITargetPlatformControls.h"

class FWasmTargetDevice;
class ITargetPlatform;


/**
 * Type definition for shared pointers to instances of FWasmTargetDevice.
 */
typedef TSharedPtr<class FWasmTargetDevice> FWasmTargetDevicePtr;

/**
 * Type definition for shared references to instances of FWasmTargetDevice.
 */
typedef TSharedRef<class FWasmTargetDevice> FWasmTargetDeviceRef;


/**
 * Implements a Wasm target device.
 */
class FWasmTargetDevice : public ITargetDevice
{
public:

	/**
	 * Creates and initializes a new Wasm target device.
	 *
	 * @param InTarget - The TMAPI target interface.
	 * @param InTargetManager - The TMAPI target manager.
	 * @param InTargetPlatform - The target platform.
	 * @param InName - The device name.
	 */
	FWasmTargetDevice( const ITargetPlatformControls& InTargetPlatformControls, const FString& InName, const FString& InPath )
		: TargetPlatformControls(InTargetPlatformControls), 
		  Name(InName),
		  Path(InPath)
	{ }

	/**
	 * Destructor.
	 */
	~FWasmTargetDevice( )
	{
		Disconnect();
	}


public:

	//~ Begin ITargetDevice Interface

	virtual bool Connect( ) override;
	virtual void Disconnect( ) override;
	virtual ETargetDeviceTypes GetDeviceType( ) const override
	{
		return ETargetDeviceTypes::Browser;
	}
	virtual FTargetDeviceId GetId( ) const override;
	virtual FString GetName( ) const override;
	virtual FString GetOperatingSystemName( ) override;
	virtual int32 GetProcessSnapshot( TArray<FTargetDeviceProcessInfo>& OutProcessInfos ) override;
	virtual const class ITargetPlatformSettings& GetPlatformSettings() const override
	{
		return *(TargetPlatformControls.GetTargetPlatformSettings());
	}
	virtual const class ITargetPlatformControls& GetPlatformControls() const override
	{
		return TargetPlatformControls;
	}

	virtual bool IsConnected( ) override
	{
		return true;
	}
	virtual bool IsDefault( ) const override
	{
		return true;
	}
	virtual bool PowerOff( bool Force ) override;
	virtual bool PowerOn( ) override;
	virtual bool Reboot( bool bReconnect = false ) override;
	virtual bool SupportsFeature( ETargetDeviceFeatures Feature ) const override;
	virtual bool TerminateProcess( const int64 ProcessId ) override;
	virtual void SetUserCredentials( const FString& UserName, const FString& UserPassword ) override;
	virtual bool GetUserCredentials( FString& OutUserName, FString& OutUserPassword ) override;
	//~ End ITargetDevice Interface

private:

	// Holds a reference to the device's target platform.
	const ITargetPlatformControls& TargetPlatformControls;

	FString Name; 

	FString Path;
};
