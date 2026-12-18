// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LocalFogVolumeVisualization.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "GlobalShader.h"
#include "LocalFogVolumeRendering.h"
#include "PixelShaderUtils.h"
#include "PostProcess/DisplayComposite.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "SceneTextures.h"
#include "ScreenDebugCanvas.h"
#include "ScreenPass.h"

#define LOCTEXT_NAMESPACE "LocalFogVolumeVisualization"

/** Colors LocalFogVolume.Tiles by the volume count of each tile. */
class FLocalFogVolumeTilesVisualizePS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FLocalFogVolumeTilesVisualizePS);
	SHADER_USE_PARAMETER_STRUCT(FLocalFogVolumeTilesVisualizePS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<uint>, TilesTexture)
		SHADER_PARAMETER(FIntPoint, TilesMin)
		SHADER_PARAMETER(FIntPoint, TilesSize)
		SHADER_PARAMETER(FVector2f, OutputToTilesScale)
		SHADER_PARAMETER(FVector2f, OutputToTilesBias)
		SHADER_PARAMETER(uint32, bShowNonContributing)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return !IsMobilePlatform(Parameters.Platform) && AllowDebugViewmodes(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("LFV_TILES_VISUALIZE_PS"), 1);
	}
};

IMPLEMENT_GLOBAL_SHADER(FLocalFogVolumeTilesVisualizePS, "/Engine/Private/LocalFogVolumes/LocalFogVolumeSplat.usf", "LocalFogVolumeTilesVisualizePS", SF_Pixel);

namespace UE::Renderer::LocalFogVolume
{
	namespace
	{
		/** Offers LocalFogVolume.Tiles and answers it, with the tiles when SceneTextures is set. */
		void RespondToTilesRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FMinimalSceneTextures* SceneTextures)
		{
			using namespace UE::Renderer::Requests;
			static const FText Description = INVTEXT(
				"The tiles the local fog volumes are rendered with.\n"
				"Tiles: R8_UINT at render resolution:\n"
				" bits 0-5: volume count of the tile, clamped to 63\n"
				" bit 6: the fog contributes to the pixel\n"
				" bit 7: a tile is drawn there, past the fog start distance\n"
				"Classified against the scene depth the fog is drawn with, before translucency.\n"
				"When the height fog or volumetric fog pass composes the volumes, the tiles show how they'd be drawn on their own.\n"
				"Tiles is missing when the view has no volume on the GPU, or the render skips the fog, e.g. with a ray traced overlay.\n"
				"Data: the instance count and start distances. Deferred shading only, not in shipping builds.");

			FBroker& Broker = FBroker::Get(View);
			const TConstArrayView<const FRequest*> Requests = Broker.Offer(View, { .EndpointName = TilesEndpoint, .PrimaryOutput = TilesEndpointOutput, .Description = Description });
			if (Requests.IsEmpty())
			{
				return;
			}

			if (IsMobilePlatform(View.GetShaderPlatform()))
			{
				for (const FRequest* Request : Requests)
				{
					Broker.Fail(*Request, EResultCode::Unavailable, LOCTEXT("TilesMobile", "The mobile renderer doesn't render the local fog volumes with tiles."));
				}
				return;
			}

			FLocalFogVolumeTilesResponseData Data;
			Data.InstanceCount = View.LocalFogVolumeViewData.GPUInstanceCount;
			Data.GlobalStartDistance = GetLocalFogVolumeGlobalStartDistance();
			Data.InstancesStartDistance = View.LocalFogVolumeViewData.DepthBoundStartDistance;
			Data.StartDistance = GetLocalFogVolumeViewStartDistance(View);

			// Without tiles, the data still tells why.
			FScreenPassTexture Tiles;
			if (SceneTextures && Data.InstanceCount > 0)
			{
				Tiles = FScreenPassTexture(RenderLocalFogVolumeTiles(GraphBuilder, View, *SceneTextures), View.ViewRect);
			}

			for (const FRequest* Request : Requests)
			{
				FResponseBuilder Response;
				if (Tiles.IsValid())
				{
					// Not copied: nothing writes the tiles afterwards.
					Response.Textures.Add({ .Name = TilesEndpointOutput, .Texture = Tiles, .Flags = EResourceExportFlags::None });
				}
				Response.Data = FInstancedStruct::Make(Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}

	void RespondToTilesEndpointRequests(FRDGBuilder& GraphBuilder, TArrayView<FViewInfo> Views, const FMinimalSceneTextures& SceneTextures)
	{
		if (!ProjectSupportsLocalFogVolumes())
		{
			return;
		}

		RDG_EVENT_SCOPE(GraphBuilder, "LocalFogVolumeVisualization");
		for (FViewInfo& View : Views)
		{
			RDG_GPU_MASK_SCOPE(GraphBuilder, View.GPUMask);
			RespondToTilesRequests(GraphBuilder, View, &SceneTextures);
			View.LocalFogVolumeViewData.bTilesEndpointOffered = true;
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		if (!ProjectSupportsLocalFogVolumes())
		{
			return;
		}

		for (const FViewInfo& View : SceneRenderer.Views)
		{
			if (!View.LocalFogVolumeViewData.bTilesEndpointOffered)
			{
				RespondToTilesRequests(GraphBuilder, View, nullptr);
			}
		}
	}
}

namespace UE::Renderer::LocalFogVolume::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		/** The tile colors over Output's view rect as presented, display-referred, as they were blended over the scene color. */
		FScreenPassTexture AddTilesOverlayPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Tiles, bool bShowNonContributing,
			const FScreenPassRenderTarget& Output)
		{
			// Drawn at the output resolution, so each output pixel shows the tile of the nearest pixel, without filtering. Only the part of the
			// view the presented image shows, see GetViewCropUVRect.
			const FIntPoint OverlaySize = Output.ViewRect.Size();
			const FBox2f CropUVRect = GetViewCropUVRect(View);
			const FRDGTextureDesc OverlayDesc = FRDGTextureDesc::Create2D(OverlaySize, PF_B8G8R8A8, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_RenderTargetable);
			FRDGTextureRef Overlay = GraphBuilder.CreateTexture(OverlayDesc, TEXT("LocalFogVolume.TilesVisualization"));

			FLocalFogVolumeTilesVisualizePS::FParameters* PassParameters = GraphBuilder.AllocParameters<FLocalFogVolumeTilesVisualizePS::FParameters>();
			PassParameters->TilesTexture = Tiles.Texture;
			PassParameters->TilesMin = Tiles.ViewRect.Min;
			PassParameters->TilesSize = Tiles.ViewRect.Size();
			PassParameters->OutputToTilesScale = CropUVRect.GetSize() * FVector2f(Tiles.ViewRect.Size()) / FVector2f(OverlaySize);
			PassParameters->OutputToTilesBias = CropUVRect.Min * FVector2f(Tiles.ViewRect.Size());
			PassParameters->bShowNonContributing = bShowNonContributing;
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Overlay, ERenderTargetLoadAction::ENoAction);

			TShaderMapRef<FLocalFogVolumeTilesVisualizePS> PixelShader(View.ShaderMap);
			FPixelShaderUtils::AddFullscreenPass(GraphBuilder, View.ShaderMap, RDG_EVENT_NAME("Tiles"), PixelShader, PassParameters, FIntRect(FIntPoint::ZeroValue, OverlaySize));
			return FScreenPassTexture(Overlay);
		}

		void AddStartDistancesPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FLocalFogVolumeTilesResponseData& Data)
		{
			AddDrawScreenDebugPass(GraphBuilder, RDG_EVENT_NAME("StartDistances"), View, Output, [Data](FScreenDebugCanvas& Canvas)
			{
				const float DPIScale = Canvas.GetDPIScale();
				Canvas.SetBaseTransform(FMatrix(FScaleMatrix(DPIScale) * FScreenDebugCanvas::CalcBaseTransform2D(Canvas.GetViewRect().Width(), Canvas.GetViewRect().Height())));

				Canvas.DrawShadowedString(50.0, 50.0, TEXT("LOCAL FOG VOLUME DEBUG VIEW"), FLinearColor::White);

				Canvas.DrawShadowedString(50.0, 70.0, TEXT("Global Start Distance"), FLinearColor::White);
				Canvas.DrawShadowedString(200.0, 70.0, *FString::Printf(TEXT("= %.1f"), Data.GlobalStartDistance), FLinearColor::White);

				Canvas.DrawShadowedString(50.0, 85.0, TEXT("Instances Start Distance"), FLinearColor::White);
				Canvas.DrawShadowedString(200.0, 85.0, *FString::Printf(TEXT("= %.1f"), Data.InstancesStartDistance), FLinearColor::White);

				Canvas.DrawShadowedString(50.0, 100.0, TEXT("Final Start Distance"), FLinearColor::White);
				Canvas.DrawShadowedString(200.0, 100.0, *FString::Printf(TEXT("= %.1f"), Data.StartDistance), FLinearColor::White);
			});
		}

		class FLocalFogVolumeViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				// 1 shows the tiles where the fog doesn't contribute too, 2 only where it does.
				const int32 TileDebugMode = GetLocalFogVolumeTileDebugMode(Renderer.ViewFamily.EngineShowFlags);
				if (TileDebugMode == 0 || !AllowDebugViewmodes(Renderer.ShaderPlatform))
				{
					return false;
				}
				bShowNonContributing = TileDebugMode == 1;

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					FViewRequests& Requested = ViewRequests[ViewIndex];
					Requested.Tiles = AddViewRequest(Renderer, ViewIndex, TilesEndpoint);
					Requested.SceneColor = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::SceneColor);
					Requested.AuthoringOverlay = AddViewRequest(Renderer, ViewIndex, PostProcess::Endpoints::AuthoringOverlay);
				}
				return true;
			}

			virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override
			{
				if (!ViewRequests.IsValidIndex(ViewIndex))
				{
					return;
				}

				const FViewRequests& Requested = ViewRequests[ViewIndex];
				const Requests::FPendingResponse* TilesResponse = GetResponse(Renderer, Requested.Tiles);
				const FLocalFogVolumeTilesResponseData* Data = TilesResponse ? TilesResponse->Data.GetPtr<FLocalFogVolumeTilesResponseData>() : nullptr;
				if (!Data)
				{
					return;
				}

				RDG_EVENT_SCOPE(GraphBuilder, "LocalFogVolumeVisualization");

				const FViewInfo& View = Renderer.Views[ViewIndex];

				const FScreenPassTexture Tiles = GetTexture(TilesResponse);
				if (Tiles.IsValid())
				{
					const FViewLayer Layers[] =
					{
						{ .Texture = AddTilesOverlayPass(GraphBuilder, View, Tiles, bShowNonContributing, Output), .Flags = EDisplayCompositeFlags::StraightAlpha | EDisplayCompositeFlags::SRGB, .bCroppedToOutput = true },
						{ .Texture = GetTexture(GetResponse(Renderer, Requested.AuthoringOverlay)) },
					};
					AddViewLayersPass(GraphBuilder, View, GetTexture(GetResponse(Renderer, Requested.SceneColor)), false, Layers, Output, OutputEncoding);
				}

				AddStartDistancesPass(GraphBuilder, View, Output, *Data);
			}

		private:
			bool bShowNonContributing = false;

			struct FViewRequests
			{
				TSharedPtr<const Requests::FRequest> Tiles;
				TSharedPtr<const Requests::FRequest> SceneColor;
				TSharedPtr<const Requests::FRequest> AuthoringOverlay;
			};

			/** Per view. */
			TArray<FViewRequests, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FLocalFogVolumeViewModeCompositor>();
	}
}

#undef LOCTEXT_NAMESPACE

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::LocalFogVolume::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
