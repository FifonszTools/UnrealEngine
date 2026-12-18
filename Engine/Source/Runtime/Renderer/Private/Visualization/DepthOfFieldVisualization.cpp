// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DepthOfFieldVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DiaphragmDOF.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "SceneTextures.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"

#define LOCTEXT_NAMESPACE "DepthOfFieldVisualization"

/** Computes how far out of focus each pixel is, in front of and behind the focal distance. */
class FDepthOfFieldFocusPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FDepthOfFieldFocusPS);
	SHADER_USE_PARAMETER_STRUCT(FDepthOfFieldFocusPS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DepthTexture)
		SHADER_PARAMETER(FIntPoint, ViewRectMin)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FDepthOfFieldFocusPS, "/Engine/Private/PostProcessVisualizeDOF.usf", "FocusPS", SF_Pixel);

/** Draws the near out-of-focus areas in green and the far ones in blue, over a bit of the scene's luminance, in scene color's encoding. */
class FVisualizeDOFPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVisualizeDOFPS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeDOFPS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, FocusTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ColorTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, PointSampler)
		SHADER_PARAMETER(FVector4f, FocusUVScaleBias)
		SHADER_PARAMETER(FVector4f, ColorUVScaleBias)
		SHADER_PARAMETER(FVector4f, OutputToViewUV)
		SHADER_PARAMETER(FVector4f, NearColor)
		SHADER_PARAMETER(FVector4f, FarColor)
		SHADER_PARAMETER_STRUCT_INCLUDE(FDisplayEncodingParameters, DisplayEncoding)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVisualizeDOFPS, "/Engine/Private/PostProcessVisualizeDOF.usf", "VisualizeDOFPS", SF_Pixel);

namespace UE::Renderer::DepthOfField
{
	static FDepthOfFieldFocusResponseData GetFocusResponseData(const FViewInfo& View)
	{
		const FPostProcessSettings& Settings = View.FinalPostProcessSettings;
		const FVector2D HalfFieldOfView = View.ViewMatrices.ComputeHalfFieldOfViewPerAxis();

		DiaphragmDOF::FPhysicalCocModel CocModel;
		CocModel.Compile(View);

		constexpr float WorldUnitsToMillimeters = 10.0f;

		FDepthOfFieldFocusResponseData Data;
		Data.FocalDistance = Settings.DepthOfFieldFocalDistance;
		Data.FocalRegion = Settings.DepthOfFieldFocalRegion;
		// As in the view uniform buffer the shader reads.
		Data.NearTransitionRegion = FMath::Max(0.01f, Settings.DepthOfFieldNearTransitionRegion);
		Data.FarTransitionRegion = FMath::Max(0.01f, Settings.DepthOfFieldFarTransitionRegion);
		Data.Fstop = Settings.DepthOfFieldFstop;
		Data.DepthBlurAmount = Settings.DepthOfFieldDepthBlurAmount;
		Data.DepthBlurRadius = Settings.DepthOfFieldDepthBlurRadius;
		Data.FieldOfView = FVector2f(FMath::RadiansToDegrees(HalfFieldOfView.X) * 2.0f, FMath::RadiansToDegrees(HalfFieldOfView.Y) * 2.0f);
		Data.FocalLength = WorldUnitsToMillimeters * CocModel.VerticalFocalLength;
		Data.Squeeze = CocModel.Squeeze;
		Data.SensorSize = FVector2f(WorldUnitsToMillimeters * CocModel.SensorWidth, WorldUnitsToMillimeters * CocModel.SensorHeight);
		return Data;
	}

	static void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"How far out of focus each pixel is, from scene depth and the view's depth of field settings: 0 within the focal region (from the\n"
			"focal distance to the focal distance plus the focal region), rising linearly to 1 over the near transition region in front of it,\n"
			"and over the far transition region behind it.\n"
			"Focus: R8G8 at render resolution; R in front of the focal distance, G behind it, the other channel 0\n"
			"Data: the focus settings (world units), aperture, depth blur, field of view (degrees), and the physical camera model's focal length,\n"
			"squeeze and sensor size (millimeters)\n"
			"Only for views with depth of field enabled.");

		FBroker& Broker = FBroker::Get(View);
		const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = FocusEndpoint, .PrimaryOutput = FocusEndpointOutput, .Description = Description });
		if (Requests.IsEmpty())
		{
			return;
		}

		const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
		if (!DiaphragmDOF::IsEnabled(View) || !SceneTextures || View.GetFeatureLevel() < ERHIFeatureLevel::SM5)
		{
			for (const FRequest* Request : Requests)
			{
				Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("FocusUnavailable", "Depth of field is disabled for this view."));
			}
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "DepthOfFieldVisualization");

		const FIntPoint ViewSize = View.ViewRect.Size();
		const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(ViewSize, PF_R8G8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
		FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, TEXT("DepthOfField.Focus"));

		FDepthOfFieldFocusPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FDepthOfFieldFocusPS::FParameters>();
		PassParameters->View = View.ViewUniformBuffer;
		PassParameters->DepthTexture = SceneTextures->Depth.Resolve;
		PassParameters->ViewRectMin = View.ViewRect.Min;
		PassParameters->RenderTargets[0] = FRenderTargetBinding(Texture, ERenderTargetLoadAction::ENoAction);

		TShaderMapRef<FDepthOfFieldFocusPS> PixelShader(View.ShaderMap);
		FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("DepthOfField.Focus"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, ViewSize));

		const FDepthOfFieldFocusResponseData Data = GetFocusResponseData(View);

		for (const FRequest* Request : Requests)
		{
			FResponseBuilder Response;
			// Not copied: nothing writes the texture after it's computed.
			Response.Textures.Add({ .Name = FocusEndpointOutput, .Texture = FScreenPassTexture(Texture), .Flags = EResourceExportFlags::None });
			Response.Data = FInstancedStruct::Make(Data);
			Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		for (const FViewInfo& View : SceneRenderer.Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			RespondToEndpointRequests(GraphBuilder, View);
		}
	}
}

namespace UE::Renderer::DepthOfField::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		FVector4f GetViewUVToTextureUV(const FScreenPassTexture& Texture)
		{
			const FVector2f ExtentInverse(1.0f / Texture.Texture->Desc.Extent.X, 1.0f / Texture.Texture->Desc.Extent.Y);
			return FVector4f(FVector2f(Texture.ViewRect.Size()) * ExtentInverse, FVector2f(Texture.ViewRect.Min) * ExtentInverse);
		}

		void AddLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FDepthOfFieldFocusResponseData& Data)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Legend"), View, Output, [Data](FScreenDebugCanvas& Canvas)
			{
				const float X = 30;
				const float YStep = 14;
				float Y = 18;

				const auto DrawLine = [&Canvas, &Y, X, YStep](const FString& Line, const FLinearColor& Color = FLinearColor::White)
				{
					Canvas.DrawShadowedString(X, Y += YStep, *Line, Color);
				};

				Canvas.DrawShadowedString(20, Y += YStep, TEXT("Visualize Depth of Field"), FLinearColor(1, 1, 0));
				Y += YStep;

				DrawLine(TEXT("Blue is far, green is near, black is in focus"));
				Y += YStep;
				DrawLine(FString::Printf(TEXT("FocalDistance: %.2f"), Data.FocalDistance));
				DrawLine(FString::Printf(TEXT("Aperture F-stop: %.2f"), Data.Fstop));
				DrawLine(FString::Printf(TEXT("Aperture: f/%.2f"), Data.Fstop));
				Y += YStep;
				DrawLine(TEXT("DepthBlur (not related to Depth of Field, due to light traveling long distances in atmosphere)"));
				DrawLine(FString::Printf(TEXT("  km for 50%%: %.2f"), Data.DepthBlurAmount));
				DrawLine(FString::Printf(TEXT("  Radius (pixels in 1920x): %.2f"), Data.DepthBlurRadius));
				Y += YStep;

				const FLinearColor CameraColor(0.5f, 0.5f, 1.0f);
				DrawLine(FString::Printf(TEXT("Field Of View in deg.: %.1f x %.1f"), Data.FieldOfView.X, Data.FieldOfView.Y), CameraColor);
				DrawLine(FString::Printf(TEXT("Focal Length: %.1f mm"), Data.FocalLength), CameraColor);
				DrawLine(FString::Printf(TEXT("Squeeze Factor: %.1f"), Data.Squeeze), CameraColor);
				DrawLine(FString::Printf(TEXT("Sensor: %.1f x %.1f mm"), Data.SensorSize.X, Data.SensorSize.Y), CameraColor);
			});
		}

		class FDepthOfFieldViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeDOF)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.Focus = AddViewRequest(Renderer, ViewIndex, FocusEndpoint);

					// A bit of the scene's luminance is blended in to make navigation easier.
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
				const Requests::FPendingResponse* FocusResponse = GetResponse(Renderer, Requested.Focus);
				const FDepthOfFieldFocusResponseData* Data = FocusResponse ? FocusResponse->Data.GetPtr<FDepthOfFieldFocusResponseData>() : nullptr;
				const FScreenPassTexture Focus = GetTexture(FocusResponse);
				if (!Data || !Focus.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "DepthOfFieldVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const Requests::FPendingResponse* SceneColorResponse = GetResponse(Renderer, Requested.SceneColor);
				const FSceneColorResponseData* SceneColorData = SceneColorResponse ? SceneColorResponse->Data.GetPtr<FSceneColorResponseData>() : nullptr;
				const FScreenPassTexture SceneColor = SceneColorData ? GetTexture(SceneColorResponse) : FScreenPassTexture();
				const EDisplayColorEncoding Encoding = SceneColorData && SceneColor.IsValid() ? SceneColorData->Encoding : OutputEncoding;

				// The output's view rect as presented, drawn at the output resolution.
				const FIntPoint OverlaySize = Output.ViewRect.Size();
				const FBox2f CropUVRect = GetViewCropUVRect(View);
				// Floats hold any encoding, e.g. HDR output device values, without banding.
				const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_FloatRGBA, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
				FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("DepthOfField.Visualization"));

				FVisualizeDOFPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeDOFPS::FParameters>();
				PassParameters->FocusTexture = Focus.Texture;
				PassParameters->FocusUVScaleBias = GetViewUVToTextureUV(Focus);
				if (SceneColor.IsValid())
				{
					PassParameters->ColorTexture = SceneColor.Texture;
					PassParameters->ColorUVScaleBias = GetViewUVToTextureUV(SceneColor);
				}
				else
				{
					PassParameters->ColorTexture = GSystemTextures.GetBlackDummy(GraphBuilder);
					PassParameters->ColorUVScaleBias = FVector4f(1.0f, 1.0f, 0.0f, 0.0f);
				}
				PassParameters->PointSampler = TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
				PassParameters->OutputToViewUV = FVector4f(CropUVRect.GetSize() / FVector2f(OverlaySize), CropUVRect.Min);
				PassParameters->NearColor = FLinearColor(0, 0.8f, 0, 0);
				PassParameters->FarColor = FLinearColor(0, 0, 0.8f, 0);
				PassParameters->DisplayEncoding = GetDisplayEncodingParameters(View, Encoding);
				PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

				TShaderMapRef<FVisualizeDOFPS> PixelShader(View.ShaderMap);
				FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Colors"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));

				AddDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(Overlay), Output, OutputEncoding, GetDisplayCompositeFlags(Encoding) | EDisplayCompositeFlags::Opaque);

				AddLegendPass(GraphBuilder, View, Output, *Data);
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> Focus;
				TSharedPtr<const Requests::FRequest> SceneColor;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FDepthOfFieldViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::DepthOfField::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
