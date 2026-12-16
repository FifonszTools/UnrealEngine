// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GBufferHintsVisualization.h"
#include "ShowFlags/DebugShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "CanvasTypes.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "DebugViewModeVisualization.h"
#include "HAL/IConsoleManager.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RayTracing/RaytracingOptions.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "SceneRendering.h"
#include "SceneTextureParameters.h"
#include "SceneTextures.h"
#include "ScreenPass.h"
#include "ShaderPrint.h"
#include "ShaderPrintParameters.h"
#include "SystemTextures.h"
#include "UnrealEngine.h"

#define LOCTEXT_NAMESPACE "GBufferHintsVisualization"

static TAutoConsoleVariable<int32> CVarGBufferPicking(
	TEXT("r.PostProcessing.GBufferPicking"), 0,
	TEXT("Prints the GBuffer values under the cursor, see the GBuffer.Pick endpoint."),
	ECVF_RenderThreadSafe);

/** Writes GBufferHints.Advice. */
class FGBufferHintsAdvicePS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGBufferHintsAdvicePS);
	SHADER_USE_PARAMETER_STRUCT(FGBufferHintsAdvicePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTextures)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OriginalSceneColorTexture)
		SHADER_PARAMETER(FIntPoint, ViewRectMin)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SHADER_ADVICE_PS"), 1);
		OutEnvironment.SetRenderTargetOutputFormat(0, PF_R8_UINT);
	}
};

IMPLEMENT_GLOBAL_SHADER(FGBufferHintsAdvicePS, "/Engine/Private/PostProcessGBufferHints.usf", "AdvicePS", SF_Pixel);

/** Outlines the pixels of GBufferHints.Advice with advice. */
class FGBufferHintsVisualizePS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGBufferHintsVisualizePS);
	SHADER_USE_PARAMETER_STRUCT(FGBufferHintsVisualizePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, AdviceTexture)
		SHADER_PARAMETER(FIntPoint, AdviceMin)
		SHADER_PARAMETER(FIntPoint, AdviceSize)
		SHADER_PARAMETER(FVector4f, OutputToAdviceUV)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SHADER_VISUALIZE_PS"), 1);
	}
};

IMPLEMENT_GLOBAL_SHADER(FGBufferHintsVisualizePS, "/Engine/Private/PostProcessGBufferHints.usf", "VisualizePS", SF_Pixel);

static bool IsGBufferPickSupported(EShaderPlatform Platform)
{
	return IsPCPlatform(Platform) // Some other platforms fail to compile the shaders, see UE-370697.
		&& IsFeatureLevelSupported(Platform, ERHIFeatureLevel::SM5)
		&& (!Substrate::IsSubstrateEnabled() || Substrate::IsSubstrateBlendableGBufferEnabled(Platform));
}

/** The pick shaders are only compiled with editor-only data, to keep them out of cooked games. */
static bool ShouldCompileGBufferPickShaders(const FGlobalShaderPermutationParameters& Parameters)
{
	return IsGBufferPickSupported(Parameters.Platform) && EnumHasAllFlags(Parameters.Flags, EShaderPermutationFlags::HasEditorOnlyData);
}

static bool IsGBufferPickAvailable(EShaderPlatform Platform)
{
#if WITH_EDITORONLY_DATA
	return IsGBufferPickSupported(Platform);
#else
	return false;
#endif
}

/** Writes GBuffer.Pick. */
class FGBufferPickCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGBufferPickCS);
	SHADER_USE_PARAMETER_STRUCT(FGBufferPickCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTexturesStruct)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, RWPick)
		SHADER_PARAMETER(FIntPoint, PickPixelPosition)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return ShouldCompileGBufferPickShaders(Parameters);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SHADER_GBUFFER_PICK"), 1);
	}
};

IMPLEMENT_GLOBAL_SHADER(FGBufferPickCS, "/Engine/Private/PostProcessGBufferHints.usf", "PickCS", SF_Compute);

/** Prints GBuffer.Pick. */
class FGBufferPickPrintCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGBufferPickPrintCS);
	SHADER_USE_PARAMETER_STRUCT(FGBufferPickPrintCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, Pick)
		SHADER_PARAMETER_STRUCT_INCLUDE(ShaderPrint::FShaderParameters, ShaderPrintParameters)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return ShouldCompileGBufferPickShaders(Parameters) && ShaderPrint::IsSupported(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		ShaderPrint::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SHADER_GBUFFER_PICK_PRINT"), 1);
	}
};

IMPLEMENT_GLOBAL_SHADER(FGBufferPickPrintCS, "/Engine/Private/PostProcessGBufferHints.usf", "PrintCS", SF_Compute);

namespace UE::Renderer::GBufferHints
{
	namespace
	{
		void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, bool bRendersGBuffer)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"Per pixel advice on the material attributes in the GBuffer.\n"
				"Advice: R8_UINT at render resolution:\n"
				" 0: plausible material\n"
				" 2: unrealistic, darker than any material in nature\n"
				" 3: impossible, reflects more light than it receives\n"
				"Deferred shading only, not with Substrate's adaptive GBuffer, not in shipping builds.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = AdviceEndpoint, .PrimaryOutput = AdviceEndpointOutput, .Description = Description });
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
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("AdviceUnavailable", "The advice needs the legacy GBuffer of the deferred renderer, which depth-only renders, forward shading and Substrate's adaptive GBuffer don't provide."));
				}
				return;
			}

			RDG_EVENT_SCOPE(GraphBuilder, "GBufferHints.Advice");

			const FIntPoint ViewSize = View.ViewRect.Size();
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(ViewSize, PF_R8_UINT, FClearValueBinding::Black, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Advice = GraphBuilder.CreateTexture(Desc, TEXT("GBufferHints.Advice"));

			FGBufferHintsAdvicePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FGBufferHintsAdvicePS::FParameters>();
			PassParameters->View = View.ViewUniformBuffer;
			PassParameters->SceneTextures = SceneTextures->UniformBuffer;
			PassParameters->OriginalSceneColorTexture = SceneTextures->Color.Resolve;
			PassParameters->ViewRectMin = View.ViewRect.Min;
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Advice, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FGBufferHintsAdvicePS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Advice"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, ViewSize));

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				// Not copied: nothing writes the advice afterwards.
				Response.Textures.Add({ .Name = AdviceEndpointOutput, .Texture = FScreenPassTexture(Advice), .Flags = EResourceExportFlags::None });
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	namespace
	{
		/** Elements written by PackGBufferPick in PostProcessGBufferHints.usf. */
		constexpr int32 PickElementCount = 10;

		/** The pixel GBuffer.Pick reads, relative to the view rect. */
		FIntPoint GetPickPosition(const FViewInfo& View, const FInstancedStruct& Parameters)
		{
			const FIntPoint ViewSize = View.ViewRect.Size();
			const FGBufferPickParameters* PickParameters = Parameters.GetPtr<FGBufferPickParameters>();
			if (!PickParameters || PickParameters->PickUV.X < 0.0 || PickParameters->PickUV.Y < 0.0)
			{
				return ViewSize / 2;
			}

			// Clamped before the conversion, which overflows for large UVs.
			const FVector2D Position = FVector2D::Min(PickParameters->PickUV * FVector2D(ViewSize), FVector2D(ViewSize - 1));
			return FIntPoint(FMath::FloorToInt32(Position.X), FMath::FloorToInt32(Position.Y));
		}

		void RespondToPickRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, bool bRendersGBuffer)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"The GBuffer values of one pixel, decoded like the deferred lighting passes do.\n"
				"Parameters: FGBufferPickParameters. PickUV, in UV of the view rect; negative (default) picks the view's center.\n"
				"Pick: a buffer of 10 RGBA32F elements:\n"
				" [0]: world normal xyz, linear depth in world units\n"
				" [1]: world tangent xyz, anisotropy\n"
				" [2]: base color rgb, metallic\n"
				" [3]: diffuse color rgb, specular\n"
				" [4]: specular color rgb, roughness\n"
				" [5]: custom data, interpreted per shading model\n"
				" [6]: precomputed shadow factors\n"
				" [7]: generic AO, GBuffer AO, indirect irradiance, per-object GBuffer data\n"
				" [8]: translated world position xyz, 0\n"
				" [9]: bit patterns of uints: shading model ID, selective output mask, diffuse indirect sample occlusion, 0\n"
				"Data: FGBufferPickResponseData, the picked pixel relative to the view rect, and the view's pre-view translation:\n"
				" world position = translated world position - PreViewTranslation.\n"
				"Deferred shading on PC platforms with editor-only data only, not with Substrate's adaptive GBuffer.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View,
				{ .EndpointName = PickEndpoint, .ParametersType = FGBufferPickParameters::StaticStruct(), .PrimaryOutput = PickEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
			if (!bRendersGBuffer || IsForwardShadingEnabled(View.GetShaderPlatform()) || !IsGBufferPickAvailable(View.GetShaderPlatform()) || !SceneTextures)
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("PickUnavailable", "The pick needs editor-only data and the legacy GBuffer of the deferred renderer on a PC platform, which depth-only renders, forward shading and Substrate's adaptive GBuffer don't provide."));
				}
				return;
			}

			RDG_EVENT_SCOPE(GraphBuilder, "GBuffer.Pick");

			TShaderMapRef<FGBufferPickCS> ComputeShader(View.ShaderMap);
			for (const FRequest* Request : Requests)
			{
				const FIntPoint PickPosition = GetPickPosition(View, Request->Parameters);
				FRDGBufferRef Pick = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), PickElementCount), TEXT("GBuffer.Pick"));

				FGBufferPickCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FGBufferPickCS::FParameters>();
				PassParameters->View = View.ViewUniformBuffer;
				PassParameters->SceneTexturesStruct = SceneTextures->UniformBuffer;
				PassParameters->RWPick = GraphBuilder.CreateUAV(Pick, PF_A32B32G32R32F);
				PassParameters->PickPixelPosition = View.ViewRect.Min + PickPosition;
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Pick"), ComputeShader, PassParameters, FIntVector(1, 1, 1));

				FGBufferPickResponseData Data;
				Data.PickPosition = PickPosition;
				Data.PreViewTranslation = View.ViewMatrices.GetPreViewTranslation();

				FResponseBuilder Response;
				// Not copied: nothing writes the pick afterwards.
				Response.Buffers.Add({ .Name = PickEndpointOutput, .Buffer = Pick, .Flags = EResourceExportFlags::None });
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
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
			// View modes that replace the base pass leave the GBuffer cleared.
			RespondToPickRequests(GraphBuilder, View, bRendersGBuffer && !DebugViewModes::IsBasePassReplacedByViewMode(SceneRenderer.ViewFamily));
		}
	}
}

namespace UE::Renderer::GBufferHints::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The advice of the output's view rect as presented, in display-referred straight alpha. */
		FScreenPassTexture AddAdviceOverlayPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Advice, const FScreenPassRenderTarget& Output)
		{
			// Drawn at the output resolution, so the dot pattern stays one output pixel in size.
			const FIntPoint OverlaySize = Output.ViewRect.Size();
			const FBox2f CropUVRect = GetViewCropUVRect(View);
			const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("GBufferHints.AdviceVisualization"));

			FGBufferHintsVisualizePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FGBufferHintsVisualizePS::FParameters>();
			PassParameters->AdviceTexture = Advice.Texture;
			PassParameters->AdviceMin = Advice.ViewRect.Min;
			PassParameters->AdviceSize = Advice.ViewRect.Size();
			PassParameters->OutputToAdviceUV = FVector4f(CropUVRect.GetSize() / FVector2f(OverlaySize), CropUVRect.Min);
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FGBufferHintsVisualizePS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Advice"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));

			return FScreenPassTexture(Overlay);
		}

		void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Legend"), View, Output, [](FCanvas& Canvas)
			{
				const float X = 30.0f;
				const float YStep = 14.0f;
				float Y = 8.0f;

				Canvas.DrawShadowedString(X, Y += YStep, TEXT("GBufferHints"), GetStatsFont(), FLinearColor(1, 1, 1));

				Y += YStep;

				Canvas.DrawShadowedString(X, Y += YStep, TEXT("Yellow: Unrealistic material (In nature even black materials reflect a small amount of light)"), GetStatsFont(), FLinearColor(0.8f, 0.8f, 0));
				Canvas.DrawShadowedString(X, Y += YStep, TEXT("Red: Impossible material (This material emits more light than it receives)"), GetStatsFont(), FLinearColor(1, 0, 0));
			});
		}

		class FGBufferHintsViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FDebugShowFlags>().GBufferHints)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.Advice = AddViewRequest(Renderer, ViewIndex, AdviceEndpoint);

					// The advice is drawn over the scene color and the authoring overlay.
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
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
				const FScreenPassTexture Advice = GetTexture(GetResponse(Renderer, Requested.Advice));
				if (!Advice.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "GBufferHintsVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FViewLayer Layers[] =
				{
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
					// The colors are display-referred, as they were drawn over the tonemapped scene color.
					{ .Texture = AddAdviceOverlayPass(GraphBuilder, View, Advice, Output), .Flags = EDisplayCompositeFlags::StraightAlpha | EDisplayCompositeFlags::SRGB, .bCroppedToOutput = true },
				};
				AddViewLayersPass(GraphBuilder, View, GetTexture(GetResponse(Renderer, Requested.SceneColor)), false, Layers, Output, OutputEncoding);

				AddLegendPass(GraphBuilder, View, Output);
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> Advice;
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FGBufferHintsViewModeCompositor>();
	}

	namespace
	{
		/** The cursor in UV of the view rect, or the default pick if the cursor isn't over the view. */
		FVector2D GetCursorPickUV(const FViewInfo& View)
		{
			// The cursor is in unscaled window pixels, also for RawOutput views, whose consumer stretches the view over the unscaled rect.
			const FIntRect& WindowRect = View.UnscaledViewRect;
			if (WindowRect.IsEmpty() || !WindowRect.Contains(View.CursorPos))
			{
				return FGBufferPickParameters().PickUV;
			}

			const FVector2D WindowUV = (FVector2D(View.CursorPos - WindowRect.Min) + 0.5) / FVector2D(WindowRect.Size());
			if (View.PrimaryScreenPercentageMethod == EPrimaryScreenPercentageMethod::RawOutput)
			{
				return WindowUV;
			}

			// The secondary upscale stretches the crop of the view over the window. Computed from the view rather than from
			// GetViewCropUVRect: requests are added before post-processing records whether the crop is applied.
			const FIntPoint SecondarySize = View.GetSecondaryViewRectSize();
			const FIntRect CropRect = View.GetSecondaryViewCropRect();
			if (SecondarySize.X <= 0 || SecondarySize.Y <= 0 || CropRect.Area() <= 0)
			{
				return WindowUV;
			}
			return (FVector2D(CropRect.Min) + WindowUV * FVector2D(CropRect.Size())) / FVector2D(SecondarySize);
		}

		void AddPickPrintPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGBufferRef Pick, const FScreenPassRenderTarget& Output)
		{
			if (!ShaderPrint::IsSupported(View.GetShaderPlatform()))
			{
				return;
			}

			static const FLazyName ContextName(TEXT("GBufferPicking"));

			ShaderPrint::RequestSpaceForCharacters(2048);
			ShaderPrint::RequestSpaceForLines(16);

			const FShaderPrintData& ShaderPrintData = ShaderPrint::GetOrCreateShaderPrintData(GraphBuilder, View, ContextName);
			if (!ShaderPrint::IsEnabled(ShaderPrintData))
			{
				return;
			}

			FGBufferPickPrintCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FGBufferPickPrintCS::FParameters>();
			PassParameters->View = View.ViewUniformBuffer;
			PassParameters->Pick = GraphBuilder.CreateSRV(Pick, PF_A32B32G32R32F);
			ShaderPrint::SetParameters(GraphBuilder, ShaderPrintData, PassParameters->ShaderPrintParameters);

			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("Print"), View.ShaderMap->GetShader<FGBufferPickPrintCS>(), PassParameters, FIntVector(1, 1, 1));

			// The normal line isn't depth tested: a depth texture is only needed to bind.
			ShaderPrint::DrawView(GraphBuilder, View, ContextName, Output, FScreenPassTexture(GSystemTextures.GetDepthDummy(GraphBuilder)));
		}

		class FGBufferPickingViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (CVarGBufferPicking.GetValueOnRenderThread() <= 0 || !IsGBufferPickAvailable(Renderer.ShaderPlatform))
				{
					return false;
				}

				PickRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FGBufferPickParameters Parameters;
					Parameters.PickUV = GetCursorPickUV(Renderer.Views[ViewIndex]);
					PickRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, PickEndpoint, 1.0f, FInstancedStruct::Make(Parameters));
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!PickRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				FRDGBufferRef Pick = GetBuffer(GetResponse(Renderer, PickRequests[ViewIndex]), PickEndpointOutput);
				if (!Pick)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "GBufferPickingVisualization");
				AddPickPrintPass(GraphBuilder, Renderer.Views[ViewIndex], Pick, Output);
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> PickRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreatePickingRenderTargetCompositor()
	{
		return MakeUnique<FGBufferPickingViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::GBufferHints::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}

	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreatePickingRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
