// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "HAL/Platform.h"

#define UE_API MESHBUILD_API

// Post-transform cache optimization of mesh index buffers. The algorithm is chosen by r.TriangleOrderOptimization,
// which this module registers: 0 NvTriStrip, 1 Forsyth (default), 2 none. The order is part of the built mesh and of
// its derived data key (StaticMeshDerivedDataKey.cpp and GetBuildVersionString).
namespace BuildOptimizationThirdParty
{
	UE_API void CacheOptimizeIndexBuffer(TArray<uint16>& Indices);
	UE_API void CacheOptimizeIndexBuffer(TArray<uint32>& Indices);
}

namespace UE::MeshBuild
{
	/** The current r.TriangleOrderOptimization: 0 NvTriStrip, 1 Forsyth (default), 2 none, other values unknown. */
	UE_API int32 GetTriangleOrderOptimization();
}

#undef UE_API
