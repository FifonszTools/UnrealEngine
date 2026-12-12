// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Engine/TextureDefines.h"

#define UE_API RENDERASSETS_API

class UTexture;

namespace UE::Textures
{

/**
 * Returns the sampler type that matches a texture's compression, color space, LOD group and virtual texturing, or Color
 * for a null texture. ForceNoVT returns the non-virtual sampler type for a virtual texture.
 */
UE_API EMaterialSamplerType GetSamplerTypeForTexture(const UTexture* Texture, bool ForceNoVT = false);

/**
 * Returns a hash of the texture state that affects the code generated for texture sample (texture type and derived sampler type).
 * Payload-only changes (source data, resolution, mips) do not affect it.
 */
UE_API uint64 GetTextureCompileRelevantStateHash(const UTexture* Texture);

} // namespace UE::Textures

#undef UE_API
