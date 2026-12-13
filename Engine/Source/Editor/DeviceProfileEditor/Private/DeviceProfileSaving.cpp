// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DeviceProfileSaving.h"

#include "Containers/Set.h"
#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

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

	// If our groups are identical say yes
	if (Profile1->TextureLODGroups == Profile2->TextureLODGroups)
	{
		return true;
	}

	UDeviceProfile* Parent1 = Profile1->GetParentProfile(true);
	UDeviceProfile* Parent2 = Profile2->GetParentProfile(true);

	// Also if both profiles inherit groups with no changes, count them as the same
	if (Parent1 && Parent2 &&
		Profile1->TextureLODGroups == Parent1->TextureLODGroups &&
		Profile2->TextureLODGroups == Parent2->TextureLODGroups)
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

TArray<TStrongObjectPtr<UDeviceProfile>> CreateProfileBackups(const UDeviceProfileManager& Manager)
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
					// Strip out runtime inherited texture groups before save
					UDeviceProfile* ParentProfile = CurrentProfile->GetParentProfile(true);
					if (ParentProfile && CurrentProfile->TextureLODGroups.Num() == ParentProfile->TextureLODGroups.Num())
					{
						// Remove any that are the same, these are saved as a keyed array so the rest will inherit
						for (int32 i = CurrentProfile->TextureLODGroups.Num() - 1; i >= 0; i--)
						{
							if (CurrentProfile->TextureLODGroups[i] == ParentProfile->TextureLODGroups[i])
							{
								CurrentProfile->TextureLODGroups.RemoveAt(i);
							}
						}
					}

					CurrentProfile->TryUpdateDefaultConfigFile();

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
