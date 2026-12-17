// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "RayTracingGeometryManagerInterface.h"

#include "SceneRenderingAllocator.h"
#include "Containers/SparseArray.h"
#include "Containers/Map.h"
#include "Delegates/IDelegateInstance.h"
#include "IO/IoBuffer.h"
#include "Serialization/BulkData.h"
#include "Tasks/Task.h"
#include "Templates/UniquePtr.h"

#if RHI_RAYTRACING

class FPrimitiveSceneProxy;
class UStaticMesh;
class FRayTracingStreamableAsset;
class FRingBufferAllocator;
class FRHIGPUBufferReadback;

class FRayTracingGeometryManager : public IRayTracingGeometryManager
{
public:

	// The Renderer module creates the manager at startup and destroys it at shutdown. GRayTracingGeometryManager points at it in between.
	static void Create();
	static void Destroy();

	// The manager the Renderer created. Valid between Create and Destroy.
	static FRayTracingGeometryManager& Get();

	FRayTracingGeometryManager();
	virtual ~FRayTracingGeometryManager();

	virtual RayTracing::FBuildRequestHandle RequestBuildAccelerationStructure(FRayTracingGeometry* InGeometry, ERTAccelerationStructureBuildPriority InPriority, EAccelerationStructureBuildMode InBuildMode) override;
	virtual RayTracing::FOpacityMicromapBuildRequestHandle RequestBuildAccelerationStructure(const FOpacityMicromapBuildParams& OpacityMicromapBuildParams) override;

	virtual void RemoveBuildRequest(RayTracing::FBuildRequestHandle RequestHandle) override;
	virtual void RemoveBuildRequest(RayTracing::FOpacityMicromapBuildRequestHandle RequestHandle) override;
	virtual void BoostPriority(RayTracing::FBuildRequestHandle RequestHandle, float InBoostValue) override;
	virtual void BoostPriority(RayTracing::FOpacityMicromapBuildRequestHandle RequestHandle, float InBoostValue) override;
	virtual void ForceBuildIfPending(FRHIComputeCommandList& InCmdList, const TArrayView<const FRayTracingGeometry*> InGeometries) override;
	virtual void ProcessBuildRequests(FRHIComputeCommandList& InCmdList, bool bInBuildAll = false) override;

	virtual RayTracing::FGeometryHandle RegisterRayTracingGeometry(FRayTracingGeometry* InGeometry) override;
	virtual void ReleaseRayTracingGeometryHandle(RayTracing::FGeometryHandle Handle) override;

	virtual RayTracing::FGeometryGroupHandle RegisterRayTracingGeometryGroup(uint32 NumLODs, uint32 CurrentFirstLODIdx = 0) override;
	virtual void ReleaseRayTracingGeometryGroup(RayTracing::FGeometryGroupHandle Handle) override;

	virtual void RefreshRegisteredGeometry(RayTracing::FGeometryHandle Handle) override;

	virtual void SetRayTracingGeometryStreamingData(const FRayTracingGeometry* Geometry, FRayTracingStreamableAsset& StreamableAsset) override;
	virtual void SetRayTracingGeometryGroupCurrentFirstLODIndex(FRHICommandListBase& RHICmdList, RayTracing::FGeometryGroupHandle Handle, uint8 CurrentFirstLODIdx) override;

	virtual void PreRender() override;
	virtual void Update(FRHICommandList& RHICmdList) override;
	virtual void Tick(FRHICommandList& RHICmdList) override;

	void RegisterProxyWithCachedRayTracingState(FPrimitiveSceneProxy* Proxy, RayTracing::FGeometryGroupHandle InRayTracingGeometryGroupHandle);
	void UnregisterProxyWithCachedRayTracingState(FPrimitiveSceneProxy* Proxy, RayTracing::FGeometryGroupHandle InRayTracingGeometryGroupHandle);

	virtual void RequestUpdateCachedRenderState(RayTracing::FGeometryGroupHandle InRayTracingGeometryGroupHandle) override;

	void AddReferencedGeometry(const FRayTracingGeometry* Geometry);
	void AddReferencedGeometries(const TSet<RayTracing::FGeometryHandle>& Geometries);
	void AddReferencedGeometryGroups(const RayTracing::FGeometryGroupReferenceMask& GeometryGroups);
	void AddReferencedGeometryGroupsForDynamicUpdate(const RayTracing::FGeometryGroupReferenceMask& GeometryGroups);

#if DO_CHECK
	bool IsGeometryReferenced(const FRayTracingGeometry* Geometry) const;
	bool IsGeometryGroupReferenced(RayTracing::FGeometryGroupHandle GeometryGroup) const;
#endif

	static bool IsCompactionEnabled();

#if WITH_DEV_AUTOMATION_TESTS || WITH_EDITOR
	bool IsGeometryCompacted(RayTracing::FGeometryHandle Handle, uint32* OutRegisteredSize = nullptr);

	// Waits for all pending compacted size readbacks and runs compaction. Render thread only, outside of Tick().
	void FlushCompactionForTest(FRHICommandListImmediate& RHICmdList);

	FDelegateHandle GetPostEngineInitHandleForTest() const { return PostEngineInitHandle; }
#endif

private:

	struct FBuildRequest
	{
		FRayTracingGeometry* Owner = nullptr;

		RayTracing::FBuildRequestHandle RequestHandle;

		float BuildPriority = 0.0f;
		EAccelerationStructureBuildMode BuildMode;
		bool bReleaseBuffersAfterBuild = false;
	};

	struct FOpacityMicromapBuildRequest
	{
		RayTracing::FOpacityMicromapArray* Owner = nullptr;

		// The input buffer and descriptors only exist to feed this build, so the request holds them until the build is kicked off.
		FBufferRHIRef InputBuffer;
		TArray<FRHIOpacityMicromapDesc> Descs;

		RayTracing::FOpacityMicromapBuildRequestHandle RequestHandle;

		float BuildPriority = 0.0f;
	};

	// Opacity micromap builds scheduled for the current batch. 
	// Requests are only released once the RHI builds are kicked off, since the build params reference request data.
	struct FOpacityMicromapBuildBatch
	{
		TArray<FRHIOpacityMicromapBuildParams, SceneRenderingAllocator> BuildParams;
		TArray<uint64, SceneRenderingAllocator> BuildScratchSizes;
		TArray<uint32, SceneRenderingAllocator> ReleaseIndices;
	};

	FOpacityMicromapBuildRequest& GetOpacityMicromapBuildRequest(RayTracing::FOpacityMicromapBuildRequestHandle Handle);

	struct FCompactionCandidate;

	void SetupBuildParams(
		const FBuildRequest& InBuildRequest,
		TArray<FRayTracingGeometryBuildParams, SceneRenderingAllocator>& OutBuildParams,
		TArray<uint64, SceneRenderingAllocator>& OutBuildScratchSizes,
		TArray<FRayTracingGeometry*, SceneRenderingAllocator>& OutReleaseBuffers,
		TArray<FCompactionCandidate, SceneRenderingAllocator>& OutCompactionCandidates);

	// Builds the geometries and, for compaction candidates, records the compacted sizes into a new FCompactionSizeBatch.
	void BuildWithCompactionSizeOutputs(
		FRHIComputeCommandList& InCmdList,
		TArrayView<FRayTracingGeometryBuildParams> BuildParams,
		TConstArrayView<uint64> BuildScratchSizes,
		TConstArrayView<FCompactionCandidate> CompactionCandidates);
	void SetupOpacityMicromapBuildParams(const FOpacityMicromapBuildRequest& InBuildRequest, FOpacityMicromapBuildBatch& InOpacityMicromapBatch);

	// Schedules every pending opacity micromap build. They aren't throttled, since BLAS builds may read any of them.
	void AddPendingOpacityMicromapBuilds(FOpacityMicromapBuildBatch& InOpacityMicromapBatch);

	void RemoveBuildRequestAt(uint32 InRequestIndex);
	void RemoveOpacityMicromapBuildRequestAt(uint32 InRequestIndex);
	void BumpBuildRequestVersion(uint32 InRequestIndex);
	void BumpOpacityMicromapBuildRequestVersion(uint32 InRequestIndex);

	void ReleaseRayTracingGeometryGroupReference(RayTracing::FGeometryGroupHandle Handle);

	bool RequestRayTracingGeometryStreamIn(FRHICommandList& RHICmdList, RayTracing::FGeometryHandle GeometryHandle);
	void ProcessCompletedStreamingRequests(FRHICommandList& RHICmdList);

	void UpdateReferenceBasedResidencyState();
	void ApplyPendingGeometryChanges();
	void ProcessReferenceBasedResidency(FRHICommandList& RHICmdList);

	FCriticalSection RequestCS;

	TSparseArray<FBuildRequest> GeometryBuildRequests;
	TArray<uint16> GeometryBuildRequestsVersions;

	TSparseArray<FOpacityMicromapBuildRequest> OpacityMicromapBuildRequests;
	TArray<uint16> OpacityMicromapBuildRequestsVersions;

	// Operations such as registering geometry/groups can be done from different render command pipes (eg: SkeletalMesh)
	// so need to use critical section in relevant functions
	FCriticalSection MainCS;

	struct FRayTracingGeometryGroup
	{
		TArray<RayTracing::FGeometryHandle, TInlineAllocator<2>> GeometryHandles;
		TSet<RayTracing::FGeometryHandle> AdditionalGeometryHandles;

		TSet<FPrimitiveSceneProxy*> ProxiesWithCachedRayTracingState;

		int32 CurrentFirstLODIdx = INDEX_NONE;

		// Due to the way we batch release FRenderResource and SceneProxies, 
		// ReleaseRayTracingGeometryGroup(...) can end up being called before all FRayTracingGeometry and SceneProxies are actually released.
		// To deal with this, we keep track of whether the group is still referenced and only release the group handle once all references are released.
		uint32 NumReferences = 0;
	};

	struct FRegisteredGeometry
	{
		FRayTracingGeometry* Geometry = nullptr;
		uint32 Size = 0;

		FRayTracingStreamableAsset* StreamableAsset = nullptr;
		uint32 StreamableBVHSize = 0;
		uint32 StreamableBuffersSize = 0;

		int16 StreamingRequestIndex = INDEX_NONE;

		// Bumped whenever the acceleration structure is replaced (RefreshRegisteredGeometry) or rebuilt (SetupBuildParams),
		// so that compacted sizes read back for an earlier acceleration structure are discarded.
		uint32 CompactionGeneration = 0;

		bool bEvicted : 1 = false;
		bool bAlwaysResident : 1 = false;

		// The RHI geometry holds a compacted copy, which can't be built or compacted again.
		// The render thread initializer never gets the ResultSizeOverride, so this is the only record of it.
		bool bCompacted : 1 = false;
	};

	struct FCompactionCandidate
	{
		RayTracing::FGeometryHandle Handle;
		uint32 Generation = 0;
		int32 BuildParamIndex = INDEX_NONE;
	};

	// Compacted sizes written by the builds of one build call, one uint64 slot per candidate.
	// Collected batches are kept in FreeCompactionSizeBatches and reused, since the GPU is done with their buffer and readback.
	struct FCompactionSizeBatch
	{
		TArray<FCompactionCandidate> Candidates;
		FBufferRHIRef SizesBuffer;
		TUniquePtr<FRHIGPUBufferReadback> Readback;
		uint32 NumTicksSinceCopy = 0;
		bool bCopyEnqueued = false;

		void ResetForReuse()
		{
			Candidates.Reset();
			NumTicksSinceCopy = 0;
			bCopyEnqueued = false;
		}
	};

	struct FCompactionReady
	{
		RayTracing::FGeometryHandle Handle;
		uint32 Generation = 0;
		uint64 CompactedSize = 0;
	};

	struct FStreamingRequest
	{
		FIoBuffer RequestBuffer;
		FBulkDataBatchRequest Request;

		RayTracing::FGeometryHandle GeometryHandle;
		uint32 GeometrySize = 0;

		bool bBuffersOnly = false;
		bool bCancelled = false;
		bool bUsedStagingPool = false;

		bool IsValid() const { return !GeometryHandle.IsNull() || bCancelled; }

		void Cancel()
		{
			GeometryHandle = {};
			bCancelled = true;

			if (Request.IsPending())
			{
				Request.Cancel();
			}
		}

		void Reset()
		{
			GeometryHandle = {};
			bCancelled = false;
			bUsedStagingPool = false;

			checkf(!Request.IsPending(), TEXT("Can't cancel ray tracing geometry streaming request that is still in-flight."));
			Request.Reset();
			RequestBuffer = {};
		}
	};

	void DoesRayTracingGeometryRequireStreaming(const FRegisteredGeometry& RegisteredGeometry, bool& bOutStreamBVH, bool& bOutStreamBuffers);

	void CancelStreamingRequest(FRegisteredGeometry& RegisteredGeometry);

	// Helper function to stream out geometry
	// Must call this instead of FRayTracingGeometry::ReleaseRHIForStreaming() directly
	void StreamOutGeometry(FRHIResourceReplaceBatcher& Batcher, FRegisteredGeometry& RegisteredGeometry);

	// Helper function to make geometry resident + necessary management
	// Must call this instead of FRayTracingGeometry::MakeResident() directly
	void MakeGeometryResident(FRHICommandList& RHICmdList, FRegisteredGeometry& RegisteredGeometry);

	// Helper function to evict geometry + necessary streaming management
	// Must call this instead of FRayTracingGeometry::Evict() directly
	void EvictGeometry(FRHICommandListBase& RHICmdList, FRegisteredGeometry& RegisteredGeometry);

	void MakeResidentAllGeometries(FRHICommandList& RHICmdList);
	void EvictAllGeometries(FRHICommandList& RHICmdList);

	void RefreshAlwaysResidentRayTracingGeometries(FRHICommandList& RHICmdList);

#if DO_CHECK
	void CheckIntegrity() const;
#endif // DO_CHECK

#if UE_RAYTRACING_VALIDATE_GROUP_REFERENCES
	void ValidateReferencedGroups(const RayTracing::FGeometryGroupReferenceMask& InGroups) const;
#endif // UE_RAYTRACING_VALIDATE_GROUP_REFERENCES

#if !UE_BUILD_SHIPPING
	bool DumpRayTracingGeometries(TArrayView<RayTracing::FGeometryHandle> Geometries, const FString& Filename) const;
	void DumpUnreferencedAlwaysResidentRayTracingGeometries() const;
#endif // !UE_BUILD_SHIPPING

	FBuildRequest& GetBuildRequest(RayTracing::FBuildRequestHandle Handle);

	bool IsHandleValid(RayTracing::FGeometryHandle Handle) const;
	bool IsHandleValid(RayTracing::FGeometryGroupHandle Handle) const;

	uint32 GetRegisteredGeometryIndex(RayTracing::FGeometryHandle Handle) const;
	uint32 GetRegisteredGroupIndex(RayTracing::FGeometryGroupHandle Handle) const;

	FRegisteredGeometry& GetRegisteredGeometry(RayTracing::FGeometryHandle Handle);
	const FRegisteredGeometry& GetRegisteredGeometry(RayTracing::FGeometryHandle Handle) const;
	FRayTracingGeometryGroup& GetRegisteredGroup(RayTracing::FGeometryGroupHandle Handle);
	const FRayTracingGeometryGroup& GetRegisteredGroup(RayTracing::FGeometryGroupHandle Handle) const;

	static bool IsAlwaysResidentGeometry(const FRayTracingGeometry* InGeometry, const FRayTracingGeometryGroup& Group);

	bool IsCompactionCandidate(const FBuildRequest& InBuildRequest, const FRegisteredGeometry& RegisteredGeometry) const;

	// Reads back compacted sizes and compacts geometries within the per-frame budget. Called at the end of Tick() with MainCS held.
	void ProcessCompaction(FRHICommandList& RHICmdList);
	void EnqueueCompactionSizeReadbacks(FRHICommandList& RHICmdList);

	// bReadbacksComplete: the caller waited for the GPU, so readbacks are collected without waiting for further ticks (automation tests).
	void CompactReadyGeometries(FRHICommandList& RHICmdList, bool bReadbacksComplete);

	TSparseArray<FRayTracingGeometryGroup> RegisteredGroups;
	TArray<uint16> RegisteredGroupsVersions;

	// Used for keeping track of geometries when ray tracing is dynamic
	TSparseArray<FRegisteredGeometry> RegisteredGeometries;
	TArray<uint16> RegisteredGeometriesVersions;

	TSet<RayTracing::FGeometryHandle> ResidentGeometries;
	int64 TotalResidentSize = 0;

	TSet<RayTracing::FGeometryHandle> AlwaysResidentGeometries;
	int64 TotalAlwaysResidentSize = 0;

	TSet<RayTracing::FGeometryHandle> ReferencedGeometries;
	RayTracing::FGeometryGroupReferenceMask ReferencedGeometryGroups;

	RayTracing::FGeometryGroupReferenceMask ReferencedGeometryGroupsForDynamicUpdate;

	// set of geometries that require streaming (either because they're always resident or reference based residency is disabled)
	TSet<RayTracing::FGeometryHandle> PendingRequiredStreamingRequests;

	int32 NumPendingRBRStreamingRequests = 0;

	TArray<uint8> StreamingStagingMemory;
	TPimplPtr<FRingBufferAllocator> StreamingStagingAllocator;

	TArray<FStreamingRequest> StreamingRequests;
	int32 NumStreamingRequests = 0;
	int32 NextStreamingRequestIndex = 0;
	int64 InflightStreamingDataSize = 0;

	// Total size of the BLASes currently being streamed.
	// Used to keep track of how much TotalResidentSize will increase when the requests complete.
	int64 TotalStreamingSize = 0;

	bool bRenderedFrame = false;

	TSet<RayTracing::FGeometryHandle> ReleasedGeometries;
	TSet<RayTracing::FGeometryGroupHandle> ReleasedGroups;

	TSet<RayTracing::FGeometryHandle> ModifiedGeometries;
	TSet<RayTracing::FGeometryGroupHandle> ModifiedGroups;

	// Compaction state, guarded by MainCS
	TArray<FCompactionSizeBatch> CompactionSizeBatches;
	TArray<FCompactionSizeBatch> FreeCompactionSizeBatches;
	TArray<FCompactionReady> ReadyCompactions;

	TPimplPtr<struct FReferenceBasedResidencyState> ReferenceBasedResidencyState;

	UE::Tasks::FTask ReferenceBasedResidencyTask = {};

	// The work the constructor defers to engine init; removed by the destructor.
	FDelegateHandle PostEngineInitHandle;

	friend struct FReferenceBasedResidencyState;
};

#endif // RHI_RAYTRACING
