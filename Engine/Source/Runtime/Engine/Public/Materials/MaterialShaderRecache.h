// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API ENGINE_API

namespace UE::Materials
{

/**
 * Caches the rendering shaders of every loaded material or material instance, after a change that affects all of them: a
 * material quality level, a preview platform, a ray tracing mode, or rendering becoming available. Call both, materials first.
 */
class FMaterialShaderRecache
{
public:
	/**
	 * Caches every loaded material, the default materials first so the others can fall back to them while they compile.
	 * @param bUpdateProgressDialog		In the editor, shows the progress in a dialog.
	 * @param bCacheAllRemainingShaders	Also compiles the shaders no primitive needs yet.
	 */
	UE_API static void CacheAllMaterials(bool bUpdateProgressDialog = false, bool bCacheAllRemainingShaders = true);

	/**
	 * Refreshes the base properties every loaded material instance takes from its parent, and caches the shaders of those with a
	 * static permutation of their own. Same parameters as CacheAllMaterials.
	 */
	UE_API static void CacheAllMaterialInstances(bool bUpdateProgressDialog = false, bool bCacheAllRemainingShaders = true);
};

} // namespace UE::Materials

#undef UE_API
