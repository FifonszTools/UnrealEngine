// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VirtualTextureChunkManager.h"

#include "ProfilingDebugging/CountersTrace.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "UploadingVirtualTexture.h"
#include "VT/VirtualTextureBuiltData.h"
#include "VT/VirtualTextureTranscodeCache.h"
#include "VT/VirtualTextureUploadCache.h"

#if WITH_EDITOR
#include "VirtualTextureChunkDDCCache.h"
#include "VirtualTextureChunkDDCStreaming.h"
#endif

static bool GVirtualTextureRetryFailedTileReads = true;
static FAutoConsoleVariableRef CVarVirtualTextureRetryFailedTileReads(
	TEXT("r.VT.RetryFailedTileReads"),
	GVirtualTextureRetryFailedTileReads,
	TEXT("Retry virtual texture tiles whose data failed to stream.\n")
	TEXT("When disabled, a failed tile is uploaded as an error colour and never retried."),
	ECVF_RenderThreadSafe
);

TRACE_DECLARE_FLOAT_COUNTER(VTPipelineUploadMemoryMB, TEXT("VirtualTexturing/Pipeline/UploadMemoryMB"));
TRACE_DECLARE_INT_COUNTER(VTPipelinePendingUpload, TEXT("VirtualTexturing/Pipeline/PendingUpload"));
TRACE_DECLARE_INT_COUNTER(VTPipelinePendingRelease, TEXT("VirtualTexturing/Pipeline/PendingRelease"));
TRACE_DECLARE_INT_COUNTER(VTPipelineTranscodeTasks, TEXT("VirtualTexturing/Pipeline/TranscodeTasks"));

FVirtualTextureChunkStreamingManager::FVirtualTextureChunkStreamingManager()
{
#if WITH_EDITOR
	GetVirtualTextureChunkDDCCache()->Initialize();
#endif
	BeginInitResource(&UploadCache);
}

FVirtualTextureChunkStreamingManager::~FVirtualTextureChunkStreamingManager()
{
	UploadCache.ReleaseResource(); // Must be called from rendering thread
#if WITH_EDITOR
	GetVirtualTextureChunkDDCStreamer().WaitForPendingRequests();
	GetVirtualTextureChunkDDCCache()->ShutDown();
#endif
}

void FVirtualTextureChunkStreamingManager::UpdateResourceStreaming(float DeltaTime, bool bProcessEverything /*= false*/)
{
	// It's OK to execute update if virtual texturing is disabled but we early out anyway to avoid an unnecessary render thread task.
	if (UseVirtualTexturing(GMaxRHIShaderPlatform))
	{
		FVirtualTextureChunkStreamingManager* StreamingManager = this;

		ENQUEUE_RENDER_COMMAND(UpdateVirtualTextureStreaming)(
			[StreamingManager](FRHICommandListImmediate& RHICmdList)
			{
#if WITH_EDITOR
				// Backstop for frames that gathered tile requests but never reached the flush in RequestTile.
				GetVirtualTextureChunkDDCStreamer().Flush();
				GetVirtualTextureChunkDDCCache()->UpdateRequests();
#endif // WITH_EDITOR
				StreamingManager->TranscodeCache.RetireOldTasks(RHICmdList, StreamingManager->UploadCache);
				StreamingManager->UploadCache.UpdateFreeList(RHICmdList);

				TRACE_COUNTER_SET_ALWAYS(VTPipelineUploadMemoryMB, (double)StreamingManager->UploadCache.GetAllocatedBytes() / (1024.0 * 1024.0));
				TRACE_COUNTER_SET_ALWAYS(VTPipelinePendingUpload, StreamingManager->UploadCache.GetNumPendingUpload());
				TRACE_COUNTER_SET_ALWAYS(VTPipelinePendingRelease, StreamingManager->UploadCache.GetNumPendingRelease());
				TRACE_COUNTER_SET_ALWAYS(VTPipelineTranscodeTasks, StreamingManager->TranscodeCache.GetNumLiveTasks());

				FVirtualTextureCodec::RetireOldCodecs();
			});
	}
}

int32 FVirtualTextureChunkStreamingManager::BlockTillAllRequestsFinished(float TimeLimit /*= 0.0f*/, bool bLogResults /*= false*/)
{
	int32 Result = 0;
	return Result;
}

void FVirtualTextureChunkStreamingManager::CancelForcedResources()
{
}

/** Byte range within the chunk covering all requested layers of a tile, matching the single read issued for it. */
static void GetTileByteRange(FVirtualTextureBuiltData const* VTData, uint8 vLevel, uint32 vAddress, uint8 InLayerMask, uint32& OutOffset, uint32& OutSize)
{
	uint32 MinLayerIndex = ~0u;
	uint32 MaxLayerIndex = 0u;
	for (uint32 LayerIndex = 0u; LayerIndex < VTData->GetNumLayers(); ++LayerIndex)
	{
		if (InLayerMask & (1u << LayerIndex))
		{
			MinLayerIndex = FMath::Min(MinLayerIndex, LayerIndex);
			MaxLayerIndex = LayerIndex;
		}
	}

	OutOffset = VTData->GetTileOffset(vLevel, vAddress, MinLayerIndex);
	OutSize = VTData->GetTileOffset(vLevel, vAddress, MaxLayerIndex + 1u) - OutOffset;
}

FVTRequestPageResult FVirtualTextureChunkStreamingManager::RequestTile(FRHICommandListBase& RHICmdList, FUploadingVirtualTexture* VTexture, const FVirtualTextureProducerHandle& ProducerHandle, uint8 LayerMask, uint8 vLevel, uint32 vAddress, EVTRequestPagePriority Priority)
{
	SCOPE_CYCLE_COUNTER(STAT_VTP_RequestTile);

#if WITH_EDITOR
	// Requests gathered on an earlier frame have waited long enough, send them before adding to the batch.
	GetVirtualTextureChunkDDCStreamer().FlushIfNewFrame();
#endif

	const FVirtualTextureBuiltData* VTData = VTexture->GetVTData();
	const uint32 TileOffset = VTData->GetTileOffset(vLevel, vAddress, 0);
	if (TileOffset == ~0u)
	{
		UE_LOGF(LogConsoleResponse, Verbose, "vAddr %i@%i has an invalid tile (-1).", vAddress, vLevel);
	
		return EVTRequestPageStatus::Invalid;
	}

	const int32 ChunkIndex = VTData->GetChunkIndex(vLevel);
	check(ChunkIndex >= 0);

	// tile is being transcoded/is done transcoding
	const FVTTranscodeKey TranscodeKey = FVirtualTextureTranscodeCache::GetKey(ProducerHandle, LayerMask, vLevel, vAddress);
	const FVTTranscodeTileHandleAndStatus TranscodeTaskResult = TranscodeCache.FindTask(TranscodeKey);
	if (TranscodeTaskResult.Handle.IsValid())
	{
		if (GVirtualTextureRetryFailedTileReads && TranscodeTaskResult.bDecodeFailed)
		{
			// Discard the unusable result rather than uploading it, so the tile gets requested again instead of being left cached in a bad state.
			INC_DWORD_STAT(STAT_VTP_NumTranscodeDiscarded);
			TranscodeCache.RetireTask(RHICmdList, UploadCache, TranscodeTaskResult.Handle);

			uint32 TileDataOffset = 0u;
			uint32 TileDataSize = 0u;
			GetTileByteRange(VTData, vLevel, vAddress, LayerMask, TileDataOffset, TileDataSize);
			VTexture->MarkReadFailed((uint32)ChunkIndex, TileDataOffset, TileDataSize);
			return EVTRequestPageStatus::Saturated;
		}

		if (TranscodeTaskResult.IsComplete)
		{
			uint32 TileDataOffset = 0u;
			uint32 TileDataSize = 0u;
			GetTileByteRange(VTData, vLevel, vAddress, LayerMask, TileDataOffset, TileDataSize);
			VTexture->ResetReadFailureState((uint32)ChunkIndex, TileDataOffset, TileDataSize);
		}

		const EVTRequestPageStatus Status = TranscodeTaskResult.IsComplete ? EVTRequestPageStatus::Available : EVTRequestPageStatus::Pending;
		return FVTRequestPageResult(Status, TranscodeTaskResult.Handle.PackedData);
	}

	// In extreme scenarios with no other throttling, the transcode cache can be completely saturated.
	if (TranscodeCache.IsFull())
	{
		INC_DWORD_STAT(STAT_VTP_NumTranscodeDropped);
		return EVTRequestPageStatus::Saturated;
	}

	// We limit the number of pending upload tiles in order to limit the memory required to store all the staging buffers
	// Never throttle high priority requests
	if (!UploadCache.IsInMemoryBudget() && Priority != EVTRequestPagePriority::High)
	{
		INC_DWORD_STAT(STAT_VTP_NumTranscodeDropped);
		return EVTRequestPageStatus::Saturated;
	}

	FGraphEventArray GraphCompletionEvents;
	const FVTCodecAndStatus CodecResult = VTexture->GetCodecForChunk(GraphCompletionEvents, ChunkIndex, Priority);
	if (!VTRequestPageStatus_HasData(CodecResult.Status))
	{
		// May fail to get codec if the file cache is saturated
		return CodecResult.Status;
	}

	// make a single read request that covers region of all requested tiles
	uint32 TileDataOffset = 0u;
	uint32 TileDataSize = 0u;
	GetTileByteRange(VTData, vLevel, vAddress, LayerMask, TileDataOffset, TileDataSize);

	const FVTDataAndStatus TileDataResult = VTexture->ReadData(GraphCompletionEvents, ChunkIndex, TileDataOffset, TileDataSize, Priority);
	if (!VTRequestPageStatus_HasData(TileDataResult.Status))
	{
		return TileDataResult.Status;
	}
	check(TileDataResult.Data);

	FVTTranscodeParams TranscodeParams;
	TranscodeParams.Data = TileDataResult.Data;
	TranscodeParams.VTData = VTData;
	TranscodeParams.ChunkIndex = ChunkIndex;
	TranscodeParams.vAddress = vAddress;
	TranscodeParams.vLevel = vLevel;
	TranscodeParams.LayerMask = LayerMask;
	TranscodeParams.Codec = CodecResult.Codec;
	const FVTTranscodeTileHandle TranscodeHandle = TranscodeCache.SubmitTask(RHICmdList, UploadCache, TranscodeKey, ProducerHandle, TranscodeParams, &GraphCompletionEvents);
	return FVTRequestPageResult(EVTRequestPageStatus::Pending, TranscodeHandle.PackedData);
}

IVirtualTextureFinalizer* FVirtualTextureChunkStreamingManager::ProduceTile(FRHICommandListBase& RHICmdList, uint32 SkipBorderSize, uint8 NumLayers, uint8 LayerMask, uint64 RequestHandle, const FVTProduceTargetLayer* TargetLayers)
{
	SCOPE_CYCLE_COUNTER(STAT_VTP_ProduceTile);

	const FVTUploadTileHandle* StageTileHandles = TranscodeCache.AcquireTaskResult(FVTTranscodeTileHandle(RequestHandle));
	for (uint32 LayerIndex = 0u; LayerIndex < NumLayers; ++LayerIndex)
	{
		if (LayerMask & (1u << LayerIndex))
		{
			const FVTProduceTargetLayer& Target = TargetLayers[LayerIndex];
			UploadCache.SubmitTile(RHICmdList, StageTileHandles[LayerIndex], Target, SkipBorderSize);
		}
	}

	return &UploadCache;
}

void FVirtualTextureChunkStreamingManager::GatherProducePageDataTasks(FVirtualTextureProducerHandle const& ProducerHandle, FGraphEventArray& InOutTasks) const
{
#if WITH_EDITOR
	// This gathers every incomplete task for the producer, whatever priority requested it.
	// A transcode task cannot complete until the DDC request feeding it has been sent, so flush here.
	GetVirtualTextureChunkDDCStreamer().Flush();
#endif
	TranscodeCache.GatherProducePageDataTasks(ProducerHandle, InOutTasks);
}

void FVirtualTextureChunkStreamingManager::GatherProducePageDataTasks(uint64 RequestHandle, FGraphEventArray& InOutTasks) const
{
	// No flush needed here. Only a tile that FVirtualTextureSystem::SubmitRequests() forces to produce reaches this
	// path. And forcing implies high priority, for which DDC requests are sent immediately rather than batched.
	FGraphEventRef Event = TranscodeCache.GetTaskEvent(FVTTranscodeTileHandle(RequestHandle));
	if (Event)
	{
		InOutTasks.Emplace(MoveTemp(Event));
	}
}
