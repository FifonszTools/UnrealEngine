// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GameInputUtils.h"

#include "CoreGlobals.h"
#include "GameInputBaseModule.h"
#include "GameInputDeveloperSettings.h"
#include "Misc/Paths.h"

#include "GameInputHapticEndpointFactory.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsRedistributableValidation.h"
#endif

namespace UE::GameInput
{
	// Note: "VersionInfo" only exist on Windows.
#if PLATFORM_WINDOWS
	/**
	* Returns the version info of the valid GameInputRedist.dll if one is available. 
	*/
	VersionInfo GetInstalledGameInputVersionInfo()
	{		 		
		const FString SystemRoot = FWindowsPlatformMisc::GetEnvironmentVariable(TEXT("SystemRoot"));
    	const FString System32Path = FPaths::Combine(SystemRoot, TEXT("system32"));
    
		auto GetDLLVersionInfo = [](const TCHAR* ExecDirectory, const TCHAR* Name) -> VersionInfo
		{
			const FString FilePath = FPaths::Combine(ExecDirectory, Name);
			if (!FilePath.IsEmpty())
			{
				const uint64 FileVersion = FWindowsPlatformMisc::GetFileVersion(FilePath);
				return VersionInfo{ FileVersion };
			}
			return false;
		};
		
		// We always prefer the version in System32 it is valid.
		const VersionInfo System32Version = GetDLLVersionInfo(*System32Path, TEXT("GameInputRedist.dll"));
		if (IsVersionValid(System32Version, MinGameInputRedistVersion))
		{
			return System32Version;
		}
		
		// Otherwise we fall back to the local dll
		const VersionInfo LocalVersion = GetDLLVersionInfo(nullptr, TEXT("GameInputRedist.dll"));
		if (IsVersionValid(LocalVersion, MinGameInputRedistVersion))
		{
			return LocalVersion;
		}

		return VersionInfo();
	}
#endif

	static const FString InvalidVersionString = TEXT("Unknown");
	
	FString GetInstalledGameInputVersionInfoString()
	{
#if PLATFORM_WINDOWS
		const VersionInfo InstalledVersion = UE::GameInput::GetInstalledGameInputVersionInfo();
		
		return FString::Printf(
			TEXT("%lu.%lu.%lu.%lu"), 
			InstalledVersion.Major, InstalledVersion.Minor, InstalledVersion.Bld, InstalledVersion.Rbld);
#else
		return InvalidVersionString;
#endif
	}
	
	FString GetMinVersionOfGameInputRedistString()
	{
#if PLATFORM_WINDOWS
		return FString::Printf(
    		TEXT("%lu.%lu.%lu.%lu"), 
    		MinGameInputRedistVersion.Major, MinGameInputRedistVersion.Minor, MinGameInputRedistVersion.Bld, MinGameInputRedistVersion.Rbld);
#else
		return InvalidVersionString;
#endif
	}

	bool HasValidVersionOfGameInput()
	{
#if PLATFORM_WINDOWS		
		auto IsDllVersionValid = [](const TCHAR* ExecDirectory, const TCHAR* Name, const VersionInfo& MinRedistVersionToCheck) -> bool
			{
				const FString FilePath = FPaths::Combine(ExecDirectory, Name);
				if (!FilePath.IsEmpty())
				{
					const uint64 FileVersion = FWindowsPlatformMisc::GetFileVersion(FilePath);
					if (FileVersion != 0)
					{
						const VersionInfo CurrentVersionInfo { FileVersion };
						return IsVersionValid(CurrentVersionInfo, MinRedistVersionToCheck);
					}
				}
				return false;
			};

		// Reproducing verifications done in BootstrapPackagedGame.cpp
		bool bHasValidRedistInputDLL = false;
		
		const FString SystemRoot = FWindowsPlatformMisc::GetEnvironmentVariable(TEXT("SystemRoot"));
		const FString System32Path = FPaths::Combine(SystemRoot, TEXT("system32"));

		// Check GameInputRedist.dll
		if (IsDllVersionValid(*System32Path, TEXT("GameInputRedist.dll"), MinGameInputRedistVersion) ||
			IsDllVersionValid(nullptr, TEXT("GameInputRedist.dll"), MinGameInputRedistVersion))
		{
			bHasValidRedistInputDLL = true;
		}
		
		return bHasValidRedistInputDLL;
#else
		return true;
#endif
	}

	FString LexToString(IGameInputDevice* Device)
	{
		FString Result = TEXT("<invalid device>");

		if (const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device))
		{
			const bool bIsVirtualDevice = Info->deviceFamily == GameInputFamilyVirtual;

#if GAMEINPUT_API_VERSION <= 0
			const FString DeviceDisplayName =
				Info->displayName ?
				FString::Printf(TEXT("%.*hs"), Info->displayName->sizeInBytes, Info->displayName->data) :
				TEXT("Unknown");
#else
			const FString DeviceDisplayName =
				Info->displayName ?
				FString::Printf(TEXT("%s"), ANSI_TO_TCHAR(Info->displayName)) :
				TEXT("Unknown");
#endif

			// If we have a custom device setup for this, print that name too.
			// Only on the game thread: GameInput callback threads and the input thread call this too, and the settings
			// CDO can be reloaded, or already destroyed during engine exit, while they run.
			FString CustomHardwareId;
			if (IsInGameThread())
			{
				if (const UGameInputDeveloperSettings* Settings = GetDefault<UGameInputDeveloperSettings>())
				{
					if (const FGameInputDeviceConfiguration* CustomDeviceConfig = Settings->FindDeviceConfiguration(Info))
					{
						CustomHardwareId = FString::Printf(TEXT("(%s)"), *CustomDeviceConfig->OverriddenHardwareDeviceId);
					}
				}
			}

			Result = FString::Printf(TEXT("%p   DeviceName: %s %s %s ProdId: %04x (%u) VendId: %04x (%u)"),
				Device, 
				*DeviceDisplayName,
				bIsVirtualDevice ? TEXT("(virtual)") : TEXT(""),
				*CustomHardwareId,
				Info->productId, (uint32)Info->productId,
				Info->vendorId, (uint32)Info->vendorId);
		}

		return Result;
	}

	EInputDeviceConnectionState DeviceStateToConnectionState(GameInputDeviceStatus InCurrentStatus, GameInputDeviceStatus InPreviousStatus)
	{
		InCurrentStatus = InCurrentStatus & GameInputDeviceConnected;
		InPreviousStatus = InPreviousStatus & GameInputDeviceConnected;

		// If the current status has changed to connected, or the previous and current status are connected, then respond as such
		// The current and previous state may both respond as connected upon Application boot
		if ((InCurrentStatus > InPreviousStatus) || (InCurrentStatus && InPreviousStatus))
		{
			return EInputDeviceConnectionState::Connected;
		}
		else if (InPreviousStatus > InCurrentStatus)
		{
			return EInputDeviceConnectionState::Disconnected;
		}
		else
		{
			// Returned in the case of there being no connection change
			return EInputDeviceConnectionState::Invalid;
		}
	}

	const TCHAR* GetMouseButtonName(EMouseButtons::Type MouseButton)
	{
		switch (MouseButton)
		{
		case EMouseButtons::Left: return TEXT("Left");
		case EMouseButtons::Right: return TEXT("Right");
		case EMouseButtons::Middle: return TEXT("Middle");
		case EMouseButtons::Thumb01: return TEXT("Thumb01");
		case EMouseButtons::Thumb02: return TEXT("Thumb02");
		}
		return TEXT("Invalid");
	}

	bool GameInputButtonToUnrealName(const TMap<uint32, FGamepadKeyNames::Type>& UEButtonMap, uint32 ButtonMask, OUT FGamepadKeyNames::Type& OutKeyName)
	{
		if (const FGamepadKeyNames::Type* Name = UEButtonMap.Find(ButtonMask))
		{
			OutKeyName = *Name;
			return true;
		}

		return false;
	}

	const TMap<GameInputSwitchPosition, TArray<FGamepadKeyNames::Type>>& GetSwitchButtonMap()
	{
		static const TMap<GameInputSwitchPosition, TArray<FGamepadKeyNames::Type>> SwitchButtonMap
		{
			{ GameInputSwitchCenter,			{ } },
			{ GameInputSwitchUp,				{ FGamepadKeyNames::DPadUp } },
			{ GameInputSwitchUpRight,			{ FGamepadKeyNames::DPadUp, FGamepadKeyNames::DPadRight } },
			{ GameInputSwitchRight,				{ FGamepadKeyNames::DPadRight } },
			{ GameInputSwitchDownRight,			{ FGamepadKeyNames::DPadDown, FGamepadKeyNames::DPadRight } },
			{ GameInputSwitchDown,				{ FGamepadKeyNames::DPadDown } },
			{ GameInputSwitchDownLeft,			{ FGamepadKeyNames::DPadDown, FGamepadKeyNames::DPadLeft } },
			{ GameInputSwitchLeft,				{ FGamepadKeyNames::DPadLeft } },
			{ GameInputSwitchUpLeft,			{ FGamepadKeyNames::DPadUp, FGamepadKeyNames::DPadLeft } },
		};
		return SwitchButtonMap;
	}

	const TArray<FGamepadKeyNames::Type>* SwitchPositionToUnrealName(const GameInputSwitchPosition ButtonMask)
	{
		return GetSwitchButtonMap().Find(ButtonMask);
	}

	APP_LOCAL_DEVICE_ID GetDeviceAppLocalDeviceId(IGameInputDevice* Device)
	{
		const GameInputDeviceInfo* DeviceInfo = GetDeviceInfo(Device);

		if (!DeviceInfo)
		{
			return APP_LOCAL_DEVICE_ID{};
		}

		return DeviceInfo->deviceId;
	}

	FName GetDeviceScopeClassName()
	{
		static const FName ScopeClassName(TEXT("GameInput"));
		return ScopeClassName;
	}

	FStringView GetHardwareDeviceIdentifierName(IGameInputDevice* Device)
	{
		static const TCHAR* ID_Virtual = TEXT("Virtual");
		static const TCHAR* ID_Aggregate = TEXT("Aggregate");
		static const TCHAR* ID_XboxOne = TEXT("XboxOne");
		static const TCHAR* ID_Xbox360 = TEXT("Xbox360");
		static const TCHAR* ID_Hid = TEXT("Hid");
		static const TCHAR* ID_I8042 = TEXT("I8042");

		if (Device)
		{
			if (const GameInputDeviceInfo* Info = UE::GameInput::GetDeviceInfo(Device))
			{
				// Check for any device specific overrides that may be there for custom devices
				if (const UGameInputDeveloperSettings* Settings = GetDefault<UGameInputDeveloperSettings>())
				{
					if (const FGameInputDeviceConfiguration* Config = Settings->FindDeviceConfiguration(Info))
					{
						if (Config->bOverrideHardwareDeviceIdString)
						{
							return *Config->OverriddenHardwareDeviceId;
						}					
					}
				}

				switch (Info->deviceFamily)
				{
				case GameInputFamilyVirtual:
					return ID_Virtual;
				case GameInputFamilyAggregate:
					return ID_Aggregate;
				case GameInputFamilyXbox360:
					return ID_Xbox360;
				case GameInputFamilyHid:
					return ID_Hid;
				case GameInputFamilyI8042:
					return ID_I8042;
				case GameInputFamilyXboxOne:
				default:
					return ID_XboxOne;
				}
			}
		}
				
		// If for some reason we are given a null device, default to just "Xbox One"
		return ID_XboxOne;
	}

	FGameInputHapticEndpointFactory* GetHapticEndpointFactory()
	{
		return FGameInputBaseModule::Get().GetHapticFactory();
	}

}
