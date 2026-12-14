// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/StrongObjectPtr.h"

class UDeviceProfile;
class UDeviceProfileManager;
class UTextureLODSettings;

namespace UE::DeviceProfileEditor
{

/**
 * Duplicates every loaded device profile as "<Name>_Backup" next to it, holding the state loaded from config.
 * SaveProfiles compares against these copies to skip profiles the user didn't change. A copy that already exists is
 * reused rather than replaced. Each profile's texture LOD settings are copied too, into its copy, named after the copy,
 * and added to OutTextureLODSettingsBackups. The copies stay alive while the returned pointers do.
 */
TArray<TStrongObjectPtr<UDeviceProfile>> CreateProfileBackups(const UDeviceProfileManager& Manager,
	TArray<TStrongObjectPtr<UTextureLODSettings>>& OutTextureLODSettingsBackups);

/**
 * With bSaveToDefaults, writes every profile that differs from its backup to its default config file, with its
 * texture LOD settings in the same section, leaving out texture groups it inherits from its parent. Without it, saves nothing: local profile changes are only saved by the
 * editor's save to defaults. Either way, notifies the manager's OnManagerUpdated listeners.
 */
void SaveProfiles(UDeviceProfileManager& Manager, bool bSaveToDefaults);

/**
 * Writes the profile's section of ConfigIniName in one pass, with the config properties of the profile and of its
 * texture LOD settings: a write of either object alone would replace the section the other wrote. Other sections of
 * the file are kept. With bUpdateGConfig, reloads the device profile config into GConfig afterwards, as
 * TryUpdateDefaultConfigFile does, unless the profile saves for another platform. False if the file is read-only.
 */
bool SaveProfileSection(UDeviceProfile& Profile, const FString& ConfigIniName, bool bUpdateGConfig = true);

/** Returns the default config files the loaded profiles save to, with the generic DefaultDeviceProfiles.ini first. */
TArray<FString> GetProfileConfigFiles(const UDeviceProfileManager& Manager);

} // namespace UE::DeviceProfileEditor
