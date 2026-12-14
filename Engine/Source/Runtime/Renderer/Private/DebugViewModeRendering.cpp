// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
DebugViewModeRendering.cpp: Contains definitions for rendering debug viewmodes.
=============================================================================*/

#include "DebugViewModeRendering.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "CoreMinimal.h"
#include "BasePassRendering.h"
#include "CanvasTypes.h"
#include "Containers/ArrayView.h"
#include "Containers/StaticArray.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "DebugViewModeHelpers.h"
#include "DebugViewModeInterface.h"
#include "DebugViewModeParameters.h"
#include "Decals/DecalRendering.h"
#include "DepthRendering.h"
#include "Engine/Engine.h"
#include "Engine/EngineTypes.h"
#include "Engine/StreamableRenderAsset.h"
#include "Engine/Texture.h"
#include "Experimental/ConcurrentLinearAllocator.h"
#include "GBufferInfo.h"
#include "HAL/IConsoleManager.h"
#include "InstanceCulling/InstanceCullingContext.h"
#include "LightMapRendering.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialShader.h"
#include "MaterialShaderType.h"
#include "MaterialShared.h"
#include "Math/Color.h"
#include "MeshBatch.h"
#include "MeshDrawCommands.h"
#include "MeshDrawShaderBindings.h"
#include "MeshMaterialShader.h"
#include "MeshMaterialShaderType.h"
#include "MeshPassProcessor.h"
#include "MeshPassProcessor.inl"
#include "MeshUVChannelInfo.h"
#include "Misc/LargeWorldCoordinates.h"
#include "MobileBasePassRendering.h"
#include "MultiGPU.h"
#include "Visualization/ComplexityVisualization.h"
#include "Visualization/DebugViewModeVisualization.h"
#include "Visualization/SampledTexturesVisualization.h"
#include "PrimitiveSceneProxy.h"
#include "RenderGraphBuilder.h"
#include "RHIBreadcrumbs.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "SceneInterface.h"
#include "ScenePrivate.h"
#include "SceneProxies/DecalSceneProxy.h"
#include "SceneRendering.h"
#include "SceneRenderTargetParameters.h"
#include "SceneTextures.h"
#include "SceneUtils.h"
#include "SceneView.h"
#include "Shader.h"
#include "ShaderParameterMacros.h"
#include "ShowFlags.h"
#include "TextureResource.h"
#include "VelocityRendering.h"
#include "VertexFactory.h"
#include "RenderGraphUtils.h"
#if WITH_EDITOR
#include "Materials/MaterialOnDemandShaders.h"
#endif

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FDebugViewModeUniformParameters, "DebugViewModeStruct");
IMPLEMENT_STATIC_UNIFORM_BUFFER_STRUCT(FDebugViewModePassUniformParameters, "DebugViewModePass", SceneTextures);

EDebugViewLODSource GetDebugViewLODSource(EDebugViewShaderMode Mode, const FEngineShowFlags& EngineShowFlags)
{
	if (Mode == DVSM_LODColoration)
	{
		return EngineShowFlags.As<FViewModeShowFlags>().LODColoration ? EDebugViewLODSource::LOD : EDebugViewLODSource::HLOD;
	}

	if (Mode == DVSM_StreamingDeficit)
	{
		if (EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureDeficit)
		{
			return EDebugViewLODSource::StreamingTextureDeficit;
		}
		if (EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureResidency)
		{
			return EDebugViewLODSource::StreamingTextureResidency;
		}
		if (EngineShowFlags.As<FViewModeShowFlags>().StreamingMeshLODDeficit)
		{
			return EDebugViewLODSource::StreamingMeshLODDeficit;
		}
		return EDebugViewLODSource::StreamingMeshLODResidency;
	}

	return EDebugViewLODSource::None;
}

const TArray<FLinearColor>* GetDebugViewLODColors(EDebugViewLODSource LODSource)
{
	switch (LODSource)
	{
	case EDebugViewLODSource::LOD:
		return &GEngine->LODColorationColors;
	case EDebugViewLODSource::HLOD:
		return &GEngine->HLODColorationColors;
	case EDebugViewLODSource::StreamingTextureDeficit:
	case EDebugViewLODSource::StreamingTextureResidency:
	case EDebugViewLODSource::StreamingMeshLODDeficit:
	case EDebugViewLODSource::StreamingMeshLODResidency:
		return &GEngine->StreamingDeficitColors;
	default:
		return nullptr;
	}
}

#if WITH_DEBUG_VIEW_MODES

int32 GShaderComplexityBaselineForwardVS = 134;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineForwardVS(
	TEXT("r.ShaderComplexity.Baseline.Forward.VS"),
	GShaderComplexityBaselineForwardVS,
	TEXT("Minimum number of instructions for vertex shaders in forward shading (default=134)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineForwardPS = 635;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineForwardPS(
	TEXT("r.ShaderComplexity.Baseline.Forward.PS"),
	GShaderComplexityBaselineForwardPS,
	TEXT("Minimum number of instructions for pixel shaders in forward shading (default=635)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineForwardUnlitPS = 47;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineForwardUnlitPS(
	TEXT("r.ShaderComplexity.Baseline.Forward.UnlitPS"),
	GShaderComplexityBaselineForwardUnlitPS,
	TEXT("Minimum number of instructions for unlit material pixel shaders in forward shading (default=47)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineDeferredVS = 41;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineDeferredVS(
	TEXT("r.ShaderComplexity.Baseline.Deferred.VS"),
	GShaderComplexityBaselineDeferredVS,
	TEXT("Minimum number of instructions for vertex shaders in deferred shading (default=41)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineDeferredPS = 111;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineDeferredPS(
	TEXT("r.ShaderComplexity.Baseline.Deferred.PS"),
	GShaderComplexityBaselineDeferredPS,
	TEXT("Minimum number of instructions for pixel shaders in deferred shading (default=111)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineDeferredUnlitPS = 33;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineDeferredUnlitPS(
	TEXT("r.ShaderComplexity.Baseline.Deferred.UnlitPS"),
	GShaderComplexityBaselineDeferredUnlitPS,
	TEXT("Minimum number of instructions for unlit material pixel shaders in deferred shading (default=33)"),
	ECVF_Default
);

// Mobile specific
// Those numbers are taken from a simple material where common inputs are bound to vector parameters (to prevent constant optimizations).
int32 GShaderComplexityBaselineMobileForwardVS = 134;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileForwardVS(
	TEXT("r.ShaderComplexity.Baseline.MobileForward.VS"),
	GShaderComplexityBaselineMobileForwardVS,
	TEXT("Minimum number of instructions for vertex shaders in Mobile forward shading (default=134)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineMobileForwardPS = 143;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileForwardPS(
	TEXT("r.ShaderComplexity.Baseline.MobileForward.PS"),
	GShaderComplexityBaselineMobileForwardPS,
	TEXT("Minimum number of instructions for pixel shaders in Mobile forward shading (default=143)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineMobileForwardUnlitPS = 6;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileForwardUnlitPS(
	TEXT("r.ShaderComplexity.Baseline.MobileForward.UnlitPS"),
	GShaderComplexityBaselineMobileForwardUnlitPS,
	TEXT("Minimum number of instructions for unlit material pixel shaders in Mobile forward shading (default=6)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineMobileDeferredVS = 134;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileDeferredVS(
	TEXT("r.ShaderComplexity.Baseline.MobileDeferred.VS"),
	GShaderComplexityBaselineMobileDeferredVS,
	TEXT("Minimum number of instructions for vertex shaders in MObile deferred shading (default=134)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineMobileDeferredPS = 50;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileDeferredPS(
	TEXT("r.ShaderComplexity.Baseline.MobileDeferred.PS"),
	GShaderComplexityBaselineMobileDeferredPS,
	TEXT("Minimum number of instructions for pixel shaders in Mobile deferred shading (default=50)"),
	ECVF_Default
);

int32 GShaderComplexityBaselineMobileDeferredUnlitPS = 9;
static FAutoConsoleVariableRef CVarShaderComplexityBaselineMobileDeferredUnlitPS(
	TEXT("r.ShaderComplexity.Baseline.MobileDeferred.UnlitPS"),
	GShaderComplexityBaselineMobileDeferredUnlitPS,
	TEXT("Minimum number of instructions for unlit material pixel shaders in Mobile deferred shading (default=9)"),
	ECVF_Default
);

float GShaderComplexityMobileMaskedCostMultiplier = 1.5f;
static FAutoConsoleVariableRef CVarShaderComplexityMobileMaskedCostMultiplier(
	TEXT("r.ShaderComplexity.MobileMaskedCostMultiplier"),
	GShaderComplexityMobileMaskedCostMultiplier,
	TEXT("Extra cost of masked materials if we do not use masked in early Z optimization"),
	ECVF_Default
);

IMPLEMENT_MATERIAL_SHADER_TYPE(, FDebugViewModePS, TEXT("/Engine/Private/DebugViewModePixelShader.usf"), TEXT("Main"), SF_Pixel);

int32 GetQuadOverdrawUAVIndex(EShaderPlatform Platform)
{
	if (IsForwardShadingEnabled(Platform))
	{
		return FVelocityRendering::BasePassCanOutputVelocity(Platform) ? 2 : 1;
	}
	else // GBuffer
	{
		return FVelocityRendering::BasePassCanOutputVelocity(Platform) ? 7 : 6;
	}
}

void SetupDebugViewModePassUniformBufferConstants(const FViewInfo& ViewInfo, FDebugViewModeUniformParameters& Parameters)
{
	// Accuracy colors
	{
		const int32 NumEngineColors = FMath::Min<int32>(GEngine->StreamingAccuracyColors.Num(), NumStreamingAccuracyColors);
		int32 ColorIndex = 0;
		for (; ColorIndex < NumEngineColors; ++ColorIndex)
		{
			Parameters.AccuracyColors[ColorIndex] = GEngine->StreamingAccuracyColors[ColorIndex];
		}
		for (; ColorIndex < NumStreamingAccuracyColors; ++ColorIndex)
		{
			Parameters.AccuracyColors[ColorIndex] = FLinearColor::Black;
		}
	}
	// LOD / HLOD colors
	{
		const TArray<FLinearColor>* Colors = GetDebugViewLODColors(GetDebugViewPassLODSource(ViewInfo));

		const int32 NumColors = Colors ? FMath::Min<int32>(NumLODColorationColors, Colors->Num()) : 0;
		int32 ColorIndex = 0;
		for (; ColorIndex < NumColors; ++ColorIndex)
		{
			Parameters.LODColors[ColorIndex] = (*Colors)[ColorIndex];
		}
		for (; ColorIndex < NumLODColorationColors; ++ColorIndex)
		{
			Parameters.LODColors[ColorIndex] = NumColors > 0 ? Colors->Last() : FLinearColor::Black;
		}
	}
}

TRDGUniformBufferRef<FDebugViewModePassUniformParameters> CreateDebugViewModePassUniformBuffer(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGTextureRef QuadOverdrawTexture, const FSampledTexturesPick& SampledTexturesPick)
{
	if (!QuadOverdrawTexture)
	{
		QuadOverdrawTexture = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(1, 1), PF_R32_UINT, FClearValueBinding::None, TexCreate_UAV), TEXT("DummyOverdrawUAV"));
	}

	FRDGBufferRef SampledTexturesFeedback = SampledTexturesPick.Feedback;
	if (!SampledTexturesFeedback)
	{
		SampledTexturesFeedback = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), UE::DebugViewModes::SampledTextures::FeedbackNumWords), TEXT("DummySampledTexturesFeedback"));
	}

	FDebugViewModePassUniformParameters* UniformBufferParameters = GraphBuilder.AllocParameters<FDebugViewModePassUniformParameters>();
	SetupSceneTextureUniformParameters(GraphBuilder, View.GetSceneTexturesChecked(), View.FeatureLevel, ESceneTextureSetupMode::None, UniformBufferParameters->SceneTextures);
	SetupDebugViewModePassUniformBufferConstants(View, UniformBufferParameters->DebugViewMode);
	UniformBufferParameters->QuadOverdraw = GraphBuilder.CreateUAV(QuadOverdrawTexture);
	UniformBufferParameters->RWSampledTexturesFeedback = GraphBuilder.CreateUAV(SampledTexturesFeedback);
	UniformBufferParameters->SampledTexturesPickPosition = SampledTexturesPick.Feedback ? SampledTexturesPick.PickPosition : FIntPoint(-1, -1);
	return GraphBuilder.CreateUniformBuffer(UniformBufferParameters);
}

FRDGTextureRef CreateDummyDebugAuxTarget(FRDGBuilder& GraphBuilder, EShaderPlatform ShaderPlatform, const FRDGTextureDesc& SceneColorDesc)
{
	if (!IsMetalPlatform(ShaderPlatform))
	{
		return nullptr;
	}

	FRDGTextureDesc DummyDesc = SceneColorDesc;
	DummyDesc.Format = PF_R8_UINT;
	DummyDesc.Flags = TexCreate_RenderTargetable | TexCreate_Memoryless;
	DummyDesc.ClearValue = FClearValueBinding::None;
	DummyDesc.NumMips = 1;
	return GraphBuilder.CreateTexture(DummyDesc, TEXT("DummyDebugAux"));
}

static bool ShouldCompileDebugViewModeShaders(const FMeshMaterialShaderPermutationParameters& Parameters)
{
	if (ForceEnableDebugViewSupport(Parameters.Platform))
	{
		return true;
	}

	if (ForceDisableDebugViewSupport(Parameters.Platform))
	{
		return false;
	}

	if (Parameters.VertexFactoryType && Parameters.VertexFactoryType->SupportsNaniteRendering())
	{
		return false;
	}

	EShaderPermutationFlags Flags = IsDebugViewShaderModeODSCOnly() ? EShaderPermutationFlags::IsODSCOnly : EShaderPermutationFlags::HasEditorOnlyData | EShaderPermutationFlags::IsODSCOnly;
	return EnumHasAnyFlags(Parameters.Flags, Flags);
}

FDebugViewModeVS::FDebugViewModeVS() = default;
FDebugViewModeVS::FDebugViewModeVS(const FMeshMaterialShaderType::CompiledShaderInitializerType& Initializer)
	: FMeshMaterialShader(Initializer)
{}

bool FDebugViewModeVS::ShouldCompilePermutation(const FMeshMaterialShaderPermutationParameters& Parameters)
{
	return ShouldCompileDebugViewModeShaders(Parameters);
}

void FDebugViewModeVS::GetShaderBindings(
	const FRenderSceneInterface* Scene,
	ERHIFeatureLevel::Type FeatureLevel,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	const FMaterialRenderProxy& MaterialRenderProxy,
	const FMaterial& Material,
	const FDebugViewModeShaderElementData& ShaderElementData,
	FMeshDrawSingleShaderBindings& ShaderBindings) const
{
	FMeshMaterialShader::GetShaderBindings(Scene, FeatureLevel, PrimitiveSceneProxy, MaterialRenderProxy, Material, ShaderElementData, ShaderBindings);
}

void FDebugViewModeVS::SetCommonDefinitions(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	// SM4 has less input interpolants. Also instanced meshes use more interpolants.
	if (Parameters.MaterialParameters.bIsDefaultMaterial || (IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5) && !Parameters.MaterialParameters.bIsUsedWithInstancedStaticMeshes))
	{	// Force the default material to pass enough texcoords to the pixel shaders (even though not using them).
		// This is required to allow material shaders to have access to the sampled coords.
		OutEnvironment.SetDefine(TEXT("MIN_MATERIAL_TEXCOORDS"), (uint32)4);
	}
	else // Otherwise still pass at minimum amount to have debug shader using a texcoord to work (material might not use any).
	{
		OutEnvironment.SetDefine(TEXT("MIN_MATERIAL_TEXCOORDS"), (uint32)2);
	}

}

void FDebugViewModeVS::ModifyCompilationEnvironment(const FMeshMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	SetCommonDefinitions(Parameters, OutEnvironment);
	const bool bProjectedDecal = Parameters.VertexFactoryType == FDecalSceneProxy::GetBoxVertexFactoryType();
	OutEnvironment.SetDefine(TEXT("DEBUG_VIEW_PROJECTED_DECAL"), bProjectedDecal ? 1u : 0u);
	FMeshMaterialShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
}

IMPLEMENT_MATERIAL_SHADER_TYPE(,FDebugViewModeVS,TEXT("/Engine/Private/DebugViewModeVertexShader.usf"),TEXT("Main"),SF_Vertex);

template <typename TShaderType>
static const FShaderType* GetDebugViewModeShaderType()
{
	return &TShaderType::GetStaticType();
}

/** The decal box vertex factory compiles for the shader types registered with it only. */
static const struct FDebugViewModeDecalBoxShaderTypeRegistration
{
	FDebugViewModeDecalBoxShaderTypeRegistration()
	{
		for (const FDecalSceneProxy::FGetBoxShaderType GetShaderType : ShaderTypes)
		{
			FDecalSceneProxy::RegisterBoxShaderType(GetShaderType);
		}
	}

	~FDebugViewModeDecalBoxShaderTypeRegistration()
	{
		for (const FDecalSceneProxy::FGetBoxShaderType GetShaderType : ShaderTypes)
		{
			FDecalSceneProxy::UnregisterBoxShaderType(GetShaderType);
		}
	}

	const FDecalSceneProxy::FGetBoxShaderType ShaderTypes[2] =
	{
		&GetDebugViewModeShaderType<FDebugViewModeVS>,
		&GetDebugViewModeShaderType<FDebugViewModePS>,
	};
} GDebugViewModeDecalBoxShaderTypeRegistration;

BEGIN_SHADER_PARAMETER_STRUCT(FDebugViewModePassParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FViewShaderParameters, View)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FDebugViewModePassUniformParameters, Pass)
	SHADER_PARAMETER_STRUCT_INCLUDE(FInstanceCullingDrawParams, InstanceCullingDrawParams)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

namespace
{
	const UE::Renderer::DebugViewModes::FDebugViewPass* FindDebugViewPassOfView(const FSceneView& View)
	{
		return View.bIsViewInfo ? UE::Renderer::DebugViewModes::FindDebugViewPass(*View.Family) : nullptr;
	}
}

bool HasDebugViewPass(const FSceneViewFamily& ViewFamily)
{
	return ViewFamily.UseDebugViewPS() || UE::Renderer::DebugViewModes::FindDebugViewPass(ViewFamily);
}

EDebugViewShaderMode GetDebugViewPassMode(const FSceneView& View)
{
	if (const UE::Renderer::DebugViewModes::FDebugViewPass* Pass = FindDebugViewPassOfView(View))
	{
		return Pass->Mode;
	}
	return View.Family->UseDebugViewPS() ? View.Family->GetDebugViewShaderMode() : DVSM_None;
}

EDebugViewLODSource GetDebugViewPassLODSource(const FSceneView& View)
{
	if (const UE::Renderer::DebugViewModes::FDebugViewPass* Pass = FindDebugViewPassOfView(View))
	{
		return Pass->LODSource;
	}
	return View.Family->UseDebugViewPS() ? GetDebugViewLODSource(View.Family->GetDebugViewShaderMode(), View.Family->EngineShowFlags) : EDebugViewLODSource::None;
}

const FInstancedStruct& GetDebugViewPassParameters(const FSceneView& View)
{
	static const FInstancedStruct NoParameters;
	if (const UE::Renderer::DebugViewModes::FDebugViewPass* Pass = FindDebugViewPassOfView(View))
	{
		return Pass->Parameters;
	}
	return View.Family->UseDebugViewPS() ? View.Family->GetViewModeParameters() : NoParameters;
}

void RenderDebugViewMode(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> Views, FRDGTextureRef QuadOverdrawTexture, FRDGTextureRef InstanceIdTexture,
	const FRenderTargetBinding& SceneColorRTBinding, const FDepthStencilBinding& SceneDepthBinding, TConstArrayView<FSampledTexturesPick> SampledTexturesPicks)
{
	RDG_EVENT_SCOPE(GraphBuilder, "DebugViewMode");

	check(SceneColorRTBinding.GetTexture());

	if (Views.Num() == 0)
	{
		return;
	}
	
	FRenderTargetBindingSlots DebugRenderTargets{};
	DebugRenderTargets.DepthStencil = SceneDepthBinding;
	DebugRenderTargets[0] = SceneColorRTBinding;
	if (InstanceIdTexture)
	{
		DebugRenderTargets[1] = FRenderTargetBinding(InstanceIdTexture, ERenderTargetLoadAction::ELoad);
	}
	else if (FRDGTextureRef DummyDebugAux = CreateDummyDebugAuxTarget(GraphBuilder, Views[0].GetShaderPlatform(), SceneColorRTBinding.GetTexture()->Desc))
	{
		DebugRenderTargets[1] = FRenderTargetBinding(DummyDebugAux, ERenderTargetLoadAction::ENoAction);
	}

	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		FViewInfo& View = Views[ViewIndex];

		if (auto* Pass = View.ParallelMeshDrawCommandPasses[EMeshPass::DebugViewMode])
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			RDG_EVENT_SCOPE_CONDITIONAL(GraphBuilder, Views.Num() > 1, "View%d", ViewIndex);

			auto* PassParameters = GraphBuilder.AllocParameters<FDebugViewModePassParameters>();
			PassParameters->View = View.GetShaderParameters();
			PassParameters->Pass = CreateDebugViewModePassUniformBuffer(GraphBuilder, View, QuadOverdrawTexture,
				SampledTexturesPicks.IsValidIndex(ViewIndex) ? SampledTexturesPicks[ViewIndex] : FSampledTexturesPick());
			PassParameters->RenderTargets = DebugRenderTargets;
			// Mobile multiview-capable platforms compile the mesh shaders for multiview, so single-view passes still declare one view, like the main pass.
			PassParameters->RenderTargets.MultiViewCount = View.bIsMobileMultiViewEnabled ? 2 : (View.Aspects.IsMobileMultiViewEnabled() ? 1 : 0);

			FScene* Scene = View.Family->Scene->GetRenderScene();
			check(Scene != nullptr);

			Pass->BuildRenderingCommands(GraphBuilder, Scene->GPUScene, PassParameters->InstanceCullingDrawParams);

			GraphBuilder.AddPass(
				{},
				PassParameters,
				ERDGPassFlags::Raster,
				[&View, Pass, PassParameters](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				RHICmdList.SetViewport(View.ViewRect.Min.X, View.ViewRect.Min.Y, 0, View.ViewRect.Max.X, View.ViewRect.Max.Y, 1);
				Pass->Draw(RHICmdList, &PassParameters->InstanceCullingDrawParams);
			});
		}
	}
}

FDebugViewModePS::FDebugViewModePS() = default;
FDebugViewModePS::FDebugViewModePS(const FMeshMaterialShaderType::CompiledShaderInitializerType& Initializer)
	: FMeshMaterialShader(Initializer)
{
	OneOverCPUTexCoordScalesParameter.Bind(Initializer.ParameterMap, TEXT("OneOverCPUTexCoordScales"));
	TexCoordIndicesParameter.Bind(Initializer.ParameterMap, TEXT("TexCoordIndices"));
	CPUTexelFactorParameter.Bind(Initializer.ParameterMap, TEXT("CPUTexelFactor"));
	NormalizedComplexity.Bind(Initializer.ParameterMap, TEXT("NormalizedComplexity"));
	AnalysisParamsParameter.Bind(Initializer.ParameterMap, TEXT("AnalysisParams"));
	PrimitiveAlphaParameter.Bind(Initializer.ParameterMap, TEXT("PrimitiveAlpha"));
	PrimitiveBlendModeParameter.Bind(Initializer.ParameterMap, TEXT("PrimitiveBlendMode"));
	TexCoordAnalysisIndexParameter.Bind(Initializer.ParameterMap, TEXT("TexCoordAnalysisIndex"));
	CPULogDistanceParameter.Bind(Initializer.ParameterMap, TEXT("CPULogDistance"));
	ShowQuadOverdraw.Bind(Initializer.ParameterMap, TEXT("bShowQuadOverdraw"));
	OutputQuadOverdrawParameter.Bind(Initializer.ParameterMap, TEXT("bOutputQuadOverdraw"));
	LODIndexParameter.Bind(Initializer.ParameterMap, TEXT("LODIndex"));
	SkinCacheDebugColorParameter.Bind(Initializer.ParameterMap, TEXT("SkinCacheDebugColor"));
	VisualizeModeParameter.Bind(Initializer.ParameterMap, TEXT("VisualizeMode"));
	SamplingMaterialIDParameter.Bind(Initializer.ParameterMap, TEXT("SamplingMaterialID"));
	QuadBufferUAV.Bind(Initializer.ParameterMap, TEXT("RWQuadBuffer"));
}

bool FDebugViewModePS::ShouldCompilePermutation(const FMeshMaterialShaderPermutationParameters& Parameters)
{
	return ShouldCompileDebugViewModeShaders(Parameters);
}

void FDebugViewModePS::ModifyCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
{
	OutEnvironment.SetDefine(TEXT("UNDEFINED_ACCURACY"), UndefinedStreamingAccuracyIntensity);
	OutEnvironment.SetDefine(TEXT("MAX_NUM_TEX_COORD"), (uint32)TEXSTREAM_MAX_NUM_UVCHANNELS);
	OutEnvironment.SetDefine(TEXT("INITIAL_GPU_SCALE"), (uint32)TEXSTREAM_INITIAL_GPU_SCALE);
	OutEnvironment.SetDefine(TEXT("TILE_RESOLUTION"), (uint32)TEXSTREAM_TILE_RESOLUTION);
	OutEnvironment.SetDefine(TEXT("MAX_NUM_TEXTURE_REGISTER"), (uint32)TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL);
	OutEnvironment.SetDefine(TEXT("SCENE_TEXTURES_DISABLED"), 1u);
	TCHAR BufferRegister[] = { 'u', '0', 0 };
	BufferRegister[1] += GetQuadOverdrawUAVIndex(Parameters.Platform);
	OutEnvironment.SetDefine(TEXT("QUAD_BUFFER_REGISTER"), BufferRegister);
	OutEnvironment.SetDefine(TEXT("OUTPUT_QUAD_OVERDRAW"), SupportDebugViewShaderMode(DVSM_QuadComplexity, Parameters.Platform));

	// Texcoord scale markup has side effects that can keep dead texture reads alive, so only enable it where a mode consumes it.
	const bool bTexCoordScaleAnalysis =
		SupportDebugViewShaderMode(DVSM_MaterialTextureScaleAccuracy, Parameters.Platform) ||
		SupportDebugViewShaderMode(DVSM_RequiredTextureResolution, Parameters.Platform) ||
		SupportDebugViewShaderMode(DVSM_OutputMaterialTextureScales, Parameters.Platform) ||
		SupportDebugViewShaderMode(DVSM_SampledTextures, Parameters.Platform);
	OutEnvironment.SetDefine(TEXT("TEX_COORD_SCALE_ANALYSIS"), bTexCoordScaleAnalysis);

	OutEnvironment.SetDefine(TEXT("BLEND_Opaque"), (int)BLEND_Opaque);
	OutEnvironment.SetDefine(TEXT("BLEND_Masked"), (int)BLEND_Masked);

	for (int i = 0; i < DVSM_MAX; ++i)
	{
		OutEnvironment.SetDefine(DebugViewShaderModeToString(static_cast<EDebugViewShaderMode>(i)), i);
	}

	OutEnvironment.SetDefine(TEXT("NUM_LOD_COLORATION_COLORS"), (uint32)NumLODColorationColors);
	// The sampled textures UAV write path lives in the desktop base pass only.
	OutEnvironment.SetDefine(TEXT("VISUALIZE_SAMPLED_TEXTURES"), IsMobilePlatform(Parameters.Platform) ? 0u : 1u);

	FMeshMaterialShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
}

void FDebugViewModePS::GetElementShaderBindings(
	const FShaderMapPointerTable& PointerTable,
	const FRenderSceneInterface* Scene,
	const FSceneView* ViewIfDynamicMeshCommand,
	const FVertexFactory* VertexFactory,
	const EVertexInputStreamType InputStreamType,
	ERHIFeatureLevel::Type FeatureLevel,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	const FMeshBatch& MeshBatch,
	const FMeshBatchElement& BatchElement,
	const FDebugViewModeShaderElementData& ShaderElementData,
	FMeshDrawSingleShaderBindings& ShaderBindings,
	FVertexInputStreamArray& VertexStreams) const
{
	FMeshMaterialShader::GetElementShaderBindings(PointerTable, Scene, ViewIfDynamicMeshCommand, VertexFactory, InputStreamType, FeatureLevel, PrimitiveSceneProxy, MeshBatch, BatchElement, ShaderElementData, ShaderBindings, VertexStreams);

	int8 VisualizeElementIndex = 0;
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	VisualizeElementIndex = BatchElement.VisualizeElementIndex;
#endif

	const FDebugViewModeInterface* Interface = FDebugViewModeInterface::GetInterface(ShaderElementData.DebugViewMode);
	if (ensure(Interface))
	{
		Interface->GetDebugViewModeShaderBindings(
			*this,
			PrimitiveSceneProxy,
			ShaderElementData.MaterialRenderProxy,
			ShaderElementData.Material,
			ShaderElementData.DebugViewMode,
			ShaderElementData.ViewOrigin,
			ShaderElementData.VisualizeLODIndex,
			ShaderElementData.SkinCacheDebugColor,
			VisualizeElementIndex,
			ShaderElementData.NumVSInstructions,
			ShaderElementData.NumPSInstructions,
			ShaderElementData.LWCComplexityVS,
			ShaderElementData.LWCComplexityPS,
			ShaderElementData.ViewModeParam,
			ShaderElementData.ViewModeParamName,
			ShaderBindings
		);
	}

	// The material's index in the render's response data, which the feedback refers to.
	const bool bRegisterMaterial = (ShaderElementData.DebugViewMode == DVSM_SampledTextures) && ViewIfDynamicMeshCommand;
	const int32 SamplingMaterialID = bRegisterMaterial
		? UE::Renderer::DebugViewModes::SampledTextures::RegisterMaterial(*ViewIfDynamicMeshCommand->Family, ShaderElementData.MaterialRenderProxy, ShaderElementData.Material)
		: INDEX_NONE;
	ShaderBindings.Add(SamplingMaterialIDParameter, SamplingMaterialID);
}

/** Unpacks the parameters of a debug view mode into the index and name that FDebugViewModeInterface takes. */
static void UnpackDebugViewModeParameters(const FInstancedStruct& Parameters, EDebugViewShaderMode DebugViewMode, int32& OutIndex, FName& OutName)
{
	OutIndex = INDEX_NONE;
	OutName = NAME_None;

	if (!Parameters.IsValid())
	{
		return;
	}

	if (!ensureMsgf(Parameters.GetScriptStruct() == GetDebugViewModeParametersType(DebugViewMode),
		TEXT("Debug view mode %s doesn't take parameters of type %s."), DebugViewShaderModeToString(DebugViewMode), *Parameters.GetScriptStruct()->GetName()))
	{
		return;
	}

	if (const FMeshUVDensityAccuracyParameters* UVDensityParameters = Parameters.GetPtr<FMeshUVDensityAccuracyParameters>())
	{
		OutIndex = UVDensityParameters->TexCoordIndex;
	}
	else if (const FMaterialTextureScaleAccuracyParameters* TextureScaleParameters = Parameters.GetPtr<FMaterialTextureScaleAccuracyParameters>())
	{
		OutIndex = TextureScaleParameters->TextureIndex;
	}
	else if (const FRequiredTextureResolutionParameters* ResolutionParameters = Parameters.GetPtr<FRequiredTextureResolutionParameters>())
	{
		OutIndex = ResolutionParameters->TextureIndex;
		OutName = ResolutionParameters->TextureName;
	}
}

FDebugViewModeMeshProcessor::FDebugViewModeMeshProcessor(
	const FScene* InScene, 
	ERHIFeatureLevel::Type InFeatureLevel,
	const FSceneView* InViewIfDynamicMeshCommand, 
	bool bTranslucentBasePass,
	FMeshPassDrawListContext* InDrawListContext
)
	: FMeshPassProcessor(EMeshPass::DebugViewMode, InScene, InFeatureLevel, InViewIfDynamicMeshCommand, InDrawListContext)
	, DebugViewMode(DVSM_None)
	, LODSource(EDebugViewLODSource::None)
	, ViewModeParam(INDEX_NONE)
	, DebugViewModeInterface(nullptr)
{
	if (InViewIfDynamicMeshCommand)
	{
		DebugViewMode = GetDebugViewPassMode(*InViewIfDynamicMeshCommand);
		LODSource = GetDebugViewPassLODSource(*InViewIfDynamicMeshCommand);
		UnpackDebugViewModeParameters(GetDebugViewPassParameters(*InViewIfDynamicMeshCommand), DebugViewMode, ViewModeParam, ViewModeParamName);

		DebugViewModeInterface = FDebugViewModeInterface::GetInterface(DebugViewMode);
	}
}

FDebugViewModeMeshProcessor::FDebugViewModeMeshProcessor(
	const FScene* InScene,
	ERHIFeatureLevel::Type InFeatureLevel,
	const FSceneView* InViewIfDynamicMeshCommand,
	EDebugViewShaderMode InDebugViewMode,
	FMeshPassDrawListContext* InDrawListContext
)
	: FMeshPassProcessor(EMeshPass::DebugViewMode, InScene, InFeatureLevel, InViewIfDynamicMeshCommand, InDrawListContext)
	, DebugViewMode(InDebugViewMode)
	, LODSource(EDebugViewLODSource::None)
	, ViewModeParam(INDEX_NONE)
	, DebugViewModeInterface(FDebugViewModeInterface::GetInterface(InDebugViewMode))
{
}

/** Compute the worst-case texture streaming deficit across all textures in a material (uncached). */
int32 ComputeTextureStreamingDeficitForMaterial(const FMaterialRenderProxy& MaterialRenderProxy, const FMaterial& Material, bool bUseWantedMips)
{
#if !UE_BUILD_SHIPPING
	int32 MaxDeficit = 0;
	FMaterialRenderContext MaterialContext(&MaterialRenderProxy, Material, nullptr);
	const FMaterialUniformView UniformExpressions = Material.GetUniforms();
	EMaterialTextureParameterType TextureTypes[] = { EMaterialTextureParameterType::Standard2D, EMaterialTextureParameterType::Virtual };

	for (EMaterialTextureParameterType TextureType : TextureTypes)
	{
		for (int32 ParameterIndex = 0; ParameterIndex < UniformExpressions.GetNumTextures(TextureType); ++ParameterIndex)
		{
			const UTexture* Texture = nullptr;
			UniformExpressions.GetTextureValue(TextureType, ParameterIndex, MaterialContext, Material, Texture);
			if (!Texture || !Texture->IsStreamable())
			{
				continue;
			}

			const FStreamableRenderResourceState State = Texture->GetStreamableResourceState();
			if (!State.bSupportsStreaming || State.MaxNumLODs == 0)
			{
				continue;
			}

			int32 Deficit;
			if (bUseWantedMips)
			{
				const uint8 WantedLODs = Texture->GetCachedNumWantedLODs();
				Deficit = (WantedLODs > 0) ? FMath::Max(0, (int32)WantedLODs - (int32)State.NumResidentLODs) : 0;
			}
			else
			{
				Deficit = FMath::Max(0, (int32)State.MaxNumLODs - (int32)State.NumResidentLODs);
			}

			MaxDeficit = FMath::Max(MaxDeficit, Deficit);
		}
	}
	return FMath::Clamp(MaxDeficit, 0, NumLODColorationColors - 1);
#else
	return 0;
#endif
}

/** Cached lookup: returns per-proxy texture streaming deficit, computing only on first access. */
static int32 ComputeTextureStreamingDeficit(const FMaterialRenderProxy& MaterialRenderProxy, const FMaterial& Material, bool bUseWantedMips, TMap<const FMaterialRenderProxy*, int32>& Cache)
{
#if !UE_BUILD_SHIPPING
	TRACE_CPUPROFILER_EVENT_SCOPE(ComputeTextureStreamingDeficit);

	// Cache by FMaterialRenderProxy
	const FMaterialRenderProxy* CacheKey = &MaterialRenderProxy;
	if (int32* Cached = Cache.Find(CacheKey))
	{
		return *Cached;
	}

	int32 Result = ComputeTextureStreamingDeficitForMaterial(MaterialRenderProxy, Material, bUseWantedMips);
	Cache.Add(CacheKey, Result);
	return Result;
#else
	return 0;
#endif
}

/** Compute mesh LOD streaming deficit from the scene proxy. */
static int32 ComputeMeshStreamingDeficit(const FPrimitiveSceneProxy* PrimitiveSceneProxy, bool bUseWantedMips)
{
#if !UE_BUILD_SHIPPING
	TRACE_CPUPROFILER_EVENT_SCOPE(ComputeMeshStreamingDeficit);
	if (!PrimitiveSceneProxy)
	{
		return 0;
	}

	if (bUseWantedMips)
	{
		uint8 Deficit = PrimitiveSceneProxy->GetStreamingLODWantedDeficit();
		return FMath::Clamp((int32)Deficit, 0, NumLODColorationColors - 1);
	}
	else
	{
		// Absolute residency: FirstLODIdx == number of missing LODs from the top
		uint8 FirstAvailableLOD = PrimitiveSceneProxy->GetCurrentFirstLODIdx_RenderThread();
		return FMath::Clamp((int32)FirstAvailableLOD, 0, NumLODColorationColors - 1);
	}
#else
	return 0;
#endif
}

/** Whether the mode accumulates shader cost (shader complexity and quad overdraw modes), the modes that draw projected decals. */
static bool IsComplexityMode(EDebugViewShaderMode InDebugViewMode)
{
	return InDebugViewMode == DVSM_ShaderComplexity
		|| InDebugViewMode == DVSM_ShaderComplexityContainedQuadOverhead
		|| InDebugViewMode == DVSM_ShaderComplexityBleedingQuadOverhead
		|| InDebugViewMode == DVSM_QuadComplexity;
}

void FDebugViewModeMeshProcessor::AddMeshBatch(const FMeshBatch& RESTRICT MeshBatch, uint64 BatchElementMask, const FPrimitiveSceneProxy* RESTRICT PrimitiveSceneProxy, int32 StaticMeshId)
{
	// Like the base pass: visibility also adds the primitives that only render to custom depth.
	if (!DebugViewModeInterface || (PrimitiveSceneProxy && !PrimitiveSceneProxy->ShouldRenderInMainPass()))
	{
		return;
	}

	const FMaterialRenderProxy* MaterialRenderProxy = MeshBatch.MaterialRenderProxy;
	const FMaterial* BatchMaterial = MaterialRenderProxy->GetMaterialNoFallback(FeatureLevel);
	if (!BatchMaterial)
	{
		return;
	}

	const FMaterial* Material = BatchMaterial;

	// The box of a projected decal is not a surface, it only stands for the pixels the decal shader runs on.
	const bool bProjectedDecal = PrimitiveSceneProxy && PrimitiveSceneProxy->IsProjectedDecal();
	if (bProjectedDecal && !IsComplexityMode(DebugViewMode))
	{
		return;
	}

	FVertexFactoryType* VertexFactoryType = MeshBatch.VertexFactory->GetType();

	FMaterialShaderTypes ShaderTypes;
	DebugViewModeInterface->AddShaderTypes(FeatureLevel, VertexFactoryType, ShaderTypes);
	if (!Material->ShouldCacheShaders(ShaderTypes, VertexFactoryType))
	{
		return;
	}

	FMaterialShaders Shaders;
	if (!Material->TryGetShaders(ShaderTypes, VertexFactoryType, Shaders))
	{
		return;
	}

	TMeshProcessorShaders<FDebugViewModeVS,	FDebugViewModePS> DebugViewModePassShaders;
	Shaders.TryGetVertexShader(DebugViewModePassShaders.VertexShader);
	Shaders.TryGetPixelShader(DebugViewModePassShaders.PixelShader);

	const FMeshDrawingPolicyOverrideSettings OverrideSettings = ComputeMeshOverrideSettings(MeshBatch);
	ERasterizerFillMode MeshFillMode = ComputeMeshFillMode(*BatchMaterial, OverrideSettings);
	ERasterizerCullMode MeshCullMode = ComputeMeshCullMode(*BatchMaterial, OverrideSettings);
	const bool bDitheredLODTransition = MeshBatch.bDitheredLODTransition && MeshBatch.CachedLODDither != FMeshBatch::EDitherState::None;

	FMeshPassProcessorRenderState DrawRenderState;
	FDebugViewModeInterface::FRenderState InterfaceRenderState;
	// Masked materials are in the depth prepass when it draws every object, or when the platform masks in the early pass (the base pass
	// depth-tests equal then too). DDM_AllOccluders leaves out non-occluders, which would fail an equal depth test.
	const bool bHasDepthPrepassForMaskedMaterial = Scene
		&& Scene->GetShadingPath() == EShadingPath::Deferred
		&& (Scene->GetEarlyZPassMode() >= DDM_AllOpaque || MaskedInEarlyPass(Scene->GetShaderPlatform()));
	DebugViewModeInterface->SetDrawRenderState(DebugViewMode, BatchMaterial->GetBlendMode(), InterfaceRenderState, bHasDepthPrepassForMaskedMaterial, bDitheredLODTransition);
	DrawRenderState.SetBlendState(InterfaceRenderState.BlendState);
	DrawRenderState.SetDepthStencilState(InterfaceRenderState.DepthStencilState);

	if (bProjectedDecal)
	{
		// Decal materials are translucent, so the box draws after the opaque meshes of the pass wrote their depth.
		FRHIDepthStencilState* DepthStencilState = nullptr;
		GetProjectedDecalBoxRenderState(MeshBatch, MeshFillMode, MeshCullMode, DepthStencilState);
		DrawRenderState.SetDepthStencilState(DepthStencilState);
	}

	int32 DebugLODIndex = MeshBatch.VisualizeLODIndex;
	switch (LODSource)
	{
	case EDebugViewLODSource::StreamingTextureDeficit:
		DebugLODIndex = ComputeTextureStreamingDeficit(*MaterialRenderProxy, *Material, /*bUseWantedMips=*/ true, TextureStreamingDeficitCache);
		break;
	case EDebugViewLODSource::StreamingTextureResidency:
		DebugLODIndex = ComputeTextureStreamingDeficit(*MaterialRenderProxy, *Material, /*bUseWantedMips=*/ false, TextureStreamingDeficitCache);
		break;
	case EDebugViewLODSource::StreamingMeshLODDeficit:
		DebugLODIndex = ComputeMeshStreamingDeficit(PrimitiveSceneProxy, /*bUseWantedMips=*/ true);
		break;
	case EDebugViewLODSource::StreamingMeshLODResidency:
		DebugLODIndex = ComputeMeshStreamingDeficit(PrimitiveSceneProxy, /*bUseWantedMips=*/ false);
		break;
	case EDebugViewLODSource::HLOD:
		DebugLODIndex = MeshBatch.VisualizeHLODIndex;
		break;
	default:
		break;
	}

	FDebugViewModeShaderElementData ShaderElementData(
		*MaterialRenderProxy,
		*Material,
		DebugViewMode,
		ViewIfDynamicMeshCommand ? ViewIfDynamicMeshCommand->ViewMatrices.GetViewOrigin() : FVector::ZeroVector,
		DebugLODIndex,
		(ViewIfDynamicMeshCommand && ViewIfDynamicMeshCommand->Family->EngineShowFlags.As<FVisualizeShowFlags>().VisualizeGPUSkinCache) ? MeshBatch.Elements[0].SkinCacheDebugColor : FColor::White,
		ViewModeParam,
		ViewModeParamName);

	// Shadermap can be null while shaders are compiling.
	UpdateInstructionCount(ShaderElementData, BatchMaterial, VertexFactoryType);

	ShaderElementData.InitializeMeshMaterialData(ViewIfDynamicMeshCommand, PrimitiveSceneProxy, MeshBatch, StaticMeshId, true);

	// Opaque meshes first, then masked, then translucent: the opaque meshes write depth, which the others may only test against. The pass
	// is then occluded by its own opaque meshes, also when it starts from an incomplete depth prepass.
	FMeshDrawCommandSortKey SortKey;
	SortKey.BasePass.VertexShaderHash = DebugViewModePassShaders.VertexShader.GetSortKey() & 0xFFFF;
	SortKey.BasePass.PixelShaderHash = DebugViewModePassShaders.PixelShader.GetSortKey();
	SortKey.BasePass.Background = 0;
	const EBlendMode BlendMode = BatchMaterial->GetBlendMode();
	SortKey.BasePass.Masked = IsTranslucentBlendMode(BlendMode) ? 2 : (IsMaskedBlendMode(BlendMode) ? 1 : 0);

	BuildMeshDrawCommands(
		MeshBatch,
		BatchElementMask,
		PrimitiveSceneProxy,
		*MaterialRenderProxy,
		*Material,
		DrawRenderState,
		DebugViewModePassShaders,
		MeshFillMode,
		MeshCullMode,
		SortKey,
		EMeshPassFeatures::Default,
		ShaderElementData);
}

void FDebugViewModeMeshProcessor::UpdateInstructionCount(FDebugViewModeShaderElementData& OutShaderElementData, const FMaterial* InBatchMaterial, FVertexFactoryType* InVertexFactoryType)
{
	check(InBatchMaterial && InVertexFactoryType);

	if (Scene)
	{
		if (InBatchMaterial->IsDeferredDecal())
		{
			// Decal materials have no base pass shaders, their cost is that of the decal shaders.
			GetDecalShaderInstructionCounts(ShaderPlatform, *InBatchMaterial, InVertexFactoryType, OutShaderElementData.NumVSInstructions, OutShaderElementData.NumPSInstructions);
			OutShaderElementData.NumCSInstructions = 0;
		}
		else if (Scene->GetShadingPath() == EShadingPath::Deferred)
		{
			FMaterialShaderTypes ShaderTypes;
			ShaderTypes.AddShaderType<TBasePassVS<TUniformLightMapPolicy<LMP_NO_LIGHTMAP>>>();

			ShaderTypes.AddShaderType<TBasePassPS<TUniformLightMapPolicy<LMP_NO_LIGHTMAP>, GBL_Default>>();

			FMaterialShaders Shaders;
			if (InBatchMaterial->TryGetShaders(ShaderTypes, InVertexFactoryType, Shaders))
			{
#if WITH_EDITOR
				if (UsesInstructionCounts(DebugViewMode))
				{
					// Cooked editor: cooked shaders have no instruction count, have them compiled.
					UE::MaterialOnDemandShaders::RequestRecompileOfCookedShaders(*InBatchMaterial, InVertexFactoryType, Shaders);
				}
#endif
				OutShaderElementData.NumVSInstructions = Shaders.Shaders[SF_Vertex]->GetNumInstructions();
				OutShaderElementData.NumPSInstructions = Shaders.Shaders[SF_Pixel]->GetNumInstructions();

				if (IsForwardShadingEnabled(ShaderPlatform) && !IsTranslucentBlendMode(*InBatchMaterial))
				{
					const bool bLit = InBatchMaterial->GetShadingModels().IsLit();

					// Those numbers are taken from a simple material where common inputs are bound to vector parameters (to prevent constant optimizations).
					OutShaderElementData.NumVSInstructions -= GShaderComplexityBaselineForwardVS - GShaderComplexityBaselineDeferredVS;
					OutShaderElementData.NumPSInstructions -= bLit ? (GShaderComplexityBaselineForwardPS - GShaderComplexityBaselineDeferredPS) : (GShaderComplexityBaselineForwardUnlitPS - GShaderComplexityBaselineDeferredUnlitPS);
				}

				OutShaderElementData.NumVSInstructions = FMath::Max<int32>(0, OutShaderElementData.NumVSInstructions);
				OutShaderElementData.NumPSInstructions = FMath::Max<int32>(0, OutShaderElementData.NumPSInstructions);
				OutShaderElementData.NumCSInstructions = 0;
			}
		}
		else // EShadingPath::Mobile
		{
			TShaderRef<TMobileBasePassVSPolicyParamType<FUniformLightMapPolicy>> MobileVS;
			TShaderRef<TMobileBasePassPSPolicyParamType<FUniformLightMapPolicy>> MobilePS;
			if (MobileBasePass::GetShaders(FUniformLightMapPolicy(LMP_NO_LIGHTMAP), MobileBasePass::GetLocalLightSetting(*InBatchMaterial, ShaderPlatform), *InBatchMaterial, InVertexFactoryType, MobileVS, MobilePS))
			{
				OutShaderElementData.NumVSInstructions = MobileVS.IsValid() ? MobileVS->GetNumInstructions() : 0;
				OutShaderElementData.NumPSInstructions = MobilePS.IsValid() ? MobilePS->GetNumInstructions() : 0;
				OutShaderElementData.NumCSInstructions = 0;
			}

			if (IsMobileDeferredShadingEnabled(ShaderPlatform) == false)
			{
				OutShaderElementData.NumVSInstructions -= GShaderComplexityBaselineMobileForwardVS - GShaderComplexityBaselineMobileDeferredVS;
				OutShaderElementData.NumPSInstructions -= InBatchMaterial->GetShadingModels().IsLit() ?
					(GShaderComplexityBaselineMobileForwardPS - GShaderComplexityBaselineMobileDeferredPS) : 
					(GShaderComplexityBaselineMobileForwardUnlitPS - GShaderComplexityBaselineMobileDeferredUnlitPS);

				OutShaderElementData.NumVSInstructions = FMath::Max(OutShaderElementData.NumVSInstructions, 0);
				OutShaderElementData.NumPSInstructions = FMath::Max(OutShaderElementData.NumPSInstructions, 0);
			}

			if (IsMaskedBlendMode(*InBatchMaterial) && !MaskedInEarlyPass(ShaderPlatform))
			{
				OutShaderElementData.NumPSInstructions *= GShaderComplexityMobileMaskedCostMultiplier;
			}
		}
		
#if WITH_EDITOR
		InBatchMaterial->GetRenderingThreadShaderMap()->GetEstimatedLWCFuncUsageComplexity(
			OutShaderElementData.LWCComplexityVS, OutShaderElementData.LWCComplexityPS, OutShaderElementData.LWCComplexityCS);
#endif
	}
}

void FDebugViewModeImplementation::AddShaderTypes(ERHIFeatureLevel::Type InFeatureLevel,
	const FVertexFactoryType* InVertexFactoryType,
	FMaterialShaderTypes& OutShaderTypes) const
{
	OutShaderTypes.AddShaderType<FDebugViewModeVS>();
	OutShaderTypes.AddShaderType<FDebugViewModePS>();
}

float GMaxLWCComplexity = 40000.0f; // Arbitrary, chosen to make contrast visible
static FAutoConsoleVariableRef CVarMaxLWCComplexity(
	TEXT("r.ShaderComplexity.MaxLWCComplexity"),
	GMaxLWCComplexity,
	TEXT("Value used for scaling the material LWC usage visualization"));

void FDebugViewModeImplementation::GetDebugViewModeShaderBindings(
	const FDebugViewModePS& Shader,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	const FMaterialRenderProxy& MaterialRenderProxy,
	const FMaterial& Material,
	EDebugViewShaderMode DebugViewMode,
	const FVector& ViewOrigin,
	int32 VisualizeLODIndex,
	const FColor& SkinCacheDebugColor,
	int32 VisualizeElementIndex,
	int32 NumVSInstructions,
	int32 NumPSInstructions,
	int32 LWCComplexityVS,
	int32 LWCComplexityPS,
	int32 ViewModeParam,
	FName ViewModeParamName,
	FMeshDrawSingleShaderBindings& ShaderBindings) const
{
	FVector4f OneOverCPUTexCoordScales[TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL / 4];
	FIntVector4 TexCoordIndices[TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL / 4];
	FVector4 WorldUVDensities {};
	FVector4f NormalizedComplexityValue {};
	FIntPoint AnalysisParameter {};
	const float PrimitiveAlpha = (!PrimitiveSceneProxy || PrimitiveSceneProxy->IsSelected()) ? 1.f : .2f;
	const int32 TexCoordAnalysisIndex = ViewModeParam >= 0 ? FMath::Clamp<int32>(ViewModeParam, 0, MAX_TEXCOORDS - 1) : -1;
	float CPULogDistance = -1.0f;
	int32 bShowQuadOverdraw = 0;
	const int32 boolOutputQuadOverdraw = (DebugViewMode == DVSM_QuadComplexity) || (DebugViewMode == DVSM_ShaderComplexityContainedQuadOverhead) ? 1 : 0;
	const int32 LODIndex = FMath::Clamp(VisualizeLODIndex, 0, NumLODColorationColors - 1);

	FMemory::Memzero(OneOverCPUTexCoordScales); // 0 remap to irrelevant data.
	FMemory::Memzero(TexCoordIndices);

	// Gather Data
#if WITH_EDITORONLY_DATA
	if (PrimitiveSceneProxy)
	{
		PrimitiveSceneProxy->GetMaterialTextureScales(VisualizeLODIndex, VisualizeElementIndex, nullptr, OneOverCPUTexCoordScales, TexCoordIndices);
		PrimitiveSceneProxy->GetMeshUVDensities(VisualizeLODIndex, VisualizeElementIndex, WorldUVDensities);

		float Distance = 0;
		if (PrimitiveSceneProxy->GetPrimitiveDistance(VisualizeLODIndex, VisualizeElementIndex, ViewOrigin, Distance))
		{
			// Because the streamer use FMath::FloorToFloat, here we need to use -1 to have a useful result.
			CPULogDistance = FMath::Max<float>(0.f, FMath::Log2(FMath::Max<float>(1.f, Distance)));
		}
	}
#endif

	if (DebugViewMode == DVSM_OutputMaterialTextureScales || DebugViewMode == DVSM_MaterialTextureScaleAccuracy)
	{
		const bool bOutputScales = DebugViewMode == DVSM_OutputMaterialTextureScales;
		const int32 AnalysisIndex = ViewModeParam >= 0 ? FMath::Clamp<int32>(ViewModeParam, 0, TEXSTREAM_MAX_NUM_TEXTURES_PER_MATERIAL - 1) : -1;
		AnalysisParameter = FIntPoint(bOutputScales ? -1 : AnalysisIndex, bOutputScales ? 1 : 0);
	}
	else if (DebugViewMode == DVSM_RequiredTextureResolution)
	{
		int32 AnalysisIndex = INDEX_NONE;
		int32 TextureResolution = 64;
		FMaterialRenderContext MaterialContext(&MaterialRenderProxy, Material, nullptr);
		const FMaterialUniformView UniformExpressions = Material.GetUniforms();
		EMaterialTextureParameterType TextureTypes[] = { EMaterialTextureParameterType::Standard2D, EMaterialTextureParameterType::Virtual };
		if (ViewModeParam != INDEX_NONE && ViewModeParamName == NAME_None) // If displaying texture per texture indices
		{
			for (EMaterialTextureParameterType TextureType : TextureTypes)
			{
				for (int32 ParameterIndex = 0; ParameterIndex < UniformExpressions.GetNumTextures(TextureType); ++ParameterIndex)
				{
					const FMaterialTextureParameterInfo& Parameter = UniformExpressions.GetTextureParameter(TextureType, ParameterIndex);
					if (Parameter.TextureIndex == ViewModeParam)
					{
						const UTexture* Texture = nullptr;
						UniformExpressions.GetTextureValue(TextureType, ParameterIndex, MaterialContext, Material, Texture);
						if (Texture && Texture->GetResource())
						{
							AnalysisIndex = ViewModeParam;

							if (Texture->IsStreamable())
							{
								TextureResolution = 1 << FMath::Max((Texture->GetResource()->GetCurrentMipCount() - 1), 0);
							}
							else
							{
								TextureResolution = FMath::Max(Texture->GetResource()->GetSizeX(), Texture->GetResource()->GetSizeY());
							}
						}
					}
				}
			}
		}
		else if (ViewModeParamName != NAME_None) // Otherwise show only texture matching the given name
		{
			for (EMaterialTextureParameterType TextureType : TextureTypes)
			{
				for (int32 ParameterIndex = 0; ParameterIndex < UniformExpressions.GetNumTextures(TextureType); ++ParameterIndex)
				{
					const UTexture* Texture = nullptr;
					UniformExpressions.GetTextureValue(TextureType, ParameterIndex, MaterialContext, Material, Texture);
					if (Texture && Texture->GetResource() && Texture->GetFName() == ViewModeParamName)
					{
						const FMaterialTextureParameterInfo& Parameter = UniformExpressions.GetTextureParameter(TextureType, ParameterIndex);
						AnalysisIndex = Parameter.TextureIndex;

						if (Texture->IsStreamable())
						{
							TextureResolution = 1 << FMath::Max((Texture->GetResource()->GetCurrentMipCount() - 1), 0);
						}
						else
						{
							TextureResolution = FMath::Max(Texture->GetResource()->GetSizeX(), Texture->GetResource()->GetSizeY());
						}
					}
				}
			}
		}

		AnalysisParameter = FIntPoint(AnalysisIndex, TextureResolution);
	}

	if (DebugViewMode == DVSM_QuadComplexity)
	{
		NormalizedComplexityValue = FVector4f(NormalizedQuadComplexityValue);
		bShowQuadOverdraw = true;
	}
	else if (DebugViewMode == DVSM_LWCComplexity)
	{
		// Set minimum complexity to 1, to differentiate between 0 cost and missing data
		LWCComplexityPS++;
		LWCComplexityVS++;
		NormalizedComplexityValue = FVector4f(LWCComplexityPS, LWCComplexityVS, 0.f, 0.f) / GMaxLWCComplexity;
		bShowQuadOverdraw = false;
	}
	else if (DebugViewMode == DVSM_ShadowCasters)
	{
		bShowQuadOverdraw = false;
	}
	else
	{
		// normalize the complexity so we can fit it in a low precision scene color which is necessary on some platforms
		// late value is for overdraw which can be problematic with a low precision float format, at some point the precision isn't there any more and it doesn't accumulate
		const float NormalizeMul = 1.0f / GetMaxShaderComplexityCount(Material.GetFeatureLevel());
		NormalizedComplexityValue = FVector4f(NumPSInstructions * NormalizeMul, NumVSInstructions * NormalizeMul, 1 / 32.0f);

		bShowQuadOverdraw = DebugViewMode != DVSM_ShaderComplexity ? 1 : 0;
	}

	// Bind Data
	ShaderBindings.Add(Shader.OneOverCPUTexCoordScalesParameter, OneOverCPUTexCoordScales);
	ShaderBindings.Add(Shader.TexCoordIndicesParameter, TexCoordIndices);
	ShaderBindings.Add(Shader.CPUTexelFactorParameter, FVector4f(WorldUVDensities));
	ShaderBindings.Add(Shader.NormalizedComplexity, NormalizedComplexityValue);
	ShaderBindings.Add(Shader.AnalysisParamsParameter, AnalysisParameter);
	ShaderBindings.Add(Shader.PrimitiveAlphaParameter, PrimitiveAlpha);
	ShaderBindings.Add(Shader.PrimitiveBlendModeParameter, (int)Material.GetBlendMode());
	ShaderBindings.Add(Shader.TexCoordAnalysisIndexParameter, TexCoordAnalysisIndex);
	ShaderBindings.Add(Shader.CPULogDistanceParameter, CPULogDistance);
	ShaderBindings.Add(Shader.ShowQuadOverdraw, bShowQuadOverdraw);
	ShaderBindings.Add(Shader.LODIndexParameter, LODIndex);
	ShaderBindings.Add(Shader.SkinCacheDebugColorParameter, FVector3f(SkinCacheDebugColor.R / 255.f, SkinCacheDebugColor.G / 255.f, SkinCacheDebugColor.B / 255.f));
	ShaderBindings.Add(Shader.OutputQuadOverdrawParameter, boolOutputQuadOverdraw);
	ShaderBindings.Add(Shader.VisualizeModeParameter, DebugViewMode);
}

FMeshPassProcessor* CreateDebugViewModePassProcessor(ERHIFeatureLevel::Type InFeatureLevel, const FScene* Scene, const FSceneView* InViewIfDynamicMeshCommand, FMeshPassDrawListContext* InDrawListContext)
{
	const ERHIFeatureLevel::Type FeatureLevel = InViewIfDynamicMeshCommand ? InViewIfDynamicMeshCommand->GetFeatureLevel() : InFeatureLevel;
	return new FDebugViewModeMeshProcessor(Scene, FeatureLevel, InViewIfDynamicMeshCommand, false, InDrawListContext);
}

FRegisterPassProcessorCreateFunction RegisterDebugViewModeMobilePass(&CreateDebugViewModePassProcessor, EShadingPath::Mobile, EMeshPass::DebugViewMode, EMeshPassFlags::MainView);
FRegisterPassProcessorCreateFunction RegisterDebugViewModePass(&CreateDebugViewModePassProcessor, EShadingPath::Deferred, EMeshPass::DebugViewMode, EMeshPassFlags::MainView);

void InitDebugViewModeInterface()
{
	FDebugViewModeInterface::SetInterface(new FDebugViewModeImplementation());
}

#else // !WITH_DEBUG_VIEW_MODES

bool HasDebugViewPass(const FSceneViewFamily& ViewFamily)
{
	return false;
}

EDebugViewShaderMode GetDebugViewPassMode(const FSceneView& View)
{
	return DVSM_None;
}

EDebugViewLODSource GetDebugViewPassLODSource(const FSceneView& View)
{
	return EDebugViewLODSource::None;
}

const FInstancedStruct& GetDebugViewPassParameters(const FSceneView& View)
{
	static const FInstancedStruct NoParameters;
	return NoParameters;
}

void RenderDebugViewMode(
	FRDGBuilder& GraphBuilder, 
	TArrayView<FViewInfo> Views, 
	FRDGTextureRef QuadOverdrawTexture, 
	FRDGTextureRef InstanceIdTexture, 
	const FRenderTargetBinding& SceneColorRTBinding, 
	const FDepthStencilBinding& SceneDepthBinding,
	TConstArrayView<FSampledTexturesPick> SampledTexturesPicks)
{}

#endif // WITH_DEBUG_VIEW_MODES
