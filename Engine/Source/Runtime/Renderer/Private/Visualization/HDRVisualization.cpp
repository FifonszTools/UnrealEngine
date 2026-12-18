// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HDRVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/LightingShowFlags.h"
#include "RenderTargetViewModeCompositor.h"
#include "SceneRendering.h"

bool IsIlluminanceMeterSupportedByView(const FViewInfo& View)
{
	// The meter is a white patch stamped into the material buffers (see DebugProbeRendering.cpp), which deferred lighting then lights.
	// Forward shading lights in the base pass and has no material buffers to stamp; the path tracer doesn't light the material buffers.
	return !IsForwardShadingEnabled(View.GetShaderPlatform()) && !View.Family->EngineShowFlags.As<FLightingShowFlags>().PathTracing;
}

#if UE_WITH_RENDER_VISUALIZATION

#include "Curves/CurveFloat.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "PostProcess/PostProcessEyeAdaptation.h"
#include "PostProcess/PostProcessTonemap.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "ScreenDebugCanvas.h"
#include "ShaderCompilerCore.h"

static TAutoConsoleVariable<float> CVarEyeAdaptationVisualizeLuminanceScale(
	TEXT("r.EyeAdaptation.VisualizeLuminanceScale"),
	1.0f,
	TEXT("Scale applied to output when visualizing luminance.\n"),
	ECVF_RenderThreadSafe);

class FVisualizeHDRPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVisualizeHDRPS);
	SHADER_USE_PARAMETER_STRUCT(FVisualizeHDRPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT_INCLUDE(FTonemapperOutputDeviceParameters, OutputDevice)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Input)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureViewportParameters, Output)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, HDRSceneColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, HistogramTexture)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, HistogramBuffer)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D, LuminanceTexture)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, EyeAdaptationBuffer)
		SHADER_PARAMETER_SAMPLER(SamplerState, HDRSceneColorSampler)
		SHADER_PARAMETER_SAMPLER(SamplerState, SceneColorSampler)
		SHADER_PARAMETER_SAMPLER(SamplerState, LuminanceSampler)
		SHADER_PARAMETER_TEXTURE(Texture2D, MiniFontTexture)
		SHADER_PARAMETER_STRUCT(FEyeAdaptationParameters, EyeAdaptation)
		SHADER_PARAMETER(float, FilmSlope)
		SHADER_PARAMETER(float, FilmToe)
		SHADER_PARAMETER(float, FilmShoulder)
		SHADER_PARAMETER(float, FilmBlackClip)
		SHADER_PARAMETER(float, FilmWhiteClip)
		SHADER_PARAMETER(FScreenTransform, ColorUVToHDRSceneColorUV)
		SHADER_PARAMETER(FVector4f, HDRSceneColorUVBounds)
		SHADER_PARAMETER(FScreenTransform, ColorUVToLuminanceUV)
		SHADER_PARAMETER(FVector2f, IlluminanceMeterHDRSceneColorUV)
		SHADER_PARAMETER(FVector2f, IlluminanceMeterHDRSceneColorUVPerPixel)
		SHADER_PARAMETER(FIntPoint, IlluminanceMeterCenter)
		SHADER_PARAMETER(float, IlluminanceMeterEnabled)
		SHADER_PARAMETER(float, UsingIlluminance)
		SHADER_PARAMETER(float, LuminanceScale)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("EYE_ADAPTATION_VISUALIZE_DEBUG_TYPE_SCENE_COLOR"), int32(EEyeAdaptationVisualizeDebugType::SceneColor));
		OutEnvironment.SetDefine(TEXT("EYE_ADAPTATION_VISUALIZE_DEBUG_TYPE_HISTOGRAM"), int32(EEyeAdaptationVisualizeDebugType::Histogram));
		OutEnvironment.SetDefine(TEXT("EYE_ADAPTATION_VISUALIZE_DEBUG_TYPE_LUMINANCE"), int32(EEyeAdaptationVisualizeDebugType::Luminance));

		// This shader takes a very long time to compile with FXC, so we pre-compile it with DXC first and then forward the optimized HLSL to FXC.
		OutEnvironment.CompilerFlags.Add(CFLAG_PrecompileWithDXC);
	}
};

IMPLEMENT_GLOBAL_SHADER(FVisualizeHDRPS, "/Engine/Private/PostProcessVisualizeHDR.usf", "MainPS", SF_Pixel);

namespace UE::Renderer::EyeAdaptation
{
	namespace
	{
		FEyeAdaptationResponseData MakeEyeAdaptationData(const FViewInfo& View, const FEndpointInputs& Inputs)
		{
			const FPostProcessSettings& Settings = View.FinalPostProcessSettings;
			const float LuminanceMax = LuminanceMaxFromLensAttenuation();

			// Without the extended range, the brightness settings are luminance.
			const bool bExtendedLuminanceRange = IsExtendLuminanceRangeEnabled();

			// The percentages and histogram range as eye adaptation clamps them; the histogram range in log2 luminance either way.
			const FEyeAdaptationScalarParameters ScalarParameters = GetEyeAdaptationScalarParameters(View);
			const float PercentFromScale = 100.0f;
			const float HistogramLogMin = -ScalarParameters.HistogramBias / ScalarParameters.HistogramScale;
			const float HistogramLogMax = HistogramLogMin + 1.0f / ScalarParameters.HistogramScale;

			FEyeAdaptationResponseData Data;
			Data.AutoExposureMethod = GetAutoExposureMethod(View);
			// Without the precalculated illuminance, the histogram falls back to scene color.
			Data.bUsesIlluminance = IsAutoExposureUsingIlluminanceEnabled(View) && Inputs.Illuminance.IsValid();
			Data.LowPercent = ScalarParameters.ExposureLowPercent * PercentFromScale;
			Data.HighPercent = ScalarParameters.ExposureHighPercent * PercentFromScale;
			Data.MinBrightnessEV100 = bExtendedLuminanceRange ? Settings.AutoExposureMinBrightness : LuminanceToEV100(LuminanceMax, Settings.AutoExposureMinBrightness);
			Data.MaxBrightnessEV100 = bExtendedLuminanceRange ? Settings.AutoExposureMaxBrightness : LuminanceToEV100(LuminanceMax, Settings.AutoExposureMaxBrightness);
			Data.SpeedUp = Settings.AutoExposureSpeedUp;
			Data.SpeedDown = Settings.AutoExposureSpeedDown;
			Data.ExposureCompensationSettings = Settings.AutoExposureBias;
			Data.HistogramMinEV100 = Log2ToEV100(LuminanceMax, HistogramLogMin);
			Data.HistogramMaxEV100 = Log2ToEV100(LuminanceMax, HistogramLogMax);
			Data.PreExposure = View.PreExposure;

			const float AverageSceneLuminance = View.GetLastAverageSceneLuminance();
			if (AverageSceneLuminance > 0.0f)
			{
				// Log2(1 / 0.18) converts from average luminance to saturation luminance.
				Data.AverageSceneEV100 = LuminanceToEV100(LuminanceMax, AverageSceneLuminance) + FMath::Log2(1.0f / 0.18f);
				if (View.GetPostProcessRenderInputs().AutoExposureBiasCurve.IsSet())
				{
					Data.ExposureCompensationCurve = View.GetPostProcessRenderInputs().AutoExposureBiasCurve->Eval(Data.AverageSceneEV100);
				}
			}
			return Data;
		}
	}

	bool IsEyeAdaptationEndpointRequested(const FViewInfo& View)
	{
		const FNameBuilder EndpointName(EyeAdaptationEndpoint);
		return Requests::FBroker::Get(View).HasRequestForEndpointStartingWith(EndpointName);
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FEndpointInputs& Inputs)
	{
		using namespace UE::Renderer::Requests;

		FBroker& Broker = FBroker::Get(View);
		if (Inputs.EyeAdaptationBuffer)
		{
			static const FText Description = INVTEXT(
				"Auto exposure as applied by this frame's tonemapping, and what it's measured from; settings in Data.\n"
				"Exposure: buffer of 2 float4.\n"
				"  [0] = (exposure scale, target exposure scale, average scene luminance, exposure compensation scale); the exposure\n"
				"  scale multiplies scene luminance (not pre-exposed) and includes the compensation; the target is before smoothing.\n"
				"  [1].x = average local exposure.\n"
				"Histogram, when auto exposure measures one or the endpoint is requested: 64 buckets of relative weight over\n"
				"Data.HistogramMinEV100 to HistogramMaxEV100.\n"
				"  Desktop: float RGBA texture of 16x2 texels, bucket i in component i % 4 of texel (i / 4, 0); row 1 is internal.\n"
				"  Mobile: buffer of 64 uint.\n"
				"Illuminance, when Data.bUsesIlluminance: pre-exposed illuminance in R, at reduced resolution.");

			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, {
				.EndpointName = EyeAdaptationEndpoint,
				.PrimaryOutput = ExposureEndpointOutput,
				.Description = Description });
			if (!Requests.IsEmpty())
			{
				const FEyeAdaptationResponseData EyeAdaptationData = MakeEyeAdaptationData(View, Inputs);
				const FInstancedStruct Data = FInstancedStruct::Make(EyeAdaptationData);
				const bool bHasIlluminance = EyeAdaptationData.bUsesIlluminance;
				for (const FRequest* Request : Requests)
				{
					FResponseBuilder Response;
					Response.Buffers.Add({ .Name = ExposureEndpointOutput, .Buffer = Inputs.EyeAdaptationBuffer });
					if (Inputs.HistogramTexture)
					{
						Response.Textures.Add({ .Name = HistogramEndpointOutput, .Texture = FScreenPassTexture(Inputs.HistogramTexture) });
					}
					if (Inputs.HistogramBuffer)
					{
						Response.Buffers.Add({ .Name = HistogramEndpointOutput, .Buffer = Inputs.HistogramBuffer });
					}
					if (bHasIlluminance)
					{
						Response.Textures.Add({ .Name = IlluminanceEndpointOutput, .Texture = Inputs.Illuminance });
					}
					Response.Data = Data;
					Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
				}
			}
		}
	}
}

namespace UE::Renderer::EyeAdaptation::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/**
		 * Must match the patch DebugProbes.usf stamps: its center is above the view's center, and its size, in render resolution pixels
		 * times View.ResolutionFractionAndInv.x. That is output pixels with a temporal upscaler, and render resolution pixels without,
		 * where the fraction is forced to 1.
		 */
		constexpr float IlluminanceMeterOffsetY = 100.0f;

		/** HISTOGRAM_SIZE in PostProcessHistogramCommon.ush: the buckets the mobile visualization reads from HistogramBuffer. */
		constexpr uint32 HistogramBucketCount = 64;

		/** FVisualizeHDRPS draws the luminance meter at the center of the view, and the illuminance meter above it; their labels go above them. */
		constexpr float MeterLabelOffsetX = 10.0f;
		constexpr float MeterLabelOffsetY = 40.0f;

		class FHDRViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				const FEngineShowFlags& ShowFlags = Renderer.ViewFamily.EngineShowFlags;
				if (!ShowFlags.As<FVisualizeShowFlags>().VisualizeHDR || ShowFlags.As<FPrimitiveShowFlags>().Wireframe)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
					Requested.EyeAdaptation = AddViewRequest(Renderer, ViewIndex, EyeAdaptationEndpoint);
					Requested.SceneColorBeforeTonemap = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColorBeforeTonemap);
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
				const Requests::FPendingResponse* EyeAdaptationResponse = GetResponse(Renderer, Requested.EyeAdaptation);
				const FEyeAdaptationResponseData* Data = EyeAdaptationResponse ? EyeAdaptationResponse->Data.GetPtr<FEyeAdaptationResponseData>() : nullptr;
				const FRDGBufferRef ExposureBuffer = GetBuffer(EyeAdaptationResponse, ExposureEndpointOutput);
				const FScreenPassTexture SceneColor = GetTexture(GetResponse(Renderer, Requested.SceneColor));
				const FScreenPassTexture HDRSceneColor = GetTexture(GetResponse(Renderer, Requested.SceneColorBeforeTonemap));
				if (!Data || !ExposureBuffer || !SceneColor.IsValid() || !HDRSceneColor.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "HDRVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];

				// The visualization reads the color under it, and Output can be a back buffer that can't be read: scene color and the
				// authoring overlay are composed into an offscreen texture of the output's view rect first.
				FRDGTextureDesc ComposedDesc = FRDGTextureDesc::Create2D(
					Output.ViewRect.Size(),
					Output.Texture->Desc.Format,
					FClearValueBinding::None,
					TexCreate_RenderTargetable | TexCreate_ShaderResource | (Output.Texture->Desc.Flags & TexCreate_SRGB));
				const FScreenPassRenderTarget Composed(
					GraphBuilder.CreateTexture(ComposedDesc, TEXT("HDRVisualization.SceneColor")),
					FIntRect(FIntPoint::ZeroValue, Output.ViewRect.Size()),
					ERenderTargetLoadAction::ENoAction);
				const FViewLayer Layers[] =
				{
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				if (Layers[0].Texture.IsValid())
				{
					AddViewLayersPass(GraphBuilder, View, SceneColor, false, Layers, Composed, OutputEncoding);
				}
				else
				{
					AddDrawDisplayTexturePass(GraphBuilder, View, SceneColor, OutputEncoding, Composed, OutputEncoding);
				}

				const FScreenPassTextureViewport ComposedViewport(Composed);
				const FScreenPassTextureViewport OutputViewport(Output);
				const FScreenPassTextureViewport HDRSceneColorViewport(HDRSceneColor);

				// The composed texture shows the view as presented, the endpoints' textures the whole view.
				const FBox2f CropUVRect = GetViewCropUVRect(View);
				const FScreenTransform ComposedUVToViewUV(CropUVRect.GetSize(), CropUVRect.Min);
				const FVector2f HDRSceneColorExtent(HDRSceneColorViewport.Extent);

				const float StampResolutionFraction = View.CachedViewUniformShaderParameters->ResolutionFractionAndInv.X;
				const FVector2f IlluminanceMeterViewUVPerPixel = FVector2f(StampResolutionFraction) / FVector2f(View.ViewRect.Size());
				const FVector2f IlluminanceMeterViewUV(0.5f, 0.5f - IlluminanceMeterOffsetY * IlluminanceMeterViewUVPerPixel.Y);
				// Drawn above the luminance meter, which FVisualizeHDRPS centers in the output, so the two never overlap. It still reads the
				// patch through IlluminanceMeterHDRSceneColorUV; it only covers the patch when the view isn't cropped asymmetrically.
				const FIntPoint IlluminanceMeterCenter = Output.ViewRect.Min + Output.ViewRect.Size() / 2 - FIntPoint(0, int32(IlluminanceMeterOffsetY));
				const bool bIlluminanceMeterSupported = IsIlluminanceMeterSupportedByView(View);

				const FScreenPassTexture Illuminance = GetTexture(EyeAdaptationResponse, IlluminanceEndpointOutput);
				const bool bUsingIlluminance = Data->bUsesIlluminance && Illuminance.IsValid();
				const FScreenPassTexture HistogramTexture = GetTexture(EyeAdaptationResponse, HistogramEndpointOutput);
				const FRDGBufferRef HistogramBuffer = GetBuffer(EyeAdaptationResponse, HistogramEndpointOutput);

				FRHISamplerState* BilinearClampSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
				const FPostProcessSettings& Settings = View.FinalPostProcessSettings;

				FVisualizeHDRPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVisualizeHDRPS::FParameters>();
				PassParameters->RenderTargets[0] = Output.GetRenderTargetBinding();
				PassParameters->View = View.ViewUniformBuffer;
				PassParameters->Input = GetScreenPassTextureViewportParameters(ComposedViewport);
				PassParameters->Output = GetScreenPassTextureViewportParameters(OutputViewport);
				PassParameters->SceneColorTexture = Composed.Texture;
				PassParameters->SceneColorSampler = BilinearClampSampler;
				PassParameters->HDRSceneColorTexture = HDRSceneColor.Texture;
				PassParameters->HDRSceneColorSampler = BilinearClampSampler;
				PassParameters->LuminanceTexture = bUsingIlluminance ? Illuminance.Texture : GSystemTextures.GetBlackDummy(GraphBuilder);
				PassParameters->LuminanceSampler = TStaticSamplerState<SF_Point>::GetRHI();
				// Without a histogram, e.g. without auto exposure on mobile, the histogram is drawn empty.
				PassParameters->HistogramTexture = HistogramTexture.IsValid() ? HistogramTexture.Texture : GSystemTextures.GetBlackDummy(GraphBuilder);
				FRDGBufferRef BoundHistogramBuffer = HistogramBuffer;
				if (!BoundHistogramBuffer)
				{
					BoundHistogramBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), HistogramBucketCount), TEXT("HDRVisualization.EmptyHistogram"));
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(BoundHistogramBuffer, PF_R32_UINT), 0u);
				}
				PassParameters->HistogramBuffer = GraphBuilder.CreateSRV(BoundHistogramBuffer, PF_R32_UINT);
				PassParameters->EyeAdaptationBuffer = GraphBuilder.CreateSRV(ExposureBuffer);
				PassParameters->EyeAdaptation = GetEyeAdaptationParameters(GraphBuilder, View);
				PassParameters->OutputDevice = GetTonemapperOutputDeviceParameters(*View.Family);
				PassParameters->MiniFontTexture = GetMiniFontTexture();
				PassParameters->FilmSlope = Settings.FilmSlope;
				PassParameters->FilmToe = Settings.FilmToe;
				PassParameters->FilmShoulder = Settings.FilmShoulder;
				PassParameters->FilmBlackClip = Settings.FilmBlackClip;
				PassParameters->FilmWhiteClip = Settings.FilmWhiteClip;
				PassParameters->ColorUVToHDRSceneColorUV = ComposedUVToViewUV * FScreenTransform::ChangeTextureBasisFromTo(
					HDRSceneColorViewport, FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TextureUV);
				PassParameters->HDRSceneColorUVBounds = FVector4f(
					(FVector2f(HDRSceneColorViewport.Rect.Min) + 0.5f) / HDRSceneColorExtent,
					(FVector2f(HDRSceneColorViewport.Rect.Max) - 0.5f) / HDRSceneColorExtent);
				if (bUsingIlluminance)
				{
					PassParameters->ColorUVToLuminanceUV = ComposedUVToViewUV * FScreenTransform::ChangeTextureBasisFromTo(
						FScreenPassTextureViewport(Illuminance), FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TextureUV);
				}
				PassParameters->IlluminanceMeterHDRSceneColorUV = IlluminanceMeterViewUV * FScreenTransform::ChangeTextureBasisFromTo(
					HDRSceneColorViewport, FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TextureUV);
				PassParameters->IlluminanceMeterHDRSceneColorUVPerPixel = IlluminanceMeterViewUVPerPixel * FVector2f(HDRSceneColorViewport.Rect.Size()) / HDRSceneColorExtent;
				PassParameters->IlluminanceMeterCenter = IlluminanceMeterCenter;
				PassParameters->IlluminanceMeterEnabled = bIlluminanceMeterSupported ? 1.0f : 0.0f;
				PassParameters->UsingIlluminance = bUsingIlluminance ? 1.0f : 0.0f;
				PassParameters->LuminanceScale = CVarEyeAdaptationVisualizeLuminanceScale.GetValueOnRenderThread();

				TShaderMapRef<FVisualizeHDRPS> PixelShader(View.ShaderMap);
				AddDrawScreenPass(GraphBuilder, RDG_EVENT_NAME("VisualizeHDR"), View, OutputViewport, ComposedViewport, PixelShader, PassParameters);

				const FVector2f ViewSize(Output.ViewRect.Size());
				const FVector2f IlluminanceMeterLabel = FVector2f(IlluminanceMeterCenter - Output.ViewRect.Min) - FVector2f(MeterLabelOffsetX, MeterLabelOffsetY);
				AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output,
					[Data = *Data, ViewSize, IlluminanceMeterLabel, bIlluminanceMeterSupported](FScreenDebugCanvas& Canvas)
				{
					DrawLabels(Canvas, Data, ViewSize, IlluminanceMeterLabel, bIlluminanceMeterSupported);
				});
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
				TSharedPtr<const Requests::FRequest> EyeAdaptation;
				TSharedPtr<const Requests::FRequest> SceneColorBeforeTonemap;
			};

			/** In texels relative to the view. */
			static void DrawLabels(FScreenDebugCanvas& Canvas, const FEyeAdaptationResponseData& Data, const FVector2f& ViewSize, const FVector2f& IlluminanceMeterLabel,
				bool bIlluminanceMeterSupported)
			{
				const float X = 30.0f;
				float Y = 28.0f;
				const float YStep = 14.0f;
				const float ColumnWidth = 250.0f;

				const auto DrawLine = [&Canvas, X, &Y, YStep, ColumnWidth](const TCHAR* Label, const FString& Value, const FLinearColor& ValueColor)
				{
					Canvas.DrawShadowedString(X, Y += YStep, Label, FLinearColor::White);
					Canvas.DrawShadowedString(X + ColumnWidth, Y, *Value, ValueColor);
				};
				const FLinearColor Blue(0.3f, 0.3f, 1.0f);
				const FLinearColor Red(1.0f, 0.3f, 0.3f);

				Canvas.DrawShadowedString(X, Y += YStep, TEXT("HDR Histogram (EV100, max of RGB)"), FLinearColor::White);
				Y += 160.0f;

				const TCHAR* MethodName = TEXT("Unknown");
				switch (Data.AutoExposureMethod)
				{
				case EAutoExposureMethod::AEM_Basic:
					MethodName = TEXT("Basic");
					break;
				case EAutoExposureMethod::AEM_Histogram:
					MethodName = TEXT("Histogram");
					break;
				case EAutoExposureMethod::AEM_Manual:
					MethodName = TEXT("Manual");
					break;
				default:
					break;
				}
				DrawLine(TEXT("Auto Exposure Method:"), MethodName, FLinearColor::White);
				DrawLine(TEXT("Percent Low/High:"), FString::Printf(TEXT("%g%% .. %g%%"), Data.LowPercent, Data.HighPercent), FLinearColor::White);
				DrawLine(TEXT("EV100 Min/Max"), FString::Printf(TEXT("%.1f .. %.1f"), Data.MinBrightnessEV100, Data.MaxBrightnessEV100), Blue);
				DrawLine(TEXT("Speed Up/Down:"), FString::Printf(TEXT("%g / %g"), Data.SpeedUp, Data.SpeedDown), FLinearColor::White);
				DrawLine(TEXT("Average Scene EV100:"), FString::Printf(TEXT("%.3g"), Data.AverageSceneEV100), FLinearColor::White);
				DrawLine(TEXT("Exposure Compensation (Settings):"), FString::Printf(TEXT("%.3g"), Data.ExposureCompensationSettings), FLinearColor::White);
				DrawLine(TEXT("Exposure Compensation (Curve):"), FString::Printf(TEXT("%.3g"), Data.ExposureCompensationCurve), FLinearColor::White);
				DrawLine(TEXT("Exposure Compensation (All): "), FString::Printf(TEXT("%.3g"), Data.ExposureCompensationSettings + Data.ExposureCompensationCurve), Red);
				DrawLine(TEXT("Histogram EV100 Min/Max:"), FString::Printf(TEXT("%.1f .. %.1f"), Data.HistogramMinEV100, Data.HistogramMaxEV100), Blue);
				DrawLine(TEXT("PreExposure Value:"), FString::Printf(TEXT("%.5g"), Data.PreExposure), Blue);

				if (bIlluminanceMeterSupported)
				{
					Canvas.DrawShadowedString(IlluminanceMeterLabel.X, IlluminanceMeterLabel.Y, TEXT("Illuminance meter - over the hemisphere of the surface patch"), FLinearColor::White);
					Canvas.DrawShadowedString(IlluminanceMeterLabel.X, IlluminanceMeterLabel.Y + 15.0f, TEXT("                    (Forced to be a perfect white diffuse only surface)"), FLinearColor::White);
				}
				else
				{
					Canvas.DrawShadowedString(IlluminanceMeterLabel.X, IlluminanceMeterLabel.Y, TEXT("Illuminance meter - not available with Forward Shading"), FLinearColor::White);
				}

				Canvas.DrawShadowedString(ViewSize.X * 0.5f - MeterLabelOffsetX, ViewSize.Y * 0.5f - MeterLabelOffsetY, TEXT("Luminance meter"), FLinearColor::White);

				// EV100 values along the bottom of the histogram, which FVisualizeHDRPS draws 64 texels from the view's sides.
				const float HistogramMinX = 64.0f + 8.0f;
				const float HistogramSizeX = ViewSize.X - 64.0f * 2.0f - 20.0f;
				const float LabelY = ViewSize.Y - 68.0f + YStep;
				for (int32 Index = 0; Index <= 4; ++Index)
				{
					const float EV100 = FMath::Lerp(Data.HistogramMinEV100, Data.HistogramMaxEV100, Index / 4.0f);
					const float LabelX = HistogramMinX + FMath::TruncToFloat(Index * HistogramSizeX / 4.0f) - 5.0f;
					Canvas.DrawShadowedString(LabelX, LabelY, *FString::Printf(TEXT("%.2g"), EV100), Red);
				}
			}

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FHDRViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::EyeAdaptation
{
	bool IsEyeAdaptationEndpointRequested(const FViewInfo& View)
	{
		return false;
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FEndpointInputs& Inputs)
	{
	}
}

namespace UE::Renderer::EyeAdaptation::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
