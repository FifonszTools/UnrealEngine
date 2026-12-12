// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "IO/IoHash.h"
#include "Matrix3x4.h"
#include "NaniteDefinitions.h"
#include "Serialization/BulkData.h"
#include "Templates/DontCopy.h"
#include "Templates/PimplPtr.h"

#include <atomic>

#if WITH_EDITOR
#include "DerivedDataCacheKeyProxy.h"
#endif

struct FResourceSizeEx;

namespace UE::DerivedData { class FRequestOwner; }

namespace Nanite
{

struct FPackedHierarchyNode
{
	FVector4f		LODBounds[NANITE_MAX_BVH_NODE_FANOUT];
	
	struct
	{
		FVector3f	BoxBoundsCenter;
		uint32		MinLODError_MaxParentLODError;
	} Misc0[NANITE_MAX_BVH_NODE_FANOUT];

	struct
	{
		FVector3f	BoxBoundsExtent;
		uint32		ChildStartReference;
	} Misc1[NANITE_MAX_BVH_NODE_FANOUT];
	
	struct
	{
		uint32		ResourcePageRangeKey;
		uint32 		GroupPartSize_AssemblyPartIndex;
		uint32		NumBones_BoneIndicesOffset;	// BoneIndicesOffset (in dwords): NANITE_HIERARCHY_BONE_INDICES_OFFSET_BITS, NumBones: NANITE_HIERARCHY_NUM_BONES_BITS
	} Misc2[NANITE_MAX_BVH_NODE_FANOUT];
};

// These are expected to match up
static_assert(NANITE_HIERARCHY_NODE_SLICE_SIZE_DWORDS == sizeof(FPackedHierarchyNode) / 4);

inline uint32 GetBits(uint32 Value, uint32 NumBits, uint32 Offset)
{
	uint32 Mask = (1u << NumBits) - 1u;
	return (Value >> Offset) & Mask;
}

inline void SetBits(uint32& Value, uint32 Bits, uint32 NumBits, uint32 Offset)
{
	uint32 Mask = (1u << NumBits) - 1u;
	check(Bits <= Mask);
	Mask <<= Offset;
	Value = (Value & ~Mask) | (Bits << Offset);
}

struct FPageStreamingState
{
	uint32			BulkOffset;
	uint32			BulkSize;
	uint32			PageSize;
	uint32			DependenciesStart;
	uint16			DependenciesNum;
	uint8			MaxHierarchyDepth;
	uint8			Flags;
};

struct FPageRangeKey
{
	uint32 Value = NANITE_PAGE_RANGE_KEY_EMPTY_RANGE;

	FORCEINLINE FPageRangeKey() {};
	FORCEINLINE explicit FPageRangeKey(uint32 InValue) : Value(InValue) {}
	FORCEINLINE FPageRangeKey(uint32 StartIndex, uint32 Count, bool bMultiRange, bool bHasStreamingPages)
	{
		Value = NANITE_PAGE_RANGE_KEY_EMPTY_RANGE;
		if (Count > 0)
		{
			check(StartIndex <= NANITE_PAGE_RANGE_KEY_MAX_INDEX);
			check(Count <= NANITE_PAGE_RANGE_KEY_MAX_COUNT);
			Value = Count |
				(StartIndex << NANITE_PAGE_RANGE_KEY_COUNT_BITS) |
				(bMultiRange ? NANITE_PAGE_RANGE_KEY_FLAG_MULTI_RANGE : 0) |
				(bHasStreamingPages ? NANITE_PAGE_RANGE_KEY_FLAG_HAS_STREAMING_PAGES : 0);
		}
	}


	FORCEINLINE bool IsEmpty() const { return GetNumPagesOrRanges() == 0; }
	FORCEINLINE uint32 GetNumPagesOrRanges() const { return Value & NANITE_PAGE_RANGE_KEY_COUNT_MASK; }
	FORCEINLINE uint32 GetStartIndex() const { return (Value >> NANITE_PAGE_RANGE_KEY_COUNT_BITS) & NANITE_PAGE_RANGE_KEY_INDEX_MASK; }
	FORCEINLINE bool IsMultiRange() const { return (Value & NANITE_PAGE_RANGE_KEY_FLAG_MULTI_RANGE) != 0; }
	FORCEINLINE bool HasStreamingPages() const { return (Value & NANITE_PAGE_RANGE_KEY_FLAG_HAS_STREAMING_PAGES) != 0; }

	FORCEINLINE bool operator==(FPageRangeKey Other) const { return Value == Other.Value; }
	FORCEINLINE bool operator!=(FPageRangeKey Other) const { return Value != Other.Value; }

	bool RemoveRootPages(uint32 NumRootPages)
	{
		if (!IsEmpty() && !IsMultiRange())
		{
			uint32 StartPage = GetStartIndex();
			uint32 NumPages = GetNumPagesOrRanges();
			if (StartPage < NumRootPages)
			{
				NumPages = (uint32)FMath::Max((int32)NumPages - (int32)(NumRootPages - StartPage), 0);
				*this = FPageRangeKey(NumRootPages, NumPages, false, true);
				return true;
			}
		}
		return false;
	}
};

struct FResources
{
	// Persistent State
	TArray< uint8 >					RootData;			// Root pages are loaded on resource load, so we always have something to draw.
	FByteBulkData					StreamablePages;	// Remaining pages are streamed on demand.
	TArray< FPackedHierarchyNode >	HierarchyNodes;
	TArray< uint32 >				HierarchyRootOffsets;
	TArray< FPageStreamingState >	PageStreamingStates;
	TArray< uint16 >				PageDependencies;
	TArray< FMatrix3x4 >			AssemblyTransforms;
	TArray< uint32 >				AssemblyBoneAttachmentData;
	TArray< uint32 >				BoneIndices;
	TArray< FPageRangeKey >			PageRangeLookup;	// Dictionary of page ranges relevant to streaming requests and fixups
	TArray< uint32 >				AssemblyPartFirstClusters;	// Per assembly part: first cluster (PackAssemblyPartClusterLocation). Clusters are contiguous per part, base mesh first.
	TArray< uint32 >				AssemblyPartFirstTransforms;	// Per assembly part: first assembly transform. Transforms are contiguous per part.
	FBoxSphereBounds3f 				MeshBounds			= FBoxSphereBounds3f(ForceInit);
	uint32							NumRootPages		= 0;
	int32							PositionPrecision	= 0;
	int32							NormalPrecision		= 0;
	int32							TangentPrecision	= 0;
	uint32							NumInputTriangles	= 0;
	uint32							NumInputCurves		= 0;
	uint32							NumInputVertices	= 0;
	uint32							NumClusters			= 0;
	uint32							ResourceFlags		= 0;
	uint64							VoxelMaterialsMask	= 0;

	// Runtime State
	uint32	RuntimeResourceID		= MAX_uint32;
	uint32	HierarchyOffset			= MAX_uint32;
	uint32	AssemblyTransformOffset	= MAX_uint32;
	int32	RootPageIndex			= INDEX_NONE;
	uint32	NumHierarchyNodes		= 0;
	uint32	NumHierarchyDwords		= 0;
	uint32	NumResidentClusters		= 0;
	uint32	MaxRayTracingCutClusters	= 0;	// Upper bound of the clusters the base mesh ray tracing cut can emit from the CLAS-installed pages. Without an assembly part layout, the base mesh is the whole resource.
	TArray< uint32 >	MaxRayTracingCutClustersPerAssemblyPart;	// Upper bound of the clusters the cut of each instance of an assembly part can emit (see GetAssemblyPartIndex). Empty without an assembly part layout.
	uint32	NumAssemblyTransforms	= 0;
	uint32	PersistentHash			= NANITE_INVALID_PERSISTENT_HASH;

#if WITH_EDITOR
	FString							ResourceName;
	/**
	 * Cache key (bucket + hash) of the record holding this resource's streaming pages under the
	 * "NaniteStreamingData" value; assigned by the owning asset's cache code. Carrying the full
	 * key lets different asset types store their Nanite data in their own buckets while sharing
	 * the streaming manager's chunk-fetch path.
	 */
	UE::DerivedData::FCacheKeyProxy	DDCKey;
	FIoHash							DDCRawHash;
private:
	TDontCopy<TPimplPtr<UE::DerivedData::FRequestOwner>> DDCRequestOwner;

	enum class EDDCRebuildState : uint8
	{
		Initial,
		InitialAfterFailed,
		Pending,
		Succeeded,
		Failed,
	};
	static bool IsInitialState(EDDCRebuildState State)
	{
		return State == EDDCRebuildState::Initial || State == EDDCRebuildState::InitialAfterFailed;
	}

	struct FDDCRebuildState
	{
		std::atomic<EDDCRebuildState> State = EDDCRebuildState::Initial;

		FDDCRebuildState() = default;
		FDDCRebuildState(const FDDCRebuildState&) {}
		FDDCRebuildState& operator=(const FDDCRebuildState&) { check(IsInitialState(EDDCRebuildState::Initial)); return *this; }
	};

	FDDCRebuildState		DDCRebuildState;

	/** Begins an async rebuild of the bulk data from the cache. Must be paired with EndRebuildBulkDataFromCache. */
	ENGINE_API void BeginRebuildBulkDataFromCache(const UObject* Owner);
	/** Ends an async rebuild of the bulk data from the cache. May block if poll has not returned true. */
	ENGINE_API void EndRebuildBulkDataFromCache();
public:
	ENGINE_API void DropBulkData();

	UE_DEPRECATED(5.1, "Use RebuildBulkDataFromCacheAsync instead.")
	ENGINE_API void RebuildBulkDataFromDDC(const UObject* Owner);

	ENGINE_API bool HasBuildFromDDCError() const;
	ENGINE_API void SetHasBuildFromDDCError(bool bHasError);

	/** Requests (or polls) an async operation that rebuilds the streaming bulk data from the cache.
		If a rebuild is already in progress, the call will just poll the pending operation.
		If true is returned, the operation is complete and it is safe to access the streaming data.
		If false is returned, the operation has not yet completed.
		The operation can fail, which is indicated by the value of bFailed. */
	ENGINE_API bool RebuildBulkDataFromCacheAsync(const UObject* Owner, bool& bFailed);
#endif

	ENGINE_API void InitResources(const UObject* Owner);
	ENGINE_API bool ReleaseResources();

	ENGINE_API void Serialize(FArchive& Ar, UObject* Owner, bool bCooked);
	ENGINE_API bool HasStreamingData() const;

	void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const;
	bool IsRootPage(uint32 PageIndex) const { return PageIndex < NumRootPages; }

	bool HasAssemblyPartLayout() const { return (ResourceFlags & NANITE_RESOURCE_FLAG_HAS_ASSEMBLY_PART_LAYOUT) != 0u; }

	/** Number of assembly parts described by the assembly part layout. 0 without one. */
	uint32 GetNumAssemblyParts() const
	{
		return uint32(AssemblyPartFirstClusters.Num());
	}

	static uint32 PackAssemblyPartClusterLocation(uint32 PageIndex, uint32 ClusterIndex)
	{
		check(PageIndex < (1u << (32 - NANITE_MAX_CLUSTERS_PER_PAGE_BITS)) && ClusterIndex < (1u << NANITE_MAX_CLUSTERS_PER_PAGE_BITS));
		return (PageIndex << NANITE_MAX_CLUSTERS_PER_PAGE_BITS) | ClusterIndex;
	}

	/** Assembly part a cluster belongs to, or INDEX_NONE for base mesh clusters. Always INDEX_NONE without an assembly part layout. */
	ENGINE_API int32 GetAssemblyPartIndex(uint32 PageIndex, uint32 ClusterIndex) const;

	/** Assembly part instanced by an assembly transform. Requires an assembly part layout. */
	ENGINE_API uint32 GetAssemblyPartIndexForTransform(uint32 AssemblyTransformIndex) const;

	/** Performs a truth check for all pages in a page range, potentially using the lookup when the key denotes multiple page
		ranges (range of ranges). NOTE: Iteration is terminated if `Func` returns false. */
	template<typename TFunc>
	bool TrueForAllPages(FPageRangeKey PageRangeKey, const TFunc& Func, bool bStreamingPagesOnly = false) const;
	template<typename TFunc>
	void ForEachPage(FPageRangeKey PageRangeKey, const TFunc& Func, bool bStreamingPagesOnly = false) const;
	ENGINE_API bool IsValidPageRangeKey(FPageRangeKey PageRangeKey) const;

private:
	ENGINE_API void SerializeInternal(FArchive& Ar, UObject* Owner, bool bCooked);
};

template<typename TFunc>
bool FResources::TrueForAllPages(FPageRangeKey PageRangeKey, const TFunc& Func, bool bStreamingPagesOnly) const
{
	if (bStreamingPagesOnly)
	{
		if (!PageRangeKey.HasStreamingPages())
		{
			return true;
		}
		PageRangeKey.RemoveRootPages(NumRootPages);
	}
	
	if (PageRangeKey.IsMultiRange())
	{
		const uint32 NumRanges = PageRangeKey.GetNumPagesOrRanges();
		for (uint32 i = 0; i < NumRanges; i++)
		{
			const FPageRangeKey PageRange = PageRangeLookup[PageRangeKey.GetStartIndex() + i];
			check(!PageRange.IsEmpty() && !PageRange.IsMultiRange()); // sanity check valid range of pages
			if (!TrueForAllPages(PageRange, Func, bStreamingPagesOnly))
			{
				return false;
			}
		}
	}
	else
	{
		uint32 StartPage = PageRangeKey.GetStartIndex();
		uint32 NumPages = PageRangeKey.GetNumPagesOrRanges();
		for (uint32 i = 0; i < NumPages; ++i)
		{
			const uint32 PageIndex = StartPage + i;
			if (!Func(PageIndex))
			{
				return false;
			}
		}
	}

	return true;
}

template<typename TFunc>
void FResources::ForEachPage(FPageRangeKey PageRangeKey, const TFunc& Func, bool bStreamingPagesOnly) const
{
	TrueForAllPages(PageRangeKey, [&Func](uint32 PageIndex) { Func(PageIndex); return true; }, bStreamingPagesOnly);
}

} // namespace Nanite

ENGINE_API void ClearNaniteResources(TPimplPtr<Nanite::FResources>& InResources);
ENGINE_API void InitNaniteResources(TPimplPtr<Nanite::FResources>& InResources, bool bRecreate = false);

ENGINE_API uint64 GetNaniteResourcesSize(const TPimplPtr<Nanite::FResources>& InResources);
ENGINE_API void GetNaniteResourcesSizeEx(const TPimplPtr<Nanite::FResources>& InResources, FResourceSizeEx& CumulativeResourceSize);

ENGINE_API uint64 GetNaniteResourcesSize(const Nanite::FResources& InResources);
ENGINE_API void GetNaniteResourcesSizeEx(const Nanite::FResources& InResources, FResourceSizeEx& CumulativeResourceSize);
