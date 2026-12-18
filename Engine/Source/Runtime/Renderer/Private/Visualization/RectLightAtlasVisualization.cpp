// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RectLightAtlasVisualization.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "PostProcess/DisplayComposite.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"

static TAutoConsoleVariable<int32> CVarRectLightAtlasDebug(
	TEXT("r.RectLightAtlas.Debug"),
	0,
	TEXT("Enable rect. light atlas debug information."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarRectLightAtlasDebugMipLevel(
	TEXT("r.RectLightAtlas.Debug.MipLevel"),
	0,
	TEXT("Set MIP level for visualizing atlas texture in debug mode."),
	ECVF_RenderThreadSafe);

namespace UE::Renderer::RectLightAtlas::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		const FIntPoint TextOrigin(50, 100);
		const FIntPoint AtlasDrawOrigin(50, 250);
		const float AtlasDrawWidthFraction = 0.25f;
		const float LineHeight = 14.0f;

		/** The atlas's region in the output, relative to the output's view rect. */
		FIntRect GetAtlasDrawRect(const FRectLightAtlasResponseData& Data, const FIntRect& OutputViewRect)
		{
			const int32 Width = FMath::FloorToInt32(OutputViewRect.Width() * AtlasDrawWidthFraction);
			const int32 Height = FMath::FloorToInt32(float(Width) * Data.Resolution.Y / Data.Resolution.X);
			return FIntRect(AtlasDrawOrigin, AtlasDrawOrigin + FIntPoint(Width, Height));
		}

		/** Draws the slots over a black atlas, so the texels outside them, or above their last mip, don't show undefined memory. */
		void AddAtlasPasses(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Atlas, const FRectLightAtlasResponseData& Data,
			const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
		{
			const FIntRect AtlasDrawRect = GetAtlasDrawRect(Data, Output.ViewRect) + Output.ViewRect.Min;
			const FVector2f DisplayRatio = FVector2f(AtlasDrawRect.Size()) / FVector2f(Data.Resolution);
			const FVector2f TextureRatio = FVector2f(Atlas.ViewRect.Size()) / FVector2f(Data.Resolution);

			AddClippedDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(GSystemTextures.GetBlackDummy(GraphBuilder)), AtlasDrawRect, Output, OutputEncoding, EDisplayCompositeFlags::Opaque);

			for (const FRectLightAtlasSlot& AtlasSlot : Data.Slots)
			{
				if (AtlasSlot.MaxMipIndex < Data.MipIndex)
				{
					continue;
				}

				const FRectLightAtlasRegion& Slot = AtlasSlot.Region;
				const FIntRect SourceRect(
					Atlas.ViewRect.Min + FIntPoint(FMath::FloorToInt32(Slot.Min.X * TextureRatio.X), FMath::FloorToInt32(Slot.Min.Y * TextureRatio.Y)),
					Atlas.ViewRect.Min + FIntPoint(FMath::CeilToInt32(Slot.Max.X * TextureRatio.X), FMath::CeilToInt32(Slot.Max.Y * TextureRatio.Y)));
				const FIntRect DestRect(
					AtlasDrawRect.Min + FIntPoint(FMath::FloorToInt32(Slot.Min.X * DisplayRatio.X), FMath::FloorToInt32(Slot.Min.Y * DisplayRatio.Y)),
					AtlasDrawRect.Min + FIntPoint(FMath::CeilToInt32(Slot.Max.X * DisplayRatio.X), FMath::CeilToInt32(Slot.Max.Y * DisplayRatio.Y)));

				AddClippedDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(Atlas.Texture, SourceRect), DestRect, Output, OutputEncoding, EDisplayCompositeFlags::Opaque);
			}
		}

		void AddLabelsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FRectLightAtlasResponseData& Data)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Data, OutputViewRect = Output.ViewRect](FScreenDebugCanvas& Canvas)
			{
				float DrawPosY = TextOrigin.Y;
				auto DrawLine = [&Canvas, &DrawPosY](const FString& Text, const FLinearColor& Color)
				{
					Canvas.DrawShadowedString(TextOrigin.X, DrawPosY, *Text, Color);
					DrawPosY += LineHeight;
				};
				auto ToText = [](bool bValue)
				{
					return bValue ? TEXT("True") : TEXT("False");
				};

				int64 OccupiedTexels = 0;
				for (const FRectLightAtlasSlot& Slot : Data.Slots)
				{
					const FIntPoint Size = Slot.Region.Max - Slot.Region.Min;
					OccupiedTexels += int64(Size.X) * Size.Y;
				}
				const float Occupancy = Data.Resolution.X * Data.Resolution.Y > 0 ? float(OccupiedTexels) / float(int64(Data.Resolution.X) * Data.Resolution.Y) : 0.0f;

				DrawLine(FString::Printf(TEXT("Atlas resolution : %dx%d"), Data.Resolution.X, Data.Resolution.Y), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Atlas MIP        : %d / %d"), Data.MipIndex, Data.MipCount), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Atlas occupancy  : %.1f%%"), Occupancy * 100.0f), FMath::Lerp(FLinearColor::Green, FLinearColor::Red, FMath::Clamp(Occupancy, 0.0f, 1.0f)));
				DrawLine(FString::Printf(TEXT("Textures count   : %d"), Data.Slots.Num()), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Src. MIP bias    : %d"), Data.SourceTextureMipBias), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Atlas format     : %s"), Data.Format.IsEmpty() ? TEXT("None") : *Data.Format), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Force Update     : %s"), ToText(Data.bForceUpdate)), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Reset On Change  : %s"), ToText(Data.bResetOnChange)), FLinearColor::White);
				DrawLine(FString::Printf(TEXT("Clear Atlas      : %s"), ToText(Data.bClearAtlas)), FLinearColor::White);

				if (Data.Resolution.X <= 0 || Data.Resolution.Y <= 0)
				{
					return;
				}

				// Outlines of the slots (green), the horizons (red) and the free rects (yellow).
				const FIntRect AtlasDrawRect = GetAtlasDrawRect(Data, OutputViewRect);
				const FVector2D DisplayRatio = FVector2D(AtlasDrawRect.Size()) / FVector2D(Data.Resolution);
				auto DrawOutline = [&Canvas, &AtlasDrawRect, &DisplayRatio](const FRectLightAtlasRegion& Region, const FLinearColor& Color)
				{
					Canvas.DrawBox(
						FVector2D(AtlasDrawRect.Min) + FVector2D(Region.Min) * DisplayRatio,
						FVector2D(Region.Max - Region.Min) * DisplayRatio,
						Color,
						2.0f);
				};
				for (const FRectLightAtlasSlot& Slot : Data.Slots)
				{
					DrawOutline(Slot.Region, FLinearColor::Green);
				}
				for (const FRectLightAtlasRegion& Horizon : Data.Horizons)
				{
					DrawOutline(Horizon, FLinearColor::Red);
				}
				for (const FRectLightAtlasRegion& FreeRect : Data.FreeRects)
				{
					DrawOutline(FreeRect, FLinearColor::Yellow);
				}
			});
		}

		class FRectLightAtlasViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (CVarRectLightAtlasDebug.GetValueOnRenderThread() <= 0)
				{
					return false;
				}

				const FRectLightAtlasRequestParameters Parameters{ .MipIndex = CVarRectLightAtlasDebugMipLevel.GetValueOnRenderThread() };
				AtlasRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					AtlasRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, AtlasEndpoint, 1.0f, FInstancedStruct::Make(Parameters));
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
				const FRectLightAtlasResponseData* Data = AtlasResponse ? AtlasResponse->Data.GetPtr<FRectLightAtlasResponseData>() : nullptr;
				if (!Data)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "RectLightAtlasVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FScreenPassTexture Atlas = GetTexture(AtlasResponse);
				if (Atlas.IsValid() && Data->Resolution.X > 0 && Data->Resolution.Y > 0)
				{
					AddAtlasPasses(GraphBuilder, View, Atlas, *Data, Output, OutputEncoding);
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
		return MakeUnique<FRectLightAtlasViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::RectLightAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
