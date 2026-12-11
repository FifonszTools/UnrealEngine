// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ScenePrivate.h"
#include "RenderUtils.h"
#include "PipelineStateCache.h"
#include "ShaderParameterStruct.h"
#include "PixelShaderUtils.h"
#include "SceneTextureParameters.h"
#include "IndirectLightRendering.h"
#include "LumenRadianceCache.h"
#include "LumenScreenProbeGather.h"
#include "LumenShortRangeAO.h"
#include "Lumen/LumenSceneRenderer.h"

#if RHI_RAYTRACING

#include "RayTracing/RaytracingOptions.h"
#include "RayTracing/RayTracingMaterialHitShaders.h"
#include "RayTracing/RayTracingSceneExtension.h"
#include "Nanite/NaniteRayTracing.h"

#endif // RHI_RAYTRACING

static TAutoConsoleVariable<int32> CVarLumenShortRangeAOHardwareRayTracing(
	TEXT("r.Lumen.ScreenProbeGather.ShortRangeAO.HardwareRayTracing"),
	0,
	TEXT("0. Screen space tracing for the full resolution Bent Normal (directional occlusion).")
	TEXT("1. Enable hardware ray tracing of the full resolution Bent Normal (directional occlusion). (Default)\n"),
	ECVF_Scalability | ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<float> CVarLumenShortRangeAOHardwareRayTracingNormalBias(
	TEXT("r.Lumen.ScreenProbeGather.ShortRangeAO.HardwareRayTracing.NormalBias"),
	.1f,
	TEXT("Bias for HWRT Bent Normal to avoid self intersection"),
	ECVF_Scalability | ECVF_RenderThreadSafe
);

namespace Lumen
{
	// If Substrate is enabled with multiple closure evaluation, it requires indirect ray dispatch
	bool UseHardwareRayTracedShortRangeAO(const FSceneViewFamily& ViewFamily)
	{
#if RHI_RAYTRACING
		return Lumen::UseHardwareRayTracing(ViewFamily)
			&& CanUseRayTracingShaders(ViewFamily.GetShaderPlatform())
			&& (CVarLumenShortRangeAOHardwareRayTracing.GetValueOnAnyThread() != 0)
			&& (!Lumen::SupportsMultipleClosureEvaluation(ViewFamily.GetShaderPlatform()) || GRHISupportsRayTracingDispatchIndirect);
#else
		return false;
#endif
	}
}

#if RHI_RAYTRACING

class FLumenShortRangeAOHardwareRayTracing : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FLumenShortRangeAOHardwareRayTracing)
	SHADER_USE_ROOT_PARAMETER_STRUCT(FLumenShortRangeAOHardwareRayTracing, FGlobalShader)

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float4>, RWScreenBentNormal)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<float>, RWShortRangeAO)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTexturesStruct)
		SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureParameters, SceneTextures)
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, ViewUniformBuffer)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, DownsampledSceneDepth)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<UNORM float3>, DownsampledWorldNormal)
		SHADER_PARAMETER_RDG_BUFFER_SRV(RaytracingAccelerationStructure, TLAS)
		SHADER_PARAMETER_STRUCT_REF(FBlueNoise, BlueNoise)
		SHADER_PARAMETER(uint32, ScreenProbeGatherStateFrameIndex)
		SHADER_PARAMETER(FIntPoint, ShortRangeAOViewMin)
		SHADER_PARAMETER(FIntPoint, ShortRangeAOViewSize)
		SHADER_PARAMETER(uint32, NumRays)
		SHADER_PARAMETER(float, NormalBias)
		SHADER_PARAMETER(float, MaxScreenTraceFraction)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FNaniteRayTracingUniformParameters, NaniteRayTracing)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FVirtualVoxelParameters, HairStrandsVoxel)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSubstrateGlobalUniformParameters, Substrate)
		RDG_BUFFER_ACCESS(TileIndirectBuffer, ERHIAccess::IndirectArgs)
	END_SHADER_PARAMETER_STRUCT()

	class FHairStrandsVoxel : SHADER_PERMUTATION_BOOL("USE_HAIRSTRANDS_VOXEL");
	class FOutputBentNormal : SHADER_PERMUTATION_BOOL("OUTPUT_BENT_NORMAL");
	class FDownsampleFactor : SHADER_PERMUTATION_RANGE_INT("DOWNSAMPLE_FACTOR", 1, 2);
	class FOverflowTile : SHADER_PERMUTATION_BOOL("PERMUTATION_OVERFLOW_TILE");
	using FPermutationDomain = TShaderPermutationDomain<FHairStrandsVoxel, FOutputBentNormal, FDownsampleFactor, FOverflowTile>;

	static FPermutationDomain RemapPermutation(FPermutationDomain PermutationVector)
	{
		if (!Substrate::IsSubstrateEnabled() && PermutationVector.Get<FOverflowTile>())
		{
			PermutationVector.Set<FOverflowTile>(false);
		}
		return PermutationVector;
	}

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		FPermutationDomain PermutationVector(Parameters.PermutationId);
		if (RemapPermutation(PermutationVector) != PermutationVector)
		{
			return false;
		}

		return ShouldCompileRayTracingShadersForProject(Parameters.Platform) && DoesPlatformSupportLumenGI(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);

		OutEnvironment.SetDefine(TEXT("UE_RAY_TRACING_DYNAMIC_CLOSEST_HIT_SHADER"), 0);
		OutEnvironment.SetDefine(TEXT("UE_RAY_TRACING_DYNAMIC_ANY_HIT_SHADER"), 1);
		OutEnvironment.SetDefine(TEXT("UE_RAY_TRACING_DYNAMIC_MISS_SHADER"), 0);
		OutEnvironment.SetDefine(TEXT("UE_RAY_TRACING_COHERENT_RAYS"), 1);
		OutEnvironment.SetDefine(TEXT("RAY_TRACING_RAYGEN_THREAD_GROUP_TILE_2D"), 1);
	}

	static ERayTracingPayloadType GetRayTracingPayloadType(const int32 PermutationId)
	{
		return ERayTracingPayloadType::RayTracingMaterial;
	}

	static const FShaderBindingLayout* GetShaderBindingLayout(const FShaderPermutationParameters& Parameters) 
	{
		return RayTracing::GetShaderBindingLayout(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FLumenShortRangeAOHardwareRayTracing, "/Engine/Private/Lumen/LumenShortRangeAOHardwareRayTracing.usf", "LumenShortRangeAOHardwareRayTracing", SF_RayGen);

void LumenShortRangeAO::PrepareHardwareRayTracing(const FViewInfo& View, TArray<FRHIRayTracingShader*>& OutRayGenShaders)
{
	if (Lumen::UseHardwareRayTracedShortRangeAO(*View.Family))
	{
		const int32 OverflowTileCount = Lumen::SupportsMultipleClosureEvaluation(View.GetShaderPlatform()) ? 2 : 1;
		for (int32 OverflowTile = 0; OverflowTile < OverflowTileCount; OverflowTile++)
		for (int32 HairOcclusion = 0; HairOcclusion < 2; HairOcclusion++)
		{
			FLumenShortRangeAOHardwareRayTracing::FPermutationDomain PermutationVector;
			PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FOutputBentNormal>(LumenShortRangeAO::UseBentNormal());
			PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FHairStrandsVoxel>(HairOcclusion == 0);
			PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FDownsampleFactor>(LumenShortRangeAO::GetDownsampleFactor());
			PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FOverflowTile>(OverflowTile > 0);
			TShaderRef<FLumenShortRangeAOHardwareRayTracing> RayGenerationShader = View.ShaderMap->GetShader<FLumenShortRangeAOHardwareRayTracing>(PermutationVector);
			OutRayGenShaders.Add(RayGenerationShader.GetRayTracingShader());
		}
	}
}

#endif // RHI_RAYTRACING

void RenderHardwareRayTracingShortRangeAO(
	FRDGBuilder& GraphBuilder,
	const FScene* Scene,
	const FSceneTextures& SceneTextures,
	const FSceneTextureParameters& SceneTextureParameters,
	const FLumenSceneFrameTemporaries& FrameTemporaries,
	const FLumenScreenSpaceBentNormalParameters& BentNormalParameters,
	const FBlueNoise& BlueNoise,
	float MaxScreenTraceFraction,
	const FViewInfo& View,
	FRDGTextureRef ShortRangeAO,
	uint32 NumPixelRays)
#if RHI_RAYTRACING
{
	extern int32 GLumenShortRangeAOHairStrandsVoxelTrace;
	const int32 DownsampleFactor = LumenShortRangeAO::GetDownsampleFactor();
	const bool bNeedTraceHairVoxel = HairStrands::HasViewHairStrandsVoxelData(View) && GLumenShortRangeAOHairStrandsVoxelTrace > 0;
	const FRayTracingScene& RayTracingScene = Scene->RayTracingScene;
	const FRayTracingShaderBindingTable& RayTracingSBT = Scene->GetExtension<FRayTracingSceneExtension>().RayTracingSBT;
	const EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
	const FShaderBindingLayout* ShaderBindingLayout = RayTracing::GetShaderBindingLayout(ShaderPlatform);
	const uint32 MaxPayloadSizeInBytes = GetRayTracingPayloadTypeMaxSize(ERayTracingPayloadType::RayTracingMaterial, ShaderPlatform);
	const bool bAllowOpacityMicromaps = AreOpacityMicromapsEnabled();
	FRHIRayTracingShader* DefaultOpaqueShader = GetRayTracingDefaultOpaqueShader(View.ShaderMap);
	FRHIRayTracingShader* DefaultMissShader = GetRayTracingDefaultMissShader(View.ShaderMap);
	const uint32 IndirectArgsOffset = Substrate::GetClosureTileRaytracingIndirectArgsOffset(DownsampleFactor);
	FRHIUniformBuffer* LumenHardwareRayTracingUniformBuffer = View.LumenHardwareRayTracingUniformBuffer.GetReference();

	auto ShortAORTPass = [&](bool bOverflow)
	{
		FLumenShortRangeAOHardwareRayTracing::FParameters* PassParameters = GraphBuilder.AllocParameters<FLumenShortRangeAOHardwareRayTracing::FParameters>();
		PassParameters->RWShortRangeAO = GraphBuilder.CreateUAV(ShortRangeAO);
		PassParameters->DownsampledSceneDepth = FrameTemporaries.StochasticLighting.DownsampledSceneDepth2x2.GetRenderTarget();
		PassParameters->DownsampledWorldNormal = FrameTemporaries.StochasticLighting.DownsampledWorldNormal2x2.GetRenderTarget();
		PassParameters->TLAS = View.GetRayTracingSceneLayerViewChecked(ERayTracingSceneLayer::Base);
		PassParameters->ViewUniformBuffer = View.ViewUniformBuffer;
		PassParameters->SceneTexturesStruct = SceneTextures.UniformBuffer;
		PassParameters->SceneTextures = SceneTextureParameters;
		PassParameters->Scene = GetSceneUniformBufferRef(GraphBuilder, View);
		PassParameters->NaniteRayTracing = Nanite::GetRayTracingUniformBuffer(GraphBuilder);
		PassParameters->BlueNoise = CreateUniformBufferImmediate(BlueNoise, EUniformBufferUsage::UniformBuffer_SingleDraw);
		PassParameters->ScreenProbeGatherStateFrameIndex = LumenScreenProbeGather::GetStateFrameIndex(View.ViewState);
		PassParameters->ShortRangeAOViewMin = BentNormalParameters.ShortRangeAOViewMin;
		PassParameters->ShortRangeAOViewSize = BentNormalParameters.ShortRangeAOViewSize;
		PassParameters->MaxScreenTraceFraction = MaxScreenTraceFraction;
		PassParameters->NumRays = NumPixelRays;
		PassParameters->NormalBias = CVarLumenShortRangeAOHardwareRayTracingNormalBias.GetValueOnRenderThread();
		PassParameters->Substrate = Substrate::BindSubstrateGlobalUniformParameters(View);

		if (bNeedTraceHairVoxel)
		{
			PassParameters->HairStrandsVoxel = HairStrands::BindHairStrandsVoxelUniformParameters(View);
		}

		if (bOverflow)
		{
			PassParameters->TileIndirectBuffer = View.SubstrateViewData.ClosureTileRaytracingIndirectBuffer;
		}

		FLumenShortRangeAOHardwareRayTracing::FPermutationDomain PermutationVector;
		PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FHairStrandsVoxel>(bNeedTraceHairVoxel);
		PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FOutputBentNormal>(LumenShortRangeAO::UseBentNormal());
		PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FDownsampleFactor>(DownsampleFactor);
		PermutationVector.Set<FLumenShortRangeAOHardwareRayTracing::FOverflowTile>(bOverflow);
		PermutationVector = FLumenShortRangeAOHardwareRayTracing::RemapPermutation(PermutationVector);
		TShaderMapRef<FLumenShortRangeAOHardwareRayTracing> RayGenerationShader(View.ShaderMap, PermutationVector);

		ClearUnusedGraphResources(RayGenerationShader, PassParameters);

		FIntPoint Resolution(View.ViewRect.Width(), View.ViewRect.Height());
		if (DownsampleFactor > 1)
		{
			Resolution.X = FMath::DivideAndRoundUp(Resolution.X, DownsampleFactor);
			Resolution.Y = FMath::DivideAndRoundUp(Resolution.Y, DownsampleFactor);
		}

		FRayTracingPipelineStateInitializer Initializer;

		if (ShaderBindingLayout)
		{
			Initializer.ShaderBindingLayout = &ShaderBindingLayout->RHILayout;
		}

		Initializer.MaxPayloadSizeInBytes = MaxPayloadSizeInBytes;
		Initializer.bAllowOpacityMicromaps = bAllowOpacityMicromaps;

		FRHIRayTracingShader* RayGenShader = RayGenerationShader.GetRayTracingShader();
		FRHIRayTracingShader* RayGenShaderTable[] = { RayGenShader };
		Initializer.SetRayGenShaderTable(RayGenShaderTable);

		FRHIRayTracingShader* HitGroupTable[] = { DefaultOpaqueShader };
		Initializer.SetHitGroupTable(HitGroupTable);

		FRHIRayTracingShader* MissGroupTable[] = { DefaultMissShader };
		Initializer.SetMissShaderTable(MissGroupTable);

		FRayTracingPipelineState* Pipeline = PipelineStateCache::GetAndOrCreateRayTracingPipelineState(GraphBuilder.RHICmdList, Initializer);
		const FShaderBindingTableRHIRef* TransientSBT = GraphBuilder.AllocObject<FShaderBindingTableRHIRef>(RayTracingSBT.AllocateTransientRHI(GraphBuilder.RHICmdList, ERayTracingShaderBindingMode::RTPSO, ERayTracingHitGroupIndexingMode::Disallow, Initializer.GetMaxLocalBindingDataSize()));
		FRHIShaderBindingTable* SBT = TransientSBT->GetReference();

		GraphBuilder.AddPass(
			RDG_EVENT_NAME("ShortRangeAO_HWRT(Rays=%u, DownsampledFactor:%d, BentNormal:%d)", NumPixelRays, DownsampleFactor, LumenShortRangeAO::UseBentNormal()),
			PassParameters,
			ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[RayGenerationShader, RayGenShader, PassParameters, Resolution, IndirectArgsOffset, bOverflow, Pipeline, SBT, ShaderBindingLayout, LumenHardwareRayTracingUniformBuffer](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				FRHIBatchedShaderParameters& GlobalResources = RHICmdList.GetScratchShaderParameters();
				SetShaderParameters(GlobalResources, RayGenerationShader, *PassParameters);

				FRHIUniformBuffer* ViewUniformBuffer = PassParameters->ViewUniformBuffer.GetUniformBuffer();
				FRHIUniformBuffer* SceneUniformBuffer = PassParameters->Scene->GetRHI();
				FRHIUniformBuffer* NaniteRayTracingUniformBuffer = PassParameters->NaniteRayTracing->GetRHI();
				TOptional<FScopedUniformBufferStaticBindings> StaticUniformBufferScope = RayTracing::BindStaticUniformBufferBindings(ShaderBindingLayout, ViewUniformBuffer, SceneUniformBuffer, NaniteRayTracingUniformBuffer, LumenHardwareRayTracingUniformBuffer, RHICmdList);

				RHICmdList.SetDefaultRayTracingHitGroup(SBT, Pipeline, 0);
				RHICmdList.SetRayTracingMissShader(SBT, 0, Pipeline, 0 /* ShaderIndexInPipeline */, 0, nullptr, 0);
				RHICmdList.CommitShaderBindingTable(SBT);

				if (bOverflow)
				{
					RHICmdList.RayTraceDispatchIndirect(Pipeline, RayGenShader, SBT, GlobalResources, PassParameters->TileIndirectBuffer->GetIndirectRHICallBuffer(), IndirectArgsOffset);
				}
				else
				{
					RHICmdList.RayTraceDispatch(Pipeline, RayGenShader, SBT, GlobalResources, Resolution.X, Resolution.Y);
				}
			});
	};

	ShortAORTPass(false /*bOverflow*/);
	if (Lumen::SupportsMultipleClosureEvaluation(View) && GRHISupportsRayTracingDispatchIndirect)
	{
		ShortAORTPass(true /*bOverflow*/);
	}
}
#else // RHI_RAYTRACING
{
	unimplemented();
}
#endif // RHI_RAYTRACING
