// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingAccuracyVisualization.h"
#include "DebugViewModeVisualizationInternal.h"

#if UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES

#include "Engine/Engine.h"
#include "DebugViewModeRendering.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"

namespace
{
void DrawDesc(FScreenDebugCanvas& Canvas, float PosX, float PosY, const FText& Text)
{
	Canvas.DrawShadowedString(PosX + 18, PosY, Text.ToString(), FLinearColor(0.7f, 0.7f, 0.7f), FLinearColor::Black);
}

void DrawBox(FScreenDebugCanvas& Canvas, float PosX, float PosY, const FLinearColor& Color, const FText& Text)
{
	Canvas.DrawTile(PosX, PosY, 16, 16, FLinearColor::Black);
	Canvas.DrawTile(PosX + 1, PosY + 1, 14, 14, Color);
	Canvas.DrawShadowedString(PosX + 18, PosY, Text.ToString(), FLinearColor(0.7f, 0.7f, 0.7f), FLinearColor::Black);
}

void DrawCheckerBoard(FScreenDebugCanvas& Canvas, float PosX, float PosY, const FLinearColor& Color0, const FLinearColor& Color1, const FText& Text)
{
	Canvas.DrawTile(PosX, PosY, 16, 16, FLinearColor::Black);
	Canvas.DrawTile(PosX + 1, PosY + 1, 14, 14, Color0);
	Canvas.DrawTile(PosX + 1, PosY + 1, 7, 7, Color1);
	Canvas.DrawTile(PosX + 8, PosY + 8, 7, 7, Color1);
	Canvas.DrawShadowedString(PosX + 18, PosY, Text.ToString(), FLinearColor(0.7f, 0.7f, 0.7f), FLinearColor::Black);
}
} //! namespace

#define LOCTEXT_NAMESPACE "TextureStreamingBuild"

/** Draws the legend of a streaming accuracy debug view mode over the output. */
static void AddStreamingAccuracyLegendPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, EDebugViewShaderMode DebugViewShaderMode)
{
	const TArrayView<const FLinearColor> Colors = GEngine->StreamingAccuracyColors;

	AddDrawScreenDebugPass(GraphBuilder, RDG_EVENT_NAME("StreamingAccuracyLegend"), View, FScreenPassRenderTarget(Output, ERenderTargetLoadAction::ELoad),
		[DebugViewShaderMode, Colors](FScreenDebugCanvas& Canvas)
	{
		// The canvas viewport is the output view rect, so the legend is placed relative to it, in DPI-scaled units.
		const FIntRect& CanvasViewRect = Canvas.GetViewRect();
		const float DPIScale = Canvas.GetDPIScale();
		Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * FScreenDebugCanvas::CalcBaseTransform2D(CanvasViewRect.Width(), CanvasViewRect.Height())));
		const FIntRect OutputViewRect(FIntPoint::ZeroValue, FIntPoint(FMath::FloorToInt32(CanvasViewRect.Width() / DPIScale), FMath::FloorToInt32(CanvasViewRect.Height() / DPIScale)));

		if (DebugViewShaderMode == DVSM_RequiredTextureResolution)
		{
			DrawDesc(Canvas, OutputViewRect.Min.X + 115, OutputViewRect.Max.Y - 75, LOCTEXT("DescRequiredTextureResolution", "Shows the ratio between the currently streamed texture resolution and the resolution wanted by the GPU."));
		}
		else if (DebugViewShaderMode == DVSM_MaterialTextureScaleAccuracy)
		{
			DrawDesc(Canvas, OutputViewRect.Min.X + 115, OutputViewRect.Max.Y - 75, LOCTEXT("DescMaterialTextureScaleAccuracy", "Shows under/over texture streaming caused by the material texture scales applied when sampling."));
		}
		else if (DebugViewShaderMode == DVSM_MeshUVDensityAccuracy)
		{
			DrawDesc(Canvas, OutputViewRect.Min.X + 115, OutputViewRect.Max.Y - 75, LOCTEXT("DescUVDensityAccuracy", "Shows under/over texture streaming caused by the mesh UV densities."));
		}
		else if (DebugViewShaderMode == DVSM_PrimitiveDistanceAccuracy)
		{
			DrawDesc(Canvas, OutputViewRect.Min.X + 115, OutputViewRect.Max.Y - 100, LOCTEXT("DescPrimitiveDistanceAccuracy", "Shows under/over texture streaming caused by the difference between the streamer calculated"));
			DrawDesc(Canvas, OutputViewRect.Min.X + 165, OutputViewRect.Max.Y - 75, LOCTEXT("DescPrimitiveDistanceAccuracy2", "distance-to-mesh via bounding box versus the actual per-pixel depth value."));
		}

		DrawBox(Canvas, OutputViewRect.Min.X + 115, OutputViewRect.Max.Y - 25, Colors[0], LOCTEXT("2XUnder", "2X+ Under"));
		DrawBox(Canvas, OutputViewRect.Min.X + 215, OutputViewRect.Max.Y - 25, Colors[1], LOCTEXT("1XUnder", "1X Under"));
		DrawBox(Canvas, OutputViewRect.Min.X + 315, OutputViewRect.Max.Y - 25, Colors[2], LOCTEXT("Good", "Good"));

		DrawBox(Canvas, OutputViewRect.Min.X + 415, OutputViewRect.Max.Y - 25, Colors[3], LOCTEXT("1xOver", "1X Over"));
		DrawBox(Canvas, OutputViewRect.Min.X + 515, OutputViewRect.Max.Y - 25, Colors[4], LOCTEXT("2XOver", "2X+ Over"));

		const FLinearColor UndefColor(UndefinedStreamingAccuracyIntensity, UndefinedStreamingAccuracyIntensity, UndefinedStreamingAccuracyIntensity, 1.f);
		DrawBox(Canvas, OutputViewRect.Min.X + 615, OutputViewRect.Max.Y - 25, UndefColor, LOCTEXT("Undefined", "Undefined"));

		if (DebugViewShaderMode == DVSM_MaterialTextureScaleAccuracy || DebugViewShaderMode == DVSM_MeshUVDensityAccuracy)
		{
			DrawCheckerBoard(Canvas, OutputViewRect.Min.X + 715, OutputViewRect.Max.Y - 25, Colors[0], Colors[4], LOCTEXT("WorstUnderAndOver", "Worst Under / Worst Over"));
		}
	});
}

#undef LOCTEXT_NAMESPACE

namespace UE::Renderer::DebugViewModes::StreamingAccuracy
{
	using Private::FEndpointMode;

	TConstArrayView<FEndpointMode> GetEndpointModes()
	{
		static const FEndpointMode EndpointModes[] =
		{
			{
				.Mode = DVSM_PrimitiveDistanceAccuracy,
				.Endpoint = PrimitiveDistanceAccuracyEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"How well the texture streamer's view distance of each primitive, computed on the CPU from its bounds, matches the distance of its pixels.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color of the accuracy log2(pixel distance) - log2(CPU distance), clamped to [-1.99, 1.99],\n"
					"      interpolated between the 5 StreamingAccuracyColors of the engine ini, for accuracies -2, -1, 0, 1 and 2\n"
					" A: unspecified\n"
					"Black where nothing is drawn; grey (0.015) where the primitive has no CPU distance.\n"
					"Not Nanite geometry, which is black.\n"
					"Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
			{
				.Mode = DVSM_MeshUVDensityAccuracy,
				.Endpoint = MeshUVDensityAccuracyEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"How well the texture streamer's UV density of each mesh (world units per texel factor, built on the CPU) matches the UV density of its pixels.\n"
					"Parameters: FMeshUVDensityAccuracyParameters. TexCoordIndex picks the UV channel; INDEX_NONE (default) analyzes all of them.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color of the accuracy log2(CPU texel factor) - log2(pixel texel factor), clamped to [-1.99, 1.99],\n"
					"      interpolated between the 5 StreamingAccuracyColors of the engine ini, for accuracies -2, -1, 0, 1 and 2.\n"
					"      For all UV channels, alternating 8x8 pixel cells show the lowest and highest accuracy of the channels.\n"
					" A: unspecified\n"
					"Black where nothing is drawn; grey (0.015) where the mesh has no CPU texel factor.\n"
					"Not Nanite geometry, which is black.\n"
					"Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
			{
				.Mode = DVSM_MaterialTextureScaleAccuracy,
				.Endpoint = MaterialTextureScaleAccuracyEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"How well the texture streamer's built texture coordinate scales of each material match the UV derivatives of its texture samples in the pixels.\n"
					"Parameters: FMaterialTextureScaleAccuracyParameters. TextureIndex picks the material texture; INDEX_NONE (default) analyzes all of them.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color of the accuracy log2(pixel scale / CPU scale), clamped to [-1.99, 1.99],\n"
					"      interpolated between the 5 StreamingAccuracyColors of the engine ini, for accuracies -2, -1, 0, 1 and 2,\n"
					"      times lerp(0.4, 1, luminance) of the analyzed texture's sample, or of the base color for all textures.\n"
					"      For all textures, alternating 8x8 pixel cells show the lowest and highest accuracy of the textures.\n"
					" A: unspecified\n"
					"Black where nothing is drawn; grey (0.015) times the base color luminance where no analyzed texture is sampled.\n"
					"Not Nanite geometry, which is black.\n"
					"Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
			{
				.Mode = DVSM_RequiredTextureResolution,
				.Endpoint = RequiredTextureResolutionEndpoint,
				.Output = ColorEndpointOutput,
				.Description = INVTEXT(
					"Whether the resolution of a material texture suffices for the pixels sampling it.\n"
					"Parameters: FRequiredTextureResolutionParameters. TextureName picks the texture by name, otherwise TextureIndex by material texture index;\n"
					"without either (default), no texture is analyzed.\n"
					"Color: RGBA16F at render resolution:\n"
					" RGB: linear color of the accuracy log2(texture resolution / required resolution), clamped to [-1.99, 1.99],\n"
					"      interpolated between the 5 StreamingAccuracyColors of the engine ini, for accuracies -2, -1, 0, 1 and 2,\n"
					"      times lerp(0.4, 1, luminance) of the texture's sample. Required resolution: 1 / the smallest UV derivative.\n"
					" A: unspecified\n"
					"Black where nothing is drawn; grey (0.015) times the base color luminance where the texture isn't sampled.\n"
					"Not Nanite geometry, which is black.\n"
					"Not with ray traced overlays or mobile multi-view, not in shipping builds."),
			},
		};
		return EndpointModes;
	}

	void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FEndpointMode& EndpointMode,
		const FScreenPassTexture& DebugView, const FScreenPassTexture& AuthoringOverlay, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding)
	{
		const FViewInfo& View = Renderer.Views[ViewIndex];
		Private::AddColorLayersPass(GraphBuilder, View, DebugView, AuthoringOverlay, Output, OutputEncoding);
		AddStreamingAccuracyLegendPass(GraphBuilder, View, Output, EndpointMode.Mode);
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION && WITH_DEBUG_VIEW_MODES
