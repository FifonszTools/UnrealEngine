// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Engine/TextureDefines.h"

class FArchive;
class ITargetPlatform;
class UTexture;
class UTexture2D;
class UTextureCube;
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
}

#endif // WITH_EDITOR
