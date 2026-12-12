// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToonProfileVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "CanvasTypes.h"
#include "Engine/Engine.h"
#include "PostProcess/DisplayComposite.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "RenderUtils.h"
#include "Rendering/ToonProfileAtlas.h"
#include "SceneRendering.h"

#define LOCTEXT_NAMESPACE "ToonProfileVisualization"

namespace UE::Renderer::ToonProfile
{
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"The toon profile atlas, shared by all views. Only offered when the atlas exists.\n"
			"Slice_0, Slice_1, ...: one output per profile, in Data.Slices order. RGBA16F, N wide and 6+3N high, N = max(64, r.Substrate.ToonProfile.Resolution):\n"
			" rows 0-4: diffuse, specular, shadow, environment diffuse and environment specular ramps, over [0,1] along x\n"
			" row 5: parameters, other texels magenta:\n"
			"  texel 0: (diffuse ramp offset strength, diffuse ramp offset size, specular ramp offset strength, specular ramp offset size)\n"
			"  texel 1: (diffuse ramp includes shadow)\n"
			"  texel 2: (shadow extinction in 1/cm, hatching pattern size, hatching pattern strength)\n"
			"  texel 3: (diffuse indirect scale, specular indirect scale, specular indirect reflection mode)\n"
			"  texel 4: (specular indirect reflection additive)\n"
			" then three NxN squares, with a 1 texel border:\n"
			"  ramp offsets: r diffuse, g specular, [0,1] mapping to [-1,1]\n"
			"  shadow hatching pattern: rgba\n"
			"  specular indirect reflection: rgb, 2D view or octahedral by mode\n"
			"A stale slice in Data still holds a previous profile or settings, until the atlas is next updated by a render.");

		// The atlas only exists with Substrate.
		if (!Substrate::IsSubstrateEnabled() || !::ToonProfile::GetToonProfileTextureAtlas())
		{
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "ToonProfileVisualization");

		const FEndpointOffer EndpointOffer{ .EndpointName = AtlasEndpoint, .PrimaryOutput = GetAtlasEndpointSliceOutput(0), .Description = Description };

		FRDGTextureRef AtlasTexture = nullptr;
		FToonProfileAtlasResponseData Data;

		for (const FViewInfo& View : SceneRenderer.Views)
		{
			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> ViewRequests = Broker.Offer(View, EndpointOffer);
			if (ViewRequests.IsEmpty())
			{
				continue;
			}

			if (!AtlasTexture)
			{
				const ::ToonProfile::FToonProfileAtlasVisualizationData AtlasData = ::ToonProfile::GetToonProfileAtlasVisualizationData();
				AtlasTexture = GraphBuilder.RegisterExternalTexture(AtlasData.ToonProfileAtlasTexture);
				check(AtlasTexture);
				Data.UpdatedProfileCount = int32(AtlasData.ToonProfileCountUpdateThisFrame);

				// The entries are listed in slice order. Profiles added since the atlas was last updated don't have a slice yet.
				const int32 SliceCount = FMath::Min(AtlasData.ToonProfileEntries.Num(), int32(AtlasTexture->Desc.ArraySize));
				Data.Slices.Reserve(SliceCount);
				for (int32 Slice = 0; Slice < SliceCount; ++Slice)
				{
					const ::ToonProfile::FToonProfileAtlasVisualizationData::FToonProfileAtlasEntry& Entry = AtlasData.ToonProfileEntries[Slice];
					Data.Slices.Add({ .ProfileName = Entry.AssetName, .bStale = Entry.bStale });
				}
			}

			for (const FRequest* Request : ViewRequests)
			{
				FResponseBuilder Response;
				for (int32 Slice = 0; Slice < Data.Slices.Num(); ++Slice)
				{
					// Copied: the slices of profiles that change are rendered again in later frames.
					Response.Textures.Add({ .Name = GetAtlasEndpointSliceOutput(Slice), .Texture = FScreenPassTexture(AtlasTexture), .Slice = Slice });
				}
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}
}

namespace UE::Renderer::ToonProfile::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		class FToonProfileAtlasViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeToonProfileAtlas || !Substrate::IsSubstrateEnabled())
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					ViewRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, AtlasEndpoint);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const Requests::FPendingResponse* AtlasResponse = GetResponse(Renderer, ViewRequests[ViewIndex]);
				const FToonProfileAtlasResponseData* Data = AtlasResponse ? AtlasResponse->Data.GetPtr<FToonProfileAtlasResponseData>() : nullptr;
				if (!Data)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "ToonProfileAtlas");

				const FViewInfo& View = Renderer.Views[ViewIndex];

				// Each slice is drawn at twice its size, in a row.
				const FIntPoint EntryStart(128, 128);
				const FIntPoint SliceSize = AtlasResponse->Textures.IsEmpty() ? FIntPoint::ZeroValue : AtlasResponse->Textures[0].Transform.Viewport.Size();
				const int32 EntryOffset = AtlasResponse->Textures.IsEmpty() ? 140 : SliceSize.X * 2 + 10;

				for (int32 Slice = 0; Slice < Data->Slices.Num(); ++Slice)
				{
					const FScreenPassTexture Texture = GetTexture(AtlasResponse, GetAtlasEndpointSliceOutput(Slice));
					if (!Texture.Texture)
					{
						continue;
					}

					const FIntPoint EntryOrigin = Output.ViewRect.Min + FIntPoint(EntryStart.X + EntryOffset * Slice, EntryStart.Y);

					// Clipped to the output in whole slice texels, so the slice keeps its scale.
					const FIntPoint VisibleSize = Texture.ViewRect.Size().ComponentMin((Output.ViewRect.Max - EntryOrigin) / 2);
					if (VisibleSize.X <= 0 || VisibleSize.Y <= 0)
					{
						// The slices that follow are further out of the output.
						break;
					}

					const FScreenPassTexture VisibleTexture(Texture.Texture, FIntRect(Texture.ViewRect.Min, Texture.ViewRect.Min + VisibleSize));

					FScreenPassRenderTarget EntryOutput = Output;
					EntryOutput.ViewRect = FIntRect(EntryOrigin, EntryOrigin + VisibleSize * 2);

					// The atlas holds data rather than color: show the values as they are.
					AddDisplayCompositePass(
						GraphBuilder,
						View,
						VisibleTexture,
						EntryOutput,
						OutputEncoding,
						EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB);
				}

				AddDrawCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Data, EntryStart, EntryOffset](FCanvas& Canvas)
				{
					const float DPIScale = Canvas.GetDPIScale();
					Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * Canvas.CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height())));

					Canvas.DrawShadowedString(180.0f, 90.0f, TEXT("TOON PROFILE ATLAS"), GEngine->GetLargeFont(), FLinearColor::White);

					const FString UpdatedText = FString::Printf(TEXT("Toon Profile Count Updated This Frame = %d"), Data->UpdatedProfileCount);
					Canvas.DrawShadowedString(500.0f, 90.0f, UpdatedText, GEngine->GetLargeFont(), FLinearColor::White);

					for (int32 Slice = 0; Slice < Data->Slices.Num(); ++Slice)
					{
						const FToonProfileAtlasSliceData& SliceData = Data->Slices[Slice];
						const FIntPoint LabelOrigin(EntryStart.X + EntryOffset * Slice, EntryStart.Y - 15);
						const FString LabelText = FString::Printf(TEXT("#%d = %s%s"), Slice, *SliceData.ProfileName, SliceData.bStale ? TEXT(" (stale)") : TEXT(""));
						Canvas.DrawShadowedString(LabelOrigin.X, LabelOrigin.Y, LabelText, GEngine->GetLargeFont(), FLinearColor::White);
					}
				});
			}

		private:
			/** The atlas request, per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FToonProfileAtlasViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::ToonProfile::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
