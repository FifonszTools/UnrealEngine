// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nanite/NaniteEngineUtilities.h"

#include "Engine/SkeletalMesh.h"

namespace Nanite
{

#if WITH_EDITORONLY_DATA

bool IsFallbackPotentiallyReduced(USkeletalMesh* SkeletalMesh)
{
	const bool bIsNaniteEnabled = SkeletalMesh->IsNaniteEnabled();
	const bool bHasClothing = SkeletalMesh->GetMeshClothingAssets().Num() > 0;
	const bool bHasMorphTargets = SkeletalMesh->GetNumMorphTargets() > 0;
	const bool bIsAssembly = SkeletalMesh->IsNaniteAssembly();

	const bool bFallbackAllowed = bIsAssembly || (!bHasClothing && !bHasMorphTargets);
	return bIsNaniteEnabled && bFallbackAllowed && SkeletalMesh->NaniteSettings.IsFallbackPotentiallyReduced();
}

#endif

}

