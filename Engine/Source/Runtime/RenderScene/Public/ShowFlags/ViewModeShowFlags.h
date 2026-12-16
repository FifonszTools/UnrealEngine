// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define VIEW_MODE_SHOW_FLAGS(Flag, FixedFlag) \
	/** needed for VMI_Lit_DetailLighting, Whether to override material diffuse and specular with constants, used by the Detail Lighting viewmode. */ \
	FixedFlag(0, OverrideDiffuseAndSpecular, NSLOCTEXT("UnrealEd", "OverrideDiffuseAndSpecularSF", "Override Diffuse And Specular"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_LightingOnly, Whether to override material diffuse with constants, used by the Lighting Only viewmode. */ \
	FixedFlag(0, LightingOnlyOverride, NSLOCTEXT("UnrealEd", "LightingOnlyOverrideSF", "Lighting Only"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_ReflectionOverride, Whether to override all materials to be smooth, mirror reflections. */ \
	FixedFlag(0, ReflectionOverride, NSLOCTEXT("UnrealEd", "ReflectionOverrideSF", "Reflections"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_LightComplexity */ \
	FixedFlag(0, LightComplexity, NSLOCTEXT("UnrealEd", "LightComplexitySF", "Light Complexity"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_ShaderComplexity, render world colored by shader complexity */ \
	FixedFlag(0, ShaderComplexity, NSLOCTEXT("UnrealEd", "ShaderComplexitySF", "Shader Complexity"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_StationaryLightOverlap, render world colored by stationary light overlap */ \
	FixedFlag(0, StationaryLightOverlap, NSLOCTEXT("UnrealEd", "StationaryLightOverlapSF", "Stationary Light Overlap"), .DefaultOn = EShowFlagInitModes::None) \
	/** needed for VMI_LightmapDensity and VMI_LitLightmapDensity, render checkerboard material with UVs scaled by lightmap resolution w. color tint for world-space lightmap density */ \
	FixedFlag(0, LightMapDensity, NSLOCTEXT("UnrealEd", "LightMapDensitySF", "Light Map Density"), .DefaultOn = EShowFlagInitModes::None) \
	/** Enable rich view when lighting is disabled, forcing a slower dynamic render code path.  Used for unlit debug view modes that override shaders. */ \
	Flag(UnlitRichView, NSLOCTEXT("UnrealEd", "UnlitRichViewSF", "UnlitRichView"), .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Enable view mode that causes shaders to output Base Color as Scene Color (emissive) when lighting is disabled.  Only works when development shaders are enabled, typically only on PC. */ \
	Flag(UnlitViewmode, NSLOCTEXT("UnrealEd", "UnlitViewmodeSF", "UnlitViewmode"), .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Collision blocking visibility against complex **/ \
	FixedFlag(0, CollisionVisibility, NSLOCTEXT("UnrealEd", "CollisionVisibility", "Visibility"), .DefaultOn = EShowFlagInitModes::None) \
	/** Collision blocking pawn against simple collision **/ \
	FixedFlag(0, CollisionPawn, NSLOCTEXT("UnrealEd", "CollisionPawn", "Pawn"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize LOD Coloration */ \
	FixedFlag(0, LODColoration, NSLOCTEXT("UnrealEd", "VisualizeLODColoration", "Visualize LOD Coloration"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize HLOD Coloration */ \
	FixedFlag(0, HLODColoration, NSLOCTEXT("UnrealEd", "VisualizeHLODColoration", "Visualize HLOD Coloration"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize streaming texture deficit (WantedMips - ResidentMips) */ \
	FixedFlag(0, StreamingTextureDeficit, NSLOCTEXT("UnrealEd", "StreamingTextureDeficit", "Streaming Texture Deficit"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize streaming texture residency (MaxLODs - ResidentMips) */ \
	FixedFlag(0, StreamingTextureResidency, NSLOCTEXT("UnrealEd", "StreamingTextureResidency", "Streaming Texture Residency"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize streaming mesh LOD deficit (WantedMips - ResidentMips) */ \
	FixedFlag(0, StreamingMeshLODDeficit, NSLOCTEXT("UnrealEd", "StreamingMeshLODDeficit", "Streaming Mesh LOD Deficit"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize streaming mesh LOD residency (MaxLODs - ResidentLODs) */ \
	FixedFlag(0, StreamingMeshLODResidency, NSLOCTEXT("UnrealEd", "StreamingMeshLODResidency", "Streaming Mesh LOD Residency"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize screen quads */ \
	FixedFlag(0, QuadOverdraw, NSLOCTEXT("UnrealEd", "QuadOverdrawSF", "Quad Overdraw"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the overhead of material quads */ \
	FixedFlag(0, ShaderComplexityWithQuadOverdraw, NSLOCTEXT("UnrealEd", "ShaderComplexityWithQuadOverdraw", "Shader Complexity With Quad Overdraw"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the accuracy of the primitive distance computed for texture streaming */ \
	FixedFlag(0, PrimitiveDistanceAccuracy, NSLOCTEXT("UnrealEd", "PrimitiveDistanceAccuracy", "Primitive Distance Accuracy"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the accuracy of the mesh UV density computed for texture streaming */ \
	FixedFlag(0, MeshUVDensityAccuracy, NSLOCTEXT("UnrealEd", "MeshUVDensityAccuracy", "Mesh UV Densities Accuracy"), .DefaultOn = EShowFlagInitModes::None) \
	/** Visualize the accuracy of CPU material texture scales when compared to the GPU values */ \
	FixedFlag(0, MaterialTextureScaleAccuracy, NSLOCTEXT("UnrealEd", "MaterialTextureScaleAccuracy", "Material Texture Scales Accuracy"), .DefaultOn = EShowFlagInitModes::None) \
	/** Compare the required texture resolution to the actual resolution. */ \
	FixedFlag(0, RequiredTextureResolution, NSLOCTEXT("UnrealEd", "RequiredTextureResolution", "Required Texture Resolution"), .DefaultOn = EShowFlagInitModes::None) \
	/** List the material and textures sampled at the pixel under the screen-center reticle (debug view). */ \
	FixedFlag(0, SampledTextures, NSLOCTEXT("UnrealEd", "SampledTextures", "Sampled Textures"), .DefaultOn = EShowFlagInitModes::None) \
	FixedFlag(0, RayTracingDebug, NSLOCTEXT("UnrealEd", "RayTracingDebug", "Ray tracing debug"), .DefaultOn = EShowFlagInitModes::None) \
	/** Geometry Inspection modes. */ \
	FixedFlag(0, Clay, NSLOCTEXT("UnrealEd", "Clay", "Clay"), .DefaultOn = EShowFlagInitModes::None) \
	FixedFlag(0, Zebra, NSLOCTEXT("UnrealEd", "Zebra", "Zebra"), .DefaultOn = EShowFlagInitModes::None) \
	FixedFlag(0, FrontBackFace, NSLOCTEXT("UnrealEd", "FrontBackFace", "Front/Back Face"), .DefaultOn = EShowFlagInitModes::None) \
	FixedFlag(0, RandomColor, NSLOCTEXT("UnrealEd", "RandomColor", "RandomColor"), .DefaultOn = EShowFlagInitModes::None)

UE_DECLARE_MODULAR_SHOW_FLAGS(FViewModeShowFlags, VIEW_MODE_SHOW_FLAGS, RENDERSCENE_API)
#undef VIEW_MODE_SHOW_FLAGS
