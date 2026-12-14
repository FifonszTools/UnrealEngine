// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Engine/TextureDefines.h"
#include "UObject/NameTypes.h"

// Exported for the RenderCooker tests only
#define UE_API RENDERCOOKER_API

class FArchive;
class ITargetPlatform;
class UTexture;
class UTexture2D;
class UTextureCube;
class UTextureLODSettings;
struct FTextureCookedMipLayout;
struct FTexturePlatformData;

namespace UE::Cook
{
	enum class ECookEvent : uint32;
	class FCookEventContext;
}

#if WITH_EDITOR

// The cook code that runtime texture classes reach through ITextureBuildHost.
namespace UE::TextureCook
{
	/**
	 * Lays out the built mips of PlatformData for Ar, which saves Texture cooked for Ar's cooking target: the mips the
	 * platform's LOD bias drops, the ones that stream and the optional ones. Adds the texture's cook tags.
	 * Returns false if Ar has no cooking target.
	 */
	bool LayOutCookedMips(UTexture& Texture, const FTexturePlatformData& PlatformData, FArchive& Ar, bool bStreamable, FTextureCookedMipLayout& OutLayout);

	/** Adds the cook dependencies of a 2D texture on the texture groups of the platform it cooks for. */
	void Texture2DOnCookEvent(UTexture2D& Texture, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext);

	/** Returns true if it settled the cook event, which the base classes of the cube then don't see. */
	bool TextureCubeOnCookEvent(UTextureCube& Texture, UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext);
	bool TextureCubeNeedsLoadForTargetPlatform(const UTextureCube& Texture, const ITargetPlatform& TargetPlatform);

	/** The lowest texture quality level, 0 (low) to 3 (epic), whose sizes of the group take the mip on the platform, or INDEX_NONE. */
	int32 GetMipQualityLevel(const ITargetPlatform& TargetPlatform, TextureGroup LODGroup, int32 MipSizeX, int32 MipSizeY);

	/**
	 * The mip generation settings of a texture for a build with the LOD settings: the texture's own or its group's, and the
	 * sharpening, kernel size and filtering they imply.
	 */
	UE_API void GetMipGenSettings(const UTextureLODSettings& Settings, const UTexture& Texture, TextureMipGenSettings& OutMipGenSettings, float& OutSharpen, uint32& OutKernelSize, bool& bOutDownsampleWithAverage, bool& bOutSharpenWithoutColorShift, bool& bOutBorderColorBlack);

	/** The downscale factor and options of a texture for a build with the LOD settings for the platform: the texture's own or its group's. */
	UE_API void GetDownscaleOptions(const UTextureLODSettings& Settings, const UTexture& Texture, FName IniPlatformName, float& OutDownscale, ETextureDownscaleOptions& OutDownscaleOptions);
}

#endif // WITH_EDITOR

#undef UE_API
