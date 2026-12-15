// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TemporalUpscalerVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "EngineShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#define VISUALIZE_TSR_SHOW_FLAGS(Flag, FixedFlag) \
	FixedFlag(0, Enabled, NSLOCTEXT("UnrealEd", "VisualizeTSRSF", "Temporal Super Resolution"), .DefaultOn = EShowFlagInitModes::None)

UE_DEFINE_MODULAR_SHOW_FLAGS(FVisualizeTSRShowFlags, VisualizeTSR, SFG_Visualize, VISUALIZE_TSR_SHOW_FLAGS)

FName UE::Renderer::TSR::GetVisualizationEndpoint(EVisualization Visualization)
{
	static const FName Endpoints[] = {
#define UE_TSR_VISUALIZATION_ENDPOINT(Name) FName(TEXT("PostProcess.TSR." #Name)),
		UE_TSR_VISUALIZATIONS(UE_TSR_VISUALIZATION_ENDPOINT)
#undef UE_TSR_VISUALIZATION_ENDPOINT
	};
	check(int32(Visualization) >= 0 && int32(Visualization) < int32(EVisualization::MAX));
	return Endpoints[int32(Visualization)];
}

#if UE_WITH_RENDER_VISUALIZATION

#include "Algo/AnyOf.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessing.h"
#include "PostProcess/TemporalAA.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "SceneRendering.h"
#include "UnrealEngine.h"
#include "Visualization/MotionVectorsVisualization.h"
#include "Visualization/VisualizeTexture.h"

namespace
{
	/** The GPU memory of the view's history for the upscaler, including the ping-pong copy when it has one. */
	int64 GetHistorySizeBytes(const FViewInfo& View, EMainTAAPassConfig TAAConfig)
	{
		const int64 PingPongHistorySizeMultiplier = 2;
		if (TAAConfig == EMainTAAPassConfig::TAA)
		{
			return View.PrevViewInfo.TemporalAAHistory.GetGPUSizeBytes(/* bLogSizes = */ false) * PingPongHistorySizeMultiplier;
		}
		if (TAAConfig == EMainTAAPassConfig::TSR && View.PrevViewInfo.TSRHistory.IsValid())
		{
			const int64 HistorySize = View.PrevViewInfo.TSRHistory.GetGPUSizeBytes(/* bLogSizes = */ false);

			// Resurrection keeps several frames in the history's slices instead of ping-ponging.
			const bool bHasTSRHistoryResurrection = View.PrevViewInfo.TSRHistory.MetadataArray->GetDesc().ArraySize > 1;
			return bHasTSRHistoryResurrection ? HistorySize : HistorySize * PingPongHistorySizeMultiplier;
		}
		if (TAAConfig == EMainTAAPassConfig::ThirdParty && View.PrevViewInfo.ThirdPartyTemporalUpscalerHistory.IsValid())
		{
			return View.PrevViewInfo.ThirdPartyTemporalUpscalerHistory->GetGPUSizeBytes();
		}
		if (TAAConfig == EMainTAAPassConfig::MobileTSR)
		{
			// Mobile TSR's output is its next history, and TemporalAAHistory.RT[0] is the same texture
			return View.PrevViewInfo.MobileTSRHistory.GetGPUSizeBytes(/* bLogSizes = */ false) * PingPongHistorySizeMultiplier;
		}
		return 0;
	}
}

void UE::Renderer::TemporalUpscaler::RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FEndpointInputs* Inputs)
{
	using namespace UE::Renderer::Requests;

	static const FText Description = INVTEXT(
		"The inputs and output of the main temporal upscaler (TAA, TSR, mobile TSR or a third party upscaler), as it ran this frame.\n"
		"SceneDepth: scene depth at the render resolution (device Z).\n"
		"SceneColor: the upscaler's scene color input at the render resolution, pre-exposed linear, before the tonemapper.\n"
		"Translucency: TSR only, the translucency rendered after depth of field that TSR composes, at its resolution; color premultiplied,\n"
		"alpha the transmittance. Missing without such translucency.\n"
		"FlickeringLuma: TSR only, the luma TSR's anti-flickering heuristic measures. Missing when TSR doesn't measure it.\n"
		"Output: the upscaled scene color at the secondary resolution, pre-exposed linear, before the tonemapper. Mobile TSR keeps depth in its alpha.\n"
		"Data: the upscaler, the resolution and format of its scene color input and output, its history's memory, alpha support and the\n"
		"pre-exposure.\n"
		"Fails when the view has no temporal upscaler.");

	FBroker& Broker = FBroker::Get(View);
	const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, {
		.EndpointName = VisualizationEndpoint,
		.PrimaryOutput = OutputEndpointOutput,
		.Description = Description });
	if (Requests.IsEmpty())
	{
		return;
	}

	if (!Inputs)
	{
		for (const FRequest* Request : Requests)
		{
			Broker.Fail(*Request, EResultCode::Unavailable, NSLOCTEXT("TemporalUpscaler", "NoTemporalUpscaler", "The view has no temporal upscaler."));
		}
		return;
	}

	RDG_EVENT_SCOPE(GraphBuilder, "TemporalUpscalerEndpoint");

	// The upscaler can output a slice of a texture array; responses hold 2D textures.
	FRDGTextureRef OutputTexture = Inputs->Output.TextureSRV->Desc.Texture;
	EResourceExportFlags OutputFlags = EResourceExportFlags::Copy;
	if (OutputTexture->Desc.IsTextureArray())
	{
		FRDGTextureDesc Desc = OutputTexture->Desc;
		Desc.Dimension = ETextureDimension::Texture2D;
		Desc.ArraySize = 1;
		Desc.NumMips = 1;
		FRDGTextureRef SliceTexture = GraphBuilder.CreateTexture(Desc, OutputTexture->Name);

		FRHICopyTextureInfo CopyInfo;
		CopyInfo.SourceSliceIndex = Inputs->Output.TextureSRV->Desc.FirstArraySlice;
		AddCopyTexturePass(GraphBuilder, OutputTexture, SliceTexture, CopyInfo);

		OutputTexture = SliceTexture;

		// The copy is never written after this, so the broker needn't copy it again.
		OutputFlags = EResourceExportFlags::None;
	}

	FTemporalUpscalerVisualizationResponseData Data;
	Data.Upscaler = Inputs->TAAConfig == EMainTAAPassConfig::TSR ? ETemporalUpscalerVisualizationType::TSR
		: Inputs->TAAConfig == EMainTAAPassConfig::ThirdParty ? ETemporalUpscalerVisualizationType::ThirdParty
		: Inputs->TAAConfig == EMainTAAPassConfig::MobileTSR ? ETemporalUpscalerVisualizationType::MobileTSR
		: ETemporalUpscalerVisualizationType::TAA;
	if (Inputs->TAAConfig == EMainTAAPassConfig::ThirdParty)
	{
		Data.ThirdPartyName = View.Family->GetTemporalUpscalerInterface()->GetDebugName();
	}
	Data.InputSize = Inputs->SceneColor.ViewRect.Size();
	Data.InputFormat = Inputs->SceneColor.Texture->Desc.Format;
	Data.OutputSize = Inputs->Output.ViewRect.Size();
	Data.OutputFormat = OutputTexture->Desc.Format;
	Data.HistorySizeBytes = GetHistorySizeBytes(View, Inputs->TAAConfig);
	Data.bSupportsAlpha = Inputs->TAAConfig == EMainTAAPassConfig::TSR ? IsTSRAlphaChannelEnabled()
		: Inputs->TAAConfig == EMainTAAPassConfig::TAA && IsPostProcessingWithAlphaChannelSupported();
	Data.PreExposure = View.PreExposure;
	const FInstancedStruct ResponseData = FInstancedStruct::Make(Data);

	for (const FRequest* Request : Requests)
	{
		FResponseBuilder Response;
		Response.Textures.Add({ .Name = SceneDepthEndpointOutput, .Texture = Inputs->SceneDepth });
		Response.Textures.Add({ .Name = SceneColorEndpointOutput, .Texture = Inputs->SceneColor });
		if (Inputs->Translucency.IsValid())
		{
			Response.Textures.Add({ .Name = TranslucencyEndpointOutput, .Texture = Inputs->Translucency });
		}
		if (Inputs->FlickeringLuma.IsValid())
		{
			Response.Textures.Add({ .Name = FlickeringLumaEndpointOutput, .Texture = Inputs->FlickeringLuma });
		}
		Response.Textures.Add({ .Name = OutputEndpointOutput, .Texture = FScreenPassTexture(OutputTexture, Inputs->Output.ViewRect), .Flags = OutputFlags });
		Response.Data = ResponseData;
		Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
	}
}

namespace UE::Renderer::TemporalUpscaler::ViewModes
{
	using namespace UE::Renderer::ViewModes;
	using UE::Renderer::TSR::EVisualization;

	namespace
	{
		/** How a tile's texture is made displayable. */
		enum class ETileDecode : uint8
		{
			/** Composited per the tile's flags. */
			None,
			/** VisualizeTexture's decoding of device Z. The format can't tell: the broker resamples depth into a color format. */
			Depth,
			/** VisualizeTexture's decoding of the alpha channel. */
			Alpha,
		};

		/** Scene-referred tiles are composited with EDisplayCompositeFlags::SceneReferred. */
		constexpr EDisplayCompositeFlags SceneReferredFlags = EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SceneReferred;

		/** The pre-exposure of a response's scene-referred outputs. */
		float GetPreExposure(const Requests::FPendingResponse& Response)
		{
			if (const FTSRVisualizationResponseData* TSRData = Response.Data.GetPtr<FTSRVisualizationResponseData>())
			{
				return TSRData->PreExposure;
			}
			if (const FTemporalUpscalerVisualizationResponseData* TemporalUpscalerData = Response.Data.GetPtr<FTemporalUpscalerVisualizationResponseData>())
			{
				return TemporalUpscalerData->PreExposure;
			}
			return 1.0f;
		}

		/** A tile of a 4x4 overview, showing the center of an endpoint output. */
		struct FTile
		{
			/** The column and row in the overview. */
			FIntPoint Cell = FIntPoint::ZeroValue;

			FName Endpoint;
			FName Output;
			FString Label;
			EDisplayCompositeFlags Flags = EDisplayCompositeFlags::Opaque;
			ETileDecode Decode = ETileDecode::None;

			/** Only drawn when the upscaler processes alpha. */
			bool bRequiresAlpha = false;

			/** The color is in the encoding of FMotionVectorsVisualizationResponseData. */
			bool bMotionVectorsEncoding = false;

			/** The request parameters of Endpoint. */
			FInstancedStruct Parameters;
		};

		constexpr int32 OverviewTileCount = 4;

		enum class EMode : uint8
		{
			/** VisualizeTemporalUpscaler: the upscaler's inputs and outputs, with a summary. */
			TemporalUpscalerOverview,
			/** VisualizeTSR or r.TSR.Visualize=-1/-2. */
			TSROverview,
			/** r.TSR.Visualize=-3. */
			TSRReprojectionFieldOverview,
			/** r.TSR.Visualize>=0: one visualization over the whole view. */
			TSRSingle,
		};

		/** The cell of the summary in the temporal upscaler overview. */
		const FIntPoint SummaryCell(0, 3);

		/** The summary below the overview tiles: the upscaler, resolutions, exposure, alpha, history memory, sharpening and lens distortion. */
		TArray<FString> GetTemporalUpscalerSummary(const FViewInfo& View, const FTemporalUpscalerVisualizationResponseData& Data)
		{
			TArray<FString> Lines;
			if (Data.Upscaler == ETemporalUpscalerVisualizationType::ThirdParty)
			{
				Lines.Add(FString::Printf(TEXT("ThirdParty TemporalUpscaler: %s"), *Data.ThirdPartyName));
			}
			else
			{
				static const IConsoleVariable* CVarAntiAliasingQuality = IConsoleManager::Get().FindConsoleVariable(TEXT("sg.AntiAliasingQuality"));
				const int32 AntiAliasingQuality = CVarAntiAliasingQuality ? CVarAntiAliasingQuality->GetInt() : 0;
				const TCHAR* UpscalerName = Data.Upscaler == ETemporalUpscalerVisualizationType::TSR ? TEXT("TSR")
					: Data.Upscaler == ETemporalUpscalerVisualizationType::MobileTSR ? TEXT("Mobile TSR")
					: TEXT("TAA");
				Lines.Add(FString::Printf(TEXT("TemporalUpscaler: %s (sg.AntiAliasingQuality=%d)"), UpscalerName, AntiAliasingQuality));
			}

			Lines.Add(FString::Printf(TEXT("Input: %dx%d %s"), Data.InputSize.X, Data.InputSize.Y, GPixelFormats[Data.InputFormat].Name));
			Lines.Add(FString::Printf(TEXT("Output: %dx%d %s"), Data.OutputSize.X, Data.OutputSize.Y, GPixelFormats[Data.OutputFormat].Name));

			static const IConsoleVariable* CVarPreExposureOverride = IConsoleManager::Get().FindConsoleVariable(TEXT("r.EyeAdaptation.PreExposureOverride"));
			FString PreExposure = FString::Printf(TEXT("PreExposure: %f"), Data.PreExposure);
			if (CVarPreExposureOverride && CVarPreExposureOverride->GetFloat() > 0.0f)
			{
				PreExposure += TEXT(" (r.EyeAdaptation.PreExposureOverride)");
			}
			Lines.Add(PreExposure);

			const TCHAR* AlphaSetting = Data.Upscaler == ETemporalUpscalerVisualizationType::TSR ? TEXT("r.TSR.AlphaChannel")
				: Data.Upscaler == ETemporalUpscalerVisualizationType::MobileTSR ? TEXT("mobile TSR keeps depth in alpha")
				: TEXT("r.PostProcessing.PropagateAlpha");
			const FString Alpha = Data.Upscaler == ETemporalUpscalerVisualizationType::ThirdParty ? FString(TEXT("Unknown"))
				: FString::Printf(TEXT("%s (%s)"), Data.bSupportsAlpha ? TEXT("Yes") : TEXT("No"), AlphaSetting);
			Lines.Add(FString::Printf(TEXT("Support Alpha: %s"), *Alpha));
			Lines.Add(FString::Printf(TEXT("History VRAM footprint: %.1f MB"), float(Data.HistorySizeBytes) / float(1024 * 1024)));

			static const IConsoleVariable* CVarSharpen = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Tonemapper.Sharpen"));
			float Sharpen = CVarSharpen ? CVarSharpen->GetFloat() : -1.0f;
			Sharpen = Sharpen < 0.0f ? View.FinalPostProcessSettings.Sharpen : Sharpen;
			Lines.Add(Sharpen > 0.0f ? FString::Printf(TEXT("Tonemapper Sharpen: %f"), Sharpen) : FString(TEXT("Tonemapper Sharpen: Off")));

			Lines.Add(View.LensDistortionLUT.IsEnabled()
				? FString::Printf(TEXT("Lens Distortion: Enabled (%3.1f%% Additional Upscale)"), View.LensDistortionLUT.ResolutionFraction * 100.0f)
				: FString(TEXT("Lens Distortion: Disabled")));
			return Lines;
		}

		/** The legend of the TSR outline visualizations. Colors = the k* constants of TSRVisualize.usf. */
		void AddTSROutlineLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, EVisualization Visualization)
		{
			struct FLegendEntry
			{
				const TCHAR* Text;
				FLinearColor Color;
			};
			static const FLegendEntry Legend[] = {
				{ TEXT("TSR Outline (r.TSR.Visualize=16)"), FLinearColor(1.00f, 1.00f, 0.00f) },
				{ TEXT("dark: this frame's lines"), FLinearColor(0.75f, 0.75f, 0.75f) },
				{ TEXT("red: outline history invalid (geometry)"), FLinearColor(1.00f, 0.10f, 0.10f) },
				{ TEXT("orange: moving silhouette ring"), FLinearColor(1.00f, 0.75f, 0.10f) },
				{ TEXT("cyan: next to a depth silhouette (never responsive)"), FLinearColor(0.10f, 1.00f, 1.00f) },
				{ TEXT("green: responsive (history clamped to the frame)"), FLinearColor(0.10f, 1.00f, 0.10f) },
				{ TEXT("pink: camera cut"), FLinearColor(1.00f, 0.10f, 0.50f) },
				{ TEXT("half gray: outline path off for this view"), FLinearColor(0.40f, 0.40f, 0.40f) },
			};
			static const FLegendEntry HistoryLegend[] = {
				{ TEXT("TSR Outline History 17: black = line drawn by TSR (out of focus hidden)"), FLinearColor(1.00f, 1.00f, 0.00f) },
			};
			const TConstArrayView<FLegendEntry> Entries = Visualization == EVisualization::Outline ? MakeArrayView(Legend) : MakeArrayView(HistoryLegend);

			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("TSR Outline Legend"), View, Output, [Entries](FCanvas& Canvas)
			{
				float Y = 8.0f;
				for (const FLegendEntry& Entry : Entries)
				{
					Canvas.DrawShadowedString(8.0f, Y, Entry.Text, GetStatsFont(), Entry.Color);
					Y += 14.0f;
				}
			});
		}

		class FTemporalUpscalerViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				const FEngineShowFlags& EngineShowFlags = Renderer.ViewFamily.EngineShowFlags;

				// Defined by TemporalSuperResolution.cpp: >= 0 = one visualization, -1 = overview with the show flag, -2 = overview,
				// -3 = reprojection field overview.
				static const IConsoleVariable* TSRVisualizeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TSR.Visualize"));
				const int32 TSRVisualize = TSRVisualizeCVar ? FMath::Clamp(TSRVisualizeCVar->GetInt(), -3, int32(EVisualization::MAX) - 1) : -1;

				// Only TSR answers its visualizations' requests.
				const bool bAnyViewUsesTSR = Algo::AnyOf(Renderer.Views, [](const FViewInfo& View) { return GetMainTAAPassConfig(View) == EMainTAAPassConfig::TSR; });
				if (bAnyViewUsesTSR && TSRVisualize >= 0)
				{
					Mode = EMode::TSRSingle;
				}
				else if (bAnyViewUsesTSR && TSRVisualize == -3)
				{
					Mode = EMode::TSRReprojectionFieldOverview;
				}
				else if (bAnyViewUsesTSR && (TSRVisualize == -2 || EngineShowFlags.As<FVisualizeTSRShowFlags>().Enabled))
				{
					Mode = EMode::TSROverview;
				}
				else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeTemporalUpscaler)
				{
					Mode = EMode::TemporalUpscalerOverview;
				}
				else
				{
					return false;
				}

				const auto AddTSRTile = [this](FIntPoint Cell, EVisualization Visualization, const TCHAR* Label)
				{
					Tiles.Add({ .Cell = Cell, .Endpoint = TSR::GetVisualizationEndpoint(Visualization), .Output = TSR::VisualizationEndpointOutput, .Label = Label,
						.Flags = SceneReferredFlags });
				};

				switch (Mode)
				{
				case EMode::TSRSingle:
					SingleVisualization = EVisualization(TSRVisualize);
					break;

				case EMode::TSRReprojectionFieldOverview:
					AddTSRTile({ 0, 0 }, EVisualization::ReprojectionFieldSummary, TEXT("Reprojection Field Summary"));
					AddTSRTile({ 1, 0 }, EVisualization::ReprojectionFieldNullJacobian, TEXT("Reprojection Field's Null Jacobian"));
					AddTSRTile({ 2, 0 }, EVisualization::ReprojectionFieldClampedJacobian, TEXT("Reprojection Field's Clamped Jacobian"));
					AddTSRTile({ 3, 0 }, EVisualization::ReprojectionFieldDilatedJacobian, TEXT("Reprojection Field's Dilated Jacobian"));
					AddTSRTile({ 0, 1 }, EVisualization::ReprojectionFieldOffset, TEXT("Reprojection Field's Offset"));
					AddTSRTile({ 0, 2 }, EVisualization::ReprojectionFieldOffsetCoverage, TEXT("Reprojection Field's Offset Coverage"));
					AddTSRTile({ 0, 3 }, EVisualization::ReprojectionFieldAA, TEXT("Reprojection Field's Anti-Aliasing"));
					break;

				case EMode::TSROverview:
					AddTSRTile({ 0, 0 }, EVisualization::HistorySampleCount, TEXT("Accumulated Sample Count"));
					AddTSRTile({ 1, 0 }, EVisualization::ParallaxDisocclusionMask, TEXT("Parallax Disocclusion"));
					AddTSRTile({ 2, 0 }, EVisualization::HistoryRejection, TEXT("History Rejection"));
					AddTSRTile({ 3, 0 }, EVisualization::HistoryClamp, TEXT("History Clamp"));
					AddTSRTile({ 0, 1 }, EVisualization::ResurrectionMask, TEXT("Resurrection Mask"));
					AddTSRTile({ 0, 2 }, EVisualization::ResurrectedColor, TEXT("Resurrected Frame"));
					AddTSRTile({ 0, 3 }, EVisualization::SpatialAntiAliasingMask, TEXT("Spatial Anti-Aliasing"));
					AddTSRTile({ 1, 3 }, EVisualization::ReprojectionFieldSummary, TEXT("Reprojection Field (r.TSR.Visualize=-3)"));
					AddTSRTile({ 3, 1 }, EVisualization::AntiFlickering, TEXT("Flickering Temporal Analysis"));
					AddTSRTile({ 3, 2 }, EVisualization::ThinGeometry, TEXT("Thin Geometry Detection"));
					break;

				case EMode::TemporalUpscalerOverview:
				{
					const EDisplayCompositeFlags Displayable = EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB;
					Tiles.Add({ .Cell = { 0, 0 }, .Endpoint = VisualizationEndpoint, .Output = SceneDepthEndpointOutput, .Label = TEXT("Scene Depth"),
						.Flags = Displayable, .Decode = ETileDecode::Depth });
					Tiles.Add({ .Cell = { 1, 0 }, .Endpoint = VisualizationEndpoint, .Output = SceneColorEndpointOutput, .Label = TEXT("Scene Color"),
						.Flags = SceneReferredFlags });
					Tiles.Add({ .Cell = { 1, 3 }, .Endpoint = VisualizationEndpoint, .Output = SceneColorEndpointOutput, .Label = TEXT("Scene Color A"),
						.Flags = Displayable, .Decode = ETileDecode::Alpha, .bRequiresAlpha = true });
					Tiles.Add({ .Cell = { 2, 0 }, .Endpoint = VisualizationEndpoint, .Output = TranslucencyEndpointOutput, .Label = TEXT("PostDOF Translucency"),
						.Flags = SceneReferredFlags });
					Tiles.Add({ .Cell = { 3, 0 }, .Endpoint = VisualizationEndpoint, .Output = TranslucencyEndpointOutput, .Label = TEXT("PostDOF Translucency A"),
						.Flags = Displayable, .Decode = ETileDecode::Alpha });
					Tiles.Add({ .Cell = { 0, 1 }, .Endpoint = MotionBlur::VelocityEndpoint, .Output = MotionBlur::VelocityEndpointOutput,
						.Label = TEXT("show VisualizeMotionBlur"), .Flags = Displayable,
						.Parameters = FInstancedStruct::Make(MotionVectors::ViewModes::GetMotionBlurVisualizationParameters()) });
					Tiles.Add({ .Cell = { 0, 2 }, .Endpoint = MotionVectors::VisualizationEndpoint, .Output = MotionVectors::VisualizationEndpointOutput,
						.Label = TEXT("show VisualizeReprojection"), .bMotionVectorsEncoding = true });
					Tiles.Add({ .Cell = { 3, 1 }, .Endpoint = VisualizationEndpoint, .Output = FlickeringLumaEndpointOutput, .Label = TEXT("Flickering Luma"),
						.Flags = Displayable });
					Tiles.Add({ .Cell = { 3, 2 }, .Endpoint = MotionVectors::PixelAnimationEndpoint, .Output = MotionVectors::VisualizationEndpointOutput,
						.Label = TEXT("UMaterial::bHasPixelAnimation"), .Flags = Displayable });
					Tiles.Add({ .Cell = { 3, 3 }, .Endpoint = VisualizationEndpoint, .Output = OutputEndpointOutput, .Label = TEXT("Output"),
						.Flags = SceneReferredFlags });
					Tiles.Add({ .Cell = { 2, 3 }, .Endpoint = VisualizationEndpoint, .Output = OutputEndpointOutput, .Label = TEXT("Output A"),
						.Flags = Displayable, .Decode = ETileDecode::Alpha, .bRequiresAlpha = true });
					break;
				}
				}

				const bool bOverview = Mode != EMode::TSRSingle;
				// Overview tiles of TSR show the center half of the view at a quarter of its size.
				const float Scale = Mode == EMode::TSROverview || Mode == EMode::TSRReprojectionFieldOverview ? 0.5f : 1.0f;

				// Overview tiles show the center half of the view: requesting only that lets producers skip the rest, e.g. TSR's visualizations.
				Requests::FOutputTransform TileTransform{ .MaxScale = Scale };
				if (bOverview)
				{
					TileTransform.Crop = FBox2f(FVector2f(0.25f), FVector2f(0.75f));
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& ViewRequest = ViewRequests[ViewIndex];
					if (!bOverview)
					{
						const FName Endpoint = TSR::GetVisualizationEndpoint(SingleVisualization);
						ViewRequest.ByEndpoint.Add(Endpoint, AddViewRequest(Renderer, ViewIndex, Endpoint, TileTransform));
						continue;
					}

					ViewRequest.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					for (const FTile& Tile : Tiles)
					{
						if (!ViewRequest.ByEndpoint.Contains(Tile.Endpoint))
						{
							ViewRequest.ByEndpoint.Add(Tile.Endpoint, AddViewRequest(Renderer, ViewIndex, Tile.Endpoint, TileTransform, Tile.Parameters));
						}
					}
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FViewRequests& ViewRequest = ViewRequests[ViewIndex];
				RDG_EVENT_SCOPE(GraphBuilder, "TemporalUpscalerVisualization");

				if (Mode == EMode::TSRSingle)
				{
					const Requests::FPendingResponse* Response = GetResponse(Renderer, ViewRequest.ByEndpoint.FindRef(TSR::GetVisualizationEndpoint(SingleVisualization)));
					const FScreenPassTexture Color = GetTexture(Response, TSR::VisualizationEndpointOutput);
					if (Response && Color.IsValid())
					{
						AddDisplayCompositePass(GraphBuilder, View, Color, Output, OutputEncoding, SceneReferredFlags, GetUncroppedViewRect(View, Output.ViewRect),
							FScreenPassTexture(), GetPreExposure(*Response));
						if (SingleVisualization == EVisualization::Outline || SingleVisualization == EVisualization::OutlineHistory)
						{
							AddTSROutlineLegendPass(GraphBuilder, View, FScreenPassRenderTarget(Output, ERenderTargetLoadAction::ELoad), SingleVisualization);
						}
					}
					return;
				}

				const Requests::FPendingResponse* TemporalUpscalerResponse = GetResponse(Renderer, ViewRequest.ByEndpoint.FindRef(FName(VisualizationEndpoint)));
				const FTemporalUpscalerVisualizationResponseData* TemporalUpscalerData = TemporalUpscalerResponse
					? TemporalUpscalerResponse->Data.GetPtr<FTemporalUpscalerVisualizationResponseData>() : nullptr;
				if (Mode == EMode::TemporalUpscalerOverview && !TemporalUpscalerData)
				{
					AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("VisualizeTemporalUpscaler Text"), View, FScreenPassRenderTarget(Output, ERenderTargetLoadAction::ELoad),
						[](FCanvas& Canvas)
					{
						Canvas.DrawShadowedString(60.0f, 60.0f, TEXT("No temporal upscaler used"), GetStatsFont(), FLinearColor::Red);
					});
					return;
				}

				// The tiles are opaque blocks over scene color, so nothing is blended into Output.
				const Requests::FPendingResponse* SceneColorResponse = GetResponse(Renderer, ViewRequest.SceneColor);
				const FSceneColorResponseData* SceneColorData = SceneColorResponse ? SceneColorResponse->Data.GetPtr<FSceneColorResponseData>() : nullptr;
				const FScreenPassTexture SceneColor = GetTexture(SceneColorResponse);
				if (SceneColorData && SceneColor.IsValid())
				{
					AddDrawDisplayTexturePass(GraphBuilder, View, SceneColor, SceneColorData->Encoding, Output, OutputEncoding);
				}

				struct FTileLabel
				{
					FString Label;
					FIntRect Rect;
				};
				TArray<FTileLabel> TileLabels;

				const FIntPoint TileSize = Output.ViewRect.Size() / OverviewTileCount;
				for (const FTile& Tile : Tiles)
				{
					if (Tile.bRequiresAlpha && !(TemporalUpscalerData && TemporalUpscalerData->bSupportsAlpha))
					{
						continue;
					}

					const Requests::FPendingResponse* Response = GetResponse(Renderer, ViewRequest.ByEndpoint.FindRef(Tile.Endpoint));
					if (!Response)
					{
						continue;
					}
					FScreenPassTexture Texture = GetTexture(Response, Tile.Output);
					if (!Texture.IsValid())
					{
						continue;
					}

					EDisplayCompositeFlags Flags = Tile.Flags;
					if (Tile.bMotionVectorsEncoding)
					{
						const FMotionVectorsVisualizationResponseData* Data = Response->Data.GetPtr<FMotionVectorsVisualizationResponseData>();
						if (!Data)
						{
							continue;
						}
						Flags = GetDisplayCompositeFlags(Data->Encoding) | EDisplayCompositeFlags::Opaque;
					}

					if (Tile.Decode == ETileDecode::Depth)
					{
						Texture.Texture = UE::Renderer::VisualizeTexture::AddVisualizeTexturePass(GraphBuilder, View.ShaderMap, Texture.Texture,
							UE::Renderer::VisualizeTexture::FConfig(), UE::Renderer::VisualizeTexture::EInputValueMapping::Depth);
					}
					else if (Tile.Decode == ETileDecode::Alpha)
					{
						Texture.Texture = UE::Renderer::VisualizeTexture::AddVisualizeTextureAlphaPass(GraphBuilder, View.ShaderMap, Texture.Texture);
					}

					const FIntPoint TileMin = Output.ViewRect.Min + Tile.Cell * TileSize;
					const FIntRect TileRect(TileMin, TileMin + TileSize);
					AddClippedDisplayCompositePass(GraphBuilder, View, Texture, TileRect, Output, OutputEncoding, Flags, GetPreExposure(*Response));
					TileLabels.Add({ Tile.Label, TileRect - Output.ViewRect.Min });
				}

				TArray<FString> Summary;
				if (TemporalUpscalerData)
				{
					TileLabels.Add({ TEXT("Summary"), FIntRect(SummaryCell * TileSize, (SummaryCell + FIntPoint(1, 1)) * TileSize) });
					Summary = GetTemporalUpscalerSummary(View, *TemporalUpscalerData);
				}

				AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, FScreenPassRenderTarget(Output, ERenderTargetLoadAction::ELoad),
					[TileLabels = MoveTemp(TileLabels), Summary = MoveTemp(Summary), ViewHeight = Output.ViewRect.Height()](FCanvas& Canvas)
				{
					const FLinearColor LabelColor(1, 1, 0);
					for (const FTileLabel& TileLabel : TileLabels)
					{
						FCanvasBoxItem Border(FVector2D(TileLabel.Rect.Min), FVector2D(TileLabel.Rect.Size()));
						Border.SetColor(FLinearColor::Black);
						Canvas.DrawItem(Border);
						Canvas.DrawShadowedString(TileLabel.Rect.Min.X + 8, TileLabel.Rect.Max.Y - 19, *TileLabel.Label, GetStatsFont(), LabelColor);
					}

					for (int32 LineIndex = 0; LineIndex < Summary.Num(); ++LineIndex)
					{
						Canvas.DrawShadowedString(20, 20 + 22 * LineIndex + (ViewHeight * 3) / 4, *Summary[LineIndex], GetStatsFont(), FLinearColor::White);
					}
				});
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> SceneColor;

				/** Of the overview's tiles, or the single visualization's. */
				TMap<FName, TSharedPtr<const Requests::FRequest>> ByEndpoint;
			};

			EMode Mode = EMode::TemporalUpscalerOverview;
			EVisualization SingleVisualization = EVisualization::HistorySampleCount;

			/** Of the overview. */
			TArray<FTile> Tiles;

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FTemporalUpscalerViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

void UE::Renderer::TemporalUpscaler::RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FEndpointInputs* Inputs)
{
}

namespace UE::Renderer::TemporalUpscaler::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
