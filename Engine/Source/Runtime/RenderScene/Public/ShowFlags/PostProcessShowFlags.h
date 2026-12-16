// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EngineShowFlags.h"

#define POST_PROCESS_SHOW_FLAGS(Flag, FixedFlag) \
	/** Bloom, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(Bloom, NSLOCTEXT("UnrealEd", "BloomSF", "Bloom")) \
	/** Local Exposure, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(LocalExposure, NSLOCTEXT("UnrealEd", "LocalExposureSF", "Local Exposure")) \
	/** HDR->LDR conversion is done through a tone mapper (otherwise linear mapping is used) */ \
	FixedFlag(1, Tonemapper, NSLOCTEXT("UnrealEd", "TonemapperSF", "Tonemapper")) \
	/** Human like eye simulation to adapt to the brightness of the view, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(EyeAdaptation, NSLOCTEXT("UnrealEd", "EyeAdaptationSF", "Eye Adaptation"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Image based lens flares (Simulate artifact of reflections within a camera system) */ \
	FixedFlag(1, LensFlares, NSLOCTEXT("UnrealEd", "LensFlaresSF", "Lens Flares"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Lens distortion (Simulate the distortion of light through the lens onto the filmback) */ \
	FixedFlag(1, LensDistortion, NSLOCTEXT("UnrealEd", "LensDistortionSF", "Lens Distortion")) \
	/** Darkens the screen borders (Camera artifact and artistic effect) */ \
	Flag(Vignette, NSLOCTEXT("UnrealEd", "VignetteSF", "Vignette"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Fine film grain */ \
	FixedFlag(1, Grain, NSLOCTEXT("UnrealEd", "GrainSF", "Grain"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** like bloom dirt mask */ \
	FixedFlag(1, CameraImperfections, NSLOCTEXT("UnrealEd", "CameraImperfectionsSF", "Camera Imperfections"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Color correction after tone mapping */ \
	FixedFlag(1, ColorGrading, NSLOCTEXT("UnrealEd", "ColorGradingSF", "Color Grading"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Depth of Field */ \
	Flag(DepthOfField, NSLOCTEXT("UnrealEd", "DepthOfFieldSF", "Depth Of Field"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** MotionBlur, for now only camera motion blur, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(MotionBlur, NSLOCTEXT("UnrealEd", "MotionBlurSF", "Motion Blur"), .DefaultOn = EShowFlagInitModes::Game) \
	/** Post processing color fringe (chromatic aberration) */ \
	FixedFlag(1, SceneColorFringe, NSLOCTEXT("UnrealEd", "SceneColorFringeSF", "Scene Color Fringe")) \
	/** Post processing filmic tone curve and expand gamut */ \
	Flag(ToneCurve, NSLOCTEXT("UnrealEd", "ToneCurveSF", "Tone Curve")) \
	/** Render the PostProcess Material */ \
	FixedFlag(1, PostProcessMaterial, NSLOCTEXT("UnrealEd", "PostProcessMaterialSF", "Post Process Material"), .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Distortion of output for HMD devices, not fixed in Shipping because USceneCaptureComponent needs that */ \
	Flag(HMDDistortion, NSLOCTEXT("UnrealEd", "HMDDistortionSF", "HMD Distortion"), .DefaultOn = EShowFlagInitModes::None, .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** Invert the alpha channel at tne end of post processing. */ \
	Flag(AlphaInvert, NSLOCTEXT("UnrealEd", "AlphaInvertSF", "Invert Alpha Channel"), .DefaultOn = EShowFlagInitModes::None) \
	/** Any Anti-aliasing e.g. FXAA, Temporal AA, not fixed in Shipping because it's exposed in SceneCapture */ \
	Flag(AntiAliasing, NSLOCTEXT("UnrealEd", "AntiAliasingSF", "Anti-aliasing"), .Group = SFG_Normal) \
	/** Only used in AntiAliasing is on, true:uses Temporal AA, otherwise FXAA, not fixed in Shipping because it's exposed in SceneCapture  */ \
	Flag(TemporalAA, NSLOCTEXT("UnrealEd", "TemporalAASF", "Temporal AA (instead FXAA)"), .Group = SFG_Advanced, .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** If Translucency should be rendered into a separate RT and composited without DepthOfField, can be disabled in the materials (affects sorting), not fixed in Shipping because USceneCaptureComponent needs that */ \
	Flag(SeparateTranslucency, NSLOCTEXT("UnrealEd", "SeparateTranslucencySF", "Separate Translucency"), .Group = SFG_Advanced, .PresetModes = EShowFlagPresetModes::AdvancedFeature) \
	/** Render Post process (screen space) distortion/refraction */ \
	FixedFlag(1, Refraction, NSLOCTEXT("UnrealEd", "RefractionSF", "Refraction"), .Group = SFG_Developer, .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** Usually set in game or when previewing cinematics but not in editor, used for motion blur or any kind of rendering features that rely on the former frame */ \
	Flag(CameraInterpolation, NSLOCTEXT("UnrealEd", "CameraInterpolationSF", "Camera Interpolation"), .Group = SFG_Hidden) \
	/** Directly render motion vectors and motion vector depth for OpenXR extensions when normal velocity rendering is unsupported. Motion vectors/depth must be in Vulkan NDC-space and can be requested at any size. */ \
	Flag(StereoMotionVectors, NSLOCTEXT("UnrealEd", "MotionVectorsSF", "Render Stereo Motion Vectors for OpenXR"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden) \
	/** Affects all postprocessing features, depending on viewmode this is on or off, not fixed in Shipping because it's used by ReflectionEnvironmentCapture */ \
	Flag(PostProcessing, NSLOCTEXT("UnrealEd", "PostProcessingSF", "Post-processing"), .Group = SFG_Hidden, .PresetModes = EShowFlagPresetModes::OffWithDisableFeaturesForUnlit) \
	/** If Screen Percentage should be applied.  */ \
	Flag(ScreenPercentage, NSLOCTEXT("UnrealEd", "ScreenPercentageSF", "Screen Percentage"), .DefaultOn = EShowFlagInitModes::Game, .Group = SFG_Hidden, .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures) \
	/** Whether to render in stereoscopic 3d, not fixed in Shipping because it's used by StereoRendering */ \
	Flag(StereoRendering, NSLOCTEXT("UnrealEd", "StereoRenderingSF", "Stereoscopic Rendering"), .DefaultOn = EShowFlagInitModes::None, .Group = SFG_Hidden, .PresetModes = EShowFlagPresetModes::OffWithDisableAdvancedFeatures)

UE_DECLARE_MODULAR_SHOW_FLAGS(FPostProcessShowFlags, POST_PROCESS_SHOW_FLAGS, RENDERSCENE_API)
#undef POST_PROCESS_SHOW_FLAGS
