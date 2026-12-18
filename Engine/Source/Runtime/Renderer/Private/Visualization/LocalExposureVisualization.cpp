// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LocalExposureVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"

static TAutoConsoleVariable<int32> CVarLocalExposureVisualizationMode(
	TEXT("r.LocalExposure.VisualizationMode"),
	0,
	TEXT("When enabling Show->Visualize->Local Exposure is enabled, this cvar controls which mode to use.\n")
	TEXT("    0: Overview\n")
	TEXT("    1: Local Exposure\n")
	TEXT("    2: Thresholds\n")
	TEXT("    3: Base Luminance\n")
	TEXT("    4: Detail Luminance\n")
	TEXT("    5: Valid Bilateral Grid Lookup\n")
	TEXT("    6: Fusion - Base Exposure\n")
	TEXT("    7: Fusion - Shadows Exposure\n")
	TEXT("    8: Fusion - Highlights Exposure\n")
	TEXT("    9: Fusion - Weights\n"),
	ECVF_RenderThreadSafe);

namespace UE::Renderer::LocalExposure::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The overview is a 4x4 grid of tiles over the view; the tiles are drawn at this scale of the view. */
		constexpr int32 OverviewTilesPerRow = 4;
		constexpr float OverviewTileScale = 1.0f / OverviewTilesPerRow;

		/** The endpoints of r.LocalExposure.VisualizationMode, from 1. */
		const FLazyName* const ModeEndpoints[] =
		{
			&ExposureEndpoint,
			&ThresholdsEndpoint,
			&BaseLuminanceEndpoint,
			&DetailLuminanceEndpoint,
			&GridValidityEndpoint,
			&FusionBaseEndpoint,
			&FusionShadowsEndpoint,
			&FusionHighlightsEndpoint,
			&FusionWeightsEndpoint,
		};

		struct FTileRequest
		{
			/** Index in the overview grid, row-major. */
			int32 TileIndex = 0;
			const TCHAR* Label = nullptr;
			TSharedPtr<const Requests::FRequest> Request;
		};

		FString GetTileLabel(const FTileRequest& Tile, const FInstancedStruct& Data)
		{
			if (const FLocalExposureExposureResponseData* ExposureData = Data.GetPtr<FLocalExposureExposureResponseData>())
			{
				return FString::Printf(TEXT("%s (H=%.2f / S=%.2f)"), Tile.Label, ExposureData->HighlightContrastScale, ExposureData->ShadowContrastScale);
			}
			if (const FLocalExposureThresholdsResponseData* ThresholdsData = Data.GetPtr<FLocalExposureThresholdsResponseData>())
			{
				return FString::Printf(TEXT("%s (H=%.2f / S=%.2f)"), Tile.Label, ThresholdsData->HighlightThreshold, ThresholdsData->ShadowThreshold);
			}
			return Tile.Label;
		}

		class FLocalExposureViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLocalExposure)
				{
					return false;
				}

				const int32 Mode = FMath::Clamp(CVarLocalExposureVisualizationMode.GetValueOnRenderThread(), 0, int32(UE_ARRAY_COUNT(ModeEndpoints)));
				bOverview = Mode == 0;
				ViewTiles.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					if (!bOverview)
					{
						AddTile(Renderer, ViewIndex, 0, *ModeEndpoints[Mode - 1], nullptr, 1.0f);
						continue;
					}

					AddTile(Renderer, ViewIndex, 0, ExposureEndpoint, TEXT("Local Exposure"));
					AddTile(Renderer, ViewIndex, 3, ThresholdsEndpoint, TEXT("Thresholds"));
					if (Renderer.Views[ViewIndex].FinalPostProcessSettings.LocalExposureMethod == ELocalExposureMethod::Fusion)
					{
						AddTile(Renderer, ViewIndex, 12, FusionShadowsEndpoint, TEXT("Shadows"));
						AddTile(Renderer, ViewIndex, 13, FusionBaseEndpoint, TEXT("Base"));
						AddTile(Renderer, ViewIndex, 14, FusionHighlightsEndpoint, TEXT("Highlights"));
						AddTile(Renderer, ViewIndex, 15, FusionWeightsEndpoint, TEXT("Weights"));
					}
					else
					{
						AddTile(Renderer, ViewIndex, 12, BaseLuminanceEndpoint, TEXT("Base Luminance"));
						AddTile(Renderer, ViewIndex, 13, DetailLuminanceEndpoint, TEXT("Detail Luminance"));
					}
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewTiles.IsValidIndex(ViewIndex) || ViewTiles[ViewIndex].IsEmpty())
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "LocalExposureVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FIntPoint TileSize = bOverview ? Output.ViewRect.Size() / OverviewTilesPerRow : Output.ViewRect.Size();

				struct FTileLabel
				{
					FString Label;
					// The tile's bottom left corner, in pixels relative to the view.
					FVector2f Corner;
				};
				TArray<FTileLabel, TInlineAllocator<6>> Labels;

				for (const FTileRequest& Tile : ViewTiles[ViewIndex])
				{
					const Requests::FPendingResponse* Response = GetResponse(Renderer, Tile.Request);
					const FLocalExposureVisualizationResponseData* Data = Response ? Response->Data.GetPtr<FLocalExposureVisualizationResponseData>() : nullptr;
					const FScreenPassTexture Color = GetTexture(Response, VisualizationEndpointOutput);
					if (!Data || !Color.IsValid())
					{
						continue;
					}

					const FIntPoint TileCoord(Tile.TileIndex % OverviewTilesPerRow, Tile.TileIndex / OverviewTilesPerRow);
					FScreenPassRenderTarget TileOutput = Output;
					TileOutput.ViewRect.Min = Output.ViewRect.Min + TileCoord * TileSize;
					TileOutput.ViewRect.Max = TileOutput.ViewRect.Min + TileSize;
					AddDrawDisplayTexturePass(GraphBuilder, View, Color, Data->Encoding, TileOutput, OutputEncoding);

					if (Tile.Label)
					{
						Labels.Add({ GetTileLabel(Tile, Response->Data), FVector2f(TileCoord.X * TileSize.X, (TileCoord.Y + 1) * TileSize.Y) });
					}
				}

				if (!Labels.IsEmpty())
				{
					AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Labels = MoveTemp(Labels)](FScreenDebugCanvas& Canvas)
					{
						for (const FTileLabel& Label : Labels)
						{
							Canvas.DrawShadowedString(Label.Corner.X + 8.0f, Label.Corner.Y - 19.0f, *Label.Label, FLinearColor::Yellow);
						}
					});
				}
			}

		private:
			void AddTile(FSceneRenderer& Renderer, int32 ViewIndex, int32 TileIndex, FName Endpoint, const TCHAR* Label, float Scale = OverviewTileScale)
			{
				ViewTiles[ViewIndex].Add({ TileIndex, Label, AddViewRequest(Renderer, ViewIndex, Endpoint, Scale) });
			}

			/** Per view. */
			TArray<TArray<FTileRequest, TInlineAllocator<6>>, TInlineAllocator<1>> ViewTiles;
			bool bOverview = false;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FLocalExposureViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::LocalExposure::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
