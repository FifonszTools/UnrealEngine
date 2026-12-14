// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AppShortcutsTypes.h"
#include "Engine/DeveloperSettings.h"

#include "AppShortcutsSettings.generated.h"

/**
 * [/Script/AppShortcuts.AppShortcutsSettings] in Engine config.
 *
 * The prefix lists and BackgroundCapMs are also baked into the Android manifest and iOS Info.plist at package time,
 * because Java/ObjC read them before GConfig exists (fresh receiver process, launch-entry classification).
 * Changing them therefore needs a rebuild, not a hotfix.
 */
UCLASS(config = Engine, defaultconfig, meta = (DisplayName = "App Shortcuts"))
class APPSHORTCUTS_API UAppShortcutsSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	/** Links a shortcut may carry. Prefixes, not schemes, so allowing one https host doesn't allow every https URL. Empty rejects every add. */
	UPROPERTY(config, EditAnywhere, Category = "Links")
	TArray<FString> AllowedLinkPrefixes;

	/** Launch links counted as entry_type "deeplink". Empty falls back to AllowedLinkPrefixes. */
	UPROPERTY(config, EditAnywhere, Category = "Launch Entry")
	TArray<FString> DeepLinkPrefixes;

	/** Launch links counted as entry_type "notification". */
	UPROPERTY(config, EditAnywhere, Category = "Launch Entry")
	TArray<FString> NotificationLinkPrefixes;

	/** Android: boolean intent extras that mark a notification launch, besides the engine's localNotificationAppLaunched. */
	UPROPERTY(config, EditAnywhere, Category = "Launch Entry")
	TArray<FString> NotificationIntentExtras;

	/** Cap on the plugin's own long-press entries; 0 = OS limit only. Leaves room for other publishers in the app. */
	UPROPERTY(config, EditAnywhere, Category = "Long Press", meta = (ClampMin = "0"))
	int32 MaxLongPressShortcuts = 0;

	UPROPERTY(config, EditAnywhere, Category = "Long Press")
	EAppShortcutLongPressOverflow LongPressOverflow = EAppShortcutLongPressOverflow::Reject;

	/** Android: how long the app may stay paused with a pin request unresolved before it resolves Added or TimedOut. */
	UPROPERTY(config, EditAnywhere, Category = "Android", meta = (ClampMin = "5000"))
	int32 BackgroundCapMs = 60000;
};
