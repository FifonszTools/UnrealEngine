// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshNaniteData.h"

FStaticMeshNaniteData::FStaticMeshNaniteData() = default;
FStaticMeshNaniteData::~FStaticMeshNaniteData() = default;

bool FStaticMeshNaniteData::HasValidNaniteData() const
{
	return Resources.PageStreamingStates.Num() > 0;
}

bool FStaticMeshNaniteData::HasNaniteFallbackMesh() const
{
	checkf(HasValidNaniteData(), TEXT("Should only call HasNaniteFallbackMesh(...) if HasValidNaniteData() returns true."));
	return bHasNaniteFallbackMesh;
}

void FStaticMeshNaniteData::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const
{
	GetNaniteResourcesSizeEx(Resources, CumulativeResourceSize);
}
