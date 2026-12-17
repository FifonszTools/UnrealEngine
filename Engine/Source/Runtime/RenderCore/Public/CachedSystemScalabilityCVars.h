// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#define UE_API RENDERCORE_API

namespace EMaterialQualityLevel { enum Type : uint8; }

/**
 * Cache some of the scalability CVars to avoid some virtual function calls (no longer the case with the new console variable system, but we only have 1 render thread)
 * and to detect changes and act accordingly if needed.
 * read by rendering thread[s], written by main thread, uses FlushRenderingCommands() to avoid conflict
 */
struct FCachedSystemScalabilityCVars
{
	bool bInitialized;
	int32 DetailMode;
	int32 CookOutUnusedDetailModeComponents;
	EMaterialQualityLevel::Type MaterialQualityLevel;
	int32 MaxShadowResolution;
	int32 MaxCSMShadowResolution;
	float ViewDistanceScale;
	float ViewDistanceScaleSquared;
	int32 FieldOfViewAffectsHLOD;
	float StaticMeshLODDistanceScale;
	float SkeletalMeshOverlayDistanceScale;

	float CalculateFieldOfViewDistanceScale(const float FieldOfView) const
	{
		if (!FMath::IsNearlyEqual(FieldOfViewMaxAngleScale, FieldOfViewMinAngleScale))
		{
			float ClampedFoV = FMath::Clamp(FieldOfView, FieldOfViewMinAngle, FieldOfViewMaxAngle);
			ClampedFoV = (ClampedFoV - FieldOfViewMinAngle) / (FieldOfViewMaxAngle - FieldOfViewMinAngle);
			return FMath::Lerp<float>(FieldOfViewMinAngleScale, FieldOfViewMaxAngleScale, ClampedFoV);
		}

		return FieldOfViewMaxAngleScale;
	}

	UE_API FCachedSystemScalabilityCVars();

	UE_API bool operator==(const FCachedSystemScalabilityCVars& Other) const;

protected:
	// This isn't public as it's only used to detect the change. Use ComputeAnisotropyRT()
	int32 MaxAnisotropy;

	// Scaling view distance with active camera field of view
	float FieldOfViewMinAngle;
	float FieldOfViewMinAngleScale;
	float FieldOfViewMaxAngle;
	float FieldOfViewMaxAngleScale;

	friend void ScalabilityCVarsSinkCallback();
};

UE_API const FCachedSystemScalabilityCVars& GetCachedScalabilityCVars();

/**
 * True once the scalability settings sink has filled the cache. A process that never applies scalability settings,
 * such as one without Engine, never fills it, and GetCachedScalabilityCVars() asserts there.
 */
UE_API bool AreCachedScalabilityCVarsInitialized();

#undef UE_API
