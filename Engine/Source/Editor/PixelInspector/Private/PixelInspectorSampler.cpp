// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PixelInspectorSampler.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"

#include "PixelInspectorResult.h"
#include "PixelInspectorView.h"

#include "Editor.h"
#include "EditorViewportClient.h"
#include "SceneViewExtension.h"
#include "SceneViewRenderStateAccess.h"
#include "FXRenderingUtils.h"
#include "SceneInterface.h"
#include "SceneUtils.h"
#include "UnrealClient.h"
#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "RHISurfaceDataConversion.h"
#include "RenderUtils.h"
#include "SubstrateMaterialSampling.h"
#include "Math/Float16Color.h"

#include <atomic>

namespace PixelInspector
{
static constexpr int32 MaxBatchSize = 256;

/** Half-width of the final-color context grid shown by the panel and returned to scripting. */
static constexpr int32 ContextRadius = FinalColorContextGridSize / 2;
static constexpr int32 ContextCenterIndex = FinalColorContextGridSize * FinalColorContextGridSize / 2;

/** Immutable request inputs and render-thread outputs, shared with the game thread through atomic publication. */
struct FPixelSampleBatch
{
	int32 ViewportId = INDEX_NONE;

	/** Viewport size at submission; a resize invalidates the result. */
	FIntPoint ViewportSize;

	/** Caller order, duplicates preserved. */
	TArray<FIntPoint> Coordinates;

	/** Readable on the game thread after bComplete is acquired. */
	TArray<FPixelInspectorSample> Samples;
	FString Error;

	/** Game-thread cancellation; prevents capture or decoding while pending GPU copies drain. */
	std::atomic<bool> bCanceled{false};

	/** Set when this batch owns the readbacks and can receive a frame. */
	std::atomic<bool> bReadyForCapture{false};

	/** Used to explain timeouts. */
	std::atomic<bool> bViewRendered{false};
	std::atomic<bool> bCaptureStarted{false};

	/** Publishes Samples and Error after the readbacks finish. */
	std::atomic<bool> bComplete{false};
};

FEditorViewportClient* FindViewport(int32 Id)
{
	if (GEditor)
	{
		// Match the request's view key against the current editor viewports.
		for (FEditorViewportClient* Client : GEditor->GetAllViewportClients())
		{
			FSceneViewStateInterface* ViewState = Client->Viewport ? Client->ViewState.GetForWorld(Client->GetWorld()) : nullptr;

			if (ViewState && static_cast<int32>(ViewState->GetViewKey()) == Id)
			{
				return Client;
			}
		}
	}

	return nullptr;
}

/** Keep in sync with the deferred IsPostProcessingEnabled path, where after-pass callbacks are registered. */
static bool HasCapturePass(const FEngineShowFlags& Flags)
{
	return Flags.As<FPostProcessShowFlags>().PostProcessing
		&& !Flags.As<FVisualizeShowFlags>().VisualizeDistanceFieldAO
		&& !Flags.As<FVisualizeShowFlags>().VisualizeShadingModels
		&& !Flags.As<FVisualizeShowFlags>().VisualizeVolumetricCloudConservativeDensity
		&& !Flags.As<FViewModeShowFlags>().ShaderComplexity
		&& !Flags.As<FVisualizeShowFlags>().VisualizeDOF;
}

static const TCHAR* UnsupportedCaptureError =
	TEXT("Pixel Inspector requires deferred rendering with full post-processing; minimal post-processing and depth-of-field visualization are unsupported.");

bool CanSampleViewport(const FEditorViewportClient& Client)
{
	return HasCapturePass(Client.EngineShowFlags)
		&& Client.GetScene()
		&& Client.GetScene()->GetShadingPath() == EShadingPath::Deferred;
}

/** 8-bit UNorm formats whose bytes must be reinterpreted rather than sRGB-decoded when they hold material data. */
static bool IsUNorm8Format(EPixelFormat Format)
{
	return Format == PF_B8G8R8A8 || Format == PF_R8G8B8A8;
}

BEGIN_SHADER_PARAMETER_STRUCT(FPixelInspectorCopyPassParameters, )
	RDG_TEXTURE_ACCESS(Texture, ERHIAccess::CopySrc)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FPixelInspectorPackPassParameters, )
	RDG_TEXTURE_ACCESS(Source, ERHIAccess::CopySrc)
	RDG_TEXTURE_ACCESS(Packed, ERHIAccess::CopyDest)
END_SHADER_PARAMETER_STRUCT()

/** AddEnqueueCopyPass, except the pass shares ownership of the readback so releasing the sampler is always safe. */
static void AddSharedReadbackCopyPass(
	FRDGBuilder& Graph,
	TSharedPtr<FRHIGPUTextureReadback> Readback,
	FRDGTextureRef Texture,
	FResolveRect Rect)
{
	FPixelInspectorCopyPassParameters* Parameters = Graph.AllocParameters<FPixelInspectorCopyPassParameters>();
	Parameters->Texture = Texture;

	Graph.AddPass(RDG_EVENT_NAME("PixelInspectorCopy(%s)", Texture->Name), Parameters, ERDGPassFlags::Readback,
		[Readback = MoveTemp(Readback), Texture, Rect](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			Readback->EnqueueCopy(RHICmdList, Texture->GetRHI(), Rect);
		});
}

BEGIN_SHADER_PARAMETER_STRUCT(FPixelInspectorBufferCopyPassParameters, )
	RDG_BUFFER_ACCESS(Buffer, ERHIAccess::CopySrc)
END_SHADER_PARAMETER_STRUCT()

/** Buffer variant of AddSharedReadbackCopyPass. */
static void AddSharedReadbackCopyPass(
	FRDGBuilder& Graph,
	TSharedPtr<FRHIGPUBufferReadback> Readback,
	FRDGBufferRef Buffer)
{
	FPixelInspectorBufferCopyPassParameters* Parameters = Graph.AllocParameters<FPixelInspectorBufferCopyPassParameters>();
	Parameters->Buffer = Buffer;

	Graph.AddPass(RDG_EVENT_NAME("PixelInspectorCopy(%s)", Buffer->Name), Parameters, ERDGPassFlags::Readback,
		[Readback = MoveTemp(Readback), Buffer](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			Readback->EnqueueCopy(RHICmdList, Buffer->GetRHI(), Buffer->Desc.GetSize());
		});
}

/** Render-thread-owned readbacks, independent of scene request pointers and Slate widget ownership. */
class FPixelSamplerExtension : public FSceneViewExtensionBase
{
public:
	FPixelSamplerExtension(const FAutoRegister& AutoRegister)
		: FSceneViewExtensionBase(AutoRegister)
	{
	}

	/** Whether render-thread capture or readback work still needs game-thread polling. */
	std::atomic<bool> bHasWork{false};

	/** Queue replacement work, draining any canceled batch before reusing its resources. */
	void Queue(TSharedPtr<FPixelSampleBatch> InBatch)
	{
		check(IsInRenderingThread());

		QueuedBatch = MoveTemp(InBatch);
		bHasWork.store(true);

		// Advance the queued batch if the previous readbacks have finished.
		Poll();
	}

	/** Retire ready readbacks and prepare the queued batch without waiting for the GPU. */
	void Poll()
	{
		check(IsInRenderingThread());

		if (ActiveBatch && (bFinalCaptured || ActiveBatch->bCanceled.load()))
		{
			// The copies record their fences in RDG async execute tasks; polling a fence before those finish races the recording.
			if (!FRDGBuilder::GetAsyncExecuteTask().IsCompleted())
			{
				return;
			}

			// All GPU copies must finish before any readback can be reused.
			for (FChannel& Channel : Channels)
			{
				if (Channel.bCopyQueued && !Channel.Readback->IsReady())
				{
					return;
				}
			}
			if (bSubstrateCopyQueued && !SubstrateReadback->IsReady())
			{
				return;
			}

			// Canceled and failed batches skip decoding once their copies have drained.
			if (!ActiveBatch->bCanceled.load() && ActiveBatch->Error.IsEmpty())
			{
				Decode();
			}

			// Publish the results before releasing the active batch.
			ActiveBatch->bComplete.store(true, std::memory_order_release);
			ActiveBatch.Reset();
		}

		// Give the next batch exclusive use of the reusable readbacks.
		if (!ActiveBatch && QueuedBatch)
		{
			ActiveBatch = MoveTemp(QueuedBatch);
			bFinalCaptured = false;

			// Clear prior copy state before accepting a new frame.
			for (FChannel& Channel : Channels)
			{
				Channel.bCopyQueued = false;
				Channel.ViewRect = FIntRect(0, 0, 0, 0);
			}
			bSubstrateCopyQueued = false;

			ActiveBatch->bReadyForCapture.store(true, std::memory_order_release);
		}

		bHasWork.store(ActiveBatch.IsValid() || QueuedBatch.IsValid());
	}

	/** Drain and release GPU resources during exit, before rendering and the RHI shut down. */
	void Shutdown(FRHICommandListImmediate& RHICmdList)
	{
		check(IsInRenderingThread());

		RHICmdList.SubmitAndBlockUntilGPUIdle();
		ReleaseResources();
	}

	/** Drop this extension's readback references; copy passes still in flight hold their own. */
	void ReleaseResources()
	{
		check(IsInRenderingThread());

		ActiveBatch.Reset();
		QueuedBatch.Reset();

		for (FChannel& Channel : Channels)
		{
			Channel.Readback.Reset();
		}
		SubstrateReadback.Reset();

		bHasWork.store(false);
	}

	virtual void PreRenderView_RenderThread(FRDGBuilder& Graph, FSceneView& View) override
	{
		// Track whether either batch's view renders, even with minimal post-processing.
		for (const TSharedPtr<FPixelSampleBatch>& Request : { ActiveBatch, QueuedBatch })
		{
			if (Request && !Request->bCanceled.load()
				&& View.State && static_cast<int32>(View.State->GetViewKey()) == Request->ViewportId)
			{
				Request->bViewRendered.store(true);
			}
		}

		if (ActiveBatch && !bFinalCaptured && !ActiveBatch->bCanceled.load()
			&& View.State && static_cast<int32>(View.State->GetViewKey()) == ActiveBatch->ViewportId
			&& !HasCapturePass(View.Family->EngineShowFlags))
		{
			// Recheck the actual rendered flags in case the configuration changed after Start.
			ActiveBatch->Error = UnsupportedCaptureError;
			bFinalCaptured = true;
		}
	}

	virtual void SubscribeToPostProcessingPass(
		EPostProcessingPass Pass,
		const FSceneView& View,
		FAfterPassCallbackDelegateArray& Callbacks,
		bool bEnabled) override
	{
		if (!ActiveBatch || ActiveBatch->bCanceled.load()
			|| !View.State || static_cast<int32>(View.State->GetViewKey()) != ActiveBatch->ViewportId)
		{
			return;
		}

		// Capture after tonemapping, AA and after-tonemap materials, before overlays and upscaling.
		// This callback also runs when DOF visualization is disabled.
		// SceneColorBeforeTonemap carries the same input consumed by the tonemapper.
		if (Pass == EPostProcessingPass::VisualizeDepthOfField && !bFinalCaptured)
		{
			Callbacks.Add(FAfterPassCallbackDelegate::CreateRaw(this, &FPixelSamplerExtension::CaptureFinal));
		}
	}

private:
	enum class EChannel : uint8
	{
		Final,
		Scene,
		HDR,
		GBufferA,
		GBufferB,
		GBufferC,
		GBufferD,
		Count
	};

	/** One fixed-size reusable staging allocation and the source view rectangle for this batch. */
	struct FChannel
	{
		/** Shared with the copy pass that fills it, which can execute after this extension is released. */
		TSharedPtr<FRHIGPUTextureReadback> Readback;
		EPixelFormat Format = PF_Unknown;

		/** Recreate the readback when the source format changes. */
		EPixelFormat ReadbackFormat = PF_Unknown;

		FIntRect ViewRect = FIntRect(0, 0, 0, 0);
		bool bCopyQueued = false;

		/** Valid only while Decode holds the readback lock. */
		uint8* MappedData = nullptr;
		int32 RowPitchInPixels = 0;
	};

	FChannel Channels[static_cast<int32>(EChannel::Count)];

	/** Substrate samples, one per coordinate; shared with the copy pass like channel readbacks. */
	TSharedPtr<FRHIGPUBufferReadback> SubstrateReadback;
	bool bSubstrateCopyQueued = false;

	/** Valid only while Decode holds the readback lock. */
	const Substrate::FMaterialSample* SubstrateData = nullptr;
	TSharedPtr<FPixelSampleBatch> ActiveBatch;
	TSharedPtr<FPixelSampleBatch> QueuedBatch;

	/** Viewport-space rendered rectangle; accounts for letterboxing and resolution scaling. */
	FIntRect UnscaledRect;
	uint32 FrameNumber = 0;
	float PreExposure = 1.f;
	float Gamma = 1.f;

	/** Captured with the final-color buffer and retained until this batch is decoded. */
	EDisplayOutputFormat OutputDevice = EDisplayOutputFormat::SDR_sRGB;
	EDisplayColorGamut OutputGamut = EDisplayColorGamut::sRGB_D65;

	/** Whether GBuffer C alpha encodes indirect irradiance rather than material ambient occlusion. */
	bool bStaticLighting = false;
	bool bFinalCaptured = false;

	FChannel& GetChannel(EChannel Channel)
	{
		return Channels[static_cast<int32>(Channel)];
	}

	const FChannel& GetChannel(EChannel Channel) const
	{
		return Channels[static_cast<int32>(Channel)];
	}

	/** Map a viewport pixel center into a source view rectangle, accounting for letterbox offsets and scaling. */
	FIntPoint MapViewportPixelToTexture(FIntPoint Pixel, const FIntRect& Rect) const
	{
		// Normalize the pixel center within the rendered area, excluding letterbox bars.
		const FVector2D UV = (FVector2D(Pixel - UnscaledRect.Min) + FVector2D(0.5, 0.5)) / FVector2D(UnscaledRect.Size());

		return Rect.Min + FIntPoint(FMath::FloorToInt(UV.X * Rect.Width()), FMath::FloorToInt(UV.Y * Rect.Height()));
	}

	/** Pack only requested pixels (and final-color context) before readback, including from array slices. */
	void PackAndQueueReadback(
		FRDGBuilder& Graph,
		EChannel ChannelId,
		FRDGTextureRef SourceTexture,
		const FIntRect& SourceViewRect,
		uint32 SourceSlice = 0)
	{
		// Reject sources that cannot be copied as a valid 2D region.
		if (!SourceTexture || SourceTexture->Desc.NumSamples != 1
			|| (SourceTexture->Desc.Dimension != ETextureDimension::Texture2D
				&& SourceTexture->Desc.Dimension != ETextureDimension::Texture2DArray)
			|| SourceSlice >= SourceTexture->Desc.ArraySize
			|| SourceViewRect.Width() <= 0 || SourceViewRect.Height() <= 0
			|| SourceViewRect.Min.X < 0 || SourceViewRect.Min.Y < 0
			|| SourceViewRect.Max.X > SourceTexture->Desc.Extent.X
			|| SourceViewRect.Max.Y > SourceTexture->Desc.Extent.Y)
		{
			return;
		}

		// The generic raw converter asserts for unsupported formats; report unavailable channels instead.
		switch (SourceTexture->Desc.Format)
		{
		case PF_B8G8R8A8:
		case PF_R8G8B8A8:
		case PF_A2B10G10R10:
		case PF_A2R10G10B10:
		case PF_FloatRGBA:
		case PF_FloatRGB:
		case PF_FloatR11G11B10:
		case PF_A32B32G32R32F:
			break;
		default:
			return;
		}

		FChannel& Channel = GetChannel(ChannelId);
		Channel.Format = SourceTexture->Desc.Format;
		Channel.ViewRect = SourceViewRect;

		// Each sample has a fixed tile: a context grid for final color, or one pixel for other channels.
		const int32 Radius = ChannelId == EChannel::Final ? ContextRadius : 0;
		const int32 TileSize = 2 * Radius + 1;

		// Fixed dimensions keep staging small and reusable, even for scattered samples.
		const FIntPoint PackedExtent(MaxBatchSize * TileSize, TileSize);
		TArray<FRHICopyTextureInfo> CopyRegions;
		CopyRegions.Reserve(ActiveBatch->Coordinates.Num());

		// Assign each in-view sample its own tile, preserving request order and duplicates.
		for (int32 SampleIndex = 0; SampleIndex < ActiveBatch->Coordinates.Num(); ++SampleIndex)
		{
			const FIntPoint Pixel = ActiveBatch->Coordinates[SampleIndex];

			if (!UnscaledRect.Contains(Pixel))
			{
				continue;
			}

			const FIntPoint Center = MapViewportPixelToTexture(Pixel, SourceViewRect);
			const FIntPoint TileMin = Center - FIntPoint(Radius, Radius);
			FIntRect SourceCopyRect(TileMin, TileMin + FIntPoint(TileSize, TileSize));
			SourceCopyRect.Clip(SourceViewRect);

			FRHICopyTextureInfo& CopyInfo = CopyRegions.AddDefaulted_GetRef();
			CopyInfo.SourceSliceIndex = SourceSlice;
			CopyInfo.SourcePosition = FIntVector(SourceCopyRect.Min.X, SourceCopyRect.Min.Y, 0);

			// Keep the sample at the tile center when clipping at a view edge.
			const FIntPoint PackedMin = FIntPoint(SampleIndex * TileSize, 0) + SourceCopyRect.Min - TileMin;
			CopyInfo.DestPosition = FIntVector(PackedMin.X, PackedMin.Y, 0);
			CopyInfo.Size = FIntVector(SourceCopyRect.Width(), SourceCopyRect.Height(), 1);
		}

		// A batch containing only letterbox pixels needs no GPU copies.
		if (CopyRegions.IsEmpty())
		{
			return;
		}

		// Gather the sample tiles into one texture on the GPU.
		const FRDGTextureRef PackedTexture = Graph.CreateTexture(
			FRDGTextureDesc::Create2D(PackedExtent, Channel.Format, FClearValueBinding::None, TexCreate_ShaderResource),
			TEXT("PixelInspectorPacked"));

		FPixelInspectorPackPassParameters* Parameters = Graph.AllocParameters<FPixelInspectorPackPassParameters>();
		Parameters->Source = SourceTexture;
		Parameters->Packed = PackedTexture;

		Graph.AddPass(RDG_EVENT_NAME("PixelInspectorPack(%s)", SourceTexture->Name), Parameters, ERDGPassFlags::Copy,
			[SourceTexture, PackedTexture, CopyRegions = MoveTemp(CopyRegions)](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				for (const FRHICopyTextureInfo& CopyInfo : CopyRegions)
				{
					RHICmdList.CopyTexture(SourceTexture->GetRHI(), PackedTexture->GetRHI(), CopyInfo);
				}
			});

		// Read back the packed texture in a single copy.
		if (!Channel.Readback || Channel.ReadbackFormat != Channel.Format)
		{
			Channel.Readback = MakeShared<FRHIGPUTextureReadback>(TEXT("PixelInspectorBatch"));
			Channel.ReadbackFormat = Channel.Format;
		}

		Channel.Readback->ResetReady();
		AddSharedReadbackCopyPass(Graph, Channel.Readback, PackedTexture, FResolveRect(0, 0, PackedExtent.X, PackedExtent.Y));
		Channel.bCopyQueued = true;
	}

	void PackAndQueueReadback(FRDGBuilder& Graph, EChannel ChannelId, const FScreenPassTextureSlice& Slice)
	{
		if (Slice.IsValid())
		{
			PackAndQueueReadback(Graph, ChannelId, Slice.TextureSRV->Desc.Texture, Slice.ViewRect, Slice.TextureSRV->Desc.FirstArraySlice);
		}
	}

	void CaptureSubstrate(FRDGBuilder& Graph, const FSceneView& View,
		TRDGUniformBufferRef<FSceneTextureUniformParameters> SceneTextures, const FIntRect& ViewRect)
	{
		TArray<FIntPoint> Coordinates;
		for (FIntPoint Pixel : ActiveBatch->Coordinates)
		{
			// Invalid samples still get an initialized output slot, preserving batch order.
			Coordinates.Add(UnscaledRect.Contains(Pixel) ? MapViewportPixelToTexture(Pixel, ViewRect) : FIntPoint(-1, -1));
		}

		FRDGBufferRef Output = Substrate::AddMaterialSamplePass(Graph, View, SceneTextures, Coordinates);
		if (!Output)
		{
			return;
		}

		if (!SubstrateReadback)
		{
			SubstrateReadback = MakeShared<FRHIGPUBufferReadback>(TEXT("PixelInspectorSubstrate"));
		}
		SubstrateReadback->ResetReady();
		AddSharedReadbackCopyPass(Graph, SubstrateReadback, Output);
		bSubstrateCopyQueued = true;
	}

	/** Capture all channels and frame metadata in one render-thread callback, returning the unchanged scene color. */
	FScreenPassTexture CaptureFinal(FRDGBuilder& Graph, const FSceneView& View, const FPostProcessMaterialInputs& Inputs)
	{
		if (!ActiveBatch || bFinalCaptured || ActiveBatch->bCanceled.load())
		{
			return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
		}

		bFinalCaptured = true;
		ActiveBatch->bCaptureStarted.store(true);

		// Keep the frame's view and exposure settings with its captured buffers.
		UnscaledRect = View.UnscaledViewRect;
		FrameNumber = View.Family->FrameNumber;
		PreExposure = UE::SceneViewRenderStateAccess::GetPreExposure(View);
		bStaticLighting = IsStaticLightingAllowed();

		// Capture final color and the surrounding context grid for each sample.
		PackAndQueueReadback(Graph, EChannel::Final, Inputs.GetInput(EPostProcessMaterialInput::SceneColor));
		const EPixelFormat FinalFormat = GetChannel(EChannel::Final).Format;

		// Match the gamma-only fallback in IsPostProcessingEnabled and DoShowFlagsForceTonemapperGammaOnly.
		const FEngineShowFlags& ShowFlags = View.Family->EngineShowFlags;
		const bool bPostProcessingEnabled = (GetFeatureLevelShadingPath(View.GetFeatureLevel()) == EShadingPath::Deferred)
			? ShowFlags.As<FPostProcessShowFlags>().PostProcessing &&
				!ShowFlags.As<FVisualizeShowFlags>().VisualizeDistanceFieldAO &&
				!ShowFlags.As<FVisualizeShowFlags>().VisualizeShadingModels &&
				!ShowFlags.As<FVisualizeShowFlags>().VisualizeVolumetricCloudConservativeDensity &&
				!ShowFlags.As<FViewModeShowFlags>().ShaderComplexity
			: ShowFlags.As<FPostProcessShowFlags>().PostProcessing && !ShowFlags.As<FViewModeShowFlags>().ShaderComplexity && IsMobileHDR();
		const bool bGammaOnly = !bPostProcessingEnabled || !ShowFlags.As<FPostProcessShowFlags>().Tonemapper;
		OutputDevice = bGammaOnly ? EDisplayOutputFormat::SDR_sRGB : View.Family->RenderTarget->GetDisplayOutputFormat();
		OutputGamut = View.Family->RenderTarget->GetDisplayColorGamut();

		// The raw surface converter already linearizes 8-bit SDR. HDR must reach DecodeFinalColor encoded.
		Gamma = IsUNorm8Format(FinalFormat) ? 1.f : View.Family->RenderTarget->GetDisplayGamma();

		// Capture the same scene-color slice that the tonemapper consumed.
		PackAndQueueReadback(Graph, EChannel::HDR, Inputs.SceneColorBeforeTonemap);

		const TRDGUniformBufferRef<FSceneTextureUniformParameters> Uniform = Inputs.SceneTextures.SceneTextures.GetUniformBuffer();

		// Scene textures provide color before post-processing and optional material data.
		if (Uniform)
		{
			const TRDGParameterStruct<FSceneTextureUniformParameters>& Textures = Uniform->GetParameters();
			const FIntRect ViewRect = UE::FXRenderingUtils::GetRawViewRectUnsafe(View);
			PackAndQueueReadback(Graph, EChannel::Scene, Textures->SceneColorTexture, ViewRect);

			// Exclude material overrides from view modes. Colors remain available.
			// AO overrides and debug color/roughness ranges are not checked here.
			const bool bOriginalMaterials = ShowFlags.As<FPrimitiveShowFlags>().Materials && ShowFlags.As<FLightingShowFlags>().Lighting && !ShowFlags.As<FLightingShowFlags>().PathTracing
				&& !ShowFlags.As<FPrimitiveShowFlags>().Wireframe && !View.Family->UseDebugViewPS()
				&& View.DiffuseOverrideParameter == FVector4f(0, 0, 0, 1)
				&& View.SpecularOverrideParameter == FVector4f(0, 0, 0, 1)
				&& View.NormalOverrideParameter == FVector4f(0, 0, 0, 1)
				&& View.RoughnessOverrideParameter == FVector2f(0, 1);

			// The renderer skips views without adaptive Substrate material data.
			if (bOriginalMaterials && Substrate::IsSubstrateEnabled())
			{
				CaptureSubstrate(Graph, View, Uniform, ViewRect);
			}

			if (bOriginalMaterials
				&& (!Substrate::IsSubstrateEnabled() || Substrate::IsSubstrateBlendableGBufferEnabled(View.GetShaderPlatform())))
			{
				const FRDGTextureRef GBuffers[] =
				{
					Textures->GBufferATexture,
					Textures->GBufferBTexture,
					Textures->GBufferCTexture,
					Textures->GBufferDTexture
				};
				const EChannel GBufferChannels[] =
				{
					EChannel::GBufferA,
					EChannel::GBufferB,
					EChannel::GBufferC,
					EChannel::GBufferD
				};

				// Pack each available GBuffer into its corresponding readback channel.
				for (int32 Index = 0; Index < UE_ARRAY_COUNT(GBuffers); ++Index)
				{
					// Scene uniform parameters use 1x1 fallback textures when a buffer is unavailable.
					if (GBuffers[Index] && Textures->SceneColorTexture
						&& GBuffers[Index]->Desc.Extent == Textures->SceneColorTexture->Desc.Extent)
					{
						PackAndQueueReadback(Graph, GBufferChannels[Index], GBuffers[Index], ViewRect);
					}
				}
			}
		}

		return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
	}

	/** Decode one packed pixel; callers only read cells copied from inside the rendered view. */
	bool ReadPackedPixel(EChannel ChannelId, FIntPoint PackedPosition, FLinearColor& OutColor, bool bLinearize = true) const
	{
		const FChannel& Channel = GetChannel(ChannelId);

		if (!Channel.MappedData)
		{
			return false;
		}

		// Use the readback's row stride, which can include padding.
		const uint32 BytesPerPixel = GPixelFormats[Channel.Format].BlockBytes;
		uint8* Pixel = Channel.MappedData + (PackedPosition.Y * Channel.RowPitchInPixels + PackedPosition.X) * BytesPerPixel;

		// Material data and HDR output are encoded values, not sRGB colors.
		if (!bLinearize && IsUNorm8Format(Channel.Format))
		{
			const FColor Raw = Channel.Format == PF_B8G8R8A8
				? *reinterpret_cast<const FColor*>(Pixel)
				: FColor(Pixel[0], Pixel[1], Pixel[2], Pixel[3]);
			OutColor = Raw.ReinterpretAsLinear();

			return true;
		}

		return ConvertRAWSurfaceDataToFLinearColor(Channel.Format, 1, 1, Pixel, BytesPerPixel, &OutColor, FReadSurfaceDataFlags(RCM_MinMax));
	}

	/** Lock ready readbacks, build ordered snapshots with validity flags, then unlock every mapped channel. */
	void Decode()
	{
		// Map the completed copies so every sample can read from the same buffers.
		for (FChannel& Channel : Channels)
		{
			if (Channel.bCopyQueued)
			{
				Channel.MappedData = static_cast<uint8*>(Channel.Readback->Lock(Channel.RowPitchInPixels));
			}
		}
		if (bSubstrateCopyQueued)
		{
			SubstrateData = static_cast<const Substrate::FMaterialSample*>(
				SubstrateReadback->Lock(ActiveBatch->Coordinates.Num() * sizeof(Substrate::FMaterialSample)));
		}

		const FChannel& Final = GetChannel(EChannel::Final);
		const bool bFinalOutputIsHDR = OutputDevice == EDisplayOutputFormat::HDR_ST2084
			|| OutputDevice == EDisplayOutputFormat::HDR_ACES_2000nit_ST2084_DEPRECATED
			|| OutputDevice == EDisplayOutputFormat::HDR_scRGB
			|| OutputDevice == EDisplayOutputFormat::HDR_ACES_2000nit_ScRGB_DEPRECATED;
		const FChannel& HDR = GetChannel(EChannel::HDR);
		const EChannel GBufferChannels[] =
		{
			EChannel::GBufferA,
			EChannel::GBufferB,
			EChannel::GBufferC,
			EChannel::GBufferD
		};

		// Build one result per requested coordinate, including duplicates and invalid pixels.
		for (int32 SampleIndex = 0; SampleIndex < ActiveBatch->Coordinates.Num(); ++SampleIndex)
		{
			const FIntPoint Pixel = ActiveBatch->Coordinates[SampleIndex];
			FPixelInspectorSample Sample;
			Sample.ViewportId = ActiveBatch->ViewportId;
			Sample.ViewportSize = ActiveBatch->ViewportSize;
			Sample.ViewRect = UnscaledRect;
			Sample.Coordinate = Pixel;
			Sample.FrameNumber = FrameNumber;
			Sample.PreExposure = PreExposure;
			Sample.FinalColorViewSize = Final.ViewRect.Size();

			if (!UnscaledRect.Contains(Pixel))
			{
				// A letterbox pixel does not invalidate the rest of the batch.
				Sample.FinalColorContext.Init(FLinearColor::Black, FinalColorContextGridSize * FinalColorContextGridSize);
				Sample.FinalColorContextValid.Init(false, FinalColorContextGridSize * FinalColorContextGridSize);
				ActiveBatch->Samples.Add(MoveTemp(Sample));

				continue;
			}

			// In-view samples require all three color buffers; material buffers are optional.
			if (!Final.bCopyQueued || !GetChannel(EChannel::Scene).bCopyQueued || !HDR.bCopyQueued)
			{
				ActiveBatch->Error = TEXT("Pixel Inspector could not copy all color buffers for this renderer configuration.");
				break;
			}

			PixelInspectorResult Decoded;
			Decoded.PreExposure = PreExposure;
			Decoded.OneOverPreExposure = PreExposure > 0.f ? 1.f / PreExposure : 1.f;

			TArray<FLinearColor> Colors;
			const FIntPoint Center = MapViewportPixelToTexture(Pixel, Final.ViewRect);
			bool bColorValid = true;

			// Rebuild the context grid, leaving cells outside the view invalid and unread.
			for (int32 Y = -ContextRadius; Y <= ContextRadius; ++Y)
			{
				for (int32 X = -ContextRadius; X <= ContextRadius; ++X)
				{
					const FIntPoint Position = Center + FIntPoint(X, Y);
					const bool bInside = Final.ViewRect.Contains(Position);
					FLinearColor Color = FLinearColor::Black;
					const FIntPoint PackedPosition(
						SampleIndex * FinalColorContextGridSize + X + ContextRadius,
						Y + ContextRadius);

					bColorValid &= !bInside || ReadPackedPixel(EChannel::Final, PackedPosition, Color, !bFinalOutputIsHDR);
					Colors.Add(Color);
					Sample.FinalColorContextValid.Add(bInside);
				}
			}

			// Use this frame's output settings to decode final color.
			Decoded.DecodeFinalColor(
				Colors,
				Gamma,
				EnumHasAnyFlags(GetPixelFormatValidChannels(Final.Format), EPixelFormatChannelFlags::A),
				OutputDevice,
				OutputGamut);

			Sample.FinalColorContext = MoveTemp(Decoded.FinalColor);
			Sample.FinalColor = Sample.FinalColorContext[ContextCenterIndex];

			// Other color channels store one pixel per sample, without a context grid.
			FLinearColor SceneColor;
			FLinearColor PreTonemapColor;
			bColorValid &= ReadPackedPixel(EChannel::Scene, FIntPoint(SampleIndex, 0), SceneColor);
			bColorValid &= ReadPackedPixel(EChannel::HDR, FIntPoint(SampleIndex, 0), PreTonemapColor);

			if (!bColorValid)
			{
				ActiveBatch->Error = TEXT("Pixel Inspector could not read all color buffers for this renderer configuration.");
				break;
			}

			// Decode the scene colors and pre-tonemap luminance using the existing inspector decoder.
			Colors = { SceneColor };
			Decoded.DecodeSceneColorBeforePostProcessing(Colors);

			Colors = { PreTonemapColor };
			Decoded.DecodeSceneColorBeforeToneMap(Colors, EnumHasAnyFlags(GetPixelFormatValidChannels(HDR.Format), EPixelFormatChannelFlags::A));

			Sample.SceneColorBeforePostProcessing = Decoded.SceneColorBeforePostProcessing;
			Sample.SceneColorBeforeTonemap = Decoded.SceneColorBeforeTonemap;
			Sample.LuminanceBeforeTonemap = Decoded.LuminanceBeforeTonemap;

			if (SubstrateData && SubstrateData[SampleIndex].NormalAndClosureCount.W > 0.f)
			{
				const Substrate::FMaterialSample& SubstrateSample = SubstrateData[SampleIndex];
				Sample.Substrate.bIsValid = true;
				Sample.Substrate.ClosureCount = FMath::RoundToInt(SubstrateSample.NormalAndClosureCount.W);
				Sample.Substrate.Normal = FVector(FVector3f(SubstrateSample.NormalAndClosureCount));
				Sample.Substrate.DiffuseColor = FLinearColor(FVector3f(SubstrateSample.DiffuseAndRoughness));
				Sample.Substrate.SpecularColor = FLinearColor(FVector3f(SubstrateSample.SpecularAndAmbientOcclusion));
				Sample.Substrate.Roughness = SubstrateSample.DiffuseAndRoughness.W;
				Sample.Substrate.AmbientOcclusion = SubstrateSample.SpecularAndAmbientOcclusion.W;
			}

			FLinearColor Material[4] = { FLinearColor::Black, FLinearColor::Black, FLinearColor::Black, FLinearColor::Black };
			Sample.bGBufferValid = true;
			bool bGBufferDValid = false;

			// A, B and C are required for material values; D is only needed for custom data.
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(GBufferChannels); ++Index)
			{
				const bool bRead = ReadPackedPixel(GBufferChannels[Index], FIntPoint(SampleIndex, 0), Material[Index], false);

				if (Index < 3)
				{
					Sample.bGBufferValid &= bRead;
				}
				else
				{
					bGBufferDValid = bRead;
				}
			}

			// Select the existing material decoder for the captured GBuffer formats.
			if (Sample.bGBufferValid)
			{
				const EPixelFormat FormatB = GetChannel(EChannel::GBufferB).Format;
				const EPixelFormat FormatC = GetChannel(EChannel::GBufferC).Format;

				if (IsUNorm8Format(FormatB) && IsUNorm8Format(FormatC))
				{
					TArray<FLinearColor> BufferA = { Material[0] };
					TArray<FColor> BufferBCD = { Material[1].ToFColor(false), Material[2].ToFColor(false), Material[3].ToFColor(false) };
					Decoded.DecodeBufferData(BufferA, BufferBCD, bStaticLighting);
				}
				else if (FormatB == PF_FloatRGBA && FormatC == PF_FloatRGBA)
				{
					TArray<FFloat16Color> BufferA = { FFloat16Color(Material[0]) };
					TArray<FFloat16Color> BufferBCD = { FFloat16Color(Material[1]), FFloat16Color(Material[2]), FFloat16Color(Material[3]) };
					Decoded.DecodeBufferData(BufferA, BufferBCD, bStaticLighting);
				}
				else
				{
					Sample.bGBufferValid = false;
				}
			}

			// Fill material fields only when the required buffers decoded successfully.
			if (Sample.bGBufferValid)
			{
				Sample.Normal = Decoded.Normal;
				Sample.PerObjectGBufferData = Decoded.PerObjectGBufferData;
				Sample.Metallic = Decoded.Metallic;
				Sample.Specular = Decoded.Specular;
				Sample.Roughness = Decoded.Roughness;
				Sample.MaterialShadingModel = Decoded.ShadingModel;
				Sample.SelectiveOutputMask = Decoded.SelectiveOutputMask;
				Sample.BaseColor = Decoded.BaseColor;
				Sample.IndirectIrradiance = Decoded.IndirectIrradiance;
				Sample.AmbientOcclusion = Decoded.AmbientOcclusion;

				// The legacy Eye decoder does not match the current shader layout.
				Sample.bCustomDataValid = bGBufferDValid
					&& (Decoded.ShadingModel == MSM_Subsurface
						|| Decoded.ShadingModel == MSM_PreintegratedSkin
						|| Decoded.ShadingModel == MSM_TwoSidedFoliage
						|| Decoded.ShadingModel == MSM_SubsurfaceProfile
						|| Decoded.ShadingModel == MSM_ClearCoat
						|| Decoded.ShadingModel == MSM_Hair
						|| Decoded.ShadingModel == MSM_Cloth);

				if (Sample.bCustomDataValid)
				{
					Sample.SubSurfaceColor = Decoded.SubSurfaceColor;
					Sample.SubsurfaceProfile = Decoded.ShadingModel == MSM_SubsurfaceProfile ? Decoded.SubsurfaceProfile : FVector::ZeroVector;
					Sample.Opacity = Decoded.Opacity;
					Sample.ClearCoat = Decoded.ClearCoat;
					Sample.ClearCoatRoughness = Decoded.ClearCoatRoughness;
					Sample.WorldNormal = Decoded.WorldNormal;
					Sample.BackLit = Decoded.BackLit;
					Sample.Cloth = Decoded.Cloth;
				}
			}

			Sample.bIsValid = true;
			ActiveBatch->Samples.Add(MoveTemp(Sample));
		}

		// Unlock every mapped channel, including when decoding stopped on an error.
		for (FChannel& Channel : Channels)
		{
			if (Channel.MappedData)
			{
				Channel.Readback->Unlock();
			}

			Channel.MappedData = nullptr;
		}
		if (SubstrateData)
		{
			SubstrateReadback->Unlock();
			SubstrateData = nullptr;
		}
	}
};
} // namespace PixelInspector

namespace PixelInspector
{
/** Release a retired client's staging resources synchronously; only valid during engine shutdown. */
static void ReleaseSamplerAtExit(TSharedPtr<FPixelSamplerExtension> Extension)
{
	ENQUEUE_RENDER_COMMAND(ShutdownPixelSampler)(
		[KeepAlive = MoveTemp(Extension)](FRHICommandListImmediate& RHICmdList)
		{
			KeepAlive->Shutdown(RHICmdList);
		});

	// Finish render-thread cleanup before the renderer shuts down.
	FlushRenderingCommands();
}

FPixelSampler::~FPixelSampler()
{
	Cancel();

	if (!Extension)
	{
		return;
	}

	if (IsEngineExitRequested())
	{
		ReleaseSamplerAtExit(MoveTemp(Extension));
		return;
	}

	// Copy passes share ownership of their readbacks, so releasing here cannot free a readback that parallel RDG
	// execution or RHI submission still uses. Release on the render thread, after any queued polls.
	ENQUEUE_RENDER_COMMAND(ReleasePixelSampler)(
		[KeepAlive = MoveTemp(Extension)](FRHICommandListImmediate&)
		{
			KeepAlive->ReleaseResources();
		});
}

FString FPixelSampler::Start(int32 ViewportId, const TArray<FIntPoint>& Coordinates, bool bRenderIfNeeded)
{
	check(IsInGameThread());

	if (IsSampling())
	{
		return TEXT("A Pixel Inspector sample is already pending. Await it or cancel sampling first.");
	}

	FEditorViewportClient* Target = FindViewport(ViewportId);

	if (!Target)
	{
		return TEXT("Viewport not found. The viewport may have closed or changed worlds.");
	}

	if (Coordinates.IsEmpty() || Coordinates.Num() > MaxBatchSize)
	{
		return FString::Printf(TEXT("Supply between 1 and %d pixel coordinates."), MaxBatchSize);
	}

	const FIntPoint Size = Target->Viewport->GetSizeXY();

	// Validate viewport bounds now; letterbox pixels are handled when the frame is captured.
	for (FIntPoint Pixel : Coordinates)
	{
		if (Pixel.X < 0 || Pixel.Y < 0 || Pixel.X >= Size.X || Pixel.Y >= Size.Y)
		{
			return TEXT("Pixel coordinate is outside the viewport.");
		}
	}

	if (!CanSampleViewport(*Target))
	{
		return UnsupportedCaptureError;
	}

	if (!Target->IsRealtime() && !bRenderIfNeeded)
	{
		return TEXT("Viewport is paused and a one-time draw was not requested.");
	}

	if (!Extension)
	{
		Extension = FSceneViewExtensions::NewExtension<FPixelSamplerExtension>();
	}

	// Snapshot the request before handing it to the render thread.
	Batch = MakeShared<FPixelSampleBatch>();
	Batch->ViewportId = ViewportId;
	Batch->ViewportSize = Size;
	Batch->Coordinates = Coordinates;

	StartTime = FPlatformTime::Seconds();
	bDrawIfNeeded = bRenderIfNeeded;
	bDrawIssued = false;

	// Queue capture work while keeping the extension and batch alive.
	ENQUEUE_RENDER_COMMAND(QueuePixelBatch)(
		[KeepAlive = Extension, Request = Batch](FRHICommandListImmediate&)
		{
			KeepAlive->Queue(Request);
		});

	return FString();
}

void FPixelSampler::Cancel()
{
	check(IsInGameThread());

	if (Batch)
	{
		// Stop producing results; the render thread still drains any pending GPU copies.
		Batch->bCanceled.store(true);
		Batch.Reset();
	}
}

bool FPixelSampler::NeedsPolling() const
{
	// Canceled batches may still have GPU work to finish.
	return Extension && (Batch || Extension->bHasWork.load());
}

EPixelSampleOutcome FPixelSampler::Poll(TArray<FPixelInspectorSample>& OutSamples, FString& OutError)
{
	check(IsInGameThread());

	// Keep render-thread work progressing even after the caller cancels a batch.
	if (NeedsPolling())
	{
		ENQUEUE_RENDER_COMMAND(PollPixelBatch)(
			[KeepAlive = Extension](FRHICommandListImmediate&)
			{
				KeepAlive->Poll();
			});
	}

	if (!Batch)
	{
		return EPixelSampleOutcome::Pending;
	}

	EPixelSampleOutcome Outcome = EPixelSampleOutcome::Pending;
	FEditorViewportClient* Target = FindViewport(Batch->ViewportId);

	// Discard results if the viewport no longer matches the request.
	if (!Target)
	{
		OutError = TEXT("Inspected viewport closed before sampling completed.");
		Outcome = EPixelSampleOutcome::Stale;
	}
	else if (Target->Viewport->GetSizeXY() != Batch->ViewportSize)
	{
		OutError = TEXT("Inspected viewport resized before sampling completed.");
		Outcome = EPixelSampleOutcome::Stale;
	}
	else if (Batch->bComplete.load(std::memory_order_acquire))
	{
		// The acquire above makes the render thread's results safe to consume.
		OutError = MoveTemp(Batch->Error);
		OutSamples = MoveTemp(Batch->Samples);
		Outcome = OutError.IsEmpty() ? EPixelSampleOutcome::Completed : EPixelSampleOutcome::Failed;
	}
	else if (FPlatformTime::Seconds() - StartTime > 10.0)
	{
		// Report which stage prevented the request from completing.
		if (!Batch->bReadyForCapture.load(std::memory_order_acquire))
		{
			OutError = TEXT("Pixel Inspector timed out waiting for previous GPU readbacks to drain.");
		}
		else if (Batch->bCaptureStarted.load())
		{
			OutError = TEXT("Pixel Inspector timed out waiting for captured GPU readbacks to complete.");
		}
		else if (Batch->bViewRendered.load())
		{
			OutError = TEXT("Pixel Inspector timed out: the target view rendered but did not reach the capture point for its configuration.");
		}
		else
		{
			OutError = TEXT("Pixel Inspector timed out: the target view never rendered (it may be hidden, minimized or throttled).");
		}

		Outcome = EPixelSampleOutcome::TimedOut;
	}
	else if (bDrawIfNeeded && !bDrawIssued && !Target->IsRealtime() && Batch->bReadyForCapture.load(std::memory_order_acquire))
	{
		// Draw a paused viewport once the batch can receive the frame.
		bDrawIssued = true;
		Target->Viewport->DrawAndSubmit();
	}

	// Release the request after completion, failure or timeout.
	if (Outcome != EPixelSampleOutcome::Pending)
	{
		Cancel();
	}

	return Outcome;
}
} // namespace PixelInspector
