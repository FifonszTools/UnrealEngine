// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define DEBUG_SHOW_FLAGS(Flag, FixedFlag) \
	/** to allow to disable visualizetexture for some editor rendering (e.g. thumbnail rendering) */ \
	Flag(OnScreenDebug, NSLOCTEXT("UnrealEd", "OnScreenDebugSF", "On Screen Debug"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** Visualize vector fields. */ \
	FixedFlag(0, VectorFields, NSLOCTEXT("UnrealEd", "VectorFieldsSF", "Vector Fields"), .DefaultOn = EShowFlagInitModes::None) \
	/** Highlight materials that indicate performance issues or show unrealistic materials */ \
	FixedFlag(0, GBufferHints, NSLOCTEXT("UnrealEd", "GBufferHintsSF", "GBuffer Hints (material attributes)"), .DefaultOn = EShowFlagInitModes::None) \
	/** Whether to render elements drawn through the debug PDI interface. */ \
	Flag(CompositeDebugPrimitives, NSLOCTEXT("UnrealEd", "CompositeDebugPrimitivesSF", "Composite Debug Primitives"), .DefaultOn = UE_ENABLE_DEBUG_DRAWING ? EShowFlagInitModes::All : EShowFlagInitModes::None) \
	/** calls debug drawing for AIs */ \
	FixedFlag(0, DebugAI, NSLOCTEXT("UnrealEd", "DebugAISF", "AI Debug"), .DefaultOn = EShowFlagInitModes::None) \
	/** calls debug drawing for whatever LogVisualizer wants to draw */ \
	FixedFlag(0, VisLog, NSLOCTEXT("UnrealEd", "VisLogSF", "Log Visualizer")) \
	/** used by gameplay debugging components to debug-draw on screen */ \
	FixedFlag(0, GameplayDebug, NSLOCTEXT("UnrealEd", "GameplayDebugSF", "Gameplay Debug")) \
	/** Draw the bones of all skeletal meshes */ \
	FixedFlag(0, Bones, NSLOCTEXT("UnrealEd", "BoneSF", "Bones"), .DefaultOn = EShowFlagInitModes::None) \
	/** Draw debug rendering from the Dedicated Server during Play In Editor (with Use Dedicated Server checked) in this client viewport */ \
	FixedFlag(0, ServerDrawDebug, NSLOCTEXT("UnrealEd", "ServerDrawDebugSF", "Dedicated Server Debug Drawing"), .DefaultOn = EShowFlagInitModes::None) \
	/** Draw in the main pass the primitives that would normally only contribute to runtime virtual textures. */ \
	FixedFlag(0, VirtualTexturePrimitives, NSLOCTEXT("UnrealEd", "VirtualTexturePrimitivesSF", "Virtual Texture Primitives"), .DefaultOn = EShowFlagInitModes::None) \
	/** Enables ShaderPrint functionality that is used for debug printing from shaders (e.g. 'Nanitestats' command). Disable this for certain editor rendering (e.g. thumbnail rendering) */ \
	Flag(ShaderPrint, NSLOCTEXT("UnrealEd", "ShaderPrint", "Shader Print"), .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** whether to draw navigation data */ \
	FixedFlag(0, Navigation, NSLOCTEXT("UnrealEd", "NavigationSF", "Navigation"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Normal) \
	/** Collision drawing */ \
	FixedFlag(0, Collision, NSLOCTEXT("UnrealEd", "CollisionWireFrame", "Collision"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Normal) \
	FixedFlag(0, Bounds, NSLOCTEXT("UnrealEd", "BoundsSF", "Bounds"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Advanced) \
	/** Render joint limits */ \
	FixedFlag(0, Constraints, NSLOCTEXT("UnrealEd", "ConstraintsSF", "Constraints"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Advanced) \
	/** Render mass debug data */ \
	FixedFlag(0, MassProperties, NSLOCTEXT("UnrealEd", "MassPropertiesSF", "Mass Properties"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Advanced) \
	/** Render streaming bounding volumes for the currently selected texture */ \
	FixedFlag(0, StreamingBounds, NSLOCTEXT("UnrealEd", "StreamingBoundsSF", "Streaming Bounds"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Advanced) \
	/** Disable hardware occlusion queries, similar to setting r.AllowOcclusionQueries=0, but just for this scene. */ \
	Flag(DisableOcclusionQueries, NSLOCTEXT("UnrealEd", "DisableOcclusionQueries", "Disable Hardware Occlusion Queries"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Input Debug Visualizer */ \
	FixedFlag(0, InputDebugVisualizer, NSLOCTEXT("UnrealEd", "InputDebugVisualizer", "Input Debug Visualizer"), .Group = SFG_Hidden)

UE_DECLARE_MODULAR_SHOW_FLAGS(FDebugShowFlags, DEBUG_SHOW_FLAGS, RENDERSCENE_API)
#undef DEBUG_SHOW_FLAGS
