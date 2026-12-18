// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Subsystems/WorldSubsystem.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include "WaterQuerySubsystem.generated.h"

class FWaterQueryProxy;

/** Absolute world position in cm. Only XY is sampled, so changing Z cannot select a different body of water. */
using FWaterQueryPoint = FVector;

/** Absolute world Z in cm, including the base water level in both query modes. */
using FWaterQueryResult = float;

/** Which height to report at each point. Both modes can run on either CPU or GPU. */
enum class EWaterQueryMode : uint8
{
	/** Include displacement from the rendered atlas or waves evaluated by the water body on the CPU. */
	SurfaceHeight,

	/** Undisplaced water Z. Does not request atlas pages or keep wave inputs alive. */
	WaterLevel,
};

/** One batch of points with a common mode and optional zone. The entire batch succeeds or fails together. */
struct FWaterQueryRequest
{
	/** Borrowed until the query call returns. The caller can then reuse the array, even if the response is pending. */
	TConstArrayView<FWaterQueryPoint> Points;

	/** Use WaterLevel when the caller only needs the underlying surface without waves. */
	EWaterQueryMode Mode = EWaterQueryMode::SurfaceHeight;

	/**
	 * Restrict every point to this water zone, for example to disambiguate stacked lakes.
	 * INDEX_NONE lets the GPU choose the nearest zone by XY bounds and the CPU choose among overlapping collision hits.
	 */
	int32 ZoneIndex = INDEX_NONE;
};

/** Outcome of the whole request. A successful height estimate does not establish that the point is wet. */
enum class EWaterQueryStatus : uint8
{
	/** No heights are available. Causes include invalid input, a missing body on CPU, teardown and failed GPU readback. */
	NotServiced,

	/** One result per input point in submission order. An empty request also succeeds. */
	Success,
};

/** Identifies the water model that supplied the heights. */
enum class EWaterQuerySource : uint8
{
	/** The request failed or contained no points. */
	None,

	/** Game-thread query of the water body. SurfaceHeight includes Gerstner waves assigned to the body. FFT contributes zero displacement. */
	CPU,

	/** Water info sampled on the GPU, with displacement from the primary view's atlas for SurfaceHeight queries. */
	GPU,
};

/** Keeps one request's results alive. Copies share the underlying storage, which can also hold other requests from the same GPU batch. */
struct FWaterQueryResponse
{
	/** Use Status to distinguish a failed request from a successful request with no points. Both return an empty view. */
	EWaterQueryStatus Status = EWaterQueryStatus::NotServiced;

	/** All points in a response use the same source, even when only one point caused a CPU fallback. */
	EWaterQuerySource Source = EWaterQuerySource::None;

	/** Heights in input order. Keep the response alive while using this view. Failed and empty requests return an empty view. */
	TConstArrayView<FWaterQueryResult> GetResults() const { return Storage ? MakeConstArrayView(*Storage).Slice(Offset, Num) : TConstArrayView<FWaterQueryResult>(); }

private:
	/** CPU queries own an array per request. GPU queries share one copy of the readback across all responses in the batch. */
	TSharedPtr<const TArray<FWaterQueryResult>, ESPMode::ThreadSafe> Storage;

	/** First result for this request in Storage, measured in elements. */
	int32 Offset = 0;

	/** Number of consecutive heights belonging to this request. */
	int32 Num = 0;

	friend class FWaterQueryProxy;
	friend class UWaterQuerySubsystem;
};

/** Receives the response by value so the caller can retain it after the callback returns. */
using FWaterQueryCompleteCallback = TUniqueFunction<void(FWaterQueryResponse)>;

/**
 * Estimates water heights for a world. Both entry points prefer the GPU when the water atlas is operational.
 * Dedicated servers and worlds without an active atlas use the CPU. A queued request also falls back to the CPU if
 * no view updates the atlas for a full frame or a selected zone's water info is unavailable.
 *
 * CPU sampling needs water collision at every point. It evaluates the selected body's waves and omits standalone wave
 * inputs and GPU simulations. GPU sampling clamps to the nearest water info window, uses the zone's mid-height for dry
 * texels and adds no displacement for missing pages. A failed GPU readback ends the request without a CPU retry.
 *
 * For prediction, use the same water body model on client and server. For immediate immersion and exclusion data,
 * use UWaterBodyComponent::TryQueryWaterInfoClosestToWorldLocation. Physics uses FSolverSafeWaterBodyData at solver time.
 */
UCLASS(MinimalAPI)
class UWaterQuerySubsystem final : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Creates the queue shared with this world's render scene. */
	UWaterQuerySubsystem();

	/**
	 * Submit on the game thread. Returns false only if Callback is empty. Check the response for sampling success.
	 * The callback runs once on the game thread after this function returns unless engine exit discards it. Even if CPU sampling finishes immediately,
	 * the caller can record that the request is pending before the callback handles the result.
	 * Capture actors and other UObjects weakly and check them in the callback. They may be gone by the time the result arrives.
	 */
	WATER_API bool QueryWaterHeight(const FWaterQueryRequest& Request, FWaterQueryCompleteCallback Callback);

	/**
	 * Submit from any thread. Keep the subsystem alive until this call returns.
	 * If engine exit discards pending work, the future completes with NotServiced.
	 * A game-thread submission routed directly to the CPU returns a ready future. Worker submissions defer CPU work to the game thread.
	 * Check IsReady() to use an immediate result. Continuations may run on the render thread. Never block the game or render thread waiting for the future.
	 */
	[[nodiscard]] WATER_API TFuture<FWaterQueryResponse> QueryWaterHeight_AnyThread(const FWaterQueryRequest& Request);

	/** Game thread only. Scans body origins for the nearest constant level, or zero if none exist. CPU fallback uses collision instead. */
	WATER_API static double GetFallbackWaterHeight(const UWorld* World, const FVector2D& LocationXY);

	/** Close submissions before asking the render thread to finish outstanding requests with NotServiced. */
	virtual void Deinitialize() override;

private:
	friend class FWaterSceneExtension;
	friend struct FWaterQuery;

	/** Common routing for callbacks and futures. Complete can run inline, on the game thread or on the render thread. */
	void Submit(const FWaterQueryRequest& Request, FWaterQueryCompleteCallback Complete);

	/** Game thread only. Use vertical collision traces to find candidate bodies, then sample the chosen body at each XY. */
	FWaterQueryResponse SampleCPU(const FWaterQueryRequest& Request) const;

	/** Shared with FWaterSceneExtension so queued render commands can finish without accessing the subsystem UObject. */
	TSharedPtr<FWaterQueryProxy, ESPMode::ThreadSafe> Proxy;
};
