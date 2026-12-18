// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IESAtlasVisualization.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "PostProcess/DisplayComposite.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"

static TAutoConsoleVariable<int32> CVarIESAtlasDebug(
	TEXT("r.IESAtlas.Debug"),
	0,
	TEXT("Enable IES atlas debug information."),
	ECVF_RenderThreadSafe);

namespace UE::Renderer::IESAtlas::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		const FIntPoint TextOrigin(50, 100);
		const FIntPoint GridDrawOrigin(50, 220);
		const float GridDrawWidthFraction = 0.25f;
		const float LineHeight = 14.0f;

		/** The slices are drawn in a square grid of this many cells along an edge. */
		int32 GetGridSize(const FIESAtlasResponseData& Data)
		{
			return FMath::CeilToInt32(FMath::Sqrt(float(Data.SliceCount)));
		}

		/** The region of a slice in the output, relative to the output's view rect. */
		FIntRect GetSliceDrawRect(int32 Slice, int32 GridSize, const FIntRect& OutputViewRect)
		{
			const int32 CellSize = FMath::FloorToInt32(OutputViewRect.Width() * GridDrawWidthFraction) / GridSize;
			const FIntPoint CellMin = GridDrawOrigin + FIntPoint(Slice % GridSize, Slice / GridSize) * CellSize;
			return FIntRect(CellMin, CellMin + FIntPoint(CellSize));
		}

		void AddSlicePasses(FRDGBuilder& GraphBuilder, const FViewInfo& View, const Requests::FPendingResponse& Response, const FIESAtlasResponseData& Data,
			const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
		{
			const int32 GridSize = GetGridSize(Data);
			const FIntRect GridDrawRect(
				GetSliceDrawRect(0, GridSize, Output.ViewRect).Min,
				GetSliceDrawRect(GridSize * GridSize - 1, GridSize, Output.ViewRect).Max);

			// The profiles hold intensities rather than color: show the values as they are.
			AddClippedDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(GSystemTextures.GetBlackDummy(GraphBuilder)), GridDrawRect + Output.ViewRect.Min, Output, OutputEncoding, EDisplayCompositeFlags::Opaque);
			for (const int32 Slice : Data.UsedSlices)
			{
				const FScreenPassTexture SliceTexture = GetTexture(&Response, GetAtlasEndpointSliceOutput(Slice));
				if (SliceTexture.IsValid())
				{
					const FIntRect DestRect = GetSliceDrawRect(Slice, GridSize, Output.ViewRect) + Output.ViewRect.Min;
					AddClippedDisplayCompositePass(GraphBuilder, View, SliceTexture, DestRect, Output, OutputEncoding,
						EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::Monochrome);
				}
			}
		}

		void AddLabelsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FIESAtlasResponseData& Data)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Data, OutputViewRect = Output.ViewRect](FScreenDebugCanvas& Canvas)
			{
				float DrawPosY = TextOrigin.Y;
				auto DrawLine = [&Canvas, &DrawPosY](const FString& Text, const FLinearColor& Color)
				{
					Canvas.DrawShadowedString(TextOrigin.X, DrawPosY, *Text, Color);
					DrawPosY += LineHeight;
				};

				const float Occupancy = Data.SliceCount > 0 ? float(Data.UsedSlices.Num()) / float(Data.SliceCount) : 0.0f;
				DrawLine(FString::Printf(TEXT("Atlas resolution : %dx%d"), Data.Resolution.X, Data.Resolution.Y), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Atlas slice      : %d / %d"), Data.UsedSlices.Num(), Data.SliceCount), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Atlas occupancy  : %.1f%%"), Occupancy * 100.0f), FMath::Lerp(FLinearColor::Green, FLinearColor::Red, FMath::Clamp(Occupancy, 0.0f, 1.0f)));
				DrawLine(FString::Printf(TEXT("Slot count       : %d"), Data.ProfileCount), FLinearColor::White);
				if (Data.ProfileCount > Data.SliceCount)
				{
					DrawLine(FString::Printf(TEXT("Slot over budget : %d - %d / %d"), Data.ProfileCount - Data.SliceCount, Data.ProfileCount, Data.SliceCount), FLinearColor::Red);
				}
				DrawLine(FString::Printf(TEXT("Force Update     : %s"), Data.bForceUpdate ? TEXT("True") : TEXT("False")), Data.bForceUpdate ? FLinearColor::Green : FLinearColor::Red);
				DrawLine(TEXT("Atlas format     : PF_R16F"), FLinearColor::White);

				if (Data.SliceCount <= 0)
				{
					return;
				}

				// Outlines of the used slices (green) and the unused ones (grey).
				const int32 GridSize = GetGridSize(Data);
				for (int32 Slice = 0; Slice < Data.SliceCount; ++Slice)
				{
					const FIntRect SliceDrawRect = GetSliceDrawRect(Slice, GridSize, OutputViewRect);
					const FLinearColor SliceColor = Data.UsedSlices.Contains(Slice) ? FLinearColor::Green : FLinearColor(0.5f, 0.5f, 0.5f);
					Canvas.DrawBox(FVector2D(SliceDrawRect.Min), FVector2D(SliceDrawRect.Size()), SliceColor, 2.0f);
				}
			});
		}

		class FIESAtlasViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (CVarIESAtlasDebug.GetValueOnRenderThread() <= 0)
				{
					return false;
				}

				AtlasRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					AtlasRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, AtlasEndpoint);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!AtlasRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const Requests::FPendingResponse* AtlasResponse = GetResponse(Renderer, AtlasRequests[ViewIndex]);
				const FIESAtlasResponseData* Data = AtlasResponse ? AtlasResponse->Data.GetPtr<FIESAtlasResponseData>() : nullptr;
				if (!Data)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "IESAtlasVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				if (Data->SliceCount > 0)
				{
					AddSlicePasses(GraphBuilder, View, *AtlasResponse, *Data, Output, OutputEncoding);
				}
				AddLabelsPass(GraphBuilder, View, Output, *Data);
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> AtlasRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FIESAtlasViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::IESAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
