// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MaterialCacheVirtualTextureAllocatorStats.h"
#include "MaterialCache/IMaterialCacheVirtualTextureAllocator.h"
#include "RenderGraphBuilder.h"
#include "Containers/BinaryHeap.h"
#include "MaterialCache/MaterialCacheAttribute.h"
#include "MaterialCache/MaterialCacheResidency.h"
#include "MaterialCache/MaterialCacheStats.h"
#include "Misc/Guid.h"

class FMaterialCacheVirtualProducer;
class FSceneView;
class FScreenDebugCanvas;
struct FScreenPassRenderTarget;
class FVirtualTextureProducer;

class FMaterialCacheVirtualTextureAllocator : public IMaterialCacheVirtualTextureAllocator
{
public:
	FMaterialCacheVirtualTextureAllocator();
	~FMaterialCacheVirtualTextureAllocator() override = default;

	/** Update all allocations */
	void UpdateAllocations(FRHICommandListBase& RHICmdList, uint32 Frame);

	/** Debug only, recreate all allocations from their most coarse representations */
	void DebugRecreateCoarse(FRHICommandListBase& RHICmdList);

	struct FDebugAllocation
	{
		const FMaterialCacheVirtualTextureAllocation* Allocation = nullptr;

		/** Backing producer, may be null if the allocation failed */
		class FVirtualTextureProducer* Producer = nullptr;

		uint32 RequestedLevel = 0;
	};

	void GetDebugAllocations(TArray<FDebugAllocation>& OutAllocations) const;

public: /** IMaterialCacheVirtualTextureAllocator */
	virtual FMaterialCacheVirtualTextureAllocation* Allocate(FRHICommandListBase& RHICmdList, FSceneInterface* Scene, const FMaterialCacheVirtualTextureDescription& Desc) override;
	virtual void Reallocate(FRHICommandListBase& RHICmdList, FMaterialCacheVirtualTextureAllocation* Allocation) override;
	virtual void UpdateStreamingData(FRHICommandListBase& RHICmdList, FMaterialCacheVirtualTextureAllocation* Allocation, FVirtualTextureBuiltData* InStreamingVTData, int32 InStreamLowMips) override;
	virtual void Deallocate(FMaterialCacheVirtualTextureAllocation* Texture) override;
	virtual void Flush(FMaterialCacheVirtualTextureAllocation* Allocation, const FVector2f& MinUV, const FVector2f& MaxUV) override;
	virtual void RegisterResidencyTask(FMaterialCacheVirtualTextureAllocation* Allocation, FMaterialCacheResidencyTask* Task) override;

	/** Installation */
	/** Shutdown the global allocator */
	static void Shutdown();
	
	/** Get the allocator */
	static FMaterialCacheVirtualTextureAllocator& Get();

#if !UE_BUILD_SHIPPING
	/** Draws the allocator graphs over Output when the view's show flag and r.MaterialCache.VirtualTextureAllocator.Show ask for them. */
	void AddDebugDisplayPass(FRDGBuilder& GraphBuilder, const FSceneView& View, const FScreenPassRenderTarget& Output);
#endif // !UE_BUILD_SHIPPING

private:
	struct FAllocationEntry
	{
		static constexpr uint32 UnassignedRequestedLevel = 255;
		
		/** The backing allocation */
		FMaterialCacheVirtualTextureAllocation* Allocation = nullptr;
		
		/** Owning scene, allocator may represent multiple */
		class FScene* Scene = nullptr;
		
		/** Current requested level */
		uint32 RequestedLevel = UnassignedRequestedLevel;

		/** Finest level any live residency request needs, UnassignedRequestedLevel when there are none */
		uint32 ResidencyRequestedLevel = UnassignedRequestedLevel;
	};

	void ProcessFeedback(FRHICommandListBase& RHICmdList, uint32 Frame);
	void ProcessPassiveLRUEvictions(FRHICommandListBase& RHICmdList, uint32 Frame);
	void ProcessPendingAllocations(FRHICommandListBase& RHICmdList);
	
	bool UpdateAllocation(FRHICommandListBase& RHICmdList, FAllocationEntry& Entry, uint32 Frame);
	void ReallocateBackingAllocation(FRHICommandListBase& RHICmdList, FAllocationEntry& Entry, uint32 Frame, bool bRemap);
	bool AllocateBackingAllocation(FRHICommandListBase& RHICmdList, FAllocationEntry& Entry);
	bool TryAllocateBackingAllocation(FRHICommandListBase& RHICmdList, FAllocationEntry& Entry);
	void DeallocateBackingAllocation(FMaterialCacheVirtualTextureAllocation& Allocation);
	void RemapBackingAllocation(
		const FMaterialCacheVirtualTextureAllocation& OldAllocation,
		const FMaterialCacheVirtualTextureAllocation& NewAllocation,
		uint32 Frame
	);
	
	void FreeLRU(FRHICommandListBase& RHICmdList, uint32 Frame);
	
	uint32 GetRequiredTileCount(FAllocationEntry& Entry);
	bool CanAllocate(uint32 TileCount);

private:
	enum class EResidencyEval : uint8
	{
		NoBacking,
		TooCoarse,
		LevelOutOfRange,
		InvalidRegion,
		RegionTooLarge,
		Evaluated,
	};

	struct FResidencyRequest
	{
		TRefCountPtr<FMaterialCacheResidencyTask> Task;
		FMaterialCacheVirtualTextureAllocation* Allocation = nullptr;
		double AcquireDeadline = 0.0;
		FVirtualTextureProducerHandle PinnedProducerHandle;
		FIntRect PinnedTileRect = FIntRect(0, 0, 0, 0);
		int32 PinnedLevel = 0;
		int32 PinnedTileCount = 0;
		bool bAcquired = false;
		bool bPinApplied = false;
	};

	struct FResidencyEvaluation
	{
		EResidencyEval Result = EResidencyEval::NoBacking;
		FIntRect TileRect = FIntRect(0, 0, 0, 0);
		int32 Level = 0;
		int32 TileCount = 0;
		int32 ResidentTileCount = 0;
	};

	void InvalidateResidencyTasks(const FMaterialCacheVirtualTextureAllocation& Allocation);
	void UpdateResidencyRequests();
	bool UpdateResidencyTask(FResidencyRequest& Request, double Now);
	FResidencyEvaluation EvaluateResidency(const FMaterialCacheVirtualTextureAllocation& Allocation, const FBox2f& UVRegion, int32 MipLevel) const;
	void RequestResidencyTiles(FResidencyRequest& Request, const FResidencyEvaluation& Eval);
	bool ApplyResidencyPin(FResidencyRequest& Request, const FResidencyEvaluation& Eval);
	void ReleaseResidencyPin(FResidencyRequest& Request);
	void ForgetResidencyPin(FResidencyRequest& Request);
	void ReleaseResidencyPins(const FVirtualTextureProducerHandle& ProducerHandle, int32 FinestKeptLevel = MAX_int32);
	void MigrateResidencyPins(const FVirtualTextureProducerHandle& OldProducerHandle, const FVirtualTextureProducerHandle& NewProducerHandle);

	static void LockResidencyTiles(const FVirtualTextureProducer& Producer, const FVirtualTextureProducerHandle& ProducerHandle, const FIntRect& TileRect, int32 Level);

	static FMaterialCacheResidencyResult MakeResidencyResult(const FResidencyEvaluation& Eval);

	int32 FindFinestResidentLevel(
		const FMaterialCacheVirtualTextureAllocation& Allocation,
		const FBox2f& UVRegion,
		int32 MipLevel
	) const;

private:
	FMaterialCacheVirtualTextureAllocatorStats Stats; 
	
#if !UE_BUILD_SHIPPING
	void DrawDebugDisplay(FScreenDebugCanvas& Canvas);
#endif // !UE_BUILD_SHIPPING
	
private:
	/** All allocations */
	TArray<FAllocationEntry> AllocationEntries;
	
	/** Pending entries that failed backing allocations */
	TArray<FMaterialCacheVirtualTextureAllocation*> PendingAllocations;
	
	/** Per allocation LRU */
	FBinaryHeap<uint32, uint32> LRUHeap;

	/** All live residency requests, jointly owned with the game thread handles */
	TArray<FResidencyRequest> ResidencyRequests;

private:
	/** Book-keeping */
	int32 LiveBackingAllocations = 0;
	int32 TotalMappedTileCount   = 0;

	/** Number of tiles currently held by residency pins, charged against the pin budget */
	int32 PinnedTileCount = 0;
	
	struct FDesignatedSpace
	{
		uint8 SpaceID = VIRTUALTEXTURE_INVALID_FORCE_SPACEID;

		/** Allocations of this tag still in the space, so the designation can be dropped with the last one */
		int32 LiveAllocations = 0;
	};

	/** Designated space per tag layout guid */
	TMap<FGuid, FDesignatedSpace> DesignatedSpaces;
};
