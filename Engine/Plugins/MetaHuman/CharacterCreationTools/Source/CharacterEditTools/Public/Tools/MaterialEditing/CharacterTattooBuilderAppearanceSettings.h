// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/SoftObjectPtr.h"
#include "CharacterTattooBuilderAppearanceSettings.generated.h"

class UCharacterTattooBuilderConfig;

/**
 * The tattoo builder an appearance uses. Where the tattoo maps go, per surface, is configured by the tattoo builder
 * mapping (UCharacterMaterialEditTattooBuilderMappings).
 */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderAppearanceSettings
{
	GENERATED_BODY()

	/**
	 * The tool's config: its surfaces, presets, limits, quality, viewport and input settings. Required for an appearance that uses
	 * the tattoo builder (UCharacterMaterialAppearance::IsDataValid reports it missing).
	 */
	UPROPERTY(EditAnywhere, Category = "Tattoo Builder")
	TSoftObjectPtr<UCharacterTattooBuilderConfig> Config;

	/** Config, loaded; null when it is unset or fails to load. */
	CHARACTEREDITTOOLS_API UCharacterTattooBuilderConfig* LoadConfig() const;

	bool operator==(const FCharacterTattooBuilderAppearanceSettings& InOther) const = default;
};
