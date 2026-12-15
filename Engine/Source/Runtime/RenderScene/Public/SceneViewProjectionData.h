// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/IntRect.h"
#include "Math/Matrix.h"
#include "Math/TranslationMatrix.h"
#include "Math/Vector.h"

#define UE_API RENDERSCENE_API

// Projection data for a FSceneView
struct FSceneViewProjectionData
{
	/** The view origin. */
	FVector ViewOrigin = FVector::ZeroVector;

	/** Rotation matrix transforming from world space to view space. */
	FMatrix ViewRotationMatrix = FMatrix::Identity;

	/** UE projection matrix projects such that clip space Z=1 is the near plane, and Z=0 is the infinite far plane. */
	FMatrix ProjectionMatrix = FMatrix::Identity;

	//The unconstrained (no aspect ratio bars applied) view rectangle (also unscaled)
	FIntRect ViewRect = FIntRect(0,0,0,0);

	//The vector (including distance) from the camera to it's viewtarget, if set. Primarily only used for Ortho views.
	FVector CameraToViewTarget = FVector::ZeroVector;

protected:
	// The constrained view rectangle (identical to UnconstrainedUnscaledViewRect if aspect ratio is not constrained)
	FIntRect ConstrainedViewRect = FIntRect(0,0,0,0);

public:
	void SetViewRectangle(const FIntRect& InViewRect)
	{
		ViewRect = InViewRect;
		ConstrainedViewRect = InViewRect;
	}

	void SetConstrainedViewRectangle(const FIntRect& InViewRect)
	{
		ConstrainedViewRect = InViewRect;
	}

	bool IsValidViewRectangle() const
	{
		return (ConstrainedViewRect.Min.X >= 0) &&
			(ConstrainedViewRect.Min.Y >= 0) &&
			(ConstrainedViewRect.Width() > 0) &&
			(ConstrainedViewRect.Height() > 0);
	}

	bool IsPerspectiveProjection() const
	{
		return ProjectionMatrix.M[3][3] < 1.0f;
	}

	const FIntRect& GetViewRect() const { return ViewRect; }
	const FIntRect& GetConstrainedViewRect() const { return ConstrainedViewRect; }

	FMatrix ComputeViewProjectionMatrix() const
	{
		return FTranslationMatrix(-ViewOrigin) * ViewRotationMatrix * ProjectionMatrix;
	}

	//Function for retrieving the NearPlane from the existing projection matrix
	static float GetNearPlaneFromProjectionMatrix(const FMatrix& ProjectionMatrix)
	{
		if (ProjectionMatrix.M[3][3] < 1.0f)
		{
			// Infinite projection with reversed Z.
			return static_cast<float>(ProjectionMatrix.M[3][2]);
		}
		else
		{
			// Ortho projection with reversed Z.
			return static_cast<float>((1.0f - ProjectionMatrix.M[3][2]) / (ProjectionMatrix.M[2][2] == 0.0f ? UE_DELTA : ProjectionMatrix.M[2][2]));
		}
	}

	float GetNearPlaneFromProjectionMatrix() const
	{
		return GetNearPlaneFromProjectionMatrix(ProjectionMatrix);
	}

	// Function for correcting Ortho camera near plane locations to avoid artifacts behind camera view origin
	static UE_API bool UpdateOrthoPlanes(FSceneViewProjectionData* InOutProjectionData, float& NearPlane, float& FarPlane, float HalfOrthoWidth, bool bUseCameraHeightAsViewTarget);
	inline bool UpdateOrthoPlanes(float& NearPlane, float& FarPlane, float HalfOrthoWidth, bool bUseCameraHeightAsViewTarget)
	{
		return UpdateOrthoPlanes(this, NearPlane, FarPlane, HalfOrthoWidth, bUseCameraHeightAsViewTarget);
	}
	UE_API bool UpdateOrthoPlanes(bool bUseCameraHeightAsViewTarget);
};

#undef UE_API
