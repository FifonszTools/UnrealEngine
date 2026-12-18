// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MotionVectorsVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessMotionBlur.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "SceneViewState.h"
#include "ScreenDebugCanvas.h"
#include "VelocityRendering.h"

/** What AddVisualizeMotionVectorsPass draws. The values are the shader's VisualizeType. */
enum class EVisualizeMotionVectors : uint8
{
	ReprojectionAlignment,
	HasPixelAnimationFlag,
};

class FVisualizeMotionVectorsPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVisualizeMotionVectorsPS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeMotionVectorsPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevDistortingDisplacementTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState,  PrevDistortingDisplacementSampler)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, UndistortingDisplacementTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState,  UndistortingDisplacementSampler)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DepthTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, VelocityTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PrevColorTexture)

		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Color)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Velocity)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, PrevColor)

		SHADER_PARAMETER_SAMPLER(SamplerState, ColorSampler)
		SHADER_PARAMETER_SAMPLER(SamplerState, VelocitySampler)
		SHADER_PARAMETER_SAMPLER(SamplerState, DepthSampler)
		SHADER_PARAMETER_SAMPLER(SamplerState, PrevColorSampler)

		SHADER_PARAMETER(FScreenTransform, SvPositionToScreenPos)
		SHADER_PARAMETER(FScreenTransform, ScreenPosToVelocity)
		SHADER_PARAMETER(FScreenTransform, ScreenPosToColor)
		SHADER_PARAMETER(FScreenTransform, PrevScreenPosToPrevColor)
		SHADER_PARAMETER(int32, VisualizeType)

		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVisualizeMotionVectorsPS, "/Engine/Private/MotionBlur/VisualizeMotionVectors.usf", "MainPS", SF_Pixel);

static FScreenPassTexture AddVisualizeMotionVectorsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FVisualizeMotionVectorsInputs& Inputs, EVisualizeMotionVectors Visualize,
	EPixelFormat OutputFormat)
{
	check(Inputs.SceneColor.IsValid());
	check(Inputs.SceneDepth.IsValid());
	check(Inputs.SceneVelocity.IsValid());
	checkf(Inputs.SceneDepth.ViewRect == Inputs.SceneVelocity.ViewRect, TEXT("The implementation requires that depth and velocity have the same viewport."));

	// Only the reprojection alignment reads the history.
	const FVisualizeMotionVectorsHistory* PrevHistory = Visualize == EVisualizeMotionVectors::ReprojectionAlignment ? &View.PrevViewInfo.MotionVectorsEndpointHistory : nullptr;

	FScreenPassTexture PrevColor;
	if (PrevHistory && PrevHistory->SceneColor.IsValid())
	{
		PrevColor.Texture = GraphBuilder.RegisterExternalTexture(PrevHistory->SceneColor);
		PrevColor.ViewRect = PrevHistory->SceneColorRect;
	}
	else
	{
		PrevColor.Texture = GSystemTextures.GetBlackDummy(GraphBuilder);
		PrevColor.ViewRect = FIntRect(0, 0, 1, 1);
	}

	FRDGTextureDesc OutputDesc = Inputs.SceneColor.Texture->Desc;
	OutputDesc.Reset();
	if (OutputFormat != PF_Unknown)
	{
		// Scene color's flags may not apply to another format.
		OutputDesc = FRDGTextureDesc::Create2D(OutputDesc.Extent, OutputFormat, FClearValueBinding::None, TexCreate_RenderTargetable | TexCreate_ShaderResource);
	}
	FScreenPassRenderTarget Output(GraphBuilder.CreateTexture(OutputDesc, TEXT("MotionVectors.Visualize")), Inputs.SceneColor.ViewRect, View.GetOverwriteLoadAction());
	{
		FVisualizeMotionVectorsPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeMotionVectorsPS::FParameters>();
		PassParameters->View = View.ViewUniformBuffer;

		PassParameters->PrevDistortingDisplacementTexture = GSystemTextures.GetBlackDummy(GraphBuilder);
		PassParameters->PrevDistortingDisplacementSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		PassParameters->UndistortingDisplacementTexture = GSystemTextures.GetBlackDummy(GraphBuilder);
		PassParameters->UndistortingDisplacementSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		if (PrevHistory && PrevHistory->DistortingDisplacementTexture.IsValid())
		{
			PassParameters->PrevDistortingDisplacementTexture = GraphBuilder.RegisterExternalTexture(PrevHistory->DistortingDisplacementTexture);
		}
		if (Inputs.LensDistortionLUT.IsEnabled())
		{
			PassParameters->UndistortingDisplacementTexture = Inputs.LensDistortionLUT.UndistortingDisplacementTexture;
		}

		PassParameters->ColorTexture = Inputs.SceneColor.Texture;
		PassParameters->DepthTexture = Inputs.SceneDepth.Texture;
		PassParameters->VelocityTexture = Inputs.SceneVelocity.Texture;
		PassParameters->PrevColorTexture = PrevColor.Texture;

		PassParameters->Color = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(Inputs.SceneColor));
		PassParameters->Velocity = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(Inputs.SceneDepth));
		PassParameters->PrevColor = GetScreenPassTextureViewportParameters(FScreenPassTextureViewport(PrevColor));

		PassParameters->ColorSampler     = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		PassParameters->VelocitySampler  = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		PassParameters->DepthSampler     = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		PassParameters->PrevColorSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();

		PassParameters->SvPositionToScreenPos = (
			FScreenTransform::SvPositionToViewportUV(Output.ViewRect) *
			FScreenTransform::ViewportUVToScreenPos);
		PassParameters->ScreenPosToColor = FScreenTransform::ChangeTextureBasisFromTo(
			Inputs.SceneColor, FScreenTransform::ETextureBasis::ScreenPosition, FScreenTransform::ETextureBasis::TextureUV);
		PassParameters->ScreenPosToVelocity = FScreenTransform::ChangeTextureBasisFromTo(
			Inputs.SceneDepth, FScreenTransform::ETextureBasis::ScreenPosition, FScreenTransform::ETextureBasis::TextureUV);
		PassParameters->PrevScreenPosToPrevColor = FScreenTransform::ChangeTextureBasisFromTo(
			PrevColor, FScreenTransform::ETextureBasis::ScreenPosition, FScreenTransform::ETextureBasis::TextureUV);
		PassParameters->VisualizeType = int32(Visualize);

		PassParameters->RenderTargets[0] = Output.GetRenderTargetBinding();

		TShaderMapRef<FVisualizeMotionVectorsPS> PixelShader(View.ShaderMap);
		FPixelShaderUtils::AddFullscreenPass(
			GraphBuilder,
			View.ShaderMap,
			RDG_EVENT_NAME("VisualizeMotionVectors %dx%d", Output.ViewRect.Width(), Output.ViewRect.Height()),
			PixelShader,
			PassParameters,
			Output.ViewRect);
	}

	if (PrevHistory && View.ViewState && !View.bStatePrevViewInfoIsReadOnly)
	{
		FVisualizeMotionVectorsHistory& History = View.ViewState->PrevFrameViewInfo.MotionVectorsEndpointHistory;
		GraphBuilder.QueueTextureExtraction(Inputs.SceneColor.Texture, &History.SceneColor);
		History.SceneColorRect = Inputs.SceneColor.ViewRect;
		History.DistortingDisplacementTexture = nullptr;
		if (Inputs.LensDistortionLUT.IsEnabled())
		{
			GraphBuilder.QueueTextureExtraction(Inputs.LensDistortionLUT.DistortingDisplacementTexture, &History.DistortingDisplacementTexture);
		}
	}

	return MoveTemp(Output);
}

bool UE::Renderer::MotionVectors::IsVisualizationEndpointRequested(TConstArrayView<FViewInfo> Views)
{
	// The same support checks as ShouldRenderVelocities, which this bypasses: the endpoints then fail for lack of velocity.
	if (!Views.IsEmpty() && FVelocityRendering::IsVelocityPassSupported(Views[0].GetShaderPlatform()) && !Views[0].Family->UseDebugViewPS())
	{
		const Requests::FBroker& Broker = Requests::FBroker::Get(Views[0]);
		return Broker.HasRequestForEndpointStartingWith(FNameBuilder(VisualizationEndpoint))
			|| Broker.HasRequestForEndpointStartingWith(FNameBuilder(MotionBlur::VelocityEndpoint));
	}
	return false;
}

void UE::Renderer::MotionVectors::RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FVisualizeMotionVectorsInputs& Inputs, EDisplayColorEncoding SceneColorEncoding)
{
	using namespace UE::Renderer::Requests;
	static const FText Description = INVTEXT(
		"Reprojection alignment of the post processing chain's scene color, at its resolution, after the tonemapper: where velocity was\n"
		"rendered (opaque surfaces; translucent ones only when the renderer renders translucency velocity for its own use), the average\n"
		"luminance of this and the previous frame's scene color reprojected with the motion vectors, plus their absolute difference, so\n"
		"misaligned motion vectors show in color. Elsewhere, the luminance, darkened in a checkerboard.\n"
		"The previous frame's scene color is kept by the endpoint's answer for the view in the previous frame; without one, or without a view\n"
		"state, there is no history.\n"
		"Color: the format of scene color, display-referred, in the encoding reported in the data; alpha is scene color's, where velocity\n"
		"was rendered the smaller of this and the reprojected previous frame's.\n"
		"Data: the encoding.");

	static const FText PixelAnimationDescription = INVTEXT(
		"Per pixel material flags encoded in velocity, which the temporal upscaler uses, at the post processing chain's scene color\n"
		"resolution: white where the material has UMaterial::bHasPixelAnimation (which disables TSR's anti-flickering heuristic), black\n"
		"elsewhere; blended halfway to red where the material disables temporal responsiveness for animation anti-aliasing. Opaque\n"
		"surfaces only. Not offered when the velocity format doesn't store the flags.\n"
		"Color: PF_B8G8R8A8, sRGB-encoded; alpha is 1 where the material has pixel animation, else 0.");

	FBroker& Broker = FBroker::Get(View);

	const auto RespondToRequests = [&](const FEndpointOffer& EndpointOffer, EVisualizeMotionVectors Visualize, const FInstancedStruct& Data, EPixelFormat OutputFormat)
	{
		const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, EndpointOffer);
		if (Requests.IsEmpty())
		{
			return;
		}

		if (!Inputs.SceneVelocity.IsValid())
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::Unavailable, NSLOCTEXT("MotionVectors", "NoVelocity", "This render doesn't render velocity."));
			}
			return;
		}

		const FScreenPassTexture Color = AddVisualizeMotionVectorsPass(GraphBuilder, View, Inputs, Visualize, OutputFormat);
		for (const FRequest* Request : Requests)
		{
			FResponseBuilder Response;
			Response.Textures.Add({ .Name = VisualizationEndpointOutput, .Texture = Color });
			Response.Data = Data;
			Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
		}
	};

	FMotionVectorsVisualizationResponseData Data;
	Data.Encoding = SceneColorEncoding;
	RespondToRequests(
		{ .EndpointName = VisualizationEndpoint, .PrimaryOutput = VisualizationEndpointOutput, .Description = Description },
		EVisualizeMotionVectors::ReprojectionAlignment,
		FInstancedStruct::Make(Data),
		PF_Unknown);

	// The flags are stored next to the encoded depth, in the channels after velocity's two. Not VelocityEncodeDepth: it's false at runtime in
	// cooked builds, whose shaders were compiled with it true (UE-198416). Like the primitives that write the flag, use VelocityEncodeHasPixelAnimation.
	// Without TSR, which is the flag's only reader, FPrimitiveSceneProxy doesn't draw stationary primitives with it into velocity.
	const EShaderPlatform ShaderPlatform = View.GetShaderPlatform();
	if (VelocityEncodeHasPixelAnimation(ShaderPlatform) && SupportsTSR(ShaderPlatform) && GPixelFormats[FVelocityRendering::GetFormat(ShaderPlatform)].NumComponents >= 4)
	{
		// Scene color's format may have no alpha, which carries the flag.
		RespondToRequests(
			{ .EndpointName = PixelAnimationEndpoint, .PrimaryOutput = VisualizationEndpointOutput, .Description = PixelAnimationDescription },
			EVisualizeMotionVectors::HasPixelAnimationFlag,
			FInstancedStruct(),
			PF_B8G8R8A8);
	}

	static const FText MotionBlurDescription = INVTEXT(
		"Motion blur tuning helper: the velocity motion blur uses, at the post processing chain's scene color resolution. Opaque surfaces\n"
		"tinted yellow have rendered velocity; elsewhere it's reconstructed from camera motion and depth. Every 48 render pixels, an arrow\n"
		"points from the previous position (dot) to the tile center, yellow with rendered velocity at the center, else gray. With the\n"
		"Direction or Magnitude color, pixels are colored by velocity, saturating at 48 render pixels (with gamma 1/2.2), and the legend is\n"
		"in the top left corner.\n"
		"Color: PF_B8G8R8A8, sRGB-encoded, alpha 1.\n"
		"Parameters: FMotionBlurVisualizationParameters, optional.");

	const TConstArrayView<const FRequest*> MotionBlurRequests = Broker.Offer(View, {
		.EndpointName = MotionBlur::VelocityEndpoint,
		.ParametersType = FMotionBlurVisualizationParameters::StaticStruct(),
		.PrimaryOutput = MotionBlur::VelocityEndpointOutput,
		.Description = MotionBlurDescription });
	const FIntPoint VisualizationSize = Inputs.SceneColor.ViewRect.Size();
	const FRDGTextureDesc MotionBlurDesc = FRDGTextureDesc::Create2D(
		VisualizationSize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
	for (const FRequest* Request : MotionBlurRequests)
	{
		// Only the pixels the request shows are computed, e.g. a crop of the view or a reduced scale.
		FOutputTextureMapping Mapping;
		if (!Broker.MapOutputTexture(GraphBuilder, *Request, MotionBlur::VelocityEndpointOutput,
			FScreenPassTextureViewport(VisualizationSize, FIntRect(FIntPoint::ZeroValue, VisualizationSize)), MotionBlurDesc, Mapping))
		{
			continue;
		}

		// Without velocity, the pass reconstructs all velocity from camera motion.
		const FMotionBlurVisualizationParameters* Parameters = Request->Parameters.GetPtr<FMotionBlurVisualizationParameters>();
		AddVisualizeMotionBlurPass(GraphBuilder, View, Inputs, Parameters ? *Parameters : FMotionBlurVisualizationParameters(), Mapping.Output, Mapping.OutputToInput);

		FResponseBuilder Response;
		Response.Textures.Add({ .Name = MotionBlur::VelocityEndpointOutput, .Texture = Mapping.Output, .Flags = EResourceExportFlags::TransformApplied });
		Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
	}
}

namespace UE::Renderer::MotionVectors::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		TAutoConsoleVariable<bool> CVarVisualizeMotionBlurEnableDebugInformation(
			TEXT("r.MotionBlur.VisualizeDebugInformation"),
			true,
			TEXT("Enables checkerboard and debug text visualization when Visualize Motion Blur show flag is enabled.\n"),
			ECVF_RenderThreadSafe);

		TAutoConsoleVariable<int32> CVarMotionBlurVisualize(
			TEXT("r.MotionBlur.Visualize"),
			0,
			TEXT("0: Default view.\n")
			TEXT("1: HSV view. Encode direction in H, and magnitude in V.\n")
			TEXT("2: Plasma view. Encode motion vector magnitude only."),
			ECVF_RenderThreadSafe);

		/** The debug text the motion blur view mode draws over PostProcess.MotionBlur.Velocity. */
		void AddMotionBlurDebugTextPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output)
		{
			static const auto MotionBlurDebugVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.MotionBlurDebug"));
			static const auto VelocityTestVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.VelocityTest"));
			const int32 MotionBlurDebug = MotionBlurDebugVar ? MotionBlurDebugVar->GetValueOnRenderThread() : 0;
			const int32 VelocityTest = VelocityTestVar ? VelocityTestVar->GetValueOnRenderThread() : 0;

			const FString FrameLine = FString::Printf(TEXT("%d, %d"), View.Family->FrameNumber, MotionBlurDebug);
			const FString VelocityLine = FString::Printf(TEXT("%d, %d, %d"), View.Family->bWorldIsPaused, VelocityTest, FVelocityRendering::IsParallelVelocity(View.GetShaderPlatform()));
			const FString ViewMatrixLine = FString::Printf(TEXT("View=%.4x PrevView=%.4x"),
				View.ViewMatrices.GetWorldToView().ComputeHash() & 0xffff,
				View.PrevViewInfo.ViewMatrices.GetWorldToView().ComputeHash() & 0xffff);

			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("VisualizeMotionBlurOverlay"), View, Output,
				[FrameLine, VelocityLine, ViewMatrixLine](FScreenDebugCanvas& Canvas)
			{
				const float X = 20;
				const float YStep = 14;
				const float ColumnWidth = 200;
				const FLinearColor Color(1, 1, 0);
				float Y = 38;

				Canvas.DrawShadowedString(X, Y += YStep, TEXT("Visualize MotionBlur"), Color);
				Canvas.DrawShadowedString(X, Y += YStep, TEXT("FrameNo, r.MotionBlurDebug:"), Color);
				Canvas.DrawShadowedString(X + ColumnWidth, Y, *FrameLine, Color);
				Canvas.DrawShadowedString(X, Y += YStep, TEXT("Paused, r.VelocityTest, Parallel:"), Color);
				Canvas.DrawShadowedString(X + ColumnWidth, Y, *VelocityLine, Color);
				Canvas.DrawShadowedString(X, Y += YStep, TEXT("ViewMatrix:"), Color);
				Canvas.DrawShadowedString(X + ColumnWidth, Y, *ViewMatrixLine, Color);
			});
		}

		class FMotionVectorsViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				const FEngineShowFlags& EngineShowFlags = Renderer.ViewFamily.EngineShowFlags;
				if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeMotionBlur)
				{
					bMotionBlur = true;
					bMotionBlurDebugInformation = CVarVisualizeMotionBlurEnableDebugInformation.GetValueOnRenderThread();
					AddViewRequests(Renderer, MotionBlur::VelocityEndpoint, FInstancedStruct::Make(GetMotionBlurVisualizationParameters()));
				}
				else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeMotionVectors || EngineShowFlags.As<FVisualizeShowFlags>().VisualizeReprojection)
				{
					AddViewRequests(Renderer, VisualizationEndpoint, FInstancedStruct());
				}
				return !ViewRequests.IsEmpty();
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const Requests::FPendingResponse* Response = GetResponse(Renderer, ViewRequests[ViewIndex]);
				const FViewInfo& View = Renderer.Views[ViewIndex];
				if (bMotionBlur)
				{
					const FScreenPassTexture Velocity = GetTexture(Response, MotionBlur::VelocityEndpointOutput);
					if (!Velocity.IsValid())
					{
						return;
					}

					RDG_EVENT_SCOPE(GraphBuilder, "MotionBlurVisualization");

					// The shader's colors are display values: the view mode used to bypass the tonemapper and write them to the output as is.
					AddDisplayCompositePass(GraphBuilder, View, Velocity, Output, OutputEncoding, EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB,
						GetUncroppedViewRect(View, Output.ViewRect));
					if (bMotionBlurDebugInformation)
					{
						AddMotionBlurDebugTextPass(GraphBuilder, View, FScreenPassRenderTarget(Output, ERenderTargetLoadAction::ELoad));
					}
					return;
				}

				const FMotionVectorsVisualizationResponseData* Data = Response ? Response->Data.GetPtr<FMotionVectorsVisualizationResponseData>() : nullptr;
				const FScreenPassTexture Color = GetTexture(Response, VisualizationEndpointOutput);
				if (!Data || !Color.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "MotionVectorsVisualization");
				AddDrawDisplayTexturePass(GraphBuilder, View, Color, Data->Encoding, Output, OutputEncoding);
			}

		private:
			void AddViewRequests(FSceneRenderer& Renderer, FName EndpointName, const FInstancedStruct& Parameters)
			{
				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					ViewRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, EndpointName, 1.0f, Parameters);
				}
			}

			/** Per view, of PostProcess.MotionBlur.Velocity with the VisualizeMotionBlur show flag, else of PostProcess.MotionVectors. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> ViewRequests;

			bool bMotionBlur = false;
			bool bMotionBlurDebugInformation = false;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FMotionVectorsViewModeCompositor>();
	}

	FMotionBlurVisualizationParameters GetMotionBlurVisualizationParameters()
	{
		FMotionBlurVisualizationParameters Parameters;
		Parameters.Color = EMotionBlurVisualizationColor(FMath::Clamp(CVarMotionBlurVisualize.GetValueOnRenderThread(), 0, int32(EMotionBlurVisualizationColor::Magnitude)));
		Parameters.bCheckerboard = CVarVisualizeMotionBlurEnableDebugInformation.GetValueOnRenderThread();
		return Parameters;
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

bool UE::Renderer::MotionVectors::IsVisualizationEndpointRequested(TConstArrayView<FViewInfo> Views)
{
	return false;
}

void UE::Renderer::MotionVectors::RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FVisualizeMotionVectorsInputs& Inputs, EDisplayColorEncoding SceneColorEncoding)
{
}

namespace UE::Renderer::MotionVectors::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
