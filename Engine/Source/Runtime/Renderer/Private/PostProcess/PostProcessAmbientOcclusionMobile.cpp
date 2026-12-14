// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	PostProcessAmbientOcclusionMobile.cpp
=============================================================================*/

#include "PostProcess/PostProcessAmbientOcclusionMobile.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "CompositionLighting/PostProcessAmbientOcclusion.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "ShaderParameterStruct.h"
#include "SceneRendering.h"
#include "RenderTargetPool.h"
#include "PostProcess/SceneFilterRendering.h"
#include "PostProcess/SceneRenderTargets.h"
#include "SystemTextures.h"
#include "ScreenPass.h"
#include "ScenePrivate.h"
#include "ReflectionEnvironmentSceneExtension.h"
#include "SceneTextureParameters.h"
#include "SceneRenderTargetParameters.h"

static TAutoConsoleVariable<int32> CVarMobileAmbientOcclusion(
	TEXT("r.Mobile.AmbientOcclusion"),
	0,
	TEXT("Caution: Affects only mobile Forward shading. An extra sampler will be occupied in mobile base pass pixel shader after enable the mobile ambient occlusion.\n")
	TEXT("0: Disable Ambient Occlusion on mobile platform. [default]\n")
	TEXT("1: Enable Ambient Occlusion on mobile platform.\n"),
	ECVF_ReadOnly | ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarMobileSSAOHalfResolution(
	TEXT("r.Mobile.SSAOHalfResolution"),
	0,
	TEXT("Whether to calculate SSAO at half resolution.\n")
	TEXT("0: Disabled.\n")
	TEXT("1: Half Resolution with bilinear upsample\n")
	TEXT("2: Half Resolution with 4 tap bilateral upsample\n")
	TEXT("3: Half Resolution with 9 tap bilateral upsample\n")
	TEXT("4: Same as 2 with raw depth in G32R32F instead of packed in B8G8R8A8 (no depth pack/unpack ALU, +4 bytes per half-res pixel). Pixel shader path, compute falls back to 2.\n"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarMobileSSAOShadingModelExcludeMask(
	TEXT("r.Mobile.SSAOShadingModelsExcludeMask"),
	0,
	TEXT("ShadingModels mask that determines which pixels are excluded from SSAO computation.\n"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

// --------------------------------------------------------------------------------------------------------------------
DECLARE_GPU_STAT_NAMED(MobileSSAO, TEXT("SSAO"));

static FRDGTextureRef CreateMobileScreenSpaceAOTexture(FRDGBuilder& GraphBuilder, const FSceneTexturesConfig& Config)
{
	EPixelFormat Format = PF_R8;
	// Mobile GTAO writes from a pixel shader, so it needs no UAV, which would rule out framebuffer compression on some GPUs
	const bool bComputeShader = MobileAmbientOcclusionUsesCompute();

	// G8 isn't supported as UAV on Android OpenGLES, fall back to RGBA8 for compute shader usage.
	if (bComputeShader && IsOpenGLPlatform(Config.ShaderPlatform))
	{
		Format = PF_R8G8B8A8;
	}
	ETextureCreateFlags TextureCreateFlags = TexCreate_ShaderResource | TexCreate_RenderTargetable;
	if (bComputeShader)
	{
		TextureCreateFlags |= TexCreate_UAV;
	}
	if (UE::PixelFormat::HasCapabilities(Format, EPixelFormatCapabilities::LossyCompressible))
	{
		TextureCreateFlags |= TexCreate_LossyCompressionLowBitrate;
	}
	return GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Config.Extent, Format, FClearValueBinding::Black, TextureCreateFlags), TEXT("ScreenSpaceAO"));
}

bool RequiresMobileAmbientOcclusionPass(FScene* Scene, const FViewInfo& View)
{
	int32 CVarLevel = FSSAOHelper::GetNumAmbientOcclusionLevels();
	return CVarLevel > 0
		&& View.FinalPostProcessSettings.AmbientOcclusionIntensity > 0
		&& (View.FinalPostProcessSettings.AmbientOcclusionStaticFraction >= 1 / 100.0f || (Scene && Scene->GetExtension<FReflectionEnvironmentSceneExtension>().GetSkyLight() && View.Family->EngineShowFlags.As<FLightingShowFlags>().SkyLighting))
		&& View.Family->EngineShowFlags.As<FLightingShowFlags>().Lighting
		&& !View.bIsReflectionCapture
		&& !View.bIsPlanarReflection
		&& !View.Family->EngineShowFlags.As<FEditorShowFlags>().HitProxies
		&& !View.Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLightCulling
		&& !View.Family->UseDebugViewPS();
}

bool MobileAmbientOcclusionUsesCompute()
{
	return FSSAOHelper::IsAmbientOcclusionCompute() && !IsMobileGTAOEnabled();
}

bool DoesMobileAmbientOcclusionRequireHZB(FScene* Scene, TConstArrayView<FViewInfo> Views)
{
	if (!RequiresMobileAmbientOcclusionPass(Scene, Views[0]))
	{
		return false;
	}
	if (!IsMobileGTAOEnabled())
	{
		return true;
	}
	for (const FViewInfo& View : Views)
	{
		if (!IsMobileGTAOViewSupported(View))
		{
			return true;
		}
	}
	return false;
}

// --------------------------------------------------------------------------------------------------------------------
void FMobileSceneRenderer::InitAmbientOcclusionSettings()
{
	ViewSSAOSettings.Reset();

	if (!RequiresMobileAmbientOcclusionPass(Scene, Views[0]))
	{
		return;
	}

	const int32 HalfResolutionSetting = CVarMobileSSAOHalfResolution.GetValueOnRenderThread();
	const bool bMobileGTAO = IsMobileGTAOEnabled();

	for (const FViewInfo& View : Views)
	{
		const uint32 Levels = HalfResolutionSetting ? 1 : FSSAOHelper::ComputeAmbientOcclusionPassCount(View);
		FSSAOSettings Settings = GetSSAOSettings(View, Levels);
		if (bMobileGTAO)
		{
			// SSAO only renders the views GTAO can't, into the GTAO target, which has no UAV; pixel shaders for every SSAO pass
			Settings.DownscaleType = ESSAOType::EPS;
			Settings.FullscreenType = ESSAOType::EPS;
		}

		// In case TAA is not active and we do not do half-res upsampling, do a smoothing pass to hide a sampling pattern
		Settings.bNeedSmoothingPass = (Views.Num() == 1) && (!IsTemporalAccumulationBasedMethod(View.AntiAliasingMethod) && HalfResolutionSetting == 0);
		// Setting 4 is setting 2 with float depth: 4 tap point sampled, so no fp32 filtering and no depth blending before the bilateral weights.
		// Pixel shader only, compute falls back to 2.
		Settings.HalfResolution = (HalfResolutionSetting == 4 && Settings.FullscreenType != ESSAOType::EPS) ? 2 : HalfResolutionSetting;
		if (Settings.FullscreenType == ESSAOType::EPS
			&& IsMobileDeferredShadingEnabled(View.GetShaderPlatform())
			&& MobileUsesGBufferCustomData(View.GetShaderPlatform()))
		{
			Settings.ShadingModelsExcludeMask = CVarMobileSSAOShadingModelExcludeMask.GetValueOnRenderThread();
		}

		ViewSSAOSettings.Add(Settings);
	}
}

FRDGTextureRef FMobileSceneRenderer::RenderAmbientOcclusion(FRDGBuilder& GraphBuilder, const FSceneTextures& SceneTextures, EGBufferAccess GBufferAccess)
{
	if (ViewSSAOSettings.IsEmpty())
	{
		return nullptr;
	}
	check(ViewSSAOSettings.Num() == Views.Num());

	RDG_EVENT_SCOPE_STAT(GraphBuilder, MobileSSAO, "MobileSSAO");
	const bool bMobileGTAO = IsMobileGTAOEnabled();
	FRDGTextureRef AmbientOcclusionTexture = CreateMobileScreenSpaceAOTexture(GraphBuilder, SceneTextures.Config);
	FScreenPassTexture Output;

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		FViewInfo& View = Views[ViewIndex];
		View.BeginRenderView();
		const FScreenPassRenderTarget FinalTarget = FScreenPassRenderTarget(AmbientOcclusionTexture, View.ViewRect, (ViewIndex == 0 ? ERenderTargetLoadAction::ENoAction : ERenderTargetLoadAction::ELoad));
		if (bMobileGTAO && IsMobileGTAOViewSupported(View))
		{
			AddMobileGTAOPasses(GraphBuilder, *Scene, View, SceneTextures, FinalTarget);
			Output = FinalTarget;
		}
		else
		{
			FSSAOInputs Inputs = GetSSAOInputs(GraphBuilder, View, SceneTextures, GBufferAccess);
			Inputs.Settings = ViewSSAOSettings[ViewIndex];
			Inputs.Output = FinalTarget;

			Output = AddSSAOPasses(GraphBuilder, Inputs).AmbientOcclusion;
		}
	}

	return Output.Texture;
}
