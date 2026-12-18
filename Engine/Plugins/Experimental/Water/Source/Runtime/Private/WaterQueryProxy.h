// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "RenderGraphFwd.h"
#include "WaterQuerySubsystem.h"
#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "DynamicData/WaterDataAtlasTypes.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include <atomic>
#include <utility>

class FRHIGPUBufferReadback;
struct FWaterStaticInfoData;

/** Completes the future even if engine exit discards a queued CPU fallback before it can run. */
class FWaterQueryPromise
{
public:
	FWaterQueryPromise() = default;
	FWaterQueryPromise(FWaterQueryPromise&& Other) : Promise(MoveTemp(Other.Promise)), bPending(std::exchange(Other.bPending, false)) {}

	~FWaterQueryPromise()
	{
		if (bPending)
		{
			Promise.SetValue(FWaterQueryResponse{});
		}
	}

	TFuture<FWaterQueryResponse> GetFuture() { return Promise.GetFuture(); }

	void operator()(FWaterQueryResponse Response)
	{
		bPending = false;
		Promise.SetValue(MoveTemp(Response));
	}

private:
	TPromise<FWaterQueryResponse> Promise;
	bool bPending = true;
};

/** Owns a deferred request until it is packed for the GPU or passed to the game thread for CPU sampling. */
struct FWaterQuery
{
	/** Copy of the caller's world positions. Keep them in double precision until the atlas view is known. */
	TArray<FWaterQueryPoint> Points;

	/** SurfaceHeight needs displacement pages. WaterLevel only needs the zone's water info. */
	EWaterQueryMode Mode = EWaterQueryMode::SurfaceHeight;

	/** An explicit zone applies to every point. INDEX_NONE defers selection until sampling. */
	int32 ZoneIndex = INDEX_NONE;

	/** Moves to the readback slice on successful packing. Otherwise the request completes on failure or CPU fallback. */
	FWaterQueryCompleteCallback Complete;

	/** Resolved on the game thread for CPU fallback. Queued work must not keep a world alive. */
	TWeakObjectPtr<UWaterQuerySubsystem> Owner;

	/** Move this entire request to the game thread. An expired owner completes the request with NotServiced. */
	void FallbackToCPU();
};

/**
 * Collects requests for one view family that updates the displacement atlas.
 * The primary view requests pages before wave generation. EndBatch samples the finished atlas using the same point buffer.
 * Only the completion callbacks and their result ranges travel with the readback beyond this render graph.
 */
class FWaterQueryBatch final : public IWaterDataAtlasPageRequestor
{
public:
	/** Borrow the scene's zone data for the duration of water generation. */
	explicit FWaterQueryBatch(const FWaterStaticInfoData& InStaticInfo) : StaticInfo(InStaticInfo) {}

	/** Upload both modes together. A WaterLevel-only batch still has a point buffer even though it returns no page requests. */
	virtual TOptional<FPageRequestData> GetPageRequestData_RT(FRDGBuilder& GraphBuilder, const FWaterDataAtlasData& Atlas) override;

private:
	friend class FWaterQueryProxy;

	/** Maps one original request to a contiguous range in the shared GPU result buffer. */
	struct FSlice
	{
		/** Delivers just this range once the readback is ready, or a failure if the proxy shuts down first. */
		FWaterQueryCompleteCallback Complete;

		/** Index of the request's first height in the batch, measured in elements. */
		int32 Offset;

		/** Point count of the original request. */
		int32 Num;
	};

	/** Resolve zones and translate positions into the primary view's space. Keep each request intact when grouping points by mode. */
	void Pack(const FVector3d& Translation, TArray<FVector4f>& OutPoints, FPageRequestData& OutPages);

	/** Cached bounds, priorities and water info textures used without touching zone actors on the render thread. */
	const FWaterStaticInfoData& StaticInfo;

	/** Consumed by GetPageRequestData_RT. If generation skips that hook, EndBatch routes these requests to the CPU. */
	TArray<FWaterQuery> Requests;

	/** One entry per request accepted for GPU sampling, in packed order. */
	TArray<FSlice> Slices;

	/** One bit per referenced zone. EndBatch binds a different water info texture for each set bit. */
	uint32 ZoneMask = 0;

	/** The first NumSurfacePoints entries request displacement pages and keep nearby wave inputs active. */
	int32 NumSurfacePoints = 0;

	/** Total number of heights to sample and read back, including the trailing WaterLevel points. */
	int32 NumPoints = 0;

	/** Graph-local upload shared by page allocation and sampling. Each float4 stores translated XY and the zone index in Z. */
	FRDGBufferRef PointBuffer = nullptr;
};

/**
 * Owns a world's pending queries and GPU readbacks across frames. The subsystem submits work and the scene processes it during water generation.
 * Only the closed flag is shared across threads. Queue, batching and readback operations run on the render thread.
 */
class FWaterQueryProxy final
{
public:
	/** Queue for the next atlas update. The first request also starts end-of-frame processing. */
	void Enqueue(FWaterQuery&& Query);

	/** Any thread. Once closed, the proxy never accepts another request. */
	bool IsClosed() const { return bClosed; }

	/** Prevent new submissions immediately, even if render-thread teardown is still queued. */
	void StopAcceptingQueries() { bClosed = true; }

	/** Unregister end-of-frame processing and fail both queued and in-flight requests without waiting for the GPU. */
	void Shutdown();

	/** True when the next writer has work to collect. Readbacks alone need no generation passes. */
	bool HasPending() const { return !Pending.IsEmpty(); }

	/** Transfer the current queue to the writer. Requests submitted during generation wait for the next batch. */
	void BeginBatch(FWaterQueryBatch& Batch);

	/** After generation, dispatch the packed queries and enqueue one readback. Fall back to CPU if the writer skipped the batch. */
	void EndBatch(FRDGBuilder& GraphBuilder, FWaterQueryBatch& Batch, const FWaterDataAtlasData& Atlas);

private:
	friend class FWaterQueryBatchTest;
	friend class FWaterQueryTeardownTest;

	/** One submitted GPU batch awaiting transfer to CPU memory. Owns no render graph resources. */
	struct FReadback
	{
		/** Staging buffer polled at frame end so the render thread never waits for unfinished GPU work. */
		TSharedPtr<FRHIGPUBufferReadback> Buffer;

		/** Outstanding completions and their ranges in Buffer. */
		TArray<FWaterQueryBatch::FSlice> Slices;

		/** Size of the packed heights to copy, in bytes. Slice offsets are in elements. */
		uint32 NumBytes;
	};

	/** Fall back to CPU for requests that missed a full frame of generation, then deliver ready readbacks in submission order. */
	void EndFrame();

	/** Copy the ready buffer once and give each completion a view into the shared result array. */
	static void CompleteReadback(FReadback& Readback);

	/** Submissions awaiting a writer, oldest first. */
	TArray<FWaterQuery> Pending;

	/** GPU batches in dispatch order. The oldest ready batch is delivered first. */
	TArray<FReadback> Active;

	/** Registered only while pending requests or readbacks need attention. */
	FDelegateHandle EndFrameHandle;

	/** Number of requests still waiting at the previous frame end. Only these oldest entries in Pending can time out this frame. */
	int32 NumWaitingLastFrame = 0;

	/** Set before enqueuing shutdown so worker submissions can observe teardown without consulting the world. */
	std::atomic<bool> bClosed{ false };
};
