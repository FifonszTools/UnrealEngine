// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/UnrealString.h"

#define UE_API MESHBUILD_API

namespace UE::MeshBuild
{
	/**
	 * The static mesh build version: part of every static mesh derived data key (IEditorMeshBuilderProvider::AppendToDDCKey).
	 * Made of the build's version GUID, ReductionVersion (the static mesh reduction's version, empty when there is none)
	 * and "_NvTriStrip" when r.TriangleOrderOptimization selects NvTriStrip.
	 */
	UE_API FString GetBuildVersionString(const FString& ReductionVersion);
}

#undef UE_API
