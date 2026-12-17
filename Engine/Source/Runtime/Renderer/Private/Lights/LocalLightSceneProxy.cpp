// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	LocalLightSceneProxy.cpp: Local light scene info implementation.
=============================================================================*/

#include "Lights/LocalLightSceneProxy.h"
#include "LocalLightSceneProxyDesc.h"
#include "Components/LocalLightComponent.h"
#include "Math/InverseRotationMatrix.h"
#include "Math/Quat.h"
#include "SceneManagement.h"
#include "SceneView.h"

/** Initialization constructor. */
FLocalLightSceneProxy::FLocalLightSceneProxy(const ULocalLightComponent* Component)
	: FLocalLightSceneProxy(ULocalLightComponent::BuildSceneProxyDesc(*Component))
{
}

FLocalLightSceneProxy::FLocalLightSceneProxy(const FLocalLightSceneProxyDesc& LightDesc)
	: FLightSceneProxy(LightDesc)
	, MaxDrawDistance(LightDesc.MaxDrawDistance)
	, FadeRange(LightDesc.MaxDistanceFadeRange)
	, ShadowMaxDrawDistance(LightDesc.ShadowMaxDrawDistance)
	, InverseExposureBlend(LightDesc.InverseExposureBlend)
{
	UpdateRadius(LightDesc.AttenuationRadius);
	UpdateClipRanges(LightDesc.ClipMin, LightDesc.ClipMax);
}

float FLocalLightSceneProxy::GetMaxDrawDistance() const
{
	return MaxDrawDistance;
}

float FLocalLightSceneProxy::GetFadeRange() const
{
	return FadeRange;
}

float FLocalLightSceneProxy::GetShadowMaxDrawDistance() const
{
	return ShadowMaxDrawDistance;
}

/** @return radius of the light or 0 if no radius */
float FLocalLightSceneProxy::GetRadius() const
{
	return Radius;
}

bool FLocalLightSceneProxy::AffectsBounds(const FBoxSphereBounds& Bounds) const
{
	if ((Bounds.Origin - GetLightToWorld().GetOrigin()).SizeSquared() > FMath::Square(Radius + Bounds.SphereRadius))
	{
		return false;
	}

	if (!FLightSceneProxy::AffectsBounds(Bounds))
	{
		return false;
	}

	return true;
}

bool FLocalLightSceneProxy::GetScissorRect(FIntRect& ScissorRect, const FSceneView& View, const FIntRect& ViewRect) const
{
	ScissorRect = ViewRect;
	return FMath::ComputeProjectedSphereScissorRect(ScissorRect, GetLightToWorld().GetOrigin(), Radius, View.ViewMatrices.GetViewOrigin(), View.ViewMatrices.GetWorldToView(), View.ViewMatrices.GetViewToClip()) == 1;
}

bool FLocalLightSceneProxy::SetScissorRect(FRHICommandList& RHICmdList, const FSceneView& View, const FIntRect& ViewRect, FIntRect* OutScissorRect) const
{
	FIntRect ScissorRect;

	if (GetScissorRect(ScissorRect, View, ViewRect))
	{
		RHICmdList.SetScissorRect(true, ScissorRect.Min.X, ScissorRect.Min.Y, ScissorRect.Max.X, ScissorRect.Max.Y);
		if (OutScissorRect)
		{
			*OutScissorRect = ScissorRect;
		}
		return true;
	}
	else
	{
		RHICmdList.SetScissorRect(false, 0, 0, 0, 0);
		return false;
	}
}

FSphere FLocalLightSceneProxy::GetBoundingSphere() const
{
	return FSphere(GetPosition(), GetRadius());
}

float FLocalLightSceneProxy::GetEffectiveScreenRadius(const FViewMatrices& ShadowViewMatrices, const FIntPoint& CameraViewRectSize) const
{
	const FVector2D& ProjectionScale = ShadowViewMatrices.GetProjectionScale();
	const float ScreenScale = FMath::Max(CameraViewRectSize.X * 0.5f * ProjectionScale.X, CameraViewRectSize.Y * 0.5f * ProjectionScale.Y);

	const float LightDistance = (GetOrigin() - ShadowViewMatrices.GetViewOrigin()).Size();
	return ScreenScale * GetRadius() / FMath::Max(LightDistance, 1.0f);
}

FVector FLocalLightSceneProxy::GetPerObjectProjectedShadowProjectionPoint(const FBoxSphereBounds& SubjectBounds) const
{
	return GetOrigin();
}

bool FLocalLightSceneProxy::GetPerObjectProjectedShadowInitializer(const FBoxSphereBounds& SubjectBounds, class FPerObjectProjectedShadowInitializer& OutInitializer) const
{
	// Use a perspective projection looking at the primitive from the light position.
	FVector LightPosition = GetPerObjectProjectedShadowProjectionPoint(SubjectBounds);
	FVector LightVector = SubjectBounds.Origin - LightPosition;
	float LightDistance = LightVector.Size();
	float SilhouetteRadius = 1.0f;
	const float SubjectRadius = SubjectBounds.BoxExtent.Size();
	const float ShadowRadiusMultiplier = 1.1f;

	if (LightDistance > SubjectRadius)
	{
		SilhouetteRadius = FMath::Min(SubjectRadius * FMath::InvSqrt((LightDistance - SubjectRadius) * (LightDistance + SubjectRadius)), 1.0f);
	}

	if (LightDistance <= SubjectRadius * ShadowRadiusMultiplier)
	{
		// Make the primitive fit in a single < 90 degree FOV projection.
		LightVector = SubjectRadius * LightVector.GetSafeNormal() * ShadowRadiusMultiplier;
		LightPosition = (SubjectBounds.Origin - LightVector);
		LightDistance = SubjectRadius * ShadowRadiusMultiplier;
		SilhouetteRadius = 1.0f;
	}

	OutInitializer.PreShadowTranslation = -LightPosition;
	OutInitializer.WorldToLight = FInverseRotationMatrix((LightVector / LightDistance).Rotation());
	OutInitializer.Scales = FVector2D(1.0f / SilhouetteRadius, 1.0f / SilhouetteRadius);
	OutInitializer.SubjectBounds = FBoxSphereBounds(SubjectBounds.Origin - LightPosition, SubjectBounds.BoxExtent, SubjectBounds.SphereRadius);
	OutInitializer.WAxis = FVector4(0, 0, 1, 0);
	OutInitializer.MinLightW = 0.1f;
	OutInitializer.MaxDistanceToCastInLightW = Radius;
	return true;
}

/** Updates the light scene info's radius from the component. */
void FLocalLightSceneProxy::UpdateRadius(float ComponentRadius)
{
	Radius = ComponentRadius;

	// Min to avoid div by 0 (NaN in InvRadius)
	InvRadius = 1.0f / FMath::Max(0.00001f, ComponentRadius);
}

void FLocalLightSceneProxy::UpdateClipRanges(const FVector3f& ComponentClipMin, const FVector3f& ComponentClipMax)
{
	const FVector3f Lo(-1.0f, -1.0f, -1.0f);
	const FVector3f Hi(1.0f, 1.0f, 1.0f);

	ClipMax = ComponentClipMax.BoundToBox(Lo, Hi);
	ClipMin = ComponentClipMin.BoundToBox(Lo, ClipMax);
}

void FLocalLightSceneProxy::GetClipParameters(FVector3f& OutClipAmountMax, FVector3f& OutClipAmountMin, FVector3f& OutRotationQuatXYZ) const
{
	OutClipAmountMax = FVector3f(1.0f, 1.0f, 1.0f) - ClipMax;
	OutClipAmountMin = ClipMin + FVector3f(1.0f, 1.0f, 1.0f);

	// Store XYZ and reconstruct a non-negative W in the shader.
	FQuat4f Rotation = FMatrix44f(GetLightToWorld()).ToQuat();
	Rotation.Normalize();
	OutRotationQuatXYZ = FVector3f(Rotation.X, Rotation.Y, Rotation.Z) * (Rotation.W < 0.0f ? -1.0f : 1.0f);
}

bool FLocalLightSceneProxy::IsLocalLight() const
{
	return true;
}
