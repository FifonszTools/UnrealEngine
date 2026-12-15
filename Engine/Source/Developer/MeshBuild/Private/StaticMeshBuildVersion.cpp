// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "StaticMeshBuildVersion.h"

#include "IndexBufferOptimization.h"

// The version string is a GUID. If you make a change to mesh utilities that
// causes meshes to be rebuilt you MUST generate a new GUID and replace this
// string with it.

#define MESH_UTILITIES_VER TEXT("228332BAE0224DD294E232B87D83948F")

namespace UE::MeshBuild
{
	FString GetBuildVersionString(const FString& ReductionVersion)
	{
		const int32 TriangleOrderOptimization = GetTriangleOrderOptimization();

		const bool bDisableTriangleOrderOptimization = (TriangleOrderOptimization == 2);

		const bool bUsingNvTriStrip = !bDisableTriangleOrderOptimization && (TriangleOrderOptimization == 0);

		return FString::Printf(
			TEXT("%s%s%s"),
			MESH_UTILITIES_VER,
			*ReductionVersion,
			bUsingNvTriStrip ? TEXT("_NvTriStrip") : TEXT("")
			);
	}
}

#undef MESH_UTILITIES_VER
