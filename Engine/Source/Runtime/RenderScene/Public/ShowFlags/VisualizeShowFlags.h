// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define VISUALIZE_SHOW_FLAGS(Flag, FixedFlag) \
	/** Display a histogram of the scene HDR color */ \
	FixedFlag(0, VisualizeHDR, NSLOCTEXT("UnrealEd", "VisualizeHDRSF", "HDR (Eye Adaptation)"), .DefaultOn = EShowFlagInitModes::None) \
	/** Display the illuminance debug view for the skylight */ \
	FixedFlag(0, VisualizeSkyLightIlluminance, NSLOCTEXT("UnrealEd", "VisualizeSkyLightIlluminance", "Sky Light Illuminance"), .DefaultOn = EShowFlagInitModes::None) \
	/** Display the illuminance debug view for the skylight */ \
	FixedFlag(0, VisualizeLocalFogVolumes, NSLOCTEXT("UnrealEd", "VisualizeLocalFogVolumes", "Local Fog Volumes"), .DefaultOn = EShowFlagInitModes::None) \
	/** Display the debug view for ambient lighting volumes */ \
	FixedFlag(0, VisualizeAmbientLightingVolumes, NSLOCTEXT("UnrealEd", "VisualizeAmbientLightingVolumes", "Ambient Lighting Volumes"), .DefaultOn = EShowFlagInitModes::None) \
	/** Helper to tweak local expsoure settings */ \
	FixedFlag(0, VisualizeLocalExposure, NSLOCTEXT("UnrealEd", "VisualizeLocalExposureSF", "Local Exposure"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_VisualizeBuffer, Whether to enable the buffer visualization mode. */ \
	FixedFlag(0, VisualizeBuffer, NSLOCTEXT("UnrealEd", "VisualizeBufferSF", "Buffer Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeNanite, Whether to enable the Nanite visualization mode. */ \
	Flag(VisualizeNanite, NSLOCTEXT("UnrealEd", "VisualizeNaniteSF", "Nanite Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeLumen, Whether to enable the Lumen visualization mode. */ \
	Flag(VisualizeLumen, NSLOCTEXT("UnrealEd", "VisualizeLumenSF", "Lumen Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeMegaLights, Whether to enable the MegaLights visualization mode. */ \
	Flag(VisualizeMegaLights, NSLOCTEXT("UnrealEd", "VisualizeMegaLightsSF", "MegaLights Visualization"), .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeSubstrate, Whether to enable the Substrate visualization mode. */ \
	Flag(VisualizeSubstrate, NSLOCTEXT("UnrealEd", "VisualizeSubstrateSF", "Substrate Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeGroom, Whether to enable the Groom visualization mode. */ \
	Flag(VisualizeGroom, NSLOCTEXT("UnrealEd", "VisualizeGroomSF", "Groom Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Needed for VMI_VisualizeVirtualShadowMap, Whether to enable the virtual shadow map visualization mode. */ \
	Flag(VisualizeVirtualShadowMap, NSLOCTEXT("UnrealEd", "VisualizeVirtualShadowMapSF", "Virtual Shadow Map Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Whether to show the color grading visualization displays. */ \
	Flag(VisualizeColorGrading, NSLOCTEXT("UnrealEd", "VisualizeColorGrading", "Visualize Color Grading"), .DefaultOn = EShowFlagInitModes::None) \
	/** Helper to tweak depth of field */ \
	FixedFlag(0, VisualizeDOF, NSLOCTEXT("UnrealEd", "VisualizeDOFSF", "Depth of Field Layers"), .DefaultOn = EShowFlagInitModes::None) \
	/** Helper to tweak motion blur settings */ \
	FixedFlag(0, VisualizeMotionBlur, NSLOCTEXT("UnrealEd", "VisualizeMotionBlurSF", "Motion Blur"), .DefaultOn = EShowFlagInitModes::None) \
	/** DEPRECATED in 5.2: Use VisualizeReprojection instead. */ \
	FixedFlag(0, VisualizeMotionVectors, NSLOCTEXT("UnrealEd", "VisualizeMotionVectorsSF", "Motion Vectors"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Helper to ensure previous frame's temporal history reprojections using motion vectors are working correctly. */ \
	FixedFlag(0, VisualizeReprojection, NSLOCTEXT("UnrealEd", "VisualizeReprojectionSF", "Previous frame's reprojection"), .DefaultOn = EShowFlagInitModes::None) \
	/** Helper to diagnose temporal upscaler's inputs and outputs. */ \
	FixedFlag(0, VisualizeTemporalUpscaler, NSLOCTEXT("UnrealEd", "VisualizeTemporalUpscalerSF", "Temporal Upscaler I/O (TSR, TAAU or third party plugins)"), .DefaultOn = EShowFlagInitModes::None) \
	/** If Screen Space Subsurface Scattering visualization is enabled */ \
	FixedFlag(0, VisualizeSSS, NSLOCTEXT("UnrealEd", "VisualizeSSSSF", "Subsurface Scattering (Screen Space)"), .DefaultOn = EShowFlagInitModes::None) \
	/** Allow to see where each instance is in each ISM Component */ \
	FixedFlag(0, VisualizeInstanceUpdates, NSLOCTEXT("UnrealEd", "VisualizeInstanceUpdatesSF", "Visualize Instance Updates"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Advanced) \
	/** To visualize the culling in Tile Based Deferred Lighting, later for non tiled as well */ \
	FixedFlag(0, VisualizeLightCulling, NSLOCTEXT("UnrealEd", "VisualizeLightCullingSF", "Light Culling"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Visualization of distance field AO */ \
	FixedFlag(0, VisualizeDistanceFieldAO, NSLOCTEXT("UnrealEd", "VisualizeDistanceFieldAOSF", "Distance Field Ambient Occlusion"), .DefaultOn = EShowFlagInitModes::None) \
	/** Mesh Distance fields */ \
	FixedFlag(0, VisualizeMeshDistanceFields, NSLOCTEXT("UnrealEd", "MeshDistanceFieldsSF", "Mesh DistanceFields"), .DefaultOn = EShowFlagInitModes::None) \
	/** Global Distance field */ \
	FixedFlag(0, VisualizeGlobalDistanceField, NSLOCTEXT("UnrealEd", "GlobalDistanceFieldSF", "Global DistanceField"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the Shading Models, mostly or debugging and profiling */ \
	FixedFlag(0, VisualizeShadingModels, NSLOCTEXT("UnrealEd", "VisualizeShadingModels", "Shading Models"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the senses configuration of AIs' PawnSensingComponent */ \
	FixedFlag(0, VisualizeSenses, NSLOCTEXT("UnrealEd", "VisualizeSenses", "Senses"), .Group = SFG_Advanced) \
	/** Compare the required mip level to the resident virtual texture mip level. */ \
	FixedFlag(0, VisualizeVirtualTexture, NSLOCTEXT("UnrealEd", "VisualizeVirtualTextureSF", "Virtual Texture Visualization"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Enable the SkyAtmosphere visualization to be drawn on screen */ \
	FixedFlag(0, VisualizeSkyAtmosphere, NSLOCTEXT("UnrealEd", "VisualizeSkyAtmosphereSF", "Sky Atmosphere"), .DefaultOn = EShowFlagInitModes::None) \
	/** Enable the light function atlas debug visualization to be drawn on screen */ \
	FixedFlag(0, VisualizeLightFunctionAtlas, NSLOCTEXT("UnrealEd", "VisualizeLightFunctionAtlasSF", "Light Function Atlas"), .DefaultOn = EShowFlagInitModes::None) \
	/** Enable the toon profile atlas debug visualization to be drawn on screen */ \
	FixedFlag(0, VisualizeToonProfileAtlas, NSLOCTEXT("UnrealEd", "VisualizeToonProfileAtlasSF", "Toon Profile Atlas"), .DefaultOn = EShowFlagInitModes::None) \
	/** Shows a full-screen calibration color post process material defined in renderer config  */ \
	Flag(VisualizeCalibrationColor, NSLOCTEXT("UnrealEd", "VisualizeCalibrationColorSF", "Visualize Calibration Color"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Developer) \
	/** Shows a full-screen calibration grayscale post process material defined in renderer config  */ \
	Flag(VisualizeCalibrationGrayscale, NSLOCTEXT("UnrealEd", "VisualizeCalibrationGrayscaleSF", "Visualize Calibration Grayscale"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Developer) \
	/** Shows a full-screen calibration custom post process material defined in renderer config  */ \
	Flag(VisualizeCalibrationCustom, NSLOCTEXT("UnrealEd", "VisualizeCalibrationCustomSF", "Visualize Calibration Custom"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Developer) \
	/** Visualise information about the post processes stacked on screen */ \
	FixedFlag(0, VisualizePostProcessStack, NSLOCTEXT("UnrealEd", "VisualizePostProcessStackSF", "Post Process Stack"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize volumetric cloud conservative density. */ \
	FixedFlag(0, VisualizeVolumetricCloudConservativeDensity, NSLOCTEXT("UnrealEd", "VisualizeVolumetricCloudConservativeDensitySF", "Volumetric Cloud Conservative Density"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize Skin Cache */ \
	FixedFlag(0, VisualizeGPUSkinCache, NSLOCTEXT("UnrealEd", "VisualizeGPUSkinCache", "Visualize GPU Skin Cache"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	FixedFlag(0, VisualizeLWCComplexity, NSLOCTEXT("UnrealEd", "VisualizeLWCComplexity", "Visualize Material LWC Function Usage"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	FixedFlag(0, VisualizeShadowCasters, NSLOCTEXT("UnrealEd", "VisualizeShadowCasters", "Visualize VSM Shadow Casters"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	FixedFlag(0, VisualizeFarShadowCasters, NSLOCTEXT("UnrealEd", "VisualizeFarShadowCasters", "Visualize Far Shadow Casters"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden)

UE_DECLARE_MODULAR_SHOW_FLAGS(FVisualizeShowFlags, VISUALIZE_SHOW_FLAGS, RENDERSCENE_API)
#undef VISUALIZE_SHOW_FLAGS
