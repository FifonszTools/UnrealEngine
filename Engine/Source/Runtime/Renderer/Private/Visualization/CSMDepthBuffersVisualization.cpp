// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CSMDepthBuffersVisualization.h"
#include "ShowFlags/LightingShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "PostProcess/DisplayComposite.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "ShadowRendering.h"

static TAutoConsoleVariable<int32> CVarVisualizeCSMDepthBuffers(
	TEXT("r.Shadow.VisualizeCSMDepthBuffers"),
	0,
	TEXT("Visualize CSM depth buffers as a row of tiles at the top of the screen.\n")
	TEXT("0: disabled \n")
	TEXT("1: enabled"),
	ECVF_RenderThreadSafe);

namespace UE::Renderer::CSMDepthBuffers
{
	namespace
	{
		struct FCascadeTexture
		{
			FCSMDepthBufferCascade Cascade;
			TRefCountPtr<IPooledRenderTarget> DepthTarget;
			FIntRect AtlasRect;
			int32 SortKey = 0;
		};

		/** The whole scene shadow cascades in the atlases, of all lights, in display order. */
		TArray<FCascadeTexture> CollectCascades(TConstArrayView<FSortedShadowMapAtlas> ShadowMapAtlases)
		{
			// The far cascades' split indices follow their light's near cascades, whose count differs per light and view.
			using FLightViewKey = TTuple<const FLightSceneInfo*, const FViewInfo*>;
			TMap<FLightViewKey, int32, TInlineSetAllocator<4>> FarSplitIndexBases;
			for (const FSortedShadowMapAtlas& Atlas : ShadowMapAtlases)
			{
				if (!Atlas.RenderTargets.DepthTarget)
				{
					continue;
				}
				for (const FProjectedShadowInfo* Shadow : Atlas.Shadows)
				{
					if (Shadow->bWholeSceneShadow && Shadow->CascadeSettings.bFarShadowCascade)
					{
						int32& FarSplitIndexBase = FarSplitIndexBases.FindOrAdd(FLightViewKey(&Shadow->GetLightSceneInfo(), Shadow->DependentView), MAX_int32);
						FarSplitIndexBase = FMath::Min(FarSplitIndexBase, Shadow->CascadeSettings.ShadowSplitIndex);
					}
				}
			}

			TArray<FCascadeTexture> Cascades;
			for (const FSortedShadowMapAtlas& Atlas : ShadowMapAtlases)
			{
				if (!Atlas.RenderTargets.DepthTarget)
				{
					continue;
				}

				for (const FProjectedShadowInfo* Shadow : Atlas.Shadows)
				{
					const bool bFar = Shadow->CascadeSettings.bFarShadowCascade;
					if (!Shadow->bWholeSceneShadow || (!bFar && Shadow->CascadeSettings.ShadowSplitIndex < 0))
					{
						continue;
					}

					FCascadeTexture& CascadeTexture = Cascades.AddDefaulted_GetRef();
					CascadeTexture.DepthTarget = Atlas.RenderTargets.DepthTarget;
					const FIntPoint ContentMin(Shadow->X + int32(Shadow->BorderSize), Shadow->Y + int32(Shadow->BorderSize));
					CascadeTexture.AtlasRect = FIntRect(ContentMin, ContentMin + FIntPoint(Shadow->ResolutionX, Shadow->ResolutionY));

					// With r.Shadow.CSMShadowDepthReuse.SeparateDynamic 1, each cascade has a static and a dynamic-only shadow sharing the same split index.
					FCSMDepthBufferCascade& Cascade = CascadeTexture.Cascade;
					Cascade.bFarCascade = bFar;
					Cascade.bDynamicOnly = Shadow->bIsDynamicOnly;
					const int32 DynamicBias = Cascade.bDynamicOnly ? 1 : 0;
					if (bFar)
					{
						// After all near cascades, in their relative order.
						const int32 FarSplitIndexBase = FarSplitIndexBases.FindChecked(FLightViewKey(&Shadow->GetLightSceneInfo(), Shadow->DependentView));
						Cascade.CascadeIndex = Shadow->CascadeSettings.ShadowSplitIndex - FarSplitIndexBase;
						CascadeTexture.SortKey = MAX_int32 - 256 + Cascade.CascadeIndex * 2 + DynamicBias;
					}
					else
					{
						Cascade.CascadeIndex = Shadow->CascadeSettings.ShadowSplitIndex;
						CascadeTexture.SortKey = Cascade.CascadeIndex * 2 + DynamicBias;
					}
					Cascade.Label = FString::Printf(TEXT("%s %d%s"), bFar ? TEXT("Far Cascade") : TEXT("Cascade"), Cascade.CascadeIndex, Cascade.bDynamicOnly ? TEXT(" (dynamic)") : TEXT(""));
				}
			}

			Cascades.Sort([](const FCascadeTexture& A, const FCascadeTexture& B)
			{
				return A.SortKey < B.SortKey;
			});
			for (int32 Index = 0; Index < Cascades.Num(); ++Index)
			{
				Cascades[Index].Cascade.Output = FName(TEXT("Cascade"), Index + 1);
			}
			return Cascades;
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"The depth of the cascaded shadow maps of the directional lights, including the far cascades, without the atlas borders.\n"
			"Cascade_0, Cascade_1, ...: a cascade each, in the order of Data.Cascades, at the cascade's resolution.\n"
			"PF_ShadowDepth, 0 nearest to the light, 1 farthest or empty.\n"
			"Data: per output, its label, its cascade index, whether it's a far cascade, and whether it holds only the dynamic primitives.\n"
			"No outputs when there are no cascaded shadow maps, e.g. with virtual shadow maps.");

		RDG_EVENT_SCOPE(GraphBuilder, "CSMDepthBuffersVisualization");

		TOptional<TArray<FCascadeTexture>> Cascades;
		TArray<FRDGTextureRef, TInlineAllocator<4>> AtlasTextures;
		for (const FViewInfo& View : SceneRenderer.Views)
		{
			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = Endpoint, .Description = Description });
			if (Requests.IsEmpty())
			{
				continue;
			}

			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);

			if (!Cascades)
			{
				Cascades = CollectCascades(SceneRenderer.SortedShadowsForShadowDepthPass.ShadowMapAtlases);

				// The shadow depth pass leaves the atlases in external access, but the broker may copy them.
				for (const FCascadeTexture& CascadeTexture : *Cascades)
				{
					const FRDGTextureRef AtlasTexture = GraphBuilder.RegisterExternalTexture(CascadeTexture.DepthTarget);
					if (!AtlasTextures.Contains(AtlasTexture))
					{
						GraphBuilder.UseInternalAccessMode(AtlasTexture);
						AtlasTextures.Add(AtlasTexture);
					}
				}
			}

			FCSMDepthBuffersResponseData Data;
			for (const FCascadeTexture& CascadeTexture : *Cascades)
			{
				Data.Cascades.Add(CascadeTexture.Cascade);
			}

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				for (const FCascadeTexture& CascadeTexture : *Cascades)
				{
					const FRDGTextureRef AtlasTexture = GraphBuilder.RegisterExternalTexture(CascadeTexture.DepthTarget);
					Response.Textures.Add({ .Name = CascadeTexture.Cascade.Output, .Texture = FScreenPassTexture(AtlasTexture, CascadeTexture.AtlasRect) });
				}
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}

		for (FRDGTextureRef AtlasTexture : AtlasTextures)
		{
			GraphBuilder.UseExternalAccessMode(AtlasTexture, SceneRenderer.GetShadowMapAtlasAccessFinal(), ERHIPipeline::Graphics);
		}
	}
}

namespace UE::Renderer::CSMDepthBuffers::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		constexpr int32 TileRowHeightDivisor = 5;
		constexpr int32 GapDefaultDivisor = 10;
		constexpr int32 MinGapDivisor = 11;
		constexpr int32 MaxGapDivisor = 2;
		constexpr int32 LabelLeftInsetDivisor = 80;
		constexpr int32 LabelLeftInsetMinPx = 2;
		constexpr int32 LabelBottomInsetDivisor = 15;
		constexpr int32 LabelBottomInsetMinPx = 8;

		/** The tiles in a row at the top of the view, relative to the output's view rect. */
		TArray<FIntRect> GetTileRects(int32 TileCount, const FIntRect& OutputViewRect)
		{
			const int32 SlotWidth = FMath::Max(1, OutputViewRect.Width() / FMath::Max(1, TileCount));
			const int32 Gap = FMath::Clamp(SlotWidth / GapDefaultDivisor, SlotWidth / MinGapDivisor, SlotWidth / MaxGapDivisor);
			const int32 TileWidth = SlotWidth - Gap;
			const int32 TileHeight = OutputViewRect.Height() / TileRowHeightDivisor;

			TArray<FIntRect> TileRects;
			TileRects.Reserve(TileCount);
			for (int32 TileIndex = 0; TileIndex < TileCount; ++TileIndex)
			{
				const int32 TileMinX = TileIndex * SlotWidth + Gap / 2;
				TileRects.Add(FIntRect(TileMinX, 0, TileMinX + TileWidth, TileHeight));
			}
			return TileRects;
		}

		class FCSMDepthBuffersViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (CVarVisualizeCSMDepthBuffers.GetValueOnRenderThread() == 0 || !Renderer.ViewFamily.EngineShowFlags.As<FLightingShowFlags>().DynamicShadows)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					// Cascades are shown in small tiles: the broker scales them down in the copy it makes of the atlas anyway.
					const int32 TileHeight = FMath::Max(1, Renderer.Views[ViewIndex].UnscaledViewRect.Height() / TileRowHeightDivisor);
					const Requests::FOutputTransform TileTransform{ .MinScale = 0.0f, .MaxScale = 1.0f, .Viewport = FIntRect(0, 0, TileHeight, TileHeight) };
					ViewRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, Endpoint, TileTransform);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const Requests::FPendingResponse* Response = GetResponse(Renderer, ViewRequests[ViewIndex]);
				const FCSMDepthBuffersResponseData* Data = Response ? Response->Data.GetPtr<FCSMDepthBuffersResponseData>() : nullptr;
				if (!Data || Data->Cascades.IsEmpty())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "CSMDepthBuffersVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const TArray<FIntRect> TileRects = GetTileRects(Data->Cascades.Num(), Output.ViewRect);
				TArray<FString> Labels;
				for (int32 TileIndex = 0; TileIndex < Data->Cascades.Num(); ++TileIndex)
				{
					const FCSMDepthBufferCascade& Cascade = Data->Cascades[TileIndex];
					Labels.Add(Cascade.Label);

					// Shown as raw depth.
					const FScreenPassTexture Depth = GetTexture(Response, Cascade.Output);
					if (Depth.IsValid())
					{
						AddClippedDisplayCompositePass(GraphBuilder, View, Depth, TileRects[TileIndex] + Output.ViewRect.Min, Output, OutputEncoding,
							EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB | EDisplayCompositeFlags::Monochrome);
					}
				}

				AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [TileRects, Labels = MoveTemp(Labels)](FScreenDebugCanvas& Canvas)
				{
					for (int32 TileIndex = 0; TileIndex < TileRects.Num(); ++TileIndex)
					{
						const FIntRect& TileRect = TileRects[TileIndex];
						const int32 LabelLeftInset = FMath::Max(LabelLeftInsetMinPx, TileRect.Width() / LabelLeftInsetDivisor);
						const int32 LabelBottomInset = FMath::Max(LabelBottomInsetMinPx, TileRect.Height() / LabelBottomInsetDivisor);
						Canvas.DrawShadowedString(TileRect.Min.X + LabelLeftInset, TileRect.Max.Y - LabelBottomInset, *Labels[TileIndex], FLinearColor::White);
					}
				});
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FCSMDepthBuffersViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::CSMDepthBuffers::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
