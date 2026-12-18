// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SkyAtmosphereVisualization.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "PostProcess/DisplayComposite.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"

namespace UE::Renderer::SkyAtmosphere::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** Where the charts go in the view, in pixels relative to the view rect. */
		struct FChartLayout
		{
			static constexpr float Margin = 2.0f;
			static constexpr float SunElevationLeft = 70.0f;

			FIntRect Hemisphere;
			FIntRect SunElevation;
			FIntRect Extinction;
			FIntRect ExtinctionGround;

			/** As many sun previews as fit along the bottom of the view, at least one. */
			static int32 GetSunElevationPreviewCount(int32 ViewWidth)
			{
				const int32 PreviewCount = FMath::FloorToInt((float(ViewWidth) - SunElevationLeft - Margin) / float(SunElevationPreviewSize.X));
				return FMath::Clamp(PreviewCount, 1, MaxSunElevationPreviewCount);
			}

			FChartLayout(FIntPoint ViewSize, int32 SunElevationPreviewCount)
			{
				const float Width = float(ViewSize.X);
				const float Height = float(ViewSize.Y);

				// The sun previews keep their size along the bottom, shrunk to fit views too narrow for a single one.
				const FIntPoint SunElevationSize = GetSunElevationChartSize(SunElevationPreviewCount);
				const float SunElevationScale = FMath::Min(1.0f, (Width - SunElevationLeft - Margin) / FMath::Max(float(SunElevationSize.X), 1.0f));
				const FVector2f SunElevationExtent = FVector2f(SunElevationSize) * FMath::Max(SunElevationScale, 0.0f);
				SunElevation = ToRect(FVector2f(SunElevationLeft, Height - Margin - SunElevationExtent.Y), SunElevationExtent);

				// The hemisphere above the unshrunk previews, in the bottom left; the extinction graph on the right, from 10% to 80% of the
				// height, with its ground band below at a fixed height, starting at the ground level label.
				const float HemisphereSize = Width * 0.25f;
				Hemisphere = ToRect(FVector2f(Margin, Height - HemisphereSize - SunElevationSize.Y - 2.0f * Margin), FVector2f(HemisphereSize));
				Extinction = ToRect(FVector2f(Width * 0.8f - Margin, Height * 0.1f), FVector2f(Width * 0.2f, Height * 0.7f));
				ExtinctionGround = ToRect(FVector2f(Width * 0.8f - Margin, Height * 0.8f), FVector2f(Width * 0.2f, float(ExtinctionChartGroundHeight)));
			}

		private:
			static FIntRect ToRect(FVector2f Min, FVector2f Size)
			{
				return FIntRect(FIntPoint(FMath::RoundToInt(Min.X), FMath::RoundToInt(Min.Y)), FIntPoint(FMath::RoundToInt(Min.X + Size.X), FMath::RoundToInt(Min.Y + Size.Y)));
			}
		};

		void AddLabelsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FSkyAtmosphereVisualizationResponseData& Data, const FChartLayout& Layout,
			bool bHemisphere, bool bSunElevation, bool bExtinction)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("Labels"), View, Output, [Data, Layout, bHemisphere, bSunElevation, bExtinction, ViewSize = Output.ViewRect.Size()](FScreenDebugCanvas& Canvas)
			{
				const FLinearColor TextColor(FLinearColor::White);
				const FLinearColor GrayTextColor(FLinearColor::Gray);
				const FLinearColor WarningColor(1.0f, 0.5f, 0.0f);

				if (Data.ViewAltitudeKm < 0.0f)
				{
					const FString Text = FString::Printf(TEXT("SkyAtmosphere: View is %.3f km under the planet ground level!"), -Data.ViewAltitudeKm);
					Canvas.DrawShadowedString(ViewSize.X * 0.5f - 250.0f, ViewSize.Y * 0.5f, *Text, WarningColor);
				}

				if (bExtinction)
				{
					const float Left = float(Layout.Extinction.Min.X);
					const float Top = float(Layout.Extinction.Min.Y);
					const FString Text = FString::Printf(TEXT("Atmosphere top = %.1f km"), Data.AtmosphereHeightKm);
					Canvas.DrawShadowedString(Left, Top, *Text, TextColor);
					Canvas.DrawShadowedString(Left + 60.0f, Top + 30.0f, TEXT("Rayleigh extinction"), FLinearColor::Red);
					Canvas.DrawShadowedString(Left + 60.0f, Top + 45.0f, TEXT("Mie extinction"), FLinearColor::Green);
					Canvas.DrawShadowedString(Left + 60.0f, Top + 60.0f, TEXT("Absorption"), FLinearColor::Blue);
					Canvas.DrawShadowedString(Left + 2.0f, Top + 150.0f, TEXT("<=== Low visual contribution"), GrayTextColor);
					Canvas.DrawShadowedString(ViewSize.X - 170.0f, Top + 166.0f, TEXT("High visual contribution ===>"), GrayTextColor);
					Canvas.DrawShadowedString(Left, float(Layout.ExtinctionGround.Min.Y), TEXT("Ground level"), TextColor);
				}
				if (bSunElevation)
				{
					const TCHAR* Title = TEXT("Time-of-day preview");
					const FIntPoint TitleSize = FScreenDebugCanvas::MeasureString(Title);
					const float TitleLeft = 0.5f * float(Layout.SunElevation.Min.X + Layout.SunElevation.Max.X - TitleSize.X);
					Canvas.DrawShadowedString(TitleLeft, float(Layout.SunElevation.Min.Y) - 2.0f * FChartLayout::Margin, Title, TextColor);
				}
				if (bHemisphere)
				{
					Canvas.DrawShadowedString(FChartLayout::Margin, float(Layout.Hemisphere.Min.Y), TEXT("Hemisphere view"), TextColor);
				}
			});
		}

		class FSkyAtmosphereViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (!Renderer.ViewFamily.EngineShowFlags.As<FVisualizeShowFlags>().VisualizeSkyAtmosphere)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					// The sky charts are rendered at the requested size, so they're requested at the size they're shown. The view rects aren't
					// prepared yet, see GetOutputRect: the unscaled view rect is the output's size, or larger for RawOutput views.
					const FIntPoint ViewSize = Renderer.Views[ViewIndex].UnscaledViewRect.Size();
					FChartRequests& ChartRequests = ViewRequests[ViewIndex];
					ChartRequests.SunElevationPreviewCount = FChartLayout::GetSunElevationPreviewCount(ViewSize.X);

					const FChartLayout Layout(ViewSize, ChartRequests.SunElevationPreviewCount);
					const float HemisphereScale = float(FMath::Max(Layout.Hemisphere.Width(), 1)) / float(HemisphereChartSize.X);
					const float SunElevationScale = float(FMath::Max(Layout.SunElevation.Width(), 1)) / float(GetSunElevationChartSize(ChartRequests.SunElevationPreviewCount).X);

					FSkyAtmosphereSunElevationParameters SunElevationParameters;
					SunElevationParameters.PreviewCount = ChartRequests.SunElevationPreviewCount;

					ChartRequests.Hemisphere = AddViewRequest(Renderer, ViewIndex, HemisphereEndpoint, HemisphereScale);
					ChartRequests.SunElevation = AddViewRequest(Renderer, ViewIndex, SunElevationEndpoint, SunElevationScale, FInstancedStruct::Make(SunElevationParameters));
					ChartRequests.Extinction = AddViewRequest(Renderer, ViewIndex, ExtinctionEndpoint);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FChartRequests& ChartRequests = ViewRequests[ViewIndex];
				const Requests::FPendingResponse* HemisphereResponse = GetResponse(Renderer, ChartRequests.Hemisphere);
				const Requests::FPendingResponse* SunElevationResponse = GetResponse(Renderer, ChartRequests.SunElevation);
				const Requests::FPendingResponse* ExtinctionResponse = GetResponse(Renderer, ChartRequests.Extinction);
				const FScreenPassTexture Hemisphere = GetTexture(HemisphereResponse, VisualizationEndpointOutput);
				const FScreenPassTexture SunElevation = GetTexture(SunElevationResponse, VisualizationEndpointOutput);
				const FScreenPassTexture Extinction = GetTexture(ExtinctionResponse, VisualizationEndpointOutput);

				const FSkyAtmosphereVisualizationResponseData* Data = nullptr;
				for (const Requests::FPendingResponse* Response : { HemisphereResponse, SunElevationResponse, ExtinctionResponse })
				{
					if (!Data && Response)
					{
						Data = Response->Data.GetPtr<FSkyAtmosphereVisualizationResponseData>();
					}
				}
				if (!Data)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "SkyAtmosphereVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];
				const FChartLayout Layout(Output.ViewRect.Size(), ChartRequests.SunElevationPreviewCount);

				// The extinction chart's colors are display-referred linear; the sky charts are scene-referred luminance, exposed and tone mapped.
				auto DrawChart = [&](const FScreenPassTexture& Chart, const FIntRect& Rect, EDisplayCompositeFlags Flags = EDisplayCompositeFlags::Opaque)
				{
					if (Chart.IsValid() && Rect.Area() > 0)
					{
						AddClippedDisplayCompositePass(GraphBuilder, View, Chart, Rect + Output.ViewRect.Min, Output, OutputEncoding, Flags, Data->PreExposure);
					}
				};
				DrawChart(Hemisphere, Layout.Hemisphere, EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SceneReferred);
				DrawChart(SunElevation, Layout.SunElevation, EDisplayCompositeFlags::Opaque | EDisplayCompositeFlags::SceneReferred);
				// The atmosphere and the ground band of the extinction chart scale separately, keeping the ground level at its label.
				if (Extinction.IsValid())
				{
					const int32 ChartHeight = Extinction.ViewRect.Height();
					const int32 GroundTop = Extinction.ViewRect.Max.Y - FMath::RoundToInt(float(ExtinctionChartGroundHeight * ChartHeight) / ExtinctionChartSize.Y);

					FScreenPassTexture Atmosphere = Extinction;
					Atmosphere.ViewRect.Max.Y = GroundTop;
					FScreenPassTexture Ground = Extinction;
					Ground.ViewRect.Min.Y = GroundTop;

					DrawChart(Atmosphere, Layout.Extinction);
					DrawChart(Ground, Layout.ExtinctionGround);
				}

				AddLabelsPass(GraphBuilder, View, Output, *Data, Layout, Hemisphere.IsValid(), SunElevation.IsValid(), Extinction.IsValid());
			}

		private:
			struct FChartRequests
			{
				TSharedPtr<const Requests::FRequest> Hemisphere;
				TSharedPtr<const Requests::FRequest> SunElevation;
				TSharedPtr<const Requests::FRequest> Extinction;
				int32 SunElevationPreviewCount = 1;
			};

			/** Per view. */
			TArray<FChartRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FSkyAtmosphereViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::SkyAtmosphere::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
