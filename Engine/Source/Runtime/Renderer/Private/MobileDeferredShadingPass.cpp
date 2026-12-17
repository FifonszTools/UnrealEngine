// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MobileDeferredShadingPass.h"
#include "ShowFlags/LightingShowFlags.h"
#include "BasePassRendering.h"
#include "PSOPrecacheValidation.h"
#include "SceneView.h"
#include "ScenePrivate.h"
#include "DirectionalLightSceneExtension.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "SkyLightSceneProxy.h"
#include "PostProcess/PostProcessing.h"
#include "PostProcess/SceneFilterRendering.h"
#include "PipelineStateCache.h"
#include "RHIResourceUtils.h"
#include "PlanarReflectionRendering.h"
#include "LightFunctionRendering.h"
#include "LightFunctionAtlas.h"
#include "LightRendering.h"
#include "MobileLightRendering.h"
#include "Lights/LocalLightSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "MobileSSR.h"
#include "DistanceFieldLightingShared.h"
#include "DistanceFieldAmbientOcclusion.h"
#include "ClearQuad.h"
#include "AmbientLightingVolumeRendering.h"
#include "StereoRenderUtils.h"
#include "Lumen/LumenReflections.h"
#include "ShadowRendering.h"

static TAutoConsoleVariable<bool> CVarReflectionCaptureRuntimeSkyLightPixels(
	TEXT("r.ReflectionCapture.Runtime.SkyLightPixels"),
	true,
	TEXT("Whether the sky light cube map should be rendered to sky pixels (mobile only). Produces lighting similar to the existing sky\n")
	TEXT("light implementation, in areas where sky is visible. Translucent sky may overwrite these sky light pixels\n")
	TEXT("if r.ReflectionCapture.Runtime.Translucency is enabled, which can be counteracted by setting a far clip plane\n")
	TEXT("that excludes translucent sky via Max View Distance and Finite Far Plane properties on the reflection capture.\n")
);

DECLARE_GPU_STAT(DeferredShading);

static const TCHAR* DeferredMobileLightMaterialPSOCollectorName = TEXT("DeferredMobileLightMaterialPSOCollector");

static FAutoConsoleVariableDeprecated CVarMobileUseClusteredDeferredShadingDep(TEXT("r.Mobile.UseClusteredDeferredShading"), TEXT("r.Mobile.UseClusteredDeferredShading_ToBeRemoved"), TEXT("5.7"));

int32 GMobileUseClusteredDeferredShading = 0;
static FAutoConsoleVariableRef CVarMobileUseClusteredDeferredShading(
	TEXT("r.Mobile.UseClusteredDeferredShading_ToBeRemoved"),
	GMobileUseClusteredDeferredShading,
	TEXT("NOTE: The mobile clustered deferred shading implementation will be removed in a future release due to low utility and use.\n")
	TEXT("Toggle use of clustered deferred shading for lights that support it. 0 is off (default), 1 is on. (requires LightGrid: r.Mobile.Forward.EnableLocalLights=1)"),
	ECVF_RenderThreadSafe
);

int32 GMobileEnableClusteredDeferredShadingPermutations = 0;
static FAutoConsoleVariableRef CVarMobileEnableClusteredDeferredShadingPermutations(
	TEXT("r.Mobile.EnableClusteredDeferredShadingPermutations"),
	GMobileEnableClusteredDeferredShadingPermutations,
	TEXT("Enable permutations for clustered shading and compile and cook them."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

static bool UseClusteredDeferredShading(const FStaticShaderPlatform Platform)
{
	// Needs LightGrid to function
	return GMobileUseClusteredDeferredShading != 0 && GMobileEnableClusteredDeferredShadingPermutations != 0 && MobileForwardEnableLocalLights(Platform);
}

static bool MobileDeferredEnableAmbientOcclusion(const FStaticShaderPlatform Platform)
{
	// AO requires a full depth before shading
	return MobileUsesFullDepthPrepass(Platform) || !MobileAllowFramebufferFetch(Platform);
}

int32 GMobileIgnoreDeferredShadingSkyLightChannels = 0;
static FAutoConsoleVariableRef CVarMobileIgnoreDeferredShadingSkyLightChannels(
	TEXT("r.Mobile.IgnoreDeferredShadingSkyLightChannels"),
	GMobileIgnoreDeferredShadingSkyLightChannels,
	TEXT("Whether to ignore primitive lighting channels when applying SkyLighting in a mobile deferred shading.\n" 
		 "This may improve GPU performance at the cost of incorrect lighting for a primitves with non-default lighting channels"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarMobileAllowCapsuleLights(
	TEXT("r.Mobile.AllowCapsuleLights"),
	1,
	TEXT("Allow capsule lights in a mobile deferred shading (default)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

int32 GMobileEnableContactShadowOnHairForUnshadowedLights = 0;
static FAutoConsoleVariableRef CVarMobileEnableContactShadowOnHairForUnshadowedLights(
	TEXT("r.Mobile.EnableContactShadowOnHairForUnshadowedLights"),
	GMobileEnableContactShadowOnHairForUnshadowedLights,
	TEXT("Enable contact shadow on hair pixel for unshadowed lights."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

static bool IsMobileContactShadowOnHairForUnshadowedLightsEnabled(const FStaticShaderPlatform Platform)
{
	// Contact shadow are only used on hair shading model for non-shadow casting lights (or when the shadow quality prevents shadow casting)
	const uint32 HairShadingModelMask = 1u << uint32(MSM_Hair);
	return GMobileEnableContactShadowOnHairForUnshadowedLights > 0 && (GetPlatformShadingModelsMask(Platform) & HairShadingModelMask) != 0;
}

BEGIN_SHADER_PARAMETER_STRUCT(FMobileDeferredPassParameters, )
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FMobileDeferredCommonParameters, )
	SHADER_PARAMETER(FMatrix44f, TranslatedWorldToLight)
	SHADER_PARAMETER(FVector4f, LightFunctionParameters)
	SHADER_PARAMETER(FVector2f, LightFunctionParameters2)
	SHADER_PARAMETER(FVector3f, CameraRelativeLightPosition)
	SHADER_PARAMETER(float, LightFeatureFade)
	SHADER_PARAMETER(FVector4f, LightFunctionAtlasSlotParameters) // (MinU, MinV, TanOuterAngle, unused), see FLightFunctionAtlas::GetLightSlotParameters
	SHADER_PARAMETER_STRUCT_INCLUDE(FContactShadowParameters, ContactShadow)
END_SHADER_PARAMETER_STRUCT()

class FMobileDirectionalLightFunctionPS : public FMaterialShader
{
	DECLARE_SHADER_TYPE(FMobileDirectionalLightFunctionPS, Material);
	SHADER_USE_PARAMETER_STRUCT_WITH_LEGACY_BASE(FMobileDirectionalLightFunctionPS, FMaterialShader)

	class FEnableShadingModelSupport	: SHADER_PERMUTATION_BOOL("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED");
	class FEnableClustredLights			: SHADER_PERMUTATION_BOOL("ENABLE_CLUSTERED_LIGHTS");
	class FEnableSkyLight				: SHADER_PERMUTATION_BOOL("ENABLE_SKY_LIGHT");
	class FEnableScreenSpaceShadowMask  : SHADER_PERMUTATION_BOOL("ENABLE_SHADOWMASKTEXTURE");
	class FEnableCSM					: SHADER_PERMUTATION_BOOL("ENABLE_MOBILE_CSM");
	class FShadowQuality				: SHADER_PERMUTATION_RANGE_INT("SHADOW_QUALITY", 2, 3); // 1x1, 3x3 and 5x5 PCF, see ManualPCF. Not using Quality=1, no filtering
	class FEnableAmbientLightingVolume : SHADER_PERMUTATION_BOOL("ENABLE_AMBIENT_LIGHTING_VOLUME");   // Needed to fully remove the extra cost of ALV when non are present in the scene. This adds a few permutation for every light function materials.
	class FLightFunctionAtlasDim		: SHADER_PERMUTATION_BOOL("MOBILE_USE_LIGHT_FUNCTION_ATLAS"); // Samples the light function atlas, only compiled for the default light function material.

	using FPermutationDomain = TShaderPermutationDomain<
		FEnableShadingModelSupport,
		FEnableClustredLights, 
		FEnableSkyLight,
		FEnableScreenSpaceShadowMask,
		FEnableCSM, 
		FShadowQuality,
		FEnableAmbientLightingVolume,
		FLightFunctionAtlasDim>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FMobileDirectionalLightShaderParameters, MobileDirectionalLight)
		SHADER_PARAMETER_STRUCT_INCLUDE(FMobileDeferredCommonParameters, MobileDeferredCommonParameters)
		SHADER_PARAMETER_STRUCT_INCLUDE(FMobileAmbientLightingVolumeBakedTintsParameters, AmbientLightingVolumeBakedTints)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(LightFunctionAtlas::FLightFunctionAtlasGlobalParameters, LightFunctionAtlas)
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FPermutationDomain PermutationVector(Parameters.PermutationId);
		FMaterialShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		FForwardLightingParameters::ModifyCompilationEnvironment(Parameters.Platform, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("USE_LIGHT_FUNCTION"), Parameters.MaterialParameters.bIsDefaultMaterial ? 0 : 1);
		OutEnvironment.SetDefine(TEXT("MATERIAL_SHADER"), 1);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);
		OutEnvironment.SetDefine(TEXT("ENABLE_AMBIENT_OCCLUSION"), MobileDeferredEnableAmbientOcclusion(Parameters.Platform) ? 1u : 0u);
		OutEnvironment.SetDefine(TEXT("SUPPORT_CONTACT_SHADOWS"), IsMobileContactShadowOnHairForUnshadowedLightsEnabled(Parameters.Platform) && PermutationVector.Get<FEnableShadingModelSupport>() ? 1u : 0u);
	}

	static FPermutationDomain RemapPermutationVector(FPermutationDomain PermutationVector, EShaderPlatform Platform)
	{
		if (MobileUsesShadowMaskTexture(Platform) || PermutationVector.Get<FEnableScreenSpaceShadowMask>() == true)
		{
			PermutationVector.Set<FEnableCSM>(false);
		}

		if (PermutationVector.Get<FEnableCSM>() == false)
		{
			PermutationVector.Set<FShadowQuality>(2);
		}

		if (!MobileUsesGBufferCustomData(Platform))
		{
			PermutationVector.Set<FEnableShadingModelSupport>(false);
		}

		if (GMobileEnableClusteredDeferredShadingPermutations == 0)
		{
			PermutationVector.Set<FEnableClustredLights>(false);
		}

		// If Skylight is disabled, then Ambient Lighting Volume is disabled as well, since it is only used for Skylight.
		if(!PermutationVector.Get<FEnableSkyLight>() || !ProjectSupportsAmbientLightingVolumes(Platform))
		{
			PermutationVector.Set<FEnableAmbientLightingVolume>(false);
		}

		return PermutationVector;
	}

	static bool ShouldCompilePermutation(const FMaterialShaderPermutationParameters& Parameters)
	{
		if (Parameters.MaterialParameters.MaterialDomain != MD_LightFunction || 
			!IsMobilePlatform(Parameters.Platform) || 
			!IsMobileDeferredShadingEnabled(Parameters.Platform))
		{
			return false;
		}
		
		FPermutationDomain PermutationVector(Parameters.PermutationId);

		// The atlas variant does not evaluate the light function material, so only the default material variant is ever bound.
		if (PermutationVector.Get<FLightFunctionAtlasDim>() && !Parameters.MaterialParameters.bIsDefaultMaterial)
		{
			return false;
		}

		// Compile out the shader if this permutation gets remapped.
		if (RemapPermutationVector(PermutationVector, Parameters.Platform) != PermutationVector)
		{
			return false;
		}
		
		return true;
	}

	static FPermutationDomain BuildPermutationVector(
		const FViewInfo& View, 
		bool bInlineReflectionAndSky, 
		bool bShadingModelSupport, 
		bool bDynamicShadows, 
		bool bSkyLight, 
		bool bScreenSpaceShadowMask,
		bool bEnableALVs,
		bool bUseLightFunctionAtlas)
	{
		EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
		bool bUseClusteredLights = UseClusteredDeferredShading(ShaderPlatform);
		bool bEnableSkyLight = bInlineReflectionAndSky && bSkyLight;
		int32 ShadowQuality = bDynamicShadows && !bScreenSpaceShadowMask ? (int32)GetShadowQuality() : 0;

		FPermutationDomain PermutationVector;
		PermutationVector.Set<FEnableShadingModelSupport>(bShadingModelSupport);
		PermutationVector.Set<FEnableClustredLights>(bUseClusteredLights);
		PermutationVector.Set<FEnableSkyLight>(bEnableSkyLight);
		PermutationVector.Set<FEnableScreenSpaceShadowMask>(bScreenSpaceShadowMask);
		PermutationVector.Set<FEnableCSM>(ShadowQuality > 0);
		PermutationVector.Set<FShadowQuality>(FMath::Clamp(ShadowQuality, 2, 4));
		PermutationVector.Set<FEnableAmbientLightingVolume>(bEnableALVs && ProjectSupportsAmbientLightingVolumes(ShaderPlatform));

		// If Skylight is disabled, then Ambient Lighting Volume is disabled as well, since it is only used for Skylight.
		if (!PermutationVector.Get<FEnableSkyLight>())
		{
			PermutationVector.Set<FEnableAmbientLightingVolume>(false);
		}

		PermutationVector.Set<FLightFunctionAtlasDim>(bUseLightFunctionAtlas);

		return PermutationVector;
	}

	void SetParameters(FRHIBatchedShaderParameters& BatchedParameters, const FViewInfo& View, const FMaterialRenderProxy* Proxy, const FMaterial& Material)
	{
		FMaterialShader::SetParameters(BatchedParameters, Proxy, Material, View.Family->Scene);

		// LightFunctions can use primitive data, set identity so we do not crash on a missing binding
		auto& PrimitivePS = GetUniformBufferParameter<FPrimitiveUniformShaderParameters>();
		SetUniformBufferParameter(BatchedParameters, PrimitivePS, GIdentityPrimitiveUniformBuffer);
	}
};

IMPLEMENT_MATERIAL_SHADER_TYPE(, FMobileDirectionalLightFunctionPS, TEXT("/Engine/Private/MobileDeferredShading.usf"), TEXT("MobileDirectionalLightPS"), SF_Pixel);

static bool UseMobileDirectionalLightVS(EShaderPlatform Platform)
{
	// With mobile multi-view the pixel shader reconstructs the position itself, see MobileDirectionalLightPS.
	return !UE::StereoRenderUtils::FStereoShaderAspects(Platform).IsMobileMultiViewEnabled();
}

/** Full screen vertex shader of the directional light pass, outputs the view ray of each pixel. */
class FMobileDirectionalLightVS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileDirectionalLightVS);
	SHADER_USE_PARAMETER_STRUCT(FMobileDirectionalLightVS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT_INCLUDE(FDrawFullScreenRectangleParameters, FullScreenRect)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform) && IsMobileDeferredShadingEnabled(Parameters.Platform) && UseMobileDirectionalLightVS(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileDirectionalLightVS, "/Engine/Private/MobileDeferredShading.usf", "MobileDirectionalLightVS", SF_Vertex);

/**
 * A pixel shader for projecting a light function onto the scene.
 */
class FMobileRadialLightFunctionPS : public FMaterialShader
{
public:
	DECLARE_SHADER_TYPE(FMobileRadialLightFunctionPS,Material);
	SHADER_USE_PARAMETER_STRUCT_WITH_LEGACY_BASE(FMobileRadialLightFunctionPS, FMaterialShader)

	class FEnableShadingModelSupport		: SHADER_PERMUTATION_BOOL("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED");
	class FRadialLightTypeDim				: SHADER_PERMUTATION_RANGE_INT("RADIAL_LIGHT_TYPE", LIGHT_TYPE_POINT, LIGHT_TYPE_RECT);
	class FIESProfileDim					: SHADER_PERMUTATION_BOOL("USE_IES_PROFILE");
	class FSupportRadialLightShadowDim		: SHADER_PERMUTATION_BOOL("SUPPORT_RADIAL_LIGHT_SHADOW");
	class FCapsuleLightDim					: SHADER_PERMUTATION_BOOL("MOBILE_SHADING_PATH_SUPPORT_CAPSULE_LIGHT");
	class FLightClipPlanesDim				: SHADER_PERMUTATION_BOOL("USE_LIGHT_CLIP_PLANES");
	class FSimpleShadingDim					: SHADER_PERMUTATION_BOOL("MOBILE_LOCAL_LIGHT_SIMPLE_SHADING");
	class FLightFunctionAtlasDim			: SHADER_PERMUTATION_BOOL("MOBILE_USE_LIGHT_FUNCTION_ATLAS"); // Samples the light function atlas, only compiled for the default light function material.
	class FShadowQualityDim					: SHADER_PERMUTATION_RANGE_INT("SHADOW_QUALITY", 2, 2); // Filter of shadows filtered in this shader, 3 at r.ShadowQuality 3 and above
	class FPointLightShadowAtlasDim : SHADER_PERMUTATION_BOOL("POINT_LIGHT_SHADOW_ATLAS"); // Point light shadow is a 2D atlas of cube faces
	using FPermutationDomain = TShaderPermutationDomain<FEnableShadingModelSupport, FRadialLightTypeDim, FIESProfileDim, FSupportRadialLightShadowDim, FCapsuleLightDim, FLightClipPlanesDim, FSimpleShadingDim, FLightFunctionAtlasDim, FShadowQualityDim, FPointLightShadowAtlasDim>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT(FLightShaderParameters, Light)
		SHADER_PARAMETER_STRUCT_INCLUDE(FLightClipBoxParameters, ClipBox)
		SHADER_PARAMETER_STRUCT_INCLUDE(FMobileMovableLocalLightShadowParameters, MobileMovableLocalLightShadow)
		SHADER_PARAMETER_STRUCT_INCLUDE(FMobileDeferredCommonParameters, MobileDeferredCommonParameters)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(LightFunctionAtlas::FLightFunctionAtlasGlobalParameters, LightFunctionAtlas)
		SHADER_PARAMETER_TEXTURE(TextureCube, ShadowDepthCubeTexture)
		SHADER_PARAMETER_TEXTURE(Texture2D, ShadowDepthAtlasTexture)
		SHADER_PARAMETER_SAMPLER(SamplerComparisonState, ShadowDepthCubeTextureSampler)
		SHADER_PARAMETER_ARRAY(FMatrix44f, ShadowViewProjectionMatrices, [6])
		SHADER_PARAMETER(float, InvShadowmapResolution)
		SHADER_PARAMETER(FVector3f, PointLightDepthBias)
		SHADER_PARAMETER(FVector2f, PointLightShadowSharpenAndFadeFraction)
		SHADER_PARAMETER(FVector4f, LocalLightShadowMapChannelMask)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FMaterialShaderPermutationParameters& Parameters)
	{
		if (Parameters.MaterialParameters.MaterialDomain != MD_LightFunction || 
			!IsMobilePlatform(Parameters.Platform) || 
			!IsMobileDeferredShadingEnabled(Parameters.Platform))
		{
			return false;
		}

		FPermutationDomain PermutationVector(Parameters.PermutationId);

		// Simplified shading drops the light function, so only the default material variant is ever bound.
		if (PermutationVector.Get<FSimpleShadingDim>() && !Parameters.MaterialParameters.bIsDefaultMaterial)
		{
			return false;
		}

		// The atlas variant does not evaluate the light function material, so only the default material variant is ever bound.
		if (PermutationVector.Get<FLightFunctionAtlasDim>() && !Parameters.MaterialParameters.bIsDefaultMaterial)
		{
			return false;
		}

		// Compile out the shader if this permutation gets remapped.
		if (RemapPermutationVector(PermutationVector, Parameters.Platform) != PermutationVector)
		{
			return false;
		}

		return true;
	}

	static FPermutationDomain RemapPermutationVector(FPermutationDomain PermutationVector, EShaderPlatform Platform)
	{
		if (PermutationVector.Get<FSupportRadialLightShadowDim>() &&
			((IsMobileMovableSpotlightShadowsEnabled(Platform) && PermutationVector.Get<FRadialLightTypeDim>() == LIGHT_TYPE_SPOT) ||
			(FReadOnlyCVARCache::EnablePointLightShadows(Platform) && PermutationVector.Get<FRadialLightTypeDim>() == LIGHT_TYPE_POINT))
			)
		{
			PermutationVector.Set<FSupportRadialLightShadowDim>(true);
		}
		else
		{
			PermutationVector.Set<FSupportRadialLightShadowDim>(false);
		}

		// The filter only exists for shadows filtered in this shader
		if (!PermutationVector.Get<FSupportRadialLightShadowDim>() || GetMobileLocalLightShadowMethod(Platform) != EMobileLocalLightShadowMethod::Inline)
		{
			PermutationVector.Set<FShadowQualityDim>(2);
		}

		// The atlas only exists for point light shadows filtered in this shader. It is the only variant on platforms that can't render cube shadow maps
		const bool bFilteredPointLightShadow = PermutationVector.Get<FSupportRadialLightShadowDim>()
			&& PermutationVector.Get<FRadialLightTypeDim>() == LIGHT_TYPE_POINT
			&& GetMobileLocalLightShadowMethod(Platform) == EMobileLocalLightShadowMethod::Inline;
		if (!bFilteredPointLightShadow || !DoesPlatformSupportPointLightShadowAtlas(Platform))
		{
			PermutationVector.Set<FPointLightShadowAtlasDim>(false);
		}
		else if (!RHISupportsVertexShaderLayer(Platform))
		{
			PermutationVector.Set<FPointLightShadowAtlasDim>(true);
		}

		if (!MobileUsesGBufferCustomData(Platform))
		{
			PermutationVector.Set<FEnableShadingModelSupport>(false);
		}

		if (PermutationVector.Get<FRadialLightTypeDim>() == LIGHT_TYPE_RECT)
		{
			PermutationVector.Set<FCapsuleLightDim>(false);
		}

		if (PermutationVector.Get<FSimpleShadingDim>())
		{
			// Simplified shading only exists for shadowed point/spot lights. Unshadowed simplified lights use the instanced path.
			if (!PermutationVector.Get<FSupportRadialLightShadowDim>() || PermutationVector.Get<FRadialLightTypeDim>() == LIGHT_TYPE_RECT)
			{
				PermutationVector.Set<FSimpleShadingDim>(false);
			}
			else
			{
				PermutationVector.Set<FIESProfileDim>(false);
				PermutationVector.Set<FCapsuleLightDim>(false);
				PermutationVector.Set<FEnableShadingModelSupport>(false);
				// Simplified shading drops the light function
				PermutationVector.Set<FLightFunctionAtlasDim>(false);
			}
		}

		return PermutationVector;
	}

	static void ModifyCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FMaterialShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("USE_LIGHT_FUNCTION"), Parameters.MaterialParameters.bIsDefaultMaterial ? 0 : 1);
		OutEnvironment.SetDefine(TEXT("MATERIAL_SHADER"), 1);
		OutEnvironment.SetDefine(TEXT("ENABLE_CLUSTERED_LIGHTS"), 0);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);

		FPermutationDomain PermutationVector(Parameters.PermutationId);
		const bool bShadowMask = GetMobileLocalLightShadowMethod(Parameters.Platform) == EMobileLocalLightShadowMethod::ShadowMask;
		OutEnvironment.SetDefine(TEXT("MOBILE_LOCAL_LIGHT_SHADOW_MASK"), bShadowMask ? 1 : 0);
		OutEnvironment.SetDefine(TEXT("ENABLE_SHADOWMASKTEXTURE"), bShadowMask && PermutationVector.Get<FSupportRadialLightShadowDim>() ? 1 : 0);
		OutEnvironment.SetDefine(TEXT("SUPPORT_CONTACT_SHADOWS"), IsMobileContactShadowOnHairForUnshadowedLightsEnabled(Parameters.Platform) && PermutationVector.Get<FEnableShadingModelSupport>() ? 1 : 0);
	}

	void SetParameters(FRHIBatchedShaderParameters& BatchedParameters, const FViewInfo& View, const FMaterialRenderProxy* Proxy, const FMaterial& Material)
	{
		FMaterialShader::SetParameters(BatchedParameters, Proxy, Material, View.Family->Scene);
		
		// LightFunctions can use primitive data, set identity so we do not crash on a missing binding
		auto& PrimitivePS = GetUniformBufferParameter<FPrimitiveUniformShaderParameters>();
		SetUniformBufferParameter(BatchedParameters, PrimitivePS, GIdentityPrimitiveUniformBuffer);
	}
};

IMPLEMENT_MATERIAL_SHADER_TYPE(,FMobileRadialLightFunctionPS, TEXT("/Engine/Private/MobileDeferredShading.usf"), TEXT("MobileRadialLightPS"), SF_Pixel);


/**
 * A pixel shader for reflection env and sky lighting. 
 */
class FMobileReflectionEnvironmentSkyLightingPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileReflectionEnvironmentSkyLightingPS);
	SHADER_USE_PARAMETER_STRUCT(FMobileReflectionEnvironmentSkyLightingPS, FGlobalShader);
	
	class FEnableShadingModelSupport	: SHADER_PERMUTATION_BOOL("ENABLE_SHADINGMODEL_SUPPORT_MOBILE_DEFERRED");
	class FEnableClustredReflection		: SHADER_PERMUTATION_BOOL("ENABLE_CLUSTERED_REFLECTION");
	class FEnablePlanarReflection		: SHADER_PERMUTATION_BOOL("ENABLE_PLANAR_REFLECTION");
	class FEnableSkyLight				: SHADER_PERMUTATION_BOOL("ENABLE_SKY_LIGHT");
	class FEnableDynamicSkyLight		: SHADER_PERMUTATION_BOOL("ENABLE_DYNAMIC_SKY_LIGHT");
	class FMobileSSRQuality				: SHADER_PERMUTATION_ENUM_CLASS("MOBILE_SSR_QUALITY", EMobileSSRQuality);
	class FSkyShadowing					: SHADER_PERMUTATION_BOOL("APPLY_SKY_SHADOWING");
	class FDiffuseFromCapture			: SHADER_PERMUTATION_BOOL("DIFFUSE_FROM_CAPTURE");
	class FApplyLumenGI					: SHADER_PERMUTATION_BOOL("APPLY_LUMEN_DIFFUSE_INDIRECT");

	using FPermutationDomain = TShaderPermutationDomain<
		FEnableShadingModelSupport,
		FEnableClustredReflection,
		FEnablePlanarReflection,
		FEnableSkyLight,
		FEnableDynamicSkyLight,
		FMobileSSRQuality,
		FSkyShadowing,
		FDiffuseFromCapture,
		FApplyLumenGI
	>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_INCLUDE(FViewShaderParameters, View)
		SHADER_PARAMETER_STRUCT_INCLUDE(FDFAOUpsampleParameters, DFAOUpsampleParameters)
		SHADER_PARAMETER_STRUCT_INCLUDE(FSkyDiffuseLightingParameters, SkyDiffuseLighting)
		SHADER_PARAMETER_STRUCT_INCLUDE(FMobileAmbientLightingVolumeBakedTintsParameters, AmbientLightingVolumeBakedTints)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray<float3>, LumenDiffuseIndirectTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2DArray<float3>, LumenRoughSpecularIndirectTexture)
		SHADER_PARAMETER(float, LumenAmbientOcclusionIntensity)
		SHADER_PARAMETER_STRUCT_INCLUDE(LumenReflections::FCompositeParameters, ReflectionsCompositeParameters)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		if (!IsMobilePlatform(Parameters.Platform) ||
			!IsMobileDeferredShadingEnabled(Parameters.Platform))
		{
			return false;
		}

		FPermutationDomain PermutationVector(Parameters.PermutationId);
		if (!MobileUsesGBufferCustomData(Parameters.Platform) && PermutationVector.Get<FEnableShadingModelSupport>())
		{
			return false;
		}

		if (PermutationVector.Get<FEnableDynamicSkyLight>() && !PermutationVector.Get<FEnableSkyLight>())
		{
			return false;
		}

		if (PermutationVector.Get<FSkyShadowing>() && !IsMobileDistanceFieldAOEnabled(Parameters.Platform))
		{
			return false;
		}

		if (PermutationVector.Get<FDiffuseFromCapture>() != PlatformSupportsDiffuseFromCapture(Parameters.Platform))
		{
			return false;
		}

		// Lumen GI replaces the sky light diffuse, so it isn't combined with the DFAO sky shadowing.
		if (PermutationVector.Get<FApplyLumenGI>() && (!DoesPlatformSupportLumenGI(Parameters.Platform) || PermutationVector.Get<FSkyShadowing>()))
		{
			return false;
		}

		return true;
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FPermutationDomain PermutationVector(Parameters.PermutationId);
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		FForwardLightingParameters::ModifyCompilationEnvironment(Parameters.Platform, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("IS_MOBILE_DEFERREDSHADING_SUBPASS"), 1u);

		const bool bMobileForceDepthRead = MobileUsesFullDepthPrepass(Parameters.Platform);
		OutEnvironment.SetDefine(TEXT("FORCE_DEPTH_TEXTURE_READS"), bMobileForceDepthRead ? 1u : 0u);
		OutEnvironment.SetDefine(TEXT("ENABLE_AMBIENT_OCCLUSION"), MobileDeferredEnableAmbientOcclusion(Parameters.Platform) ? 1u : 0u);
		OutEnvironment.SetDefine(TEXT("MOBILE_SSR_ENABLED"), PermutationVector.Get<FMobileSSRQuality>() != EMobileSSRQuality::Disabled ? 1u : 0u);
		OutEnvironment.SetDefine(TEXT("MOBILE_REFLECTION_ENVIRONMENT_AND_SKY_PASS"), 1u);
		OutEnvironment.SetDefine(TEXT("MOBILE_LUMEN_ROUGH_SPECULAR"), PermutationVector.Get<FApplyLumenGI>() ? 1u : 0u);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileReflectionEnvironmentSkyLightingPS, "/Engine/Private/MobileDeferredShading.usf", "MobileReflectionEnvironmentSkyLightingPS", SF_Pixel);

class FMobileSkyLightToSkyPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FMobileSkyLightToSkyPS);
	SHADER_USE_PARAMETER_STRUCT(FMobileSkyLightToSkyPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER(FLinearColor, SkylightUnscaledColor)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsMobilePlatform(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
	}
};

IMPLEMENT_GLOBAL_SHADER(FMobileSkyLightToSkyPS, "/Engine/Private/MobileDeferredShading.usf", "MobileSkyLightToSkyPS", SF_Pixel);


constexpr uint32 GetLightingChannel(uint32 LightingChannelMask)
{
	return (LightingChannelMask & 0x1) ? 0u : ((LightingChannelMask & 0x2) ? 1u : 2u);
}

constexpr uint8 GetLightingChannelStencilValue(uint32 LightingChannel)
{
	// LightingChannel_0 has an inverted bit in the stencil. 0 - means LightingChannel_0 is enabled. See FPrimitiveSceneProxy::GetLightingChannelStencilValue()
	return (LightingChannel == 0u ? 0u : (1u << LightingChannel));
}

constexpr bool IsOnlyDefaultLitShadingModel(uint32 ShadingModelMask)
{
	constexpr uint32 LitOpaqueMask = ~(1u << MSM_Unlit | 1u << MSM_SingleLayerWater | 1u << MSM_ThinTranslucent);
	constexpr uint32 DefaultLitMask = (1u << MSM_DefaultLit);
	return (ShadingModelMask & LitOpaqueMask) == DefaultLitMask;
}

struct FCachedLightMaterial
{
	const FMaterial* Material;
	const FMaterialRenderProxy* MaterialProxy;
};

template<class ShaderType>
static void GetLightMaterial(const FCachedLightMaterial& DefaultLightMaterial, const FMaterialRenderProxy* MaterialProxy, int32 PermutationId, FCachedLightMaterial& OutLightMaterial, TShaderRef<ShaderType>& OutShader)
{
	FMaterialShaderTypes ShaderTypes;
	ShaderTypes.AddShaderType<ShaderType>(PermutationId);
	FMaterialShaders Shaders;

	if (MaterialProxy)
	{
		const FMaterial* Material = MaterialProxy->GetMaterialNoFallback(ERHIFeatureLevel::ES3_1);
		if (Material && Material->IsLightFunction())
		{
			OutLightMaterial.Material = Material;
			OutLightMaterial.MaterialProxy = MaterialProxy;
			if (Material->TryGetShaders(ShaderTypes, nullptr, Shaders))
			{
				Shaders.TryGetPixelShader(OutShader);
				return;
			}
		}
	}

	// use default material
	OutLightMaterial.Material = DefaultLightMaterial.Material;
	OutLightMaterial.MaterialProxy = DefaultLightMaterial.MaterialProxy;

	// Perform a TryGetShaders to allow ODSC to record a shader recompile request when enabled
	if (DefaultLightMaterial.Material->TryGetShaders(ShaderTypes, nullptr, Shaders))
	{
		Shaders.TryGetPixelShader(OutShader);
		return;
	}

	const FMaterialShaderMap* MaterialShaderMap = OutLightMaterial.Material->GetRenderingThreadShaderMap();
	OutShader = MaterialShaderMap->GetShader<ShaderType>(PermutationId);
}

// Whether a light samples its light function from the light function atlas (default light function material + atlas permutation)
// rather than evaluating its light function material inline. Non-compatible materials and lights without an atlas slot keep the material path.
static bool MobileLightUsesLightFunctionAtlas(const FViewInfo& View, const FLightSceneProxy* Proxy)
{
	const FMaterialRenderProxy* LightFunctionMaterialProxy = Proxy->GetLightFunctionMaterial();
	if (!View.Family->EngineShowFlags.As<FLightingShowFlags>().LightFunctions
		|| LightFunctionMaterialProxy == nullptr
		|| !Proxy->HasValidLightFunctionAtlasSlot()
		|| !LightFunctionAtlas::IsEnabled(View, LightFunctionAtlas::ELightFunctionAtlasSystem::DeferredLighting))
	{
		return false;
	}

	// Mirror GetLightMaterial: when the light function material is not available (not compiled/cooked for ES3_1) or is the default material,
	// the inline path falls back to the default light function material, which compiles the light function out (USE_LIGHT_FUNCTION=0).
	// Sampling the atlas in that case would only add cost just to sample white as the default material.
	// Do not use GetIncompleteMaterialWithFallback here since it would return the atlas compatible default material.
	const FMaterial* LightFunctionMaterial = LightFunctionMaterialProxy->GetMaterialNoFallback(ERHIFeatureLevel::ES3_1);
	return LightFunctionMaterial != nullptr
		&& LightFunctionMaterial->IsLightFunction()
		&& !LightFunctionMaterial->IsDefaultMaterial()
		&& LightFunctionMaterial->MaterialIsLightFunctionAtlasCompatible_RenderThread();
}

static FVector4f GetMobileLightFunctionAtlasSlotParameters(const FViewInfo& View, const FLightSceneProxy* Proxy, bool bUseLightFunctionAtlas)
{
	const LightFunctionAtlas::FLightFunctionAtlas* Atlas = View.LightFunctionAtlasViewData.GetLightFunctionAtlas();
	if (!bUseLightFunctionAtlas || Atlas == nullptr)
	{
		return FVector4f::Zero();
	}
	return Atlas->GetLightSlotParameters(Proxy->GetLightFunctionAtlasLightIndex());
}

uint8 PassShadingModelStencilValue(bool bEnableShadingModelSupport)
{
	// Matches GetMobileShadingModelStencilValue: custom shading models set the lit bit DEFAULTLIT plus SHADINGMODELS
	// DefaultLit sets the lit bit only
	return bEnableShadingModelSupport ? (GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1) | GET_STENCIL_BIT_MASK(MOBILE_SHADINGMODELS, 1)) : GET_STENCIL_BIT_MASK(MOBILE_DEFAULTLIT, 1);
}

static void RenderSkyLightToSky(
	FRHICommandList& RHICmdList,
	const FScene& Scene,
	const FViewInfo& View)
{
	FGraphicsPipelineStateInitializer GraphicsPSOInit;
	RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
	GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI();
	GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();
	GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
		false, CF_Always,
		true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
		false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
		GET_STENCIL_MOBILE_SM_MASK(0xff), 0x00>::GetRHI();

	TShaderMapRef<FPostProcessVS> VertexShader(View.ShaderMap);
	TShaderMapRef<FMobileSkyLightToSkyPS> PixelShader(View.ShaderMap);

	GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
	GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
	GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
	GraphicsPSOInit.PrimitiveType = PT_TriangleList;

	FMobileSkyLightToSkyPS::FParameters PassParameters;
	PassParameters.View = GetShaderBinding(View.ViewUniformBuffer);

	const FSkyLightSceneProxy* SkyLight = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().GetSkyLight();
	float SkyPreExposureInv = 1.0f;
	if (SkyLight->bRealTimeCaptureEnabled)
	{
		TConsoleVariableData<float>* PreExposureCVar = IConsoleManager::Get().FindTConsoleVariableDataFloat(TEXT("r.SkyLight.RealTimeReflectionCapture.PreExposure"));
		if (PreExposureCVar)
		{
			SkyPreExposureInv = FMath::Exp2(PreExposureCVar->GetValueOnRenderThread());
		}
	}

	PassParameters.SkylightUnscaledColor = SkyLight->GetEffectiveLightColor() * SkyPreExposureInv;

	SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);
	SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), PassParameters);

	const FIntPoint TargetSize = View.GetSceneTexturesConfig().Extent;

	DrawRectangle(
		RHICmdList,
		0, 0,
		View.ViewRect.Width(), View.ViewRect.Height(),
		View.ViewRect.Min.X, View.ViewRect.Min.Y,
		View.ViewRect.Width(), View.ViewRect.Height(),
		FIntPoint(View.ViewRect.Width(), View.ViewRect.Height()),
		TargetSize,
		VertexShader);
}

void RenderReflectionEnvironmentSkyLighting(
	FRHICommandList& RHICmdList, 
	const FScene& Scene, 
	const FViewInfo& View, 
	const EMobileSSRQuality MobileSSRQuality,
	FRDGTextureRef DynamicBentNormalAOTexture,
	const FMobileAmbientLightingVolumeBakedTintsParameters& AmbientLightingVolumeBakedTints,
	const FMobileLumenGI& LumenGI)
{
	const FReflectionEnvironmentSceneExtension& ReflectionExtension = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
	// Skylights with static lighting already had their diffuse contribution baked into lightmaps
	const bool bDynamicSkyLight = ReflectionExtension.HasDynamicSkyLight();
	// A static skylight still takes part in the reflection composite
	const bool bSkyLight = ReflectionExtension.HasSkyLightWithCubemapSource() && View.Family->EngineShowFlags.As<FLightingShowFlags>().SkyLighting;
	const bool bEnableDynamicSkyLight = bSkyLight && bDynamicSkyLight;
	const bool bClustredReflection = (View.NumBoxReflectionCaptures + View.NumSphereReflectionCaptures) > 0;
	const bool bPlanarReflection = ReflectionExtension.GetForwardPassGlobalPlanarReflection() != nullptr;
	const bool bLumenGI = LumenGI.IsValid();
	if (!(bSkyLight || bEnableDynamicSkyLight || bClustredReflection || bPlanarReflection || MobileSSRQuality != EMobileSSRQuality::Disabled || bLumenGI))
	{
		return;
	}

	RHI_BREADCRUMB_EVENT_STAT(RHICmdList, ReflectionEnvironment, "ReflectionEnvironment");
	SCOPED_DRAW_EVENT(RHICmdList, ReflectionEnvironmentSkyLighting);

	FGraphicsPipelineStateInitializer GraphicsPSOInit;
	RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
	// Add to emissive in SceneColor; Lumen GI replaces the static sky light's AO premultiply.
	if (!bDynamicSkyLight && !bLumenGI)
	{
		// pre-multiply SceneColor with AO. Only need it for a static skylights
		GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_SourceAlpha>::GetRHI();
	}
	else
	{
		GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI();
	}
	GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();

	FMobileReflectionEnvironmentSkyLightingPS::FParameters PassParameters;
	PassParameters.View = View.GetShaderParameters();
	PassParameters.AmbientLightingVolumeBakedTints = AmbientLightingVolumeBakedTints;

	// DFAO
	if (DynamicBentNormalAOTexture != nullptr)
	{
		PassParameters.DFAOUpsampleParameters = DistanceField::SetupAOUpsampleParameters(View, DynamicBentNormalAOTexture);
		float DynamicBentNormalAO = 1.0f;
		PassParameters.SkyDiffuseLighting = ReflectionExtension.GetSkyDiffuseLightingParameters(DynamicBentNormalAO);
	}

	if (bLumenGI)
	{
		PassParameters.LumenDiffuseIndirectTexture = LumenGI.DiffuseIndirect;
		PassParameters.LumenRoughSpecularIndirectTexture = LumenGI.RoughSpecularIndirect;
		PassParameters.LumenAmbientOcclusionIntensity = View.FinalPostProcessSettings.LumenAmbientOcclusionIntensity;
		LumenReflections::SetupCompositeParameters(View, EReflectionsMethod::Disabled, PassParameters.ReflectionsCompositeParameters);
		// No traced reflections on mobile: the Lumen rough specular is taken at every roughness.
		PassParameters.ReflectionsCompositeParameters.MaxRoughnessToTrace = -1.0f;
		PassParameters.ReflectionsCompositeParameters.MaxRoughnessToTraceForFoliage = -1.0f;
	}

	TShaderMapRef<FPostProcessVS> VertexShader(View.ShaderMap);

	GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
		false, CF_Always,
		true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
		false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
		GET_STENCIL_MOBILE_SM_MASK(0xff), 0x00>::GetRHI();
	uint8 StencilRef = PassShadingModelStencilValue(/*bEnableShadingModelSupport=*/false);

	bool bEnableShadingModelSupport = false;
	if (!IsOnlyDefaultLitShadingModel(View.ShadingModelMaskInView) && MobileUsesGBufferCustomData(Scene.GetShaderPlatform()))
	{
		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
			false, CF_Always,
			true, CF_NotEqual, SO_Keep, SO_Keep, SO_Keep,
			false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
			GET_STENCIL_MOBILE_SM_MASK(0xff), 0x00>::GetRHI();
		// Apply all shading models
		StencilRef = 0;
		bEnableShadingModelSupport = true;
	}

	FMobileReflectionEnvironmentSkyLightingPS::FPermutationDomain PermutationVector;
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FEnableShadingModelSupport>(bEnableShadingModelSupport);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FEnableClustredReflection>(bClustredReflection);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FEnablePlanarReflection>(bPlanarReflection);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FEnableSkyLight>(bSkyLight);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FEnableDynamicSkyLight>(bEnableDynamicSkyLight);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FMobileSSRQuality>(MobileSSRQuality);
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FSkyShadowing>(!bLumenGI && DynamicBentNormalAOTexture && UseDistanceFieldAO() && IsMobileDistanceFieldAOEnabled(View.GetShaderPlatform()));
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FDiffuseFromCapture>(PlatformSupportsDiffuseFromCapture(View.GetShaderPlatform()));
	PermutationVector.Set<FMobileReflectionEnvironmentSkyLightingPS::FApplyLumenGI>(bLumenGI);

	TShaderMapRef<FMobileReflectionEnvironmentSkyLightingPS> PixelShader(View.ShaderMap, PermutationVector);
		
	GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
	GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
	GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
	GraphicsPSOInit.PrimitiveType = PT_TriangleList;

	SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, StencilRef);
	SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), PassParameters);

	const FIntPoint TargetSize = View.GetSceneTexturesConfig().Extent;

	DrawRectangle(
		RHICmdList,
		0, 0,
		View.ViewRect.Width(), View.ViewRect.Height(),
		View.ViewRect.Min.X, View.ViewRect.Min.Y,
		View.ViewRect.Width(), View.ViewRect.Height(),
		FIntPoint(View.ViewRect.Width(), View.ViewRect.Height()),
		TargetSize,
		VertexShader);
}

template<uint32 LightingChannelIdx>
static void SetDirectionalLightDepthStencilState(FGraphicsPipelineStateInitializer& GraphicsPSOInit)
{
	GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
		false, CF_Always,
		true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
		false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
		GET_STENCIL_MOBILE_SM_MASK(0xff) | STENCIL_LIGHTING_CHANNELS_MASK(1u << LightingChannelIdx), 0x00>::GetRHI();
}

static void SetDirectionalLightDepthStencilState(FGraphicsPipelineStateInitializer& GraphicsPSOInit, uint32 LightingChannelIdx)
{
	switch (LightingChannelIdx)
	{
	default:
		SetDirectionalLightDepthStencilState<0>(GraphicsPSOInit);
		break;
	case 1:
		SetDirectionalLightDepthStencilState<1>(GraphicsPSOInit);
		break;
	case 2:
		SetDirectionalLightDepthStencilState<2>(GraphicsPSOInit);
		break;
	}
}

static void RenderDirectionalLight(
	FRHICommandList& RHICmdList, 
	const FScene& Scene, 
	const FViewInfo& View, 
	const FCachedLightMaterial& DefaultLightMaterial,
	const FLightSceneInfo& DirectionalLight, 
	uint32 LightingChannel, 
	bool bInlineReflectionAndSky,
	bool bUsesShadowMask,
	const FMobileAmbientLightingVolumeBakedTintsParameters& AmbientLightingVolumeBakedTints,
	TRDGUniformBufferRef<LightFunctionAtlas::FLightFunctionAtlasGlobalParameters> LightFunctionAtlasUniformBuffer)
{
	FString LightNameWithLevel;
	FSceneRenderer::GetLightNameForDrawEvent(DirectionalLight.Proxy, LightNameWithLevel);
	SCOPED_DRAW_EVENTF(RHICmdList, DirectionalLight, TEXT("%s"), LightNameWithLevel);

	FGraphicsPipelineStateInitializer GraphicsPSOInit;
	RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);
	GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();

	TShaderRef<FShader> VertexShader;
	TShaderRef<FMobileDirectionalLightVS> DirectionalLightVS;
	if (UseMobileDirectionalLightVS(View.GetShaderPlatform()))
	{
		DirectionalLightVS = TShaderMapRef<FMobileDirectionalLightVS>(View.ShaderMap);
		VertexShader = DirectionalLightVS;
	}
	else
	{
		VertexShader = TShaderMapRef<FPostProcessVS>(View.ShaderMap);
	}

	// When sampling the atlas, the default light function material is used with the atlas permutation.
	const bool bUseLightFunctionAtlas = MobileLightUsesLightFunctionAtlas(View, DirectionalLight.Proxy);
	const FMaterialRenderProxy* LightFunctionMaterialProxy = nullptr;
	if (View.Family->EngineShowFlags.As<FLightingShowFlags>().LightFunctions && !bUseLightFunctionAtlas)
	{
		LightFunctionMaterialProxy = DirectionalLight.Proxy->GetLightFunctionMaterial();
	}

	FMobileDirectionalLightFunctionPS::FParameters PassParameters;
	PassParameters.MobileDirectionalLight = Scene.UniformBuffers.MobileDirectionalLightUniformBuffers[LightingChannel + 1];
	PassParameters.AmbientLightingVolumeBakedTints = AmbientLightingVolumeBakedTints;
	PassParameters.LightFunctionAtlas = LightFunctionAtlasUniformBuffer;
	PassParameters.MobileDeferredCommonParameters.LightFunctionAtlasSlotParameters = GetMobileLightFunctionAtlasSlotParameters(View, DirectionalLight.Proxy, bUseLightFunctionAtlas);
	PassParameters.MobileDeferredCommonParameters.LightFunctionParameters = FVector4f(1.0f, 1.0f, 0.0f, 0.0f);
	PassParameters.MobileDeferredCommonParameters.CameraRelativeLightPosition = GetCamRelativeLightPosition(View.ViewMatrices, DirectionalLight);
	PassParameters.MobileDeferredCommonParameters.LightFeatureFade = 1.0f;
	PassParameters.MobileDeferredCommonParameters.ContactShadow = GetContactShadowParameters(DirectionalLight.Proxy);
	{
		PassParameters.MobileDeferredCommonParameters.LightFunctionParameters2 = FVector2f(DirectionalLight.Proxy->GetLightFunctionFadeDistance(), DirectionalLight.Proxy->GetLightFunctionDisabledBrightness());
		const FVector Scale = DirectionalLight.Proxy->GetLightFunctionScale();
		// Switch x and z so that z of the user specified scale affects the distance along the light direction
		const FVector InverseScale = FVector(1.f / Scale.Z, 1.f / Scale.Y, 1.f / Scale.X);
		const FMatrix WorldToLight = DirectionalLight.Proxy->GetWorldToLight() * FScaleMatrix(FVector(InverseScale));
		PassParameters.MobileDeferredCommonParameters.TranslatedWorldToLight = FMatrix44f(FTranslationMatrix(-View.ViewMatrices.GetPreViewTranslation()) * WorldToLight);
	}

	// Skylights with static lighting already had their diffuse contribution baked into lightmaps
	const bool bDynamicSkyLight = Scene.GetExtension<FReflectionEnvironmentSceneExtension>().HasDynamicSkyLight();
	const bool bEnableSkyLight = bDynamicSkyLight && View.Family->EngineShowFlags.As<FLightingShowFlags>().SkyLighting;
	const bool bDynamicShadows = DirectionalLight.Proxy->CastsDynamicShadow() && View.Family->EngineShowFlags.As<FLightingShowFlags>().DynamicShadows;
	// The compact layout is never baked, but the lighting passes still sample it directly unless mobile multi-view is enabled.
	const bool bEnableALVs = AmbientLightingVolumeBakedTints.AmbientLightingVolumeBakedTintsEnabled > 0
		|| (AmbientLightingVolumeUsesCompactLayout(View.GetShaderPlatform()) && !View.Aspects.IsMobileMultiViewEnabled() && View.AmbientLightingVolumeViewData.GPUInstanceCount > 0);

	// Add to emissive in SceneColor
	if (bInlineReflectionAndSky && !bDynamicSkyLight)
	{
		// pre-multiply SceneColor with AO
		GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_SourceAlpha>::GetRHI();
	}
	else
	{
		GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI();
	}
	
	// Do two passes, first masking DefautLit, second masking all other shading models
	const bool bOnlyDefaultLitInView = IsOnlyDefaultLitShadingModel(View.ShadingModelMaskInView);
	int32 NumPasses = 1;
	uint32 PassEnableShadingModelSupport = 0;
	uint32 ShadingModelStencilRef[2] = {};
	ShadingModelStencilRef[0] = PassShadingModelStencilValue(/*bEnableShadingModelSupport=*/false);

	if (!bOnlyDefaultLitInView && MobileUsesGBufferCustomData(Scene.GetShaderPlatform()))
	{
		const int32 PassIndex = NumPasses++;
		PassEnableShadingModelSupport |= (1 << PassIndex);
		ShadingModelStencilRef[PassIndex] = PassShadingModelStencilValue(/*bEnableShadingModelSupport=*/true);
	}

	const uint8 LightingChannelStencilValue = GetLightingChannelStencilValue(LightingChannel);
	SetDirectionalLightDepthStencilState(GraphicsPSOInit, LightingChannel);
	
	for (int32 PassIndex = 0; PassIndex < NumPasses; ++PassIndex)
	{
		FMobileDirectionalLightFunctionPS::FPermutationDomain PermutationVector = FMobileDirectionalLightFunctionPS::BuildPermutationVector(
			View,
			bInlineReflectionAndSky,
			PassEnableShadingModelSupport & (1 << PassIndex),
			bDynamicShadows,
			bEnableSkyLight,
			bUsesShadowMask,
			bEnableALVs,
			bUseLightFunctionAtlas
		);
		FCachedLightMaterial LightMaterial;
		TShaderRef<FMobileDirectionalLightFunctionPS> PixelShader;
		GetLightMaterial(DefaultLightMaterial, LightFunctionMaterialProxy, PermutationVector.ToDimensionValueId(), LightMaterial, PixelShader);

		const uint8 StencilRef = ShadingModelStencilRef[PassIndex] | STENCIL_LIGHTING_CHANNELS_MASK(LightingChannelStencilValue);

		GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
		GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
		GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
		GraphicsPSOInit.PrimitiveType = PT_TriangleList;

#if PSO_PRECACHING_VALIDATE
		if (PSOCollectorStats::IsFullPrecachingValidationEnabled())
		{
			static const int32 MaterialPSOCollectorIndex = FPSOCollectorCreateManager::GetIndex(GetFeatureLevelShadingPath(GMaxRHIFeatureLevel), DeferredMobileLightMaterialPSOCollectorName);
			PSOCollectorStats::CheckFullPipelineStateInCache(GraphicsPSOInit, EPSOPrecacheResult::Unknown, LightMaterial.Material, nullptr, nullptr, MaterialPSOCollectorIndex);
		}
#endif // PSO_PRECACHING_VALIDATE

		SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, StencilRef);

		SetShaderParametersMixedPS(RHICmdList, PixelShader, PassParameters, View, LightMaterial.MaterialProxy, *LightMaterial.Material);

		const FIntPoint TargetSize = View.GetSceneTexturesConfig().Extent;

		if (DirectionalLightVS.IsValid())
		{
			FMobileDirectionalLightVS::FParameters ParametersVS;
			ParametersVS.View = View.ViewUniformBuffer;
			ParametersVS.FullScreenRect = FDeferredLightVS::GetFullScreenRectParameters(
				0, 0,
				View.ViewRect.Width(), View.ViewRect.Height(),
				View.ViewRect.Min.X, View.ViewRect.Min.Y,
				View.ViewRect.Width(), View.ViewRect.Height(),
				FIntPoint(View.ViewRect.Width(), View.ViewRect.Height()),
				TargetSize);
			SetShaderParameters(RHICmdList, DirectionalLightVS, DirectionalLightVS.GetVertexShader(), ParametersVS);
		}

		DrawRectangle(
			RHICmdList,
			0, 0,
			View.ViewRect.Width(), View.ViewRect.Height(),
			View.ViewRect.Min.X, View.ViewRect.Min.Y,
			View.ViewRect.Width(), View.ViewRect.Height(),
			FIntPoint(View.ViewRect.Width(), View.ViewRect.Height()),
			TargetSize,
			VertexShader);
	}
}

static int RenderDirectionalLights(
	FRHICommandList& RHICmdList, 
	const FScene& Scene, 
	const FViewInfo& View, 
	const FCachedLightMaterial& DefaultLightMaterial, 
	EMobileSSRQuality MobileSSRQuality,
	bool bUsesShadowMask,
	const FMobileAmbientLightingVolumeBakedTintsParameters& AmbientLightingVolumeBakedTints,
	FRDGTextureRef DynamicBentNormalAOTexture,
	TRDGUniformBufferRef<LightFunctionAtlas::FLightFunctionAtlasGlobalParameters> LightFunctionAtlasUniformBuffer,
	const FMobileLumenGI& LumenGI)
{
	const FDirectionalLightSceneExtension& DirectionalLightExtension = Scene.GetExtension<FDirectionalLightSceneExtension>();
	uint32 NumLights = 0;
	for (uint32 ChannelIdx = 0; ChannelIdx < NUM_LIGHTING_CHANNELS; ChannelIdx++)
	{
		NumLights += (DirectionalLightExtension.GetMobileDirectionalLightForView(ChannelIdx, View) ? 1 : 0);
	}
	// We can merge reflection and skylight pass with a sole directional light pass and if all primitives and the directional light use the default lighting channel
	bool bPrimitivesUseLightingChannels = (View.bUsesLightingChannels && GMobileIgnoreDeferredShadingSkyLightChannels == 0);
	const FReflectionEnvironmentSceneExtension& ReflectionExtension = Scene.GetExtension<FReflectionEnvironmentSceneExtension>();
	bool bPlanarReflection = ReflectionExtension.GetForwardPassGlobalPlanarReflection() != nullptr;
	bool bClusteredReflection = (View.NumBoxReflectionCaptures + View.NumSphereReflectionCaptures) > 0;
	bool bSSR = MobileSSRQuality != EMobileSSRQuality::Disabled;

	bool bInlineReflectionAndSky = 
		(NumLights == 1) 
		&& !bPrimitivesUseLightingChannels 
		&& (DirectionalLightExtension.GetMobileDirectionalLightForView(0, View) != nullptr) 
		&& !(bPlanarReflection || bClusteredReflection || bSSR)
		&& !(DynamicBentNormalAOTexture && UseDistanceFieldAO() && IsMobileDistanceFieldAOEnabled(View.GetShaderPlatform()))
		// Lumen GI is applied only by the separate reflection and sky lighting pass.
		&& !LumenGI.IsValid();

	if (!bInlineReflectionAndSky)
	{
		RenderReflectionEnvironmentSkyLighting(RHICmdList, Scene, View, MobileSSRQuality, DynamicBentNormalAOTexture, AmbientLightingVolumeBakedTints, LumenGI);
	}

	for (uint32 ChannelIdx = 0; ChannelIdx < NUM_LIGHTING_CHANNELS; ChannelIdx++)
	{
		FLightSceneInfo* DirectionalLight = DirectionalLightExtension.GetMobileDirectionalLightForView(ChannelIdx, View);
		if (DirectionalLight)
		{
			RenderDirectionalLight(RHICmdList, Scene, View, DefaultLightMaterial, *DirectionalLight, ChannelIdx, bInlineReflectionAndSky, bUsesShadowMask, AmbientLightingVolumeBakedTints, LightFunctionAtlasUniformBuffer);
		}
	}

	if (View.IsRuntimeReflectionCapture() && View.Family->EngineShowFlags.As<FLightingShowFlags>().SkyLighting && ReflectionExtension.GetSkyLight() && CVarReflectionCaptureRuntimeSkyLightPixels.GetValueOnRenderThread())
	{
		RenderSkyLightToSky(RHICmdList, Scene, View);
	}

	return NumLights;
}

template<uint32 LightingChannel>
static void SetLocalLightRasterizerAndDepthState(FGraphicsPipelineStateInitializer& GraphicsPSOInit, bool bReverseCulling, bool bCameraInsideLightGeometry)
{
	if (bCameraInsideLightGeometry)
	{
		// Render backfaces with depth tests disabled since the camera is inside (or close to inside) the light geometry
		GraphicsPSOInit.RasterizerState = bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI();
		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
			false, CF_Always,
			true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
			false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
			GET_STENCIL_MOBILE_SM_MASK(0xff) | STENCIL_LIGHTING_CHANNELS_MASK(1u << LightingChannel), 0x00>::GetRHI();
	}
	else
	{
		// Render frontfaces with depth tests on to get the speedup from HiZ since the camera is outside the light geometry
		GraphicsPSOInit.RasterizerState = bReverseCulling ? TStaticRasterizerState<FM_Solid, CM_CCW>::GetRHI() : TStaticRasterizerState<FM_Solid, CM_CW>::GetRHI();
		GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<
			false, CF_DepthNearOrEqual,
			true, CF_Equal, SO_Keep, SO_Keep, SO_Keep,
			false, CF_Always, SO_Keep, SO_Keep, SO_Keep,
			GET_STENCIL_MOBILE_SM_MASK(0xff) | STENCIL_LIGHTING_CHANNELS_MASK(1u << LightingChannel), 0x00>::GetRHI();
	}
}

static void SetLocalLightRasterizerAndDepthState(FGraphicsPipelineStateInitializer& GraphicsPSOInit, bool bReverseCulling, bool bCameraInsideLightGeometry, uint32 LightingChannel)
{
	// TODO: support multi-channel lights?
	switch (LightingChannel)
	{
	default:
		SetLocalLightRasterizerAndDepthState<0>(GraphicsPSOInit, bReverseCulling, bCameraInsideLightGeometry);
		break;
	case 1:
		SetLocalLightRasterizerAndDepthState<1>(GraphicsPSOInit, bReverseCulling, bCameraInsideLightGeometry);
		break;
	case 2:
		SetLocalLightRasterizerAndDepthState<2>(GraphicsPSOInit, bReverseCulling, bCameraInsideLightGeometry);
		break;
	}
}

static void SetLocalLightRasterizerAndDepthState(FGraphicsPipelineStateInitializer& GraphicsPSOInit, const FViewInfo& View, const FSphere& LightBounds, uint32 LightingChannel)
{
	SetLocalLightRasterizerAndDepthState(GraphicsPSOInit, View.bReverseCulling, IsCameraInsideLightGeometry(View, LightBounds), LightingChannel);
}

// Cached draw data for a single (local light, lighting channel)
// The pass-invariant fields are computed once during collection, the two shading-model passes (default-lit, all-shading-models) reuse them
struct FMobileLocalLightDrawCommand
{
	const FLightSceneInfo* LightSceneInfo; // for GPU draw-event naming only
	FDeferredLightVS::FParameters ParametersVS;
	FMobileRadialLightFunctionPS::FParameters PassParameters;
	// [0] = default-lit (cheap) shader, [1] = all-shading-models (expensive) shader
	TShaderRef<FMobileRadialLightFunctionPS> PixelShader[2];
	const FMaterialRenderProxy* MaterialProxy[2];
	const FMaterial* Material[2];
	FRHIRasterizerState* RasterizerState;
	FRHIDepthStencilState* DepthStencilState;
	uint8 LightingChannelStencilValue;
	bool bDrawSphere; // point/rect lights draw a sphere, spot lights draw a cone
};

static int32 GetLocalLightNumPasses(const FViewInfo& View, const FScene& Scene)
{
	// Two passes (default-lit, then all other shading models) are only needed when the view contains non-default shading models
	const bool bOnlyDefaultLitInView = IsOnlyDefaultLitShadingModel(View.ShadingModelMaskInView);
	return (!bOnlyDefaultLitInView && MobileUsesGBufferCustomData(Scene.GetShaderPlatform())) ? 2 : 1;
}

static void CollectLocalLightDrawCommands(
	const FViewInfo& View,
	int32 ViewIndex,
	const FLightSceneInfo& LightSceneInfo,
	const FCachedLightMaterial& DefaultLightMaterial,
	const FVisibleLightInfoArray& VisibleLightInfos,
	int32 NumPasses,
	float FeatureFade,
	bool bSimpleShading,
	TRDGUniformBufferRef<LightFunctionAtlas::FLightFunctionAtlasGlobalParameters> LightFunctionAtlasUniformBuffer,
	TArray<FMobileLocalLightDrawCommand, SceneRenderingAllocator>& OutCommands)
{
	if (!LightSceneInfo.ShouldRenderLight(View) || LightSceneInfo.Proxy->GetLightingChannelMask() == 0)
	{
		return;
	}
	
	const uint8 LightType = LightSceneInfo.Proxy->GetLightType();
	const bool bIsSpotLight = LightType == LightType_Spot;
	const bool bIsPointLight = LightType == LightType_Point;
	const bool bIsRectLight = LightType == LightType_Rect;
	if (!bIsSpotLight && !bIsPointLight && !bIsRectLight)
	{
		return;
	}

	check(LightSceneInfo.Proxy->IsLocalLight());

	const FSphere LightBounds = LightSceneInfo.Proxy->GetBoundingSphere();

	// The pixel-shader parameters are independent of both the shading-model pass and the lighting channel, so compute them once per light
	FMobileRadialLightFunctionPS::FParameters PassParameters;
	bool bShouldCastLocalLightShadow = LightSceneInfo.SetupMobileMovableLocalSpotLightShadowParameters(View, VisibleLightInfos, PassParameters.MobileMovableLocalLightShadow);
	const bool bShadowedPointLight = LightSceneInfo.IsAValidShadowPointLight(View, VisibleLightInfos, View.GetShaderPlatform());
	const EMobileLocalLightShadowMethod ShadowMethod = GetMobileLocalLightShadowMethod(View.GetShaderPlatform());

	// The light can have other shadows next to the cube shadow map. A cached shadow map of static primitives is copied into the one that is sampled
	// Shadows that are not shared between views fade out in the other views
	const FProjectedShadowInfo* OnePassPointLightShadow = nullptr;
	if (bShadowedPointLight && ShadowMethod == EMobileLocalLightShadowMethod::Inline)
	{
		for (const FProjectedShadowInfo* ShadowInfo : VisibleLightInfos[LightSceneInfo.GetSceneDataId()].AllProjectedShadows)
		{
			if (ShadowInfo->bOnePassPointLightShadow && ShadowInfo->bAllocated && ShadowInfo->CacheMode != SDCM_StaticPrimitivesOnly && ShadowInfo->FadeAlphas[ViewIndex] > 1.0f / 256.0f)
			{
				OnePassPointLightShadow = ShadowInfo;
				break;
			}
		}
	}
	bShouldCastLocalLightShadow |= (ShadowMethod == EMobileLocalLightShadowMethod::Inline) ? (OnePassPointLightShadow != nullptr) : bShadowedPointLight;

	bool bHighQualityShadowFilter = false;
	if (bShouldCastLocalLightShadow && ShadowMethod == EMobileLocalLightShadowMethod::ShadowMask)
	{
		// A shadow without a channel is not visible, see FSceneRenderer::InitProjectedShadowVisibility
		FVector4f ChannelMask = FVector4f::Zero();
		ChannelMask[FMath::Clamp(LightSceneInfo.GetDynamicShadowMapChannel(), 0, 3)] = 1.0f;
		PassParameters.LocalLightShadowMapChannelMask = ChannelMask;
	}
	else if (bShouldCastLocalLightShadow)
	{
		bHighQualityShadowFilter = GetShadowQuality() >= 3;
	}

	if (OnePassPointLightShadow)
	{
		const FProjectedShadowInfo* ShadowInfo = OnePassPointLightShadow;
		if (ShadowInfo->bPointLightShadowAtlas)
		{
			PassParameters.ShadowDepthAtlasTexture = ShadowInfo->RenderTargets.DepthTarget->GetRHI();
		}
		else
		{
			PassParameters.ShadowDepthCubeTexture = ShadowInfo->RenderTargets.DepthTarget->GetRHI();
		}
		PassParameters.ShadowDepthCubeTextureSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp, 0, 0, 0, SCF_Less>::GetRHI();
		for (int32 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
		{
			PassParameters.ShadowViewProjectionMatrices[FaceIndex] = FMatrix44f(ShadowInfo->bPointLightShadowAtlas ? ShadowInfo->GetPointLightShadowAtlasMatrix(FaceIndex) : ShadowInfo->OnePassShadowViewProjectionMatrices[FaceIndex]);
		}
		PassParameters.InvShadowmapResolution = 1.0f / ShadowInfo->ResolutionX;
		PassParameters.PointLightDepthBias = FVector3f(ShadowInfo->GetShaderDepthBias(), ShadowInfo->GetShaderSlopeDepthBias(), ShadowInfo->GetShaderMaxSlopeDepthBias());
		PassParameters.PointLightShadowSharpenAndFadeFraction = FVector2f(LightSceneInfo.Proxy->GetShadowSharpen() * 7.0f + 1.0f, ShadowInfo->FadeAlphas[ViewIndex]);
	}

	// The simplified permutation only exists for shadowed point/spot lights, everything else renders full quality
	const bool bSimplified = bSimpleShading && bShouldCastLocalLightShadow && !bIsRectLight;

	const bool bUseIESTexture = !bSimplified && View.Family->EngineShowFlags.As<FLightingShowFlags>().TexturedLightProfiles && LightSceneInfo.Proxy->GetIESTextureResource();

	// When sampling the atlas, the default light function material is used with the atlas permutation.
	const bool bUseLightFunctionAtlas = !bSimplified && MobileLightUsesLightFunctionAtlas(View, LightSceneInfo.Proxy);
	const FMaterialRenderProxy* LightFunctionMaterialProxy = nullptr;
	if (!bSimplified && !bUseLightFunctionAtlas && View.Family->EngineShowFlags.As<FLightingShowFlags>().LightFunctions)
	{
		LightFunctionMaterialProxy = LightSceneInfo.Proxy->GetLightFunctionMaterial();
	}

	PassParameters.Light = GetDeferredLightParameters(View, LightSceneInfo).LightParameters;
	PassParameters.LightFunctionAtlas = LightFunctionAtlasUniformBuffer;
	PassParameters.ClipBox = GetLightClipBoxParameters(View, *static_cast<const FLocalLightSceneProxy*>(LightSceneInfo.Proxy));
	// The simplified tiers shade every light as punctual, so shrink the area shape towards that as the light approaches them
	PassParameters.Light.SourceRadius *= FeatureFade;
	PassParameters.Light.SoftSourceRadius *= FeatureFade;
	PassParameters.Light.SourceLength *= FeatureFade;
	const float TanOuterAngle = bIsSpotLight ? FMath::Tan(LightSceneInfo.Proxy->GetOuterConeAngle()) : 1.0f;
	PassParameters.MobileDeferredCommonParameters.LightFunctionParameters = FVector4f(TanOuterAngle, 1.0f /*ShadowFadeFraction*/, bIsSpotLight ? 1.0f : 0.0f, bIsPointLight ? 1.0f : 0.0f);
	PassParameters.MobileDeferredCommonParameters.LightFunctionParameters2 = FVector2f(LightSceneInfo.Proxy->GetLightFunctionFadeDistance(), LightSceneInfo.Proxy->GetLightFunctionDisabledBrightness());
	PassParameters.MobileDeferredCommonParameters.LightFunctionAtlasSlotParameters = GetMobileLightFunctionAtlasSlotParameters(View, LightSceneInfo.Proxy, bUseLightFunctionAtlas);
	const FVector Scale = LightSceneInfo.Proxy->GetLightFunctionScale();
	// Switch x and z so that z of the user specified scale affects the distance along the light direction
	const FVector InverseScale = FVector(1.f / Scale.Z, 1.f / Scale.Y, 1.f / Scale.X);
	const FMatrix WorldToLight = LightSceneInfo.Proxy->GetWorldToLight() * FScaleMatrix(FVector(InverseScale));
	PassParameters.MobileDeferredCommonParameters.TranslatedWorldToLight = FMatrix44f(FTranslationMatrix(-View.ViewMatrices.GetPreViewTranslation()) * WorldToLight);
	PassParameters.MobileDeferredCommonParameters.CameraRelativeLightPosition = GetCamRelativeLightPosition(View.ViewMatrices, LightSceneInfo);
	PassParameters.MobileDeferredCommonParameters.LightFeatureFade = FeatureFade;
	PassParameters.MobileDeferredCommonParameters.ContactShadow = GetContactShadowParameters(LightSceneInfo.Proxy);

	const bool bCapsuleLight = !bSimplified && CVarMobileAllowCapsuleLights.GetValueOnAnyThread() != 0 && !bIsRectLight &&
								(PassParameters.Light.SourceRadius != 0 || PassParameters.Light.SoftSourceRadius != 0 || PassParameters.Light.SourceLength != 0);

	const FDeferredLightVS::FParameters ParametersVS = FDeferredLightVS::GetParameters(View, &LightSceneInfo);

	// Resolve the pixel shader (and its material) for each shading-model pass once per light and reuse it across this light's lighting channels
	// Simplified lights shade only default-lit pixels, so they skip the all-shading-models pass
	const int32 NumShaderPasses = bSimplified ? 1 : NumPasses;
	TShaderRef<FMobileRadialLightFunctionPS> PixelShader[2];
	const FMaterialRenderProxy* MaterialProxy[2] = {};
	const FMaterial* Material[2] = {};
	for (int32 PassIndex = 0; PassIndex < NumShaderPasses; ++PassIndex)
	{
		const bool bEnableShadingModelSupport = (PassIndex > 0);
		FMobileRadialLightFunctionPS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FMobileRadialLightFunctionPS::FEnableShadingModelSupport>(bEnableShadingModelSupport);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FRadialLightTypeDim>(LightType);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FIESProfileDim>(bUseIESTexture);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FSupportRadialLightShadowDim>(bShouldCastLocalLightShadow);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FCapsuleLightDim>(bCapsuleLight);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FLightClipPlanesDim>(!PassParameters.Light.ClipAmountMax.IsZero() || !PassParameters.Light.ClipAmountMin.IsZero());
		PermutationVector.Set<FMobileRadialLightFunctionPS::FSimpleShadingDim>(bSimplified);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FLightFunctionAtlasDim>(bUseLightFunctionAtlas);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FShadowQualityDim>(bHighQualityShadowFilter ? 3 : 2);
		PermutationVector.Set<FMobileRadialLightFunctionPS::FPointLightShadowAtlasDim>(OnePassPointLightShadow && OnePassPointLightShadow->bPointLightShadowAtlas);

		FCachedLightMaterial LightMaterial;
		GetLightMaterial(DefaultLightMaterial, LightFunctionMaterialProxy, PermutationVector.ToDimensionValueId(), LightMaterial, PixelShader[PassIndex]);
		MaterialProxy[PassIndex] = LightMaterial.MaterialProxy;
		Material[PassIndex] = LightMaterial.Material;
	}

	const bool bDrawSphere = (LightType == LightType_Point || LightType == LightType_Rect);

	// One draw command per enabled lighting channel, the depth-stencil state and stencil ref vary by channel
	uint8 LightingChannelMask = (LightSceneInfo.Proxy->GetLightingChannelMask() & 0x7); // Clamp mask to 3 channels
	while (LightingChannelMask != 0)
	{
		const uint32 LightingChannel = GetLightingChannel(LightingChannelMask);
		LightingChannelMask &= ~(1u << LightingChannel);

		// SetLocalLightRasterizerAndDepthState fills only the rasterizer and depth-stencil state extract those for the command 
		// they depend on the channel and the camera-inside test
		FGraphicsPipelineStateInitializer DepthStencilPSOInit;
		SetLocalLightRasterizerAndDepthState(DepthStencilPSOInit, View, LightBounds, LightingChannel);

		FMobileLocalLightDrawCommand& Command = OutCommands.AddDefaulted_GetRef();
		Command.LightSceneInfo = &LightSceneInfo;
		Command.ParametersVS = ParametersVS;
		Command.PassParameters = PassParameters;
		Command.PixelShader[0] = PixelShader[0];
		Command.PixelShader[1] = PixelShader[1];
		Command.MaterialProxy[0] = MaterialProxy[0];
		Command.MaterialProxy[1] = MaterialProxy[1];
		Command.Material[0] = Material[0];
		Command.Material[1] = Material[1];
		Command.RasterizerState = DepthStencilPSOInit.RasterizerState;
		Command.DepthStencilState = DepthStencilPSOInit.DepthStencilState;
		Command.LightingChannelStencilValue = GetLightingChannelStencilValue(LightingChannel);
		Command.bDrawSphere = bDrawSphere;
	}
}

static void RenderLocalLightCommands(
	FRHICommandList& RHICmdList,
	const FViewInfo& View,
	TConstArrayView<FMobileLocalLightDrawCommand> Commands,
	int32 NumPasses)
{
	if (Commands.Num() == 0)
	{
		return;
	}

	FDeferredLightVS::FPermutationDomain PermutationVectorVS;
	PermutationVectorVS.Set<FDeferredLightVS::FRadialLight>(true);
	TShaderMapRef<FDeferredLightVS> VertexShader(View.ShaderMap, PermutationVectorVS);

	FGraphicsPipelineStateInitializer BasePSOInit;
	RHICmdList.ApplyCachedRenderTargets(BasePSOInit);
	BasePSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
	BasePSOInit.PrimitiveType = PT_TriangleList;
	BasePSOInit.BoundShaderState.VertexDeclarationRHI = GetVertexDeclarationFVector4();
	BasePSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();

	// First pass masks DefaultLit and shades it with the cheap shader 
	// the second pass masks all other shading models and shades them with the expensive shader 
	// Both pixel sets are disjoint via stencil, so the order across lights does not affect the additively blended result
	for (int32 PassIndex = 0; PassIndex < NumPasses; ++PassIndex)
	{
		const bool bEnableShadingModelSupport = (PassIndex > 0);
		const uint8 ShadingModelStencilRef = PassShadingModelStencilValue(bEnableShadingModelSupport);
		SCOPED_DRAW_EVENTF(RHICmdList, LocalLights, TEXT("LocalLights (%s)"), RHI_BREADCRUMB_FORCE_STRING_LITERAL(bEnableShadingModelSupport ? TEXT("Generic") : TEXT("DefaultLit")));

		for (const FMobileLocalLightDrawCommand& Command : Commands)
		{
			// Simplified lights only have the default-lit shader
			if (!Command.PixelShader[PassIndex].IsValid())
			{
				continue;
			}

			FString LightNameWithLevel;
			FSceneRenderer::GetLightNameForDrawEvent(Command.LightSceneInfo->Proxy, LightNameWithLevel);
			SCOPED_DRAW_EVENTF(RHICmdList, LocalLight, TEXT("%s"), LightNameWithLevel);

			FGraphicsPipelineStateInitializer GraphicsPSOInit = BasePSOInit;
			GraphicsPSOInit.RasterizerState = Command.RasterizerState;
			GraphicsPSOInit.DepthStencilState = Command.DepthStencilState;
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = Command.PixelShader[PassIndex].GetPixelShader();

			const uint8 StencilRef = ShadingModelStencilRef | STENCIL_LIGHTING_CHANNELS_MASK(Command.LightingChannelStencilValue);

			SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, StencilRef);

			SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), Command.ParametersVS);
			SetShaderParametersMixedPS(RHICmdList, Command.PixelShader[PassIndex], Command.PassParameters, View, Command.MaterialProxy[PassIndex], *Command.Material[PassIndex]);

			if (Command.bDrawSphere)
			{
				StencilingGeometry::DrawSphere(RHICmdList);
			}
			else // LightType_Spot
			{
				StencilingGeometry::DrawCone(RHICmdList);
			}
		}
	}
}

void MobileDeferredShadingPass(
	FRHICommandList& RHICmdList,
	int32 ViewIndex,
	int32 NumViews,
	const FViewInfo& View,
	const FScene& Scene, 
	const FSortedLightSetSceneInfo& SortedLightSet,
	const FVisibleLightInfoArray& VisibleLightInfos,
	EMobileSSRQuality MobileSSRQuality,
	bool bUsesShadowMask,
	TRDGUniformBufferRef<LightFunctionAtlas::FLightFunctionAtlasGlobalParameters> LightFunctionAtlasUniformBuffer,
	const FMobileAmbientLightingVolumeBakedTintsParameters& AmbientLightingVolumeBakedTints,
	FRDGTextureRef DynamicBentNormalAOTexture,
	const FMobileLumenGI& LumenGI)
{
	RHI_BREADCRUMB_EVENT_STAT(RHICmdList, DeferredShading, "DeferredShading");
	
	RHICmdList.SetViewport(View.ViewRect.Min.X, View.ViewRect.Min.Y, 0.0f, View.ViewRect.Max.X, View.ViewRect.Max.Y, 1.0f);

	// Default material for light rendering
	FCachedLightMaterial DefaultMaterial;
	DefaultMaterial.MaterialProxy = UMaterial::GetDefaultMaterial(MD_LightFunction)->GetRenderProxy();
	DefaultMaterial.Material = DefaultMaterial.MaterialProxy->GetMaterialNoFallback(ERHIFeatureLevel::ES3_1);
	check(DefaultMaterial.Material);

	int NumDirLights = RenderDirectionalLights(RHICmdList, Scene, View, DefaultMaterial, MobileSSRQuality, bUsesShadowMask, AmbientLightingVolumeBakedTints, DynamicBentNormalAOTexture, LightFunctionAtlasUniformBuffer, LumenGI);
	
	EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
	const bool bMobileUseClusteredDeferredShading = UseClusteredDeferredShading(ShaderPlatform) && NumDirLights > 0;

	FMobileInstancedLightBuckets InstancedBuckets;

	if (!bMobileUseClusteredDeferredShading)
	{
		const FSimpleLightArray& SimpleLights = SortedLightSet.SimpleLights;
		for (int32 SimpleLightIndex = 0; SimpleLightIndex < SimpleLights.InstanceData.Num(); ++SimpleLightIndex)
		{
			const FSimpleLightEntry& SimpleLight = SimpleLights.InstanceData[SimpleLightIndex];
			const FSimpleLightPerViewEntry& SimpleLightPerViewData = SimpleLights.GetViewDependentData(SimpleLightIndex, ViewIndex, NumViews);

			const FMobileLocalLightClassification Classification = ClassifyMobileSimpleLight(View, SimpleLightPerViewData.Position, SimpleLight.Radius);
			const FLightShaderParameters LightParameters = GetSimpleDeferredLightParameters(View, SimpleLight, SimpleLightPerViewData).LightParameters;
			AddMobileSimpleLightInstance(Classification.Tier, LightParameters, Classification.FeatureFade, View.PreExposure, InstancedBuckets);

		}
	}

	// Render non-clustered local lights
	int32 NumLights = SortedLightSet.SortedLights.Num();
	int32 StandardDeferredStart = SortedLightSet.SimpleLightsEnd;
	if (bMobileUseClusteredDeferredShading)
	{
		StandardDeferredStart = SortedLightSet.ClusteredSupportedEnd;
	}

	// Collect all non-clustered local lights first, then  shade them grouped by shading-model pass 
    // so a single pixel-shader permutation stays bound across the whole batch
	const int32 NumLocalLightPasses = GetLocalLightNumPasses(View, Scene);
	TArray<FMobileLocalLightDrawCommand, SceneRenderingAllocator> LocalLightCommands;
	LocalLightCommands.Reserve(NumLights - StandardDeferredStart);

	const bool bVisualizeLightShape = IsMobileVisualizeLightShapeEnabled();
	TArray<const FLightSceneInfo*, SceneRenderingAllocator> NearVizLights;

	for (int32 LightIdx = StandardDeferredStart; LightIdx < NumLights; ++LightIdx)
	{
		const FSortedLightSceneInfo& SortedLight = SortedLightSet.SortedLights[LightIdx];
		const FLightSceneInfo& LightSceneInfo = *SortedLight.LightSceneInfo;

		const FMobileLocalLightClassification Classification = ClassifyMobileLocalLight(View, SortedLight);
		if (Classification.Tier != EMobileLocalLightTier::Near && !Classification.bShadowed)
		{
			if (!LightSceneInfo.ShouldRenderLight(View))
			{
				continue;
			}

			const FLightShaderParameters LightParameters = GetDeferredLightParameters(View, LightSceneInfo).LightParameters;
			AddMobileLocalLightInstance(Classification.Tier, LightSceneInfo, LightParameters, Classification.FeatureFade, View.PreExposure, Classification.bCameraInside, InstancedBuckets);
			continue;
		}

		if (bVisualizeLightShape)
		{
			NearVizLights.Add(&LightSceneInfo);
		}

		CollectLocalLightDrawCommands(View, ViewIndex, LightSceneInfo, DefaultMaterial, VisibleLightInfos, NumLocalLightPasses, Classification.FeatureFade, Classification.Tier != EMobileLocalLightTier::Near, LightFunctionAtlasUniformBuffer, LocalLightCommands);
	}

	if (NumViews > 1)
	{
		RHICmdList.SetViewport(View.ViewRect.Min.X, View.ViewRect.Min.Y, 0.0f, View.ViewRect.Max.X, View.ViewRect.Max.Y, 1.0f);
	}

	RenderLocalLightCommands(RHICmdList, View, LocalLightCommands, NumLocalLightPasses);
	RenderInstancedLocalLights(RHICmdList, View, InstancedBuckets);
	VisualizeMobileLightShapes(RHICmdList, View, InstancedBuckets, NearVizLights);
}

class FDeferredMobileLightMaterialPSOCollector : public IPSOCollector
{
public:
	FDeferredMobileLightMaterialPSOCollector(ERHIFeatureLevel::Type InFeatureLevel) :
		IPSOCollector(FPSOCollectorCreateManager::GetIndex(GetFeatureLevelShadingPath(InFeatureLevel), DeferredMobileLightMaterialPSOCollectorName))
	{
	}

	virtual void CollectPSOInitializers(
		const FSceneTexturesConfig& SceneTexturesConfig,
		const FMaterial& Material,
		const FPSOPrecacheVertexFactoryData& VertexFactoryData,
		const FPSOPrecacheParams& PreCacheParams,
		TArray<FPSOPrecacheData>& PSOInitializers
	) override final;

private:
	void CollectPSOInitializersDirectional(
		const FSceneTexturesConfig& SceneTexturesConfig,
		const FMaterial& Material,
		TArray<FPSOPrecacheData>& PSOInitializers);
	void CollectPSOInitializersLocal(
		const FSceneTexturesConfig& SceneTexturesConfig,
		const FMaterial& Material,
		TArray<FPSOPrecacheData>& PSOInitializers);
};

void FDeferredMobileLightMaterialPSOCollector::CollectPSOInitializers(
	const FSceneTexturesConfig& SceneTexturesConfig,
	const FMaterial& Material,
	const FPSOPrecacheVertexFactoryData& VertexFactoryData,
	const FPSOPrecacheParams& PreCacheParams,
	TArray<FPSOPrecacheData>& PSOInitializers)
{
	if (Material.GetMaterialDomain() == MD_LightFunction)
	{
		CollectPSOInitializersDirectional(SceneTexturesConfig, Material, PSOInitializers);
		CollectPSOInitializersLocal(SceneTexturesConfig, Material, PSOInitializers);
	}
}

void FDeferredMobileLightMaterialPSOCollector::CollectPSOInitializersDirectional(
	const FSceneTexturesConfig& SceneTexturesConfig,
	const FMaterial& Material,
	TArray<FPSOPrecacheData>& PSOInitializers)
{
	FMaterialShaderTypes ShaderTypesToGetAnyPermutation;
	ShaderTypesToGetAnyPermutation.AddShaderType<FMobileDirectionalLightFunctionPS>();

	FMaterialShaders ShadersAnyPermutation;
	if (!Material.TryGetShaders(ShaderTypesToGetAnyPermutation, nullptr, ShadersAnyPermutation))
	{
		return;
	}

	const EShaderPlatform ShaderPlatform = AllowRuntimeFeatureLevelSwitch() ? SceneTexturesConfig.ShaderPlatform : GMaxRHIShaderPlatform;
	const bool bMobileUsesShadowMaskTexture = FMobileSceneRenderer::UsesShadowMask(ShaderPlatform, GetMaxSupportedFeatureLevel(ShaderPlatform));

	// The light function atlas permutation only exists for the default light function material
	bool bLightFunctionAtlas = false;

	auto AddPSOInitializer =
		[&](int32 PassIndex, bool bInlineReflectionAndSky, bool bOnlyDefaultLitInView, int32 ShadowQuality, bool bHasBoxSphere, bool bEnableALVs)
		{
			const uint32 CustomPassIndex = 1;
			const int PassEnableShadingModelSupport = (!bOnlyDefaultLitInView && MobileUsesGBufferCustomData(ShaderPlatform)) ? (1 << CustomPassIndex) : 0;
			const bool bDynamicSkyLight = true;
			const bool bShadingModelSupport = PassEnableShadingModelSupport & (1 << PassIndex);
			const bool bUseClusteredLights = UseClusteredDeferredShading(ShaderPlatform);
			const bool bClustredReflection = bInlineReflectionAndSky && bHasBoxSphere;
			const bool bPlanarReflection = false;
			const bool bEnableSkyLight = bInlineReflectionAndSky && bDynamicSkyLight;
			const int32 LightingChannel = 0;
			if (!bEnableSkyLight || !ProjectSupportsAmbientLightingVolumes(ShaderPlatform))
			{
				bEnableALVs = false;
			}
						
			FMobileDirectionalLightFunctionPS::FPermutationDomain PermutationVector;
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableShadingModelSupport>(bShadingModelSupport);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableClustredLights>(bUseClusteredLights);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableSkyLight>(bEnableSkyLight);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableScreenSpaceShadowMask>(bMobileUsesShadowMaskTexture);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableCSM>(ShadowQuality > 0);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FShadowQuality>(FMath::Clamp(ShadowQuality, 2, 4));
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FEnableAmbientLightingVolume>(bEnableALVs);
			PermutationVector.Set<FMobileDirectionalLightFunctionPS::FLightFunctionAtlasDim>(bLightFunctionAtlas);

			FMaterialShaderTypes ShaderTypesToGet;
			ShaderTypesToGet.AddShaderType<FMobileDirectionalLightFunctionPS>(PermutationVector.ToDimensionValueId());

			FMaterialShaders Shaders;
			if (!Material.TryGetShaders(ShaderTypesToGet, nullptr, Shaders))
			{
				return;
			}

			TShaderRef<FMobileDirectionalLightFunctionPS> PixelShader;
			Shaders.TryGetPixelShader(PixelShader);
			if (!PixelShader.IsValid())
			{
				return;
			}

			TShaderRef<FShader> VertexShader;
			if (UseMobileDirectionalLightVS(ShaderPlatform))
			{
				VertexShader = TShaderMapRef<FMobileDirectionalLightVS>(GetGlobalShaderMap(ShaderPlatform));
			}
			else
			{
				VertexShader = TShaderMapRef<FPostProcessVS>(GetGlobalShaderMap(ShaderPlatform));
			}
			if (!VertexShader.IsValid())
			{
				return;
			}

			if (IsPSOShaderPreloadingEnabled())
			{
				FPSOPrecacheData Data;
				Data.Type = FPSOPrecacheData::EType::Graphics;
				Data.bRequired = true;
				Data.ShaderPreloadData.Shaders.Emplace(MoveTemp(VertexShader));
				Data.ShaderPreloadData.Shaders.Emplace(MoveTemp(PixelShader));
#if PSO_PRECACHING_VALIDATE
				Data.PSOCollectorIndex = PSOCollectorIndex;
				Data.VertexFactoryType = nullptr;
#endif
				PSOInitializers.Emplace(MoveTemp(Data));
				return;
			}

			const bool bRequired = false;
			FRHIPixelShader* RHIPixelShader = PixelShader.GetPixelShader(bRequired);
			if (RHIPixelShader == nullptr)
			{
				return;
			}

			FRHIVertexShader* RHIVertexShader = VertexShader.GetVertexShader(bRequired);
			if (RHIVertexShader == nullptr)
			{
				return;
			}

			FGraphicsPipelineStateInitializer GraphicsPSOInit;
			GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();

			// Add to emissive in SceneColor
			if (bInlineReflectionAndSky && !bDynamicSkyLight)
			{
				// pre-multiply SceneColor with AO
				GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_SourceAlpha>::GetRHI();
			}
			else
			{
				GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One>::GetRHI();
			}
			SetDirectionalLightDepthStencilState(GraphicsPSOInit, LightingChannel);

			GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
			GraphicsPSOInit.BoundShaderState.VertexShaderRHI = RHIVertexShader;
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = RHIPixelShader;
			GraphicsPSOInit.PrimitiveType = PT_TriangleList;

			FGraphicsPipelineRenderTargetsInfo RenderTargetsInfo;
			RenderTargetsInfo.NumSamples = 1;
			if (MobileAllowFramebufferFetch(ShaderPlatform))
			{
				SetupGBufferRenderTargetInfo(SceneTexturesConfig, RenderTargetsInfo, false /*bSetupDepthStencil*/);
			}
			else
			{
				AddRenderTargetInfo(SceneTexturesConfig.ColorFormat, SceneTexturesConfig.ColorCreateFlags, RenderTargetsInfo);
			}

			SetupDepthStencilInfo(PF_DepthStencil, SceneTexturesConfig.DepthCreateFlags, ERenderTargetLoadAction::ELoad,
				ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthRead_StencilWrite, RenderTargetsInfo);

			GraphicsPSOInit.StatePrecachePSOHash = RHIComputeStatePrecachePSOHash(GraphicsPSOInit);
			ApplyTargetsInfo(GraphicsPSOInit, RenderTargetsInfo);

			GraphicsPSOInit.SubpassIndex = 0;
			GraphicsPSOInit.SubpassHint = ESubpassHint::None;
			if (MobileAllowFramebufferFetch(ShaderPlatform))
			{
				GraphicsPSOInit.SubpassIndex = 2;
				GraphicsPSOInit.SubpassHint = ESubpassHint::DeferredShadingSubpass;
			}

			FPSOPrecacheData PSOPrecacheData;
			PSOPrecacheData.bRequired = true;
			PSOPrecacheData.Type = FPSOPrecacheData::EType::Graphics;
			PSOPrecacheData.GraphicsPSOInitializer = GraphicsPSOInit;
#if PSO_PRECACHING_VALIDATE
			PSOPrecacheData.PSOCollectorIndex = PSOCollectorIndex;
			PSOPrecacheData.VertexFactoryType = nullptr;
#endif // PSO_PRECACHING_VALIDATE

			PSOInitializers.Add(MoveTemp(PSOPrecacheData));
		};

	// The filter in use, or the 3x3 one when shadows are currently disabled
	const int32 CurrentShadowQuality = (int32)GetShadowQuality();
	const int32 InlineShadowQuality = (CurrentShadowQuality > 0) ? CurrentShadowQuality : 3;

	auto AddPSOInitializers = [&]()
	{
		// int32 PassIndex, bool bInlineReflectionAndSky, bool bOnlyDefaultLitInView, int32 ShadowQuality, bool bHasBoxSphere, bool bEnableALVs
		AddPSOInitializer(0, true,	false,	InlineShadowQuality, true,	false);
		AddPSOInitializer(1, true,	false,	InlineShadowQuality, true,	false);
		AddPSOInitializer(0, false,	true,	0, false,	false);
		AddPSOInitializer(0, true,	false,	0, false,	false);
		AddPSOInitializer(1, true,	false,	0, false,	false);
		AddPSOInitializer(0, false,	false,	0, false,	false);
		AddPSOInitializer(1, false, false,	0, false,	false);
		AddPSOInitializer(0, true,	true,	0, false,	false);

		if (ProjectSupportsAmbientLightingVolumes(ShaderPlatform))
		{
			// Same as above but only when bInlineReflectionAndSky is true.
			AddPSOInitializer(0, true,	false,	InlineShadowQuality, true,	true);
			AddPSOInitializer(1, true,	false,	InlineShadowQuality, true,	true);
			AddPSOInitializer(0, true,	false,	0, false,	true);
			AddPSOInitializer(1, true,	false,	0, false,	true);
			AddPSOInitializer(0, true,	true,	0, false,	true);
		}
	};

	AddPSOInitializers();
	if (Material.IsDefaultMaterial())
	{
		bLightFunctionAtlas = true;
		AddPSOInitializers();
	}
}

void FDeferredMobileLightMaterialPSOCollector::CollectPSOInitializersLocal(
	const FSceneTexturesConfig& SceneTexturesConfig,
	const FMaterial& Material,
	TArray<FPSOPrecacheData>& PSOInitializers)
{
	FMaterialShaderTypes ShaderTypesToGetAnyPermutation;
	ShaderTypesToGetAnyPermutation.AddShaderType<FMobileRadialLightFunctionPS>();

	FMaterialShaders ShadersAnyPermutation;
	if (!Material.TryGetShaders(ShaderTypesToGetAnyPermutation, nullptr, ShadersAnyPermutation))
	{
		return;
	}

	const EShaderPlatform ShaderPlatform = AllowRuntimeFeatureLevelSwitch() ? SceneTexturesConfig.ShaderPlatform : GMaxRHIShaderPlatform;

	// The light function atlas permutation only exists for the default light function material
	bool bLightFunctionAtlas = false;

	// The wider shadow filter permutation only exists where shadows are filtered in the light shader
	bool bHighQualityShadowFilter = false;

	const bool bPointLightShadowAtlas = GetMobileLocalLightShadowMethod(ShaderPlatform) == EMobileLocalLightShadowMethod::Inline && UsePointLightShadowAtlas(ShaderPlatform);

	auto AddPSOInitializer =
		[&](int32 PassIndex, uint8 LightType, bool bUseIESTexture, bool bCameraInsideLightGeometry, bool bCapsuleLight, bool bClipPlanes, bool bShouldCastShadow, bool bSimpleShading)
		{
			const bool bEnableShadingModelSupport = (PassIndex > 0);
			const int32 LightingChannel = 0;
			const bool bReverseCulling = false;

			FMobileRadialLightFunctionPS::FPermutationDomain PermutationVector;
			PermutationVector.Set<FMobileRadialLightFunctionPS::FEnableShadingModelSupport>(bEnableShadingModelSupport);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FRadialLightTypeDim>(LightType);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FIESProfileDim>(bUseIESTexture);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FSupportRadialLightShadowDim>(bShouldCastShadow);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FCapsuleLightDim>(bCapsuleLight);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FLightClipPlanesDim>(bClipPlanes);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FSimpleShadingDim>(bSimpleShading);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FLightFunctionAtlasDim>(bLightFunctionAtlas && !bSimpleShading);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FShadowQualityDim>((bHighQualityShadowFilter && bShouldCastShadow) ? 3 : 2);
			PermutationVector.Set<FMobileRadialLightFunctionPS::FPointLightShadowAtlasDim>(bPointLightShadowAtlas && bShouldCastShadow && LightType == LIGHT_TYPE_POINT);
			FMaterialShaderTypes ShaderTypesToGet;
			ShaderTypesToGet.AddShaderType<FMobileRadialLightFunctionPS>(PermutationVector.ToDimensionValueId());

			FMaterialShaders Shaders;
			if (!Material.TryGetShaders(ShaderTypesToGet, nullptr, Shaders))
			{
				return;
			}

			TShaderRef<FMobileRadialLightFunctionPS> PixelShader;
			Shaders.TryGetPixelShader(PixelShader);
			if (!PixelShader.IsValid())
			{
				return;
			}

			FDeferredLightVS::FPermutationDomain PermutationVectorVS;
			PermutationVectorVS.Set<FDeferredLightVS::FRadialLight>(true);
			TShaderMapRef<FDeferredLightVS> VertexShader(GetGlobalShaderMap(ShaderPlatform), PermutationVectorVS);
			if (!VertexShader.IsValid())
			{
				return;
			}

			if (IsPSOShaderPreloadingEnabled())
			{
				FPSOPrecacheData Data;
				Data.Type = FPSOPrecacheData::EType::Graphics;
				Data.bRequired = true;
				Data.ShaderPreloadData.Shaders.Emplace(MoveTemp(VertexShader));
				Data.ShaderPreloadData.Shaders.Emplace(MoveTemp(PixelShader));
#if PSO_PRECACHING_VALIDATE
				Data.PSOCollectorIndex = PSOCollectorIndex;
				Data.VertexFactoryType = nullptr;
#endif
				PSOInitializers.Emplace(MoveTemp(Data));
				return;
			}

			const bool bRequired = false;
			FRHIPixelShader* RHIPixelShader = PixelShader.GetPixelShader(bRequired);
			if (RHIPixelShader == nullptr)
			{
				return;
			}
			FRHIVertexShader* RHIVertexShader = VertexShader.GetVertexShader(bRequired);
			if (RHIVertexShader == nullptr)
			{
				return;
			}

			FGraphicsPipelineStateInitializer GraphicsPSOInit;
			GraphicsPSOInit.RasterizerState = TStaticRasterizerState<>::GetRHI();
			GraphicsPSOInit.BlendState = TStaticBlendState<CW_RGB, BO_Add, BF_One, BF_One, BO_Add, BF_One, BF_One>::GetRHI();
			SetLocalLightRasterizerAndDepthState(GraphicsPSOInit, bReverseCulling, bCameraInsideLightGeometry, LightingChannel);

			GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GFilterVertexDeclaration.VertexDeclarationRHI;
			GraphicsPSOInit.BoundShaderState.VertexShaderRHI = RHIVertexShader;
			GraphicsPSOInit.BoundShaderState.PixelShaderRHI = RHIPixelShader;
			GraphicsPSOInit.PrimitiveType = PT_TriangleList;

			FGraphicsPipelineRenderTargetsInfo RenderTargetsInfo;
			RenderTargetsInfo.NumSamples = 1;
			if (MobileAllowFramebufferFetch(ShaderPlatform))
			{
				SetupGBufferRenderTargetInfo(SceneTexturesConfig, RenderTargetsInfo, false /*bSetupDepthStencil*/);
			}
			else
			{
				AddRenderTargetInfo(SceneTexturesConfig.ColorFormat, SceneTexturesConfig.ColorCreateFlags, RenderTargetsInfo);
			}
			
			SetupDepthStencilInfo(PF_DepthStencil, SceneTexturesConfig.DepthCreateFlags, ERenderTargetLoadAction::ELoad,
				ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthRead_StencilWrite, RenderTargetsInfo);

			GraphicsPSOInit.StatePrecachePSOHash = RHIComputeStatePrecachePSOHash(GraphicsPSOInit);
			ApplyTargetsInfo(GraphicsPSOInit, RenderTargetsInfo);

			GraphicsPSOInit.SubpassIndex = 0;
			GraphicsPSOInit.SubpassHint = ESubpassHint::None;
			if (MobileAllowFramebufferFetch(ShaderPlatform))
			{
				GraphicsPSOInit.SubpassIndex = 2;
				GraphicsPSOInit.SubpassHint = ESubpassHint::DeferredShadingSubpass;
			}

			FPSOPrecacheData PSOPrecacheData;
			PSOPrecacheData.bRequired = true;
			PSOPrecacheData.Type = FPSOPrecacheData::EType::Graphics;
			PSOPrecacheData.GraphicsPSOInitializer = GraphicsPSOInit;
#if PSO_PRECACHING_VALIDATE
			PSOPrecacheData.PSOCollectorIndex = PSOCollectorIndex;
			PSOPrecacheData.VertexFactoryType = nullptr;
#endif // PSO_PRECACHING_VALIDATE

			PSOInitializers.Add(MoveTemp(PSOPrecacheData));
		};

	bool bAllowCapsuleLights = (CVarMobileAllowCapsuleLights.GetValueOnAnyThread() != 0);

	auto AddPSOInitializers = [&]()
	{
		for (int32 ClipPlanes = 0; ClipPlanes < 2; ++ClipPlanes)
		{
			const bool bClipPlanes = (ClipPlanes != 0);

			// int32 PassIndex, uint8 LightType, bool bUseIESTexture, bool bCameraInsideLightGeometry, bool bCapsuleLight, bool bClipPlanes, bool bShouldCastShadow, bool bSimpleShading
			AddPSOInitializer(0, LIGHT_TYPE_POINT, false, false, false, bClipPlanes, false, false);
			AddPSOInitializer(1, LIGHT_TYPE_POINT, false, false, false, bClipPlanes, false, false);
			AddPSOInitializer(0, LIGHT_TYPE_POINT, true, false, false, bClipPlanes, false, false);
			AddPSOInitializer(1, LIGHT_TYPE_POINT, true, false, false, bClipPlanes, false, false);
			AddPSOInitializer(0, LIGHT_TYPE_POINT, true, true, false, bClipPlanes, false, false);
			AddPSOInitializer(1, LIGHT_TYPE_POINT, true, true, false, bClipPlanes, false, false);
			AddPSOInitializer(0, LIGHT_TYPE_SPOT, false, false, false, bClipPlanes, false, false);
			AddPSOInitializer(1, LIGHT_TYPE_SPOT, false, false, false, bClipPlanes, false, false);

			// Simplified shadowed lights (Medium quality) only use the default-lit pass.
			// TryGetShaders drops these silently on platforms where the shadowed permutation does not exist.
			// They drop the light function, so they have no light function atlas variant.
			if (!bLightFunctionAtlas)
			{
				for (int32 ShadowFilter = 0; ShadowFilter < 2; ++ShadowFilter)
				{
					bHighQualityShadowFilter = (ShadowFilter != 0);
					AddPSOInitializer(0, LIGHT_TYPE_POINT, false, false, false, bClipPlanes, true, true);
					AddPSOInitializer(0, LIGHT_TYPE_SPOT, false, false, false, bClipPlanes, true, true);
				}
				bHighQualityShadowFilter = false;
			}

			if (bAllowCapsuleLights)
			{
				AddPSOInitializer(0, LIGHT_TYPE_POINT, false, false, true, bClipPlanes, false, false);
				AddPSOInitializer(1, LIGHT_TYPE_POINT, false, false, true, bClipPlanes, false, false);
				AddPSOInitializer(0, LIGHT_TYPE_POINT, false, true, true, bClipPlanes, false, false);
				AddPSOInitializer(1, LIGHT_TYPE_POINT, false, true, true, bClipPlanes, false, false);

				AddPSOInitializer(0, LIGHT_TYPE_SPOT, false, false, true, bClipPlanes, false, false);
				AddPSOInitializer(1, LIGHT_TYPE_SPOT, false, false, true, bClipPlanes, false, false);
			}
		}
	};

	AddPSOInitializers();
	if (Material.IsDefaultMaterial())
	{
		bLightFunctionAtlas = true;
		AddPSOInitializers();
	}
}

IPSOCollector* CreateDeferredMobileLightMaterialPSOCollector(ERHIFeatureLevel::Type FeatureLevel)
{
	return new FDeferredMobileLightMaterialPSOCollector(FeatureLevel);
}
FRegisterPSOCollectorCreateFunction RegisterDeferredMobileLightMaterialPSOCollector(&CreateDeferredMobileLightMaterialPSOCollector, EShadingPath::Mobile, DeferredMobileLightMaterialPSOCollectorName);
