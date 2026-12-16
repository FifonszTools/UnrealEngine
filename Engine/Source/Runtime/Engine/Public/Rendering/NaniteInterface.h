// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RenderResource.h"

namespace Nanite
{

struct FResources;

extern ENGINE_API int32 GEnableNaniteMaterialOverrides;

enum class ERayTracingMode : uint8
{
	Fallback = 0u,
	StreamOut = 1u,
	CLAS = 2u,
};

ENGINE_API ERayTracingMode GetRayTracingMode();

/** Whether Nanite skinned meshes are ray traced from their Nanite data rather than from a fallback mesh. */
ENGINE_API bool UsesNaniteRayTracingForSkinnedMeshes();

ENGINE_API bool GetSupportsCustomDepthRendering();

}