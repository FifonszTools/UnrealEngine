// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define EDITOR_SHOW_FLAGS(Flag, FixedFlag) \
	/** To show the grid in editor (grey lines and red dots) */ \
	FixedFlag(0, Grid, NSLOCTEXT("UnrealEd", "GridSF", "Grid"), .DefaultOn = EShowFlagInitModes::Editor, .Group = SFG_Normal) \
	/** To show the snap in editor (only for editor view ports, red dots) */ \
	FixedFlag(0, Snap, NSLOCTEXT("UnrealEd", "SnapSF", "Snap"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** for the Editor */ \
	FixedFlag(0, Pivot, NSLOCTEXT("UnrealEd", "PivotSF", "Pivot"), .DefaultOn = EShowFlagInitModes::Editor | EShowFlagInitModes::VREditing, .Group = SFG_Hidden) \
	/** Selection rendering, could be useful in game as well */ \
	FixedFlag(0, Selection, NSLOCTEXT("UnrealEd", "SelectionSF", "Selection"), .DefaultOn = EShowFlagInitModes::Editor | EShowFlagInitModes::VREditing, .bCanBeToggledInEditor = false) \
	/** Outline around selected objects in the editor */ \
	FixedFlag(0, SelectionOutline, NSLOCTEXT("UnrealEd", "SelectionOutlineSF", "Selection Outline"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Draws mode specific gizmos and controls in the viewports (should only be set on viewport clients that are editing the level itself) */ \
	FixedFlag(0, ModeWidgets, NSLOCTEXT("UnrealEd", "ModeWidgetsSF", "Mode Gizmos"), .DefaultOn = EShowFlagInitModes::Editor) \
	/** Spline rendering */ \
	FixedFlag(0, Splines, NSLOCTEXT("UnrealEd", "SplinesSF", "Splines"), .DefaultOn = EShowFlagInitModes::Editor) \
	/** Draws Volumes */ \
	FixedFlag(0, Volumes, NSLOCTEXT("UnrealEd", "VolumesSF", "Volumes"), .DefaultOn = EShowFlagInitModes::Editor) \
	/** show editor (wireframe) brushes, not fixed in Shipping because it's exposed in SceneCapture */ \
	FixedFlag(0, Brushes, NSLOCTEXT("UnrealEd", "BrushesSF", "Brushes"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** if the builder brush (editor) is getting rendered */ \
	FixedFlag(0, BuilderBrush, NSLOCTEXT("UnrealEd", "BuilderBrushSF", "Builder Brush"), .Group = SFG_Hidden) \
	/** Colors BSP based on model component association */ \
	FixedFlag(0, BSPSplit, NSLOCTEXT("UnrealEd", "BSPSplitSF", "BSP Split"), .DefaultOn = EShowFlagInitModes::None) \
	/** If false, camera's are not shown in the viewport (but are enabled and available for use). */ \
	Flag(Cameras, NSLOCTEXT("UnrealEd", "CamerasSF", "Cameras"), .Group = SFG_Normal) \
	/** Draws camera frustums */ \
	FixedFlag(0, CameraFrustums, NSLOCTEXT("UnrealEd", "CameraFrustumsSF", "Camera Frustums"), .DefaultOn = EShowFlagInitModes::None) \
	/** Render safe frames bars*/ \
	FixedFlag(0, CameraAspectRatioBars, NSLOCTEXT("UnrealEd", "CameraAspectRatioBarsSF", "Camera Aspect Ratio Bars"), .DefaultOn = EShowFlagInitModes::None) \
	/** Render safe frames */ \
	FixedFlag(1, CameraSafeFrames, NSLOCTEXT("UnrealEd", "CameraSafeFramesSF", "Camera Safe Frames"), .DefaultOn = EShowFlagInitModes::None) \
	/** Draw sound actor radii */ \
	FixedFlag(0, AudioRadius, NSLOCTEXT("UnrealEd", "AudioRadiusSF", "Audio Radius"), .DefaultOn = EShowFlagInitModes::Editor) \
	/** Draw force feedback radii */ \
	FixedFlag(0, ForceFeedbackRadius, NSLOCTEXT("UnrealEd", "ForceFeedbackSF", "Force Feedback Radius")) \
	FixedFlag(0, LightRadius, NSLOCTEXT("UnrealEd", "LightRadiusSF", "Light Radius"), .DefaultOn = EShowFlagInitModes::Editor, .bCanBeToggledInEditor = false) \
	/** Draw lines to lights affecting this mesh if its selected. */ \
	FixedFlag(0, LightInfluences, NSLOCTEXT("UnrealEd", "LightInfluencesSF", "Light Influences"), .DefaultOn = EShowFlagInitModes::None, .bCanBeToggledInEditor = false) \
	/** Displays large clickable icons on static mesh vertices, only needed for the editor */ \
	FixedFlag(0, LargeVertices, NSLOCTEXT("UnrealEd", "LargeVerticesSF", "Large Vertices"), .DefaultOn = EShowFlagInitModes::None, .bCanBeToggledInEditor = false) \
	/** Complex cover rendering */ \
	FixedFlag(0, Cover, NSLOCTEXT("UnrealEd", "CoverSF", "Cover"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Grey out actors which do not belong to the currently edited LevelInstance */ \
	FixedFlag(0, VisualizeLevelInstanceEditing, NSLOCTEXT("UnrealEd", "VisualizeLevelInstanceEditingSF", "Visualize Level Instance Editing"), .Group = SFG_Visualize) \
	/** Used to determine whether there are any editing LevelInstances to enable the post processing pass */ \
	FixedFlag(0, EditingLevelInstance, NSLOCTEXT("UnrealEd", "EditingLevelInstanceSF", "Editing LevelInstance"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Transient) \
	/** CompositeEditorPrimitives has been removed: editor primitives are always composited through the authoring overlay. Use AuthoringOverlay or EditorPrimitives instead. */ \
	FixedFlag(0, CompositeEditorPrimitives, NSLOCTEXT("UnrealEd", "CompositeEditorPrimitivesSF", "Composite Editor Primitives"), .Group = SFG_Hidden) \
	/** Determines whether occluded portions of editor primitives are drawn opaquely on top, or dithered when they are occluded */ \
	FixedFlag(0, OpaqueCompositeEditorPrimitives, NSLOCTEXT("UnrealEd", "OpaqueCompositeEditorPrimitives", "Make Composite Editor Primitives Opaque"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Developer) \
	/** Whether to draw editor primitives (gizmos, view elements, editor-only primitive elements) into the authoring overlay. */ \
	Flag(EditorPrimitives, NSLOCTEXT("UnrealEd", "EditorPrimitivesSF", "Editor Primitives"), .Group = SFG_Developer) \
	/** Whether to render the authoring overlay (selection outline, editor primitives and debug primitives) */ \
	Flag(AuthoringOverlay, NSLOCTEXT("UnrealEd", "AuthoringOverlaySF", "Authoring Overlay"), .Group = SFG_Developer) \
	/** if this is a vr editing viewport, needed? */ \
	FixedFlag(0, VREditing, NSLOCTEXT("UnrealEd", "VREditSF", "VR Editing"), .DefaultOn = EShowFlagInitModes::VREditing, .Group = SFG_Hidden) \
	/** Show the current mask being used by the highres screenshot capture */ \
	FixedFlag(0, HighResScreenshotMask, NSLOCTEXT("UnrealEd", "HighResScreenshotMaskSF", "High Res Screenshot Mask"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Transient, .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** Special: Allows to hide objects in the editor, is evaluated per primitive */ \
	FixedFlag(0, Editor, NSLOCTEXT("UnrealEd", "EditorSF", "Editor"), .DefaultOn = EShowFlagInitModes::Editor | EShowFlagInitModes::VREditing, .Group = SFG_Hidden, .bCanBeToggledInEditor = false) \
	/** In the filled view modeModeWidgetss, render mesh edges as well as the filled surfaces. */ \
	FixedFlag(0, MeshEdges, NSLOCTEXT("UnrealEd", "MeshEdgesSF", "Mesh Edges"), .DefaultOn = EShowFlagInitModes::None) \
	/** Draws each hit proxy in the scene with a different color, for now only available in the editor */ \
	FixedFlag(0, HitProxies, NSLOCTEXT("UnrealEd", "HitProxiesSF", "Hit Proxies"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Developer, .bCanBeToggledInEditor = false) \
	/** if this is a game viewport, needed? */ \
	Flag(Game, NSLOCTEXT("UnrealEd", "GameSF", "Game"), .DefaultOn = EShowFlagInitModes::Game, .Group = SFG_Hidden, .bCanBeToggledInEditor = false) \
	/** Render objects with colors based on what the actors coloring handlers provides */ \
	FixedFlag(0, ActorColoration, NSLOCTEXT("UnrealEd", "ActorColorationSF", "Actor Coloration"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Transient)

UE_DECLARE_MODULAR_SHOW_FLAGS(FEditorShowFlags, EDITOR_SHOW_FLAGS, RENDERSCENE_API)
#undef EDITOR_SHOW_FLAGS
