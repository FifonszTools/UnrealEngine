// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define LIGHTING_SHOW_FLAGS(Flag, FixedFlag) \
	/** show indirect lighting component, not fixed in Shipping because it's needed by r.GBuffer */ \
	Flag(GlobalIllumination, NSLOCTEXT("UnrealEd", "GlobalIlluminationSF", "Global Illumination"), .Group = SFG_LightingComponents) \
	/** Screen Space Ambient Occlusion, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(AmbientOcclusion, NSLOCTEXT("UnrealEd", "AmbientOcclusionSF", "Ambient Occlusion"), .Group = SFG_LightingComponents, .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Allows to disable all direct lighting (does not affect indirect light) */ \
	FixedFlag(1, DirectLighting, NSLOCTEXT("UnrealEd", "DirectLightingSF", "Direct Lighting"), .Group = SFG_LightingComponents) \
	/** Whether to display the scene's diffuse. */ \
	FixedFlag(1, Diffuse, NSLOCTEXT("UnrealEd", "DiffuseSF", "Diffuse"), .Group = SFG_LightingComponents) \
	/** Whether to display the scene's specular, including reflections. */ \
	Flag(Specular, NSLOCTEXT("UnrealEd", "SpecularSF", "Specular"), .Group = SFG_LightingComponents) \
	/** e.g. Ambient cube map, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(AmbientCubemap, NSLOCTEXT("UnrealEd", "AmbientCubemapSF", "Ambient Cubemap")) \
	/** Whether to display the MegaLights feature, which replaces deferred direct lighting and Ray Traced Shadows with a stochastic sampling and denoising algorithm */ \
	Flag(MegaLights, NSLOCTEXT("UnrealEd", "MegaLightsSF", "MegaLights"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures | EShowFlagPresetModes::OffWithEnableAdvancedFeatures) \
	/** Whether to display the Reflection Environment feature, which has local reflections from Reflection Capture actors, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(ReflectionEnvironment, NSLOCTEXT("UnrealEd", "ReflectionEnvironmentSF", "Reflection Environment")) \
	/** If screen space reflections are enabled, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(ScreenSpaceReflections, NSLOCTEXT("UnrealEd", "ScreenSpaceReflectionsSF", "Screen Space Reflections"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	Flag(LumenReflections, NSLOCTEXT("UnrealEd", "LumenReflectionsSF", "Lumen Reflections"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures | EShowFlagPresetModes::OffWithEnableAdvancedFeatures) \
	/** If Screen space contact shadows are enabled. */ \
	Flag(ContactShadows, NSLOCTEXT("UnrealEd", "ContactShadows", "Screen Space Contact Shadows")) \
	/** If Capsule shadows are enabled. */ \
	Flag(CapsuleShadows, NSLOCTEXT("UnrealEd", "CapsuleShadows", "Capsule Shadows")) \
	/** If Screen Space Subsurface Scattering enabled */ \
	FixedFlag(1, SubsurfaceScattering, NSLOCTEXT("UnrealEd", "SubsurfaceScatteringSF", "Subsurface Scattering (Screen Space)")) \
	/** Whether to apply volumetric lightmap lighting, when present. */ \
	Flag(VolumetricLightmap, NSLOCTEXT("UnrealEd", "VolumetricLightmapSF", "Volumetric Lightmap"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** If the indirect lighting cache is enabled, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(IndirectLightingCache, NSLOCTEXT("UnrealEd", "IndirectLightingCacheSF", "Indirect Lighting Cache"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** LightProfiles, usually 1d textures to have a light (IES), not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(TexturedLightProfiles, NSLOCTEXT("UnrealEd", "TexturedLightProfilesSF", "Textured Light Profiles (IES Texture)")) \
	/** LightFunctions (masking light sources with a material), not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(LightFunctions, NSLOCTEXT("UnrealEd", "LightFunctionsSF", "Light Functions"), .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Render LightShafts, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(LightShafts, NSLOCTEXT("UnrealEd", "LightShaftsSF", "Light Shafts"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Screen space AO, not fixed in Shipping because r.GBuffer need that */ \
	Flag(ScreenSpaceAO, NSLOCTEXT("UnrealEd", "ScreenSpaceAOSF", "Screen Space Ambient Occlusion")) \
	/** Distance field AO, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(DistanceFieldAO, NSLOCTEXT("UnrealEd", "DistanceFieldAOSF", "Distance Field Ambient Occlusion"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Lumen GI */ \
	Flag(LumenGlobalIllumination, NSLOCTEXT("UnrealEd", "LumenGlobalIlluminationSF", "Lumen Global Illumination"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures | EShowFlagPresetModes::OffWithEnableAdvancedFeatures) \
	/** Execute the deferred light passes, can be disabled for debugging, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(DeferredLighting, NSLOCTEXT("UnrealEd", "DeferredLightingSF", "DeferredLighting"), .Group = SFG_Advanced) \
	FixedFlag(1, VirtualShadowMapPersistentData, NSLOCTEXT("UnrealEd", "VirtualShadowMapPersistentData", "Virtual Shadow Map Persistent Data"), .Group = SFG_Developer, .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures | EShowFlagPresetModes::OffWithEnableAdvancedFeatures) \
	Flag(PathTracing, NSLOCTEXT("UnrealEd", "PathTracing", "Path tracing"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(VolumetricFog, NSLOCTEXT("UnrealEd", "VolumetricFogSF", "Volumetric Fog"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** Disable the (main) deferred sky atmosphere render pass while preserving atmospheric lighting. */ \
	Flag(DeferredAtmospherePass, NSLOCTEXT("UnrealEd", "DeferredAtmospherePassSF", "Deferred Atmosphere Pass"), .Group = SFG_Advanced) \
	/** Allows to disable lighting from Directional Lights */ \
	FixedFlag(1, DirectionalLights, NSLOCTEXT("UnrealEd", "DirectionalLightsSF", "Directional Lights"), .Group = SFG_LightTypes) \
	/** Allows to disable lighting from Point Lights, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(PointLights, NSLOCTEXT("UnrealEd", "PointLightsSF", "Point Lights"), .Group = SFG_LightTypes) \
	/** Allows to disable lighting from Spot Lights, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(SpotLights, NSLOCTEXT("UnrealEd", "SpotLightsSF", "Spot Lights"), .Group = SFG_LightTypes) \
	/** Allows to disable lighting from Rect Lights, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(RectLights, NSLOCTEXT("UnrealEd", "RectLightsSF", "Rect Lights"), .Group = SFG_LightTypes) \
	/** non baked shadows, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(DynamicShadows, NSLOCTEXT("UnrealEd", "DynamicShadowsSF", "Dynamic Shadows"), .Group = SFG_LightingComponents, .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Show the usual material light interaction */ \
	Flag(Lighting, NSLOCTEXT("UnrealEd", "LightingSF", "Lighting"), .Group = SFG_Hidden, .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Draws fog, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Fog, NSLOCTEXT("UnrealEd", "FogSF", "Fog"), .Group = SFG_Normal) \
	/** Render Cloud, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Cloud, NSLOCTEXT("UnrealEd", "CloudSF", "Cloud"), .Group = SFG_Normal) \
	/** Contribution from sky light, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(SkyLighting, NSLOCTEXT("UnrealEd", "SkyLightingSF", "Sky Lighting"), .Group = SFG_LightTypes)

UE_DECLARE_MODULAR_SHOW_FLAGS(FLightingShowFlags, LIGHTING_SHOW_FLAGS, RENDERSCENE_API)
#undef LIGHTING_SHOW_FLAGS
