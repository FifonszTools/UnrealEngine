// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SceneView.cpp: SceneView implementation.
=============================================================================*/

#include "SceneView.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"

#include "BufferVisualizationData.h"
#include "Camera/CameraComponent.h"
#include "Camera/CameraTypes.h"
#include "Engine/VolumeTexture.h"
#include "Engine/RendererSettings.h"
#include "Engine/TextureCube.h"
#include "EngineModule.h"
#include "HDRHelper.h"
#include "HighResScreenshot.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/InverseRotationMatrix.h"
#include "Misc/Paths.h"
#include "RHIGPUReadback.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneRelativeViewMatrices.h"
#include "ISceneViewHost.h"
#include "SceneViewStateSystemMemory.h"
#include "ShaderCore.h"
#include "Slate/SceneViewport.h"
#include "StereoRenderUtils.h"
#include "TextureResource.h"
#include "UObject/Interface.h"
#include "VT/VirtualTextureScalability.h"

#define MATERIAL_ATTRIBUTE_SHOW_FLAGS(Flag, FixedFlag) \
	FixedFlag(1, Normal, NSLOCTEXT("UnrealEd", "MaterialNormalSF", "Material Normal")) \
	FixedFlag(1, AmbientOcclusion, NSLOCTEXT("UnrealEd", "MaterialAmbientOcclusionSF", "Material Ambient Occlusion"))

UE_DEFINE_MODULAR_SHOW_FLAGS(FMaterialAttributeShowFlags, Material, SFG_Hidden, MATERIAL_ATTRIBUTE_SHOW_FLAGS)
#undef MATERIAL_ATTRIBUTE_SHOW_FLAGS

// Shows pixels outside their object's bounding box, which is a content error
#define VISUALIZE_OUT_OF_BOUNDS_PIXELS_SHOW_FLAGS(Flag, FixedFlag) \
	FixedFlag(0, Enabled, NSLOCTEXT("UnrealEd", "VisualizeOutOfBoundsPixelsSF", "Out of Bounds Pixels"), .DefaultOn = EShowFlagInitModes::None)

UE_DEFINE_MODULAR_SHOW_FLAGS(FVisualizeOutOfBoundsPixelsShowFlags, VisualizeOutOfBoundsPixels, SFG_Visualize, VISUALIZE_OUT_OF_BOUNDS_PIXELS_SHOW_FLAGS)
#undef VISUALIZE_OUT_OF_BOUNDS_PIXELS_SHOW_FLAGS

DEFINE_LOG_CATEGORY(LogBufferVisualization);
DEFINE_LOG_CATEGORY(LogNaniteVisualization);
DEFINE_LOG_CATEGORY(LogLumenVisualization);
DEFINE_LOG_CATEGORY(LogVirtualShadowMapVisualization);
DEFINE_LOG_CATEGORY(LogMultiView);

DECLARE_CYCLE_STAT(TEXT("StartFinalPostprocessSettings"), STAT_StartFinalPostprocessSettings, STATGROUP_Engine);
DECLARE_CYCLE_STAT(TEXT("OverridePostProcessSettings"), STAT_OverridePostProcessSettings, STATGROUP_Engine);

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FMobileDirectionalLightShaderParameters, "MobileDirectionalLight");

static TAutoConsoleVariable<float> CVarSSRMaxRoughness(
	TEXT("r.SSR.MaxRoughness"),
	-1.0f,
	TEXT("Allows to override the post process setting ScreenSpaceReflectionMaxRoughness.\n")
	TEXT("It defines until what roughness we fade the screen space reflections, 0.8 works well, smaller can run faster.\n")
	TEXT("(Useful for testing, no scalability or project setting)\n")
	TEXT(" 0..1: use specified max roughness (overrride PostprocessVolume setting)\n")
	TEXT(" -1: no override (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

// Blend toward this look (or neutral for nullptr) by reducing existing contributions and adding its weight.
static void LerpToLookTransform(FFinalPostProcessSettings& Settings, UVolumeTexture* Texture, float Weight)
{
	check(Weight >= 0.0f && Weight <= 1.0f);

	auto& Contributing = Settings.ContributingLookTransforms;
	if (Weight > 254.0f / 255.0f || Contributing.IsEmpty())
	{
		Contributing.Reset();
		Contributing.Add({ 1.0f, Texture });
		return;
	}

	for (FFinalPostProcessSettings::FLUTBlenderEntry& Entry : Contributing)
	{
		Entry.Weight *= 1.0f - Weight;
	}

	FFinalPostProcessSettings::FLUTBlenderEntry* Existing = Contributing.FindByPredicate(
		[Texture](const FFinalPostProcessSettings::FLUTBlenderEntry& Entry)
		{
			return Entry.LUTTexture == Texture;
		});
	if (Existing)
	{
		Existing->Weight += Weight;
	}
	else
	{
		Contributing.Add({ Weight, Texture });
	}
}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

static TAutoConsoleVariable<int32> CVarShadowFreezeCamera(
	TEXT("r.Shadow.FreezeCamera"),
	0,
	TEXT("Debug the shadow methods by allowing to observe the system from outside.\n")
	TEXT("0: default\n")
	TEXT("1: freeze camera at current location"),
	ECVF_Cheat);

static TAutoConsoleVariable<int32> CVarRenderTimeFrozen(
	TEXT("r.RenderTimeFrozen"),
	0,
	TEXT("Allows to freeze time based effects in order to provide more deterministic render profiling.\n")
	TEXT(" 0: off\n")
	TEXT(" 1: on (Note: this also disables occlusion queries)"),
	ECVF_Cheat);

static TAutoConsoleVariable<float> CVarDepthOfFieldDepthBlurAmount(
	TEXT("r.DepthOfField.DepthBlur.Amount"),
	1.0f,
	TEXT("This scale multiplier only affects the CircleDOF DepthBlur feature (value defines in how many km the radius goes to 50%).\n")
	TEXT(" x: Multiply the existing Depth Blur Amount with x\n")
	TEXT("-x: Override the existing Depth Blur Amount with x (in km)\n")
	TEXT(" 1: No adjustments (default)"),
	ECVF_RenderThreadSafe | ECVF_Cheat);

static TAutoConsoleVariable<float> CVarDepthOfFieldDepthBlurScale(
	TEXT("r.DepthOfField.DepthBlur.Scale"),
	1.0f,
	TEXT("This scale multiplier only affects the CircleDOF DepthBlur feature. This is applied after r.DepthOfField.DepthBlur.ResolutionScale.\n")
	TEXT(" 0: Disable Depth Blur\n")
	TEXT(" x: Multiply the existing Depth Blur Radius with x\n")
	TEXT("-x: Override the existing Depth Blur Radius with x\n")
	TEXT(" 1: No adjustments (default)"),
	ECVF_RenderThreadSafe | ECVF_Cheat);

static TAutoConsoleVariable<float> CVarDepthOfFieldDepthBlurResolutionScale(
	TEXT("r.DepthOfField.DepthBlur.ResolutionScale"),
	1.0f,
	TEXT("This scale multiplier only affects the CircleDOF DepthBlur feature. It's a temporary hack.\n")
	TEXT("It lineary scale the DepthBlur by the resolution increase over 1920 (in width), does only affect resolution larger than that.\n")
	TEXT("Actual math: float Factor = max(ViewWidth / 1920 - 1, 0); DepthBlurRadius *= 1 + Factor * (CVar - 1)\n")
	TEXT(" 1: No adjustments (default)\n")
	TEXT(" x: if the resolution is 1920 there is no change, if 2x larger than 1920 it scale the radius by x"),
	ECVF_RenderThreadSafe | ECVF_Cheat);
#endif

static TAutoConsoleVariable<float> CVarSSAOFadeRadiusScale(
	TEXT("r.AmbientOcclusion.FadeRadiusScale"),
	1.0f,
	TEXT("Allows to scale the ambient occlusion fade radius (SSAO).\n")
	TEXT(" 0.01:smallest .. 1.0:normal (default), <1:smaller, >1:larger"),
	ECVF_Cheat | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarExposureOffset(
	TEXT("r.ExposureOffset"),
	0.0f,
	TEXT("For adjusting the exposure on top of post process settings and eye adaptation. 0: default"),
	ECVF_Cheat);

// Engine default (project settings):

static TAutoConsoleVariable<int32> CVarDefaultTonemappingMethod(
	TEXT("r.DefaultFeature.TonemappingMethod"),
	static_cast<int32>(ETonemappingMethod::Filmic),
	TEXT("Engine default (project setting) for the tone curve used when post-process settings select Project Default\n")
	TEXT(" 0: Filmic (default)\n")
	TEXT(" 1: Standard ACES\n")
	TEXT("Standard ACES uses the ACES 2.0 output transform by default.\n")
	TEXT("Note that Unreal applies an additional scene-color multiplier of 1.5 by default; see r.HDR.Aces.SceneColorMultiplier.\n")
	TEXT("Standard ACES SDR output defaults to BT.1886 gamma 2.4; see r.LUT.TonemappingSDRInvEOTF."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarDefaultBloom(
	TEXT("r.DefaultFeature.Bloom"),
	1,
	TEXT("Engine default (project setting) for Bloom is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, set BloomIntensity to 0\n")
	TEXT(" 1: on (default)"));

static TAutoConsoleVariable<int32> CVarDefaultAmbientOcclusion(
	TEXT("r.DefaultFeature.AmbientOcclusion"),
	1,
	TEXT("Engine default (project setting) for AmbientOcclusion is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, sets AmbientOcclusionIntensity to 0\n")
	TEXT(" 1: on (default)"));

static TAutoConsoleVariable<int32> CVarDefaultAmbientOcclusionStaticFraction(
	TEXT("r.DefaultFeature.AmbientOcclusionStaticFraction"),
	1,
	TEXT("Engine default (project setting) for AmbientOcclusion is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, sets AmbientOcclusionStaticFraction to 0\n")
	TEXT(" 1: on (default, costs extra pass, only useful if there is some baked lighting)"));

static TAutoConsoleVariable<int32> CVarDefaultAutoExposure(
	TEXT("r.DefaultFeature.AutoExposure"),
	1,
	TEXT("Engine default (project setting) for AutoExposure is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, sets AutoExposureMinBrightness and AutoExposureMaxBrightness to 1\n")
	TEXT(" 1: on (default)"));

static TAutoConsoleVariable<int32> CVarDefaultAutoExposureMethod(
	TEXT("r.DefaultFeature.AutoExposure.Method"),
	0,
	TEXT("Engine default (project setting) for AutoExposure Method (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: Histogram based (requires compute shader, default)\n")
	TEXT(" 1: Basic AutoExposure"));

static TAutoConsoleVariable<float> CVarDefaultAutoExposureBias(
	TEXT("r.DefaultFeature.AutoExposure.Bias"),
	1.0f,
	TEXT("Engine default (project setting) for AutoExposure Exposure Bias (postprocess volume/camera/game setting still can override)\n"));

static TAutoConsoleVariable<int32> CVarDefaultAutoExposureExtendDefaultLuminanceRange(
	TEXT("r.DefaultFeature.AutoExposure.ExtendDefaultLuminanceRange"),
	0,
	TEXT("Whether the default values for AutoExposure should support an extended range of scene luminance.\n")
	TEXT("This also change the PostProcessSettings.Exposure.MinBrightness, MaxBrightness, HistogramLogMin and HisogramLogMax\n")
	TEXT("to be expressed in EV100 values instead of in Luminance and Log2 Luminance.\n")
	TEXT(" 0: Legacy range (UE4 default)\n")
	TEXT(" 1: Extended range (UE5 default)"));

static TAutoConsoleVariable<float> CVarDefaultLocalExposureHighlightContrast(
	TEXT("r.DefaultFeature.LocalExposure.HighlightContrastScale"),
	1.0f,
	TEXT("Engine default (project setting) for Local Exposure Highlight Contrast (postprocess volume/camera/game setting still can override)\n"));

static TAutoConsoleVariable<float> CVarDefaultLocalExposureShadowContrast(
	TEXT("r.DefaultFeature.LocalExposure.ShadowContrastScale"),
	1.0f,
	TEXT("Engine default (project setting) for Local Exposure Shadow Contrast (postprocess volume/camera/game setting still can override)\n"));

static TAutoConsoleVariable<int32> CVarDefaultMotionBlur(
	TEXT("r.DefaultFeature.MotionBlur"),
	1,
	TEXT("Engine default (project setting) for MotionBlur is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, sets MotionBlurAmount to 0\n")
	TEXT(" 1: on (default)"));

// off by default for better performance and less distractions
static TAutoConsoleVariable<int32> CVarDefaultLensFlare(
	TEXT("r.DefaultFeature.LensFlare"),
	0,
	TEXT("Engine default (project setting) for LensFlare is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off, sets LensFlareIntensity to 0\n")
	TEXT(" 1: on"));

// see EAntiAliasingMethod
static TAutoConsoleVariable<int32> CVarDefaultAntiAliasing(
	TEXT("r.AntiAliasingMethod"),
	4,
	TEXT("Engine default (project setting) for AntiAliasingMethod is (postprocess volume/camera/game setting still can override)\n")
	TEXT(" 0: off (no anti-aliasing)\n")
	TEXT(" 1: Fast Approximate Anti-Aliasing (FXAA)\n")
	TEXT(" 2: Temporal Anti-Aliasing (TAA)\n")
	TEXT(" 3: Multisample Anti-Aliasing (MSAA, Only available on the desktop forward renderer)\n")
	TEXT(" 4: Temporal Super-Resolution (TSR, Default)\n")
	TEXT(" 5: Subpixel Morphological Anti-Aliasing (SMAA)"),
	ECVF_Preview | ECVF_RenderThreadSafe);

// see ELightUnits
static TAutoConsoleVariable<int32> CVarDefaultPointLightUnits(
	TEXT("r.DefaultFeature.LightUnits"),
	1,
	TEXT("Default units to use for point, spot and rect lights\n")
	TEXT(" 0: unitless \n")
	TEXT(" 1: candelas (default)\n")
	TEXT(" 2: lumens"));

static TAutoConsoleVariable<float> CVarMotionBlurScale(
	TEXT("r.MotionBlur.Scale"),
	1.0f,
	TEXT("Allows to scale the postprocess intensity/amount setting in the postprocess.\n")
	TEXT("1: don't do any scaling (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarMotionBlurAmount(
	TEXT("r.MotionBlur.Amount"),
	-1.0f,
	TEXT("Allows to override the postprocess setting (scale of motion blur)\n")
	TEXT("-1: override (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarMotionBlurMax(
	TEXT("r.MotionBlur.Max"),
	-1.0f,
	TEXT("Allows to override the postprocess setting (max length of motion blur, in percent of the screen width)\n")
	TEXT("-1: override (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarMotionBlurTargetFPS(
	TEXT("r.MotionBlur.TargetFPS"),
	-1,
	TEXT("Allows to override the postprocess setting (target FPS for motion blur velocity length scaling).\n")
	TEXT("-1: override (default)")
	TEXT(" 0: target current frame rate with moving average\n")
	TEXT("[1,120]: target FPS for motion blur velocity scaling"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarSceneColorFringeMax(
	TEXT("r.SceneColorFringe.Max"),
	-1.0f,
	TEXT("Allows to clamp the postprocess setting (in percent, Scene chromatic aberration / color fringe to simulate an artifact that happens in real-world lens, mostly visible in the image corners)\n")
	TEXT("-1: don't clamp (default)\n")
	TEXT("-2: to test extreme fringe"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarTonemapperQuality(
	TEXT("r.Tonemapper.Quality"),
	5,
	TEXT("Defines the Tonemapper Quality in the range 0..5\n")
	TEXT("Depending on the used settings we might pick a faster shader permutation\n")
	TEXT(" 0: basic tonemapper only, lowest quality\n")
	TEXT(" 2: + Vignette\n")
	TEXT(" 4: + Grain\n")
	TEXT(" 5: (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarEnableTemporalUpsample(
	TEXT("r.TemporalAA.Upsampling"),
	1,
	TEXT("Whether to do primary screen percentage with temporal AA or not.\n")
	TEXT(" 0: use spatial upscale pass independently of TAA;\n")
	TEXT(" 1: TemporalAA performs spatial and temporal upscale as screen percentage method (default)."),
	ECVF_Preview | ECVF_RenderThreadSafe);

float GDefaultUpdateOrthoNearPlane = 0.0f;
static FAutoConsoleVariableRef CVarDefaultUpdateOrthoNearPlane(
	TEXT("r.Ortho.DefaultUpdateNearClipPlane"),
	GDefaultUpdateOrthoNearPlane,
	TEXT("Ortho near clip plane value to correct to when using ortho near clip correction"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarAllowOrthoNearPlaneCorrection(
	TEXT("r.Ortho.AllowNearPlaneCorrection"),
	true,
	TEXT("Orthographic near planes can be behind the camera position, which causes some issues with Unreal resolving lighting behind the camera position ")
	TEXT("This CVar enables the Orthographic cameras globally to automatically update the camera location to match the NearPlane location, ")
	TEXT("and force the pseudo camera position to be the replaced near plane location for the projection matrix calculation. ")
	TEXT("This means Unreal can resolve lighting behind the camera correctly."),
	ECVF_Default
);

static TAutoConsoleVariable<bool> CVarOrthoCameraHeightAsViewTarget(
	TEXT("r.Ortho.CameraHeightAsViewTarget"),
	true,
	TEXT("Sets whether to use the camera height as a pseudo camera to view target.\n")
	TEXT("Primarily helps with VSM clipmap selection and avoids overcorrecting NearPlanes.\n"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static int32 GHairStrandsComposeDOFDepth = 1;
static FAutoConsoleVariableRef CVarHairStrandsComposeDOFDepth(
	TEXT("r.HairStrands.DOFDepth"), 
	GHairStrandsComposeDOFDepth, 
	TEXT("Compose hair with DOF by lerping hair depth based on its opacity."),
	ECVF_RenderThreadSafe);

bool GetHairStrandsDepthOfFieldUseHairDepth()
{
	return GHairStrandsComposeDOFDepth > 0 ? 1 : 0;
}

bool FSceneViewProjectionData::UpdateOrthoPlanes(FSceneViewProjectionData* InOutProjectionData, float& NearPlane, float& FarPlane, float HalfOrthoWidth, bool bUseCameraHeightAsViewTarget)
{
	if (!InOutProjectionData || !CVarAllowOrthoNearPlaneCorrection.GetValueOnAnyThread())
	{
		return false;
	}
	
	//Get the ViewForward vector from the RotationMatrix + ensure it is normalized.
	FVector ViewForward = InOutProjectionData->ViewRotationMatrix.GetColumn(2);
	ViewForward.Normalize();

	float PlaneDifference = FarPlane - NearPlane;
	if(InOutProjectionData->CameraToViewTarget.Length() > 0)
	{
		//Store the ViewTargetLocation to correct it for the repositioned ViewOrigin.
		FVector ViewTargetLocation = InOutProjectionData->ViewOrigin + InOutProjectionData->CameraToViewTarget;
		//OrthoNearClipPlane is negative at this point + we are moving the theoretical camera position backwards.
		InOutProjectionData->ViewOrigin += InOutProjectionData->CameraToViewTarget +(ViewForward * NearPlane);
		//Save out the new CameraToViewTarget vector.
		InOutProjectionData->CameraToViewTarget = ViewTargetLocation - InOutProjectionData->ViewOrigin;
	}
	else
	{	
		/**
		* Use the height of the camera as a sort of pseudo CameraToViewTarget to remove camera position as much as possible so we minimise the near clip plane distance.
		* Depends on view direction being top down as when we get to a side view, the scale grows much larger and it becomes redundant.
		*/
		float CameraHeightAdjustment = 0.0f;
		if (CVarOrthoCameraHeightAsViewTarget.GetValueOnAnyThread() && bUseCameraHeightAsViewTarget)
		{
			CameraHeightAdjustment = FMath::Abs(FMath::Min(InOutProjectionData->ViewOrigin.Z, HalfOrthoWidth)) * FMath::Abs(ViewForward.Z);
		}
		InOutProjectionData->ViewOrigin += ViewForward * (CameraHeightAdjustment + NearPlane);
	}
	NearPlane = GDefaultUpdateOrthoNearPlane;
	FarPlane = NearPlane + PlaneDifference;

	return true;
}

bool FSceneViewProjectionData::UpdateOrthoPlanes(FMinimalViewInfo& MinimalViewInfo)
{
	if(MinimalViewInfo.bUpdateOrthoPlanes)
	{
		return UpdateOrthoPlanes(MinimalViewInfo.OrthoNearClipPlane, MinimalViewInfo.OrthoFarClipPlane, MinimalViewInfo.OrthoWidth/2.0f, MinimalViewInfo.bUseCameraHeightAsViewTarget);
	}
	return false;
}

bool FSceneViewProjectionData::UpdateOrthoPlanes(bool bUseCameraHeightAsViewTarget)
{
	/**
	* This function takes the existing projection matrix and moves the nearplane + view origin.
	* Separating this step from the near plane calculation logic itself helps avoid applying the NearPlane correctiontwice /makes it easier to read.
	*/
	if(IsPerspectiveProjection() 
		|| !CVarAllowOrthoNearPlaneCorrection.GetValueOnAnyThread()
		|| ProjectionMatrix.M[2][2] == 0.0 
		|| ProjectionMatrix.M[2][2] == ProjectionMatrix.M[2][3])
	{ 
		return false;	
	}

	//Get existing Near and Far plane + their difference
	float NearPlane = static_cast<float>(ProjectionMatrix.M[3][3] - ProjectionMatrix.M[3][2]) / (ProjectionMatrix.M[2][2] - ProjectionMatrix.M[2][3]);
	float FarPlane = NearPlane - 1.0f/static_cast<float>(ProjectionMatrix.M[2][2]);
	float PlaneDifference = FarPlane - NearPlane;
	if (FarPlane - NearPlane == 0.0f)
	{
		return false;
	}

	float HalfInvOrthoWidth = static_cast<float>(ProjectionMatrix.M[0][0]);
	if (HalfInvOrthoWidth == 0.0f)
	{
		return false;
	}
	UpdateOrthoPlanes(NearPlane, FarPlane, 1.0f / HalfInvOrthoWidth, bUseCameraHeightAsViewTarget);

	const float ZScale = 1.0f / (FarPlane - NearPlane);
	const float ZOffset = -NearPlane;

	//Only the Near/Far plane elements need correcting, OrthoWidth/Height remains the same
	ProjectionMatrix.M[2][2] = -ZScale;
	ProjectionMatrix.M[3][2] = 1.0f - (ZOffset * ZScale);

	return true;
}

FSceneViewOwner::FSceneViewOwner(const AActor* InActor)
	: ActorUniqueId(InActor ? InActor->GetUniqueID() : 0)
	, Actor(InActor)
{
}

void FSceneViewOwner::operator=(const AActor* InActor)
{
	Actor = InActor;
	ActorUniqueId = InActor ? InActor->GetUniqueID() : 0;
}

void FSceneView::SetupViewFrustum()
{
	if (SceneViewInitOptions.OverrideFarClippingPlaneDistance > 0.0f)
	{
		const FPlane FarPlane(ViewMatrices.GetViewOrigin() + GetViewDirection() * SceneViewInitOptions.OverrideFarClippingPlaneDistance, GetViewDirection());
		// Derive the view frustum from the view projection matrix, overriding the far plane
		GetViewFrustumBounds(ViewFrustum, ViewMatrices.GetWorldToClip(), FarPlane, true, false);
	}
	else
	{
		// Derive the view frustum from the view projection matrix.
		GetViewFrustumBounds(ViewFrustum, ViewMatrices.GetWorldToClip(), false);
	}

	// Use a unified frustum for culling in single pass stereo (i.e. when we're drawing both eyes in one pass rather than
	// rendering them separately as separate views).
	ISceneViewHost& Host = ISceneViewHost::Get();
	IStereoRendering* StereoRenderingDevice = bIsSinglePassStereo && IStereoRendering::IsStereoEyeView(*this) ? Host.GetStereoRenderingDevice() : nullptr;

	if (StereoRenderingDevice)
	{
		StereoCullingFrustum = MakeShared<FConvexVolume>();

		FVector MonoLocation = ViewLocation;
		FRotator MonoRotation = ViewRotation;

		// ViewLocation/ViewRotation for a stereo eye already include that eye's relative pose.
		// Recover the head-centered base pose first so eSSE_MONOSCOPIC starts from the mono view,
		// then let the stereo device apply the monoscopic backward offset and combined projection.
		if (StereoViewIndex != INDEX_NONE)
		{
			FQuat EyeOrientation;
			FVector EyePosition;
			if (Host.GetRelativeEyePose(StereoViewIndex, EyeOrientation, EyePosition))
			{
				const FQuat BaseViewOrientation = MonoRotation.Quaternion() * EyeOrientation.Inverse();
				MonoLocation -= BaseViewOrientation.RotateVector(EyePosition);
				MonoRotation = BaseViewOrientation.Rotator();
			}
		}

		const FVector BaseViewLocation = MonoLocation;
		StereoRenderingDevice->CalculateStereoViewOffset(eSSE_MONOSCOPIC, MonoRotation, WorldToMetersScale, MonoLocation);
		const FMatrix ViewRotationMatrix = FInverseRotationMatrix(MonoRotation) * FMatrix(
			FPlane(0, 0, 1, 0),
			FPlane(1, 0, 0, 0),
			FPlane(0, 1, 0, 0),
			FPlane(0, 0, 0, 1));
		const FMatrix ViewMatrixForCulling = FTranslationMatrix(-MonoLocation) * ViewRotationMatrix;
		const FMatrix ViewProjForCulling = ViewMatrixForCulling * StereoRenderingDevice->GetStereoProjectionMatrix(eSSE_MONOSCOPIC);

		if (SceneViewInitOptions.OverrideFarClippingPlaneDistance > 0.0f)
		{
			const FVector MonoViewDirection = MonoRotation.Vector();
			const FPlane FarPlane(BaseViewLocation + MonoViewDirection * SceneViewInitOptions.OverrideFarClippingPlaneDistance, MonoViewDirection);
			// Derive the frustum from the view projection matrix, overriding the far plane
			GetViewFrustumBounds(*StereoCullingFrustum, ViewProjForCulling, FarPlane, true, false);
		}
		else
		{
			// Derive the frustum from the view projection matrix.
			GetViewFrustumBounds(*StereoCullingFrustum, ViewProjForCulling, false);
		}

		CullingOrigin = MonoLocation;
	}
	else
	{
		StereoCullingFrustum = nullptr;
		CullingOrigin = ViewMatrices.GetViewOrigin();
	}

	// Derive the view's near clipping distance and plane.
	bHasNearClippingPlane = ViewMatrices.GetWorldToClip().GetFrustumNearPlane(NearClippingPlane);
	NearClippingDistance = ViewMatrices.ComputeNearPlane();
}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
namespace ShadowFreezeCamera
{
	static TOptional<FViewMatrices> Backup;

	void Init(const FViewMatrices& Matrices)
	{
		const bool bShadowFreezeCamera = CVarShadowFreezeCamera.GetValueOnAnyThread() != 0;

		if (bShadowFreezeCamera)
		{
			if (!Backup)
			{
				Backup.Emplace(Matrices);
			}
		}
		else
		{
			Backup.Reset();
		}
	}
}
#endif

static EShaderPlatform ResolveSceneViewShaderPlatform(const FSceneViewInitOptions& InitOptions)
{
	checkf(InitOptions.ShaderPlatform == SP_NumPlatforms
		|| !InitOptions.ViewFamily
		|| InitOptions.ShaderPlatform == InitOptions.ViewFamily->GetShaderPlatform(),
		TEXT("FSceneView: InitOptions.ShaderPlatform (%d) is not equal with ViewFamily->GetShaderPlatform() (%d)"),
		(int32)InitOptions.ShaderPlatform,
		(int32)(InitOptions.ViewFamily ? InitOptions.ViewFamily->GetShaderPlatform() : SP_NumPlatforms));

	EShaderPlatform Resolved;
	if (InitOptions.ShaderPlatform != SP_NumPlatforms)
	{
		Resolved = InitOptions.ShaderPlatform;
	}
	else if (InitOptions.ViewFamily)
	{
		Resolved = InitOptions.ViewFamily->GetShaderPlatform();
	}
	else
	{
		Resolved = GMaxRHIShaderPlatform;
	}

	checkf(Resolved != SP_NumPlatforms, TEXT("FSceneView: Invalid ShaderPlatform"));
	return Resolved;
}

FSceneView::FSceneView(const FSceneViewInitOptions& InitOptions)
	: Family(InitOptions.ViewFamily)
	, State(InitOptions.SceneViewStateInterface)
	, DynamicMeshElementsShadowCullFrustum(nullptr)
	, PreShadowTranslation(FVector::ZeroVector)
	, ViewActor(InitOptions.ViewActor)
	, PlayerIndex(InitOptions.PlayerIndex)
	, Drawer(InitOptions.ViewElementDrawer)
	, UnscaledViewRect(InitOptions.GetConstrainedViewRect())
	, UnconstrainedViewRect(InitOptions.GetViewRect())
	, MaxShadowCascades(10)
	, ViewMatrices(InitOptions)
	, ViewLocation(InitOptions.ViewLocation)
	, ViewRotation(InitOptions.ViewRotation)
	, BaseHmdOrientation(EForceInit::ForceInit)
	, BaseHmdLocation(ForceInitToZero)
	, WorldToMetersScale(InitOptions.WorldToMetersScale)
	, ProjectionMatrixUnadjustedForRHI(InitOptions.ProjectionMatrix)
	, BackgroundColor(InitOptions.BackgroundColor)
	, OverlayColor(InitOptions.OverlayColor)
	, ColorScale(InitOptions.ColorScale)
	, SkylightScale(InitOptions.SkylightScale)
	, StereoPass(InitOptions.StereoPass)
	, StereoViewIndex(InitOptions.StereoViewIndex)
	, PrimaryViewIndex(INDEX_NONE)
	, bAllowCrossGPUTransfer(true)
	, bOverrideGPUMask(false)
	, GPUMask(FRHIGPUMask::GPU0())
	, bRenderFirstInstanceOnly(false)
	, DiffuseOverrideParameter(FVector4(0,0,0,1))
	, SpecularOverrideParameter(FVector4(0,0,0,1))
	, NormalOverrideParameter(FVector4(0,0,0,1))
	, RoughnessOverrideParameter(FVector2f(0,1))
	, AmbientOcclusionOverrideParameter(0.0f, 1.0f)
	, MaterialTextureMipBias(0.f)
	, HiddenPrimitives(InitOptions.HiddenPrimitives)
	, ShowOnlyPrimitives(InitOptions.ShowOnlyPrimitives)
	, OriginOffsetThisFrame(InitOptions.OriginOffsetThisFrame)
	, LODDistanceFactor(InitOptions.LODDistanceFactor)
	, bCameraCut(InitOptions.bInCameraCut)
	, CursorPos(InitOptions.CursorPos)
#if WITH_EDITOR
	, SequencerState(InitOptions.SequencerState)
#endif
	, bIsGameView(false)
	, bIsViewInfo(false)
	, bIsSceneCapture(InitOptions.bIsSceneCapture)
	, bIsSceneCaptureCube(InitOptions.bIsSceneCaptureCube)
	, bEyeAdaptationAllViewPixels(false)
	, bSceneCaptureUsesRayTracing(InitOptions.bSceneCaptureUsesRayTracing)
	, bIsReflectionCapture(InitOptions.bIsReflectionCapture)
	, bIsPlanarReflection(InitOptions.bIsPlanarReflection)
	, bIsVirtualTexture(false)
	, bIsOfflineRender(false)
	, bRenderSceneTwoSided(false)
	, bIsLocked(false)
	, bStaticSceneOnly(false)
	, bIsInstancedStereoEnabled(false)
	, bIsMobileMultiViewEnabled(false)
	, bShouldBindInstancedViewUB(false)
	, bIsSinglePassStereo(false)
	, bForceCameraVisibilityReset(false)
	, bDisableDistanceBasedFadeTransitions(false)
	, bExcludeFromSceneTextureExtents(InitOptions.bExcludeFromSceneTextureExtents)
	, bForcePathTracerReset(false)
	, PathTracerSeedOffset(0)
	, UnderwaterDepth(-1.0f)
	, GlobalClippingPlane(FPlane(0, 0, 0, 0))
	, LensPrincipalPointOffsetScale(0.0f, 0.0f, 1.0f, 1.0f)
#if WITH_EDITOR
	, bAllowTranslucentPrimitivesInHitProxy( true )
	, bHasSelectedComponents( false )
#endif
	, AntiAliasingMethod(AAM_None)
	, PrimaryScreenPercentageMethod(EPrimaryScreenPercentageMethod::SpatialUpscale)
	, ShaderPlatform(ResolveSceneViewShaderPlatform(InitOptions))
	, FeatureLevel(FDataDrivenShaderPlatformInfo::GetMaxFeatureLevel(ShaderPlatform))
{
	SceneViewInitOptions = FSceneViewInitOptions(InitOptions);

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	ShadowFreezeCamera::Init(ViewMatrices);
#endif // !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

	// Query instanced stereo and multi-view state
	{
		// The shader variants that are compiled have ISR or MMV _enabled_ in the shader, even if the current ViewFamily doesn't
		// require multiple views functionality.
		Aspects = UE::StereoRenderUtils::FStereoShaderAspects(ShaderPlatform);
		bShouldBindInstancedViewUB = Aspects.IsInstancedStereoEnabled() || Aspects.IsMobileMultiViewEnabled();

		if (Family && Family->bRequireMultiView && !Aspects.IsMobileMultiViewEnabled())
		{
			UE_LOGF(LogMultiView, Fatal, "Family requires Mobile Multi-View, but it is not supported by the RHI and no fallback is available.");
		}

		if (Aspects.IsSinglePassStereoEnabled())
		{
			checkf((Aspects.IsInstancedStereoEnabled() || Aspects.IsMobileMultiViewEnabled()) &&
				!(Aspects.IsInstancedStereoEnabled() && Aspects.IsMobileMultiViewEnabled()),
				TEXT("If single pass stereo is enabled, either instanced stereo or mobile multi-view needs to be enabled as well but not both."));

			// Planar reflections have bIsSceneCapture == true, but can have instanced stereo views
			const bool bIsSingleViewCapture = (bIsSceneCapture || bIsReflectionCapture) && !bIsPlanarReflection;
			bIsInstancedStereoEnabled = !bIsSingleViewCapture && Aspects.IsInstancedStereoEnabled();
			
			if (Aspects.IsMobileMultiViewEnabled())
			{
				bIsMobileMultiViewEnabled = !bIsSingleViewCapture && Family && Family->bRequireMultiView;
				MultiViewCount = bIsMobileMultiViewEnabled ? 2 : 1;
			}
			
			bIsSinglePassStereo = bIsInstancedStereoEnabled || bIsMobileMultiViewEnabled;
		}
	}
	
	// Stereo setup needs to be done before this as that influences how the culling frustrum is created.
	SetupViewFrustum();

	// Determine whether the view should reverse the cull mode due to a negative determinant.  Only do this for a valid scene
	bReverseCulling = (Family && Family->Scene) ? ViewMatrices.GetWorldToView().Determinant() < 0.0f : false;

	// Setup transformation constants to be used by the graphics hardware to transform device normalized depth samples
	// into world oriented z.
	InvDeviceZToWorldZTransform = CreateInvDeviceZToWorldZTransform(ProjectionMatrixUnadjustedForRHI);

	static TConsoleVariableData<int32>* SortPolicyCvar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.TranslucentSortPolicy"));
	TranslucentSortPolicy = static_cast<ETranslucentSortPolicy::Type>(SortPolicyCvar->GetValueOnAnyThread());

	ISceneViewHost& Host = ISceneViewHost::Get();
	TranslucentSortAxis = Host.GetTranslucentSortAxis();

	// As the world is only accessible from the game thread, bIsGameView should be explicitly
	// set on any other thread.
	if (IsInGameThread())
	{
		bIsGameView = Host.IsGameWorld(Family ? Family->Scene : nullptr);
	}

	if (ViewMatrices.IsPerspectiveProjection())
	{
		bUseFieldOfViewForLOD = InitOptions.bUseFieldOfViewForLOD;
		FOV = InitOptions.FOV;
		DesiredFOV = InitOptions.DesiredFOV;
	}
	else
	{
		bUseFieldOfViewForLOD = false;
		FOV = 0.0f;
		DesiredFOV = 0.0f;
	}

	DrawDynamicFlags = EDrawDynamicFlags::None;
	bAllowTemporalJitter = true;

#if WITH_EDITOR
	EditorViewBitflag = InitOptions.EditorViewBitflag;

	SelectionOutlineColor = Host.GetSelectionOutlineColor();
	SubduedSelectionOutlineColor = Host.GetSubduedSelectionOutlineColor();
#endif

	SetupAntiAliasingMethod();

	if (AntiAliasingMethod == AAM_TSR)
	{
		PrimaryScreenPercentageMethod = EPrimaryScreenPercentageMethod::TemporalUpscale;
	}
	else if (AntiAliasingMethod == AAM_TemporalAA && CVarEnableTemporalUpsample.GetValueOnAnyThread() != 0)
	{
		PrimaryScreenPercentageMethod = EPrimaryScreenPercentageMethod::TemporalUpscale;
	}

	if (Family)
	{
		// Find the primary view in the view family, if this is the primary view itself assume it'll be added at the back of the family.
		PrimaryViewIndex = Family->Views.Num();
		if (IStereoRendering::IsASecondaryView(*this))
		{
			check(Family->Views.Num() >= 1);
			while (--PrimaryViewIndex >= 0)
			{
				const FSceneView* PrimaryView = Family->Views[PrimaryViewIndex];
				if (IStereoRendering::IsAPrimaryView(*PrimaryView))
				{
					break;
				}
			}
		}

		if (Family->bResolveScene && Family->EngineShowFlags.As<FPostProcessShowFlags>().PostProcessing)
		{
			EyeAdaptationViewState = State;

			// When rendering in stereo we want to use the same exposure for both eyes.
			if (IStereoRendering::IsASecondaryView(*this))
			{
				check(Family->Views.Num() >= 1);
				const FSceneView* PrimaryView = Family->Views[PrimaryViewIndex];
				if (IStereoRendering::IsAPrimaryView(*PrimaryView))
				{
					EyeAdaptationViewState = PrimaryView->State;
				}
			}
		}

		//  Cube maps need to share eye adaptation to avoid seams.
		if (bIsSceneCaptureCube && Family->EngineShowFlags.As<FPostProcessShowFlags>().PostProcessing && Family->Views.Num())
		{
			EyeAdaptationViewState = Family->Views[0]->State;
		}

		// User specified exposure view state, for sharing exposure across views (for example, for movie render queue high-res tiled rendering)
		if (InitOptions.ExposureSceneViewStateInterface)
		{
			EyeAdaptationViewState = InitOptions.ExposureSceneViewStateInterface;
		}
	}

#if DO_CHECK || USING_CODE_ANALYSIS
	check(VerifyMembersChecks());
#endif
}

FSceneView::~FSceneView() = default;

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
const FViewMatrices& FSceneView::GetShadowViewMatrices() const
{
	return ShadowFreezeCamera::Backup ? *ShadowFreezeCamera::Backup : ViewMatrices;
}
#endif

int32 FSceneView::GetMultiViewCount() const
{
	return MultiViewCount;
}

bool FSceneView::UsesMobileMultiViewShaders() const
{
	return Aspects.IsMobileMultiViewEnabled();
}

bool FSceneView::UsesInstancedStereoShaders() const
{
	return Aspects.IsInstancedStereoEnabled();
}

bool FSceneView::IsInstancedStereo() const
{
	return bIsInstancedStereoEnabled && IStereoRendering::IsStereoEyeView(*this);
}

FRDGTextureDesc FSceneView::CreateStereoTextureDesc(FIntPoint Size, EPixelFormat Format, FClearValueBinding Clear, ETextureCreateFlags Flags) const
{
	return
		UsesMobileMultiViewShaders() ?
		FRDGTextureDesc::Create2DArray(Size, Format, Clear, Flags, MultiViewCount) :
		FRDGTextureDesc::Create2D(Size, Format, Clear, Flags);
}

#if DO_CHECK || USING_CODE_ANALYSIS
bool FSceneView::VerifyMembersChecks() const
{
	bool bIsTemporalAccumulation = IsTemporalAccumulationBasedMethod(AntiAliasingMethod);

	if (PrimaryScreenPercentageMethod == EPrimaryScreenPercentageMethod::TemporalUpscale)
	{
		checkf(bIsTemporalAccumulation, TEXT("ScreenPercentageMethod == EPrimaryScreenPercentageMethod::TemporalUpscale requires TAA, TSR or custom Temporal Upscaler"));
	}

	if (bIsTemporalAccumulation)
	{
		checkf(State, TEXT("TemporalAA requires the view to have a valid state."));
	}

	return true;
}
#endif


void FSceneView::SetupAntiAliasingMethod()
{
	{
		int32 Value = GetDefaultAntiAliasingMethod(FeatureLevel);
		if (Value >= 0 && Value < AAM_MAX)
		{
			AntiAliasingMethod = (EAntiAliasingMethod)Value;
		}
	}

	if (Family)
	{
		const bool bWillApplyTemporalAA = Family->EngineShowFlags.As<FPostProcessShowFlags>().PostProcessing || bIsPlanarReflection;

		if (!bWillApplyTemporalAA || !Family->EngineShowFlags.As<FPostProcessShowFlags>().AntiAliasing)
		{
			AntiAliasingMethod = AAM_None;
		}

		if (AntiAliasingMethod == AAM_TemporalAA)
		{
			if (!Family->EngineShowFlags.As<FPostProcessShowFlags>().TemporalAA || !Family->bRealtimeUpdate || !SupportsGen4TAA(GetShaderPlatform()))
			{
				AntiAliasingMethod = AAM_FXAA;
			}
		}
		else if (AntiAliasingMethod == AAM_TSR)
		{
			// TODO(TSR): Support TSR with bRealtimeUpdate
			if (!Family->EngineShowFlags.As<FPostProcessShowFlags>().TemporalAA || !Family->bRealtimeUpdate || !SupportsAnyTSR(GetShaderPlatform()))
			{
				AntiAliasingMethod = AAM_FXAA;
			}
		}

		checkf(Family->GetTemporalUpscalerInterface() == nullptr, TEXT("ITemporalUpscaler should be set up in FSceneViewExtensionBase::BeginRenderViewFamily()"));
	}

	// TemporalAA requires view state for history.
	if (IsTemporalAccumulationBasedMethod(AntiAliasingMethod) && !State)
	{
		AntiAliasingMethod = AAM_None;
	}
}

FVector FSceneView::GetTemporalLODOrigin(int32 Index, bool bUseLaggedLODTransition) const
{
	if (bUseLaggedLODTransition && State)
	{
		const FTemporalLODState& LODState = AsConst(*State).GetTemporalLODState();
		if (LODState.TemporalLODLag != 0.0f)
		{
			return LODState.TemporalLODViewOrigin[Index];
		}
	}
	return ViewMatrices.GetViewOrigin();
}

float FSceneView::GetTemporalLODTransition() const
{
	if (State)
	{
		return State->GetTemporalLODTransition();
	}
	return 0.0f;
}

uint32 FSceneView::GetViewKey() const
{
	if (State)
	{
		return State->GetViewKey();
	}
	return 0;
}

void FSceneView::UpdateProjectionMatrix(const FMatrix& NewProjectionMatrix)
{
	ProjectionMatrixUnadjustedForRHI = NewProjectionMatrix;
	InvDeviceZToWorldZTransform = CreateInvDeviceZToWorldZTransform(ProjectionMatrixUnadjustedForRHI);

	// Update init options before creating new view matrices
	SceneViewInitOptions.ProjectionMatrix = NewProjectionMatrix;

	// Create new matrices
	FViewMatrices NewViewMatrices = FViewMatrices(SceneViewInitOptions);
	ViewMatrices = NewViewMatrices;

	SetupViewFrustum();
}

void FSceneView::UpdateViewMatrix()
{
	FVector StereoViewLocation = ViewLocation;
	FRotator StereoViewRotation = ViewRotation;
	IStereoRendering* StereoRenderingDevice = ISceneViewHost::Get().GetStereoRenderingDevice();
	if (StereoRenderingDevice && IStereoRendering::IsStereoEyePass(StereoPass))
	{
		StereoRenderingDevice->CalculateStereoViewOffset(StereoViewIndex, StereoViewRotation, WorldToMetersScale, StereoViewLocation);
		ViewLocation = StereoViewLocation;
		ViewRotation = StereoViewRotation;
	}

	ViewMatrices.UpdateViewMatrix(StereoViewLocation, StereoViewRotation);
	GetViewFrustumBounds(ViewFrustum, ViewMatrices.GetWorldToClip(), false);
}

void FSceneView::UpdatePlanarReflectionViewMatrix(const FSceneView& SourceView, const FMirrorMatrix& MirrorMatrix)
{
	ViewMatrices.UpdatePlanarReflectionViewMatrix(SourceView.ViewMatrices, MirrorMatrix);

	// Update bounds
	GetViewFrustumBounds(ViewFrustum, ViewMatrices.GetWorldToClip(), false);
}

FVector4 FSceneView::WorldToScreen(const FVector& WorldPoint) const
{
	return ViewMatrices.GetWorldToClip().TransformFVector4(FVector4(WorldPoint,1));
}

FVector FSceneView::ScreenToWorld(const FVector4& ScreenPoint) const
{
	return ViewMatrices.GetClipToWorld().TransformFVector4(ScreenPoint);
}

bool FSceneView::ScreenToPixel(const FVector4& ScreenPoint,FVector2D& OutPixelLocation) const
{
	if(ScreenPoint.W != 0.0f)
	{
		//Reverse the W in the case it is negative, this allow to manipulate a manipulator in the same direction when the camera is really close to the manipulator.
		float InvW = (ScreenPoint.W > 0.0f ? 1.0f : -1.0f) / ScreenPoint.W;
		float Y = (GProjectionSignY > 0.0f) ? ScreenPoint.Y : 1.0f - ScreenPoint.Y;
		OutPixelLocation = FVector2D(
			UnscaledViewRect.Min.X + (0.5f + ScreenPoint.X * 0.5f * InvW) * UnscaledViewRect.Width(),
			UnscaledViewRect.Min.Y + (0.5f - Y * 0.5f * InvW) * UnscaledViewRect.Height()
			);
		return true;
	}
	else
	{
		return false;
	}
}

FVector4 FSceneView::PixelToScreen(float InX,float InY,float Z) const
{
	if (GProjectionSignY > 0.0f)
	{
		return FVector4(
			-1.0f + InX / UnscaledViewRect.Width() * +2.0f,
			+1.0f + InY / UnscaledViewRect.Height() * -2.0f,
			Z,
			1
			);
	}
	else
	{
		return FVector4(
			-1.0f + InX / UnscaledViewRect.Width() * +2.0f,
			1.0f - (+1.0f + InY / UnscaledViewRect.Height() * -2.0f),
			Z,
			1
			);
	}
}

// Similar to PixelToScreen, but handles cases where the viewport isn't the whole render target, such as a mouse cursor location in
// render target space.  If desired and outside the bounds of the viewport, will clamp to the nearest edge, so a valid result is returned.
FVector4 FSceneView::CursorToScreen(float InX, float InY, float Z, bool bClamped /* = true */) const
{
	float X = InX - UnscaledViewRect.Min.X;
	float Y = InY - UnscaledViewRect.Min.Y; 

	if (bClamped)
	{
		X = FMath::Clamp(X, 0.0f, UnscaledViewRect.Width());
		Y = FMath::Clamp(Y, 0.0f, UnscaledViewRect.Height());
	}
	
	return PixelToScreen(X, Y, Z);
}

/** Transforms a point from the view's world-space into pixel coordinates relative to the view's X,Y. */
bool FSceneView::WorldToPixel(const FVector& WorldPoint,FVector2D& OutPixelLocation) const
{
	const FVector4 ScreenPoint = WorldToScreen(WorldPoint);
	return ScreenToPixel(ScreenPoint, OutPixelLocation);
}

/** Transforms a point from pixel coordinates relative to the view's X,Y (left, top) into the view's world-space. */
FVector4 FSceneView::PixelToWorld(float X,float Y,float Z) const
{
	const FVector4 ScreenPoint = PixelToScreen(X, Y, Z);
	return ScreenToWorld(ScreenPoint);
}

/**
 * Transforms a point from the view's world-space into the view's screen-space.
 * Divides the resulting X, Y, Z by W before returning.
 */
FPlane FSceneView::Project(const FVector& WorldPoint) const
{
	FPlane Result = WorldToScreen(WorldPoint);

	if (Result.W == 0)
	{
		Result.W = UE_KINDA_SMALL_NUMBER;
	}

	const float RHW = 1.0f / Result.W;

	return FPlane(Result.X * RHW,Result.Y * RHW,Result.Z * RHW,Result.W);
}

/**
 * Transforms a point from the view's screen-space into world coordinates
 * multiplies X, Y, Z by W before transforming.
 */
FVector FSceneView::Deproject(const FPlane& ScreenPoint) const
{
	return ViewMatrices.GetClipToWorld().TransformFVector4(FPlane(ScreenPoint.X * ScreenPoint.W,ScreenPoint.Y * ScreenPoint.W,ScreenPoint.Z * ScreenPoint.W,ScreenPoint.W));
}

void FSceneView::DeprojectFVector2D(const FVector2D& ScreenPos, FVector& out_WorldOrigin, FVector& out_WorldDirection) const
{
	const FMatrix InvViewProjectionMatrix = ViewMatrices.GetClipToWorld();
	DeprojectScreenToWorld(ScreenPos, UnscaledViewRect, InvViewProjectionMatrix, out_WorldOrigin, out_WorldDirection);
}

void FSceneView::DeprojectScreenToWorld(const FVector2D& ScreenPos, const FIntRect& ViewRect, const FMatrix& InvViewMatrix, const FMatrix& InvProjectionMatrix, FVector& out_WorldOrigin, FVector& out_WorldDirection)
{
	int32 PixelX = FMath::TruncToInt(ScreenPos.X);
	int32 PixelY = FMath::TruncToInt(ScreenPos.Y);

	// Get the eye position and direction of the mouse cursor in two stages (inverse transform projection, then inverse transform view).
	// This avoids the numerical instability that occurs when a view matrix with large translation is composed with a projection matrix

	// Get the pixel coordinates into 0..1 normalized coordinates within the constrained view rectangle
	const float NormalizedX = (PixelX - ViewRect.Min.X) / ((float)ViewRect.Width());
	const float NormalizedY = (PixelY - ViewRect.Min.Y) / ((float)ViewRect.Height());

	// Get the pixel coordinates into -1..1 projection space
	const float ScreenSpaceX = (NormalizedX - 0.5f) * 2.0f;
	const float ScreenSpaceY = ((1.0f - NormalizedY) - 0.5f) * 2.0f;

	// The start of the ray trace is defined to be at mousex,mousey,1 in projection space (z=1 is near, z=0 is far - this gives us better precision)
	// To get the direction of the ray trace we need to use any z between the near and the far plane, so let's use (mousex, mousey, 0.01)
	const FVector4 RayStartProjectionSpace = FVector4(ScreenSpaceX, ScreenSpaceY, 1.0f, 1.0f);
	const FVector4 RayEndProjectionSpace = FVector4(ScreenSpaceX, ScreenSpaceY, 0.01f, 1.0f);

	// Projection (changing the W coordinate) is not handled by the FMatrix transforms that work with vectors, so multiplications
	// by the projection matrix should use homogeneous coordinates (i.e. FPlane).
	const FVector4 HGRayStartViewSpace = InvProjectionMatrix.TransformFVector4(RayStartProjectionSpace);
	const FVector4 HGRayEndViewSpace = InvProjectionMatrix.TransformFVector4(RayEndProjectionSpace);
	FVector RayStartViewSpace(HGRayStartViewSpace.X, HGRayStartViewSpace.Y, HGRayStartViewSpace.Z);
	FVector RayEndViewSpace(HGRayEndViewSpace.X,   HGRayEndViewSpace.Y,   HGRayEndViewSpace.Z);
	// divide vectors by W to undo any projection and get the 3-space coordinate
	if (HGRayStartViewSpace.W != 0.0f)
	{
		RayStartViewSpace /= HGRayStartViewSpace.W;
	}
	if (HGRayEndViewSpace.W != 0.0f)
	{
		RayEndViewSpace /= HGRayEndViewSpace.W;
	}
	FVector RayDirViewSpace = RayEndViewSpace - RayStartViewSpace;
	RayDirViewSpace = RayDirViewSpace.GetSafeNormal();

	// The view transform does not have projection, so we can use the standard functions that deal with vectors and normals (normals
	// are vectors that do not use the translational part of a rotation/translation)
	const FVector RayStartWorldSpace = InvViewMatrix.TransformPosition(RayStartViewSpace);
	const FVector RayDirWorldSpace = InvViewMatrix.TransformVector(RayDirViewSpace);

	// Finally, store the results in the hitcheck inputs.  The start position is the eye, and the end position
	// is the eye plus a long distance in the direction the mouse is pointing.
	out_WorldOrigin = RayStartWorldSpace;
	out_WorldDirection = RayDirWorldSpace.GetSafeNormal();
}

void FSceneView::DeprojectScreenToWorld(const FVector2D& ScreenPos, const FIntRect& ViewRect, const FMatrix& InvViewProjMatrix, FVector& out_WorldOrigin, FVector& out_WorldDirection)
{
	float PixelX = FMath::TruncToFloat(ScreenPos.X);
	float PixelY = FMath::TruncToFloat(ScreenPos.Y);

	// Get the eye position and direction of the mouse cursor in two stages (inverse transform projection, then inverse transform view).
	// This avoids the numerical instability that occurs when a view matrix with large translation is composed with a projection matrix

	// Get the pixel coordinates into 0..1 normalized coordinates within the constrained view rectangle
	const float NormalizedX = (PixelX - ViewRect.Min.X) / ((float)ViewRect.Width());
	const float NormalizedY = (PixelY - ViewRect.Min.Y) / ((float)ViewRect.Height());

	// Get the pixel coordinates into -1..1 projection space
	const float ScreenSpaceX = (NormalizedX - 0.5f) * 2.0f;
	const float ScreenSpaceY = ((1.0f - NormalizedY) - 0.5f) * 2.0f;

	// The start of the ray trace is defined to be at mousex,mousey,1 in projection space (z=1 is near, z=0 is far - this gives us better precision)
	// To get the direction of the ray trace we need to use any z between the near and the far plane, so let's use (mousex, mousey, 0.01)
	const FVector4 RayStartProjectionSpace = FVector4(ScreenSpaceX, ScreenSpaceY, 1.0f, 1.0f);
	const FVector4 RayEndProjectionSpace = FVector4(ScreenSpaceX, ScreenSpaceY, 0.01f, 1.0f);

	// Projection (changing the W coordinate) is not handled by the FMatrix transforms that work with vectors, so multiplications
	// by the projection matrix should use homogeneous coordinates (i.e. FPlane).
	const FVector4 HGRayStartWorldSpace = InvViewProjMatrix.TransformFVector4(RayStartProjectionSpace);
	const FVector4 HGRayEndWorldSpace = InvViewProjMatrix.TransformFVector4(RayEndProjectionSpace);
	FVector RayStartWorldSpace(HGRayStartWorldSpace.X, HGRayStartWorldSpace.Y, HGRayStartWorldSpace.Z);
	FVector RayEndWorldSpace(HGRayEndWorldSpace.X, HGRayEndWorldSpace.Y, HGRayEndWorldSpace.Z);
	// divide vectors by W to undo any projection and get the 3-space coordinate
	if (HGRayStartWorldSpace.W != 0.0f)
	{
		RayStartWorldSpace /= HGRayStartWorldSpace.W;
	}
	if (HGRayEndWorldSpace.W != 0.0f)
	{
		RayEndWorldSpace /= HGRayEndWorldSpace.W;
	}
	const FVector RayDirWorldSpace = (RayEndWorldSpace - RayStartWorldSpace).GetSafeNormal();

	// Finally, store the results in the outputs
	out_WorldOrigin = RayStartWorldSpace;
	out_WorldDirection = RayDirWorldSpace;
}

bool FSceneView::ProjectWorldToScreen(const FVector& WorldPosition, const FIntRect& ViewRect, const FMatrix& ViewProjectionMatrix, FVector2D& out_ScreenPos, bool bShouldCalcOutsideViewPosition /*= false*/)
{
	FPlane Result = ViewProjectionMatrix.TransformFVector4(FVector4(WorldPosition, 1.f));
	bool bIsInsideView = Result.W > 0.0f;
	double W = Result.W;

	// If WorldPosition is outside the ViewProjectionMatrix and we don't force to calc the outside view position, stop the calcs.
	if (!bIsInsideView && !bShouldCalcOutsideViewPosition)
	{
		return false;
	}

	// Tweak our W value to allow the outside view position calcs if the variable is enabled.
	if (bShouldCalcOutsideViewPosition)
	{
		W = FMath::Abs(Result.W);
	}
	
	// the result of this will be x and y coords in -1..1 projection space
	const float RHW = 1.0f / W;
	FPlane PosInScreenSpace = FPlane(Result.X * RHW, Result.Y * RHW, Result.Z * RHW, W);

	// Move from projection space to normalized 0..1 UI space
	const float NormalizedX = ( PosInScreenSpace.X / 2.f ) + 0.5f;
	const float NormalizedY = 1.f - ( PosInScreenSpace.Y / 2.f ) - 0.5f;

	FVector2D RayStartViewRectSpace(
		( NormalizedX * (float)ViewRect.Width() ),
		( NormalizedY * (float)ViewRect.Height() )
		);

	out_ScreenPos = RayStartViewRectSpace + FVector2D(static_cast<float>(ViewRect.Min.X), static_cast<float>(ViewRect.Min.Y));

	return bIsInsideView;
}


#define LERP_PP(NAME) if(Src.bOverride_ ## NAME)	Dest . NAME = FMath::Lerp(Dest . NAME, Src . NAME, Weight);
#define SET_PP(NAME)  if(Src.bOverride_ ## NAME)    Dest . NAME = Src . NAME;
#define IF_PP(NAME)   if(Src.bOverride_ ## NAME && Src . NAME)

// @param Weight 0..1
void FSceneView::OverridePostProcessSettings(const FPostProcessSettings& Src, float Weight, bool bAllowBlendables)
{
	SCOPE_CYCLE_COUNTER(STAT_OverridePostProcessSettings);

	if(Weight <= 0.0f)
	{
		// no need to blend anything
		return;
	}

	if(Weight > 1.0f)
	{
		Weight = 1.0f;
	}

	{
		FFinalPostProcessSettings& Dest = FinalPostProcessSettings;

		// The following code needs to be adjusted when settings in FPostProcessSettings change.
		SET_PP(TemperatureType);
		LERP_PP(WhiteTemp);
		LERP_PP(WhiteTint);

		LERP_PP(ColorSaturation);
		LERP_PP(ColorContrast);
		LERP_PP(ColorGamma);
		LERP_PP(ColorGain);
		LERP_PP(ColorOffset);

		LERP_PP(ColorSaturationShadows);
		LERP_PP(ColorContrastShadows);
		LERP_PP(ColorGammaShadows);
		LERP_PP(ColorGainShadows);
		LERP_PP(ColorOffsetShadows);

		LERP_PP(ColorSaturationMidtones);
		LERP_PP(ColorContrastMidtones);
		LERP_PP(ColorGammaMidtones);
		LERP_PP(ColorGainMidtones);
		LERP_PP(ColorOffsetMidtones);

		LERP_PP(ColorSaturationHighlights);
		LERP_PP(ColorContrastHighlights);
		LERP_PP(ColorGammaHighlights);
		LERP_PP(ColorGainHighlights);
		LERP_PP(ColorOffsetHighlights);

		LERP_PP(ColorCorrectionShadowsMax);
		LERP_PP(ColorCorrectionHighlightsMin);
		LERP_PP(ColorCorrectionHighlightsMax);

		LERP_PP(BlueCorrection);
		LERP_PP(ExpandGamut);
		LERP_PP(ToneCurveAmount);

		SET_PP(TonemappingMethod);
		LERP_PP(FilmSlope);
		LERP_PP(FilmToe);
		LERP_PP(FilmShoulder);
		LERP_PP(FilmBlackClip);
		LERP_PP(FilmWhiteClip);

		LERP_PP(SceneColorTint);
		LERP_PP(SceneFringeIntensity);
		LERP_PP(ChromaticAberrationStartOffset);
		LERP_PP(BloomIntensity);
		LERP_PP(BloomGaussianIntensity);
		LERP_PP(BloomThreshold);
		LERP_PP(Bloom1Tint);
		LERP_PP(BloomSizeScale);
		LERP_PP(Bloom1Size);
		LERP_PP(Bloom2Tint);
		LERP_PP(Bloom2Size);
		LERP_PP(Bloom3Tint);
		LERP_PP(Bloom3Size);
		LERP_PP(Bloom4Tint);
		LERP_PP(Bloom4Size);
		LERP_PP(Bloom5Tint);
		LERP_PP(Bloom5Size);
		LERP_PP(Bloom6Tint);
		LERP_PP(Bloom6Size);
		LERP_PP(BloomDirtMaskIntensity);
		LERP_PP(BloomDirtMaskTint);
		LERP_PP(BloomConvolutionIntensity);
		LERP_PP(BloomConvolutionScatterDispersion);
		LERP_PP(BloomConvolutionSize);
		LERP_PP(BloomConvolutionCenterUV);
		LERP_PP(BloomConvolutionPreFilterMin);
		LERP_PP(BloomConvolutionPreFilterMax);
		LERP_PP(BloomConvolutionPreFilterMult);
		SET_PP(bMegaLights);
		SET_PP(MegaLightsFrontLayerTranslucency);
		LERP_PP(AmbientCubemapIntensity);
		LERP_PP(AmbientCubemapTint);
		LERP_PP(CameraShutterSpeed);
		LERP_PP(CameraISO);
		LERP_PP(AutoExposureLowPercent);
		LERP_PP(AutoExposureHighPercent);
		LERP_PP(AutoExposureMinBrightness);
		LERP_PP(AutoExposureMaxBrightness);
		LERP_PP(AutoExposureSpeedUp);
		LERP_PP(AutoExposureSpeedDown);
		LERP_PP(AutoExposureBias);
		LERP_PP(HistogramLogMin);
		LERP_PP(HistogramLogMax);
		SET_PP(LocalExposureMethod);
		LERP_PP(LocalExposureContrastScale_DEPRECATED);
		LERP_PP(LocalExposureHighlightContrastScale);
		LERP_PP(LocalExposureShadowContrastScale);
		LERP_PP(LocalExposureHighlightThreshold);
		LERP_PP(LocalExposureShadowThreshold);
		LERP_PP(LocalExposureDetailStrength);
		LERP_PP(LocalExposureBlurredLuminanceBlend);
		LERP_PP(LocalExposureBlurredLuminanceKernelSizePercent);
		LERP_PP(LocalExposureHighlightThresholdStrength);
		LERP_PP(LocalExposureShadowThresholdStrength);
		LERP_PP(LocalExposureMiddleGreyBias);
		LERP_PP(LensFlareIntensity);
		LERP_PP(LensFlareTint);
		LERP_PP(LensFlareBokehSize);
		LERP_PP(LensFlareThreshold);
		LERP_PP(VignetteIntensity);
		SET_PP(VignetteType);
		LERP_PP(VignetteCenter);
		LERP_PP(VignetteColor);
		LERP_PP(VignetteSize);
		LERP_PP(VignetteSoftness);
		SET_PP(VignetteTexture);
		LERP_PP(Sharpen);
		LERP_PP(FilmGrainIntensity);
		LERP_PP(FilmGrainIntensityShadows);
		LERP_PP(FilmGrainIntensityMidtones);
		LERP_PP(FilmGrainIntensityHighlights);
		LERP_PP(FilmGrainShadowsMax);
		LERP_PP(FilmGrainHighlightsMin);
		LERP_PP(FilmGrainHighlightsMax);
		LERP_PP(FilmGrainScale);
		LERP_PP(AmbientOcclusionIntensity);
		LERP_PP(AmbientOcclusionStaticFraction);
		LERP_PP(AmbientOcclusionRadius);
		LERP_PP(AmbientOcclusionFadeDistance);
		LERP_PP(AmbientOcclusionFadeRadius);
		LERP_PP(AmbientOcclusionDistance_DEPRECATED);
		LERP_PP(AmbientOcclusionPower);
		LERP_PP(AmbientOcclusionBias);
		LERP_PP(AmbientOcclusionQuality);
		LERP_PP(AmbientOcclusionMipBlend);
		LERP_PP(AmbientOcclusionMipScale);
		LERP_PP(AmbientOcclusionMipThreshold);
		LERP_PP(AmbientOcclusionTemporalBlendWeight);
		LERP_PP(IndirectLightingColor);
		LERP_PP(IndirectLightingIntensity);

		if (Src.bOverride_DepthOfFieldFocalDistance)
		{
			if (Dest.DepthOfFieldFocalDistance == 0.0f || Src.DepthOfFieldFocalDistance == 0.0f)
			{
				Dest.DepthOfFieldFocalDistance = Src.DepthOfFieldFocalDistance;
			}
			else
			{
				Dest.DepthOfFieldFocalDistance = FMath::Lerp(Dest.DepthOfFieldFocalDistance, Src.DepthOfFieldFocalDistance, Weight);
			}
		}
		LERP_PP(DepthOfFieldFstop);
		LERP_PP(DepthOfFieldMinFstop);
		SET_PP(DepthOfFieldEnabled)
		LERP_PP(DepthOfFieldSensorWidth);
		LERP_PP(DepthOfFieldSqueezeFactor);
		LERP_PP(DepthOfFieldDepthBlurRadius);
		SET_PP(DepthOfFieldUseHairDepth)
		LERP_PP(DepthOfFieldPetzvalBokeh);
		LERP_PP(DepthOfFieldPetzvalBokehFalloff);
		LERP_PP(DepthOfFieldPetzvalExclusionBoxExtents);
		LERP_PP(DepthOfFieldPetzvalExclusionBoxRadius);
		LERP_PP(DepthOfFieldBarrelRadius);
		LERP_PP(DepthOfFieldBarrelLength);
		if (Src.bOverride_DepthOfFieldMatteBoxFlags)
		{
			for (uint32 Index = 0; Index < UE_ARRAY_COUNT(Src.DepthOfFieldMatteBoxFlags); ++Index)
			{
				const FMatteBoxFlag& SrcFlag = Src.DepthOfFieldMatteBoxFlags[Index];
				FMatteBoxFlag& DestFlag = Dest.DepthOfFieldMatteBoxFlags[Index];
				DestFlag.Pitch = FMath::Lerp(DestFlag.Pitch, SrcFlag.Pitch, Weight);
				DestFlag.Roll = FMath::Lerp(DestFlag.Roll, SrcFlag.Roll, Weight);
				DestFlag.Length = FMath::Lerp(DestFlag.Length, SrcFlag.Length, Weight);
			}
		}
		LERP_PP(DepthOfFieldDepthBlurAmount);
		LERP_PP(DepthOfFieldFocalRegion);
		LERP_PP(DepthOfFieldNearTransitionRegion);
		LERP_PP(DepthOfFieldFarTransitionRegion);
		LERP_PP(DepthOfFieldScale);
		LERP_PP(DepthOfFieldNearBlurSize);
		LERP_PP(DepthOfFieldFarBlurSize);
		LERP_PP(DepthOfFieldOcclusion);
		LERP_PP(DepthOfFieldSkyFocusDistance);
		LERP_PP(DepthOfFieldVignetteSize);
		LERP_PP(DepthOfFieldAspectRatioScalar);
		LERP_PP(MotionBlurAmount);
		LERP_PP(MotionBlurMax);
		LERP_PP(ScreenSpaceReflectionQuality);
		LERP_PP(ScreenSpaceReflectionIntensity);
		LERP_PP(ScreenSpaceReflectionMaxRoughness);

		SET_PP(TranslucencyType);
		SET_PP(RayTracingTranslucencyMaxPrimaryHitEvents);
		SET_PP(RayTracingTranslucencyMaxSecondaryHitEvents);
		SET_PP(RayTracingTranslucencyUseRayTracedRefraction);

		SET_PP(DynamicGlobalIlluminationMethod);
		SET_PP(LumenSurfaceCacheResolution);
		SET_PP(LumenSceneLightingQuality);
		SET_PP(LumenSceneDetail);
		SET_PP(LumenSceneViewDistance);
		SET_PP(LumenSceneLightingUpdateSpeed);
		SET_PP(LumenFinalGatherQuality);
		SET_PP(LumenFinalGatherLightingUpdateSpeed);
		SET_PP(LumenFinalGatherScreenTraces);
		SET_PP(LumenMaxTraceDistance);

		LERP_PP(LumenDiffuseColorBoost);
		LERP_PP(LumenAmbientOcclusionIntensity);
		LERP_PP(LumenSkylightLeaking);
		LERP_PP(LumenSkylightLeakingTint);
		LERP_PP(LumenFullSkylightLeakingDistance);

		SET_PP(LumenRayLightingMode);
		SET_PP(LumenReflectionsScreenTraces);
		SET_PP(LumenFrontLayerTranslucencyReflections);
		SET_PP(LumenMaxRoughnessToTraceReflections);
		SET_PP(LumenMaxReflectionBounces);
		SET_PP(LumenMaxRefractionBounces);
		SET_PP(ReflectionMethod);
		SET_PP(LumenReflectionQuality);

		// Path Tracing related settings
		SET_PP(PathTracingMaxBounces);
		SET_PP(PathTracingSamplesPerPixel);
		LERP_PP(PathTracingMaxPathIntensity);
		SET_PP(PathTracingEnableEmissiveMaterials);
		SET_PP(PathTracingEnableReferenceDOF);
		SET_PP(PathTracingEnableReferenceAtmosphere);
		SET_PP(PathTracingEnableDenoiser);
		SET_PP(PathTracingIncludeEmissive);
		SET_PP(PathTracingIncludeDiffuse);
		SET_PP(PathTracingIncludeIndirectDiffuse);
		SET_PP(PathTracingIncludeSpecular);
		SET_PP(PathTracingIncludeIndirectSpecular);
		SET_PP(PathTracingIncludeVolume);
		SET_PP(PathTracingIncludeIndirectVolume);

		SET_PP(DepthOfFieldBladeCount);

		// cubemaps are getting blended additively - in contrast to other properties, maybe we should make that consistent
		if (Src.AmbientCubemap && Src.bOverride_AmbientCubemapIntensity)
		{
			FFinalPostProcessSettings::FCubemapEntry Entry;

			Entry.AmbientCubemapTintMulScaleValue = FLinearColor(1, 1, 1, 1) * Src.AmbientCubemapIntensity;

			if (Src.bOverride_AmbientCubemapTint)
			{
				Entry.AmbientCubemapTintMulScaleValue *= Src.AmbientCubemapTint;
			}

			Entry.AmbientCubemap = Src.AmbientCubemap;
			Dest.UpdateEntry(Entry, Weight);
		}

		// Blend the selected path toward the source LUT and the opposite path toward neutral.
		IF_PP(ColorGradingLUT)
		{
			const float ColorGradingIntensity = FMath::Clamp(Src.ColorGradingIntensity, 0.0f, 1.0f);
			if (UVolumeTexture* LookTransform = Cast<UVolumeTexture>(Src.ColorGradingLUT))
			{
				LerpToLookTransform(Dest, LookTransform, ColorGradingIntensity * Weight);
				Dest.LerpTo(nullptr, ColorGradingIntensity * Weight);
			}
			else
			{
				Dest.LerpTo(Src.ColorGradingLUT, ColorGradingIntensity * Weight);
				LerpToLookTransform(Dest, nullptr, ColorGradingIntensity * Weight);
			}
		}

		// actual texture cannot be blended but the intensity can be blended
		IF_PP(BloomDirtMask)
		{
			Dest.BloomDirtMask = Src.BloomDirtMask;
		}

		SET_PP(BloomMethod);

		// actual texture cannot be blended but the intensity can be blended
		IF_PP(BloomConvolutionTexture)
		{
			Dest.BloomConvolutionTexture = Src.BloomConvolutionTexture;
		}

		// actual texture cannot be blended but the film grain intensity can be blended
		IF_PP(FilmGrainTexture)
		{
			Dest.FilmGrainTexture = Src.FilmGrainTexture;
		}

		// A continuous blending of this value would result trashing the pre-convolved bloom kernel cache.
		IF_PP(BloomConvolutionBufferScale)
		{
			Dest.BloomConvolutionBufferScale = Src.BloomConvolutionBufferScale;
		}

		// Curve assets can not be blended.
		IF_PP(AutoExposureBiasCurve)
		{
			Dest.AutoExposureBiasCurve = Src.AutoExposureBiasCurve;
		}

		// Texture asset isn't blended
		IF_PP(AutoExposureMeterMask)
		{
			Dest.AutoExposureMeterMask = Src.AutoExposureMeterMask;
		}

		// Curve assets cannot be blended.
		IF_PP(LocalExposureHighlightContrastCurve)
		{
			Dest.LocalExposureHighlightContrastCurve = Src.LocalExposureHighlightContrastCurve;
		}

		// Curve assets cannot be blended.
		IF_PP(LocalExposureShadowContrastCurve)
		{
			Dest.LocalExposureShadowContrastCurve = Src.LocalExposureShadowContrastCurve;
		}

		// actual texture cannot be blended but the intensity can be blended
		IF_PP(LensFlareBokehShape)
		{
			Dest.LensFlareBokehShape = Src.LensFlareBokehShape;
		}

		if (Src.bOverride_LensFlareTints)
		{
			for (uint32 i = 0; i < 8; ++i)
			{
				Dest.LensFlareTints[i] = FMath::Lerp(Dest.LensFlareTints[i], Src.LensFlareTints[i], Weight);
			}
		}

		if (Src.bOverride_MobileHQGaussian)
		{
			Dest.bMobileHQGaussian = Src.bMobileHQGaussian;
		}

		SET_PP(AutoExposureMethod);

		SET_PP(AmbientOcclusionRadiusInWS);

		SET_PP(MotionBlurTargetFPS);

		SET_PP(AutoExposureApplyPhysicalCameraExposure);

		SET_PP(UserFlags);
	}

	// Blendable objects
	if (bAllowBlendables)
	{
		uint32 Count = Src.WeightedBlendables.Array.Num();

		for(uint32 i = 0; i < Count; ++i)
		{
			UObject* Object = Src.WeightedBlendables.Array[i].Object;

			if(!Object || !Object->IsValidLowLevel())
			{
				continue;
			}

			IBlendableInterface* BlendableInterface = Cast<IBlendableInterface>(Object);

			if(!BlendableInterface)
			{
				continue;
			}

			float LocalWeight = FMath::Min(1.0f, Src.WeightedBlendables.Array[i].Weight) * Weight;

			if(LocalWeight > 0.0f)
			{
				BlendableInterface->OverrideBlendableSettings(*this, LocalWeight);
			}
		}

#if WITH_EDITOR
		if (Src.PreviewBlendable)
		{
			FinalPostProcessSettings.PreviewBlendable = Src.PreviewBlendable;
		}
#endif
	}
}

void FSceneView::StartFinalPostprocessSettings(FVector InViewLocation, bool bApplyPostProcessVolumes)
{
	SCOPE_CYCLE_COUNTER(STAT_StartFinalPostprocessSettings);

	check(IsInGameThread());

	// The final settings for the current viewer position (blended together from many volumes).
	// Setup by the main thread, passed to the render thread and never touched again by the main thread.

	// Set values before any override happens.
	FinalPostProcessSettings.SetBaseValues();

	// project settings might want to have different defaults
	{
		if(!CVarDefaultBloom.GetValueOnGameThread())
		{
			FinalPostProcessSettings.BloomIntensity = 0;
		}
		if (!CVarDefaultAmbientOcclusion.GetValueOnGameThread())
		{
			FinalPostProcessSettings.AmbientOcclusionIntensity = 0;
		}
		if (!CVarDefaultAutoExposure.GetValueOnGameThread())
		{
			FinalPostProcessSettings.AutoExposureMinBrightness = 1;
			FinalPostProcessSettings.AutoExposureMaxBrightness = 1;
			if (CVarDefaultAutoExposureExtendDefaultLuminanceRange.GetValueOnGameThread())
			{
				const float MaxLuminance = 1.2f; // Should we use const LuminanceMaxFromLensAttenuation() instead?
				FinalPostProcessSettings.AutoExposureMinBrightness = LuminanceToEV100(MaxLuminance, FinalPostProcessSettings.AutoExposureMinBrightness);
				FinalPostProcessSettings.AutoExposureMaxBrightness = LuminanceToEV100(MaxLuminance, FinalPostProcessSettings.AutoExposureMaxBrightness);
			}
		}
		else
		{
			int32 Value = CVarDefaultAutoExposureMethod.GetValueOnGameThread();
			if (Value >= 0 && Value < AEM_MAX)
			{
				FinalPostProcessSettings.AutoExposureMethod = (EAutoExposureMethod)Value;
			}
		}

		{
			const float HighlightContrast = FMath::Clamp(CVarDefaultLocalExposureHighlightContrast.GetValueOnGameThread(), 0.0f, 1.0f);

			FinalPostProcessSettings.LocalExposureHighlightContrastScale = HighlightContrast;
		}

		{
			const float ShadowContrast = FMath::Clamp(CVarDefaultLocalExposureShadowContrast.GetValueOnGameThread(), 0.0f, 1.0f);

			FinalPostProcessSettings.LocalExposureShadowContrastScale = ShadowContrast;
		}

		if (!CVarDefaultMotionBlur.GetValueOnGameThread())
		{
			FinalPostProcessSettings.MotionBlurAmount = 0;
		}
		if (!CVarDefaultLensFlare.GetValueOnGameThread())
		{
			FinalPostProcessSettings.LensFlareIntensity = 0;
		}

		{
			int32 Value = CVarDefaultAmbientOcclusionStaticFraction.GetValueOnGameThread();

			if(!Value)
			{
				FinalPostProcessSettings.AmbientOcclusionStaticFraction = 0.0f;
			}
		}

		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.MegaLights.EnableForProject"));
			FinalPostProcessSettings.bMegaLights = CVar->GetValueOnGameThread() != 0;
		}

		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataBool(TEXT("r.MegaLights.FrontLayerTranslucency.EnableForProject"));
			FinalPostProcessSettings.MegaLightsFrontLayerTranslucency = CVar->GetValueOnGameThread();
		}

		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.DynamicGlobalIlluminationMethod"));
			FinalPostProcessSettings.DynamicGlobalIlluminationMethod = (EDynamicGlobalIlluminationMethod::Type)CVar->GetValueOnGameThread();
		}

		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.ReflectionMethod"));
			FinalPostProcessSettings.ReflectionMethod = (EReflectionMethod::Type)CVar->GetValueOnGameThread();
		}

		{
			static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.Lumen.TranslucencyReflections.FrontLayer.EnableForProject"));
			FinalPostProcessSettings.LumenFrontLayerTranslucencyReflections = CVar->GetValueOnGameThread() != 0;
		}

		FinalPostProcessSettings.DepthOfFieldUseHairDepth = GetHairStrandsDepthOfFieldUseHairDepth();
	}

	ISceneViewHost& Host = ISceneViewHost::Get();
	if (IStereoRendering* StereoRenderingDevice = Host.GetStereoRenderingDevice())
	{
		StereoRenderingDevice->StartFinalPostprocessSettings(&FinalPostProcessSettings, StereoPass, StereoViewIndex);
	}

	if (State != nullptr)
	{
		State->OnStartPostProcessing(*this);
	}

	// Apply post-process settings if desired.
	if (bApplyPostProcessVolumes)
	{
		Host.AddPostProcessVolumeSettings(*this, InViewLocation);
	}
}

void FSceneView::EndFinalPostprocessSettings(const FSceneViewInitOptions& ViewInitOptions)
{
	const auto SceneViewFeatureLevel = GetFeatureLevel();

	{
		static const auto SceneColorFringeQualityCVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.SceneColorFringeQuality"));

		int32 FringeQuality = SceneColorFringeQualityCVar->GetValueOnGameThread();
		if (FringeQuality <= 0)
		{
			FinalPostProcessSettings.SceneFringeIntensity = 0;
		}
	}

	{
		static const auto LocalExposureCVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.LocalExposure"));

		const int LocalExposureCVarValue = LocalExposureCVar->GetValueOnGameThread();

		if (LocalExposureCVarValue <= 0 || !Family->EngineShowFlags.As<FPostProcessShowFlags>().LocalExposure)
		{
			FinalPostProcessSettings.LocalExposureHighlightContrastScale = 1.0f;
			FinalPostProcessSettings.LocalExposureShadowContrastScale = 1.0f;
			FinalPostProcessSettings.LocalExposureHighlightContrastCurve = nullptr;
			FinalPostProcessSettings.LocalExposureShadowContrastCurve = nullptr;
			FinalPostProcessSettings.LocalExposureDetailStrength = 1.0f;
		}
	}

	{
		static const auto BloomQualityCVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.BloomQuality"));

		int Value = BloomQualityCVar->GetValueOnGameThread();

		if(Value <= 0)
		{
			FinalPostProcessSettings.BloomIntensity = 0.0f;
		}
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().Bloom)
	{
		FinalPostProcessSettings.BloomIntensity = 0.0f;
	}

	// scale down tone mapper shader permutation
	{
		int32 Quality = CVarTonemapperQuality.GetValueOnGameThread();

		if(Quality < 2)
		{
			FinalPostProcessSettings.VignetteIntensity = 0;
		}

		if(Quality < 4)
		{
			FinalPostProcessSettings.FilmGrainIntensity = 0;
		}
	}

	{
		static const auto DepthOfFieldQualityCVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.DepthOfFieldQuality"));

		int Value = DepthOfFieldQualityCVar->GetValueOnGameThread();

		if(Value <= 0)
		{
			FinalPostProcessSettings.DepthOfFieldScale = 0.0f;
		}
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().DepthOfField)
	{
		FinalPostProcessSettings.DepthOfFieldScale = 0;
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().Vignette)
	{
		FinalPostProcessSettings.VignetteIntensity = 0;
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().Grain)
	{
		FinalPostProcessSettings.FilmGrainIntensity = 0.0f;
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().CameraImperfections)
	{
		FinalPostProcessSettings.BloomDirtMaskIntensity = 0;
	}

	if(!Family->EngineShowFlags.As<FLightingShowFlags>().AmbientCubemap)
	{
		FinalPostProcessSettings.ContributingCubemaps.Reset();
	}

	if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().LensFlares)
	{
		FinalPostProcessSettings.LensFlareIntensity = 0;
	}

	if (!Family->EngineShowFlags.As<FPostProcessShowFlags>().ToneCurve)
	{
		FinalPostProcessSettings.ToneCurveAmount = 0;
	}

	{
		float Value = CVarExposureOffset.GetValueOnGameThread();
		FinalPostProcessSettings.AutoExposureBias += Value;
	}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	{
		float& DepthBlurAmount = FinalPostProcessSettings.DepthOfFieldDepthBlurAmount;

		float CVarAmount = CVarDepthOfFieldDepthBlurAmount.GetValueOnGameThread();

		DepthBlurAmount = (CVarAmount > 0.0f) ? (DepthBlurAmount * CVarAmount) : -CVarAmount;
	}

	{
		float& DepthBlurRadius = FinalPostProcessSettings.DepthOfFieldDepthBlurRadius;
		{
			float CVarResScale = FMath::Max(1.0f, CVarDepthOfFieldDepthBlurResolutionScale.GetValueOnGameThread());

			float Factor = FMath::Max(UnscaledViewRect.Width() / 1920.0f - 1.0f, 0.0f);

			DepthBlurRadius *= 1.0f + Factor * (CVarResScale - 1.0f);
		}
		{
			float CVarScale = CVarDepthOfFieldDepthBlurScale.GetValueOnGameThread();

			DepthBlurRadius = (CVarScale > 0.0f) ? (DepthBlurRadius * CVarScale) : -CVarScale;
		}
	}
#endif

	ISceneViewHost& Host = ISceneViewHost::Get();
	if (IStereoRendering* StereoRenderingDevice = Host.GetStereoRenderingDevice())
	{
		StereoRenderingDevice->EndFinalPostprocessSettings(&FinalPostProcessSettings, StereoPass, StereoViewIndex);
	}

	{
		float Value = CVarSSRMaxRoughness.GetValueOnGameThread();

		if(Value >= 0.0f)
		{
			FinalPostProcessSettings.ScreenSpaceReflectionMaxRoughness = Value;
		}
	}

	{
		static const auto AmbientOcclusionStaticFractionCVar = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.AmbientOcclusionStaticFraction"));

		float Value = AmbientOcclusionStaticFractionCVar->GetValueOnGameThread();

		if(Value >= 0.0)
		{
			FinalPostProcessSettings.AmbientOcclusionStaticFraction = Value;
		}
	}

	if(!Family->EngineShowFlags.As<FLightingShowFlags>().AmbientOcclusion || !Family->EngineShowFlags.As<FLightingShowFlags>().ScreenSpaceAO)
	{
		FinalPostProcessSettings.AmbientOcclusionIntensity = 0;
	}

	{
		static const auto AmbientOcclusionRadiusScaleCVar = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.AmbientOcclusionRadiusScale"));

		float Scale = FMath::Clamp(AmbientOcclusionRadiusScaleCVar->GetValueOnGameThread(), 0.1f, 15.0f);

		FinalPostProcessSettings.AmbientOcclusionRadius *= Scale;
	}

	{
		float Scale = FMath::Clamp(CVarSSAOFadeRadiusScale.GetValueOnGameThread(), 0.01f, 50.0f);

		FinalPostProcessSettings.AmbientOcclusionDistance_DEPRECATED *= Scale;
	}

	{
		float Value = FMath::Clamp(CVarMotionBlurScale.GetValueOnGameThread(), 0.0f, 50.0f);

		FinalPostProcessSettings.MotionBlurAmount *= Value;
	}

	{
		float Value = CVarMotionBlurAmount.GetValueOnGameThread();

		if(Value >= 0.0f)
		{
			FinalPostProcessSettings.MotionBlurAmount = Value;
		}
	}

	{
		float Value = CVarMotionBlurMax.GetValueOnGameThread();

		if(Value >= 0.0f)
		{
			FinalPostProcessSettings.MotionBlurMax = Value;
		}
	}

	{
		int32 TargetFPS = CVarMotionBlurTargetFPS.GetValueOnGameThread();

		if (TargetFPS >= 0)
		{
			FinalPostProcessSettings.MotionBlurTargetFPS = TargetFPS;
		}
	}

	{
		float Value = CVarSceneColorFringeMax.GetValueOnGameThread();

		if (Value >= 0.0f)
		{
			FinalPostProcessSettings.SceneFringeIntensity = FMath::Min(FinalPostProcessSettings.SceneFringeIntensity, Value);
		}
		else if (Value == -2.0f)
		{
			FinalPostProcessSettings.SceneFringeIntensity = 5.0f;
		}

		if(!Family->EngineShowFlags.As<FPostProcessShowFlags>().SceneColorFringe || !Family->EngineShowFlags.As<FPostProcessShowFlags>().CameraImperfections)
		{
			FinalPostProcessSettings.SceneFringeIntensity = 0;
		}
	}

	if (!Family->EngineShowFlags.As<FLightingShowFlags>().Lighting || !Family->EngineShowFlags.As<FLightingShowFlags>().GlobalIllumination)
	{
		FinalPostProcessSettings.IndirectLightingColor = FLinearColor(0,0,0,0);
		FinalPostProcessSettings.IndirectLightingIntensity = 0.0f;
	}

	if (AllowDebugViewmodes())
	{
		ConfigureBufferVisualizationSettings();
	}

#if !(UE_BUILD_SHIPPING)
	const FVisualizeShowFlags& VisualizeShowFlags = Family->EngineShowFlags.As<FVisualizeShowFlags>();

	if (VisualizeShowFlags.VisualizeCalibrationColor || VisualizeShowFlags.VisualizeCalibrationGrayscale || VisualizeShowFlags.VisualizeCalibrationCustom)
	{
		ConfigureVisualizeCalibrationSettings();
	}
#endif

#if WITH_EDITOR
	Host.SetupHighResScreenshotMaterials(*this);
#endif // WITH_EDITOR

	if (State != nullptr)
	{
		State->SetExposureCompensationCurve(FinalPostProcessSettings.AutoExposureBiasCurve);
	}

#if DO_CHECK || USING_CODE_ANALYSIS
	check(VerifyMembersChecks());
#endif
}

void FSceneView::ConfigureBufferVisualizationSettings()
{
	bool bBufferDumpingRequired = (FScreenshotRequest::IsScreenshotRequested() || GIsHighResScreenshot || GIsDumpingMovie);
	bool bVisualizationRequired = Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeBuffer;

	if (bVisualizationRequired || bBufferDumpingRequired)
	{
		FinalPostProcessSettings.bBufferVisualizationDumpRequired = bBufferDumpingRequired;
		FinalPostProcessSettings.BufferVisualizationOverviewMaterials.Empty();

		if (bBufferDumpingRequired)
		{
			FinalPostProcessSettings.BufferVisualizationDumpBaseFilename = FPaths::GetBaseFilename(FScreenshotRequest::GetFilename(), false);
		}

		// Get the list of requested buffers from the console
		static IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.BufferVisualizationOverviewTargets"));
		FString SelectedMaterialNames = CVar->GetString();

		FBufferVisualizationData& BufferVisualizationData = GetBufferVisualizationData();

		if (BufferVisualizationData.IsDifferentToCurrentOverviewMaterialNames(SelectedMaterialNames))
		{
			FString Left, Right;

			// Update our record of the list of materials we've been asked to display
			BufferVisualizationData.SetCurrentOverviewMaterialNames(SelectedMaterialNames);
			BufferVisualizationData.GetOverviewMaterials().Empty();

			// Extract each material name from the comma separated string
			while (SelectedMaterialNames.Len())
			{
				// Detect last entry in the list
				if (!SelectedMaterialNames.Split(TEXT(","), &Left, &Right))
				{
					Left = SelectedMaterialNames;
					Right = FString();
				}

				// Lookup this material from the list that was parsed out of the global ini file
				Left.TrimStartInline();
				UMaterialInterface* Material = BufferVisualizationData.GetMaterial(*Left);

				if (Material == NULL && Left.Len() > 0)
				{
					UE_LOGF(LogBufferVisualization, Warning, "Unknown material '%ls'", *Left);
				}

				// Add this material into the material list in the post processing settings so that the render thread
				// can pick them up and draw them into the on-screen tiles
				BufferVisualizationData.GetOverviewMaterials().Add(Material);

				SelectedMaterialNames = Right;
			}
		}

		// Copy current material list into settings material list
		for (TArray<UMaterialInterface*>::TConstIterator It = BufferVisualizationData.GetOverviewMaterials().CreateConstIterator(); It; ++It)
		{
			UMaterialInterface* VisMat = *It;
			if(VisMat && bBufferDumpingRequired)
			{
				VisMat->EnsureIsComplete();
			}
			FinalPostProcessSettings.BufferVisualizationOverviewMaterials.Add(VisMat);
		}
	}
}

#if !(UE_BUILD_SHIPPING)

void FSceneView::ConfigureVisualizeCalibrationSettings()
{
	const URendererSettings* Settings = GetDefault<URendererSettings>();
	check(Settings);
	
	auto ConfigureCalibrationSettings = [](const FSoftObjectPath& InPath, UMaterialInterface*& OutMaterialInterface, FName& OutMaterialName)
	{
		if (InPath.IsValid())
		{
			if (UMaterial* Material = Cast<UMaterial>(InPath.TryLoad()))
			{
				OutMaterialInterface = Material;
				OutMaterialName = *Material->GetPathName();
			}
			else
			{
				UE_LOGF(LogBufferVisualization, Warning, "Error loading material '%ls'", *InPath.ToString());
				OutMaterialInterface = nullptr;
				OutMaterialName = NAME_None;
			}
		}
	};

	if (Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeCalibrationColor)
	{
		ConfigureCalibrationSettings(Settings->VisualizeCalibrationColorMaterialPath, FinalPostProcessSettings.VisualizeCalibrationColorMaterial, CurrentVisualizeCalibrationColorMaterialName);
	}
	else if (Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeCalibrationGrayscale)
	{
		ConfigureCalibrationSettings(Settings->VisualizeCalibrationGrayscaleMaterialPath, FinalPostProcessSettings.VisualizeCalibrationGrayscaleMaterial, CurrentVisualizeCalibrationGrayscaleMaterialName);
	}
	else if (Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeCalibrationCustom)
	{
		ConfigureCalibrationSettings(Settings->VisualizeCalibrationCustomMaterialPath, FinalPostProcessSettings.VisualizeCalibrationCustomMaterial, CurrentVisualizeCalibrationCustomMaterialName);
	}
}

#endif // #if !(UE_BUILD_SHIPPING)

EShaderPlatform FSceneView::GetShaderPlatform() const
{
	return ShaderPlatform;
}

bool FSceneView::IsInstancedStereoPass() const
{
	return IsInstancedStereo() && IStereoRendering::IsAPrimaryView(*this);
}

FVector4f FSceneView::GetScreenPositionScaleBias(const FIntPoint& BufferSize, const FIntRect& ViewRect)
{
	return ::GetScreenPositionScaleBias(BufferSize, ViewRect);
}

static FSetupViewUniformParametersInputs GetSetupViewUniformParametersInputs(const FSceneView& View)
{
	const FEngineShowFlags& ShowFlags = View.Family->EngineShowFlags;
	const FLightingShowFlags& LightingShowFlags = ShowFlags.As<FLightingShowFlags>();
	const FVector PreViewTranslation = View.ViewMatrices.GetPreViewTranslation();

	return FSetupViewUniformParametersInputs
	{
		  .UnscaledViewRect = View.UnscaledViewRect
		, .WorldTimeSeconds = View.Family->Time.GetWorldTimeSeconds()
		, .RealTimeSeconds = View.Family->Time.GetRealTimeSeconds()
		, .DeltaWorldTimeSeconds = View.Family->Time.GetDeltaWorldTimeSeconds()
		, .DeltaRealTimeSeconds = View.Family->Time.GetDeltaRealTimeSeconds()
		, .CursorPosition = View.CursorPos
		, .GlobalClippingPlane = View.GlobalClippingPlane
		, .InvDeviceZToWorldZTransform = View.InvDeviceZToWorldZTransform
		, .DiffuseOverrideParameter = View.DiffuseOverrideParameter
		, .NormalOverrideParameter = View.NormalOverrideParameter
		, .SpecularOverrideParameter = View.SpecularOverrideParameter
		, .RoughnessOverrideParameter = View.RoughnessOverrideParameter
		, .AmbientOcclusionOverrideParameter = View.AmbientOcclusionOverrideParameter
		, .TemporalLODTranslatedWorldViewOriginZero = (FVector3f)(View.GetTemporalLODOrigin(0) + PreViewTranslation)
		, .TemporalLODTranslatedWorldViewOriginOne  = (FVector3f)(View.GetTemporalLODOrigin(1) + PreViewTranslation)
		, .TemporalLODTransitionAlpha = View.GetTemporalLODTransition()
		, .DebugViewShaderMode = View.Family->GetDebugViewShaderMode()
		, .FrameCounter = View.Family->FrameCounter
		, .FrameNumber = View.Family->FrameNumber
		, .FOV = View.FOV
		, .MotionBlurMax = View.FinalPostProcessSettings.MotionBlurMax
		, .bUnlitViewmode = (!LightingShowFlags.Lighting && ShowFlags.As<FViewModeShowFlags>().UnlitViewmode) || LightingShowFlags.PathTracing
		, .bShowOutOfBoundsPixels = ShowFlags.As<FVisualizeOutOfBoundsPixelsShowFlags>().Enabled != 0
#if WITH_EDITOR
		, .bNullifyWorldSpacePosition = View.Family->bNullifyWorldSpacePosition
#endif // WITH_EDITOR
		, .bReverseCulling = View.bReverseCulling
		, .bCameraCut = View.bCameraCut
		, .bWorldIsPaused = View.Family->bWorldIsPaused
	};
}

void FSceneView::SetupViewRectUniformBufferParameters(
	FViewUniformShaderParameters& ViewUniformShaderParameters,
	const FIntPoint& InBufferSize,
	const FIntRect& InEffectiveViewRect,
	const FViewMatrices& InViewMatrices,
	const FViewMatrices& InPrevViewMatrices) const
{
	::SetupViewRectUniformBufferParameters(ViewUniformShaderParameters, InBufferSize, InEffectiveViewRect, InViewMatrices, InPrevViewMatrices, GetSetupViewUniformParametersInputs(*this));
}

void FSceneView::SetupCommonViewUniformBufferParameters(
	FViewUniformShaderParameters& ViewUniformShaderParameters,
	const FIntPoint& BufferSize,
	int32 NumMSAASamples,
	const FIntRect& EffectiveViewRect,
	const FViewMatrices& InViewMatrices,
	const FViewMatrices& InPrevViewMatrices) const
{
	::SetupCommonViewUniformBufferParameters(ViewUniformShaderParameters, BufferSize, NumMSAASamples, EffectiveViewRect, InViewMatrices, InPrevViewMatrices, GetSetupViewUniformParametersInputs(*this));
}

const FSceneView* FSceneView::GetPrimarySceneView() const
{
	// It is valid for this function to return itself if it's already the primary view.
	if (Family && Family->Views.IsValidIndex(PrimaryViewIndex))
	{
		return Family->Views[PrimaryViewIndex];
	}
	return this;
}

const FSceneView* FSceneView::GetInstancedSceneView() const
{
	// if we don't have ISR or MMV enabled, or we're rendering a full pass, we don't have instanced views
	if (bIsSinglePassStereo && StereoPass != EStereoscopicPass::eSSP_FULL)
	{
		// If called on the first secondary view it'll return itself.
		if (Family && Family->Views.IsValidIndex(PrimaryViewIndex + 1))
		{
			const FSceneView* SecondaryView = Family->Views[PrimaryViewIndex + 1];
			return IStereoRendering::IsASecondaryView(*SecondaryView) ? SecondaryView : nullptr;
		}
	}
	return nullptr;
}

TArray<const FSceneView*> FSceneView::GetSecondaryViews() const
{
	// If called on a secondary view we'll return all other secondary views, including this view.
	TArray<const FSceneView*> Views;
	Views.Reserve(Family->Views.Num());
	for (int32 ViewIndex = PrimaryViewIndex + 1; ViewIndex < Family->Views.Num() &&
		IStereoRendering::IsASecondaryView(*Family->Views[ViewIndex]); ViewIndex++)
	{
		Views.Add(Family->Views[ViewIndex]);
	}
	return Views;
}

void FSceneView::SetOverrideParameters(const FEngineShowFlags& EngineShowFlags)
{
    if (EngineShowFlags.As<FPrimitiveShowFlags>().Wireframe)
    {
        // Wireframe color is emissive-only, and mesh-modifying materials do not use material substitution, hence...
        DiffuseOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
        SpecularOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
    }
    else if (EngineShowFlags.As<FViewModeShowFlags>().OverrideDiffuseAndSpecular)
    {
        const FLinearColor LightingOnlyBrightness = ISceneViewHost::Get().GetLightingOnlyBrightness();
        DiffuseOverrideParameter = FVector4f(LightingOnlyBrightness.R, LightingOnlyBrightness.G, LightingOnlyBrightness.B, 0.0f);
        SpecularOverrideParameter = FVector4f(.1f, .1f, .1f, 0.0f);
    }
    else if (EngineShowFlags.As<FViewModeShowFlags>().LightingOnlyOverride)
    {
        const FLinearColor LightingOnlyBrightness = ISceneViewHost::Get().GetLightingOnlyBrightness();
        DiffuseOverrideParameter = FVector4f(LightingOnlyBrightness.R, LightingOnlyBrightness.G, LightingOnlyBrightness.B, 0.0f);
        SpecularOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
    }
    else if (EngineShowFlags.As<FViewModeShowFlags>().ReflectionOverride && !EngineShowFlags.As<FLightingShowFlags>().PathTracing)
    {
        // NOTE: This mode is not useful for path tracing since it applies to all bounces and makes the entire scene reflective
        DiffuseOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
        SpecularOverrideParameter = FVector4f(1, 1, 1, 0.0f);
        NormalOverrideParameter = FVector4f(0, 0, 1, 0.0f);
        RoughnessOverrideParameter = FVector2f(0.0f, 0.0f);
    }
	
    // NOTE: Path Tracing does not want to use override parameters for diffuse/specular overrides as they are handled at the path level instead
    if (!EngineShowFlags.As<FLightingShowFlags>().Diffuse && !EngineShowFlags.As<FLightingShowFlags>().PathTracing)
    {
        DiffuseOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
    }
	
    if (!EngineShowFlags.As<FLightingShowFlags>().Specular && !EngineShowFlags.As<FLightingShowFlags>().PathTracing)
    {
        SpecularOverrideParameter = FVector4f(0.f, 0.f, 0.f, 0.f);
    }

    const FMaterialAttributeShowFlags& MaterialAttributeShowFlags = EngineShowFlags.As<FMaterialAttributeShowFlags>();

    if (!MaterialAttributeShowFlags.Normal)
    {
        NormalOverrideParameter = FVector4f(0.0f, 0.0f, 1.0f, 0.0f);
    }

    if (!MaterialAttributeShowFlags.AmbientOcclusion)
    {
        AmbientOcclusionOverrideParameter = FVector2f(1.0f, 0.0f);
    }
}

FSceneViewFamily::ConstructionValues::ConstructionValues(
	const FRenderTarget* InRenderTarget,
	FSceneInterface* InScene,
	const FEngineShowFlags& InEngineShowFlags
	)
:	RenderTarget(InRenderTarget)
,	RenderTargetDepth(nullptr)
,	Scene(InScene)
,	EngineShowFlags(InEngineShowFlags)
,	bAdditionalViewFamily(false)
,	bRealtimeUpdate(false)
,	bDeferClear(false)
,	bResolveScene(true)			
,	bTimesSet(false)
,	bRequireMultiView(false)
{
	// The world's time can only be read from the game thread
	if (IsInGameThread())
	{
		FGameTime WorldTime;
		if (ISceneViewHost::Get().GetWorldTime(InScene, WorldTime))
		{
			SetTime(WorldTime);
		}
	}
}

FSceneViewFamily::FSceneViewFamily(const ConstructionValues& CVS)
	:
	ViewMode(VMI_Lit),
	RenderTarget(CVS.RenderTarget),
	RenderTargetDepth(CVS.RenderTargetDepth),
	RenderTargetMaximumLuminanceInNits(CVS.RenderTarget ? CVS.RenderTarget->GetMaximumLuminanceInNits() : UE_BT1886_WHITE_NITS),
	RenderTargetHDRPaperWhiteInNits(CVS.RenderTarget ? CVS.RenderTarget->GetHDRPaperWhiteInNits() : UE_HDR_REFERENCE_WHITE_NITS),
	Scene(CVS.Scene),
	EngineShowFlags(CVS.EngineShowFlags),
	Time(CVS.Time),
	FrameNumber(UINT_MAX),
	bAdditionalViewFamily(CVS.bAdditionalViewFamily),
	bRealtimeUpdate(CVS.bRealtimeUpdate),
	bDeferClear(CVS.bDeferClear),
	bResolveScene(CVS.bResolveScene),
	bMultiGPUForkAndJoin(false),
	SceneCaptureSource(SCS_FinalColorLDR),
	SceneCaptureCompositeMode(SCCM_Overwrite),
	bWorldIsPaused(false),
	bIsHDR(false),
	bRequireMultiView(CVS.bRequireMultiView),
	SecondaryViewFraction(1.0f),
	SecondaryScreenPercentageMethod(ESecondaryScreenPercentageMethod::LowerPixelDensitySimulation),
#if WITH_DEBUG_VIEW_MODES
	ViewModeParameters(CVS.ViewModeParameters),
#endif
	SceneRenderer(nullptr),
	ScreenPercentageInterface(nullptr),
	TemporalUpscalerInterface(nullptr),
	MegaFiltersInterface(nullptr),
	PrimarySpatialUpscalerInterface(nullptr),
	SecondarySpatialUpscalerInterface(nullptr)
{
	// If we do not pass a valid scene pointer then SetTime() must be called to initialized with valid times.
	ensure(CVS.bTimesSet);

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	int32 Value = CVarRenderTimeFrozen.GetValueOnAnyThread();
	if(Value)
	{
		Time = FGameTime::CreateDilated(0.0, Time.GetDeltaRealTimeSeconds(), 0.0, Time.GetDeltaWorldTimeSeconds());
	}
#endif

	bCurrentlyBeingEdited = false;

	bOverrideVirtualTextureThrottle = false;
	VirtualTextureFeedbackFactor = VirtualTextureScalability::GetVirtualTextureFeedbackFactor();

	if (IsDefaultBackBufferLinearSDR())
	{
		// We preserve linear color values when users select the Float RGBA frame buffer pixel format.
		// Note: This could be removed if our tonemap pass correctly handled DisplayGamma 1.0 (instead of asymmetrically inverting gamma 2.2 before applying sRGB).
		SceneCaptureSource = SCS_FinalToneCurveHDR;
	}

#if !WITH_EDITOR
	check(!EngineShowFlags.As<FViewModeShowFlags>().StationaryLightOverlap);
#else

	// instead of checking IsGameWorld on rendering thread to see if we allow this flag to be disabled
	// we force it on in the game thread.
	if (IsInGameThread())
	{
		ISceneViewHost& Host = ISceneViewHost::Get();
		if (Host.IsGameWorld(Scene))
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().LOD = 1;
		}

		bWorldIsPaused = Host.IsWorldPaused(Scene);
	}

	bDrawBaseInfo = true;
	bNullifyWorldSpacePosition = false;
#endif
	LandscapeLODOverride = -1;

	EngineShowFlags.AsMutable<FPostProcessShowFlags>().ScreenPercentage = SupportsScreenPercentage();
}

FSceneViewFamily::~FSceneViewFamily()
{
	// If a screen percentage was given for the view family, delete it since any new copy of a view family will Fork it.
	if (ScreenPercentageInterface)
	{
		delete ScreenPercentageInterface;
	}

	if (TemporalUpscalerInterface)
	{
		// ITemporalUpscaler* is only defined in renderer's private header because no backward compatibility is provided between major version.
		delete reinterpret_cast<ISceneViewFamilyExtention*>(TemporalUpscalerInterface);
	}

	if (MegaFiltersInterface)
	{
		// IMegaFilters* is only defined in renderer's private header because no backward compatibility is provided between major version.
		delete reinterpret_cast<ISceneViewFamilyExtention*>(MegaFiltersInterface);
	}

	if (PrimarySpatialUpscalerInterface)
	{
		// ISpatialUpscaler* is only defined in renderer's private header because no backward compatibility is provided between major version.
		delete reinterpret_cast<ISceneViewFamilyExtention*>(PrimarySpatialUpscalerInterface);
	}

	if (SecondarySpatialUpscalerInterface)
	{
		// ISpatialUpscaler* is only defined in renderer's private header because no backward compatibility is provided between major version.
		delete reinterpret_cast<ISceneViewFamilyExtention*>(SecondarySpatialUpscalerInterface);
	}
}

FSceneViewFamily::FSceneViewFamily(FSceneViewFamily&& InViewFamily)
	: FSceneViewFamily(static_cast<const FSceneViewFamily&>(InViewFamily))
{
	check(ScreenPercentageInterface == nullptr);
	check(TemporalUpscalerInterface == nullptr);
	check(MegaFiltersInterface == nullptr);
	check(PrimarySpatialUpscalerInterface == nullptr);
	check(SecondarySpatialUpscalerInterface == nullptr);
}

FSceneViewFamily::FSceneViewFamily(const FSceneViewFamily&) = default;

ERHIFeatureLevel::Type FSceneViewFamily::GetFeatureLevel() const
{
	if (Scene)
	{
		return Scene->GetFeatureLevel();
	}
	else
	{
		return GMaxRHIFeatureLevel;
	}
}

EShaderPlatform FSceneViewFamily::GetShaderPlatform() const
{
	if (Scene)
	{
		return Scene->GetShaderPlatform();
	}
	else
	{
		return GMaxRHIShaderPlatform;
	}
}

bool FSceneViewFamily::SupportsScreenPercentage() const
{
	if (Views.Num() && Views[0]->PrimaryScreenPercentageMethod == EPrimaryScreenPercentageMethod::RawOutput)
	{
		return true;
	}

	if (Scene != nullptr)
	{
		if (GetFeatureLevelShadingPath(Scene->GetFeatureLevel()) == EShadingPath::Mobile)
		{
			const EShaderPlatform ShaderPlatform = Scene->GetShaderPlatform();
			const UE::StereoRenderUtils::FStereoShaderAspects Aspects(ShaderPlatform);

			// Normal post-processing is disabled when using Mobile LDR or the mobile tonemap subpass
			return IsMobileHDR() && !IsMobileTonemapSubpassEnabled(ShaderPlatform, Aspects.IsMobileMultiViewEnabled());
		}

		return true;
	}

	return false;
}

FSceneViewFamilyContext::FSceneViewFamilyContext(const ConstructionValues& CVS)
	: FSceneViewFamily(CVS)
{
}

FSceneViewFamilyContext::~FSceneViewFamilyContext()
{
	// Cleanup the views allocated for this view family.
	for(int32 ViewIndex = 0;ViewIndex < Views.Num();ViewIndex++)
	{
		delete Views[ViewIndex];
	}
}

#if WITH_DEBUG_VIEW_MODES

EDebugViewShaderMode FSceneViewFamily::ChooseDebugViewShaderMode() const
{
	if (EngineShowFlags.As<FViewModeShowFlags>().ShaderComplexity)
	{
		if (EngineShowFlags.As<FViewModeShowFlags>().QuadOverdraw)
		{
			return DVSM_QuadComplexity;
		}
		else if (EngineShowFlags.As<FViewModeShowFlags>().ShaderComplexityWithQuadOverdraw)
		{
			return DVSM_ShaderComplexityContainedQuadOverhead;
		}
		else
		{
			return DVSM_ShaderComplexity;
		}
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().PrimitiveDistanceAccuracy)
	{
		return DVSM_PrimitiveDistanceAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().MeshUVDensityAccuracy)
	{
		return DVSM_MeshUVDensityAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().MaterialTextureScaleAccuracy)
	{
		return DVSM_MaterialTextureScaleAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().RequiredTextureResolution)
	{
		return DVSM_RequiredTextureResolution;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().LODColoration || EngineShowFlags.As<FViewModeShowFlags>().HLODColoration)
	{
		return DVSM_LODColoration;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeGPUSkinCache)
	{
		return DVSM_VisualizeGPUSkinCache;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLWCComplexity)
	{
		return DVSM_LWCComplexity;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeShadowCasters)
	{
		return DVSM_ShadowCasters;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeFarShadowCasters)
	{
		return DVSM_FarShadowCasters;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureDeficit
	      || EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureResidency
	      || EngineShowFlags.As<FViewModeShowFlags>().StreamingMeshLODDeficit
	      || EngineShowFlags.As<FViewModeShowFlags>().StreamingMeshLODResidency)
	{
		return DVSM_StreamingDeficit;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().SampledTextures)
	{
		return DVSM_SampledTextures;
	}
	return DVSM_None;
}

EDebugViewShaderMode FSceneViewFamily::GetDebugViewShaderMode() const
{
	if (DebugViewShaderMode == DVSM_MAX)
	{
		DebugViewShaderMode = ChooseDebugViewShaderMode();
		
		if (!AllowDebugViewShaderMode(DebugViewShaderMode, GetShaderPlatform(), GetFeatureLevel()))
		{
			DebugViewShaderMode = DVSM_None;
		}
	}

	return DebugViewShaderMode;
}

#endif // WITH_DEBUG_VIEW_MODES

TPimplPtr<FSceneViewStateSystemMemoryMirror> FSceneViewStateInterface::SystemMemoryMirrorAllocate()
{
	return MakePimpl<FSceneViewStateSystemMemoryMirror>();
}

// deprecated
FTemporalLODState& FSceneViewStateInterface::GetTemporalLODState()
{
	// Deprecated and we don't want to allow outsiders to modify the state, so use a local object
	static FTemporalLODState DeprecatedWritableState;
	return DeprecatedWritableState;
}
