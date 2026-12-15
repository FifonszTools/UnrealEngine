// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

/**
 * Enums and settings that scene views use, from their translucency sort and view mode to their exposure.
 * They use ScriptPackage=Engine, so their script paths stay /Script/Engine.
 */

#include "Containers/UnrealString.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CString.h"
#include "UObject/ObjectMacros.h"

#include "SceneViewTypes.generated.h"

/**
 * Enumerates available options for the translucency sort policy.
 */
UENUM(ScriptPackage=Engine)
namespace ETranslucentSortPolicy
{
	enum Type : int
	{
		/** Sort based on distance from camera centerpoint to bounding sphere centerpoint. (Default, best for 3D games.) */
		SortByDistance = 0,

		/** Sort based on the post-projection Z distance to the camera. */
		SortByProjectedZ = 1,

		/** Sort based on the projection onto a fixed axis. (Best for 2D games.) */
		SortAlongAxis = 2,
	};
}

/** Specifies which component of the scene rendering should be output to the final render target. */
UENUM(ScriptPackage=Engine)
enum ESceneCaptureSource : int
{
	SCS_SceneColorHDR UMETA(DisplayName="SceneColor (HDR) in RGB, Inv Opacity in A"),
	SCS_SceneColorHDRNoAlpha UMETA(DisplayName="SceneColor (HDR) in RGB, 0 in A"),
	SCS_FinalColorLDR UMETA(DisplayName="Final Color (LDR) in RGB"),
	SCS_SceneColorSceneDepth UMETA(DisplayName="SceneColor (HDR) in RGB, SceneDepth in A"),
	SCS_SceneDepth UMETA(DisplayName="SceneDepth in R"),
	SCS_DeviceDepth UMETA(DisplayName = "DeviceDepth in RGB"),
	SCS_Normal UMETA(DisplayName="Normal in RGB (Deferred Renderer only)"),
	SCS_BaseColor UMETA(DisplayName = "BaseColor in RGB (Deferred Renderer only)"),
	SCS_FinalColorHDR UMETA(DisplayName = "Final Color (HDR) in Linear Working Color Space"),
	SCS_FinalToneCurveHDR UMETA(DisplayName = "Final Color (with tone curve) in Linear sRGB gamut"),
	SCS_PackedMRS UMETA(DisplayName = "Metallic in R, Roughness in G, Specular in B (Deferred Renderer only)"),

	SCS_MAX
};

/** Specifies how scene captures are composited into render buffers */
UENUM(ScriptPackage=Engine)
enum ESceneCaptureCompositeMode : int
{
	SCCM_Overwrite UMETA(DisplayName="Overwrite"),
	SCCM_Additive UMETA(DisplayName="Additive"),
	SCCM_Composite UMETA(DisplayName="Composite")
};

/** Used by rendering project settings. */
UENUM(ScriptPackage=Engine)
enum EAntiAliasingMethod : int
{
	AAM_None UMETA(DisplayName = "None"),
	AAM_FXAA UMETA(DisplayName = "Fast Approximate Anti-Aliasing (FXAA)"),
	AAM_TemporalAA UMETA(DisplayName = "Temporal Anti-Aliasing (TAA)"),
	/** Only supported with forward shading.  MSAA sample count is controlled by r.MSAACount. */
	AAM_MSAA UMETA(DisplayName = "Multisample Anti-Aliasing (MSAA)"),
	AAM_TSR UMETA(DisplayName = "Temporal Super-Resolution (TSR)"),
	AAM_SMAA UMETA(DisplayName = "Subpixel Morphological Anti-Aliasing (SMAA)"),
	AAM_MAX,
};

/** Returns whether the anti-aliasing method use a temporal accumulation */
inline bool IsTemporalAccumulationBasedMethod(EAntiAliasingMethod AntiAliasingMethod)
{
	return AntiAliasingMethod == AAM_TemporalAA || AntiAliasingMethod == AAM_TSR;
}

/**
 * Define view modes to get specific show flag settings (some on, some off and some are not altered)
 * Don't change the order, the ID is serialized with the editor
 */
UENUM(ScriptPackage=Engine)
enum EViewModeIndex : int
{
	/** Wireframe w/ brushes. */
	VMI_BrushWireframe = 0 UMETA(DisplayName = "Wireframe"),
	/** Wireframe w/ BSP. */
	VMI_Wireframe = 1 UMETA(DisplayName = "CSG Wireframe"),
	/** Unlit. */
	VMI_Unlit = 2 UMETA(DisplayName = "Unlit"),
	/** Lit. */
	VMI_Lit = 3 UMETA(DisplayName = "Lit"),
	VMI_Lit_DetailLighting = 4 UMETA(DisplayName = "Detail Lighting"),
	/** Lit wo/ materials. */
	VMI_LightingOnly = 5 UMETA(DisplayName = "Lighting Only"),
	/** Colored according to light count. */
	VMI_LightComplexity = 6 UMETA(DisplayName = "Light Complexity"),
	/** Colored according to shader complexity. */
	VMI_ShaderComplexity = 8 UMETA(DisplayName = "Shader Complexity"),
	/** Colored according to world-space LightMap texture density. */
	VMI_LightmapDensity = 9 UMETA(DisplayName = "Lightmap Density"),
	/** Colored according to light count - showing lightmap texel density on texture mapped objects. */
	VMI_LitLightmapDensity = 10 UMETA(DisplayName = "Lit Lightmap Density"),
	VMI_ReflectionOverride = 11 UMETA(DisplayName = "Reflections"),
	VMI_VisualizeBuffer = 12 UMETA(DisplayName = "Buffer Visualization"),
	//	VMI_VoxelLighting = 13,

	/** Colored according to stationary light overlap. */
	VMI_StationaryLightOverlap = 14 UMETA(DisplayName = "Stationary Light Overlap"),

	VMI_CollisionPawn = 15 UMETA(DisplayName = "Player Collision"),
	VMI_CollisionVisibility = 16 UMETA(DisplayName = "Visibility Collision"),
	//VMI_UNUSED = 17,
	/** Colored according to the current LOD index. */
	VMI_LODColoration = 18 UMETA(DisplayName = "Mesh LOD Coloration"),
	/** Colored according to the quad coverage. */
	VMI_QuadOverdraw = 19 UMETA(DisplayName = "Quad Overdraw"),
	/** Visualize the accuracy of the primitive distance computed for texture streaming. */
	VMI_PrimitiveDistanceAccuracy = 20 UMETA(DisplayName = "Primitive Distance"),
	/** Visualize the accuracy of the mesh UV densities computed for texture streaming. */
	VMI_MeshUVDensityAccuracy = 21  UMETA(DisplayName = "Mesh UV Density"),
	/** Colored according to shader complexity, including quad overdraw. */
	VMI_ShaderComplexityWithQuadOverdraw = 22 UMETA(DisplayName = "Shader Complexity & Quads"),
	/** Colored according to the current HLOD index. */
	VMI_HLODColoration = 23  UMETA(DisplayName = "Hierarchical LOD Coloration"),
	/** Group item for LOD and HLOD coloration*/
	VMI_GroupLODColoration = 24  UMETA(DisplayName = "Group LOD Coloration"),
	/** Visualize the accuracy of the material texture scales used for texture streaming. */
	VMI_MaterialTextureScaleAccuracy = 25 UMETA(DisplayName = "Material Texture Scales"),
	/** Compare the required texture resolution to the actual resolution. */
	VMI_RequiredTextureResolution = 26 UMETA(DisplayName = "Required Texture Resolution"),

	// Ray tracing modes

	/** Run path tracing pipeline */
	VMI_PathTracing = 27 UMETA(DisplayName = "Path Tracing"),
	/** Run ray tracing debug pipeline */
	VMI_RayTracingDebug = 28 UMETA(DisplayName = "Ray Tracing Debug"),

	/** Visualize various aspects of Nanite */
	VMI_VisualizeNanite = 29 UMETA(DisplayName = "Nanite Visualization"),

	/** Compare the required texture resolution to the actual resolution. */
	VMI_VisualizeVirtualTexture = 30 UMETA(DisplayName = "Virtual Texture Visualization"),

	/** Visualize Lumen debug views */
	VMI_VisualizeLumen = 31 UMETA(DisplayName = "Lumen Visualization"),

	/** Visualize virtual shadow map */
	VMI_VisualizeVirtualShadowMap = 32 UMETA(DisplayName = "Virtual Shadow Map Visualization"),

	/** Visualize Skin Cache. */
	VMI_VisualizeGPUSkinCache = 33 UMETA(DisplayName = "GPU Skin Cache Visualization"),

	/** Visualize Substrate debug views */
	VMI_VisualizeSubstrate = 34 UMETA(DisplayName = "Substrate Visualization"),

	/** Visualize Groom debug views */
	VMI_VisualizeGroom = 35 UMETA(DisplayName = "Groom Visualization"),

	VMI_LWCComplexity = 36 UMETA(DisplayName = "Material LWC Function Usage"),

	/** Lit Wireframe. */
	VMI_Lit_Wireframe UE_DEPRECATED(5.8, "VMI_Lit_Wireframe is deprecated. Use VMI_Lit and FEngineShowFlags::SetMeshEdges") = 37 UMETA(Hidden, DisplayName = "Lit Wireframe"),

	/** Visualize Actor Coloration. */
	VMI_VisualizeActorColoration = 38 UMETA(DisplayName = "Actor Coloration Visualization"),

	/** Visualize Shadow Casters */
	VMI_ShadowCasters = 39 UMETA(DisplayName = "Shadow Casters Visualization"),

	/** Displays using clay material to evaluate surface curvature and smoothness. */
	VMI_Clay = 40 UMETA(DisplayName = "Clay"),

	/** Displays simulated light reflections using stripes to evaluate surface curvature and smoothness. */
	VMI_Zebra = 41 UMETA(DisplayName = "Zebra"),

	/** Highlights front-facing and back-facing polygons differently to evaluate face normals. */
	VMI_FrontBackFace = 42 UMETA(DisplayName = "Front/Back Face"),

	/** Assigns random colors to individual elements or components to improve visual distinction between overlapping or adjacent parts. */
	VMI_RandomColor = 43 UMETA(DisplayName = "Random"),

	/** Visualize MegaLights debug views */
	VMI_VisualizeMegaLights = 44 UMETA(DisplayName = "MegaLights Visualization"),

	/** Streaming deficit viewmodes: color primitives by how far behind the streaming target they are */
	VMI_StreamingTextureDeficit = 45 UMETA(DisplayName = "Streaming Texture Deficit"),
	VMI_StreamingTextureResidency = 46 UMETA(DisplayName = "Streaming Texture Residency"),
	VMI_StreamingMeshLODDeficit = 47 UMETA(DisplayName = "Streaming Mesh LOD Deficit"),
	VMI_StreamingMeshLODResidency = 48 UMETA(DisplayName = "Streaming Mesh LOD Residency"),

	/** Visualize Far Shadow Casters */
	VMI_FarShadowCasters = 49 UMETA(DisplayName = "Far Shadow Casters Visualization"),

	/** List the material and textures sampled at the pixel under the screen-center reticle. */
	VMI_SampledTextures = 50 UMETA(DisplayName = "Sampled Textures"),

	VMI_Max UMETA(Hidden),

	// VMI_Unknown - The value assigned to VMI_Unknown must be the highest possible of any member of EViewModeIndex, or GetViewModeName might seg-fault
	VMI_Unknown = 255 UMETA(DisplayName = "Unknown"),
};

/** Settings to allow designers to override the automatic expose */
USTRUCT(ScriptPackage=Engine)
struct FExposureSettings
{
	GENERATED_USTRUCT_BODY()

	FExposureSettings() : FixedEV100(1), bFixed(false)
	{
	}

	FString ToString() const
	{
		return FString::Printf(TEXT("%f,%d"), FixedEV100, bFixed ? 1 : 0);
	}

	void SetFromString(const TCHAR *In)
	{
		// set to default
		*this = FExposureSettings();

		const TCHAR* Comma = FCString::Strchr(In, TEXT(','));
		check(Comma);

		const int32 BUFFER_SIZE = 128;
		TCHAR Buffer[BUFFER_SIZE];
		check((Comma-In)+1 < BUFFER_SIZE);

		FCString::Strncpy(Buffer, In, UE_PTRDIFF_TO_INT32((Comma-In)+1));
		FixedEV100 = FCString::Atof(Buffer);
		bFixed = !!FCString::Atoi(Comma+1);
	}

	// EV100 settings for fixed mode
	UPROPERTY()
	float FixedEV100;
	// true: fixed exposure using the LogOffset value, false: automatic eye adaptation
	UPROPERTY()
	bool bFixed;
};
