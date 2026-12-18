// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Profile/MediaProfileSettingsSave.h"

#if WITH_EDITOR

#include "Containers/UnrealString.h"
#include "Misc/Paths.h"
#include "Profile/MediaProfileSettings.h"
#include "SSettingsEditorCheckoutNotice.h"
#include "UObject/UObjectGlobals.h"

namespace UE::MediaProfile
{
	bool TrySaveMediaProfileSettings()
	{
		UMediaProfileSettings* Settings = GetMutableDefault<UMediaProfileSettings>();

		// This will log a warning if the default file was read-only
		bool bUpdated = Settings->TryUpdateDefaultConfigFile();

		// If the default settings could not be updated, try once to make the default config file writable, then try updating it again
		if (!bUpdated)
		{
			const FString RelativeConfigFilePath = Settings->GetDefaultConfigFilename();
			const FString TargetFilePath = FPaths::ConvertRelativePathToFull(RelativeConfigFilePath);

			constexpr bool bForceSourceControlUpdate = false;
			constexpr bool bShowErrorInNotification = true;
			if (SettingsHelpers::CheckOutOrAddFile(TargetFilePath, bForceSourceControlUpdate, bShowErrorInNotification))
			{
				bUpdated = Settings->TryUpdateDefaultConfigFile();
			}
		}

		return bUpdated;
	}
}

#endif // WITH_EDITOR
