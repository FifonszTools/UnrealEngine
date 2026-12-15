// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "GameFeatureStateChangeObserver.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "SolarisGameFeatureObserver.generated.h"

class UGameFeatureData;

UCLASS()
class USolarisGameFeatureObserver : public UObject, public IGameFeatureStateChangeObserver
{
	GENERATED_BODY()
public:
	virtual void OnGameFeaturePreMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePreMountingContext& Context) override;
	virtual void OnGameFeaturePostMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePostMountingContext& Context) override;
	virtual void OnGameFeatureRegistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL) override;
	virtual void OnGameFeatureUnregistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL) override;
};

/**
 * Holds back the build of a game feature plugin's native Verse packages from when the plugin starts mounting until it
 * registers. Added before the game feature policy initializes, which is earlier than USolarisGameFeatureObserver, so that
 * it sees the plugins that mount during engine startup.
 */
UCLASS()
class USolarisVniGameFeatureObserver : public UObject, public IGameFeatureStateChangeObserver
{
	GENERATED_BODY()
public:
	virtual void OnGameFeaturePreMounting(const FString& PluginName, const FGameFeaturePluginIdentifier& PluginIdentifier, FGameFeaturePreMountingContext& Context) override;
	virtual void OnGameFeatureRegistering(const UGameFeatureData* GameFeatureData, const FString& PluginName, const FString& PluginURL) override;
};
