// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rendering/NaniteResourceData.h"

#include "Algo/BinarySearch.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "RenderUtils.h"
#include "StripDataFlags.h"

namespace Nanite
{

static FArchive& operator<<(FArchive& Ar, FPackedHierarchyNode& Node)
{
	for (uint32 i = 0; i < NANITE_MAX_BVH_NODE_FANOUT; i++)
	{
		Ar << Node.LODBounds[ i ];
		Ar << Node.Misc0[ i ].BoxBoundsCenter;
		Ar << Node.Misc0[ i ].MinLODError_MaxParentLODError;
		Ar << Node.Misc1[ i ].BoxBoundsExtent;
		Ar << Node.Misc1[ i ].ChildStartReference;
		Ar << Node.Misc2[ i ].ResourcePageRangeKey;
		Ar << Node.Misc2[ i ].GroupPartSize_AssemblyPartIndex;
		Ar << Node.Misc2[ i ].NumBones_BoneIndicesOffset;
	}

	return Ar;
}

static FArchive& operator<<( FArchive& Ar, FPageStreamingState& PageStreamingState )
{
	Ar << PageStreamingState.BulkOffset;
	Ar << PageStreamingState.BulkSize;
	Ar << PageStreamingState.PageSize;
	Ar << PageStreamingState.DependenciesStart;
	Ar << PageStreamingState.DependenciesNum;
	Ar << PageStreamingState.MaxHierarchyDepth;
	Ar << PageStreamingState.Flags;
	return Ar;
}

static FArchive& operator<<( FArchive& Ar, FPageRangeKey& PageRangeKey )
{
	Ar << PageRangeKey.Value;
	return Ar;
}

void FResources::Serialize(FArchive& Ar, UObject* Owner, bool bCooked, bool bCookStreamablePagesAsOptional)
{
	// Note: this is all derived data, native versioning is not needed, but be sure to bump NANITE_DERIVEDDATA_VER when modifying!
	// The exception is data gated by a resource flag (see NANITE_RESOURCE_FLAG_HAS_ASSEMBLY_PART_LAYOUT): data without the flag keeps its layout,
	// so only assets that can produce the new data need a new DDC key.
	FStripDataFlags StripFlags( Ar, 0 );
	if( !StripFlags.IsAudioVisualDataStripped() )
	{
		const ITargetPlatform* CookingTarget = (Ar.IsSaving() && bCooked) ? Ar.CookingTarget() : nullptr;
		if (PageStreamingStates.Num() > 0 && CookingTarget != nullptr && !DoesTargetPlatformSupportNanite(CookingTarget))
		{
			// Cook out the Nanite resources for platforms that don't support it.
			FResources Dummy;
			Dummy.SerializeInternal(Ar, Owner, bCooked, bCookStreamablePagesAsOptional);
		}
		else
		{
			SerializeInternal(Ar, Owner, bCooked, bCookStreamablePagesAsOptional);
		}
	}
}

void FResources::SerializeInternal(FArchive& Ar, UObject* Owner, bool bCooked, bool bCookStreamablePagesAsOptional)
{
	uint32 StoredResourceFlags;
	if (Ar.IsSaving() && bCooked)
	{
		// Disable DDC store when saving out a cooked build
		StoredResourceFlags = ResourceFlags & ~NANITE_RESOURCE_FLAG_STREAMING_DATA_IN_DDC;
		Ar << StoredResourceFlags;
	}
	else
	{
		Ar << ResourceFlags;
		StoredResourceFlags = ResourceFlags;
	}

	if (StoredResourceFlags & NANITE_RESOURCE_FLAG_STREAMING_DATA_IN_DDC)
	{
#if !WITH_EDITOR
		checkf(false, TEXT("DDC streaming should only happen in editor"));
#endif
	}
	else
	{
		check(Ar.IsObjectReferenceCollector() || !HasStreamingData() || StreamablePages.GetBulkDataSize() > 0);

		const bool bOptional = bCooked && Ar.IsSaving() && bCookStreamablePagesAsOptional;
		const uint32 OriginalBulkDataFlags = StreamablePages.GetBulkDataFlags();
		if (bOptional)
		{
			StreamablePages.SetBulkDataFlags(BULKDATA_OptionalPayload);
		}

#if UE_ENABLE_BULKDATA_PAYLOAD_TAGGING
		FBulkDataMetaDataScope TaggedMetaData(Ar);
		if (TaggedMetaData.IsActive())
		{
			TaggedMetaData.SetCallback([](TArray<FBulkDataMetaDataScope::FMetaData>& MetaData)
				{
					MetaData.Emplace(TEXT("Nanite"), TEXT("true"));
				});
		}
#endif //UE_ENABLE_BULKDATA_PAYLOAD_TAGGING

		StreamablePages.Serialize(Ar, Owner, 0);

		if (bOptional)
		{
			StreamablePages.ResetBulkDataFlags(OriginalBulkDataFlags);
		}
	}

	Ar << RootData;
	Ar << PageStreamingStates;
	Ar << HierarchyNodes;
	Ar << HierarchyRootOffsets;
	Ar << PageDependencies;
	Ar << AssemblyTransforms;
	Ar << AssemblyBoneAttachmentData;
	Ar << BoneIndices;
	Ar << PageRangeLookup;
	Ar << MeshBounds;
	Ar << NumRootPages;
	Ar << PositionPrecision;
	Ar << NormalPrecision;
	Ar << NumInputTriangles;
	Ar << NumInputVertices;
	Ar << NumClusters;
	Ar << VoxelMaterialsMask;
	Ar << NumInputCurves;

	if (StoredResourceFlags & NANITE_RESOURCE_FLAG_HAS_ASSEMBLY_PART_LAYOUT)
	{
		Ar << AssemblyPartFirstClusters;
		Ar << AssemblyPartFirstTransforms;
	}
	else if (Ar.IsLoading())
	{
		AssemblyPartFirstClusters.Reset();
		AssemblyPartFirstTransforms.Reset();
	}
}

bool FResources::HasStreamingData() const
{
	return (uint32)PageStreamingStates.Num() > NumRootPages;
}

int32 FResources::GetAssemblyPartIndex(uint32 PageIndex, uint32 ClusterIndex) const
{
	// Clusters are contiguous per part with the base mesh first, so the part is the last one starting at or before the cluster.
	// A part without clusters shares its start with the next part, and UpperBound skips past it.
	return int32(Algo::UpperBound(AssemblyPartFirstClusters, PackAssemblyPartClusterLocation(PageIndex, ClusterIndex))) - 1;
}

uint32 FResources::GetAssemblyPartIndexForTransform(uint32 AssemblyTransformIndex) const
{
	check(HasAssemblyPartLayout());
	const int32 AssemblyPartIndex = int32(Algo::UpperBound(AssemblyPartFirstTransforms, AssemblyTransformIndex)) - 1;
	check(AssemblyPartIndex >= 0);
	return uint32(AssemblyPartIndex);
}

void FResources::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) const
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(*this));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(RootData.GetAllocatedSize());
	if (StreamablePages.IsBulkDataLoaded())
	{
		CumulativeResourceSize.AddDedicatedSystemMemoryBytes(StreamablePages.GetBulkDataSize());
	}
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(HierarchyNodes.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(HierarchyRootOffsets.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(PageStreamingStates.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(PageDependencies.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(AssemblyTransforms.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(AssemblyBoneAttachmentData.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(AssemblyPartFirstClusters.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(AssemblyPartFirstTransforms.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(MaxRayTracingCutClustersPerAssemblyPart.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(PageRangeLookup.GetAllocatedSize());
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(BoneIndices.GetAllocatedSize());
}

bool FResources::IsValidPageRangeKey(FPageRangeKey PageRangeKey) const
{
	if (PageRangeKey.IsEmpty())
	{
		// Empty keys are valid
		return true;
	}
	if (PageRangeKey.IsMultiRange())
	{
		// Key is valid if its range fits inside the lookup
		return PageRangeLookup.IsValidIndex(PageRangeKey.GetStartIndex()) &&
			int32(PageRangeKey.GetStartIndex() + PageRangeKey.GetNumPagesOrRanges()) <= PageRangeLookup.Num();
	}
	else
	{
		// Key is valid if its range fits within page count
		return PageStreamingStates.IsValidIndex(PageRangeKey.GetStartIndex()) &&
			int32(PageRangeKey.GetStartIndex() + PageRangeKey.GetNumPagesOrRanges()) <= PageStreamingStates.Num();
	}
}

} // namespace Nanite

void ClearNaniteResources(TPimplPtr<Nanite::FResources>& InResources)
{
	InitNaniteResources(InResources, false /* recreate */);
	*InResources = {};
}

void InitNaniteResources(TPimplPtr<Nanite::FResources>& InResources, bool bRecreate)
{
	if (!InResources.IsValid() || bRecreate)
	{
		InResources = MakePimpl<Nanite::FResources>();
	}
}

uint64 GetNaniteResourcesSize(const TPimplPtr<Nanite::FResources>& InResources)
{
	if (InResources.IsValid())
	{
		return GetNaniteResourcesSize(*InResources);
	}

	return 0;
}

uint64 GetNaniteResourcesSize(const Nanite::FResources& InResources)
{
	uint64 ResourcesSize = 0;
	ResourcesSize += InResources.RootData.GetAllocatedSize();
	ResourcesSize += InResources.HierarchyNodes.GetAllocatedSize();
	ResourcesSize += InResources.HierarchyRootOffsets.GetAllocatedSize();
	ResourcesSize += InResources.PageStreamingStates.GetAllocatedSize();
	ResourcesSize += InResources.PageDependencies.GetAllocatedSize();
	return ResourcesSize;
}

void GetNaniteResourcesSizeEx(const TPimplPtr<Nanite::FResources>& InResources, FResourceSizeEx& CumulativeResourceSize)
{
	if (InResources.IsValid())
	{
		GetNaniteResourcesSizeEx(*InResources.Get(), CumulativeResourceSize);
	}
}

void GetNaniteResourcesSizeEx(const Nanite::FResources& InResources, FResourceSizeEx& CumulativeResourceSize)
{
	InResources.GetResourceSizeEx(CumulativeResourceSize);
}
