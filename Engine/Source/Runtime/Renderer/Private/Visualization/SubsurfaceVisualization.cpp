// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsurfaceVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "Engine/SubsurfaceProfile.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessSubsurface.h"
#include "RayTracing/RaytracingOptions.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "ScenePrivate.h"
#include "SceneRendering.h"
#include "SceneTextures.h"
#include "ScreenDebugCanvas.h"

#define LOCTEXT_NAMESPACE "SubsurfaceVisualization"

namespace UE::Renderer::Subsurface
{
	namespace
	{
		/**
		 * Offers Subsurface.Profile and answers it from the GBuffer, when the render has one.
		 * bRecombined: whether the subsurface pass recombined the view's scattering, with the scene depth the scene textures have now.
		 */
		void RespondToProfileRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, bool bRendersGBuffer, bool bRecombined)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"The subsurface profile of each pixel of the GBuffer.\n"
				"Profile: R32_UINT at render resolution:\n"
				" bits 0-7: subsurface profile ID, indexing Data.Profiles\n"
				" bit 8: the pixel's shading model uses a subsurface profile\n"
				" bits 9-31: how much the scattered lighting blends in when recombined, 0 to 0x7FFFFF mapping to [0,1]:\n"
				"  1 with full resolution scattering, fading out small radii with half resolution scattering (r.SSS.HalfRes),\n"
				"  0 when scattering is off, the render skips the subsurface pass (e.g. without lighting),\n"
				"  or the pixel isn't diffused (no profile, or with Substrate, no per pixel diffusion)\n"
				"Data: a description of each allocated profile, indexed by profile ID\n"
				"Deferred shading only, not in shipping builds.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = ProfileEndpoint, .PrimaryOutput = ProfileEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			const FSceneTextures* SceneTextures = View.GetSceneTexturesChecked();
			if (!bRendersGBuffer || !SceneTextures || !SceneTextures->UniformBuffer || View.GetFeatureLevel() < ERHIFeatureLevel::SM5 || IsForwardShadingEnabled(View.GetShaderPlatform()))
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("NoGBuffer", "This render has no GBuffer to read the subsurface profiles from."));
				}
				return;
			}

			RDG_EVENT_SCOPE(GraphBuilder, "SubsurfaceVisualization");
			FRDGTextureRef Texture = AddSubsurfaceProfileIDPass(GraphBuilder, View, SceneTextures->UniformBuffer, SceneTextures->Config.Extent, bRecombined);

			FSubsurfaceProfileResponseData Data;
			FString Profile;
			for (uint32 ProfileIndex = 0; GSubsurfaceProfileTextureObject.GetEntryString(ProfileIndex, Profile); ++ProfileIndex)
			{
				Data.Profiles.Add(MoveTemp(Profile));
			}

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				// Not copied: nothing writes the texture after it's packed.
				Response.Textures.Add({ .Name = ProfileEndpointOutput, .Texture = FScreenPassTexture(Texture), .Flags = EResourceExportFlags::None });
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	void RespondToProfileEndpointRequests(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> Views)
	{
		for (FViewInfo& View : Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			// AddSubsurfacePass skips views that don't require scattering, e.g. with r.SubsurfaceScattering 0 or without subsurface materials.
			RespondToProfileRequests(GraphBuilder, View, /*bRendersGBuffer*/ true, /*bRecombined*/ IsSubsurfaceRequiredForView(View));
			View.bSubsurfaceProfileEndpointOffered = true;
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		// Depth-only renders and ray traced overlays skip the base pass.
		const bool bRendersGBuffer = SceneRenderer.GetRendererOutput() == FSceneRenderer::ERendererOutput::FinalSceneColor
			&& !HasRayTracedOverlay(SceneRenderer.ViewFamily);

		for (const FViewInfo& View : SceneRenderer.Views)
		{
			if (!View.bSubsurfaceProfileEndpointOffered)
			{
				RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
				RespondToProfileRequests(GraphBuilder, View, bRendersGBuffer, /*bRecombined*/ false);
			}
		}
	}
}

namespace UE::Renderer::Subsurface::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		void AddProfileListPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const TArray<FString>& Profiles)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Profiles"), View, Output, [Profiles](FScreenDebugCanvas& Canvas)
			{
				const float X = 30;
				const float YStep = 14;
				float Y = 28 + YStep;

				Canvas.DrawShadowedString(X, Y, TEXT("Visualize Screen Space Subsurface Scattering"), FLinearColor(1, 1, 1));
				Y += YStep;

				for (const FString& Profile : Profiles)
				{
					Y += YStep;
					Canvas.DrawShadowedString(X, Y, *Profile, FLinearColor(1, 1, 1));
				}
			});
		}

		class FSubsurfaceViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeSSS)
				{
					return false;
				}

				ProfileRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					ProfileRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, ProfileEndpoint);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ProfileRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const Requests::FPendingResponse* ProfileResponse = GetResponse(Renderer, ProfileRequests[ViewIndex]);
				const FSubsurfaceProfileResponseData* Data = ProfileResponse ? ProfileResponse->Data.GetPtr<FSubsurfaceProfileResponseData>() : nullptr;
				const FScreenPassTexture Profile = GetTexture(ProfileResponse);
				if (!Data || !Profile.IsValid())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "SubsurfaceVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];

				// The output's view rect as presented, shrunk into the bottom right quarter, at the output resolution so each pixel shows the
				// nearest profile.
				FScreenPassRenderTarget Quarter = Output;
				Quarter.ViewRect.Min += Output.ViewRect.Size() / 2;
				Quarter.LoadAction = ERenderTargetLoadAction::ELoad;
				const FIntPoint QuarterSize = Quarter.ViewRect.Size();
				if (QuarterSize.X > 0 && QuarterSize.Y > 0)
				{
					const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(QuarterSize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
					FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("Subsurface.Visualization"));
					AddVisualizeSubsurfaceProfileIDPass(GraphBuilder, View, Profile, GetViewCropUVRect(View), Overlay);
					AddDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(Overlay), Quarter, OutputEncoding, EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB);
				}

				AddProfileListPass(GraphBuilder, View, Output, Data->Profiles);
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> ProfileRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FSubsurfaceViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::Subsurface::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
