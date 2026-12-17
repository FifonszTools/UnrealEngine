// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	LocalLightSceneProxy.h: Local light scene info definition.
=============================================================================*/

#pragma once

#include "Lights/LightSceneProxy.h"

class ULocalLightComponent;
struct FLocalLightSceneProxyDesc;

/** The parts of the point light scene info that aren't dependent on the light policy type. */
class FLocalLightSceneProxy : public FLightSceneProxy
{
public:

	/** The light radius. */
	float Radius;

	/** One over the light's radius. */
	float InvRadius;

	/** Clip box in light local space, as a fraction of the radius. -1 to 1 keeps the whole volume. */
	FVector3f ClipMin;
	FVector3f ClipMax;

	/** Initialization constructors. */
	FLocalLightSceneProxy(const ULocalLightComponent* Component);
	RENDERER_API FLocalLightSceneProxy(const FLocalLightSceneProxyDesc& LightDesc);

	//~Begin FLightSceneProxy Interface
	RENDERER_API virtual float GetMaxDrawDistance() const final override;
	RENDERER_API virtual float GetFadeRange() const final override;
	RENDERER_API virtual float GetShadowMaxDrawDistance() const final override;
	RENDERER_API virtual float GetRadius() const override;
	RENDERER_API virtual bool AffectsBounds(const FBoxSphereBounds& Bounds) const override;
	RENDERER_API virtual bool GetScissorRect(FIntRect& ScissorRect, const FSceneView& View, const FIntRect& ViewRect) const override;
	RENDERER_API virtual bool SetScissorRect(FRHICommandList& RHICmdList, const FSceneView& View, const FIntRect& ViewRect, FIntRect* OutScissorRect = nullptr) const override;
	RENDERER_API virtual FSphere GetBoundingSphere() const override;
	RENDERER_API virtual float GetEffectiveScreenRadius(const FViewMatrices& ShadowViewMatrices, const FIntPoint& CameraViewRectSize) const override;
	RENDERER_API virtual bool GetPerObjectProjectedShadowInitializer(const FBoxSphereBounds& SubjectBounds, class FPerObjectProjectedShadowInitializer& OutInitializer) const override;
	RENDERER_API virtual bool IsLocalLight() const override;
	RENDERER_API void GetClipParameters(FVector3f& OutClipAmountMax, FVector3f& OutClipAmountMin, FVector3f& OutRotationQuatXYZ) const;
	//~End FLightSceneProxy Interface

	/** Updates the light scene info's radius from the component. */
	RENDERER_API void UpdateRadius(float ComponentRadius);

	/** Updates the clip box from the component. Clamps to [-1, 1] and keeps Min at or below Max. */
	RENDERER_API void UpdateClipRanges(const FVector3f& ComponentClipMin, const FVector3f& ComponentClipMax);

	virtual FVector GetPerObjectProjectedShadowProjectionPoint(const FBoxSphereBounds& SubjectBounds) const;

protected:

	float MaxDrawDistance;
	float FadeRange;
	float ShadowMaxDrawDistance;
	float InverseExposureBlend;
};