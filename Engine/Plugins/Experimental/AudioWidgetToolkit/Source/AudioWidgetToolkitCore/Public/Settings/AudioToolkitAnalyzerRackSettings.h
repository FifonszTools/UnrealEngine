// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "AudioToolkitAnalyzerRackSettings.generated.h"

// What an analyzer rack's host saves: the docking layout and each unit's settings.
// The host keeps it wherever it saves (a config property, a save game) and hands it back when it builds the rack.
// One value holds the layout of one set of fed unit types, so a host whose providers feed different sets keeps one per set.
USTRUCT()
struct FAudioToolkitAnalyzerRackSettings
{
	GENERATED_BODY()

	// The docking layout as FTabManager::FLayout::ToString writes it; empty for the default layout.
	UPROPERTY(SaveGame)
	FString Layout;

	// Each unit type's settings, as its unit's GetSettingsText wrote them, by unit type name.
	UPROPERTY(SaveGame)
	TMap<FName, FString> UnitSettings;
};
