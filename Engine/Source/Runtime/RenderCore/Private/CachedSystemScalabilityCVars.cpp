// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CachedSystemScalabilityCVars.h"
#include "MaterialQualityLevel.h"
#include "ScalabilityCVarCache.h"

static FCachedSystemScalabilityCVars GCachedScalabilityCVars;

const FCachedSystemScalabilityCVars& GetCachedScalabilityCVars()
{
	checkf(GCachedScalabilityCVars.bInitialized, TEXT("The scalability console variables were read before they were first cached (rendering started before engine init finished?)."));
	return GCachedScalabilityCVars;
}

bool AreCachedScalabilityCVarsInitialized()
{
	return GCachedScalabilityCVars.bInitialized;
}

FCachedSystemScalabilityCVars& GetMutableCachedScalabilityCVars()
{
	return GCachedScalabilityCVars;
}

FCachedSystemScalabilityCVars::FCachedSystemScalabilityCVars()
	: bInitialized(false)
	, DetailMode(-1)
	, CookOutUnusedDetailModeComponents(0)
	, MaterialQualityLevel(EMaterialQualityLevel::Num)
	, MaxShadowResolution(-1)
	, MaxCSMShadowResolution(-1)
	, ViewDistanceScale(-1)
	, ViewDistanceScaleSquared(-1)
	, StaticMeshLODDistanceScale(1.0f)
	, SkeletalMeshOverlayDistanceScale(1.0f)
	, MaxAnisotropy(-1)
{
}

bool FCachedSystemScalabilityCVars::operator==(const FCachedSystemScalabilityCVars& Other) const
{
	return DetailMode == Other.DetailMode &&
		MaterialQualityLevel == Other.MaterialQualityLevel &&
		MaxShadowResolution == Other.MaxShadowResolution &&
		MaxCSMShadowResolution == Other.MaxCSMShadowResolution &&
		ViewDistanceScale == Other.ViewDistanceScale &&
		ViewDistanceScaleSquared == Other.ViewDistanceScaleSquared &&
		StaticMeshLODDistanceScale == Other.StaticMeshLODDistanceScale &&
		SkeletalMeshOverlayDistanceScale == Other.SkeletalMeshOverlayDistanceScale;
}
