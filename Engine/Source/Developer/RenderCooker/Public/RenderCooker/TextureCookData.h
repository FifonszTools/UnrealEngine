// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/Texture.h"

#include "TextureCookData.generated.h"

#define UE_API RENDERCOOKER_API

struct FTexturePlatformData;

#if WITH_EDITOR

/** Cook-time state of a texture: the platform data it builds for the platforms it cooks for. */
UPARTIAL(UTexture)
struct FTextureCookData
{
	GENERATED_BODY()

	/** The platform data built for cooking, by derived data key. Only textures with running platform data use it. */
	TMap<FString, FTexturePlatformData*> CookedPlatformData;
};

namespace UE::TextureCook
{
	/** The platform data Texture builds for cooking, by derived data key, or null if the texture has no platform data. */
	UE_API TMap<FString, FTexturePlatformData*>* GetCookedPlatformData(UTexture& Texture);
	UE_API const TMap<FString, FTexturePlatformData*>* GetCookedPlatformData(const UTexture& Texture);
}

#endif // WITH_EDITOR

#undef UE_API
