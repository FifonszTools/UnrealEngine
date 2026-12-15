// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"

#define UE_API RENDERASSETS_API

namespace UE::StaticMesh
{

/**
 * The project's choice between per-platform and per-quality-level MinLOD for static meshes: the engine's
 * UseStaticMeshMinLODPerQualityLevels config setting. A cooked game reads it when it picks a mesh's MinLOD.
 *
 * The engine points this at its own config property while it is alive, so config reloads, hotfixes and edits to the
 * property are seen at once.
 */
class FStaticMeshMinLODSettings
{
public:
	/** True when the engine exists and its UseStaticMeshMinLODPerQualityLevels is set; false before the engine is created and after it is destroyed. */
	static UE_API bool UsePerQualityLevel();

	/** Called by the engine with its UseStaticMeshMinLODPerQualityLevels property when its properties are initialized. */
	static UE_API void SetPerQualityLevelSetting(const bool* InSetting);

	/** Called by the engine with the same property when it is destroyed: unsets the setting if it is still that property. */
	static UE_API void ClearPerQualityLevelSetting(const bool* InSetting);

private:
	static const bool* PerQualityLevelSetting;
};

} // namespace UE::StaticMesh

#undef UE_API
