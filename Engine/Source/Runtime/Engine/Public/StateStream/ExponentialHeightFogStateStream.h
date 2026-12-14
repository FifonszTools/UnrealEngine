// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Math/Color.h"
#include "RHIFwd.h"
#include "StateStreamGameInterface.h"
#include "Templates/RefCounting.h"

/** The exponential height fog state stream: its entity and the components UExponentialHeightFogComponent publishes on it. */
namespace UE::StateStream::ExponentialHeightFog
{
	/** A scene height fog: the renderer adds it to the scene when it consumes the entity. */
	struct FEntity
	{
		/** Registration order: fogs that start being rendered in one scene update go behind the others in this order. */
		uint64 Serial = 0;

		DECLARE_ENTITY_REGISTERED_NAME(ExponentialHeightFogEntity);
	};

	/** UExponentialHeightFogComponent's settings, as the component holds them. The renderer derives the values it renders with. */
	struct FParametersComponent
	{
		float FogDensity = 0.0f;
		float FogHeightFalloff = 0.0f;
		float SecondFogDensity = 0.0f;
		float SecondFogHeightFalloff = 0.0f;
		float SecondFogHeightOffset = 0.0f;
		FLinearColor FogInscatteringLuminance = FLinearColor::White;
		FLinearColor SkyAtmosphereAmbientContributionColorScale = FLinearColor::White;
		float SkyLightCaptureAffectsHeightFogRoughness = 0.0f;
		float SkyLightCaptureAffectsHeightFogStrength = 0.0f;
		/** Degrees. */
		float InscatteringColorCubemapAngle = 0.0f;
		FLinearColor InscatteringTextureTint = FLinearColor::White;
		float FullyDirectionalInscatteringColorDistance = 0.0f;
		float NonDirectionalInscatteringColorDistance = 0.0f;
		float DirectionalInscatteringExponent = 0.0f;
		float DirectionalInscatteringStartDistance = 0.0f;
		FLinearColor DirectionalInscatteringLuminance = FLinearColor::White;
		float FogMaxOpacity = 0.0f;
		float StartDistance = 0.0f;
		/** 0 or less: off. */
		float EndDistance = 0.0f;
		/** 0 or less: off. */
		float FogCutoffDistance = 0.0f;
		float VolumetricFogScatteringDistribution = 0.0f;
		/** Linear, from the component's sRGB albedo. */
		FLinearColor VolumetricFogAlbedo = FLinearColor::White;
		FLinearColor VolumetricFogEmissive = FLinearColor::Black;
		float VolumetricFogExtinctionScale = 0.0f;
		float VolumetricFogDistance = 0.0f;
		float VolumetricFogStartDistance = 0.0f;
		float VolumetricFogNearFadeInDistance = 0.0f;
		float VolumetricFogStaticLightingScatteringIntensity = 0.0f;
		float FSSSSceneColorScatteringAmountScale = 1.0f;
		float FSSSSceneColorScatteringAmountPower = 1.0f;
		float FSSSSpreadScale = 0.1f;
		float FSSSBlurControl = 0.5f;
		bool bEnableVolumetricFog = false;
		bool bOverrideLightColorsWithFogInscatteringColors = false;
		bool bHoldout = false;
		bool bRenderInMainPass = true;
		bool bVisibleInReflectionCaptures = true;
		bool bVisibleInRealTimeSkyCaptures = true;
		bool bVisibleInReflections = true;
		bool bEnableFSSS = false;

		// The cubemap angle snaps (it wraps at 360), as do the end and cutoff distances: a blend from 0 (off) passes through near distances.
		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(FogDensity, FogHeightFalloff, SecondFogDensity, SecondFogHeightFalloff, SecondFogHeightOffset, FogInscatteringLuminance,
			SkyAtmosphereAmbientContributionColorScale, SkyLightCaptureAffectsHeightFogRoughness, SkyLightCaptureAffectsHeightFogStrength, InscatteringTextureTint,
			FullyDirectionalInscatteringColorDistance, NonDirectionalInscatteringColorDistance, DirectionalInscatteringExponent, DirectionalInscatteringStartDistance,
			DirectionalInscatteringLuminance, FogMaxOpacity, StartDistance, VolumetricFogScatteringDistribution, VolumetricFogAlbedo, VolumetricFogEmissive,
			VolumetricFogExtinctionScale, VolumetricFogDistance, VolumetricFogStartDistance, VolumetricFogNearFadeInDistance, VolumetricFogStaticLightingScatteringIntensity,
			FSSSSceneColorScatteringAmountScale, FSSSSceneColorScatteringAmountPower, FSSSSpreadScale, FSSSBlurControl);
	};

	struct FTransformComponent
	{
		/** The component's world Z. */
		double Height = 0.0;

		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(Height);
	};

	/** A sent cubemap's texture reference, copied by a render command enqueued with the send: a retained tick may be consumed after its cubemap is collected. */
	class FCubemapTexture : public FRefCountedObject
	{
	public:
		/** Render thread. Null while the cubemap's texture reference has no RHI resource. */
		FTextureReferenceRHIRef TextureReference;
	};

	struct FCubemapComponent
	{
		/** Null without a cubemap. */
		TRefCountPtr<FCubemapTexture> Texture;
		/** The cubemap's mip count, resent when the cubemap is rebuilt. */
		int32 NumMips = 0;
	};
}
