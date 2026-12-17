// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShadowCastersVisualization.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "DebugViewModeVisualizationInternal.h"
#include "GlobalShader.h"
#include "Rendering/NaniteStreamingManager.h"
#include "Visualization/Legend.h"
#include "SceneRendering.h"
#include "SceneUniformBuffer.h"
#include "VirtualShadowMaps/VirtualShadowMapArray.h"
#include "VisualizationDataLegendEntry.h"

namespace UE::Renderer::ShadowCasters
{
	namespace
	{
		enum class EShadowCastersMode : uint8
		{
			Far = 0,
			Cached = 1,
			MAX,
		};

		void AddLegendCanvas(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FString& HeaderLabel,
			TConstArrayView<FVisualizationDataLegendEntry> Entries)
		{
			const FVector2f LegendAnchorPosition(Output.ViewRect.Min.X + 8, Output.ViewRect.Max.Y - 100);
			const FVector2f LegendSize(100.0f, 30.0f);
			TArray<FVisualizationDataLegendEntry, SceneRenderingAllocator> LegendEntries(Entries);

			FScreenPassRenderTarget LegendOutput = Output;
			LegendOutput.LoadAction = ERenderTargetLoadAction::ELoad;
			AddLegendCanvasPass(GraphBuilder, View, LegendOutput, HeaderLabel, LegendAnchorPosition, LegendSize, LegendEntries);
		}
	}

	class FVisualizeShadowCastersPS : public FGlobalShader
	{
	public:
		DECLARE_GLOBAL_SHADER(FVisualizeShadowCastersPS);
		SHADER_USE_PARAMETER_STRUCT(FVisualizeShadowCastersPS, FGlobalShader);

		class FModeDim                : SHADER_PERMUTATION_ENUM_CLASS("SHADOW_CASTERS_MODE", EShadowCastersMode);
		class FUseNaniteVisBufferDim  : SHADER_PERMUTATION_BOOL("USE_NANITE_VISBUFFER");
		class FUseVsmRichClassifierDim: SHADER_PERMUTATION_BOOL("USE_VSM_RICH_CLASSIFIER");
		using FPermutationDomain = TShaderPermutationDomain<FModeDim, FUseNaniteVisBufferDim, FUseVsmRichClassifierDim>;

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER_STRUCT_INCLUDE(FViewShaderParameters, View)
			SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
			SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FVirtualShadowMapUniformParameters, VirtualShadowMap)
			SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, InstanceIdTexture)
			SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ShadingTexture)
			SHADER_PARAMETER_RDG_TEXTURE(Texture2D<UlongType>, VisBuffer64)
			SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, VisibleClustersSWHW)
			SHADER_PARAMETER(FIntVector4, PageConstants) // Required by the Nanite cluster decode (NaniteDataDecode.ush) on the USE_NANITE_VISBUFFER path.
			SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, ClusterPageData)
			RENDER_TARGET_BINDING_SLOTS()
		END_SHADER_PARAMETER_STRUCT()

		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
		{
			const FPermutationDomain PermutationVector(Parameters.PermutationId);

			if (PermutationVector.Get<FUseNaniteVisBufferDim>() && !DoesPlatformSupportNanite(Parameters.Platform))
			{
				return false;
			}

			// DVSM_ShadowCasters never runs on mobile so skip the permutation
			if (PermutationVector.Get<FModeDim>() == EShadowCastersMode::Cached && IsMobilePlatform(Parameters.Platform))
			{
				return false;
			}

			if (PermutationVector.Get<FUseVsmRichClassifierDim>())
			{
				if (PermutationVector.Get<FModeDim>() != EShadowCastersMode::Cached)
				{
					return false;
				}
				if (!DoesPlatformSupportVirtualShadowMaps(Parameters.Platform))
				{
					return false;
				}
			}

			return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::ES3_1);
		}

		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("VF_SUPPORTS_PRIMITIVE_SCENE_DATA"), 1);

			FVirtualShadowMapArray::SetShaderDefines(OutEnvironment);

			const FPermutationDomain PermutationVector(Parameters.PermutationId);
			if (PermutationVector.Get<FUseVsmRichClassifierDim>())
			{
				// Required for FNaniteView / FInstanceViewData.
				OutEnvironment.SetDefine(TEXT("NANITE_USE_VIEW_UNIFORM_BUFFER"), 1);
			}
		}
	};

	IMPLEMENT_GLOBAL_SHADER(FVisualizeShadowCastersPS, "/Engine/Private/PostProcessVisualizeShadowCasters.usf", "MainPS", SF_Pixel);

	FScreenPassTexture AddClassifyPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FClassifyInputs& Inputs)
	{
		check(Inputs.Shading.IsValid());
		check(Inputs.InstanceIds);

		const EShadowCastersMode Mode = Inputs.bFarShadowCasters ? EShadowCastersMode::Far : EShadowCastersMode::Cached;
		const bool bUseNaniteVisBuffer = Inputs.NaniteVisBuffer64 && Inputs.NaniteVisibleClustersSWHW && DoesPlatformSupportNanite(View.GetShaderPlatform());
		const bool bUseVsmRichClassifier = Mode == EShadowCastersMode::Cached && Inputs.VirtualShadowMap;

		const FRDGTextureDesc OutputDesc = FRDGTextureDesc::Create2D(Inputs.Shading.Texture->Desc.Extent, PF_FloatRGBA, FClearValueBinding::Black,
			TexCreate_ShaderResource | TexCreate_RenderTargetable);
		const FScreenPassTexture Output(GraphBuilder.CreateTexture(OutputDesc, Inputs.bFarShadowCasters ? TEXT("Shadow.FarCasters") : TEXT("Shadow.Virtual.Casters")),
			Inputs.Shading.ViewRect);

		FRDGTextureRef VisBuffer64 = Inputs.NaniteVisBuffer64;
		if (!bUseNaniteVisBuffer)
		{
			const FRDGTextureDesc DummyDesc = FRDGTextureDesc::Create2D(FIntPoint(1, 1), PF_R32G32_UINT, FClearValueBinding::Black, TexCreate_ShaderResource);
			VisBuffer64 = GraphBuilder.CreateTexture(DummyDesc, TEXT("VisualizeShadowCasters.VisBuffer64Dummy"));
		}

		FVisualizeShadowCastersPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeShadowCastersPS::FParameters>();
		PassParameters->View = View.GetShaderParameters();
		PassParameters->Scene = View.GetSceneUniforms().GetBuffer(GraphBuilder);
		// Null when the rich classifier permutation isn't used, which doesn't reference it.
		PassParameters->VirtualShadowMap = bUseVsmRichClassifier ? Inputs.VirtualShadowMap : nullptr;
		PassParameters->InstanceIdTexture = Inputs.InstanceIds;
		PassParameters->ShadingTexture = Inputs.Shading.Texture;
		PassParameters->VisBuffer64 = VisBuffer64;
		PassParameters->VisibleClustersSWHW = GraphBuilder.CreateSRV(bUseNaniteVisBuffer ? Inputs.NaniteVisibleClustersSWHW : GSystemTextures.GetDefaultByteAddressBuffer(GraphBuilder, 4u));
		PassParameters->PageConstants = bUseNaniteVisBuffer ? Inputs.NanitePageConstants : FIntVector4(ForceInitToZero);
		PassParameters->ClusterPageData = bUseNaniteVisBuffer
			? Nanite::GStreamingManager.GetClusterPageDataSRV(GraphBuilder)
			: GraphBuilder.CreateSRV(GSystemTextures.GetDefaultByteAddressBuffer(GraphBuilder, 4u));
		PassParameters->RenderTargets[0] = FRenderTargetBinding(Output.Texture, ERenderTargetLoadAction::ENoAction);

		FVisualizeShadowCastersPS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FVisualizeShadowCastersPS::FModeDim>(Mode);
		PermutationVector.Set<FVisualizeShadowCastersPS::FUseNaniteVisBufferDim>(bUseNaniteVisBuffer);
		PermutationVector.Set<FVisualizeShadowCastersPS::FUseVsmRichClassifierDim>(bUseVsmRichClassifier);
		TShaderMapRef<FVisualizeShadowCastersPS> PixelShader(View.ShaderMap, PermutationVector);

		// The instance IDs and visibility buffer are read at the output pixel, so the output has the input's extent and view rect.
		const FScreenPassTextureViewport Viewport(Output);
		AddDrawScreenPass(GraphBuilder, RDG_EVENT_NAME("ClassifyShadowCasters"), View, Viewport, Viewport, PixelShader, PassParameters);

		return Output;
	}

	TRDGUniformBufferRef<FVirtualShadowMapUniformParameters> GetVirtualShadowMapClassifier(const FSceneRenderer& Renderer, int32 ViewIndex, bool bFarShadowCasters)
	{
		if (bFarShadowCasters || !DoesPlatformSupportVirtualShadowMaps(Renderer.Views[ViewIndex].GetShaderPlatform()))
		{
			return nullptr;
		}

		// Without rendered virtual shadow maps (e.g. r.Shadow.Virtual.Enable 0), the uniform buffer is a dummy.
		if (!Renderer.VirtualShadowMapArray.IsAllocated())
		{
			return nullptr;
		}
		return Renderer.VirtualShadowMapArray.GetUniformBuffer(ViewIndex);
	}

	void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, bool bFarShadowCasters, bool bVirtualShadowMapClassifier)
	{
		if (bFarShadowCasters)
		{
			const FVisualizationDataLegendEntry Entries[] =
			{
				{ NSLOCTEXT("RenderingVisualizationUtils", "FarShadowCastersCasts",  "Casts Far Shadow"),         FLinearColor(0.0f, 0.7f, 0.0f)    },
				{ NSLOCTEXT("RenderingVisualizationUtils", "FarShadowCastersNoCast", "Does Not Cast Far Shadow"), FLinearColor(0.35f, 0.35f, 0.35f) },
			};
			AddLegendCanvas(GraphBuilder, View, Output, TEXT("Far Shadow Casters"), Entries);
		}
		else if (bVirtualShadowMapClassifier)
		{
			const FVisualizationDataLegendEntry Entries[] =
			{
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersStatic",              "Static, Not Invalidating"),    FLinearColor(0.0f, 1.0f, 0.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersStaticInvalidating",  "Static, Invalidating"),        FLinearColor(1.0f, 0.0f, 0.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDynamic",             "Dynamic, Not Invalidating"),   FLinearColor(0.0f, 1.0f, 1.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDynamicInvalidating", "Dynamic, Invalidating"),       FLinearColor(0.5f, 0.0f, 0.5f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDynamicMaybe",        "Dynamic, Maybe Invalidating"), FLinearColor(0.0f, 0.0f, 1.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersContact",             "Contact Shadow"),              FLinearColor(1.0f, 1.0f, 0.0f) },
			};
			AddLegendCanvas(GraphBuilder, View, Output, TEXT("Shadow Casters"), Entries);
		}
		else
		{
			const FVisualizationDataLegendEntry Entries[] =
			{
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDegradedCasts",   "Casts Shadow"),        FLinearColor(0.0f, 1.0f, 0.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDegradedContact", "Contact Shadow Only"), FLinearColor(1.0f, 1.0f, 0.0f) },
				{ NSLOCTEXT("RenderingVisualizationUtils", "ShadowCastersDegradedNone",    "No Shadow"),           FLinearColor(0.5f, 0.5f, 0.5f) },
			};
			AddLegendCanvas(GraphBuilder, View, Output, TEXT("Shadow Casters (VSM disabled - degraded)"), Entries);
		}
	}
}

#if UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES

#define LOCTEXT_NAMESPACE "ShadowCastersVisualization"

namespace UE::Renderer::ShadowCasters
{
	using DebugViewModes::Private::FEndpointMode;

	TConstArrayView<FEndpointMode> GetEndpointModes()
	{
		using namespace UE::Renderer::DebugViewModes;

		static const FEndpointMode EndpointModes[] =
		{
			{
				.Mode = DVSM_ShadowCasters,
				.Endpoint = ShadowCastersEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"How the opaque and masked instances cast shadows, classified with the virtual shadow maps rendered this frame.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color of the instance's class, times a simple shading of the surface (1 for Nanite geometry).\n"
					"      With virtual shadow maps: green static, red static invalidating the shadow cache, cyan dynamic,\n"
					"      purple (0.5, 0, 0.5) dynamic invalidating, blue dynamic maybe invalidating, yellow contact shadow only.\n"
					"      Without (r.Shadow.Virtual.Enable 0), by the primitive's flags: green casts shadows, yellow contact shadow only, grey (0.5) no shadow.\n"
					" A: 1 where an instance is drawn, 0 elsewhere\n"
					"Black where nothing or a translucent mesh is drawn.\n"
					"Needs a platform with virtual shadow maps. Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
			{
				.Mode = DVSM_FarShadowCasters,
				.Endpoint = FarShadowCastersEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"Whether the opaque and masked instances cast far shadows, by their primitive's flags.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color green (0, 0.7, 0) casts far shadows, grey (0.35) doesn't,\n"
					"      times a simple shading of the surface (1 for Nanite geometry)\n"
					" A: 1 where an instance is drawn, 0 elsewhere\n"
					"Black where nothing or a translucent mesh is drawn.\n"
					"Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
		};
		return EndpointModes;
	}

	void AddPassOutputs(FRDGBuilder& GraphBuilder, FIntPoint Extent, DebugViewModes::Private::FDebugViewPassOutputs& Outputs)
	{
		const FRDGTextureDesc InstanceIdsDesc = FRDGTextureDesc::Create2D(Extent, PF_R32_UINT, FClearValueBinding::None,
			TexCreate_ShaderResource | TexCreate_RenderTargetable | TexCreate_UAV);
		Outputs.InstanceIds = GraphBuilder.CreateTexture(InstanceIdsDesc, TEXT("MetaPass.InstanceIds"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Outputs.InstanceIds), 0xFFFFFFFFu);
	}

	TArray<FClassifyInputs, TInlineAllocator<1>> GetClassifyInputs(const FSceneRenderer& Renderer, const DebugViewModes::Private::FDebugViewPassOutputs& Outputs,
		EDebugViewShaderMode Mode, TConstArrayView<Nanite::FRasterResults> NaniteRasterResults)
	{
		TArray<FClassifyInputs, TInlineAllocator<1>> ViewsInputs;
		ViewsInputs.SetNum(Renderer.Views.Num());
		for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
		{
			const FViewInfo& View = Renderer.Views[ViewIndex];
			FClassifyInputs& ClassifyInputs = ViewsInputs[ViewIndex];
			ClassifyInputs.Shading = FScreenPassTexture(Outputs.Color, View.ViewRect);
			ClassifyInputs.InstanceIds = Outputs.InstanceIds;
			ClassifyInputs.bFarShadowCasters = Mode == DVSM_FarShadowCasters;

			// Nanite geometry is classified from the visibility buffer.
			if (const Nanite::FRasterResults* RasterResults = DebugViewModes::Private::FindNaniteRasterResults(NaniteRasterResults, View, ViewIndex))
			{
				ClassifyInputs.NaniteVisBuffer64 = RasterResults->VisBuffer64;
				ClassifyInputs.NaniteVisibleClustersSWHW = RasterResults->VisibleClustersSWHW;
				ClassifyInputs.NanitePageConstants = RasterResults->PageConstants;
			}
		}
		return ViewsInputs;
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, const DebugViewModes::FDebugViewPass* DrawnPass,
		TConstArrayView<FClassifyInputs> ClassifyInputs, bool bHasRayTracedOverlay)
	{
		using namespace UE::Renderer::Requests;

		for (const FEndpointMode& EndpointMode : GetEndpointModes())
		{
			for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
			{
				const FViewInfo& View = Renderer.Views[ViewIndex];
				FBroker& Broker = FBroker::Get(View);

				const TConstArrayView<const FRequest*> Requests = DebugViewModes::Private::OfferEndpoint(Broker, View, Renderer.ViewFamily, EndpointMode, DrawnPass, bHasRayTracedOverlay);
				if (Requests.IsEmpty())
				{
					continue;
				}

				if (!ClassifyInputs.IsValidIndex(ViewIndex))
				{
					DebugViewModes::Private::FailRequests(Broker, Requests, LOCTEXT("NotDrawn", "The render didn't draw the scene's meshes."));
					continue;
				}

				RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
				RDG_EVENT_SCOPE(GraphBuilder, "%s", *EndpointMode.Endpoint.ToString());

				FClassifyInputs ViewInputs = ClassifyInputs[ViewIndex];
				ViewInputs.VirtualShadowMap = GetVirtualShadowMapClassifier(Renderer, ViewIndex, ViewInputs.bFarShadowCasters);
				const FScreenPassTexture Classified = AddClassifyPass(GraphBuilder, View, ViewInputs);

				FResponseBuilder Response;
				Response.Textures.Add({ .Name = EndpointMode.Output, .Texture = Classified, .Flags = EResourceExportFlags::None });
				DebugViewModes::Private::RespondToDrawnRequests(GraphBuilder, Broker, Requests, EndpointMode, DrawnPass->Parameters, Response);
			}
		}
	}

	void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FEndpointMode& EndpointMode,
		const FScreenPassTexture& DebugView, const FScreenPassTexture& AuthoringOverlay, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
	{
		const FViewInfo& View = Renderer.Views[ViewIndex];
		DebugViewModes::Private::AddColorLayersPass(GraphBuilder, View, DebugView, AuthoringOverlay, Output, OutputEncoding);

		const bool bFarShadowCasters = EndpointMode.Mode == DVSM_FarShadowCasters;
		const bool bVirtualShadowMapClassifier = GetVirtualShadowMapClassifier(Renderer, ViewIndex, bFarShadowCasters) != nullptr;
		AddLegendPass(GraphBuilder, View, Output, bFarShadowCasters, bVirtualShadowMapClassifier);
	}
}

#undef LOCTEXT_NAMESPACE

#endif // UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES
