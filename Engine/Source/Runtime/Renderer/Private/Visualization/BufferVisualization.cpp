// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BufferVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "BufferVisualizationData.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "UnrealEngine.h"

namespace UE::Renderer::BufferVisualization::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The overview is a 4x4 grid of tiles over the view, in the order of the overview materials. */
		constexpr int32 OverviewTilesPerRow = 4;
		constexpr int32 MaxOverviewTiles = MaxBufferVisualizationOverviewTiles;
		static_assert(MaxOverviewTiles == OverviewTilesPerRow * OverviewTilesPerRow);
		// Tiles are requested at twice their size: the broker point samples, and the composite's bilinear filter then averages 2x2 of
		// those samples per tile pixel, supersampling the tile.
		constexpr float OverviewTileRequestScale = 2.0f / OverviewTilesPerRow;

		struct FTileRequest
		{
			/** Index in the overview grid, row-major. */
			int32 TileIndex = 0;
			FString Label;
			bool bSelected = false;
			TSharedPtr<const Requests::FRequest> Request;
		};

		struct FViewRequests
		{
			TArray<FTileRequest, TInlineAllocator<MaxOverviewTiles>> Tiles;
			TSharedPtr<const Requests::FRequest> AuthoringOverlay;

			TSharedPtr<const Requests::FRequest> SceneColor;
			bool bOverview = false;
		};

		FString GetTileLabel(const FViewInfo& View, FName MaterialName)
		{
			const FBufferVisualizationData& Data = GetBufferVisualizationData();
			if (!IsMobilePlatform(View.GetShaderPlatform()) || Data.GetMaterialEnableOnMobile(MaterialName))
			{
				return Data.GetMaterialDisplayName(MaterialName).ToString();
			}

			return FText::Format(
				NSLOCTEXT("PostProcessVisualizeBuffer", "TileNotImplementedOnMobile", "{0} {1}"),
				Data.GetMaterialDisplayName(MaterialName),
				NSLOCTEXT("PostProcessVisualizeBuffer", "NotImplementedOnMobile", "(Not implemented on Mobile)")).ToString();
		}

		bool IsTileSelected(const FViewInfo& View, FName MaterialName)
		{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
			const FFinalPostProcessSettings& Settings = View.FinalPostProcessSettings;
			return Settings.bBufferVisualizationOverviewTargetIsSelected && Settings.BufferVisualizationOverviewSelectedTargetMaterialName == MaterialName.ToString();
#else
			return false;
#endif
		}

		/** How AddDisplayCompositePass reads a BufferMaterials.* response's Color. */
		EDisplayCompositeFlags GetCompositeFlags(const Requests::FPendingResponse& Response, EDisplayColorEncoding OutputEncoding)
		{
			// Opaque: the alpha is whatever the material outputs, not coverage.
			const EDisplayCompositeFlags Flags = EDisplayCompositeFlags::Opaque;

			const FPostProcessMaterialResponseData* Data = Response.Data.GetPtr<FPostProcessMaterialResponseData>();
			if (Data && Data->bBeforeTonemapping)
			{
				// Shown as is, like the materials expect.
				return Flags;
			}
			if (Data && Data->SDRReferredEncoding == ESDRReferredEncoding::ExtendedSRGB)
			{
				return Flags | EDisplayCompositeFlags::ExtendedSRGB;
			}
			if (Data && Data->SDRReferredEncoding == ESDRReferredEncoding::BT1886)
			{
				return Flags | EDisplayCompositeFlags::BT1886;
			}
			return Flags | GetDisplayCompositeFlags(OutputEncoding);
		}

		class FBufferVisualizationViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeBuffer)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					const FViewInfo& View = Renderer.Views[ViewIndex];
					FViewRequests& Requested = ViewRequests[ViewIndex];

					if (!View.BufferVisualizationViewMode.IsNone())
					{
						Requested.Tiles.Add({ .Request = AddViewRequest(Renderer, ViewIndex, BufferMaterials::Endpoints::GetEndpointName(View.BufferVisualizationViewMode)) });
						Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
						continue;
					}

					Requested.bOverview = true;
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);

					const TArray<FBufferVisualizationOverviewRenderInput>& OverviewMaterials = View.GetPostProcessRenderInputs().BufferVisualizationOverviewMaterials;
					for (int32 TileIndex = 0; TileIndex < FMath::Min(OverviewMaterials.Num(), MaxOverviewTiles); ++TileIndex)
					{
						const FBufferVisualizationOverviewRenderInput& Entry = OverviewMaterials[TileIndex];
						if (Entry.MaterialEntryName.IsNone())
						{
							continue;
						}

						Requested.Tiles.Add({
							.TileIndex = TileIndex,
							.Label = GetTileLabel(View, Entry.MaterialName),
							.bSelected = IsTileSelected(View, Entry.MaterialName),
							.Request = AddViewRequest(Renderer, ViewIndex, BufferMaterials::Endpoints::GetEndpointName(Entry.MaterialEntryName), OverviewTileRequestScale) });
					}
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex) || ViewRequests[ViewIndex].Tiles.IsEmpty())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "BufferVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FViewRequests& Requested = ViewRequests[ViewIndex];
				if (Requested.bOverview)
				{
					ComposeOverview(GraphBuilder, Renderer, View, Requested, Output, OutputEncoding);
				}
				else
				{
					ComposeMode(GraphBuilder, Renderer, View, Requested, Output, OutputEncoding);
				}
			}

		private:
			static void ComposeMode(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, const FViewInfo& View, const FViewRequests& Requested,
				const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
			{
				const TSharedPtr<const Requests::FRequest>& Request = Requested.Tiles[0].Request;
				const Requests::FPendingResponse* Response = GetResponse(Renderer, Request);
				const FScreenPassTexture Color = GetTexture(Response, BufferMaterials::Endpoints::Output);
				if (!Color.IsValid())
				{
					FString Failure = GetResponseFailure(Renderer, Request);
					if (!Failure.IsEmpty())
					{
						AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Failure"), View, Output, [Failure = MoveTemp(Failure)](FCanvas& Canvas)
						{
							Canvas.DrawShadowedString(10.0f, 10.0f, *Failure, GEngine->GetSmallFont(), FLinearColor(1.0f, 0.3f, 0.3f));
						});
					}
					return;
				}

				const FViewLayer Layers[] =
				{
					{ .Texture = Color, .Flags = GetCompositeFlags(*Response, OutputEncoding) },
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				AddViewLayersPass(GraphBuilder, View, FScreenPassTexture(), false, Layers, Output, OutputEncoding);
			}

			static void ComposeOverview(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, const FViewInfo& View, const FViewRequests& Requested,
				const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
			{
				if (Output.ViewRect.Area() <= 0)
				{
					return;
				}

				// Scene color under the authoring overlay, with the tiles drawn over both.
				const FScreenPassTexture SceneColor = GetTexture(GetResponse(Renderer, Requested.SceneColor));
				const FViewLayer Layers[] =
				{
					{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
				};
				if (Layers[0].Texture.IsValid())
				{
					AddViewLayersPass(GraphBuilder, View, SceneColor, false, Layers, Output, OutputEncoding);
				}
				else if (SceneColor.IsValid())
				{
					AddDrawDisplayTexturePass(GraphBuilder, View, SceneColor, OutputEncoding, Output, OutputEncoding);
				}
				else
				{
					AddClearRenderTargetPass(GraphBuilder, Output.Texture, FLinearColor::Black, Output.ViewRect);
				}

				// The tiles are opaque, so they're drawn straight into Output, which may be a back buffer that can't be read.
				FScreenPassRenderTarget Tiles = Output;
				Tiles.LoadAction = ERenderTargetLoadAction::ELoad;

				// The tiles show the part of the view that's presented, like the scene color around them.
				const FBox2f CropUVRect = GetViewCropUVRect(View);

				const FIntPoint TileSize = Output.ViewRect.Size() / OverviewTilesPerRow;

				struct FTileLabel
				{
					FString Label;
					// The tile's top left corner, in pixels relative to the view.
					FVector2f Corner;
					bool bSelected = false;
				};
				TArray<FTileLabel, TInlineAllocator<MaxOverviewTiles>> Labels;

				for (const FTileRequest& Tile : Requested.Tiles)
				{
					const FIntPoint TileCoord(Tile.TileIndex % OverviewTilesPerRow, Tile.TileIndex / OverviewTilesPerRow);
					const FIntPoint TileMin = TileCoord * TileSize;

					const Requests::FPendingResponse* Response = GetResponse(Renderer, Tile.Request);
					const FScreenPassTexture Color = GetTexture(Response, BufferMaterials::Endpoints::Output);
					if (!Color.IsValid())
					{
						// The scene shows through, labeled so the tile isn't mistaken for the buffer.
						Labels.Add({ Tile.Label + TEXT(" (unavailable)"), FVector2f(TileMin), Tile.bSelected });
						continue;
					}

					FScreenPassTexture CroppedColor = Color;
					const FVector2f ColorSize(Color.ViewRect.Size());
					CroppedColor.ViewRect = FIntRect(
						Color.ViewRect.Min + FIntPoint(FMath::FloorToInt(CropUVRect.Min.X * ColorSize.X), FMath::FloorToInt(CropUVRect.Min.Y * ColorSize.Y)),
						Color.ViewRect.Min + FIntPoint(FMath::CeilToInt(CropUVRect.Max.X * ColorSize.X), FMath::CeilToInt(CropUVRect.Max.Y * ColorSize.Y)));

					const FIntRect DestRect(Output.ViewRect.Min + TileMin, Output.ViewRect.Min + TileMin + TileSize);
					AddClippedDisplayCompositePass(GraphBuilder, View, CroppedColor, DestRect, Tiles, OutputEncoding, GetCompositeFlags(*Response, OutputEncoding));

					Labels.Add({ Tile.Label, FVector2f(TileMin), Tile.bSelected });
				}


				if (Labels.IsEmpty())
				{
					return;
				}

				AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Labels = MoveTemp(Labels), TileSize](FCanvas& Canvas)
				{
					// Text and lines scale with the DPI, like the other on-screen debug text; positions stay in texels.
					const float DPIScale = Canvas.GetDPIScale();
					Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * FCanvas::CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height())));

					for (const FTileLabel& Label : Labels)
					{
						if (Label.bSelected)
						{
							FCanvasBoxItem Box(FVector2D(Label.Corner + FVector2f(1.0f)) / DPIScale, FVector2D(FVector2f(TileSize) - FVector2f(2.0f)) / DPIScale);
							Box.SetColor(FLinearColor::Yellow);
							Box.LineThickness = 2.0f;
							Canvas.DrawItem(Box);
						}
						Canvas.DrawShadowedString((Label.Corner.X + 8.0f) / DPIScale, (Label.Corner.Y + TileSize.Y - 19.0f) / DPIScale, *Label.Label, GetStatsFont(), FLinearColor::Yellow);
					}
				});
			}

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FBufferVisualizationViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::BufferVisualization::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
