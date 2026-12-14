// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	WasmTargetPlatform.cpp: Implements the FWasmTargetPlatform class.
=============================================================================*/

#include "WasmTargetPlatformControls.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/FileManager.h"
#include "Misc/ScopeLock.h"
#if WITH_ENGINE
#include "Engine/Texture.h"
#include "TextureResource.h"
#include "AudioCompressionSettings.h"
#include "Sound/SoundWave.h"
#endif

#if PLATFORM_WINDOWS
#include "Windows/WindowsPlatformMisc.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogWasmTargetPlatform, Log, All);


/* Static initialization
 *****************************************************************************/

FCriticalSection FWasmTargetPlatformControls::DevicesCriticalSection;

 /* FWasmTargetPlatform structors
 *****************************************************************************/

FWasmTargetPlatformControls::FWasmTargetPlatformControls(bool bInIsClient, ITargetPlatformSettings* TargetPlatformSettings)
	: TNonDesktopTargetPlatformControlsBase(bInIsClient, TargetPlatformSettings)
{
	FConfigCacheIni::ForPlatform(TEXT("Wasm"))->GetBool(TEXT("/Script/WasmPlatformEditor.WasmTargetSettings"), TEXT("bCompressVolumeTextures"), bCompressVolumeTextures, GEngineIni);
	RefreshWasmSetup();
}


 /* ITargetPlatform interface
 *****************************************************************************/

void FWasmTargetPlatformControls::GetAllDevices( TArray<ITargetDevicePtr>& OutDevices ) const
{
	FScopeLock Lock( &DevicesCriticalSection );

	OutDevices.Reset();

	for( auto Iter = Devices.CreateConstIterator(); Iter; ++Iter )
	{
		OutDevices.Add( Iter.Value() );
	}
}



ITargetDevicePtr FWasmTargetPlatformControls::GetDefaultDevice( ) const
{
	FScopeLock Lock( &DevicesCriticalSection );

	return Devices.FindRef( DefaultDeviceName );
}


ITargetDevicePtr FWasmTargetPlatformControls::GetDevice( const FTargetDeviceId& DeviceId )
{
	if( DeviceId.GetPlatformName() == this->PlatformName() )
	{
		FScopeLock Lock( &DevicesCriticalSection );
		for( auto MapIt = Devices.CreateIterator(); MapIt; ++MapIt )
		{
			FWasmTargetDevicePtr& Device = MapIt->Value;
			if( Device->GetName() == DeviceId.GetDeviceName() )
			{
				return Device;
			}
		}
	}

	return nullptr;
}

bool FWasmTargetPlatformControls::IsSdkInstalled(bool bProjectHasCode, FString& OutDocumentationPath) const
{
	// When the EMSDK environment variable is used, locate Emscripten SDK from the directory
	// pointed to by that variable, instead of using a prepackaged SDK.
	FString EmsdkDirectory = FPlatformMisc::GetEnvironmentVariable(TEXT("EMSDK"));
	if (EmsdkDirectory.Len() > 0)
	{
		bool Exists = IFileManager::Get().DirectoryExists(*EmsdkDirectory);
		if (!Exists)
		{
			UE_LOGF(LogTemp, Display, "Environment variable EMSDK is set to \"%ls\", but that directory does not exist!", *EmsdkDirectory);
		}
		return Exists;
	}

	// NEW PLATFORMS PATH
	FString SDKPath = FPaths::EnginePlatformExtensionDir(TEXT("Wasm")) / TEXT("Build/emsdk") /
#if PLATFORM_WINDOWS
		TEXT("Win64");
#elif PLATFORM_MAC
		TEXT("Mac");
#elif PLATFORM_LINUX
		TEXT("Linux");
#else
		TEXT("UNKNOWN_PLATFORM");
#endif

	FString SDKDirectory = FPaths::ConvertRelativePathToFull(SDKPath);

	if (IFileManager::Get().DirectoryExists(*SDKDirectory))
	{
		return true;
	}

	// OLD ENGINE PATH
	SDKDirectory = SDKDirectory.Replace(TEXT("Platforms/Wasm/Build"), TEXT("Extras/ThirdPartyNotUE"));
	if (IFileManager::Get().DirectoryExists(*SDKDirectory))
	{
		return true;
	}

	UE_LOGF(LogTemp, Display, "Wasm SDK path \"%ls\", does not exist!", *SDKDirectory);

	return false;
}

#if WITH_ENGINE

void FWasmTargetPlatformControls::GetTextureFormats( const UTexture* Texture, TArray< TArray<FName> >& OutFormats) const
{
	GetDefaultTextureFormatNamePerLayer(OutFormats.AddDefaulted_GetRef(), GetTargetPlatformSettings(), this, Texture, bCompressVolumeTextures, 4, true);
}

#endif // WITH_ENGINE

void FWasmTargetPlatformControls::RefreshWasmSetup()
{
	FString Temp;
	if (!FWasmTargetPlatformControls::IsSdkInstalled(true, Temp))
	{
		// nothing to do.
		return;
	}

	FScopeLock Lock( &DevicesCriticalSection );
	// delete everything and then repopulate
	for (auto Iter = Devices.CreateIterator(); Iter; ++Iter)
	{
		FWasmTargetDevicePtr Device = Iter->Value;
		Iter.RemoveCurrent();
		DeviceLostEvent.Broadcast(Device.ToSharedRef());
	}

	// fill optional items first - these may be empty...
	TArray<FString> DeviceMaps;
	FConfigCacheIni::ForPlatform(TEXT("Wasm"))->GetArray(TEXT("/Script/WasmPlatformEditor.WasmSDKSettings"), TEXT("BrowserLauncher"), DeviceMaps, GEngineIni);
	PopulateDevices(DeviceMaps, TEXT("user: "));
	DefaultDeviceName.Empty(); // force default to one of the common browsers

	// fill with "common browsers" (if they are installed)...
	DeviceMaps.Empty();
	FConfigCacheIni::ForPlatform(TEXT("Wasm"))->GetArray( TEXT("/Script/WasmPlatformEditor.WasmBrowsers"), TEXT("BrowserLauncher"), DeviceMaps, GEngineIni);
	PopulateDevices(DeviceMaps, TEXT(""));
}

void FWasmTargetPlatformControls::PopulateDevices(TArray<FString>& DeviceMaps, FString prefix)
{
	if ( ! DeviceMaps.Num() )
	{
		return;
	}

	for (auto It : DeviceMaps)
	{
		FString DeviceName = "";
		FString DevicePath = "";
		if( FParse::Value( *It, TEXT( "BrowserName=" ), DeviceName ) && !DeviceName.IsEmpty() &&
			FParse::Value( *It, TEXT( "BrowserPath=(FilePath=" ), DevicePath ) && !DevicePath.IsEmpty() )
		{
#if PLATFORM_WINDOWS
			if ( DeviceName.StartsWith( TEXT( "Canary" ) ) )
			{
				FString UserName = FPlatformMisc::GetEnvironmentVariable(TEXT("USERNAME"));
				DevicePath = DevicePath.Replace( TEXT("your_username"), *UserName );
			}
#endif
			if (FPlatformFileManager::Get().GetPlatformFile().FileExists(*DevicePath) ||
			    FPlatformFileManager::Get().GetPlatformFile().DirectoryExists(*DevicePath))
			{
				DeviceName = prefix + DeviceName;
				FWasmTargetDevicePtr& Device = Devices.FindOrAdd( DeviceName );
				if( ! Device.IsValid() ) // do not override developer's entry
				{
					Device = MakeShareable( new FWasmTargetDevice( *this, DeviceName, DevicePath ) );
					DeviceDiscoveredEvent.Broadcast( Device.ToSharedRef() );
					if ( DefaultDeviceName.IsEmpty() )
					{
						DefaultDeviceName = DeviceName;
					}
				}
			}
		}
	}

#if PLATFORM_WINDOWS
	if ( prefix == "" )
	{
		// edge is launched via explorer.exe or start - which always exists but requires a parameter
		// this may potentially be used with other browsers (the use of additional parameters)
		// until then, special case this here...
		FString out_OSVersionLabel;
		FString out_OSSubVersionLabel;
		FPlatformMisc::GetOSVersions(out_OSVersionLabel, out_OSSubVersionLabel);
		{
			if (out_OSVersionLabel == "Windows 10")
			{
				FString DeviceName = "Edge";
				FString DevicePath = "start microsoft-edge:";
				FWasmTargetDevicePtr& Device = Devices.FindOrAdd( DeviceName );
				if( ! Device.IsValid() ) // do not override developer's entry
				{
					Device = MakeShareable( new FWasmTargetDevice( *this, DeviceName, DevicePath ) );
					DeviceDiscoveredEvent.Broadcast( Device.ToSharedRef() );
					if ( DefaultDeviceName.IsEmpty() )
					{
						DefaultDeviceName = DeviceName;
					}
				}
			}
		}
	}
#endif

}
