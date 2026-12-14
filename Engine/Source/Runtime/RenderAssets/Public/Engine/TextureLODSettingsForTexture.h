// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Engine/TextureDefines.h"

#define UE_API RENDERASSETS_API

class UTexture;
class UTextureLODSettings;

/**
 * The parts of UTextureLODSettings that need a UTexture at runtime. They are free functions so that UTextureLODSettings
 * itself does not depend on UTexture. The cook-only ones are in RenderCooker (UE::TextureCook).
 */
namespace UE::TextureLODSettings
{
	/**
	 * Calculates and returns the LOD bias of a texture based on its LOD group, LOD bias and minimum/maximum size.
	 *
	 * @param	Settings			LOD settings to calculate the LOD bias with.
	 * @param	Texture				Texture object to calculate LOD bias for, must not be null.
	 * @param	bIncCinematicMips	If true, cinematic mips will also be included in consideration
	 * @return	LOD bias
	 */
	UE_API int32 CalculateLODBias(const UTextureLODSettings& Settings, const UTexture* Texture, bool bIncCinematicMips = true);

	/**
	 * Returns the filter state that should be used for the passed in texture, taking
	 * into account other system settings.
	 *
	 * @param	Settings	LOD settings that hold the filter of the texture's LOD group.
	 * @param	Texture		Texture to retrieve filter state for, must not be null
	 * @return	Filter sampler state for passed in texture
	 */
	UE_API ETextureSamplerFilter GetSamplerFilter(const UTextureLODSettings& Settings, const UTexture* Texture);

	/**
	 * Returns the mip load options of a texture.
	 *
	 * @param	Settings	LOD settings that hold the mip load options of the texture's LOD group.
	 * @param	Texture		Texture to retrieve the mip load option, must not be null
	 * @return	The mip load option
	 */
	UE_API ETextureMipLoadOptions GetMipLoadOptions(const UTextureLODSettings& Settings, const UTexture* Texture);
}

#undef UE_API
