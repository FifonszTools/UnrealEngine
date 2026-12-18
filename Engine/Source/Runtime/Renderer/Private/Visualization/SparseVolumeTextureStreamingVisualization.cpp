// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SparseVolumeTextureStreamingVisualization.h"
#include "RenderTargetViewModeCompositor.h"

#if UE_WITH_RENDER_VISUALIZATION

#include "RenderBroker.h"
#include "RenderGraphBuilder.h"
#include "SceneRendering.h"
#include "ScreenDebugCanvas.h"
#include "SparseVolumeTexture/ISparseVolumeTextureStreamingManager.h"

static int32 GSVTStreamingShowDebugInfo = 0;
static FAutoConsoleVariableRef CVarSVTStreamingShowDebugInfo(
	TEXT("r.SparseVolumeTexture.Streaming.ShowDebugInfo"),
	GSVTStreamingShowDebugInfo,
	TEXT("Prints debug info about the streaming SVT instances to the screen."),
	ECVF_RenderThreadSafe
);

namespace UE::Renderer::SparseVolumeTextureStreaming
{
	namespace
	{
		FSparseVolumeTextureStreamingResponseData MakeResponseData(const UE::SVT::FStreamingDebugInfo& DebugInfo)
		{
			FSparseVolumeTextureStreamingResponseData Data;
			Data.RequestedBandwidth = DebugInfo.RequestedBandwidth;
			Data.BandwidthLimit = DebugInfo.BandwidthLimit;
			Data.BandwidthScale = DebugInfo.BandwidthScale;
			Data.Assets.Reserve(DebugInfo.NumSVTs);
			for (const UE::SVT::FStreamingDebugInfo::FSVT& SVT : MakeArrayView(DebugInfo.SVTs, DebugInfo.NumSVTs))
			{
				FSparseVolumeTextureStreamingAsset& Asset = Data.Assets.AddDefaulted_GetRef();
				Asset.AssetName = SVT.AssetName;
				Asset.FrameResidency.Append(SVT.FrameResidencyPercentages, SVT.NumFrames);
				Asset.FrameRequested.Append(SVT.FrameStreamingPercentages, SVT.NumFrames);
				Asset.Instances.Reserve(SVT.NumInstances);
				for (const UE::SVT::FStreamingDebugInfo::FSVT::FInstance& SourceInstance : MakeArrayView(SVT.Instances, SVT.NumInstances))
				{
					FSparseVolumeTextureStreamingInstance& Instance = Asset.Instances.AddDefaulted_GetRef();
					Instance.Key = SourceInstance.Key;
					Instance.Frame = SourceInstance.Frame;
					Instance.FrameRate = SourceInstance.FrameRate;
					Instance.RequestedBandwidth = SourceInstance.RequestedBandwidth;
					Instance.AllocatedBandwidth = SourceInstance.AllocatedBandwidth;
					Instance.RequestedMip = SourceInstance.RequestedMip;
					Instance.InBudgetMip = SourceInstance.InBudgetMip;
				}
			}
			return Data;
		}
	}

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FSceneRenderer& SceneRenderer)
	{
		using namespace UE::Renderer::Requests;
		static const FText Description = INVTEXT(
			"The streaming state of the sparse volume textures. Data only.\n"
			"Data: the requested peak bandwidth, the bandwidth limit (MiB/s, 0 when not limited) and the scale fitting the requests in the limit; per streamed asset,\n"
			"the fraction of each frame's physical tiles that is resident, and that is resident or streaming in, and per instance requested in the last streaming update its frame, frame rate,\n"
			"requested and allocated bandwidth (MiB/s), requested mip and the mip that fits in its allocated bandwidth.");

		TOptional<FSparseVolumeTextureStreamingResponseData> Data;
		for (const FViewInfo& View : SceneRenderer.Views)
		{
			FBroker& Broker = FBroker::Get(View);
			for (const FRequest* Request : Broker.Offer(View, { .EndpointName = Endpoint, .Description = Description }))
			{
				if (!Data)
				{
					const UE::SVT::FStreamingDebugInfo* DebugInfo = UE::SVT::GetStreamingManager().GetStreamingDebugInfo(GraphBuilder);
					Data = DebugInfo ? MakeResponseData(*DebugInfo) : FSparseVolumeTextureStreamingResponseData();
				}

				FResponseBuilder Response;
				Response.Data = FInstancedStruct::Make(*Data);
				Broker.Respond(GraphBuilder, *Request, MoveTemp(Response));
			}
		}
	}
}

namespace UE::Renderer::SparseVolumeTextureStreaming::ViewModes
{
	using namespace UE::Renderer::ViewModes;

	namespace
	{
		void AddDebugInfoPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassRenderTarget& Output, const FSparseVolumeTextureStreamingResponseData& Data)
		{
			AddDrawViewCanvasPass(GraphBuilder, RDG_EVENT_NAME("SVT::StreamingDebug"), View, Output, [Data](FScreenDebugCanvas& Canvas)
			{
				const double LineSpacing = 14.0;
				double YOffset = 32.0;
				TStringBuilder<128> StringBuilder;

				StringBuilder.Appendf(TEXT("Sparse Volume Texture Streaming Stats\nRequested Peak Bandwidth: %#08.2f MiB/s, Bandwidth Limit: "), Data.RequestedBandwidth);
				if (Data.BandwidthLimit > 0.0f)
				{
					StringBuilder.Appendf(TEXT("%#08.2f MiB/s"), Data.BandwidthLimit);
				}
				else
				{
					StringBuilder.Append(TEXT("None"));
				}
				StringBuilder.Appendf(TEXT(", Bandwidth Throttle Scale: %6.2f%%\n"), float(Data.BandwidthScale * 100.0));
				Canvas.DrawShadowedString(8.0, YOffset, StringBuilder.ToView(), FLinearColor::White);
				YOffset += LineSpacing * 2.0; // We just printed two lines
				StringBuilder.Reset();

				for (const FSparseVolumeTextureStreamingAsset& Asset : Data.Assets)
				{
					StringBuilder.Appendf(TEXT("    Asset: '%s', Num Frames: %i\n"), *Asset.AssetName.ToString(), Asset.FrameResidency.Num());
					Canvas.DrawShadowedString(8.0, YOffset, StringBuilder.ToView(), FLinearColor::White);
					YOffset += LineSpacing;
					StringBuilder.Reset();

					const double TileYOffset = YOffset;
					const double TileHeight = 24.0;
					const double TileWidth = 8.0;
					for (int32 FrameIndex = 0; FrameIndex < Asset.FrameResidency.Num(); ++FrameIndex)
					{
						const double XOffset = 8.0 + FrameIndex * (TileWidth + 1.0);
						const float Residency = Asset.FrameResidency[FrameIndex];
						const float Requested = Asset.FrameRequested.IsValidIndex(FrameIndex) ? Asset.FrameRequested[FrameIndex] : 0.0f;
						const FLinearColor ResidencyColor = FMath::Lerp(FLinearColor::Red, FLinearColor::Green, Residency);

						Canvas.DrawTile(XOffset, YOffset + FMath::Min(TileHeight - 1.0, TileHeight * (1.0 - Requested)), TileWidth, FMath::Max(1.0, TileHeight * Requested), FLinearColor(0.0f, 0.0f, 0.5f), EScreenDebugTileBlend::Opaque);
						Canvas.DrawTile(XOffset, YOffset + FMath::Min(TileHeight - 1.0, TileHeight * (1.0 - Residency)), TileWidth, FMath::Max(1.0, TileHeight * Residency), ResidencyColor, EScreenDebugTileBlend::Opaque);
					}
					YOffset += TileHeight + 2.0;

					for (const FSparseVolumeTextureStreamingInstance& Instance : Asset.Instances)
					{
						StringBuilder.Appendf(TEXT("        Instance Key: %u, Frame: %#06.2f, Estimated Frame Rate: %#06.2f, Requested Peak Bandwidth: %#07.2f MiB/s, Allocated Bandwidth: %#07.2f MiB/s, Requested Mip: %#5.2f, Bandwidth Budget Mip: %#5.2f\n"),
							Instance.Key, Instance.Frame, Instance.FrameRate, Instance.RequestedBandwidth, Instance.AllocatedBandwidth, Instance.RequestedMip, Instance.InBudgetMip);
						Canvas.DrawShadowedString(8.0, YOffset, StringBuilder.ToView(), FLinearColor::White);
						YOffset += LineSpacing;
						StringBuilder.Reset();

						const double FrameLineX = 8.0 + FMath::FloorToDouble(Instance.Frame) * (TileWidth + 1.0) + FMath::Frac(Instance.Frame) * TileWidth;
						Canvas.DrawLine(FVector2D(FrameLineX, TileYOffset - 1.0), FVector2D(FrameLineX, TileYOffset + TileHeight + 1.0), FLinearColor::Blue);
					}
				}
			});
		}

		class FSparseVolumeTextureStreamingViewModeCompositor final : public IRenderTargetViewModeCompositor
		{
		public:
			virtual bool AddRequests(FSceneRenderer& Renderer) override
			{
				if (GSVTStreamingShowDebugInfo == 0)
				{
					return false;
				}

				ViewRequests.SetNum(Renderer.Views.Num());
				for (int32 ViewIndex = 0; ViewIndex < Renderer.Views.Num(); ++ViewIndex)
				{
					ViewRequests[ViewIndex] = AddViewRequest(Renderer, ViewIndex, Endpoint);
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
				if (const FSparseVolumeTextureStreamingResponseData* Data = Response ? Response->Data.GetPtr<FSparseVolumeTextureStreamingResponseData>() : nullptr)
				{
					AddDebugInfoPass(GraphBuilder, Renderer.Views[ViewIndex], Output, *Data);
				}
			}

		private:
			/** Per view. */
			TArray<TSharedPtr<const Requests::FRequest>, TInlineAllocator<1>> ViewRequests;
		};
	}

	TUniquePtr<IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return MakeUnique<FSparseVolumeTextureStreamingViewModeCompositor>();
	}
}

#else // UE_WITH_RENDER_VISUALIZATION

namespace UE::Renderer::SparseVolumeTextureStreaming::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor()
	{
		return nullptr;
	}
}

#endif // UE_WITH_RENDER_VISUALIZATION
