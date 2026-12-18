// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShadingModelVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RayTracing/RaytracingOptions.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "SceneTextureParameters.h"
#include "SceneTextures.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"

#define LOCTEXT_NAMESPACE "ShadingModelVisualization"

/** Decodes the shading model of each pixel of the GBuffer. */
class FShadingModelIDPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FShadingModelIDPS);
	SHADER_USE_PARAMETER_STRUCT(FShadingModelIDPS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetRenderTargetOutputFormat(0, PF_R8_UINT);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
		SHADER_PARAMETER(FIntPoint, ViewRectMin)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FShadingModelIDPS, "/Engine/Private/VisualizeShadingModels.usf", "ShadingModelIDPS", SF_Pixel);

/** Draws each pixel in the color of its shading model, shaded by the scene color, with the legend's color swatches. */
class FVisualizeShadingModelPS : public FGlobalShader
{
public:
	static const uint32 ShadingModelCount = 16;

	DECLARE_GLOBAL_SHADER(FVisualizeShadingModelPS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeShadingModelPS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, ShadingModelTexture)
		SHADER_PARAMETER(FIntPoint, ShadingModelMin)
		SHADER_PARAMETER(FIntPoint, ShadingModelSize)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColorTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, SceneColorSampler)
		SHADER_PARAMETER(FVector4f, SceneColorUVScaleBias)
		SHADER_PARAMETER(FVector4f, OutputToViewUV)
		SHADER_PARAMETER_SCALAR_ARRAY(uint32, ShadingModelMaskInView, [ShadingModelCount])
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

static_assert(
	sizeof(FViewInfo::ShadingModelMaskInView) * 8 == FVisualizeShadingModelPS::ShadingModelCount,
	"Number of shading model bits doesn't match the shader.");

IMPLEMENT_GLOBAL_SHADER(FVisualizeShadingModelPS, "/Engine/Private/VisualizeShadingModels.usf", "MainPS", SF_Pixel);

namespace UE::Renderer::ShadingModels
{
	static void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, bool bRendersGBuffer)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"The shading model of each pixel of the GBuffer.\n"
			"ID: R8_UINT at render resolution, an EMaterialShadingModel value\n"
			"Data: ShadingModelMask, bit N set when shading model N is rendered in the view, as tracked on the CPU\n"
			"Deferred shading only, not with Substrate's adaptive GBuffer, not in shipping builds.");

		FBroker& Broker = FBroker::Get(View);
		const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = IDEndpoint, .PrimaryOutput = IDEndpointOutput, .Description = Description });
		if (Requests.IsEmpty())
		{
			return;
		}

		const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
		if (!bRendersGBuffer || IsMobilePlatform(View.GetShaderPlatform()) || View.GetFeatureLevel() < ERHIFeatureLevel::SM5 || IsForwardShadingEnabled(View.GetShaderPlatform())
			|| (Substrate::IsSubstrateEnabled() && !Substrate::IsSubstrateBlendableGBufferEnabled(View.GetShaderPlatform())) || !SceneTextures)
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("IDUnavailable", "The shading models need the legacy GBuffer of the deferred renderer, which depth-only renders, forward shading and Substrate's adaptive GBuffer don't provide."));
			}
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "ShadingModelVisualization");

		const FIntPoint ViewSize = View.ViewRect.Size();
		const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(ViewSize, PF_R8_UINT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
		FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, TEXT("ShadingModels.ID"));

		FShadingModelIDPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FShadingModelIDPS::FParameters>();
		PassParameters->View = View.ViewUniformBuffer;
		PassParameters->SceneTextures = SceneTextures->UniformBuffer;
		PassParameters->ViewRectMin = View.ViewRect.Min;
		PassParameters->RenderTargets[0] = FRenderTargetBinding(Texture, ERenderTargetLoadAction::ENoAction);

		TShaderMapRef<FShadingModelIDPS> PixelShader(View.ShaderMap);
		FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("ShadingModels.ID"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, ViewSize));

		FShadingModelIDResponseData Data;
		Data.ShadingModelMask = View.ShadingModelMaskInView;

		for (const FRequest* Request : Requests)
		{
			FResponseBuilder Response;
			// Not copied: nothing writes the texture after it's decoded.
			Response.Textures.Add({ .Name = IDEndpointOutput, .Texture = FScreenPassTexture(Texture), .Flags = EResourceExportFlags::None });
			Response.Data = FInstancedStruct::Make(Data);
			Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		// Depth-only renders and ray traced overlays skip the base pass.
		const bool bRendersGBuffer = SceneRenderer.GetRendererOutput() == FSceneRenderer::ERendererOutput::FinalSceneColor
			&& !HasRayTracedOverlay(SceneRenderer.ViewFamily);

		for (const FViewInfo& View : SceneRenderer.Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			RespondToEndpointRequests(GraphBuilder, View, bRendersGBuffer);
		}
	}
}

namespace UE::Renderer::ShadingModels::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, uint32 ShadingModelMask)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Legend"), View, Output, [ShadingModelMask](FScreenDebugCanvas& Canvas)
			{
				const float X = 30;
				const float YStep = 14;

				Canvas.DrawShadowedString(X, 28 + YStep, TEXT("Visualize ShadingModels"), FLinearColor(1, 1, 1));

				float Y = 160 - YStep - 4;
				FString Line = FString::Printf(TEXT("View.ShadingModelMaskInView = 0x%x"), ShadingModelMask);
				Canvas.DrawShadowedString(X, Y, *Line, FLinearColor(0.5f, 0.5f, 0.5f));
				Y += YStep + 5;

				const UEnum* Enum = StaticEnum<EMaterialShadingModel>();
				check(Enum);

				// Next to the color swatches the shader draws.
				for (uint32 ShadingModel = 0; ShadingModel < MSM_NUM; ++ShadingModel)
				{
					const bool bIsInView = (ShadingModelMask & (1 << ShadingModel)) != 0;
					Line = FString::Printf(TEXT("%d.  %s"), ShadingModel, *Enum->GetNameStringByValue(ShadingModel));
					Canvas.DrawShadowedString(X + 30, Y, *Line, bIsInView ? FLinearColor(1, 1, 1) : FLinearColor(0, 0, 0));
					Y += 20;
				}

				Canvas.DrawShadowedString(X, Y, TEXT("(On CPU, based on what gets rendered)"), FLinearColor(0.5f, 0.5f, 0.5f));
			});
		}

		class FShadingModelViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeShadingModels)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.ID = AddViewRequest(Renderer, ViewIndex, IDEndpoint);

					// The colors are shaded by the scene's luminance.
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FViewRequests& Requested = ViewRequests[ViewIndex];
				const Requests::FPendingResponse* IDResponse = GetResponse(Renderer, Requested.ID);
				const FShadingModelIDResponseData* Data = IDResponse ? IDResponse->Data.GetPtr<FShadingModelIDResponseData>() : nullptr;
				const FScreenPassTexture ID = GetTexture(IDResponse);
				if (!Data || !ID.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "ShadingModelVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FScreenPassTexture SceneColor = GetTexture(GetResponse(Renderer, Requested.SceneColor));

				// The output's view rect as presented, drawn at the output resolution, so each output pixel shows the shading model of the
				// nearest pixel, without filtering.
				const FIntPoint OverlaySize = Output.ViewRect.Size();
				const FBox2f CropUVRect = GetViewCropUVRect(View);
				const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
				FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("ShadingModels.Visualization"));

				FVisualizeShadingModelPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeShadingModelPS::FParameters>();
				PassParameters->ShadingModelTexture = ID.Texture;
				PassParameters->ShadingModelMin = ID.ViewRect.Min;
				PassParameters->ShadingModelSize = ID.ViewRect.Size();
				if (SceneColor.IsValid())
				{
					const FVector2f ExtentInverse(1.0f / SceneColor.Texture->Desc.Extent.X, 1.0f / SceneColor.Texture->Desc.Extent.Y);
					PassParameters->SceneColorTexture = SceneColor.Texture;
					PassParameters->SceneColorUVScaleBias = FVector4f(FVector2f(SceneColor.ViewRect.Size()) * ExtentInverse, FVector2f(SceneColor.ViewRect.Min) * ExtentInverse);
				}
				else
				{
					PassParameters->SceneColorTexture = GSystemTextures.GetWhiteDummy(GraphBuilder);
					PassParameters->SceneColorUVScaleBias = FVector4f(1.0f, 1.0f, 0.0f, 0.0f);
				}
				PassParameters->SceneColorSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
				PassParameters->OutputToViewUV = FVector4f(CropUVRect.GetSize() / FVector2f(OverlaySize), CropUVRect.Min);
				for (uint32 BitIndex = 0; BitIndex < FVisualizeShadingModelPS::ShadingModelCount; ++BitIndex)
				{
					GET_SCALAR_ARRAY_ELEMENT(PassParameters->ShadingModelMaskInView, BitIndex) = (Data->ShadingModelMask & (1 << BitIndex)) != 0;
				}
				PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

				TShaderMapRef<FVisualizeShadingModelPS> PixelShader(View.ShaderMap);
				FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Colors"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));

				// The colors are display-referred, like the scene color they're shaded with.
				AddDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(Overlay), Output, OutputEncoding, EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB);

				AddLegendPass(GraphBuilder, View, Output, Data->ShadingModelMask);
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> ID;
				TSharedPtr<const Requests::FRequest> SceneColor;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FShadingModelViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::ShadingModels::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
