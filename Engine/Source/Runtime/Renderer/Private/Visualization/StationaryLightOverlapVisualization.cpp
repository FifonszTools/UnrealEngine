// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StationaryLightOverlapVisualization.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "ComplexityVisualization.h"
#include "DebugViewModeVisualization.h"
#include "Engine/Engine.h"
#include "LightRendering.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RayTracing/RaytracingOptions.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderUtils.h"
#include "SceneRendering.h"
#include "SceneTextures.h"
#include "ScreenDebugCanvas.h"
#include "ScreenPass.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "Substrate/Substrate.h"

#define LOCTEXT_NAMESPACE "StationaryLightOverlapVisualization"

namespace UE::Renderer::StationaryLightOverlap
{
	namespace
	{
		void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FScene& Scene, const FViewInfo& View, bool bRendersGBuffer)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"Per pixel count of the overlapping stationary lights with static shadowing, which share the 4 shadow map channels.\n"
				"Overlap: R16F at render resolution, the sum over the lights affecting the pixel's surface of:\n"
				" 1: the light has a shadow map channel\n"
				" 10: the light has no channel, so it loses its static shadowing\n"
				"With deferred shading, only the pixels of deferred shaded materials count lights.\n"
				"Multisampled scene depth is resolved by averaging.\n"
				"Desktop renderer only, not with Substrate's adaptive GBuffer.\n"
				"Unavailable with virtual shadow maps or without static lighting, which treat stationary lights as movable.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = OverlapEndpoint, .PrimaryOutput = OverlapEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
			// The shader reads the shading model of the legacy GBuffer, which Substrate's adaptive GBuffer doesn't write.
			const bool bHasLegacyGBuffer = !Substrate::IsSubstrateEnabled() || Substrate::IsSubstrateBlendableGBufferEnabled(View.GetShaderPlatform());
			if (!bRendersGBuffer || View.GetFeatureLevel() < ERHIFeatureLevel::SM5 || !bHasLegacyGBuffer || !SceneTextures)
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("OverlapUnavailable", "The overlap needs the scene depth and legacy GBuffer of the desktop renderer, which depth-only renders, base pass replacing view modes and Substrate's adaptive GBuffer don't provide."));
				}
				return;
			}

			// Matches FLightSceneProxy, which then drops the static shadowing of stationary lights, so none would count.
			if (UseVirtualShadowMaps(View.GetShaderPlatform(), View.GetFeatureLevel()) || !IsStaticLightingAllowed())
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("NoStaticShadowing", "Stationary lights are treated as movable with virtual shadow maps or without static lighting, so they don't share shadow map channels."));
				}
				return;
			}

			RDG_EVENT_SCOPE(GraphBuilder, "StationaryLightOverlap");

			// The light geometry is depth tested against the scene depth, so the overlap matches its extent and sample count.
			const FRDGTextureDesc& DepthDesc = SceneTextures->Depth.Target->Desc;
			const FRDGTextureDesc Desc = FRDGTextureDesc::Create2D(DepthDesc.Extent, PF_R16F, FClearValueBinding::Black,
				TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Overlap = GraphBuilder.CreateTexture(Desc, TEXT("Lighting.StationaryLightOverlap"));

			FRDGTextureRef OverlapTarget = Overlap;
			FRDGTextureRef OverlapResolve = nullptr;
			if (DepthDesc.NumSamples > 1)
			{
				FRDGTextureDesc MultisampledDesc = FRDGTextureDesc::Create2D(DepthDesc.Extent, PF_R16F, FClearValueBinding::Black, TexCreate_RenderTargetable);
				MultisampledDesc.NumSamples = DepthDesc.NumSamples;
				OverlapTarget = GraphBuilder.CreateTexture(MultisampledDesc, TEXT("Lighting.StationaryLightOverlapMultisampled"));
				OverlapResolve = Overlap;

				// Only the light passes resolve, and there may be none.
				AddClearRenderTargetPass(GraphBuilder, OverlapResolve, FLinearColor::Black, View.ViewRect);
			}
			AddClearRenderTargetPass(GraphBuilder, OverlapTarget, FLinearColor::Black, View.ViewRect);

			UE::Lighting::RenderStationaryLightOverlap(GraphBuilder, Scene, View, *SceneTextures, OverlapTarget, OverlapResolve);

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				// Not copied: nothing writes the overlap afterwards.
				Response.Textures.Add({ .Name = OverlapEndpointOutput, .Texture = FScreenPassTexture(Overlap, View.ViewRect), .Flags = EResourceExportFlags::None });
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		// Depth-only renders, ray traced overlays and base pass replacing debug view modes skip the base pass.
		const bool bRendersGBuffer = SceneRenderer.GetRendererOutput() == FSceneRenderer::ERendererOutput::FinalSceneColor
			&& !HasRayTracedOverlay(SceneRenderer.ViewFamily)
			&& !DebugViewModes::IsBasePassReplacedByViewMode(SceneRenderer.ViewFamily);

		for (const FViewInfo& View : SceneRenderer.Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			RespondToEndpointRequests(GraphBuilder, *SceneRenderer.Scene, View, bRendersGBuffer);
		}
	}
}

namespace UE::Renderer::StationaryLightOverlap::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The overlap of the output's view rect as presented, colorized at the output resolution so the legend is drawn at its size. */
		FScreenPassTexture AddColorizeOverlapPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Overlap, const FScreenPassRenderTarget& Output)
		{
			const FIntPoint ColorizedSize = Output.ViewRect.Size();
			const FRDGTextureDesc ColorizedDesc = FRDGTextureDesc::Create2D(ColorizedSize, PF_B8G8R8A8, FClearValueBinding::None,
				TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Colorized = GraphBuilder.CreateTexture(ColorizedDesc, TEXT("Lighting.StationaryLightOverlapVisualization"));

			const FBox2f CropUVRect = GetViewCropUVRect(View);
			const FVector2f OverlapSize(Overlap.ViewRect.Size());
			FScreenPassTexture CroppedOverlap = Overlap;
			CroppedOverlap.ViewRect = FIntRect(
				Overlap.ViewRect.Min + FIntPoint(FMath::RoundToInt(CropUVRect.Min.X * OverlapSize.X), FMath::RoundToInt(CropUVRect.Min.Y * OverlapSize.Y)),
				Overlap.ViewRect.Min + FIntPoint(FMath::RoundToInt(CropUVRect.Max.X * OverlapSize.X), FMath::RoundToInt(CropUVRect.Max.Y * OverlapSize.Y)));

			FColorizeComplexityInputs PassInputs;
			PassInputs.OverrideOutput = FScreenPassRenderTarget(Colorized, FIntRect(FIntPoint::ZeroValue, ColorizedSize), ERenderTargetLoadAction::ENoAction);
			PassInputs.SceneColor = CroppedOverlap;
			// To get the correct coloring behavior
			PassInputs.DebugViewShaderMode = DVSM_ShaderComplexity;
			PassInputs.Colors = GEngine->StationaryLightOverlapColors;
			PassInputs.ColorSamplingMethod = FColorizeComplexityInputs::EColorSamplingMethod::Ramp;
			// One light is a step of .04 along the color ramp.
			PassInputs.ComplexityScale = 0.04f;
			PassInputs.bDrawLegend = true;
			AddColorizeComplexityPass(GraphBuilder, View, PassInputs);

			return FScreenPassTexture(Colorized);
		}

		class FStationaryLightOverlapViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FViewModeShowFlags>().StationaryLightOverlap)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.Overlap = AddViewRequest(Renderer, ViewIndex, OverlapEndpoint);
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
				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FScreenPassTexture Overlap = GetTexture(GetResponse(Renderer, Requested.Overlap));
				if (!Overlap.IsValid())
				{
					FString Failure = GetResponseFailure(Renderer, Requested.Overlap);
					if (!Failure.IsEmpty())
					{
						AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("StationaryLightOverlapFailure"), View, Output, [Failure = MoveTemp(Failure)](FScreenDebugCanvas& Canvas)
						{
							Canvas.DrawShadowedString(10.0f, 10.0f, *Failure, FLinearColor(1.0f, 0.3f, 0.3f));
						});
					}
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "StationaryLightOverlapVisualization");

				const FViewLayer Layers[] =
				{
					// The colors are display-referred, as they were drawn into the view family's target.
					{ .Texture = AddColorizeOverlapPass(GraphBuilder, View, Overlap, Output), .Flags = EDisplayCompositeFlags::SRGB, .bCroppedToOutput = true },
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				AddViewLayersPass(GraphBuilder, View, FScreenPassTexture(), false, Layers, Output, OutputEncoding);
			}

		private:
			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> Overlap;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FStationaryLightOverlapViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::StationaryLightOverlap::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
