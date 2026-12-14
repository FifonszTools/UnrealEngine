// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"
#include "SolarisSettings.generated.h"

class UBlueprintFunctionLibrary;
struct FAssetData;

/// One asset a plugin exposes to Verse asset reflection. See USolarisGameSettings::ReflectionAllowlist.
USTRUCT()
struct FSolarisAllowlistedAsset
{
	GENERATED_BODY()

	UPROPERTY()
	FSoftObjectPath AssetPath;

	/// Island uploaded-at FN version from which this asset is visible, following the Fortnite release
	/// convention (`28.20` is `2820`). Zero or less is always visible.
	UPROPERTY()
	int32 MinUploadedAtFNVersion = 0;
};

UCLASS(config = Game, defaultconfig)
class USolarisGameSettings : public UObject
{
	GENERATED_BODY()

public:
	virtual void PostInitProperties() override;

	/// Re-reads the allowlist from config, for plugins whose config is layered in after this CDO was created.
	/// A Game Feature Plugin's is layered in while it mounts, so refreshing when it registers picks it up.
	void RefreshAllowlist();

	/// Whether the named plugin reflects only its allowlisted assets rather than its whole content folder.
	bool UsesReflectionAllowlist(const FString& PluginName) const;

	/// Appends the named plugin's allowlisted assets, resolved through the Asset Registry and warning about any that
	/// cannot be found. The caller is responsible for having scanned the plugin's content first.
	void AppendAllowlistedAssets(const FString& PluginName, TArray<FAssetData>& OutAssets) const;

	/// The island version an allowlisted asset becomes visible in, or -1 when the asset is not gated.
	/// Callers turn this into the `@available` attribute the asset's manifest entry carries.
	int32 GetAllowlistedAssetVersion(const FSoftObjectPath& AssetPath) const;

	/// Names of classes or methods whose use we want to disallow
	UPROPERTY(config)
	TArray<FString> Blacklist;

private:
	void RebuildAllowlistMap();

	/**
	 * Assets that plugins expose to Verse asset reflection, which otherwise reflects a plugin's whole content folder.
	 * Authored in the owning plugin's own Config/Game.ini:
	 *
	 *	[/Script/Solaris.SolarisGameSettings]
	 *	+ReflectionAllowlist=(AssetPath="/MyPlugin/my_asset.my_asset", MinUploadedAtFNVersion=4300)
	 *
	 * Every plugin contributes to this one shared section, so an entry belongs to the plugin named by the leading
	 * component of its asset path.
	 *
	 * An allowlist only narrows. A plugin with no entries reflects its whole content folder; a plugin with entries
	 * reflects only those.
	 *
	 * Gate an asset whose name is new to a Verse path that islands already compile against. A gated asset is still
	 * reflected, carrying an `@available` attribute that keeps it out of name resolution for islands uploaded before
	 * it existed, so its name cannot collide with one such an island already defines.
	 *
	 * A submodule the manifest introduces carries the lowest version among its assets, so one whose assets are all
	 * gated is hidden along with them. The plugin's own Verse path is never redeclared, so a path that already exists
	 * keeps whatever availability it was authored with.
	 *
	 * The plugin's descriptor also needs CanContainContent, CanContainVerse, EnableVerseAssetReflection and a
	 * VersePath.
	 */
	UPROPERTY(config)
	TArray<FSolarisAllowlistedAsset> ReflectionAllowlist;

	/// ReflectionAllowlist grouped by the plugin whose content holds each asset
	TMap<FString, TArray<FSolarisAllowlistedAsset>> ReflectionAllowlistMap;

	/// Gated entries only, so a lookup miss means an asset is always visible
	TMap<FSoftObjectPath, int32> AllowlistedAssetVersions;
};
