// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/NameTypes.h"

#define UE_API RENDERCOOKER_API

class ITargetPlatformControls;
class ITargetPlatformSettings;
class UTexture;
class UTextureLODSettings;

// The target platform only answers these WITH_ENGINE; programs get defaults until it answers them everywhere.
namespace UE::TargetPlatformQueries
{

// Without Engine, the texture groups of the platform's cooking device profile.
UE_API const UTextureLODSettings& GetLODSettings(const ITargetPlatformSettings& Settings);
UE_API void GetTextureFormats(const ITargetPlatformControls& Controls, const UTexture* Texture, TArray<TArray<FName>>& OutFormats);
UE_API bool SupportsLQCompressionTextureFormat(const ITargetPlatformControls& Controls);
UE_API void GetTextureSizeLimits(const ITargetPlatformControls& Controls, uint64& OutMaxSurfaceBytes, uint64& OutMaxPackageBytes);
UE_API FName FinalizeVirtualTextureLayerFormat(const ITargetPlatformControls& Controls, FName Format);
UE_API bool AllowAudioVisualData(const ITargetPlatformControls& Controls);

} // UE::TargetPlatformQueries

#undef UE_API
