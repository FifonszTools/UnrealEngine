// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"

#include "MaterialExpressionEnums.generated.h"

// Enums that material expressions hold and the material translators take. They keep their /Script/Engine paths through
// ScriptPackage, so saved expressions and config that name them load unchanged.

/** defines how MipValue is used */
UENUM(ScriptPackage=Engine)
enum ETextureMipValueMode : int
{
	/* Use hardware computed sample's mip level with automatic anisotropic filtering support. */
	TMVM_None UMETA(DisplayName="None (use computed mip level)"),

	/* Explicitly compute the sample's mip level. Disables anisotropic filtering. */
	TMVM_MipLevel UMETA(DisplayName="MipLevel (absolute, 0 is full resolution)"),
	
	/* Bias the hardware computed sample's mip level. Disables anisotropic filtering. */
	TMVM_MipBias UMETA(DisplayName="MipBias (relative to the computed mip level)"),
	
	/* Explicitly compute the sample's DDX and DDY for anisotropic filtering. */
	TMVM_Derivative UMETA(DisplayName="Derivative (explicit derivative to compute mip level)"),

	TMVM_MAX,
};

UENUM(ScriptPackage=Engine)
enum ETextureGatherMode : int
{
	TGM_None UMETA(DisplayName = "None"),
	TGM_Red UMETA(DisplayName = "Red"),
	TGM_Green UMETA(DisplayName = "Green"),
	TGM_Blue UMETA(DisplayName = "Blue"),
	TGM_Alpha UMETA(DisplayName = "Alpha"),

	TGM_MAX,
};

/** Specifies which shader generated offsets should included in the position (displacement/WPO etc.) */
UENUM(ScriptPackage=Engine)
enum class EPositionIncludedOffsets
{
	/** Position with all material shader offsets applied */
	IncludeOffsets UMETA(DisplayName="Include Material Shader Offsets"),

	/** Position with no material shader offsets applied */
	ExcludeOffsets UMETA(DisplayName="Exclude Material Shader Offsets")
};

/** Specifies the reference point of the local position. This can be different in some cases, e.g. for instanced meshes. */
UENUM(ScriptPackage=Engine)
enum class ELocalPositionOrigin
{
	/** Position relative to instance */
	Instance UMETA(DisplayName="Instance"),

	/** Returns pre-skinned local position for skeletal meshes, usable in vertex shader only.
	Returns the instance position for non-skeletal meshes. Incompatible with GPU skin cache feature.*/
	InstancePreSkinning UMETA(DisplayName="Pre-Skinned Instance"),

	/** Position relative to primitive actor component */
	Primitive UMETA(DisplayName="Component")
};

/** Specifies which shader generated offsets should included in the world position (displacement/WPO etc.) */
UENUM(ScriptPackage=Engine)
enum EWorldPositionIncludedOffsets : int
{
	/** Absolute world position with all material shader offsets applied */
	WPT_Default UMETA(DisplayName="Absolute World Position (Including Material Shader Offsets)"),

	/** Absolute world position with no material shader offsets applied */
	WPT_ExcludeAllShaderOffsets UMETA(DisplayName="Absolute World Position (Excluding Material Shader Offsets)"),

	/** Camera relative world position with all material shader offsets applied */
	WPT_CameraRelative UMETA(DisplayName="Camera Relative World Position (Including Material Shader Offsets)"),

	/** Camera relative world position with no material shader offsets applied */
	WPT_CameraRelativeNoOffsets UMETA(DisplayName="Camera Relative World Position (Excluding Material Shader Offsets)"),

	WPT_MAX
};

UENUM(ScriptPackage=Engine)
enum EMaterialExposedViewProperty : int
{	
	/** Horizontal and vertical size of the view's buffer in pixels */
	MEVP_BufferSize UMETA(DisplayName="Render Target Size"),
	/** Horizontal and vertical field of view angles in radian */
	MEVP_FieldOfView UMETA(DisplayName="Field Of View"),
	/** Tan(FieldOfView * 0.5) */
	MEVP_TanHalfFieldOfView UMETA(DisplayName="Tan(0.5 * Field Of View)"),
	/** Horizontal and vertical size of the view in pixels */
	MEVP_ViewSize UMETA(DisplayName="View Size"),
	/** Absolute world space view position (differs from the camera position in the shadow passes) */
	MEVP_WorldSpaceViewPosition UMETA(DisplayName="View Position (Absolute World Space)"),
	/** Absolute world space camera position */
	MEVP_WorldSpaceCameraPosition UMETA(DisplayName = "Camera Position (Absolute World Space)"),
	/** Horizontal and vertical position of the viewport in pixels within the buffer. */
	MEVP_ViewportOffset UMETA(DisplayName = "Viewport Offset"),
	/** Number of temporal AA sample used across multiple to converge to anti aliased output. */
	MEVP_TemporalSampleCount UMETA(DisplayName = "Temporal Sample Count"),
	/** Index of the Temporal AA jitter for this frame. */
	MEVP_TemporalSampleIndex UMETA(DisplayName = "Temporal Sample Index"),
	/** Offset of the temporal sample for this frame in pixel size. */
	MEVP_TemporalSampleOffset UMETA(DisplayName = "Temporal Sample Offset"),
	/** Mip Level that Runtime Virtual Texture Output is rendering to. */
	MEVP_RuntimeVirtualTextureOutputLevel UMETA(DisplayName = "Runtime Virtual Texture Output Level"),
	/** World space derivatives for Runtime Virtual Texture Output. */
	MEVP_RuntimeVirtualTextureOutputDerivative UMETA(DisplayName = "Runtime Virtual Texture Output Derivative"),
	/** Pre Exposure */
	MEVP_PreExposure UMETA(DisplayName = "Pre-Exposure"),
	/** Maximum mip level of Runtime Virtual Texture that Runtime Virtual Texture Output is rendering to. */
	MEVP_RuntimeVirtualTextureMaxLevel UMETA(DisplayName = "Runtime Virtual Texture Max Level"),
	/** Screen percentage at which the rendering resolution happens, to allow tech-art to remain consistent with dynamic resolution. */
	MEVP_ResolutionFraction UMETA(DisplayName = "ScreenPercentage / 100"),
	/** Post process volume user flags, useful for varying the behavior of a material per view */
	MEVP_PostVolumeUserFlags UMETA(DisplayName = "Post Process Volume User Flags"),
	/** Horizontal and vertical first person field of view angles in radian */
	MEVP_FirstPersonFieldOfView UMETA(DisplayName = "First Person Field Of View"),
	/** Tan(FirstPersonFieldOfView * 0.5) */
	MEVP_FirstPersonTanHalfFieldOfView UMETA(DisplayName = "Tan(0.5 * First Person Field Of View)"),
	/** Scaling factor applied to first person primitives to keep them from intersecting with the scene. */
	MEVP_FirstPersonScale UMETA(DisplayName = "First Person Scale"),
	/** Near plane. */
	MEVP_NearPlane UMETA(DisplayName = "View Near Plane"),

	MEVP_MAX,
};

UENUM(ScriptPackage=Engine)
enum EMaterialVectorCoordTransformSource : int
{
	/** Tangent space (relative to the surface) */
	TRANSFORMSOURCE_Tangent UMETA(DisplayName="Tangent Space"),
	
	/** Local space (relative to the rendered object, = object space) */
	TRANSFORMSOURCE_Local UMETA(DisplayName="Local Space"),
	
	/** World space, a unit is 1cm */
	TRANSFORMSOURCE_World UMETA(DisplayName="World Space"),
	
	/** View space (relative to the camera/eye, = camera space, differs from camera space in the shadow passes) */
	TRANSFORMSOURCE_View UMETA(DisplayName="View Space"),

	/** Camera space */
	TRANSFORMSOURCE_Camera  UMETA(DisplayName="Camera Space"),

	/** Particle space, deprecated value will be removed in a future release use instance space. */
	TRANSFORMSOURCE_ParticleWorld  UMETA(Hidden, DisplayName = "Mesh particle space"),

	/** Instance space (used to provide per instance transform, i.e. for Instanced Static Mesh / Particles). */
	TRANSFORMSOURCE_Instance UMETA(DisplayName = "Instance & Particle Space"),

	TRANSFORMSOURCE_MAX,
};

UENUM(ScriptPackage=Engine)
enum EMaterialVectorCoordTransform : int
{
	/** Tangent space (relative to the surface) */
	TRANSFORM_Tangent UMETA(DisplayName="Tangent Space"),
	
	/** Local space (relative to the rendered object, = object space) */
	TRANSFORM_Local UMETA(DisplayName="Local Space"),
	
	/** World space, a unit is 1cm */
	TRANSFORM_World UMETA(DisplayName="World Space"),
	
	/** View space (relative to the camera/eye, = camera space, differs from camera space in the shadow passes) */
	TRANSFORM_View UMETA(DisplayName="View Space"),

	/** Camera space */
	TRANSFORM_Camera  UMETA(DisplayName="Camera Space"),

	/** Particle space, deprecated value will be removed in a future release use instance space. */
	TRANSFORM_ParticleWorld UMETA(Hidden, DisplayName = "Mesh particle space"),

	/** Instance space (used to provide per instance transform, i.e. for Instanced Static Mesh / Particles). */
	TRANSFORM_Instance UMETA(DisplayName = "Instance & Particle Space"),

	TRANSFORM_MAX,
};

UENUM(ScriptPackage=Engine)
enum EMaterialPositionTransformSource : int
{
	/** Local space */
	TRANSFORMPOSSOURCE_Local UMETA(DisplayName="Local Space"),
	
	/** Absolute world space */
	TRANSFORMPOSSOURCE_World UMETA(DisplayName="Absolute World Space"),

	/**
	  Like absolute world space, but the world origin is moved to the center of the tile the camera is in.
	  Logically similar to `fmod(CameraAbsoluteWorldPosition, TileSize) + CameraRelativeWorldPosition`.
	  This offers better precision and scalability than absolute world position.
	  Suitable as a position input for functions that tile based on world position, e.g. frac(Position / TileSize).
	  Works best when the tile size is a power of two.
	*/
	TRANSFORMPOSSOURCE_PeriodicWorld UMETA(DisplayName="Periodic World Space"),
	
	/** Translated world space, i.e. world space rotation and scale but with a position relative to the camera */
	TRANSFORMPOSSOURCE_TranslatedWorld  UMETA(DisplayName="Camera Relative World Space"),

	/** First person "space", which can be thought of as a transform that is applied to a position in translated world space. */
	TRANSFORMPOSSOURCE_FirstPersonTranslatedWorld  UMETA(DisplayName = "First Person Space (Camera Relative World Space)"),

	/** View space (differs from camera space in the shadow passes) */
	TRANSFORMPOSSOURCE_View  UMETA(DisplayName="View Space"),

	/** Camera space */
	TRANSFORMPOSSOURCE_Camera  UMETA(DisplayName="Camera Space"),

	/** Particle space, deprecated value will be removed in a future release use instance space. */
	TRANSFORMPOSSOURCE_Particle UMETA(Hidden, DisplayName = "Mesh Particle Space"),

	/** Instance space (used to provide per instance transform, i.e. for Instanced Static Mesh / Particles). */
	TRANSFORMPOSSOURCE_Instance UMETA(DisplayName = "Instance & Particle Space"),

	TRANSFORMPOSSOURCE_MAX,
};
