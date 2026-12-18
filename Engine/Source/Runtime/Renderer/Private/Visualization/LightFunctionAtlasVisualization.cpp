// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LightFunctionAtlasVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "LightFunctionAtlas.h"
#include "PostProcess/DisplayComposite.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "SystemTextures.h"

namespace UE::Renderer::LightFunctionAtlas
{
	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "LightFunctionAtlasVisualization");
		const FLightFunctionAtlasSceneRenderer& LightFunctionAtlasRenderer = SceneRenderer.GetSceneExtensionRenderer<FLightFunctionAtlasSceneRenderer>();
		for (const FViewInfo& View : SceneRenderer.Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			LightFunctionAtlasRenderer.GetLightFunctionAtlas().RespondToEndpointRequests(GraphBuilder, View);
		}
	}
}

namespace UE::Renderer::LightFunctionAtlas::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		const FIntPoint AtlasDrawOrigin(100, 100);
		const FIntPoint AtlasDrawSize(512, 512);

		FLinearColor GetMaterialColor(const FLightFunctionAtlasMaterialData& Material)
		{
			const uint32 Hash = Material.UniqueID != MAX_uint32 ? MurmurFinalize32(MurmurFinalize32(Material.UniqueID)) : MAX_uint32;
			return FLinearColor(FColor(Hash & 0xFF, (Hash >> 8) & 0xFF, (Hash >> 16) & 0xFF));
		}

		/** Composites Source stretched over DestRect, clipped to the output's view so it can't draw over a neighboring view. */
		void AddClippedCompositePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Source, const FIntRect& DestRect,
			const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding, EDisplayCompositeFlags Flags)
		{
			FIntRect ClippedRect = DestRect;
			ClippedRect.Clip(Output.ViewRect);
			if (Source.ViewRect.IsEmpty() || DestRect.IsEmpty() || ClippedRect.IsEmpty())
			{
				return;
			}

			const FVector2f SourcePerDest = FVector2f(Source.ViewRect.Size()) / FVector2f(DestRect.Size());
			const FVector2f ClippedMin = FVector2f(ClippedRect.Min - DestRect.Min) * SourcePerDest;
			const FVector2f ClippedMax = FVector2f(ClippedRect.Max - DestRect.Min) * SourcePerDest;
			const FIntRect SourceRect(
				Source.ViewRect.Min + FIntPoint(FMath::FloorToInt32(ClippedMin.X), FMath::FloorToInt32(ClippedMin.Y)),
				Source.ViewRect.Min + FIntPoint(FMath::CeilToInt32(ClippedMax.X), FMath::CeilToInt32(ClippedMax.Y)));

			FScreenPassRenderTarget ClippedOutput = Output;
			ClippedOutput.ViewRect = ClippedRect;
			ClippedOutput.LoadAction = ERenderTargetLoadAction::ELoad;
			AddDisplayCompositePass(GraphBuilder, View, FScreenPassTexture(Source.Texture, SourceRect), ClippedOutput, OutputEncoding, Flags);
		}

		/** Draws the slots in use over a grey atlas, so the unused slots don't show uninitialized memory. */
		void AddAtlasPasses(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Atlas, const FLightFunctionAtlasResponseData& Data,
			const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
		{
			const int32 AtlasResolution = Data.SlotResolution * Data.EdgeSize;
			const float DisplayRatio = float(AtlasDrawSize.X) / float(AtlasResolution);
			const FVector2f TextureRatio = FVector2f(Atlas.ViewRect.Size()) / float(AtlasResolution);

			const FIntPoint AtlasDisplayMin = Output.ViewRect.Min + AtlasDrawOrigin;

			// The atlas holds light function values rather than color: show the values as they are.
			const EDisplayCompositeFlags Flags = EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SRGB;
			AddClippedCompositePass(GraphBuilder, View, FScreenPassTexture(GSystemTextures.GetMidGreyDummy(GraphBuilder)), FIntRect(AtlasDisplayMin, AtlasDisplayMin + AtlasDrawSize), Output, OutputEncoding, Flags);

			for (const FLightFunctionAtlasSlotData& Slot : Data.Slots)
			{
				const FIntRect SourceRect(
					Atlas.ViewRect.Min + FIntPoint(FMath::FloorToInt32(Slot.Min.X * TextureRatio.X), FMath::FloorToInt32(Slot.Min.Y * TextureRatio.Y)),
					Atlas.ViewRect.Min + FIntPoint(FMath::FloorToInt32(Slot.Max.X * TextureRatio.X), FMath::FloorToInt32(Slot.Max.Y * TextureRatio.Y)));

				const FIntPoint SlotDisplayMin = AtlasDisplayMin + FIntPoint(FMath::FloorToInt32(Slot.Min.X * DisplayRatio), FMath::FloorToInt32(Slot.Min.Y * DisplayRatio));
				const FIntRect SlotDisplayRect(SlotDisplayMin, SlotDisplayMin + FIntPoint(FMath::FloorToInt32(Data.SlotResolution * DisplayRatio)));

				AddClippedCompositePass(GraphBuilder, View, FScreenPassTexture(Atlas.Texture, SourceRect), SlotDisplayRect, Output, OutputEncoding, Flags);
			}
		}

		void AddLabelsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FLightFunctionAtlasResponseData& Data)
		{
			AddDrawScreenDebugPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Data](FScreenDebugCanvas& Canvas)
			{
				const int32 AtlasResolution = Data.SlotResolution * Data.EdgeSize;
				const float DisplayRatio = float(AtlasDrawSize.X) / float(AtlasResolution);
				const FVector2f DstPoint(AtlasDrawOrigin);
				const float DrawPosX = DstPoint.X + float(AtlasDrawSize.X) + 30.0f;
				float DrawPosY = DstPoint.Y + 10.0f;

				const float DPIScale = Canvas.GetDPIScale();
				Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * FScreenDebugCanvas::CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height())));

				Canvas.DrawShadowedString(DstPoint.X + 180.0f, DstPoint.Y - 40.0f, TEXT("LIGHT FUNCTION ATLAS"), FLinearColor::White);

				FString Text = FString::Printf(TEXT("Slot Resolution = %dx%d  -  Size = %dx%d"), Data.SlotResolution, Data.SlotResolution, Data.EdgeSize, Data.EdgeSize);
				Canvas.DrawShadowedString(DstPoint.X + 130.0f, DstPoint.Y - 20.0f, *Text, FLinearColor::White);

				Text = FString::Printf(TEXT("Light Functions in atlas:         %d"), Data.Slots.Num());
				Canvas.DrawShadowedString(DrawPosX, DrawPosY, *Text, FLinearColor::White);
				DrawPosY += 20.0f;

				Text = FString::Printf(TEXT("Lights sampling atlas: %d"), Data.LightCount);
				Canvas.DrawShadowedString(DrawPosX, DrawPosY, *Text, FLinearColor::White);
				DrawPosY += 40.0f;

				const FLinearColor WarningColor(1.0f, 100.0f / 255.0f, 20.0f / 255.0f);
				for (const FLightFunctionAtlasSlotData& Slot : Data.Slots)
				{
					const FLinearColor MaterialColor = GetMaterialColor(Slot.Material);

					Canvas.DrawTile(DrawPosX - 20.0f, DrawPosY, 15.0f, 15.0f, MaterialColor, EScreenDebugTileBlend::Opaque);

					Text = FString::Printf(TEXT("%2d"), Slot.LightCount);
					Canvas.DrawShadowedString(DrawPosX, DrawPosY, *Text, MaterialColor);

					const TCHAR* MaterialDetails = Slot.bCompilationFailed ? TEXT("[Compilation Failed] ") : (Slot.bDefaultMaterial ? TEXT("[Default Material]   ") : nullptr);
					Text = FString::Printf(TEXT("lights - %s"), *Slot.Material.Name);
					if (MaterialDetails)
					{
						Canvas.DrawShadowedString(DrawPosX + 20.0f, DrawPosY, MaterialDetails, WarningColor);
						Canvas.DrawShadowedString(DrawPosX + 140.0f, DrawPosY, *Text, MaterialColor);
					}
					else
					{
						Canvas.DrawShadowedString(DrawPosX + 20.0f, DrawPosY, *Text, MaterialColor);
					}

					// An outline around the slot of the material in the atlas.
					auto DrawSlotEdge = [&Canvas, &MaterialColor, DstPoint, DisplayRatio](float X0, float Y0, float X1, float Y1)
					{
						Canvas.DrawLine(
							FVector2D(DstPoint.X + X0 * DisplayRatio, DstPoint.Y + Y0 * DisplayRatio),
							FVector2D(DstPoint.X + X1 * DisplayRatio, DstPoint.Y + Y1 * DisplayRatio),
							MaterialColor,
							4.0f);
					};
					const float MinX = float(Slot.Min.X + 2);
					const float MinY = float(Slot.Min.Y + 2);
					const float MaxX = float(Slot.Max.X - 2);
					const float MaxY = float(Slot.Max.Y - 2);
					DrawSlotEdge(MinX, MinY, MaxX, MinY);
					DrawSlotEdge(MaxX, MinY, MaxX, MaxY);
					DrawSlotEdge(MaxX, MaxY, MinX, MaxY);
					DrawSlotEdge(MinX, MaxY, MinX, MinY);

					DrawPosY += 20.0f;
				}

				DrawPosY += 50.0f;

				Text = FString::Printf(TEXT("Light functions not compatible with the atlas:   %d"), Data.IncompatibleMaterials.Num());
				Canvas.DrawShadowedString(DrawPosX, DrawPosY, *Text, FLinearColor::White);
				DrawPosY += 20.0f;

				Text = FString::Printf(TEXT("Lights with light function not in the atlas: %d"), Data.IncompatibleLightCount);
				Canvas.DrawShadowedString(DrawPosX, DrawPosY, *Text, FLinearColor::White);
				DrawPosY += 40.0f;

				for (const FLightFunctionAtlasMaterialData& Material : Data.IncompatibleMaterials)
				{
					const FLinearColor MaterialColor = GetMaterialColor(Material);
					Canvas.DrawTile(DrawPosX - 20.0f, DrawPosY, 15.0f, 15.0f, MaterialColor, EScreenDebugTileBlend::Opaque);

					Text = FString::Printf(TEXT("lights - %s"), *Material.Name);
					Canvas.DrawShadowedString(DrawPosX + 20.0f, DrawPosY, *Text, MaterialColor);
					DrawPosY += 20.0f;
				}
			});
		}

		class FLightFunctionAtlasViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLightFunctionAtlas)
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
				const FLightFunctionAtlasResponseData* Data = AtlasResponse ? AtlasResponse->Data.GetPtr<FLightFunctionAtlasResponseData>() : nullptr;
				const FScreenPassTexture Atlas = GetTexture(AtlasResponse);
				if (!Data || !Atlas.IsValid() || Data->SlotResolution * Data->EdgeSize <= 0)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "LightFunctionAtlasVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				AddAtlasPasses(GraphBuilder, View, Atlas, *Data, Output, OutputEncoding);
				AddLabelsPass(GraphBuilder, View, Output, *Data);
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> AtlasRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FLightFunctionAtlasViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::LightFunctionAtlas::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
