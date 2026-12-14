// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DeviceProfileSaving.h"

#include "Containers/Set.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/TextureLODSettings.h"
#include "HAL/FileManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ConfigContext.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

DEFINE_LOG_CATEGORY_STATIC(LogDeviceProfileSaving, Log, All);

namespace UE::DeviceProfileEditor
{

namespace Private
{

const TCHAR* const BackupSuffix = TEXT("_Backup");

/** Returns true if both profiles have the same texture groups, or both inherit their parent's unchanged. False if either is null. */
bool AreTextureGroupsTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2)
{
	if (!Profile1 || !Profile2)
	{
		return false;
	}

	const UTextureLODSettings* Settings1 = UTextureLODSettings::FindInDeviceProfile(*Profile1);
	const UTextureLODSettings* Settings2 = UTextureLODSettings::FindInDeviceProfile(*Profile2);
	if (!Settings1 || !Settings2)
	{
		// Neither has groups to save
		return Settings1 == Settings2;
	}

	// If our groups are identical say yes
	if (Settings1->TextureLODGroups == Settings2->TextureLODGroups)
	{
		return true;
	}

	UDeviceProfile* Parent1 = Profile1->GetParentProfile(true);
	UDeviceProfile* Parent2 = Profile2->GetParentProfile(true);
	const UTextureLODSettings* ParentSettings1 = Parent1 ? UTextureLODSettings::FindInDeviceProfile(*Parent1) : nullptr;
	const UTextureLODSettings* ParentSettings2 = Parent2 ? UTextureLODSettings::FindInDeviceProfile(*Parent2) : nullptr;

	// Also if both profiles inherit groups with no changes, count them as the same
	if (ParentSettings1 && ParentSettings2 &&
		Settings1->TextureLODGroups == ParentSettings1->TextureLODGroups &&
		Settings2->TextureLODGroups == ParentSettings2->TextureLODGroups)
	{
		return true;
	}

	return false;
}

/** Returns true if two profiles are identical for saving. False if either is null. */
bool AreProfilesTheSame(UDeviceProfile* Profile1, UDeviceProfile* Profile2)
{
	if (!AreTextureGroupsTheSame(Profile1, Profile2))
	{
		// This does null check
		return false;
	}

	if (!Profile1->DeviceType.Equals(Profile2->DeviceType, ESearchCase::CaseSensitive))
	{
		return false;
	}

	if (!Profile1->BaseProfileName.Equals(Profile2->BaseProfileName, ESearchCase::CaseSensitive))
	{
		return false;
	}

	if (Profile1->CVars != Profile2->CVars)
	{
		return false;
	}

	if (Profile1->MatchingRules != Profile2->MatchingRules)
	{
		return false;
	}

	if (Profile1->ImportFragmentSelectors != Profile2->ImportFragmentSelectors)
	{
		return false;
	}

	return true;
}

} // namespace Private

TArray<TStrongObjectPtr<UDeviceProfile>> CreateProfileBackups(const UDeviceProfileManager& Manager,
	TArray<TStrongObjectPtr<UTextureLODSettings>>& OutTextureLODSettingsBackups)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CreateBackupProfiles);

	TArray<TStrongObjectPtr<UDeviceProfile>> Backups;
	Backups.Reserve(Manager.Profiles.Num());
	for (UDeviceProfile* DeviceProfile : Manager.Profiles)
	{
		FString DuplicateName = DeviceProfile->GetName() + Private::BackupSuffix;

		// A backup left by an earlier load of the module still holds the profile as loaded from config; the profile
		// itself may have been edited since, so keep the old copy. A loaded profile that only shares the name is no backup.
		UDeviceProfile* Backup = FindObject<UDeviceProfile>(DeviceProfile->GetOuter(), *DuplicateName);
		if (!Backup || Manager.Profiles.Contains(Backup))
		{
			Backup = DuplicateObject<UDeviceProfile>(DeviceProfile, DeviceProfile->GetOuter(), FName(*DuplicateName));
		}
		Backups.Emplace(Backup);

		// The settings' copy goes inside the profile's copy, named after it, where FindInDeviceProfile looks for it.
		// Duplicating the profile copied its inners too, so the copy is there under the profile's own name.
		UTextureLODSettings* SettingsBackup = UTextureLODSettings::FindInDeviceProfile(*Backup);
		if (!SettingsBackup)
		{
			SettingsBackup = FindObjectFast<UTextureLODSettings>(Backup, DeviceProfile->GetFName());
			if (SettingsBackup)
			{
				SettingsBackup->Rename(*Backup->GetName(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
			}
		}
		if (!SettingsBackup)
		{
			if (const UTextureLODSettings* Settings = UTextureLODSettings::FindInDeviceProfile(*DeviceProfile))
			{
				SettingsBackup = DuplicateObject<UTextureLODSettings>(Settings, Backup, Backup->GetFName());
			}
		}
		if (SettingsBackup)
		{
			OutTextureLODSettingsBackups.Emplace(SettingsBackup);
		}
	}
	return Backups;
}

void SaveProfiles(UDeviceProfileManager& Manager, bool bSaveToDefaults)
{
	if (!Manager.HasAnyFlags(RF_ClassDefaultObject))
	{
		if (bSaveToDefaults)
		{
			for (int32 DeviceProfileIndex = 0; DeviceProfileIndex < Manager.Profiles.Num(); ++DeviceProfileIndex)
			{
				UDeviceProfile* CurrentProfile = CastChecked<UDeviceProfile>(Manager.Profiles[DeviceProfileIndex]);
				FString BackupName = CurrentProfile->GetName() + Private::BackupSuffix;
				UDeviceProfile* BackupProfile = FindObject<UDeviceProfile>(GetTransientPackage(), *BackupName);

				// Don't save if it hasn't changed
				if (!Private::AreProfilesTheSame(CurrentProfile, BackupProfile))
				{
					if (UTextureLODSettings* Settings = UTextureLODSettings::FindInDeviceProfile(*CurrentProfile))
					{
						// Strip out runtime inherited texture groups before save
						UDeviceProfile* ParentProfile = CurrentProfile->GetParentProfile(true);
						const UTextureLODSettings* ParentSettings = ParentProfile ? UTextureLODSettings::FindInDeviceProfile(*ParentProfile) : nullptr;
						if (ParentSettings && Settings->TextureLODGroups.Num() == ParentSettings->TextureLODGroups.Num())
						{
							// Remove any that are the same, these are saved as a keyed array so the rest will inherit
							for (int32 i = Settings->TextureLODGroups.Num() - 1; i >= 0; i--)
							{
								if (Settings->TextureLODGroups[i] == ParentSettings->TextureLODGroups[i])
								{
									Settings->TextureLODGroups.RemoveAt(i);
								}
							}
						}
					}

					// The profile and its texture LOD settings share its section
					SaveProfileSection(*CurrentProfile, CurrentProfile->GetDefaultConfigFilename());

					// Recreate texture groups
					CurrentProfile->ValidateProfile();
				}
			}
		}
		else
		{
			// We do not want to save local changes to profiles as this is not how any other editor works and it confuses the user
			// For changes to save you need to hit the save to defaults button in the device profile editor
		}

		Manager.OnManagerUpdated().Broadcast();
	}
}

bool SaveProfileSection(UDeviceProfile& Profile, const FString& ConfigIniName, bool bUpdateGConfig)
{
	if (FPaths::FileExists(ConfigIniName) && IFileManager::Get().IsReadOnly(*ConfigIniName))
	{
		UE_LOGF(LogDeviceProfileSaving, Warning, "Ini File '%ls' is read-only and cannot be written to", *ConfigIniName);
		return false;
	}

	// Both objects save into one sandbox file, whose sections then replace those on disk, as UpdateSingleSectionOfConfigFile does
	FConfigCacheIni Config(EConfigCacheType::Temporary);
	FConfigFile& NewFile = Config.Add(ConfigIniName, FConfigFile());
	Profile.SaveConfig(CPF_Config, *ConfigIniName, &Config);
	if (UTextureLODSettings* Settings = UTextureLODSettings::FindInDeviceProfile(Profile))
	{
		Settings->SaveConfig(CPF_Config, *ConfigIniName, &Config);
	}

	// A profile saving for another platform diffs against that platform's hierarchy, and leaves GConfig alone
	const TCHAR* OverridePlatform = Profile.GetConfigOverridePlatform();
	if (OverridePlatform && (!*OverridePlatform || FCString::Stricmp(OverridePlatform, ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName())) == 0))
	{
		OverridePlatform = nullptr;
	}
	bUpdateGConfig = bUpdateGConfig && !OverridePlatform;

	const FString ConfigName = UDeviceProfile::StaticClass()->ClassConfigName.ToString();
	if (bUpdateGConfig)
	{
		// The reload below replaces GConfig's copy with the files on disk, so pending writes go to disk first
		GConfig->Flush(false, *ConfigName);
	}
	NewFile.UpdateSections(*ConfigIniName, *ConfigName, OverridePlatform);
	if (bUpdateGConfig)
	{
		FConfigContext Context = FConfigContext::ForceReloadIntoGConfig();
		Context.bWriteDestIni = false;
		Context.Load(*ConfigName);
	}
	return true;
}

TArray<FString> GetProfileConfigFiles(const UDeviceProfileManager& Manager)
{
	TSet<FString> SetOfPaths;

	// Make sure generic platform is first
	const FString RelativeConfigFilePath = FString::Printf(TEXT("%sDefault%ss.ini"), *FPaths::SourceConfigDir(), *UDeviceProfile::StaticClass()->GetName());
	SetOfPaths.Add(RelativeConfigFilePath);

	for (int32 DeviceProfileIndex = 0; DeviceProfileIndex < Manager.Profiles.Num(); ++DeviceProfileIndex)
	{
		UDeviceProfile* CurrentProfile = CastChecked<UDeviceProfile>(Manager.Profiles[DeviceProfileIndex]);
		SetOfPaths.Add(CurrentProfile->GetDefaultConfigFilename());
	}

	return SetOfPaths.Array();
}

} // namespace UE::DeviceProfileEditor
