// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "CoreTypes.h"

#define UE_API MESHBUILD_API

struct FMeshNaniteSettings;

namespace Nanite
{
	UE_API void CorrectFallbackSettings(FMeshNaniteSettings& NaniteSettings, int32 NumTris, bool bIsAssembly, bool bIsRayTracing);
	UE_API void InheritAssemblySettings(FMeshNaniteSettings& PartMeshSettings, const FMeshNaniteSettings& AssemblyMeshSettings);
}

#undef UE_API
