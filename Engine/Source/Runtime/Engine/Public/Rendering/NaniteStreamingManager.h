// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "IO/IoDispatcher.h"
#include "Memory/SharedBuffer.h"
#include "NaniteResources.h"
#include "UnifiedBuffer.h"
#include "SpanAllocator.h"

#if WITH_EDITOR
#include "DerivedDataCacheKeyProxy.h"
#endif

#define UE_API ENGINE_API

namespace UE
{
	namespace DerivedData
	{
		class FRequestOwner; // Can't include DDC headers from here, so we have to forward declare
		struct FCacheGetChunkRequest;
	}
}

class FRDGBuilder;
class FRingBufferAllocator;

namespace Nanite
{

class FFixupChunk;

struct FPageKey
{
	uint32 RuntimeResourceID	= INDEX_NONE;
	uint32 PageIndex			= INDEX_NONE;

	friend inline uint32 GetTypeHash(const FPageKey& Key)
	{
		return Key.RuntimeResourceID * 0xFC6014F9u + Key.PageIndex * 0x58399E77u;
	}

	inline bool operator==(const FPageKey& Other) const 
	{
		return RuntimeResourceID == Other.RuntimeResourceID && PageIndex == Other.PageIndex;
	}

	inline bool operator!=(const FPageKey& Other) const
	{
		return !(*this == Other);
	}

	inline bool operator<(const FPageKey& Other) const
	{
		return RuntimeResourceID != Other.RuntimeResourceID ? RuntimeResourceID < Other.RuntimeResourceID : PageIndex < Other.PageIndex;
	}
};

struct FStreamingRequest
{
	FPageKey	Key;
	uint32		Priority;
	
	inline bool operator<(const FStreamingRequest& Other) const 
	{
		return Key != Other.Key ? Key < Other.Key : Priority > Other.Priority;
	}
};

#if WITH_EDITOR
/** What the editor knows about registered resources besides the resources themselves: their name for logs, and where their streaming pages are in the derived data cache. */
struct FResourceEditorInfo
{
	FString								Name;
	UE::DerivedData::FCacheKeyProxy		DDCKey;
	FIoHash								DDCRawHash;
};
#endif

/*
 * Streaming manager for Nanite.
 */
class FStreamingManager : public FRenderResource
{
public:
	FStreamingManager();
	
	virtual void InitRHI(FRHICommandListBase& RHICmdList) override;
	virtual void ReleaseRHI() override;

	void	Add(FResources* Resources);
#if WITH_EDITOR
	/** Add, then keeps the editor info of the resources until they are removed. */
	void	Add(FResources* Resources, FResourceEditorInfo&& EditorInfo);
	/** Editor info of registered resources, or null when they were added without it. */
	const FResourceEditorInfo* FindResourceEditorInfo(const FResources& Resources) const;
#endif
	void	Remove(FResources* Resources);

	UE_API void BeginAsyncUpdate(FRDGBuilder& GraphBuilder);			// Should be called at least once per frame. Must be called before any Nanite rendering when new meshes are added.
	UE_API void EndAsyncUpdate(FRDGBuilder& GraphBuilder);				// Must be called after BeginAsyncUpdate and before any Nanite rendering.
	UE_API bool IsAsyncUpdateInProgress();
	UE_API bool IsSafeForRendering() const;

	UE_DEPRECATED(5.7, "SubmitFrameStreamingRequests should no longer be called.")
	UE_API void	SubmitFrameStreamingRequests(FRDGBuilder& GraphBuilder);

	UE_API FRDGBuffer* GetStreamingRequestsBuffer(FRDGBuilder& GraphBuilder) const;
	UE_API FRDGBufferSRV* GetHierarchySRV(FRDGBuilder& GraphBuilder) const;
	UE_API FRDGBufferSRV* GetClusterPageDataSRV(FRDGBuilder& GraphBuilder) const;

	UE_API uint32 GetStreamingRequestsBufferVersion() const;
	
	float GetQualityScaleFactor() const
	{
		return QualityScaleFactor;
	}
	
	uint32 GetMaxStreamingPages() const
	{
		return MaxStreamingPages;
	}

	uint32 GetMaxRootPages() const
	{
		return MaxRootPages;
	}

	uint32 GetMaxHierarchyLevels() const
	{
		return MaxHierarchyLevels;
	}

	inline bool HasResourceEntries() const
	{
		return NumResources > 0u;
	}

	UE_INTERNAL TMap<uint32, uint32> GetAndClearModifiedResources()
	{
		return MoveTemp(ModifiedResources);
	}

	UE_INTERNAL TSet<uint32> GetAndClearModifiedRayTracingResources()
	{
		return MoveTemp(ModifiedRayTracingResources);
	}

	struct FRayTracingCutClusterBounds
	{
		uint32 BaseMesh = 0; // FResources::MaxRayTracingCutClusters
		TArray<uint32> PerAssemblyPart; // FResources::MaxRayTracingCutClustersPerAssemblyPart
	};

	// Key = RuntimeResourceID. Resources removed since their bounds changed are skipped.
	UE_INTERNAL UE_API TMap<uint32, FRayTracingCutClusterBounds> GetAndClearModifiedMaxRayTracingCutClusters();

	UE_INTERNAL void GetAndClearModifiedPages(TSet<FPageInfo>& OutInstalledPages, TSet<FPageInfo>& OutUninstalledPages)
	{
		OutInstalledPages = MoveTemp(InstalledPages);
		OutUninstalledPages = MoveTemp(UninstalledPages);
	}

	UE_INTERNAL uint32 GetNumRequestedClustersRayTracing() const
	{
		return NumRequestedClustersRayTracing;
	}

	UE_API void	PrefetchResource(const FResources* Resource, uint32 NumFramesUntilRender);
	UE_API void RequestNanitePages(TArray<uint32>&& InRequestStream);

	// Free CLAS for up to MaxPagesToReclaim resident pages no longer referenced by ray tracing (least-recently referenced first).
	UE_INTERNAL UE_API uint32 ReclaimRayTracingClas(FRDGBuilder& GraphBuilder, uint32 MaxPagesToReclaim);

	UE_INTERNAL UE_API void ProcessModifiedClasStatus(FRDGBuilder& GraphBuilder, TConstArrayView<uint32> ResidentGPUPageIndices);
	UE_INTERNAL UE_API void UninstallAllClas(FRDGBuilder& GraphBuilder);

	UE_INTERNAL UE_API bool IsRayTracingClasDemandDriven() const;

	// Whether ProcessModifiedClasStatus needs to run even without newly resident pages.
	UE_INTERNAL bool HasDelayedRayTracingPageInstalls() const
	{
#if !UE_BUILD_SHIPPING
		return !DelayedPageInstalls.IsEmpty();
#else
		return false;
#endif
	}

#if DO_CHECK
	// RTInstalledNumClusters is indexed by GPU page index (root pages at MaxStreamingPages + RootPageIndex); MAX_uint32 marks pages not owned by the ray tracing manager.
	UE_INTERNAL UE_API void VerifyRayTracingClasState(TConstArrayView<uint32> RTInstalledNumClusters, int32 VerificationLevel);
#endif

#if WITH_EDITOR
	UE_API uint64		GetRequestRecordBuffer(TMap<uint64, uint32>& OutRequestData);
	UE_API void			SetRequestRecordBuffer(uint64 Handle);
	UE_API static void	PackRequestsToStream(TMap<uint64, uint32> const& InPageIdAndPriorities, TArray<uint32>& OutRequestStream);
#endif

private:
	friend class FStreamingUpdateTask;
	
	static constexpr uint16 INVALID_RESIDENT_PAGE_INDEX = 0xFFFFu;

	struct FResourcePrefetch
	{
		uint32	RuntimeResourceID;
		uint32	NumFramesUntilRender;
	};

	struct FAsyncState
	{
		struct FGPUStreamingRequest*	GPUStreamingRequestsPtr = nullptr;
		uint32							NumGPUStreamingRequests = 0;
		uint32							NumReadyOrSkippedPages = 0;
		bool							bUpdateActive = false;
		bool							bBuffersTransitionedToWrite = false;
	};

	struct FPendingPage
	{
	#if WITH_EDITOR
		FSharedBuffer			SharedBuffer;
		std::atomic<bool>		DCCRequestCompleted{false};
		enum class EState
		{
			None,
			DDC_Pending,
			DDC_Ready,
			DDC_Failed,
			Memory,
			Disk,
		} State;
	#endif
		FIoBuffer				RequestBuffer;
		FBulkDataBatchReadRequest Request;

		uint32					GPUPageIndex;
		FPageKey				InstallKey;
		uint32					RingBufferAllocationSize;
		uint32					BytesLeftToStream;
		uint32					RetryCount;

		FPendingPage()
		{
			Reset();
		}

		void Reset()
		{
		#if WITH_EDITOR
			SharedBuffer.Reset();
			DCCRequestCompleted.store(false, std::memory_order_relaxed);
			State = EState::None;
		#endif
			RequestBuffer = FIoBuffer();
			Request.Reset();

			GPUPageIndex = INDEX_NONE;
			InstallKey = FPageKey();
			RingBufferAllocationSize = 0;
			BytesLeftToStream = 0;
			RetryCount = 0;
		}
	};

	struct FHeapBuffer
	{
		int32							TotalUpload = 0;
		FSpanAllocator					Allocator;
		FRDGScatterUploadBuffer			UploadBuffer;
		TRefCountPtr<FRDGPooledBuffer>	DataBuffer;

		void Release()
		{
			UploadBuffer = {};
			DataBuffer = {};
		}
	};

	struct FRegisteredVirtualPage
	{
		static constexpr uint32 InvalidRegisteredPageIndex = (1u << 31) - 1u;

		uint32 Priority							= 0u;			// Priority != 0u means referenced this frame
		uint32 RegisteredPageIndex		: 31	= InvalidRegisteredPageIndex;
		uint32 bReferencedInRayTracing	: 1		= false;

		bool operator==(const FRegisteredVirtualPage&) const = default;
	};

	struct FResidentVirtualPage
	{
		uint16 ResidentPageIndex = INVALID_RESIDENT_PAGE_INDEX;

		bool operator==(const FResidentVirtualPage&) const = default;
	};

	struct FNewPageRequest
	{
		FPageKey Key;
		uint32 VirtualPageIndex = INDEX_NONE;
	};

	struct FRegisteredPage
	{
		FPageKey	Key;
		uint32		VirtualPageIndex = INDEX_NONE;
		uint8		RefCount = 0;
	};

	enum class EClasState : uint8
	{
		None,
		Requested,	// CLASes have been requested.
		Resident,	// CLASes have been built but not yet installed in the hierarchy.
		Installed,	// CLASes have been installed in the hierarchy.
	};

	// A page's contribution to the ray tracing cut bounds of its resource while its CLAS are installed, captured at upload (see InitRayTracingLeafClusters).
	struct FRayTracingLeafClusters
	{
		// Contribution to FResources::MaxRayTracingCutClusters: the clusters with the ray tracing leaf flag baked at upload,
		// or all base mesh clusters with an assembly part layout.
		uint16 NumInitial = 0;

		// Contribution to FResources::MaxRayTracingCutClustersPerAssemblyPart: the ray tracing leaf clusters of each assembly part on the page.
		// Clusters are contiguous per assembly part, so a page covers a contiguous range of parts.
		uint32 FirstAssemblyPart = 0;

		// Most pages cover one or a few parts, so this avoids a heap allocation per page install.
		// The inline elements are padded to the alignment of the secondary allocator's pointer, so up to 4 cost the same as 1.
		using FPerAssemblyPartCounts = TArray<uint16, TInlineAllocator<4>>;
		static_assert(sizeof(FPerAssemblyPartCounts) == sizeof(TArray<uint16, TInlineAllocator<1>>), "FPerAssemblyPartCounts inline elements no longer fit in the padding. Reduce the inline count.");
		FPerAssemblyPartCounts NumInitialPerAssemblyPart; // Indexed by AssemblyPartIndex - FirstAssemblyPart. Empty if the page has no assembly part clusters.

		bool operator==(const FRayTracingLeafClusters&) const = default;
	};

	struct FResidentPage
	{
		FPageKey	Key;
		uint8		MaxHierarchyDepth	= 0xFF;
		EClasState	ClasState			= EClasState::None;
		uint32		ClasDependentCount	= 0;	// Number of CLAS requested resident pages that depend on this page.
		FRayTracingLeafClusters RayTracingLeafClusters;
	};

	struct FRootPageInfo
	{
		FFixupChunk*	FixupChunk				= nullptr;
		uint8			MaxHierarchyDepth		= 0xFF;
		EClasState		ClasState				= EClasState::None;
		FRayTracingLeafClusters RayTracingLeafClusters;

		// Per-resource properties.
		// This could be moved to a separate struct, but probably isn't worth the indirection as there is typically one root page per resource.
		FResources*		Resources				= nullptr;
		uint32			RuntimeResourceID		= INDEX_NONE;
		uint32			VirtualPageRangeStart	= INDEX_NONE;	// Points to virtual address of this root page, not the first one
		uint32			NumRootPages			= INDEX_NONE;
		uint32			NumTotalPages			= INDEX_NONE;
		uint32			NumResidentRootPageClas	= 0;			// Number of root pages with CLAS resident or installed. Only maintained on the first root page of the resource.

		uint32			bInvalidResource : 1	= 0;	// Crude defensive measure against invalid DDC data and IO errors.
														// Instead of just crashing on invalid data, emit an error and stop streaming from the resource.

		bool operator==(const FRootPageInfo&) const = default;
	};

	TArray<FRootPageInfo>	RootPageInfos;
	TArray<uint8>			RootPageVersions;
	
	FHeapBuffer				ClusterPageData;	// FPackedCluster*, GeometryData { Index, Position, TexCoord, TangentX, TangentZ }*
	FHeapBuffer				Hierarchy;

	TPimplPtr<class FOrderedScatterUpdater>	ClusterScatterUpdates;
	TPimplPtr<class FOrderedScatterUpdater>	HierarchyScatterUpdates;

	TPimplPtr<class FOrderedScatterUpdater>	ClusterScatterUpdatesRT;
	TPimplPtr<class FOrderedScatterUpdater>	HierarchyScatterUpdatesRT;
	
	TPimplPtr<class FHierarchyDepthManager>	HierarchyDepthManager;
	uint32					MaxHierarchyLevels = 0;

	uint32					MaxStreamingPages = 0;
	uint32					MaxRootPages = 0;
	uint32					NumInitialRootPages = 0;
	uint32					PrevNumInitialRootPages = 0;
	int32					PrevStreamingPoolSize = 0;
	uint32					MaxPendingPages = 0;
	uint32					MaxPageInstallsPerUpdate = 0;

	uint32					NumResources = 0;
	uint32					NumPendingPages = 0;
	uint32					NextPendingPageIndex = 0;
	float					QualityScaleFactor = 1.0f;
	bool					bClusterPageDataAllocated = false;
	bool					bRayTracingClasSupported = false;

	uint32					StatNumRootPages = 0;
	uint32					StatPeakRootPages = 0;
	uint32					StatVisibleSetSize = 0;
	uint32					StatPrevUpdateTime = 0;
	uint32					StatNumAllocatedRootPages = 0;
	uint32					StatNumHierarchyNodes = 0;
	uint32					StatPeakHierarchyNodes = 0;
	float					StatStreamingPoolPercentage = 0.0f;
	
	uint64					PrevUpdateTick = 0;
	uint64					PrevUpdateFrameNumber = ~0ull;

	TArray<FResources*>					PendingAdds;

	TMultiMap<uint32, FResources*>		PersistentHashResourceMap;			// TODO: MultiMap to handle potential collisions and issues with there temporarily being two meshes with the same hash because of unordered add/remove.
	
	TMap<uint32, uint32>				ModifiedResources;					// Key = RuntimeResourceID, Value = NumResidentClusters
	TSet<uint32>						ModifiedRayTracingResources;		// RuntimeResourceIDs whose ray tracing flags on the hierarchy changed.
	TSet<uint32>						ModifiedMaxRayTracingCutClusters;	// RuntimeResourceIDs whose MaxRayTracingCutClusters changed.
	TSet<FPageInfo>						InstalledPages;
	TSet<FPageInfo>						UninstalledPages;

	FSpanAllocator						VirtualPageAllocator;
	TArray<FRegisteredVirtualPage>		RegisteredVirtualPages;

	typedef TArray<uint32, TInlineAllocator<16>> FRegisteredPageDependencies;
	TArray<FRegisteredPage>				RegisteredPages;
	TArray<FRegisteredPageDependencies>	RegisteredPageDependencies;

	TPimplPtr<class FNaniteStreamingLRU>	LRU;
	TPimplPtr<class FNaniteStreamingLRU>	LRURayTracing;

	TArray<FResidentPage>				ResidentPages;
	TArray<FFixupChunk*>				ResidentPageFixupChunks;			// Fixup information for resident streaming pages. We need to keep this around to be able to uninstall pages.
	TArray<FResidentVirtualPage>		ResidentVirtualPages;

	TSet<uint32>						PagesPendingClasInstallation;				// GPU page indices of streaming pages whose CLAS is resident but not yet installed into the hierarchy.
	TSet<uint32>						ResourcesPendingRootClasInstallation;		// First root page index of resources whose root page CLAS are all resident but not yet installed into the hierarchy.
#if !UE_BUILD_SHIPPING
	TMap<uint32, int32>					DelayedPageInstalls;						// GPU page index -> remaining updates.
#endif

	TArray<FNewPageRequest>				RequestedNewPages;
	TArray<uint32>						RequestedRegisteredPages;

	uint32								NumRequestedPagesRayTracing = 0;
	uint32								NumRequestedClustersRayTracing = 0;

	TArray<FPendingPage>				PendingPages;
	TArray<uint8>						PendingPageStagingMemory;
	TPimplPtr<FRingBufferAllocator>		PendingPageStagingAllocator;
	
	TPimplPtr<class FStreamingPageUploader>	PageUploader;
	TPimplPtr<class FReadbackManager>	ReadbackManager;

	TPimplPtr<class FQualityScalingManager>		QualityScalingManager;

	FGraphEventArray					AsyncTaskEvents;
	FAsyncState							AsyncState;

#if WITH_EDITOR
	UE::DerivedData::FRequestOwner*		RequestOwner;

	uint64								PageRequestRecordHandle = (uint64)-1;
	TMap<FPageKey, uint32>				PageRequestRecordMap;

	TMap<uint32, FResourceEditorInfo>	ResourceEditorInfos;				// Key = RuntimeResourceID of a registered resource.
#endif
	TArray<uint32>						PendingExplicitRequests;
	TArray<FResourcePrefetch>			PendingResourcePrefetches;

	// Transient lifetime, but persisted to reduce allocations
	TArray<FStreamingRequest>			PrioritizedRequestsHeap;
	TArray<uint32>						GPUPageDependencies;
	TArray<FPageKey>					SelectedPages;

	bool AddRequest(uint32 RuntimeResourceID, uint32 PageIndex, uint32 VirtualPageIndex, uint32 Priority, bool bReferencedInRayTracing);
	bool AddRequest(uint32 RuntimeResourceID, uint32 PageIndex, uint32 Priority, bool bReferencedInRayTracing);
	void AddPendingGPURequests();
	void AddPendingExplicitRequests();
	void AddPendingResourcePrefetchRequests();
	void AddParentRequests();
	void AddParentRegisteredRequestsRecursive(uint32 RegisteredPageIndex, uint32 Priority, bool bReferencedInRayTracing);
	void AddParentNewRequestsRecursive(const FResources& Resources, uint32 RuntimeResourceID, uint32 PageIndex, uint32 VirtualPageRangeStart, uint32 Priority, bool bReferencedInRayTracing);

	FRootPageInfo*	GetRootPage(uint32 RuntimeResourceID);
	FResources*		GetResources(uint32 RuntimeResourceID);

	void SelectHighestPriorityPagesAndUpdateLRU(uint32 MaxSelectedPages);

	void RegisterStreamingPage(uint32 RegisteredPageIndex, const FPageKey& Key);
	void UnregisterStreamingPage(const FPageKey& Key);

	void MoveToEndOfLRUList(uint32 RegisteredPageIndex, bool bReferencedInRayTracing);
	void CompactLRU();
	void VerifyLRU();

	void ApplyFixups(const FFixupChunk& FixupChunk, FResources& Resources, const TSet<uint32>* NoWriteGPUPages, uint32 NumStreamingPages, uint32 PageToExclude, uint32 VirtualPageRangeStart, bool bUninstall, bool bAllowReconsider, bool bAllowReinstall, bool bRayTracing);
	void VerifyFixupState();
#if DO_CHECK
	void VerifyRayTracingGroupFixups();
	void VerifyRayTracingRootPageClasState();
#endif

	bool ArePagesCommitted(const FResources& Resources, FPageRangeKey PageRangeKey, uint32 PageToExclude, uint32 VirtualPageRangeStart, bool bRayTracing);
	bool ArePageDependenciesCommitted(const FResources& Resources, uint32 PageIndex, uint32 VirtualPageRangeStart, bool bRayTracing);

	void ForEachResidentPageInDependencyOrder(uint32 NumStreamingPages, TFunctionRef<void(uint32 GPUPageIndex)> Func);

	void ProcessNewResources(FRDGBuilder& GraphBuilder, FRDGBuffer* ClusterPageDataBuffer);
	FRDGBuffer* ResizePoolAllocationIfNeeded(FRDGBuilder& GraphBuilder);
	
	uint32 DetermineReadyOrSkippedPages(uint32& TotalPageSize);
	void InstallReadyPages(uint32 NumReadyOrSkippedPages);
	
	void UninstallResidentPage(uint32 GPUPageIndex, uint32 NumStreamingPages, const TSet<uint32>* NoWriteGPUPages, bool bApplyFixup);
	void UninstallAllResidentPages(uint32 NumStreamingPages);
	void UninstallAllRootPageClas();

	// Enumerate the currently-resident (streaming) dependency pages of Resources[PageIndex].
	void ForEachResidentDependency(const FResources& Resources, uint32 PageIndex, uint32 VirtualPageRangeStart, TFunctionRef<void(uint32 DependencyResidentPageIndex)> Func);

	// Adjust ClasDependentCount of a page's (streaming) dependencies.
	void AdjustClasDependentCounts(const FResources& Resources, uint32 PageIndex, uint32 VirtualPageRangeStart, bool bIncrement);
	// AssemblyPartIndex is INDEX_NONE for the base mesh (see FResources::GetAssemblyPartIndex).
	void AdjustMaxRayTracingCutClusters(FResources& Resources, int32 AssemblyPartIndex, int32 Delta);
	// Adds (bInstall) or removes a page's initial ray tracing leaf clusters to/from the resource's ray tracing cut bounds.
	void AdjustPageMaxRayTracingCutClusters(FResources& Resources, const FRayTracingLeafClusters& RayTracingLeafClusters, bool bInstall);
	static FRayTracingLeafClusters InitRayTracingLeafClusters(const FResources& Resources, uint32 PageIndex, const uint8* SrcPageData, uint32 NumClusters);
#if !UE_BUILD_SHIPPING
	bool IsRayTracingPageInstallDelayed(uint32 GPUPageIndex, bool bDelayableRootPage);
#endif
	
	void ResetStreamingStateCPU();
	void UpdatePageConfiguration();
	

	void AsyncUpdate();

#if NANITE_SANITY_CHECK_STREAMING_REQUESTS
	void SanityCheckStreamingRequests(const struct FGPUStreamingRequest* StreamingRequestsPtr, const uint32 NumStreamingRequests);
#endif

#if WITH_EDITOR
	void RecordGPURequests();
	UE::DerivedData::FCacheGetChunkRequest BuildDDCRequest(const FResources& Resources, const FPageStreamingState& PageStreamingState, const uint32 PendingPageIndex);
	void RequestDDCData(TConstArrayView<UE::DerivedData::FCacheGetChunkRequest> DDCRequests);
#endif
};

extern UE_API TGlobalResource< FStreamingManager > GStreamingManager;

} // namespace Nanite

#undef UE_API