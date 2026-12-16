// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define PRIMITIVE_SHOW_FLAGS(Flag, FixedFlag) \
	/** Any rendering/buffer clearing  (good for benchmarking and for pausing rendering while the app is not in focus to save cycles). */ \
	Flag(Rendering, NSLOCTEXT("UnrealEd", "RenderingSF", "Any Rendering"), .Group = SFG_Hidden) /* do not make it FIXED_IN_SHIPPING, used by Oculus plugin. */ \
	/** Not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(StaticMeshes, NSLOCTEXT("UnrealEd", "StaticMeshesSF", "Static Meshes"), .Group = SFG_Normal) \
	/** if SkeletalMeshes are getting rendered, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(SkeletalMeshes, NSLOCTEXT("UnrealEd", "SkeletalMeshesSF", "Skeletal Meshes"), .Group = SFG_Normal) \
	/** Draw Nanite meshes */ \
	Flag(NaniteMeshes, NSLOCTEXT("UnrealEd", "NaniteMeshesSF", "Meshes"), .Group = SFG_Nanite) \
	/** Draw Nanite streaming geometry */ \
	Flag(NaniteStreamingGeometry, NSLOCTEXT("UnrealEd", "NaniteStreamingGeometrySF", "Streaming Geometry"), .Group = SFG_Nanite) \
	/** Draws instanced static meshes that are not foliage or grass, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(InstancedStaticMeshes, NSLOCTEXT("UnrealEd", "InstancedStaticMeshesSF", "Instanced Static Meshes")) \
	/** Draws instanced foliage, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(InstancedFoliage, NSLOCTEXT("UnrealEd", "InstancedFoliageSF", "Foliage")) \
	/** Draws instanced grass, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(InstancedGrass, NSLOCTEXT("UnrealEd", "InstancedGrassSF", "Grass")) \
	/** Not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Landscape, NSLOCTEXT("UnrealEd", "LandscapeSF", "Landscape"), .Group = SFG_Normal) \
	/** Draws BSP brushes (in game or editor textured triangles usually with lightmaps), not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(BSP, NSLOCTEXT("UnrealEd", "BSPSF", "BSP"), .Group = SFG_Normal) \
	/** needed for VMI_BrushWireframe and VMI_LitLightmapDensity, Draws BSP triangles */ \
	FixedFlag(1, BSPTriangles, NSLOCTEXT("UnrealEd", "BSPTrianglesSF", "BSP Triangles"), .Group = SFG_Hidden) \
	/** Decal rendering, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Decals, NSLOCTEXT("UnrealEd", "DecalsSF", "Decals"), .Group = SFG_Normal) \
	/** Particles, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Particles, NSLOCTEXT("UnrealEd", "ParticlesSF", "Particle Sprites"), .Group = SFG_Normal) \
	/** Render TextRenderComponents (3D text), not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(TextRender, NSLOCTEXT("UnrealEd", "TextRenderSF", "Render (3D) Text")) \
	/** Draw billboard components */ \
	FixedFlag(1, BillboardSprites, NSLOCTEXT("UnrealEd", "BillboardSpritesSF", "Billboard Sprites")) \
	/** Render Paper2D sprites, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Paper2DSprites, NSLOCTEXT("UnrealEd", "Paper2DSpritesSF", "Paper 2D Sprites")) \
	/** If false, hair geometry won't be rendered. */ \
	Flag(Hair, NSLOCTEXT("UnrealEd", "HairSF", "Hair"), .Group = SFG_Normal) \
	/** If WidgetComponents should be rendered in the scene */ \
	Flag(WidgetComponents, NSLOCTEXT("UnrealEd", "WidgetComponentsSF", "Widget Components"), .Group = SFG_Normal) \
	/** If media planes should be shown */ \
	Flag(MediaPlanes, NSLOCTEXT("UnrealEd", "MediaPlanesSF", "Media Planes"), .Group = SFG_Normal) \
	/** Show Vertex Colors */ \
	FixedFlag(0, VertexColors, NSLOCTEXT("UnrealEd", "VertexColorsSF", "Vertex Colors"), .DefaultOn = EShowFlagInitModes::None) \
	/** Show Physical Material Masks */ \
	FixedFlag(0, PhysicalMaterialMasks, NSLOCTEXT("UnrealEd", "PhysicalMaterialMasksSF", "Physical Material Masks"), .DefaultOn = EShowFlagInitModes::None) \
	/** Allows primitive alpha holdout rendering. Note that the "Support Primitive Alpha Holdout" project setting first needs to be enabled for the deferred renderer. */ \
	Flag(AllowPrimitiveAlphaHoldout, NSLOCTEXT("UnrealEd", "AllowPrimitiveAlphaHoldoutSF", "Allow Primitive Alpha Holdout")) \
	/** Show objects even if they should be distance culled, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(DistanceCulledPrimitives, NSLOCTEXT("UnrealEd", "DistanceCulledPrimitivesSF", "Distance Culled Primitives"), .DefaultOn = EShowFlagInitModes::Editor, .Group = SFG_Hidden) \
	/** Use LOD parenting, MinDrawDistance, etc. If disabled, will show LOD parenting lines */ \
	Flag(LOD, NSLOCTEXT("UnrealEd", "LODSF", "LOD Parenting")) \
	/** Render translucency, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Translucency, NSLOCTEXT("UnrealEd", "TranslucencySF", "Translucency"), .Group = SFG_Normal) \
	/** needed for VMI_Wireframe and VMI_BrushWireframe */ \
	FixedFlag(0, Wireframe, NSLOCTEXT("UnrealEd", "WireframeSF", "Wireframe"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	FixedFlag(1, Materials, NSLOCTEXT("UnrealEd", "MaterialsSF", "Materials"), .Group = SFG_Hidden)

UE_DECLARE_MODULAR_SHOW_FLAGS(FPrimitiveShowFlags, PRIMITIVE_SHOW_FLAGS, RENDERSCENE_API)
#undef PRIMITIVE_SHOW_FLAGS
