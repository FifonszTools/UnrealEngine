// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Lumen/LumenSceneCardCapture.h"
#include "Lumen/LumenSceneExtension.h"
#include "RenderGraphFwd.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"

class FGlobalShaderMap;
class FInstanceCullingManager;
class FLumenCardUpdateContext;
class FLumenMeshSDFGridParameters;
class FLumenPTFrameTemporaries;
class FLumenScreenSpaceBentNormalParameters;
class FLumenUpsampleParameters;
class FRayTracingShaderBindingData;
class FSSDSignalTextures;
class FSceneRenderer;
class FViewInfo;
class IVisibilityTaskData;
struct FAsyncLumenIndirectLightingOutputs;
struct FDynamicShadowsTaskData;
struct FFrontLayerTranslucencyData;
struct FLumenDirectLightingTaskData;
struct FLumenReflectionsConfig;
struct FLumenSceneFrameTemporaries;
struct FMinimalSceneTextures;
struct FPreviousViewInfo;
struct FSceneTextures;
struct FTranslucencyPassResourcesMap;
enum class ELumenReflectionPass;

namespace LumenRadianceCache
{
	class FRadianceCacheInterpolationParameters;
}

namespace LumenRadiosity
{
	struct FFrameTemporaries;
}

/** Lumen rendering of one scene renderer. Created for every deferred renderer, since Lumen also does work while it is off for the views (surface cache release, hit proxy visualization), and for mobile renderers on platforms that support Lumen GI. */
class FLumenSceneRenderer final : public ISceneExtensionRenderer
{
	DECLARE_SCENE_EXTENSION_RENDERER(FLumenSceneRenderer, FLumenSceneExtension);

public:
	explicit FLumenSceneRenderer(FSceneRenderer& InSceneRenderer);

	void RenderWorldCache(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& LumenFrameTemporaries);

	void RenderPTDirectLighting(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		const TSharedPtr<FLumenPTFrameTemporaries>& LumenPTFrameTemporaries);

	void ComputeTranslucencyGIVolume(
		FRDGBuilder& GraphBuilder,
		FViewInfo& View,
		int32 ViewIndex,
		const FSceneTextures& SceneTextures,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		LumenRadianceCache::FRadianceCacheInterpolationParameters& RadianceCacheParameters,
		ERDGPassFlags ComputePassFlags);

	bool RenderRayTracedTranslucency(
		FRDGBuilder& GraphBuilder,
		FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		const FFrontLayerTranslucencyData& FrontLayerTranslucencyData,
		bool bCompositeBackToSceneColor,
		FTranslucencyPassResourcesMap& OutTranslucencyResourceMap);

	void RenderFrontLayerTranslucencyReflections(
		FRDGBuilder& GraphBuilder,
		FViewInfo& View,
		int32 ViewIndex,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& LumenFrameTemporaries, 
		const FFrontLayerTranslucencyData& FrontLayerTranslucencyData);

	bool IsFrontLayerTranslucencyEnabled(const FViewInfo& View, const FLumenSceneFrameTemporaries& FrameTemporaries) const;

	FRDGTextureRef RenderReflections(
		FRDGBuilder& GraphBuilder,
		const FViewInfo& View,
		int32 ViewIndex,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		const class FLumenMeshSDFGridParameters& MeshSDFGridParameters,
		const LumenRadianceCache::FRadianceCacheInterpolationParameters& RadianceCacheParameters,
		ELumenReflectionPass ReflectionPass,
		const FLumenReflectionsConfig& ReflectionsConfig,
		ERDGPassFlags ComputePassFlags);

	/** Dispatch async Lumen work if possible. */
	void DispatchAsyncIndirectLightingWork(
		FRDGBuilder& GraphBuilder,
		FSceneTextures& SceneTextures,
		FInstanceCullingManager& InstanceCullingManager,
		FLumenSceneFrameTemporaries& LumenFrameTemporaries,
		const TSharedPtr<FLumenPTFrameTemporaries>& LumenPTFrameTemporaries,
		FDynamicShadowsTaskData* DynamicShadowsTaskData,
		FRDGTextureRef LightingChannelsTexture,
		FAsyncLumenIndirectLightingOutputs& Outputs);

	FSSDSignalTextures RenderFinalGather(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		FRDGTextureRef LightingChannelsTexture,
		FViewInfo& View,
		int32 ViewIndex,
		FPreviousViewInfo* PreviousViewInfos,
		class FLumenMeshSDFGridParameters& MeshSDFGridParameters,
		LumenRadianceCache::FRadianceCacheInterpolationParameters& RadianceCacheParameters,
		class FLumenScreenSpaceBentNormalParameters& ScreenSpaceBentNormalParameters,
		class FLumenUpsampleParameters& UpsampleParameters,
		ERDGPassFlags ComputePassFlags);

	void MarkRadianceCacheForTranslucencyReflections(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries);

	void BeginGatherLights(const FLumenSceneFrameTemporaries& FrameTemporaries, FLumenDirectLightingTaskData*& TaskData, IVisibilityTaskData* VisibilityTaskData, UE::Tasks::FTask UpdateLightFunctionAtlasTask);

	void RenderSurfaceCacheLighting(FRDGBuilder& GraphBuilder, const FLumenSceneFrameTemporaries& FrameTemporaries, const FLumenDirectLightingTaskData* DirectLightingTaskData);

	void BeginUpdateSurfaceCacheTasks(FRDGBuilder& GraphBuilder, FLumenSceneFrameTemporaries& FrameTemporaries);

	void UpdateSurfaceCache(FRDGBuilder& GraphBuilder, FLumenSceneFrameTemporaries& FrameTemporaries);

	/** Mark time line for gathering Lumen virtual surface cache feedback. */
	void BeginGatheringSurfaceCacheFeedback(FRDGBuilder& GraphBuilder, const FViewInfo& View, FLumenSceneFrameTemporaries& FrameTemporaries);

	void FinishGatheringSurfaceCacheFeedback(FRDGBuilder& GraphBuilder, const FViewInfo& View, FLumenSceneFrameTemporaries& FrameTemporaries, const FMinimalSceneTextures& SceneTextures);

	void RenderMiscVisualizations(FRDGBuilder& GraphBuilder, const FMinimalSceneTextures& SceneTextures, const FLumenSceneFrameTemporaries& FrameTemporaries);

	void DrawSurfaceCachePDIVisualization(const FLumenSceneFrameTemporaries* FrameTemporaries);

#if RHI_RAYTRACING
	FRDGBufferRef SetupHardwareRayTracingHitGroupBuffer(FRDGBuilder& GraphBuilder, TConstArrayView<FRayTracingShaderBindingData> VisibleRayTracingShaderBindings);
#endif

private:
	void RenderRadianceCacheVisualization(FRDGBuilder& GraphBuilder, const FMinimalSceneTextures& SceneTextures, const FLumenSceneFrameTemporaries& FrameTemporaries);

	void RenderRadiosityProbeVisualization(FRDGBuilder& GraphBuilder, const FMinimalSceneTextures& SceneTextures, const FLumenSceneFrameTemporaries& FrameTemporaries);

	void ClearSurfaceCacheAtlas(
		FRDGBuilder& GraphBuilder,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		const FGlobalShaderMap* GlobalShaderMap);

	void UpdateSurfaceCacheAtlas(
		FRDGBuilder& GraphBuilder,
		const FViewInfo& View,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		const TArray<FCardPageRenderData, SceneRenderingAllocator>& CardPagesToRender,
		FRDGBufferSRVRef CardCaptureRectBufferSRV,
		const struct FCardCaptureAtlas& CardCaptureAtlas,
		const struct FResampledCardCaptureAtlas& ResampledCardCaptureAtlas);

	void RenderSurfaceCacheDirectLighting(
		FRDGBuilder& GraphBuilder,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		const FLumenDirectLightingTaskData* DirectLightingTaskData,
		const FLumenCardUpdateContext& CardUpdateContext,
		ERDGPassFlags ComputePassFlags);

	void RenderSurfaceCacheRadiosity(
		FRDGBuilder& GraphBuilder,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		const LumenRadiosity::FFrameTemporaries& RadiosityFrameTemporaries,
		const FLumenCardUpdateContext& CardUpdateContext,
		ERDGPassFlags ComputePassFlags);

	FSSDSignalTextures RenderScreenProbeGather(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		FRDGTextureRef LightingChannelsTexture,
		FViewInfo& View,
		int32 ViewIndex,
		FPreviousViewInfo* PreviousViewInfos,
		class FLumenMeshSDFGridParameters& MeshSDFGridParameters,
		LumenRadianceCache::FRadianceCacheInterpolationParameters& RadianceCacheParameters,
		class FLumenScreenSpaceBentNormalParameters& ScreenBentNormalParameters,
		LumenRadianceCache::FRadianceCacheInterpolationParameters& TranslucencyVolumeRadianceCacheParameters,
		ERDGPassFlags ComputePassFlags);

	FSSDSignalTextures RenderReSTIRGather(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		FRDGTextureRef LightingChannelsTexture,
		FViewInfo& View,
		int32 ViewIndex,
		FPreviousViewInfo* PreviousViewInfos,
		ERDGPassFlags ComputePassFlags,
		FLumenScreenSpaceBentNormalParameters& ScreenSpaceBentNormalParameters);

	FSSDSignalTextures RenderIrradianceFieldGather(
		FRDGBuilder& GraphBuilder,
		const FSceneTextures& SceneTextures,
		const FLumenSceneFrameTemporaries& FrameTemporaries,
		FRDGTextureRef LightingChannelsTexture,
		FViewInfo& View,
		int32 ViewIndex,
		FLumenScreenSpaceBentNormalParameters& ScreenSpaceBentNormalParameters,
		class FLumenUpsampleParameters& UpsampleParameters,
		LumenRadianceCache::FRadianceCacheInterpolationParameters& TranslucencyVolumeRadianceCacheParameters,
		ERDGPassFlags ComputePassFlags);

	void RenderRayTracedTranslucencyView(
		FRDGBuilder& GraphBuilder,
		FViewInfo& View,
		int32 ViewIndex,
		FSceneTextures& SceneTextures,
		FLumenSceneFrameTemporaries& FrameTemporaries,
		const FFrontLayerTranslucencyData& FrontLayerTranslucencyData,
		bool bCompositeBackToSceneColor,
		FRDGTextureRef& InOutFinalRadiance,
		FRDGTextureRef& InOutBackgroundVisibility);

	FSceneRenderer& SceneRenderer;

	/** Card capture state of this frame's Lumen scene update, read by the lighting and gather passes. */
	FLumenCardRenderer LumenCardRenderer;
};
