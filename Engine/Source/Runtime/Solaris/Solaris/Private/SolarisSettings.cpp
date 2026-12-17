// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisSettings.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Misc/PathViews.h"
#include "SolarisLogging.h"
#include "UObject/Class.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SolarisSettings)

void USolarisGameSettings::PostInitProperties()
{
	Super::PostInitProperties();
	RebuildAllowlistMap();
}

void USolarisGameSettings::RefreshAllowlist()
{
	FProperty* AllowlistProperty = GetClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USolarisGameSettings, ReflectionAllowlist));
	LoadConfig(nullptr, nullptr, UE::LCPF_None, AllowlistProperty);

	RebuildAllowlistMap();
}

void USolarisGameSettings::RebuildAllowlistMap()
{
	ReflectionAllowlistMap.Reset();
	AllowlistedAssetVersions.Reset();
	for (const FSolarisAllowlistedAsset& AllowlistedAsset : ReflectionAllowlist)
	{
		// A plugin's content mounts under its own name, so the leading component of the asset path is the plugin that owns it. Callers look the allowlist up by that name.
		const FString PackageName = AllowlistedAsset.AssetPath.GetLongPackageName();
		const FStringView PluginName = FPathViews::GetMountPointNameFromPath(PackageName);
		if (PluginName.IsEmpty())
		{
			// Only a path that failed to parse gets here, and such a path is empty, so there is nothing left to identify the entry by - name the form a working entry takes instead.
			UE_LOGF(LogSolaris, Warning, "A Verse asset reflection allowlist entry could not be read as an asset path and will be ignored. Entries need a full object path beginning with the owning plugin, like `/MyPlugin/my_asset.my_asset`.");
			continue;
		}

		// Config layers append rather than replace, so an outer layer restating an asset to change its version arrives as a second entry. Keep the last, so the outermost layer wins.
		TArray<FSolarisAllowlistedAsset>& PluginAllowlist = ReflectionAllowlistMap.FindOrAdd(FString(PluginName));
		const int32 ExistingIndex = PluginAllowlist.IndexOfByPredicate([&AllowlistedAsset](const FSolarisAllowlistedAsset& Existing)
			{
				return Existing.AssetPath == AllowlistedAsset.AssetPath;
			});

		if (ExistingIndex == INDEX_NONE)
		{
			PluginAllowlist.Add(AllowlistedAsset);
		}
		else
		{
			PluginAllowlist[ExistingIndex] = AllowlistedAsset;
		}

		// A version of zero or less names no island that could predate the asset, so it is not a gate at all.
		// Leaving those out keeps a lookup miss meaning "always visible" rather than "look closer".
		if (AllowlistedAsset.MinUploadedAtFNVersion > 0)
		{
			AllowlistedAssetVersions.Add(AllowlistedAsset.AssetPath, AllowlistedAsset.MinUploadedAtFNVersion);
		}
		else
		{
			AllowlistedAssetVersions.Remove(AllowlistedAsset.AssetPath);
		}
	}
}

int32 USolarisGameSettings::GetAllowlistedAssetVersion(const FSoftObjectPath& AssetPath) const
{
	const int32* Version = AllowlistedAssetVersions.Find(AssetPath);
	return Version ? *Version : -1;
}

bool USolarisGameSettings::UsesReflectionAllowlist(const FString& PluginName) const
{
	return ReflectionAllowlistMap.Contains(PluginName);
}

void USolarisGameSettings::AppendAllowlistedAssets(const FString& PluginName, TArray<FAssetData>& OutAssets) const
{
	const TArray<FSolarisAllowlistedAsset>* AllowlistPtr = ReflectionAllowlistMap.Find(PluginName);
	if (!AllowlistPtr)
	{
		return;
	}

	const IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();

	OutAssets.Reserve(OutAssets.Num() + AllowlistPtr->Num());
	for (const FSolarisAllowlistedAsset& AllowlistedAsset : *AllowlistPtr)
	{
		// Allowlisted assets are named explicitly, so honor them even where the registry's own filtering would normally hide them.
		const FAssetData Asset = AssetRegistry.GetAssetByObjectPath(AllowlistedAsset.AssetPath, /*bIncludeOnlyOnDiskAssets*/ false, /*bSkipARFilteredAssets*/ false);
		if (ensureAlwaysMsgf(Asset.IsValid(), TEXT("Plugin `%s` allowlisted asset `%s` for Verse asset reflection, but it could not be found in the Asset Registry. It will not be reflected."),
			*PluginName, *AllowlistedAsset.AssetPath.ToString()))
		{
			OutAssets.Add(Asset);
		}
	}
}
