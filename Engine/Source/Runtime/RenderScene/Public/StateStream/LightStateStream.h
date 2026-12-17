// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EntityStateStream.h"
#include "LightComponentId.h"

class FStaticShadowDepthMap;
class FStaticShadowDepthMapData;
class FLightSceneProxy;
class FMaterialRenderProxy;

/**
 * The light state stream: its entities and the components the light producers publish on them.
 * Each component carries what FLightSceneExtension writes onto the light's proxy when the component changes.
 */
namespace UE::StateStream::Light
{
	/** A scene light: the renderer adds it to the scene when it consumes the entity. */
	struct FEntity
	{
		FLightComponentId LightComponentId;

		DECLARE_ENTITY_REGISTERED_NAME(LightEntity);
	};

#if WITH_EDITOR
	/**
	 * An editor stationary light that is hidden: not a scene light, no proxy. Carries only FStaticShadowDepthMapComponent, so its depth map
	 * leaves the preview build data GPU Lightmass points it at and frees.
	 */
	struct FInvisibleEntity
	{
		FLightComponentId LightComponentId;

		DECLARE_ENTITY_REGISTERED_NAME(InvisibleLightEntity);
	};
#endif // WITH_EDITOR

	/** The proxy the producer built; the scene owns it once the renderer consumes the entity. */
	struct FProxyComponent
	{
		FLightSceneProxy* SceneProxy = nullptr;
	};

	struct FTransformComponent
	{
		/** Rigid: no scale, as ToQuat consumers require unit axes. */
		FMatrix LightToWorld = FMatrix::Identity;

		/** w=0 for directional lights, w=1 for local lights. */
		FVector4 Position = FVector4(0, 0, 0, 1);

		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(LightToWorld, Position);
	};

	struct FColorComponent
	{
		/** Pre-multiplied light color. */
		FLinearColor Color = FLinearColor::Black;

		/** Scale for indirect lighting from this light. When 0, indirect lighting is disabled. */
		float IndirectLightingScale = 1.0f;

		/** Scales this light's intensity for volumetric scattering. */
		float VolumetricScatteringIntensity = 0.0f;

		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(Color, IndirectLightingScale, VolumetricScatteringIntensity);
	};

	/** The directional light properties its setters change on a live light; every write carries all of them. */
	struct FDirectionalComponent
	{
		/** Whether to occlude fog and atmosphere inscattering with screenspace blurred occlusion from this light. */
		bool bEnableLightShaftOcclusion = false;

		/** Normalized. Can be used to make light shafts come from somewhere other than the light's actual direction. */
		FVector LightShaftOverrideDirection = FVector::ZeroVector;

		/** In degrees. */
		float LightSourceAngle = 0.0f;

		/** In degrees. */
		float LightSourceSoftAngle = 0.0f;

		float ShadowSourceAngleFactor = 1.0f;

		// Not LightShaftOverrideDirection: a direction lerped between opposite values passes through zero, which means no override.
		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(LightSourceAngle, LightSourceSoftAngle, ShadowSourceAngleFactor);
	};

	struct FAtmosphereComponent
	{
		/** Color scale of the atmosphere sun disk. */
		FLinearColor AtmosphereSunDiskColorScale = FLinearColor::White;
	};

	/** A local light's attenuation radius. */
	struct FRadiusComponent
	{
		float Radius = 0.0f;

		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(Radius);
	};

	/** A local light's clip box. */
	struct FLocalComponent
	{
		/** In light local space, as a fraction of the attenuation radius. -1 to 1 keeps the whole volume. */
		FVector3f ClipMin = FVector3f(-1.0f, -1.0f, -1.0f);
		FVector3f ClipMax = FVector3f(1.0f, 1.0f, 1.0f);
	};

	struct FTransmissionComponent
	{
		/** Whether the light casts dynamic shadows: transmission needs them, except on mobile where it is off with shadows. */
		bool bCastShadows = false;

		/** Whether light transmits through surfaces with subsurface scattering profiles. Requires the light to be movable. */
		bool bTransmission = false;
	};

	struct FFunctionComponent
	{
		/** Null when the light has no light function material. */
		FMaterialRenderProxy* MaterialProxy = nullptr;
	};

	struct FSelectionComponent
	{
		/** Whether the light or its owner is selected in the editor. */
		bool bIsSelected = false;
	};

	/**
	 * The depth map a stationary light shadows translucency with, and the build data to upload into it.
	 * The map is the component's and outlives the light's entities; the renderer uploads into it before it adds a visible light.
	 */
	struct FStaticShadowDepthMapComponent
	{
		FStaticShadowDepthMap* DepthMap = nullptr;

		/** Null when the light has no build data. */
		const FStaticShadowDepthMapData* Data = nullptr;

		/** ULightComponent::DepthMapGeneration: a map uploaded with another one is released before this upload. */
		uint32 Generation = 0;
	};
}
