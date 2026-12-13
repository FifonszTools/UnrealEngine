// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/StrongObjectPtr.h"

class UDeviceProfile;
class UDeviceProfileManager;

namespace UE::DeviceProfileEditor
{

/**
 * Duplicates every loaded device profile as "<Name>_Backup" next to it, holding the state loaded from config.
 * SaveProfiles compares against these copies to skip profiles the user didn't change. A copy that already exists is
 * reused rather than replaced. The copies stay alive while the returned pointers do.
 */
TArray<TStrongObjectPtr<UDeviceProfile>> CreateProfileBackups(const UDeviceProfileManager& Manager);

/**
 * With bSaveToDefaults, writes every profile that differs from its backup to its default config file, leaving out
 * texture groups it inherits from its parent. Without it, saves nothing: local profile changes are only saved by the
 * editor's save to defaults. Either way, notifies the manager's OnManagerUpdated listeners.
 */
void SaveProfiles(UDeviceProfileManager& Manager, bool bSaveToDefaults);

/** Returns the default config files the loaded profiles save to, with the generic DefaultDeviceProfiles.ini first. */
TArray<FString> GetProfileConfigFiles(const UDeviceProfileManager& Manager);

} // namespace UE::DeviceProfileEditor
