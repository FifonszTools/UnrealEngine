// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "ConvexVolume.h"
#include "DebugViewModeHelpers.h"
#include "DynamicRenderScaling.h"
#include "Engine/Scene.h"
#include "EngineDefines.h"
#include "FinalPostProcessSettings.h"
#include "GameTime.h"
#include "Interfaces/Interface_PostProcessVolume.h"
#include "Math/MirrorMatrix.h"
#include "PrimitiveComponentId.h"
#include "RenderResource.h"
#include "SceneTypes.h"
#include "SceneViewOwner.h"
#include "SceneViewProjectionData.h"
#include "ShowFlags.h"
#include "SplitScreenDebug.h"
#include "StereoRendering.h"
#include "StereoRenderUtils.h"
#include "ViewDefinitions.h"
#include "ViewMatrices.h"
#include "ViewUniformShaderParameters.h"
#include "ViewUniformShaderParametersSetup.h"
#include "ShaderParameterMacros.h"
#include "StructUtils/InstancedStruct.h"

#include <type_traits>

class FSceneView;
class FSceneInterface;
class FSceneViewFamily;
class FSceneViewStateInterface;
class FViewElementDrawer;
class ISceneViewExtension;
class FVolumetricFogViewResources;
class ISceneRenderer;
class ISpatialUpscaler;
struct FMinimalViewInfo;
namespace UE::Renderer::Requests
{
	class FRequest;
}
namespace UE::RenderViewportFeedback
{
	class FCollector;
}

namespace UE::Renderer::Private
{

class ITemporalUpscaler;
class IMegaFilters;
}

class FRenderTarget;

/** Method used for primary screen percentage method. */
enum class EPrimaryScreenPercentageMethod
{
	// Add spatial upscale pass at the end of post processing chain, before the secondary upscale.
	SpatialUpscale,

	// Let temporal AA's do the upscale.
	TemporalUpscale,

	// No upscaling or up sampling, just output the view rect smaller.
	// This is useful for VR's render thread dynamic resolution with MSAA.
	RawOutput,
};

/**
 * Method used for second screen percentage method, that is a second spatial upscale pass at the
 * very end, independent of screen percentage show flag.
 */
enum class ESecondaryScreenPercentageMethod
{
	// Helpful to work on aliasing issue on HighDPI monitors.
	NearestSpatialUpscale,

	// Upscale to simulate smaller pixel density on HighDPI monitors.
	LowerPixelDensitySimulation,

	// TODO: Same config as primary upscale?
};

// Construction parameters for a FSceneView
struct FSceneViewInitOptions : public FSceneViewProjectionData
{
	const FSceneViewFamily* ViewFamily;
	FSceneViewStateInterface* SceneViewStateInterface;
	FSceneViewStateInterface* ExposureSceneViewStateInterface;
	FSceneViewOwner ViewActor; // TODO: Rename to ViewOwner
#if UE_ALLOW_SPLITSCREEN_DEBUG
	// Where split screen debug orbits its yawed views; set only while r.SplitScreenDebug.Enable and r.SplitScreenDebug.Orbit are on
	TOptional<FVector> SplitScreenDebugOrbitPivot;
#endif
	int32 PlayerIndex;
	FViewElementDrawer* ViewElementDrawer;

	FLinearColor BackgroundColor;
	FLinearColor OverlayColor;
	FLinearColor ColorScale;
	FLinearColor SkylightScale;

	/** For stereoscopic rendering, whether or not this is a full pass, or a primary / secondary pass */
	EStereoscopicPass StereoPass;

	/** For stereoscopic rendering, a unique index to identify the view across view families */
	int32 StereoViewIndex;

	/** Conversion from world units (uu) to meters, so we can scale motion to the world appropriately */
	float WorldToMetersScale;

	/** The view origin and rotation without any stereo offsets applied to it */
	FVector ViewLocation;
	FRotator ViewRotation;

	TSet<FPrimitiveComponentId> HiddenPrimitives;

	/** The primitives which are visible for this view. If the array is not empty, all other primitives will be hidden. */
	TOptional<TSet<FPrimitiveComponentId>> ShowOnlyPrimitives;

	// -1,-1 if not setup
	FIntPoint CursorPos;

	float LODDistanceFactor;

	/** If > 0, overrides the view's far clipping plane with a plane at the specified distance. */
	float OverrideFarClippingPlaneDistance;

	/** World origin offset value. Non-zero only for a single frame when origin is rebased */
	FVector OriginOffsetThisFrame;

	/** Was there a camera cut this frame? */
	bool bInCameraCut;

	/** Whether to use FOV when computing mesh LOD. */
	bool bUseFieldOfViewForLOD;

	/** Actual field of view and that desired by the camera originally */
	float FOV;
	float DesiredFOV;

	/** Parameters controlling the rendering (FOV and scale) of first person primitives. */
	FFirstPersonParameters FirstPersonParams;

#if WITH_EDITOR
	/** Sequencer playback status for this view, used by inter frame effects such as motion blur. */
	ESequencerState SequencerState = ESS_None;
#endif

	/** Whether this view is being used to render a scene capture. */
	bool bIsSceneCapture;

	/** Whether the scene capture is a cube map (bIsSceneCapture will also be set). */
	bool bIsSceneCaptureCube;

	/** Whether this view uses ray tracing, for views that are used to render a scene capture. */
	bool bSceneCaptureUsesRayTracing;

	/** Whether this view is being used to render a reflection capture. */
	bool bIsReflectionCapture;

	/** Whether this view is being used to render a planar reflection. */
	bool bIsPlanarReflection;

	/** Whether this view should be excluded from extent history tracking. */
	bool bExcludeFromSceneTextureExtents = false;

	/** If > 0, overrides the view's resolution fraction. */
	float OverridePrimaryResolutionFraction;

	/** Resolution fraction that scales with the amount of overscan in the view */
	float OverscanResolutionFraction = 1.0f;

	/** Fraction of the view to crop to during the secondary upscale pass, with 1.0 meaning no crop */
	float CropFraction = 1.0f;

	/**
	 * The fraction for each edge between 0.0 and 1.0 of the view to crop to during the final post process upscale, with 1.0 meaning no crop.
	 * By convention, X is the left edge, Y is the right edge, Z is the top edge, and W is the bottom edge. Stacks with uniform CropFraction.
	 */
	FVector4f AsymmetricCropFraction = FVector4f::One();

	/**
	 * Optional explicit ShaderPlatform. When set to a value other than SP_NumPlatforms,
	 * FSceneView uses it directly. Otherwise FSceneView falls back to
	 * ViewFamily->GetShaderPlatform() (or GMaxRHIShaderPlatform when ViewFamily is null).
	 */
	EShaderPlatform ShaderPlatform;

	/** Desired buffer usage.  Defaults to UniformBuffer_SingleFrame, override to UniformBuffer_MultiFrame or UniformBuffer_SingleDraw if needed*/
	EUniformBufferUsage BufferUsage = UniformBuffer_SingleFrame;

#if WITH_EDITOR
	/** default to 0'th view index, which is a bitfield of 1 */
	uint64 EditorViewBitflag;

	/** Whether game screen percentage should be disabled. */
	bool bDisableGameScreenPercentage;
#endif

	FSceneViewInitOptions()
		: ViewFamily(NULL)
		, SceneViewStateInterface(NULL)
		, ExposureSceneViewStateInterface(NULL)
		, PlayerIndex(INDEX_NONE)
		, ViewElementDrawer(NULL)
		, BackgroundColor(FLinearColor::Transparent)
		, OverlayColor(FLinearColor::Transparent)
		, ColorScale(FLinearColor::White)
		, SkylightScale(FLinearColor::White)
		, StereoPass(EStereoscopicPass::eSSP_FULL)
		, StereoViewIndex(INDEX_NONE)
		, WorldToMetersScale(100.f)
		, ViewLocation(ForceInitToZero)
		, ViewRotation(ForceInitToZero)
		, CursorPos(-1, -1)
		, LODDistanceFactor(1.0f)
		, OverrideFarClippingPlaneDistance(-1.0f)
		, OriginOffsetThisFrame(ForceInitToZero)
		, bInCameraCut(false)
		, bUseFieldOfViewForLOD(true)
		, FOV(90.f)
		, DesiredFOV(90.f)
		, FirstPersonParams()
		, bIsSceneCapture(false)
		, bIsSceneCaptureCube(false)
		, bSceneCaptureUsesRayTracing(false)
		, bIsReflectionCapture(false)
		, bIsPlanarReflection(false)
		, OverridePrimaryResolutionFraction(-1.0)
		, ShaderPlatform(SP_NumPlatforms)
#if WITH_EDITOR
		, EditorViewBitflag(1)
		, bDisableGameScreenPercentage(false)
		//@TODO: , const TBitArray<>& InSpriteCategoryVisibility=TBitArray<>()
#endif
	{
	}

	// Lets FViewMatrices be constructed from the view's init options
	operator FViewMatrices::FMinimalInitializer() const
	{
		return FViewMatrices::FMinimalInitializer
		{
			.ViewRotationMatrix = ViewRotationMatrix,
			.ProjectionMatrix = ProjectionMatrix,
			.ViewOrigin = ViewOrigin,
			.ConstrainedViewRect = GetConstrainedViewRect(),
			.CameraToViewTarget = CameraToViewTarget,
			.StereoPass = StereoPass,
			.FirstPersonParams = FirstPersonParams,
		};
	}
};


//////////////////////////////////////////////////////////////////////////

BEGIN_SHADER_PARAMETER_STRUCT(FContactShadowParameters, ENGINE_API)
	SHADER_PARAMETER(float, ContactShadowLength)
	SHADER_PARAMETER(uint32, bContactShadowLengthInWS)
	SHADER_PARAMETER(float, ContactShadowCastingIntensity)
	SHADER_PARAMETER(float, ContactShadowNonCastingIntensity)
END_SHADER_PARAMETER_STRUCT()

inline constexpr int MAX_MOBILE_SHADOWCASCADES = 4;

/** The uniform shader parameters for a mobile directional light and its shadow.
  * One uniform buffer will be created for the first directional light in each lighting channel.
  */
BEGIN_GLOBAL_SHADER_PARAMETER_STRUCT_WITH_CONSTRUCTOR(FMobileDirectionalLightShaderParameters, ENGINE_API)
	SHADER_PARAMETER_EX(FLinearColor, DirectionalLightColor, EShaderPrecisionModifier::Half)
	SHADER_PARAMETER_EX(FVector4f, DirectionalLightDirectionAndShadowTransition, EShaderPrecisionModifier::Half)
	SHADER_PARAMETER_EX(FVector4f, DirectionalLightShadowSize, EShaderPrecisionModifier::Half)
	SHADER_PARAMETER_EX(FVector4f, DirectionalLightDistanceFadeMADAndSpecularScale, EShaderPrecisionModifier::Half) // .z is used for SpecularScale, .w is for DiffuseScale
	SHADER_PARAMETER_EX(FVector4f, DirectionalLightShadowDistances, EShaderPrecisionModifier::Half)
	SHADER_PARAMETER_EX(FVector4f, DirectionalLightShadowDepthRange, EShaderPrecisionModifier::Half)
	SHADER_PARAMETER_ARRAY(FMatrix44f, DirectionalLightScreenToShadow, [MAX_MOBILE_SHADOWCASCADES])
	SHADER_PARAMETER(uint32, DirectionalLightNumCascades)
	SHADER_PARAMETER(uint32, DirectionalLightShadowMapChannelMask)
	SHADER_PARAMETER_TEXTURE(Texture2D, DirectionalLightShadowTexture)
	SHADER_PARAMETER_SAMPLER(SamplerState, DirectionalLightShadowSampler)
	SHADER_PARAMETER(uint32, ShadowedBits)
	SHADER_PARAMETER_STRUCT_INCLUDE(FContactShadowParameters, ContactShadow)
	SHADER_PARAMETER(uint32, DirectionalLightAffectsTranslucentLighting)
END_GLOBAL_SHADER_PARAMETER_STRUCT()

//////////////////////////////////////////////////////////////////////////

namespace EDrawDynamicFlags
{
	enum Type : int32
	{
		None = 0,
		ForceLowestLOD = 0x1,
		FarShadowCascade = 0x2,
	};
}

enum class EViewWaterIntersection : uint8
{
	OutsideWater,
	PossiblyIntersectingWater,
	InsideWater
};

enum class EColorChannelMask : int8
{
	All = INDEX_NONE,
	Red = 0,
	Green = 1,
	Blue = 2,
	Alpha = 3
};

// Hacky base class to avoid 8 bytes of padding after the vtable
class FSceneViewFixLayout
{
public:
	virtual ~FSceneViewFixLayout() = default;
};

/**
 * A projection from scene space into a 2D screen region.
 */
class FSceneView : public FSceneViewFixLayout
{
public:
	const FSceneViewFamily* Family;
	/** can be 0 (thumbnail rendering) */
	FSceneViewStateInterface* State;

	/** The uniform buffer for the view's parameters. This is only initialized in the rendering thread's copies of the FSceneView. */
	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer;

private:
	/** During GetDynamicMeshElements this will be the correct cull volume for shadow stuff */
	const FConvexVolume* DynamicMeshElementsShadowCullFrustum;
	/** If the above is non-null, a translation that is applied to world-space before transforming by one of the shadow matrices. */
	FVector		PreShadowTranslation;

	TSharedPtr<FConvexVolume> StereoCullingFrustum;
	void SetupViewFrustum();

public:
	FSceneViewInitOptions SceneViewInitOptions;
	
	/** The actor which is being viewed from. */
	FSceneViewOwner ViewActor; // TODO: Rename to ViewOwner
	 
	/** Player index this view is associated with or INDEX_NONE. */
	int32 PlayerIndex;

	/** An interaction which draws the view's interaction elements. */
	FViewElementDrawer* Drawer;

	/* Final position of the view in the final render target (in pixels), potentially constrained by an aspect ratio requirement (black bars) */
	const FIntRect UnscaledViewRect;

	/* Raw view size (in pixels), used for screen space calculations */
	FIntRect UnconstrainedViewRect;

	/** Maximum number of shadow cascades to render with. */
	int32 MaxShadowCascades;

	FViewMatrices ViewMatrices;

	/** Variables used to determine the view matrix */
	FVector		ViewLocation;
	FRotator	ViewRotation;
	FQuat		BaseHmdOrientation;
	FVector		BaseHmdLocation;
	float		WorldToMetersScale;
	TOptional<FTransform> PreviousViewTransform;

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	ENGINE_API const FViewMatrices& GetShadowViewMatrices() const;
#else
	const FViewMatrices& GetShadowViewMatrices() const { return ViewMatrices; }
#endif

	FMatrix ProjectionMatrixUnadjustedForRHI;

	FLinearColor BackgroundColor;
	FLinearColor OverlayColor;

	/** Color scale multiplier used during post processing */
	FLinearColor ColorScale;

	/** Color scale multiplier applied to sky light color */
	FLinearColor SkylightScale;

	/** For stereoscopic rendering, whether or not this is a full pass, or a left / right eye pass */
	EStereoscopicPass StereoPass;

	/** For stereoscopic rendering, unique index identifying the view across view families */
	int32 StereoViewIndex;

	/** For stereoscopic rendering, view family index of the primary view associated with this view */
	int32 PrimaryViewIndex;

	/** Allow cross GPU transfer for this view */
	bool bAllowCrossGPUTransfer;

	/** Use custom GPUmask */
	bool bOverrideGPUMask;

	/** The GPU nodes on which to render this view. */
	FRHIGPUMask GPUMask;

	/** Whether this view should render the first instance only of any meshes using instancing. */
	bool bRenderFirstInstanceOnly;

	// Whether to use FOV when computing mesh LOD.
	bool bUseFieldOfViewForLOD;

	// Whether this view should use an HMD hidden area mask where appropriate.
	bool bHMDHiddenAreaMaskActive = false;

	/** Actual field of view and that desired by the camera originally */
	float FOV;
	float DesiredFOV;

	EDrawDynamicFlags::Type DrawDynamicFlags;

	/**
	 * The buffer shown by the buffer visualization view mode. For viewport visualization only.
	 * To read a buffer, request its BufferMaterials.* endpoint instead, see UE::Renderer::BufferMaterials::Endpoints.
	 */
	FName BufferVisualizationViewMode;

	/** Current Nanite visualization mode */
	FName CurrentNaniteVisualizationMode;

	/** Current Lumen visualization mode */
	FName CurrentLumenVisualizationMode;

	/** Current MegaLights visualization mode */
	FName CurrentMegaLightsVisualizationMode;

	/** Current Substrate visualization mode */
	FName CurrentSubstrateVisualizationMode;

	/** Current Groom visualization mode */
	FName CurrentGroomVisualizationMode;

	/** Current Virtual Shadow Map visualization mode */
	FName CurrentVirtualShadowMapVisualizationMode;

	/** Current Virtual Texture visualization mode */
	FName CurrentVirtualTextureVisualizationMode;

	/** Current visualize calibration color material name */
	FName CurrentVisualizeCalibrationColorMaterialName;

	/** Current visualize calibration grayscale material name */
	FName CurrentVisualizeCalibrationGrayscaleMaterialName;

	/** Current visualize calibration custom material name */
	FName CurrentVisualizeCalibrationCustomMaterialName;

	/** Current GPU Skin Cache visualization mode*/
	FName CurrentGPUSkinCacheVisualizationMode;

#if WITH_EDITOR
	UE_DEPRECATED(6.0, "The Pixel Inspector samples through a scene view extension (see PixelInspectorSubsystem). The renderer no longer reads this flag.")
	bool bUsePixelInspector = false;
#endif //WITH_EDITOR

	/**
	* These can be used to override material parameters across the scene without recompiling shaders.
	* The last component is how much to include of the material's value for that parameter, so 0 will completely remove the material's value.
	*/
	FVector4f DiffuseOverrideParameter;
	FVector4f SpecularOverrideParameter;
	FVector4f NormalOverrideParameter;
	FVector2f RoughnessOverrideParameter;
	FVector2f AmbientOcclusionOverrideParameter;

    ENGINE_API void SetOverrideParameters(const FEngineShowFlags& EngineShowFlags);

	/** Mip bias to apply in material's samplers. */
	float MaterialTextureMipBias;

	/** The primitives which are hidden for this view. */
	TSet<FPrimitiveComponentId> HiddenPrimitives;

	/** The primitives which are visible for this view. If the array is not empty, all other primitives will be hidden. */
	TOptional<TSet<FPrimitiveComponentId>> ShowOnlyPrimitives;

	// Derived members.

	bool bAllowTemporalJitter;

	FConvexVolume ViewFrustum;

	const FConvexVolume& GetCullingFrustum() const
	{
		return StereoCullingFrustum ? *StereoCullingFrustum : ViewFrustum;
	}

	bool bHasNearClippingPlane;

	FPlane NearClippingPlane;

	float NearClippingDistance;

	/** Monoscopic culling origin, same as the view matrix origin in case of non-stereo */
	FVector CullingOrigin;

	/** true if ViewMatrix.Determinant() is negative. */
	bool bReverseCulling;

	/* Vector used by shaders to convert depth buffer samples into z coordinates in world space */
	FVector4f InvDeviceZToWorldZTransform;

	/** World origin offset value. Non-zero only for a single frame when origin is rebased */
	FVector OriginOffsetThisFrame;

	/** Multiplier for cull distance on objects */
	float LODDistanceFactor;

	/** Whether we did a camera cut for this view this frame. */
	bool bCameraCut;
	
	// -1,-1 if not setup
	FIntPoint CursorPos;

#if WITH_EDITOR
	/** Sequencer playback status for this view. */
	ESequencerState SequencerState;
#endif

	/** True if this scene was created from a game world. */
	bool bIsGameView;

	/** For sanity checking casts that are assumed to be safe. */
	bool bIsViewInfo;

	class FCustomRenderPassBase* CustomRenderPass = nullptr;

	/** Whether this view is being used to render a scene capture. */
	bool bIsSceneCapture;

	/** Whether the scene capture is a cube map (bIsSceneCapture will also be set). */
	bool bIsSceneCaptureCube;

	/** Whether to generate histogram eye adaptation from all view pixels, useful with a shared EyeAdaptationViewState.  Pixels for views must form a contiguous rect. */
	bool bEyeAdaptationAllViewPixels;

	/**
	 * Whether this view may use ray tracing, for views that are used to render a scene capture.  Use IsRayTracingAllowedForView()
	 * to test for ray tracing, not this bool.  Filled in based on the bUseRayTracingIfEnabled field in the scene capture component
	 * and r.RayTracing.SceneCaptures CVar (-1 == use value from component, 0 == disable globally, 1 == enable globally).
	 */
	bool bSceneCaptureUsesRayTracing;

	/** Whether this view is being used to render a reflection capture. */
	bool bIsReflectionCapture;

	/** Whether this view is being used to render a planar reflection. */
	bool bIsPlanarReflection;

	/** Whether this view is being used to render a runtime virtual texture. */
	bool bIsVirtualTexture;

	/** Whether this view is being used to render a high quality offline render */
	bool bIsOfflineRender;

	/** Whether to force two sided rendering for this view. */
	bool bRenderSceneTwoSided;

	/** Whether this view was created from a locked viewpoint. */
	bool bIsLocked;

	/** 
	 * Whether to only render static lights and objects.  
	 * This is used when capturing the scene for reflection captures, which aren't updated at runtime. 
	 */
	bool bStaticSceneOnly;

	/** DEPRECATED use IsInstancedStereo() instead. 
	 * True if instanced stereo is enabled. */
	bool bIsInstancedStereoEnabled;
	
	/* True if multi-view instanced stereo rendering is enabled. */
	bool bIsMobileMultiViewEnabled;

public:
	/** Number of views when using mobile multi view. */
	[[nodiscard]] ENGINE_API int32 GetMultiViewCount() const;
	
	/** True if the view should render as an instanced stereo pass */
	[[nodiscard]] ENGINE_API bool IsInstancedStereo() const;
	
	/** Whether the shaders are compiled with mobile multi view == true and thus expect texture arrays instead of a single texture */
	[[nodiscard]] ENGINE_API bool UsesMobileMultiViewShaders() const;
	
	/** Whether the shaders are compiled with instanced stereo == true and thus expect a single texture and an instanced view */
	[[nodiscard]] ENGINE_API bool UsesInstancedStereoShaders() const;
	
	/** Creates a texture or a texture array of the right size based on setup (texture array for mobile multi view shaders) */
	[[nodiscard]] ENGINE_API FRDGTextureDesc CreateStereoTextureDesc(FIntPoint Size, EPixelFormat Format, FClearValueBinding Clear, ETextureCreateFlags Flags) const;
	
private:
	/** Number of views for multiview scenarios. */
	uint32 MultiViewCount = 0;
	
public:

	/** True if we need to bind the instanced view uniform buffer parameters. */
	bool bShouldBindInstancedViewUB;

	/** True if any single-pass stereo mechanism is enabled (mobile multi view, instanced stereo multi-layer, or instanced stereo multi-viewport).
	 * Not related to the deprecated NVidia feature known as Single-Pass Stereo. */
	bool bIsSinglePassStereo;

	/** True if we need to force the camera to discard previous frames occlusion. Necessary for overlapped tile rendering
	 * where we discard previous frame occlusion because the projection matrix changes.
	 */
	bool bForceCameraVisibilityReset;

	/** Whether we should disable distance-based fade transitions for this frame (usually after a large camera movement.) */
	bool bDisableDistanceBasedFadeTransitions;

	/** Whether this view should be excluded from extent history tracking. */
	bool bExcludeFromSceneTextureExtents = false;

	/** True if we should force the path tracer to reset its internal accumulation state */
	bool bForcePathTracerReset;

	/** Sets an offset to the seed the path tracer is using. */
	int32 PathTracerSeedOffset;

	/** How far below the water surface this view is. -1 means the view is out of water. */
	float UnderwaterDepth;

	/** Whether the view intersects water. */
	EViewWaterIntersection WaterIntersection = EViewWaterIntersection::OutsideWater;

	/** Global clipping plane being applied to the scene, or all 0's if disabled.  This is used when rendering the planar reflection pass. */
	FPlane GlobalClippingPlane;

	/** Aspect ratio constrained view rect. In the editor, when attached to a camera actor and the camera black bar showflag is enabled, the normal viewrect 
	  * remains as the full viewport, and the black bars are just simulated by drawing black bars. This member stores the effective constrained area within the
	  * bars.
	 **/
	FIntRect CameraConstrainedViewRect;

	/** Sort axis for when TranslucentSortPolicy is SortAlongAxis */
	FVector TranslucentSortAxis;

	/** Translucent sort mode */
	TEnumAsByte<ETranslucentSortPolicy::Type> TranslucentSortPolicy;
	
	/** The frame index to override, useful for keeping determinism when rendering sequences. **/
	TOptional<uint32> OverrideFrameIndexValue;
	/** 
	* If set, overrides the Output Frame Index. Useful for Halton-like offsets that should produce the same results in multi-sample accumulation when rendering sequences. 
	* If unset, renderer defaults to FrameIndex.
	*/
	TOptional<uint32> OverrideOutputFrameIndexValue;

	/** In some cases, the principal point of the lens is not at the center of the screen, especially for overlapped tile
	 *  rendering. So given a UV in [-1,1] viewport space, convert it to the [-1,1] viewport space of the lens using
	 *  LensUV = LensPrincipalPointOffsetScale.xy ScreenUV * LensPrincipalPointOffsetScale.zw;
	 *  This value is FVector4(0,0,1,1) unless overridden.
	 */
	FVector4f LensPrincipalPointOffsetScale;

	/** Whether to enable motion blur caused by camera movements */
	TOptional<bool> bCameraMotionBlur;

	/** Matrix overrides PrevViewToClip in the view uniform buffer.
		Used for replacing motion blur caused by the current camera movements with a custom transform.*/
	TOptional<FMatrix> ClipToPrevClipOverride;

#if WITH_EDITOR
	/** The set of (the first 64) groups' visibility info for this view */
	uint64 EditorViewBitflag;

	/** True if we should draw translucent objects when rendering hit proxies */
	bool bAllowTranslucentPrimitivesInHitProxy;

	/** BitArray representing the visibility state of the various sprite categories in the editor for this view */
	TBitArray<> SpriteCategoryVisibility;
	/** Selection color for the editor (used by post processing) */
	FLinearColor SelectionOutlineColor;
	/** Selection color for use in the editor with inactive primitives */
	FLinearColor SubduedSelectionOutlineColor;
	/** Additional selection colors for the editor (used by post processing) */
	TStaticArray<FLinearColor, 6> AdditionalSelectionOutlineColors;
	/** True if any components are selected in isolation (independent of actor selection) */
	bool bHasSelectedComponents;

	struct FPostProcessCompositePrimitiveParams
	{
		/** Size (in pixels) of the dithering pattern applied to occluded primitives. */
		float OccludedDitheringPatternSize = 2.0f;
		/** The strength of the dithering applied to occluded primitives. */
		float OccludedDithering = 0.8f;
		/** The brightness of occluded primitives. */
		float OccludedBrightness = 0.7f;
	} CompositePrimitiveParams;

	/** In editor, this is used to feed rendering info back to the viewport. May be null. */
	TSharedPtr<UE::RenderViewportFeedback::FCollector> ViewportFeedback;
#endif

	/**
	 * The final settings for the current viewer position (blended together from many volumes).
	 * Setup by the main thread, passed to the render thread and never touched again by the main thread.
	 */
	FFinalPostProcessSettings FinalPostProcessSettings;
#if DEBUG_POST_PROCESS_VOLUME_ENABLE
	FName PostProcessDebugPropertyName;
	TArray<FPostProcessSettingsDebugInfo> FinalPostProcessDebugInfo;
#endif

	// The antialiasing method.
	EAntiAliasingMethod AntiAliasingMethod;

	// Primary screen percentage method to use.
	EPrimaryScreenPercentageMethod PrimaryScreenPercentageMethod;

	/** Parameters for atmospheric fog. */
	FTextureRHIRef AtmosphereTransmittanceTexture;
	FTextureRHIRef AtmosphereIrradianceTexture;
	FTextureRHIRef AtmosphereInscatterTexture;

	/** Water rendering related data */
	FShaderResourceViewRHIRef WaterIndirectionBuffer;
	FShaderResourceViewRHIRef WaterDataBuffer;
	/** Index of the water info texture slice corresponding to this view. */
	int32 WaterInfoTextureViewIndex = INDEX_NONE;
	/** Index of this view's block in the water plugin's per-view GPU data. */
	int32 WaterViewDataIndex = INDEX_NONE;

	struct FWaterInfoTextureRenderingParams
	{
		FRenderTarget* RenderTarget = nullptr;
		FVector ViewLocation = FVector::Zero();
		FMatrix ViewRotationMatrix = FMatrix(EForceInit::ForceInit);
		FMatrix ProjectionMatrix = FMatrix(EForceInit::ForceInit);
		TSet<FPrimitiveComponentId> TerrainComponentIds;
		TSet<FPrimitiveComponentId> WaterBodyComponentIds;
		TSet<FPrimitiveComponentId> DilatedWaterBodyComponentIds;
		FVector WaterZoneExtents = FVector::Zero();
		FVector2f WaterHeightExtents = FVector2f::ZeroVector;
		float GroundZMin = 0.0f;
		float CaptureZ = 0.0f;
		int32 VelocityBlurRadius = 0;
		int32 RenderTargetArrayLayer = 0;
	};
	TArray<FWaterInfoTextureRenderingParams> WaterInfoTextureRenderingParams;

	/** Landscape rendering related data */
	FShaderResourceViewRHIRef LandscapeIndirectionBuffer;
	FShaderResourceViewRHIRef LandscapePerComponentDataBuffer;

	/** Enables a CoC offset whose offset value changes with pixel's scene depth */
	bool bEnableDynamicCocOffset = false;

	/** When dynamic CoC offset is enabled, this is the distance from camera at which objects will be in perfect focus (when the CoC offset is maximum so that the final CoC is 0) */
	float InFocusDistance = 0.0;

	/** Lookup table for the dynamic CoC offset */
	FTextureRHIRef DynamicCocOffsetLUT;

	/** Shader platform this view is rendered with. */
	const EShaderPlatform ShaderPlatform;

	/** Feature level for this scene - derived from ShaderPlatform via FDataDrivenShaderPlatformInfo::GetMaxFeatureLevel. */
	const ERHIFeatureLevel::Type FeatureLevel;

	/** When using mobile multi view fallback path we need to instance draw calls ourselves to cover both eyes instead of letting the drivers do it for us. */
	uint32 InstanceFactor = 1;

	/** Set to false to disable ray tracing on this view.  Use IsRayTracingAllowedForView() function to test for ray tracing, not this bool. */
	bool bAllowRayTracing = true;

	/** View light masking support.  Some systems assume the same mask setting for all views within a family, with potential artifacts if views use different masks. */
	uint8 ViewLightingChannelMask = FViewLightingChannels::GetMaskDefault();

	/**  Stereo aspects of the shader pipeline based on this view's shader platform */
	UE::StereoRenderUtils::FStereoShaderAspects Aspects;

protected:
	friend class FSceneRenderer;

	/** Set on views that are copies of another view made for certain renders (shadow raster views, capture views); points to the view this one originates from. */
	const FSceneView* OriginView = nullptr;

public:

	/** Initialization constructor. */
	ENGINE_API FSceneView(const FSceneViewInitOptions& InitOptions);

	// Explicitly defaulted inside deprecation guards because of deprecated members.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FSceneView(const FSceneView& Other) = default;
	FSceneView(FSceneView&& Other) = default;
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	/** Default destructor */
	ENGINE_API virtual ~FSceneView();

#if DO_CHECK || USING_CODE_ANALYSIS
	/** Verifies all the assertions made on members. */
	ENGINE_API bool VerifyMembersChecks() const;
#endif

	inline bool AllowGPUParticleUpdate() const { return !bIsPlanarReflection && !bIsSceneCapture && !bIsReflectionCapture; }

	/** Transforms a point from world-space to the view's screen-space. */
	ENGINE_API FVector4 WorldToScreen(const FVector& WorldPoint) const;

	/** Transforms a point from the view's screen-space to world-space. */
	ENGINE_API FVector ScreenToWorld(const FVector4& ScreenPoint) const;

	/** Transforms a point from the view's screen-space into pixel coordinates relative to the view's X,Y. */
	ENGINE_API bool ScreenToPixel(const FVector4& ScreenPoint,FVector2D& OutPixelLocation) const;

	/** Transforms a point from pixel coordinates relative to the view's X,Y (left, top) into the view's screen-space. */
	ENGINE_API FVector4 PixelToScreen(float X,float Y,float Z) const;

	/** Transforms a cursor location in render target pixel coordinates into the view's screen-space, taking into account the viewport rectangle. */
	ENGINE_API FVector4 CursorToScreen(float X, float Y, float Z, bool bClamped = true) const;

	/** Transforms a point from the view's world-space into pixel coordinates relative to the view's X,Y (left, top). */
	ENGINE_API bool WorldToPixel(const FVector& WorldPoint,FVector2D& OutPixelLocation) const;

	/** Transforms a point from pixel coordinates relative to the view's X,Y (left, top) into the view's world-space. */
	ENGINE_API FVector4 PixelToWorld(float X,float Y,float Z) const;

	/** 
	 * Transforms a point from the view's world-space into the view's screen-space. 
	 * Divides the resulting X, Y, Z by W before returning. 
	 */
	ENGINE_API FPlane Project(const FVector& WorldPoint) const;

	/** 
	 * Transforms a point from the view's screen-space into world coordinates
	 * multiplies X, Y, Z by W before transforming. 
	 */
	ENGINE_API FVector Deproject(const FPlane& ScreenPoint) const;

	/** 
	 * Transforms 2D screen coordinates into a 3D world-space origin and direction 
	 * @param ScreenPos - screen coordinates in pixels
	 * @param out_WorldOrigin (out) - world-space origin vector
	 * @param out_WorldDirection (out) - world-space direction vector
	 */
	ENGINE_API void DeprojectFVector2D(const FVector2D& ScreenPos, FVector& out_WorldOrigin, FVector& out_WorldDirection) const;

	/** 
	 * Transforms 2D screen coordinates into a 3D world-space origin and direction 
	 * @param ScreenPos - screen coordinates in pixels
	 * @param ViewRect - view rectangle
	 * @param InvViewMatrix - inverse view matrix
	 * @param InvProjMatrix - inverse projection matrix
	 * @param out_WorldOrigin (out) - world-space origin vector
	 * @param out_WorldDirection (out) - world-space direction vector
	 */
	static ENGINE_API void DeprojectScreenToWorld(const FVector2D& ScreenPos, const FIntRect& ViewRect, const FMatrix& InvViewMatrix, const FMatrix& InvProjMatrix, FVector& out_WorldOrigin, FVector& out_WorldDirection);

	/** Overload to take a single combined view projection matrix. */
	static ENGINE_API void DeprojectScreenToWorld(const FVector2D& ScreenPos, const FIntRect& ViewRect, const FMatrix& InvViewProjMatrix, FVector& out_WorldOrigin, FVector& out_WorldDirection);

	/** 
	 * Transforms 3D world-space origin into 2D screen coordinates
	 * @param WorldPosition - the 3d world point to transform
	 * @param ViewRect - view rectangle
	 * @param ViewProjectionMatrix - combined view projection matrix
	 * @param out_ScreenPos (out) - screen coordinates in pixels
	 * @param bShouldCalcOutsideViewPosition - if enabled, calculates the out_ScreenPos if the WorldPosition is outside of ViewProjectionMatrix
	 */
	static ENGINE_API bool ProjectWorldToScreen(const FVector& WorldPosition, const FIntRect& ViewRect, const FMatrix& ViewProjectionMatrix, FVector2D& out_ScreenPos, bool bShouldCalcOutsideViewPosition = false);

	inline FVector GetViewRight() const { return ViewMatrices.GetWorldToView().GetColumn(0); }
	inline FVector GetViewUp() const { return ViewMatrices.GetWorldToView().GetColumn(1); }
	inline FVector GetViewDirection() const { return ViewMatrices.GetWorldToView().GetColumn(2); }

	inline const FConvexVolume* GetDynamicMeshElementsShadowCullFrustum() const { return DynamicMeshElementsShadowCullFrustum; }
	inline void SetDynamicMeshElementsShadowCullFrustum(const FConvexVolume* InDynamicMeshElementsShadowCullFrustum) { DynamicMeshElementsShadowCullFrustum = InDynamicMeshElementsShadowCullFrustum; }

	inline const FVector& GetPreShadowTranslation() const { return PreShadowTranslation; }
	inline void SetPreShadowTranslation(const FVector& InPreShadowTranslation) { PreShadowTranslation = InPreShadowTranslation; }

	/** @return true:perspective, false:orthographic */
	inline bool IsPerspectiveProjection() const { return ViewMatrices.IsPerspectiveProjection(); }

	bool IsUnderwater() const { return UnderwaterDepth > 0.0f; }

	/** Returns the location used as the origin for LOD computations
	 * @param Index, 0 or 1, which LOD origin to return
	 * @return LOD origin
	 */
	ENGINE_API FVector GetTemporalLODOrigin(int32 Index, bool bUseLaggedLODTransition = true) const;

	/** 
	 * Returns the blend factor between the last two LOD samples
	 */
	ENGINE_API float GetTemporalLODTransition() const;

	/**
	 * returns the distance field temporal sample index or 0 if there is no view state
	 */
	UE_DEPRECATED(6.0, "GetDistanceFieldTemporalSampleIndex is now internal to the Renderer")
	uint32 GetDistanceFieldTemporalSampleIndex() const
	{
		return 0;
	}

	/** 
	 * returns a unique key for the view state if one exists, otherwise returns zero
	 */
	ENGINE_API uint32 GetViewKey() const;

	/** 
	 * returns a the occlusion frame counter or MAX_uint32 if there is no view state
	 */
	UE_DEPRECATED(6.0, "GetOcclusionFrameCounter is now internal to the Renderer")
	uint32 GetOcclusionFrameCounter() const
	{
		return 0;
	}

	ENGINE_API void UpdateProjectionMatrix(const FMatrix& NewProjectionMatrix);

	/** Allow things like HMD displays to update the view matrix at the last minute, to minimize perceived latency */
	ENGINE_API void UpdateViewMatrix();

	/** If we late update a view, we need to also late update any planar reflection views derived from it */
	ENGINE_API void UpdatePlanarReflectionViewMatrix(const FSceneView& SourceView, const FMirrorMatrix& MirrorMatrix);

	/**
	 * Setup defaults and apply post process volumes from the world
	 * @param bApplyPostProcessVolumes Whether to apply post process volumes or not
	 */
	ENGINE_API void StartFinalPostprocessSettings(FVector InViewLocation, bool bApplyPostProcessVolumes = true);

	/**
	 * custom layers can be combined with the existing settings
	 * @param Weight usually 0..1 but outside range is clamped
	 */
	ENGINE_API void OverridePostProcessSettings(const FPostProcessSettings& Src, float Weight, bool bAllowBlendables = true);

	/** applied global restrictions from show flags */
	ENGINE_API void EndFinalPostprocessSettings(const FSceneViewInitOptions& ViewInitOptions);

	ENGINE_API void SetupAntiAliasingMethod();

	/** Configure post process settings for the buffer visualization system */
	ENGINE_API void ConfigureBufferVisualizationSettings();

#if !(UE_BUILD_SHIPPING)
	/** Configure post process settings for calibration material */
	ENGINE_API void ConfigureVisualizeCalibrationSettings();
#endif

	/** Get the feature level for this view (cached from the scene so this is not different per view) **/
	ERHIFeatureLevel::Type GetFeatureLevel() const { return FeatureLevel; }

	/** Get the feature level for this view **/
	ENGINE_API EShaderPlatform GetShaderPlatform() const;

	/** True if the view should render as an instanced stereo pass */
	UE_DEPRECATED(5.9, "IsInstancedStereoPass() is deprecated, use IsInstancedStereo() instead")
	ENGINE_API bool IsInstancedStereoPass() const;

	/** Instance factor for a stereo pass (normally 2 for ISR views, but see IStereoRendering::GetDesiredNumberOfViews()). Returns 1 for non-instanced stereo views or regular (split screen etc) views. */
	int32 GetStereoPassInstanceFactor() const { return InstanceFactor; }

	/** Sets up the view rect parameters in the view's uniform shader parameters */
	ENGINE_API void SetupViewRectUniformBufferParameters(FViewUniformShaderParameters& ViewUniformShaderParameters, 
		const FIntPoint& InBufferSize,
		const FIntRect& InEffectiveViewRect,
		const FViewMatrices& InViewMatrices,
		const FViewMatrices& InPrevViewMatrice) const;

	static ENGINE_API FVector4f GetScreenPositionScaleBias(const FIntPoint& BufferSize, const FIntRect& ViewRect);

	/** 
	 * Populates the uniform buffer prameters common to all scene view use cases
	 * View parameters should be set up in this method if they are required for the view to render properly.
	 * This is to avoid code duplication and uninitialized parameters in other places that create view uniform parameters (e.g Slate) 
	 */
	ENGINE_API void SetupCommonViewUniformBufferParameters(FViewUniformShaderParameters& ViewUniformShaderParameters,
		const FIntPoint& InBufferSize,
		int32 NumMSAASamples,
		const FIntRect& InEffectiveViewRect,
		const FViewMatrices& InViewMatrices,
		const FViewMatrices& InPrevViewMatrices) const;

	/** Current ray tracing debug visualization mode */
	FName CurrentRayTracingDebugVisualizationMode;

	UE_DEPRECATED(6.0, "Use UE::SceneViewRenderStateAccess::HasValidEyeAdaptationBuffer")
	bool HasValidEyeAdaptationBuffer() const
	{
		return false;
	}

	UE_DEPRECATED(6.0, "Use UE::SceneViewRenderStateAccess::GetEyeAdaptationBuffer")
	FRDGPooledBuffer* GetEyeAdaptationBuffer() const
	{
		return nullptr;
	}

	UE_DEPRECATED(6.0, "Use UE::SceneViewRenderStateAccess::GetLastEyeAdaptationExposure")
	float GetLastEyeAdaptationExposure() const
	{
		return 0.0f;
	}

	UE_DEPRECATED(6.0, "Use UE::SceneViewRenderStateAccess::GetLastAverageSceneLuminance")
	float GetLastAverageSceneLuminance() const
	{
		return 0.0f;
	}

	/** Get the primary view associated with the secondary view. */
	ENGINE_API const FSceneView* GetPrimarySceneView() const;

	/** Checks whether this is the primary view of a stereo pair (important in instanced stereo rendering). Will also be true for any view that isn't stereo. */
	inline bool IsPrimarySceneView() const
	{
		return GetPrimarySceneView() == this;
	}

	/** Get the first secondary view associated with the primary view. */
	ENGINE_API const FSceneView* GetInstancedSceneView() const;

	/** Checks whether this is the instanced view of a stereo pair. If the technique supports instanced rendering stereo and ISR is enabled, such views can be skipped. */
	inline bool IsInstancedSceneView() const
	{
		return GetInstancedSceneView() == this;
	}

	/** Get all secondary views associated with the primary view. */
	ENGINE_API TArray<const FSceneView*> GetSecondaryViews() const;

	/** Returns uniform buffer that is used to access (first) instanced view's properties. Note: it is not the same as that view's ViewUniformBuffer, albeit it contains all relevant data from it. */
	const TUniformBufferRef<FInstancedViewUniformShaderParameters>& GetInstancedViewUniformBuffer() const
	{
		return InstancedViewUniformBuffer;
	}

	/** Returns the set of view uniform buffers representing this view, for a pass's View shader parameters. */
	FViewShaderParameters GetShaderParameters() const
	{
		// if we're a part of the stereo pair, make sure that the pointer isn't bogus
		checkf(InstancedViewUniformBuffer.IsValid() || !bShouldBindInstancedViewUB, TEXT("A view that is a part of the stereo pair has bogus state for InstancedView."));
		FViewShaderParameters Parameters;
		Parameters.View = ViewUniformBuffer;
		Parameters.InstancedView = InstancedViewUniformBuffer;
		return Parameters;
	}

	/** Returns the load action to use when overwriting all pixels of a target that you intend to read from. Takes into account the HMD hidden area mesh. */
	inline ERenderTargetLoadAction GetOverwriteLoadAction() const
	{
		return bHMDHiddenAreaMaskActive ? ERenderTargetLoadAction::EClear : ERenderTargetLoadAction::ENoAction;
	}

	/** The view this one is a copy of, made for certain renders (shadow raster views, capture views); null for a view that is not a copy. */
	const FSceneView* GetOriginView() const { return OriginView; }

	inline bool IsRayTracingAllowedForView() const
	{
		return bAllowRayTracing && (!bIsSceneCapture || bSceneCaptureUsesRayTracing);
	}

	inline bool HasEyeAdaptationViewState() const
	{
		return EyeAdaptationViewState != nullptr;
	}

	inline bool IsRuntimeReflectionCapture() const
	{
		return bIsSceneCaptureCube && bIsReflectionCapture;
	}

	/** Buffer to the shader binding data used for inline raytracing - only valid when inline raytracing is enabled. */
	virtual FRDGBufferRef GetInlineRayTracingBindingDataBuffer() const { return nullptr; }

protected:
	/** The renderer creates the views it derives from its own, and their uniform buffers. */
	friend class FViewInfo;

	FSceneViewStateInterface* EyeAdaptationViewState = nullptr;

	/** Instanced view uniform buffer held on the primary view. */
	TUniformBufferRef<FInstancedViewUniformShaderParameters> InstancedViewUniformBuffer;
};

//////////////////////////////////////////////////////////////////////////

// for r.DisplayInternals (allows for easy passing down data from main to render thread)
struct FDisplayInternalsData
{
	//
	int32 DisplayInternalsCVarValue;
	// -1 if not set, from IStreamingManager::Get().StreamAllResources(Duration) in FStreamAllResourcesLatentCommand
	uint32 NumPendingStreamingRequests;

	FDisplayInternalsData()
		: DisplayInternalsCVarValue(0)
		, NumPendingStreamingRequests(-1)
	{
		check(!IsValid());
	}

	// called on main thread
	// @param World may be 0
	void Setup(UWorld *World);

	bool IsValid() const { return DisplayInternalsCVarValue != 0; }
};

//////////////////////////////////////////////////////////////////////////

/**
 * Generic plugin extension that have a lifetime of the FSceneViewFamily
 */
class ISceneViewFamilyExtention
{
protected:
	/** 
	 * Called by the destructor of the view family.
	 * Can be called on game or rendering thread.
	 */
	virtual ~ISceneViewFamilyExtention() = default;

	friend class FSceneViewFamily;
};

/**
 * Generic plugin extension that have a lifetime of the FSceneViewFamily that can contain arbitrary data to passdown from game thread to render thread.
 */
class ISceneViewFamilyExtentionData : public ISceneViewFamilyExtention
{
public:
	/** Returns a const TCHAR* to uniquely identify what implementation ISceneViewFamilyExtentionData is. */
	virtual const TCHAR* GetSubclassIdentifier() const = 0;
};


/*
 * Game thread and render thread interface that takes care of a FSceneViewFamily's screen percentage.
 *
 * The renderer reserves the right to delete and replace the view family's screen percentage interface
 * for testing purposes with the r.Test.OverrideScreenPercentageInterface CVar.
 */
class ISceneViewFamilyScreenPercentage : ISceneViewFamilyExtention
{
public:
	// Sets the minimal and max screen percentage.
	static constexpr float kMinResolutionFraction = 0.01f;
	static constexpr float kMaxResolutionFraction = 4.0f;

	// Sets the minimal and maximal screen percentage for TSR.
	static constexpr float kMinTSRResolutionFraction = 0.25f;
	static constexpr float kMaxTSRResolutionFraction = 2.0f;

	// Sets the minimal and maximal screen percentage for TAAU.
	static constexpr float kMinTAAUpsampleResolutionFraction = 0.5f;
	static constexpr float kMaxTAAUpsampleResolutionFraction = 2.0f;

#if DO_CHECK || USING_CODE_ANALYSIS
	static bool IsValidResolutionFraction(float ResolutionFraction)
	{
		return ResolutionFraction >= kMinResolutionFraction && ResolutionFraction <= kMaxResolutionFraction;
	}
#endif

	/** 
	 * Method to know the maximum value that can be returned by GetPrimaryResolutionFraction_RenderThread().
	 * Can be called on game or rendering thread. This should return >= 1 if screen percentage show flag is disabled.
	 */
	virtual DynamicRenderScaling::TMap<float> GetResolutionFractionsUpperBound() const = 0;

	/** Create a new screen percentage interface for a new view family. */
	UE_DEPRECATED(6.0, "Fork_AnyThread should be used.")
	virtual ISceneViewFamilyScreenPercentage* Fork_GameThread(const FSceneViewFamily& ViewFamily) const final
	{
		checkNoEntry();
		return nullptr;
	}

	/** Create a new screen percentage interface for a new view family. */
	virtual ISceneViewFamilyScreenPercentage* Fork_AnyThread(const FSceneViewFamily& ViewFamily) const
	{
		unimplemented();
		return nullptr;
	}

protected:
	/**
	 * Setup view family's view's screen percentage on rendering thread.
	 * This should leave ResolutionFraction == 1 if screen percentage show flag is disabled.
	 */
	virtual DynamicRenderScaling::TMap<float> GetResolutionFractions_RenderThread() const = 0;

	friend class FSceneViewFamily;
	friend class FSceneRenderer;
};


//////////////////////////////////////////////////////////////////////////

/**
 * A set of views into a scene which only have different view transforms and owner actors.
 */
class FSceneViewFamily
{
public:
	/**
	* Helper struct for creating FSceneViewFamily instances
	* If created with specifying a time it will retrieve them from the world in the given scene.
	* 
	* @param InRenderTarget		The render target which the views are being rendered to.
	* @param InScene			The scene being viewed.
	* @param InShowFlags		The show flags for the views.
	*
	*/
	struct ConstructionValues
	{
		ENGINE_API ConstructionValues(
			const FRenderTarget* InRenderTarget,
			FSceneInterface* InScene,
			const FEngineShowFlags& InEngineShowFlags
			);

		/** The views which make up the family. */
		const FRenderTarget* RenderTarget;
		const FRenderTarget* RenderTargetDepth;

		/** The render target which the views are being rendered to. */
		FSceneInterface* Scene;

		/** The engine show flags for the views. */
		FEngineShowFlags EngineShowFlags;

		/** Parameters of the debug view mode, see FSceneViewFamily::GetViewModeParameters. */
		FInstancedStruct ViewModeParameters;

		/** The current time. */
		FGameTime Time;

		/** Indicates whether the view family is additional. */
		uint32 bAdditionalViewFamily : 1;

		/** Indicates whether the view family is updated in real-time. */
		uint32 bRealtimeUpdate:1;
		
		/** Used to defer the back buffer clearing to just before the back buffer is drawn to */
		uint32 bDeferClear:1;
		
		/** If true then results of scene rendering are copied/resolved to the RenderTarget. */
		uint32 bResolveScene:1;		
		
		/** Safety check to ensure valid times are set either from a valid world/scene pointer or via the SetWorldTimes function */
		uint32 bTimesSet:1;

		/** True if scene color and depth should be multiview-allocated */
		uint32 bRequireMultiView:1;

		ConstructionValues& SetRenderTargetDepth(const FRenderTarget* InRenderTargetDepth)
		{
			RenderTargetDepth = InRenderTargetDepth;
			return *this;
		}

		/** Set the world time and real time independently to handle time dilation. */
		ConstructionValues& SetTime(const FGameTime& InTime)
		{
			Time = InTime;
			bTimesSet = true;
			return *this;
		}

		/** Set  whether the view family is additional. */
		ConstructionValues& SetAdditionalViewFamily(const bool Value) { bAdditionalViewFamily = Value; return *this; }

		/** Set  whether the view family is updated in real-time. */
		ConstructionValues& SetRealtimeUpdate(const bool Value) { bRealtimeUpdate = Value; return *this; }
		
		/** Set whether to defer the back buffer clearing to just before the back buffer is drawn to */
		ConstructionValues& SetDeferClear(const bool Value) { bDeferClear = Value; return *this; }
		
		/** Setting to if true then results of scene rendering are copied/resolved to the RenderTarget. */
		ConstructionValues& SetResolveScene(const bool Value) { bResolveScene = Value; return *this; }

		/** Setting to true results in scene color and depth being multiview-allocated. */
		ConstructionValues& SetRequireMobileMultiView(const bool Value) { bRequireMultiView = Value; return *this; }

		/** Set the parameters of the debug view mode. */
		ConstructionValues& SetViewModeParameters(FInstancedStruct InViewModeParameters) { ViewModeParameters = MoveTemp(InViewModeParameters); return *this; }
	};
	
	/** The views which make up the family. */
	TArray<const FSceneView*> Views;

	/** All views include main camera views and scene capture views. */
	TArray<const FSceneView*> AllViews;

	/** View mode of the family. */
	EViewModeIndex ViewMode;

	/** The render target which the views are being rendered to. */
	const FRenderTarget* RenderTarget;
	const FRenderTarget* RenderTargetDepth;
	
	/** Requests for render resources, answered by this render into each request's response queue. See RenderRequest.h. */
	TArray<TSharedRef<const UE::Renderer::Requests::FRequest>> RenderRequests;

	/** Indicates the purpose of the rendering of this viewfamily, e.g. "HitProxy". Default is none. */
	FName RenderContext;

	/** Snapshots to avoid render-thread reads of mutable viewport state. */
	float RenderTargetMaximumLuminanceInNits;
	float RenderTargetHDRPaperWhiteInNits;

	/** The scene being viewed. */
	FSceneInterface* Scene;

	/** The new show flags for the views (meant to replace the old system). */
	FEngineShowFlags EngineShowFlags;

	/** The current time. */
	FGameTime Time;

	/** Copy from main thread GFrameNumber to be accessible on render thread side. UINT_MAX before CreateSceneRenderer() or BeginRenderingViewFamily() was called */
	uint32 FrameNumber;

	/** Copy from main thread GFrameCounter to be accessible on render thread side. GFrameCounter is incremented once per engine tick, so multi views of the same frame have the same value. */
	uint64 FrameCounter = 0;

	/** Indicates this view family is an additional one. */
	bool bAdditionalViewFamily;

	/** Indicates whether the view family is updated in realtime. */
	bool bRealtimeUpdate;

	/** Used to defer the back buffer clearing to just before the back buffer is drawn to */
	bool bDeferClear;

	/** if true then results of scene rendering are copied/resolved to the RenderTarget. */
	bool bResolveScene;

	/** if true then each view is not rendered using the same GPUMask. */
	bool bMultiGPUForkAndJoin;

#if WITH_MGPU
	/** Force a cross-GPU copy of all persistent resources after rendering this view family (except those marked MultiGPUGraphIgnore) */
	bool bForceCopyCrossGPU = false;
#endif
	
	/** 
	* Whether this view is the first of multiple view families rendered in a single frame.
	* Setting this correctly helps make better and more consistent streaming decisions.
	* This should be a temporary workaround until we have an API for executing code before/after all view rendering.
	*/
	bool bIsFirstViewInMultipleViewFamily = true;

	bool bIsViewFamilyInfo = false;

	/** Whether this view allows split screen debug -- we only want it for editor and game viewports, not other random scene renders */
	bool bSplitScreenDebugAllowed = false;

	/**
	 * Whether this is the "main" view family.  Should be set to true for the view family of the main editor or game viewport.  Affects
	 * where rendering occurs for Scene Captures with the "bMainViewFamily" flag set.
	 */
	bool bIsMainViewFamily = false;

	/**
	 * Which component of the scene rendering should be output to the final render target.
	 * If SCS_FinalColorLDR this indicates do nothing.
	 */
	ESceneCaptureSource SceneCaptureSource;
	

	/** When enabled, the scene capture will composite into the render target instead of overwriting its contents. */
	ESceneCaptureCompositeMode SceneCaptureCompositeMode;

	/** Whether this view is for thumbnail rendering */
	bool bThumbnailRendering = false;

	/**
	 * GetWorld->IsPaused() && !Simulate
	 * Simulate is excluded as the camera can move which invalidates motionblur
	 */
	bool bWorldIsPaused;

	/** When enabled, the post processing will output in HDR space */
	bool bIsHDR;

	/** True if scenecolor and depth should be multiview-allocated */
	bool bRequireMultiView;

	/** Parameters for masking specific color channels for visualization */
	struct FColorChannelMaskParams
	{
		/** The color channel to mask to, whose value will be output as a grayscale color */
		EColorChannelMask ColorChannelMask = EColorChannelMask::All;

		/** When true, the alpha channel is inverted when being visualized; does not effect the actual alpha value, just its visualization */
		bool bInvertAlphaChannelMask = false;

		/** Indicates that a checkerboard should be alpha blended underneath the viewport to help visualize the view's alpha */
		bool bDrawAlphaBlendedCheckerboard = false;
	} ChannelMaskParams;
	
	/** DPI scale to be used for debugging font. */
	float DebugDPIScale = 1.0f;

	/** Scale between the current rendering resolution and the final output resolution.
	 *  Used e.g. by high-res tiled screenshot capture where individual tiles are rendered
	 *  at a smaller resolution and composited into a larger final image */
	float FinalResolutionScale = 1.0f;

	/** Editor setting to allow designers to override the automatic expose. 0:Automatic, following indices: -4 .. +4 */
	FExposureSettings ExposureSettings;

	/** Extensions that can modify view parameters on the render thread. */
	TArray<TSharedRef<class ISceneViewExtension, ESPMode::ThreadSafe> > ViewExtensions;

	// for r.DisplayInternals (allows for easy passing down data from main to render thread)
	FDisplayInternalsData DisplayInternalsData;

	/**
	 * Secondary view fraction to support High DPI monitor still with same primary screen percentage range for temporal
	 * upscale to test content consistently in editor no mater of the HighDPI scale. 
	 */
	float SecondaryViewFraction;
	ESecondaryScreenPercentageMethod SecondaryScreenPercentageMethod;

	// Override the LOD of landscape in this viewport
	int8 LandscapeLODOverride;

	/** Whether the scene is currently being edited, which can be used to speed up lighting propagation. */
	bool bCurrentlyBeingEdited;

	/** Whether to disable virtual texture update throttling. */
	bool bOverrideVirtualTextureThrottle;

	/** Size in pixels of a virtual texture feedback tile. */
	int32 VirtualTextureFeedbackFactor;

#if WITH_EDITOR
	/** Indicates whether, or not, the base attachment volume should be drawn. */
	bool bDrawBaseInfo;

	/**
	 * Indicates whether the shader world space position should be forced to 0. Also sets the view vector to (0,0,1) for all pixels.
	 * This is used in the texture streaming build when computing material tex coords scale.
	 * Because the material are rendered in tiles, there is no actual valid mapping for world space position.
	 * World space mapping would require to render mesh with the level transforms to be valid.
	 */
	bool bNullifyWorldSpacePosition;
#endif

	// Optional description of view family for Unreal Insights profiling
	FString ProfileDescription;

	/** Views' origin of the (optional) streaming views. Used for prefetching rendering data ahead of time. */
	TArray<FVector, TInlineAllocator<2>> StreamingViewOrigins;

	/** Initialization constructor. */
	ENGINE_API FSceneViewFamily( const ConstructionValues& CVS );
	ENGINE_API FSceneViewFamily(const FSceneViewFamily&);
	ENGINE_API virtual ~FSceneViewFamily();

	ENGINE_API ERHIFeatureLevel::Type GetFeatureLevel() const;

	ENGINE_API EShaderPlatform GetShaderPlatform() const;

#if WITH_DEBUG_VIEW_MODES
private:
	mutable EDebugViewShaderMode DebugViewShaderMode = DVSM_MAX;
	FInstancedStruct ViewModeParameters;

	ENGINE_API EDebugViewShaderMode ChooseDebugViewShaderMode() const;

public:
	// Return the debug viewmode last set by SetDebugViewShaderMode.
	// If no debug viewmode was set, this function will set one based on showflags.
	ENGINE_API EDebugViewShaderMode GetDebugViewShaderMode() const;

	/** The view mode parameters are those of the previous mode, so they're dropped when it changes. */
	void SetDebugViewShaderMode(EDebugViewShaderMode InMode)
	{
		if (InMode != GetDebugViewShaderMode())
		{
			ViewModeParameters.Reset();
		}
		DebugViewShaderMode = InMode;
	}

	/**
	 * Parameters of the debug view mode, e.g. the UV channel to analyze, or empty for its defaults. The type is the one the debug view
	 * mode's endpoint takes as request parameters, see DebugViewModeParameters.h.
	 */
	inline const FInstancedStruct& GetViewModeParameters() const { return ViewModeParameters; }
	inline bool UseDebugViewPS() const { return GetDebugViewShaderMode() != DVSM_None; }

#else
	inline EDebugViewShaderMode GetDebugViewShaderMode() const { return DVSM_None; }
	void SetDebugViewShaderMode(EDebugViewShaderMode InMode) { }
	inline const FInstancedStruct& GetViewModeParameters() const { static const FInstancedStruct Empty; return Empty; }
	inline bool UseDebugViewPS() const { return false; }
#endif

	/** Returns whether the screen percentage show flag is supported or not for this view family. */
	ENGINE_API bool SupportsScreenPercentage() const;

	inline bool AllowTranslucencyAfterDOF() const { return bAllowTranslucencyAfterDOF; }

	inline bool AllowStandardTranslucencySeparated() const { return bAllowStandardTranslucencySeparated; }

	inline const ISceneViewFamilyScreenPercentage* GetScreenPercentageInterface() const
	{
		return ScreenPercentageInterface;
	}

	/**
	 * Safely sets the view family's screen percentage interface.
	 * This is meant to be set by one of the ISceneViewExtension::BeginRenderViewFamily(). And collision will
	 * automatically be detected. If no extension sets it, that is fine since the renderer is going to use an
	 * internal default one.
	 *
	 * The renderer reserves the right to delete and replace the view family's screen percentage interface
	 * for testing purposes with the r.Test.OverrideScreenPercentageInterface CVar.
	 */
	inline void SetScreenPercentageInterface(ISceneViewFamilyScreenPercentage* InScreenPercentageInterface)
	{
		check(InScreenPercentageInterface);
		checkf(ScreenPercentageInterface == nullptr, TEXT("View family already had a screen percentage interface assigned."));
		ScreenPercentageInterface = InScreenPercentageInterface;
	}

	inline void SetScreenPercentageInterface_Unchecked(ISceneViewFamilyScreenPercentage* InScreenPercentageInterface)
	{
		ScreenPercentageInterface = InScreenPercentageInterface;
	}

	// View family assignment operator is not allowed because of ScreenPercentageInterface lifetime.
	void operator = (const FSceneViewFamily&) = delete;

	// Allow moving view family as long as no screen percentage interface are set.
	ENGINE_API FSceneViewFamily(FSceneViewFamily&& InViewFamily);

	template<typename TExtensionData> const TExtensionData* GetExtentionData() const
	{
		static_assert(std::is_base_of_v<ISceneViewFamilyExtentionData, TExtensionData>, "TExtensionData is not derived from ISceneViewFamilyExtentionData.");

		for (const TSharedRef<class ISceneViewFamilyExtentionData, ESPMode::ThreadSafe>& ViewExtensionData : ViewExtentionDatas)
		{
			if (ViewExtensionData->GetSubclassIdentifier() == TExtensionData::GSubclassIdentifier)
			{
				return static_cast<const TExtensionData*>(&ViewExtensionData.Get());
			}
		}
		return nullptr;
	}

	template<typename TExtensionData> TExtensionData* GetExtentionData()
	{
		return const_cast<TExtensionData*>(AsConst(*this).GetExtentionData<TExtensionData>());
	}

	template<typename TExtensionData> TExtensionData* GetOrCreateExtentionData()
	{
		TExtensionData* ViewExtensionData = GetExtentionData<TExtensionData>();
		if (!ViewExtensionData)
		{
			ViewExtentionDatas.Push(MakeShared<TExtensionData>());
			ViewExtensionData = static_cast<TExtensionData*>(&ViewExtentionDatas.Last().Get());
			check(ViewExtensionData->GetSubclassIdentifier() == TExtensionData::GSubclassIdentifier);
		}
		return ViewExtensionData;
	}

	inline void SetTemporalUpscalerInterface(UE::Renderer::Private::ITemporalUpscaler* InTemporalUpscalerInterface)
	{
		check(InTemporalUpscalerInterface);
		checkf(TemporalUpscalerInterface == nullptr, TEXT("View family already had a temporal upscaler assigned."));
		TemporalUpscalerInterface = InTemporalUpscalerInterface;
	}

	inline const UE::Renderer::Private::ITemporalUpscaler* GetTemporalUpscalerInterface() const
	{
		return TemporalUpscalerInterface;
	}

	inline void SetMegaFiltersInterface(UE::Renderer::Private::IMegaFilters* InMegaFiltersInterface)
	{
		check(InMegaFiltersInterface);
		checkf(MegaFiltersInterface == nullptr, TEXT("View family already had mega filters assigned."));
		MegaFiltersInterface = InMegaFiltersInterface;
	}

	inline const UE::Renderer::Private::IMegaFilters* GetMegaFiltersInterface() const
	{
		return MegaFiltersInterface;
	}

	inline void SetPrimarySpatialUpscalerInterface(ISpatialUpscaler* InSpatialUpscalerInterface)
	{
		check(InSpatialUpscalerInterface);
		checkf(PrimarySpatialUpscalerInterface == nullptr, TEXT("View family already had a primary spatial upscaler assigned."));
		PrimarySpatialUpscalerInterface = InSpatialUpscalerInterface;
	}

	inline const ISpatialUpscaler* GetPrimarySpatialUpscalerInterface() const
	{
		return PrimarySpatialUpscalerInterface;
	}

	inline void SetSecondarySpatialUpscalerInterface(ISpatialUpscaler* InSpatialUpscalerInterface)
	{
		check(InSpatialUpscalerInterface);
		checkf(SecondarySpatialUpscalerInterface == nullptr, TEXT("View family already had a secondary spatial upscaler assigned."));
		SecondarySpatialUpscalerInterface = InSpatialUpscalerInterface;
	}

	inline const ISpatialUpscaler* GetSecondarySpatialUpscalerInterface() const
	{
		return SecondarySpatialUpscalerInterface;
	}

	inline bool GetIsInFocus() const				{ return bIsInFocus; }
	inline void SetIsInFocus(bool bInIsInFocus)		{ bIsInFocus = bInIsInFocus; }

	void SetSceneRenderer(ISceneRenderer* NewSceneRenderer) { SceneRenderer = NewSceneRenderer; }
	ISceneRenderer* GetSceneRenderer() const { check(SceneRenderer); return SceneRenderer; }
	/** False for families drawn without a scene renderer, e.g. by DrawTileMesh. */
	bool HasSceneRenderer() const { return SceneRenderer != nullptr; }

private:
	/** The scene renderer that is rendering this view family. This is only initialized in the rendering thread's copies of the FSceneViewFamily. */
	ISceneRenderer* SceneRenderer;

	/** Interface to handle screen percentage of the views of the family. */
	ISceneViewFamilyScreenPercentage* ScreenPercentageInterface;

	/** Renderer private interfaces, automatically have same lifetime as FSceneViewFamily. */
	UE::Renderer::Private::ITemporalUpscaler* TemporalUpscalerInterface;
	UE::Renderer::Private::IMegaFilters* MegaFiltersInterface;
	ISpatialUpscaler* PrimarySpatialUpscalerInterface;
	ISpatialUpscaler* SecondarySpatialUpscalerInterface;

	/** Arrays of standalone data that have safe lifetime as FSceneViewFamily. */
	TArray<TSharedRef<class ISceneViewFamilyExtentionData, ESPMode::ThreadSafe> > ViewExtentionDatas;

	/** whether the translucency are allowed to render after DOF, if not they will be rendered in standard translucency. */
	bool bAllowTranslucencyAfterDOF = false;

	/** whether the pre DOF translucency are allowed to be rendered in separated target from scene to allow for better composition with distortion.*/
	bool bAllowStandardTranslucencySeparated = false;

	/** True if this view is the current editing view or the active game view */
	bool bIsInFocus = true;

	friend class FSceneRenderer;
	friend class FViewFamilyInfo;
};

/**
 * A view family which deletes its views when it goes out of scope.
 */
class FSceneViewFamilyContext : public FSceneViewFamily
{
public:
	/** Initialization constructor. */
	ENGINE_API FSceneViewFamilyContext(const ConstructionValues& CVS);

	/** Destructor. */
	ENGINE_API virtual ~FSceneViewFamilyContext();
};
