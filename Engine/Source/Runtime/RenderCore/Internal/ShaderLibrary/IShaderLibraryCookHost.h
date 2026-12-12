// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RHIShaderPlatform.h"
#include "ShaderMapAssetAssociation.h"

#define UE_API RENDERCORE_API

#if WITH_EDITOR

class FArchive;
class FShaderMapResourceCode;
struct FStableShaderKeyAndValue;
namespace UE::Cook { class ICookArtifactView; }

namespace UE::ShaderLibrary
{

/**
 * Receives the shader code and stable keys that cook saves produce. RenderCooker registers it while a cook stores shaders
 * in shader code libraries. Shader map serialization in RenderCore, and the material, Niagara and global shader cook paths,
 * call it through GetShaderLibraryCookHost(). The default host answers that no shader library is being cooked.
 */
class IShaderLibraryCookHost
{
public:
	/** Does the cook store shader code in shader code libraries rather than inline in the packages that use it? */
	virtual bool IsShaderLibraryEnabled() const = 0;

	/** Does the platform record stable shader keys? SP_NumPlatforms asks whether any cooked platform does. */
	virtual bool NeedsShaderStableKeys(EShaderPlatform ShaderPlatform) const = 0;

	virtual void AddShaderStableKeyValue(EShaderPlatform ShaderPlatform, FStableShaderKeyAndValue& StableKeyValue) = 0;

	/**
	 * Adds the code of a shader map that a cook save writes as shared code. Ar is the save archive: its cook context
	 * decides whether the save captures the map for the package it writes.
	 * @return false if the code was not stored
	 */
	virtual bool AddShaderCode(EShaderPlatform ShaderPlatform, const FShaderMapResourceCode* Code,
		const FShaderMapAssetPaths& AssociatedAssets, FArchive& Ar) = 0;

protected:
	~IShaderLibraryCookHost() = default;
};

/** Registers the host; null restores the default host. */
UE_API void SetShaderLibraryCookHost(IShaderLibraryCookHost* Host);
UE_API IShaderLibraryCookHost& GetShaderLibraryCookHost();

/**
 * Starts the shader library collection a cook runs with, which has no runtime shader platform, and makes the shader library
 * file helpers read and write through the cook's artifact view. FShaderCodeLibrary::IsEnabled() is true until
 * EndShaderLibraryCookCollection().
 */
UE_API void BeginShaderLibraryCookCollection(UE::Cook::ICookArtifactView* CookArtifactReader);
UE_API void EndShaderLibraryCookCollection();

} // namespace UE::ShaderLibrary

#endif // WITH_EDITOR

#undef UE_API
