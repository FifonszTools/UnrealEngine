// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	SparseVolumeTexture.cpp: SparseVolumeTexture implementation.
=============================================================================*/

#include "SparseVolumeTexture/SparseVolumeTexture.h"

#include "GlobalRenderResources.h"
#include "Misc/SecureHash.h"
#include "RenderingAvailable.h"
#include "RenderingThread.h"
#include "Serialization/BulkDataReader.h"
#include "Serialization/BulkDataWriter.h"
#include "Serialization/LargeMemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Shader/ShaderTypes.h"
#include "SparseVolumeTexture/ISparseVolumeTextureBuildHost.h"
#include "SparseVolumeTexture/ISparseVolumeTextureHost.h"
#include "SparseVolumeTexture/ISparseVolumeTextureStreamingManager.h"
#include "SparseVolumeTexture/SparseVolumeTextureData.h"
#include "SparseVolumeTexture/SparseVolumeTextureUtility.h"
#include "StripDataFlags.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SparseVolumeTexture)

DEFINE_LOG_CATEGORY_STATIC(LogSparseVolumeTexture, Log, All);

////////////////////////////////////////////////////////////////////////////////////////////////

FArchive& operator<<(FArchive& Ar, UE::SVT::FMipLevelStreamingInfo& MipLevelStreamingInfo)
{
	Ar << MipLevelStreamingInfo.BulkOffset;
	Ar << MipLevelStreamingInfo.BulkSize;
	Ar << MipLevelStreamingInfo.PageTableOffset;
	Ar << MipLevelStreamingInfo.PageTableSize;
	Ar << MipLevelStreamingInfo.OccupancyBitsOffset;
	Ar << MipLevelStreamingInfo.OccupancyBitsSize;
	Ar << MipLevelStreamingInfo.TileDataOffsetsOffset;
	Ar << MipLevelStreamingInfo.TileDataOffsetsSize;
	Ar << MipLevelStreamingInfo.TileDataOffset;
	Ar << MipLevelStreamingInfo.TileDataSize;
	Ar << MipLevelStreamingInfo.NumPhysicalTiles;
	return Ar;
}

FArchive& operator<<(FArchive& Ar, UE::SVT::FHeader& Header)
{
	Ar << Header.VirtualVolumeResolution;
	Ar << Header.VirtualVolumeAABBMin;
	Ar << Header.VirtualVolumeAABBMax;
	Ar << Header.PageTableVolumeResolution;
	Ar << Header.PageTableVolumeAABBMin;
	Ar << Header.PageTableVolumeAABBMax;
	UE::SVT::Private::SerializeEnumAs<uint8>(Ar, Header.AttributesFormats[0]);
	UE::SVT::Private::SerializeEnumAs<uint8>(Ar, Header.AttributesFormats[1]);
	Ar << Header.FallbackValues[0];
	Ar << Header.FallbackValues[1];
	return Ar;
}

FArchive& operator<<(FArchive& Ar, UE::SVT::FPageTopology::FMip& Mip)
{
	Ar << Mip.PageOffset;
	Ar << Mip.PageCount;
	return Ar;
}

////////////////////////////////////////////////////////////////////////////////////////////////

namespace UE
{
namespace SVT
{

static int32 ComputeNumMipLevels(const FIntVector3& InVirtualVolumeMin, const FIntVector3& InVirtualVolumeMax)
{
	FHeader DummyHeader(InVirtualVolumeMin, InVirtualVolumeMax, PF_Unknown, PF_Unknown, FVector4f(), FVector4f());
	int32 Levels = 1;
	FIntVector3 PageTableResolution = DummyHeader.PageTableVolumeResolution;
	while (PageTableResolution.X > 1 || PageTableResolution.Y > 1 || PageTableResolution.Z > 1)
	{
		PageTableResolution /= 2;
		++Levels;
	}
	return Levels;
};

#if WITH_EDITOR
static ISparseVolumeTextureBuildHost* GSparseVolumeTextureBuildHost = nullptr;

void SetSparseVolumeTextureBuildHost(ISparseVolumeTextureBuildHost* Host)
{
	GSparseVolumeTextureBuildHost = Host;
}

static ISparseVolumeTextureBuildHost& GetSparseVolumeTextureBuildHost()
{
	checkf(GSparseVolumeTextureBuildHost, TEXT("RenderCooker registers the SparseVolumeTexture build host. It must be loaded before SparseVolumeTexture source data is used."));
	return *GSparseVolumeTextureBuildHost;
}
#endif

// The resolution of a page table covering [PageTableAABBMin, PageTableAABBMax), rounded up to a power of two per axis in
// order to fit all mips of the page table into the physical mips of the texture resource. For a frame without voxels the
// OpenVDB importer sets VirtualVolumeAABBMin to INT32_MAX and VirtualVolumeAABBMax to INT32_MIN, so the page table AABB
// derived from them is inverted and Extent is negative. Clamping each axis of Extent to at least 1 gives such a frame a
// 1x1x1 page table, whose one entry is 0 (the null tile); FDerivedTextureData::Build reads that entry.
static FIntVector3 GetPowerOfTwoPageTableResolution(const FIntVector3& PageTableAABBMin, const FIntVector3& PageTableAABBMax)
{
	const FIntVector3 Extent = PageTableAABBMax - PageTableAABBMin;
	return FIntVector3(
		(int32)FMath::RoundUpToPowerOfTwo((uint32)FMath::Max(Extent.X, 1)),
		(int32)FMath::RoundUpToPowerOfTwo((uint32)FMath::Max(Extent.Y, 1)),
		(int32)FMath::RoundUpToPowerOfTwo((uint32)FMath::Max(Extent.Z, 1)));
}

FHeader::FHeader(const FIntVector3& AABBMin, const FIntVector3& AABBMax, EPixelFormat FormatA, EPixelFormat FormatB, const FVector4f& FallbackValueA, const FVector4f& FallbackValueB)
{
	VirtualVolumeAABBMin = AABBMin;
	VirtualVolumeAABBMax = AABBMax;
	VirtualVolumeResolution = VirtualVolumeAABBMax - VirtualVolumeAABBMin;

	PageTableVolumeAABBMin = VirtualVolumeAABBMin / SPARSE_VOLUME_TILE_RES;
	PageTableVolumeAABBMax = (VirtualVolumeAABBMax + FIntVector3(SPARSE_VOLUME_TILE_RES - 1)) / SPARSE_VOLUME_TILE_RES;
	PageTableVolumeResolution = GetPowerOfTwoPageTableResolution(PageTableVolumeAABBMin, PageTableVolumeAABBMax);
	PageTableVolumeAABBMax = PageTableVolumeAABBMin + PageTableVolumeResolution;

	AttributesFormats[0] = FormatA;
	AttributesFormats[1] = FormatB;

	FallbackValues[0] = FallbackValueA;
	FallbackValues[1] = FallbackValueB;
}

void FHeader::UpdatePageTableFromGlobalNumMipLevels(int32 NumMipLevelsGlobal)
{
	check(NumMipLevelsGlobal < 32);
	const int32 Alignment = 1 << (NumMipLevelsGlobal - 1);

	PageTableVolumeAABBMin = ((VirtualVolumeAABBMin / SPARSE_VOLUME_TILE_RES) / Alignment) * Alignment;
	PageTableVolumeAABBMax = (VirtualVolumeAABBMax + FIntVector3(SPARSE_VOLUME_TILE_RES - 1)) / SPARSE_VOLUME_TILE_RES;
	PageTableVolumeResolution = GetPowerOfTwoPageTableResolution(PageTableVolumeAABBMin, PageTableVolumeAABBMax);
	PageTableVolumeAABBMax = PageTableVolumeAABBMin + PageTableVolumeResolution;
}

bool FHeader::Validate(bool bPrintToLog)
{
	for (int32 i = 0; i < 2; ++i)
	{
		if (!SVT::IsSupportedFormat(AttributesFormats[i]))
		{
			if (bPrintToLog)
			{
				UE_LOGF(LogSparseVolumeTexture, Warning, "'%ls' is not a supported SparseVolumeTexture format!", GPixelFormats[AttributesFormats[i]].Name);
			}
			return false;
		}
	}

	if (PageTableVolumeResolution.X > SVT::MaxVolumeTextureDim || PageTableVolumeResolution.Y > SVT::MaxVolumeTextureDim || PageTableVolumeResolution.Z > SVT::MaxVolumeTextureDim)
	{
		if (bPrintToLog)
		{
			UE_LOGF(LogSparseVolumeTexture, Warning, "SparseVolumeTexture page table texture dimensions exceed limit (%ix%ix%i): %ix%ix%i",
				SVT::MaxVolumeTextureDim, SVT::MaxVolumeTextureDim, SVT::MaxVolumeTextureDim,
				PageTableVolumeResolution.X, PageTableVolumeResolution.Y, PageTableVolumeResolution.Z);
		}
		return false;
	}

	const int64 PageTableSizeBytes = (int64)PageTableVolumeResolution.X * (int64)PageTableVolumeResolution.Y * (int64)PageTableVolumeResolution.Z * sizeof(uint32);
	if (PageTableSizeBytes > SVT::MaxResourceSize)
	{
		if (bPrintToLog)
		{
			UE_LOGF(LogSparseVolumeTexture, Warning, "SparseVolumeTexture page table texture memory size (%lld) exceeds the 2048MB GPU resource limit!", (long long)PageTableSizeBytes);
		}
		return false;
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////

void FPageTopology::Reset()
{
	MipInfo.Reset();
	PackedPageTableCoords.Reset();
	TileIndices.Reset();
	ParentIndices.Reset();
}

void FPageTopology::Serialize(FArchive& Ar)
{
	Ar << MipInfo;
	Ar << PackedPageTableCoords;
	Ar << TileIndices;
	Ar << ParentIndices;
}

void FPageTopology::GetTileRange(uint32 PageOffset, uint32 PageCount, uint32& OutTileOffset, uint32& OutTileCount) const
{
	uint32 TileRangeMin = UINT32_MAX;
	uint32 TileRangeMax = 0;
	for (uint32 PageIndex = PageOffset; PageIndex < (PageOffset + PageCount); ++PageIndex)
	{
		check(IsValidPageIndex(PageIndex));
		const uint32 TileIndex = TileIndices[PageIndex];
		TileRangeMin = FMath::Min(TileIndex, TileRangeMin);
		TileRangeMax = FMath::Max(TileIndex, TileRangeMax);
	}
	if (TileRangeMax >= TileRangeMin)
	{
		OutTileOffset = TileRangeMin;
		OutTileCount = TileRangeMax - TileRangeMin + 1;
	}
	else
	{
		OutTileOffset = 0;
		OutTileCount = 0;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////

void FResources::Serialize(FArchive& Ar, UObject* Owner, bool bCooked)
{
	// Note: this is all derived data, native versioning is not needed, but be sure to bump GetDerivedDataVersion() when modifying!
	FStripDataFlags StripFlags(Ar, 0);
	if (!StripFlags.IsAudioVisualDataStripped())
	{
		Ar << Header;

		uint32 StoredResourceFlags;
		if (Ar.IsSaving() && bCooked)
		{
			// Disable DDC store when saving out a cooked build
			StoredResourceFlags = ResourceFlags & ~EResourceFlag_StreamingDataInDDC;
			Ar << StoredResourceFlags;
		}
		else
		{
			Ar << ResourceFlags;
			StoredResourceFlags = ResourceFlags;
		}

		Ar << StreamingMetaData.TileDataOffsets;
		Ar << StreamingMetaData.NumVoxelsA;
		Ar << StreamingMetaData.FirstStreamingTileIndex;
		Ar << RootData;

		Topology.Serialize(Ar);

#if WITH_EDITORONLY_DATA
		// These members are only needed when streaming from DDC
		if (!bCooked)
		{
			Ar << DDCChunkIds;
			Ar << DDCChunkMaxTileIndices;
		}
#endif

		// StreamableMipLevels is only serialized in cooked builds and when caching to DDC failed in editor builds.
		// If the data was successfully cached to DDC, we just query it from DDC on the next run or recreate it if that failed.
		if (StoredResourceFlags & EResourceFlag_StreamingDataInDDC)
		{
#if !WITH_EDITORONLY_DATA
			checkf(false, TEXT("UE::SVT::FResources was serialized with EResourceFlag_StreamingDataInDDC in a cooked build!"));
#endif
		}
		else
		{
			StreamableMipLevels.Serialize(Ar, Owner, 0);
		}

#if !WITH_EDITORONLY_DATA
		check(!HasStreamingData() || StreamableMipLevels.GetBulkDataSize() > 0);
#endif
	}
}

bool FResources::HasStreamingData() const
{
	return StreamingMetaData.GetNumStreamingTiles() > 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////

void FTextureRenderResources::GetPackedUniforms(FUintVector4& OutPacked0, FUintVector4& OutPacked1) const
{
	check(IsInParallelRenderingThread());

	const FIntVector3 PageTableOffset = Header.PageTableVolumeAABBMin;
	const FVector3f TileDataTexelSize = FVector3f(
		1.0f / TileDataTextureResolution.X,
		1.0f / TileDataTextureResolution.Y,
		1.0f / TileDataTextureResolution.Z);
	const FVector3f VolumePageResolution = FVector3f(GlobalVolumeResolution) / SPARSE_VOLUME_TILE_RES;

	OutPacked0.X = FMath::AsUInt(VolumePageResolution.X);
	OutPacked0.Y = FMath::AsUInt(VolumePageResolution.Y);
	OutPacked0.Z = FMath::AsUInt(VolumePageResolution.Z);
	OutPacked0.W = SVT::PackX11Y11Z10(PageTableOffset);
	OutPacked1.X = FMath::AsUInt(TileDataTexelSize.X);
	OutPacked1.Y = FMath::AsUInt(TileDataTexelSize.Y);
	OutPacked1.Z = FMath::AsUInt(TileDataTexelSize.Z);
	OutPacked1.W = 0;
	OutPacked1.W |= (uint32)((FrameIndex & 0xFFFF) << 0);
	OutPacked1.W |= (uint32)(((NumLogicalMipLevels - 1) & 0xFFFF) << 16);
}

void FTextureRenderResources::SetGlobalVolumeResolution_GameThread(const FIntVector3& InGlobalVolumeResolution)
{
	ENQUEUE_RENDER_COMMAND(FTextureRenderResources_UpdateGlobalVolumeResolution)(
		[this, InGlobalVolumeResolution](FRHICommandListImmediate& RHICmdList)
		{
			GlobalVolumeResolution = InGlobalVolumeResolution;
		});
}

void FTextureRenderResources::InitRHI(FRHICommandListBase& RHICmdList)
{
	PageTableTextureReferenceRHI = RHICmdList.CreateTextureReference(GBlackUintVolumeTexture->TextureRHI);
	PhysicalTileDataATextureReferenceRHI = RHICmdList.CreateTextureReference(GBlackVolumeTexture->TextureRHI);
	PhysicalTileDataBTextureReferenceRHI = RHICmdList.CreateTextureReference(GBlackVolumeTexture->TextureRHI);
}

void FTextureRenderResources::ReleaseRHI()
{
	PageTableTextureReferenceRHI.SafeRelease();
	PhysicalTileDataATextureReferenceRHI.SafeRelease();
	PhysicalTileDataBTextureReferenceRHI.SafeRelease();
}

FTileInfo FTileStreamingMetaData::GetTileInfo(uint32 TileIndex, uint32 FormatSizeA, uint32 FormatSizeB) const
{
	const uint32 NumVoxelsInA = NumVoxelsA[TileIndex];
	const uint32 VoxelDataSizeA = NumVoxelsInA * FormatSizeA;

	FTileInfo Result;
	Result.Offset = TileDataOffsets[TileIndex];
	Result.Size = TileDataOffsets[TileIndex + 1] - Result.Offset;
	Result.OccupancyBitsOffsets[0] = 0;
	Result.OccupancyBitsOffsets[1] = FormatSizeA > 0 ? SVT::OccupancyBitsSizePerPaddedTile : 0;
	Result.OccupancyBitsSizes[0] = FormatSizeA > 0 ? SVT::OccupancyBitsSizePerPaddedTile : 0;
	Result.OccupancyBitsSizes[1] = FormatSizeB > 0 ? SVT::OccupancyBitsSizePerPaddedTile : 0;
	Result.VoxelDataOffsets[0] = Result.OccupancyBitsOffsets[1] + (FormatSizeB > 0 ? SVT::OccupancyBitsSizePerPaddedTile : 0);
	Result.VoxelDataOffsets[1] = Result.VoxelDataOffsets[0] + VoxelDataSizeA;
	Result.VoxelDataSizes[0] = VoxelDataSizeA;
	Result.VoxelDataSizes[1] = Result.Size - Result.VoxelDataOffsets[1];
	Result.NumVoxels[0] = NumVoxelsInA;
	Result.NumVoxels[1] = FormatSizeB > 0 ? (Result.VoxelDataSizes[1] / FormatSizeB) : 0;
	
	if (TileIndex >= FirstStreamingTileIndex)
	{
		Result.Offset -= TileDataOffsets[FirstStreamingTileIndex];
	}

	check((Result.OccupancyBitsSizes[0] + Result.OccupancyBitsSizes[1] + Result.VoxelDataSizes[0] + Result.VoxelDataSizes[1]) == Result.Size);
	check((Result.OccupancyBitsOffsets[0] + Result.OccupancyBitsSizes[0]) == Result.OccupancyBitsOffsets[1]);
	check((Result.OccupancyBitsOffsets[1] + Result.OccupancyBitsSizes[1]) == Result.VoxelDataOffsets[0]);
	check((Result.VoxelDataOffsets[0] + Result.VoxelDataSizes[0]) == Result.VoxelDataOffsets[1]);
	check((Result.VoxelDataOffsets[1] + Result.VoxelDataSizes[1]) == Result.Size);

	return Result;
}

void FTileStreamingMetaData::GetNumVoxelsInTileRange(uint32 TileOffset, uint32 TileCount, uint32 FormatSizeA, uint32 FormatSizeB, const TBitArray<>* OptionalValidTiles, uint32& OutNumVoxelsA, uint32& OutNumVoxelsB) const
{
	check(FormatSizeA > 0 || FormatSizeB > 0);
	const uint32 NumTextures = (FormatSizeA > 0 && FormatSizeB > 0) ? 2 : 1;
	const uint32 TileOccupancyBitsSize = NumTextures * SVT::OccupancyBitsSizePerPaddedTile;
	OutNumVoxelsA = 0;
	OutNumVoxelsB = 0;
	for (uint32 TileIndex = TileOffset; TileIndex < (TileOffset + TileCount); ++TileIndex)
	{
		if (OptionalValidTiles && !(*OptionalValidTiles)[TileIndex])
		{
			continue;
		}
		const uint32 NumVoxelsATmp = NumVoxelsA[TileIndex];
		OutNumVoxelsA += NumVoxelsATmp;
		// For NumVoxelsB, we need to reconstruct that value based on the total tile size and the sizes of the other memory sections in the tile
		if (FormatSizeB > 0)
		{
			const uint32 TileSize = GetTileMemorySize(TileIndex);
			const uint32 VoxelsDataOffsetB = TileOccupancyBitsSize + NumVoxelsATmp * FormatSizeA;
			check(TileSize >= VoxelsDataOffsetB);
			OutNumVoxelsB += (TileSize - VoxelsDataOffsetB) / FormatSizeB;
		}
	}
}

}
}

////////////////////////////////////////////////////////////////////////////////////////////////

USparseVolumeTexture::USparseVolumeTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

UE::Shader::EValueType USparseVolumeTexture::GetUniformParameterType(int32 Index)
{
	switch (Index)
	{
	case ESparseVolumeTexture_TileSize:				return UE::Shader::EValueType::Float1;
	case ESparseVolumeTexture_PageTableSize:		return UE::Shader::EValueType::Float3;
	case ESparseVolumeTexture_UVScale:				return UE::Shader::EValueType::Float3;
	case ESparseVolumeTexture_UVBias:				return UE::Shader::EValueType::Float3;
	default:
		break;
	}
	checkNoEntry();
	return UE::Shader::EValueType::Float4;
}

#if WITH_EDITOR
void USparseVolumeTexture::NotifyMaterials(const ENotifyMaterialsEffectOnShaders EffectOnShaders)
{
	UE::SVT::GetSparseVolumeTextureHost().NotifyMaterials(*this, EffectOnShaders == ENotifyMaterialsEffectOnShaders::Default);
}
#endif

////////////////////////////////////////////////////////////////////////////////////////////////

USparseVolumeTextureFrame::USparseVolumeTextureFrame(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

USparseVolumeTextureFrame* USparseVolumeTextureFrame::GetFrameAndIssueStreamingRequest(USparseVolumeTexture* SparseVolumeTexture, uint32 StreamingInstanceKey, float FrameRate, float FrameIndex, float MipLevel, bool bBlocking, bool bHasValidFrameRate)
{
	if (UStreamableSparseVolumeTexture* StreamableSVT = Cast<UStreamableSparseVolumeTexture>(SparseVolumeTexture))
	{
		UE::SVT::EStreamingRequestFlags RequestFlags = UE::SVT::EStreamingRequestFlags::None;
		RequestFlags |= bBlocking ? UE::SVT::EStreamingRequestFlags::Blocking : UE::SVT::EStreamingRequestFlags::None;
		RequestFlags |= bHasValidFrameRate ? UE::SVT::EStreamingRequestFlags::HasFrameRate : UE::SVT::EStreamingRequestFlags::None;
		UE::SVT::GetStreamingManager().Request_GameThread(StreamableSVT, StreamingInstanceKey, FrameRate, FrameIndex, MipLevel, RequestFlags);
		return StreamableSVT->GetFrame(static_cast<int32>(FrameIndex));
	}
	return nullptr;
}

bool USparseVolumeTextureFrame::Initialize(USparseVolumeTexture* InOwner, int32 InFrameIndex, const FTransform& InFrameTransform, UE::SVT::FTextureData& UncookedFrame)
{
#if WITH_EDITOR
	Owner = InOwner;
	FrameIndex = InFrameIndex;
	Transform = InFrameTransform;
	UE::SVT::GetSparseVolumeTextureBuildHost().WriteSourceData(SourceData, UncookedFrame);

	return true;
#else
	return false;
#endif
}

bool USparseVolumeTextureFrame::CreateTextureRenderResources()
{
	if (!TextureRenderResources && !IsTemplate() && FApp::CanEverRender())
	{
		TextureRenderResources = new UE::SVT::FTextureRenderResources();
		TextureRenderResources->SetGlobalVolumeResolution_GameThread(Owner->GetVolumeResolution());
		BeginInitResource(TextureRenderResources);

		return true;
	}
	return false;
}

void USparseVolumeTextureFrame::PostLoad()
{
	Super::PostLoad();

	CreateTextureRenderResources();
}

void USparseVolumeTextureFrame::FinishDestroy()
{
	Super::FinishDestroy();
}

void USparseVolumeTextureFrame::BeginDestroy()
{
	// Ensure that the streamable SVT has been removed from the streaming manager
	
	if (!IsTemplate())
	{
		if (IsValid(Owner) && FApp::CanEverRender())
		{
			UStreamableSparseVolumeTexture* SVTOwner = CastChecked<UStreamableSparseVolumeTexture>(Owner);
			for (int i = 0; i < SVTOwner->GetNumFrames(); ++i)
			{
				// if the owner contains the current frame being deleted, remove the owner from the streaming manager
				// SVT_TODO: This is a temporary fix for a GC problem.  In the future this will be replaced with a more robust solution.
				if (SVTOwner->GetFrame(i) == this)
				{
					UE::SVT::GetStreamingManager().Remove_GameThread(SVTOwner);
					break;
				}
			}
		}

		if (TextureRenderResources)
		{
			ENQUEUE_RENDER_COMMAND(USparseVolumeTextureFrame_DeleteTextureRenderResources)(
				[Resources = TextureRenderResources](FRHICommandListImmediate& RHICmdList)
				{
					Resources->ReleaseResource();
					delete Resources;
				});
			TextureRenderResources = nullptr;
		}
	}

	Super::BeginDestroy();
}

void USparseVolumeTextureFrame::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

#if WITH_EDITORONLY_DATA
	if (!Ar.IsCooking())
	{
		SourceData.Serialize(Ar, this);
	}
#endif

	bool bCooked = Ar.IsCooking();
	Ar << bCooked;

	// Inline the derived data for cooked builds.
	if (bCooked && !IsTemplate() && !Ar.IsCountingMemory())
	{
		Resources.Serialize(Ar, this, bCooked);
	}
}

void USparseVolumeTextureFrame::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
}

#if WITH_EDITOR

void USparseVolumeTextureFrame::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
}

bool USparseVolumeTextureFrame::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
{
	return UE::SVT::GetSparseVolumeTextureBuildHost().IsCachedCookedPlatformDataLoaded(*this);
}

void USparseVolumeTextureFrame::WillNeverCacheCookedPlatformDataAgain()
{
}

void USparseVolumeTextureFrame::ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	UE::SVT::GetSparseVolumeTextureBuildHost().ClearCachedCookedPlatformData(*this);
}

void USparseVolumeTextureFrame::ClearAllCachedCookedPlatformData()
{
	UE::SVT::GetSparseVolumeTextureBuildHost().ClearCachedCookedPlatformData(*this);
}

#endif // WITH_EDITOR

////////////////////////////////////////////////////////////////////////////////////////////////

UStreamableSparseVolumeTexture::UStreamableSparseVolumeTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
#if WITH_EDITOR
	if (!IsTemplate())
	{
		if (HasAnyFlags(RF_NeedPostLoad) || GetOuter()->HasAnyFlags(RF_NeedPostLoad))
		{
			// Delegate registration is not thread-safe, so we postpone it on PostLoad when coming from loading which could be on another thread
		}
		else
		{
			RegisterEditorDelegates();
		}
	}
#endif // WITH_EDITOR
}

bool UStreamableSparseVolumeTexture::BeginInitialize(int32 NumExpectedFrames)
{
#if WITH_EDITORONLY_DATA
	if (InitState != EInitState_Uninitialized)
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to call UStreamableSparseVolumeTexture::BeginInitialize() while not in the Uninitialized init state.");
		return false;
	}

	Modify();

	check(Frames.IsEmpty());
	Frames.Empty(NumExpectedFrames);
	VolumeBoundsMin = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	VolumeBoundsMax = FIntVector(INT32_MIN, INT32_MIN, INT32_MIN);
	check(FormatA == PF_Unknown);
	check(FormatB == PF_Unknown);

	// This is different to other texture types which all seem to default to wrap. However, for SVT content it is more common to want a single volume without wrapping
	// and since changing the addressing mode currently results in fairly costly recomputing of derived data, defaulting to clamp should result in a better user experience in most cases.
	AddressX = TA_Clamp;
	AddressY = TA_Clamp;
	AddressZ = TA_Clamp;

	InitState = EInitState_Pending;

	return true;
#else
	return false;
#endif
}

bool UStreamableSparseVolumeTexture::AppendFrame(UE::SVT::FTextureData& UncookedFrame, const FTransform& FrameTransform)
{
#if WITH_EDITOR
	if (InitState != EInitState_Pending)
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to call UStreamableSparseVolumeTexture::AppendFrame() while not in the Pending init state.");
		return false;
	}

	// The the minimum of the union of all frame AABBs should ideally be at (0, 0, 0), but it should also be fine if it is greater than that.
	// A mimimum of less than (0, 0, 0) is not permitted.
	if (UncookedFrame.Header.VirtualVolumeAABBMin.X < 0 || UncookedFrame.Header.VirtualVolumeAABBMin.Y < 0 || UncookedFrame.Header.VirtualVolumeAABBMin.Z < 0)
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to add a frame to a SparseVolumeTexture with a VirtualVolumeAABBMin < 0 (%i, %i, %i)",
			VolumeBoundsMin.X, VolumeBoundsMin.Y, VolumeBoundsMin.Z);
		return false;
	}

	if (Frames.IsEmpty())
	{
		if (!UE::SVT::IsSupportedFormat(UncookedFrame.Header.AttributesFormats[0]) || !UE::SVT::IsSupportedFormat(UncookedFrame.Header.AttributesFormats[1]))
		{
			UE_LOGF(LogSparseVolumeTexture, Error, "Tried to add a frame with unsupported formats to a SparseVolumeTexture! Formats: (%i %i)",
				(int)UncookedFrame.Header.AttributesFormats[0], (int)UncookedFrame.Header.AttributesFormats[1]);
			return false;
		}
		FormatA = UncookedFrame.Header.AttributesFormats[0];
		FormatB = UncookedFrame.Header.AttributesFormats[1];
		FallbackValueA = UncookedFrame.Header.FallbackValues[0];
		FallbackValueB = UncookedFrame.Header.FallbackValues[1];
	}
	else
	{
		if (UncookedFrame.Header.AttributesFormats[0] != FormatA || UncookedFrame.Header.AttributesFormats[1] != FormatB)
		{
			UE_LOGF(LogSparseVolumeTexture, Error, "Tried to add a frame to a SparseVolumeTexture without matching formats! Expected: (%i, %i), Actual: (%i %i)",
				(int)FormatA.GetIntValue(), (int)FormatB.GetIntValue(), (int)UncookedFrame.Header.AttributesFormats[0], (int)UncookedFrame.Header.AttributesFormats[1]);
			return false;
		}
		if (UncookedFrame.Header.FallbackValues[0] != FallbackValueA || UncookedFrame.Header.FallbackValues[1] != FallbackValueB)
		{
			UE_LOGF(LogSparseVolumeTexture, Error, "Tried to add a frame to a SparseVolumeTexture without matching fallback/null tile values!");
			return false;
		}
	}

	// Compute union of all frame AABBs
	VolumeBoundsMin.X = FMath::Min(VolumeBoundsMin.X, UncookedFrame.Header.VirtualVolumeAABBMin.X);
	VolumeBoundsMin.Y = FMath::Min(VolumeBoundsMin.Y, UncookedFrame.Header.VirtualVolumeAABBMin.Y);
	VolumeBoundsMin.Z = FMath::Min(VolumeBoundsMin.Z, UncookedFrame.Header.VirtualVolumeAABBMin.Z);
	VolumeBoundsMax.X = FMath::Max(VolumeBoundsMax.X, UncookedFrame.Header.VirtualVolumeAABBMax.X);
	VolumeBoundsMax.Y = FMath::Max(VolumeBoundsMax.Y, UncookedFrame.Header.VirtualVolumeAABBMax.Y);
	VolumeBoundsMax.Z = FMath::Max(VolumeBoundsMax.Z, UncookedFrame.Header.VirtualVolumeAABBMax.Z);

	if (VolumeBoundsMin.X >= VolumeBoundsMax.X || VolumeBoundsMin.Y >= VolumeBoundsMax.Y || VolumeBoundsMin.Z >= VolumeBoundsMax.Z)
	{
		// Force a minimum resolution of (1, 1, 1) if the frames were empty so far
		VolumeResolution = FIntVector3(1, 1, 1);
	}
	else
	{
		VolumeResolution = VolumeBoundsMax;
	}
	
	const int32 FrameIndex = Frames.Num();
	const FName FrameBaseName = FName(FString::Printf(TEXT("%s_Frame%i"), *GetFName().ToString(), FrameIndex));
	const FName FrameName = MakeUniqueObjectName(this, USparseVolumeTextureFrame::StaticClass(), FrameBaseName);
	USparseVolumeTextureFrame* Frame = NewObject<USparseVolumeTextureFrame>(this, USparseVolumeTextureFrame::StaticClass(), FrameName, RF_Public);
	if (Frame->Initialize(this, FrameIndex, FrameTransform, UncookedFrame))
	{
		Frames.Add(Frame);
		return true;
	}
	return false;
	
#else
	return false;
#endif
}

bool UStreamableSparseVolumeTexture::EndInitialize()
{
#if WITH_EDITOR
	if (InitState != EInitState_Pending)
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to call UStreamableSparseVolumeTexture::EndInitialize() while not in the Pending init state.");
		return false;
	}

	// Ensure that at least one frame of data exists
	if (Frames.IsEmpty())
	{
		UE_LOGF(LogSparseVolumeTexture, Warning, "SVT has zero frames! Adding a dummy frame. SVT: %ls", *GetName());
		UE::SVT::FTextureData DummyFrame;
		UE::SVT::GetSparseVolumeTextureBuildHost().CreateDefaultTextureData(DummyFrame);
		AppendFrame(DummyFrame, FTransform::Identity);
	}

	check(VolumeResolution.X > 0 && VolumeResolution.Y > 0 && VolumeResolution.Z > 0);
	check(VolumeBoundsMin.X >= 0 && VolumeBoundsMin.Y >= 0 && VolumeBoundsMin.Z >= 0);
	check(FormatA != PF_Unknown || FormatB != PF_Unknown);

	if (VolumeBoundsMin.X > 0 || VolumeBoundsMin.Y > 0 || VolumeBoundsMin.Z > 0)
	{
		UE_LOGF(LogSparseVolumeTexture, Warning, "Initialized a SparseVolumeTexture with a VirtualVolumeAABBMin > 0 (%i, %i, %i). This wastes memory",
			VolumeBoundsMin.X, VolumeBoundsMin.Y, VolumeBoundsMin.Z);
	}

	const int32 NumMipLevelsFullMipChain = UE::SVT::ComputeNumMipLevels(VolumeBoundsMin, VolumeBoundsMax);
	check(NumMipLevelsFullMipChain > 0);

	NumMipLevels = NumMipLevelsFullMipChain;
	NumFrames = Frames.Num();

	for (USparseVolumeTextureFrame* Frame : Frames)
	{
		Frame->PostLoad();
	}

	InitState = EInitState_Done;

	return true;
#else
	return false;
#endif
}

bool UStreamableSparseVolumeTexture::Initialize(const TArrayView<UE::SVT::FTextureData>& InUncookedData, const TArrayView<FTransform>& InFrameTransforms)
{
	if (InUncookedData.IsEmpty())
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to initialize a SparseVolumeTexture with no frames");
		return false;
	}

	const int32 NumUncookedFrameData = InUncookedData.Num();
	const int32 NumFrameTransforms = InFrameTransforms.Num();
	const bool bHasValidFrameTransforms = NumUncookedFrameData <= NumFrameTransforms;
	if (!BeginInitialize(NumUncookedFrameData))
	{
		return false;
	}
	for (int32 i = 0; i < NumUncookedFrameData; ++i)
	{
		if (!AppendFrame(InUncookedData[i], bHasValidFrameTransforms ? InFrameTransforms[i] : FTransform::Identity))
		{
			return false;
		}
	}
	if (!EndInitialize())
	{
		return false;
	}

	return true;
}

void UStreamableSparseVolumeTexture::PostInitProperties()
{
	Super::PostInitProperties();
}

void UStreamableSparseVolumeTexture::PostLoad()
{
	Super::PostLoad();

#if WITH_EDITOR
	if (!IsTemplate())
	{
		RegisterEditorDelegates();
	}
#endif

	// Ensure that NumFrames always corresponds to the actual number of frames
	NumFrames = GetNumFrames();

	if (!IsTemplate())
	{
#if WITH_EDITOR
		UE::SVT::GetSparseVolumeTextureBuildHost().RecacheFrames(*this);
#else
#if WITH_EDITORONLY_DATA
		// Without the editor, only frames cooked for the editor carry render data; building it from source data needs the editor.
		const bool bHasRenderData = GetPackage()->bIsCookedForEditor;
#else
		const bool bHasRenderData = true;
#endif
		if (bHasRenderData && FApp::CanEverRender())
		{
			for (USparseVolumeTextureFrame* Frame : Frames)
			{
				check(Frame); // Elements in Frames should only ever be null when the SVT is being deleted
				Frame->CreateTextureRenderResources();
			}
			UE::SVT::GetStreamingManager().Add_GameThread(this); // In the editor, the build host's RecacheFrames does this
		}
#endif
	}
}

#if WITH_EDITOR
static UE::RenderCore::FOnRenderingAvailableRegistration GSparseVolumeTexturesRenderingAvailable(ERenderingAvailablePhase::Resources, []()
{
	UE::RenderCore::RedoForAllObjects<UStreamableSparseVolumeTexture>([](UStreamableSparseVolumeTexture& Texture)
	{
		// A texture whose frames had no render resources was never added to the streaming manager either.
		bool bCreatedFrameResources = false;
		for (int32 FrameIndex = 0; FrameIndex < Texture.GetNumFrames(); ++FrameIndex)
		{
			USparseVolumeTextureFrame* Frame = Texture.GetFrame(FrameIndex);
			if (!Frame)
			{
				// Only a texture being deleted has null frames, and the streaming manager reads every frame.
				return;
			}
			bCreatedFrameResources |= Frame->CreateTextureRenderResources();
		}
		if (bCreatedFrameResources)
		{
			UE::SVT::GetStreamingManager().Add_GameThread(&Texture);
		}
	});
});
#endif // WITH_EDITOR

void UStreamableSparseVolumeTexture::FinishDestroy()
{
	Super::FinishDestroy();
}

void UStreamableSparseVolumeTexture::BeginDestroy()
{
	Super::BeginDestroy();
	
	if (!IsTemplate())
	{
		if (FApp::CanEverRender())
		{
			UE::SVT::GetStreamingManager().Remove_GameThread(this);
		}

#if WITH_EDITOR
		UnregisterEditorDelegates();
#endif
	}
}

void UStreamableSparseVolumeTexture::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

#if WITH_EDITORONLY_DATA
	// Check that we are not trying to cook unitialized data!
	check(!Ar.IsCooking() || InitState == EInitState_Done);
#endif
}

#if WITH_EDITOR
void UStreamableSparseVolumeTexture::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// It's possible for outside code/GC to null the elements in Frames. This happens when the SVT is deleted and all the child objects are also first deleted and their references nulled.
	bool bInvalidFramesArray = false;
	for (USparseVolumeTextureFrame* Frame : Frames)
	{
		if (!Frame)
		{
			bInvalidFramesArray = true;
			break;
		}
	}

	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, AddressX)
		|| PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, AddressY)
		|| PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, AddressZ))
	{
		// SVT need to recompile shaders when address mode changes
		NotifyMaterials();
		for (USparseVolumeTextureFrame* Frame : Frames)
		{
			if (Frame)
			{
				Frame->NotifyMaterials();
			}
		}
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Don't bother trying to recache the frame data if the Frames array is invalid. This very likely means that this object is about to be deleted.
	bool bRecacheFrames = !bInvalidFramesArray;

	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, StreamingPoolSizeFactor)
		|| PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, NumberOfPrefetchFrames)
		|| PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, PrefetchPercentageStepSize)
		|| PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamableSparseVolumeTexture, PrefetchPercentageBias))
	{
		// Re-register the SVT with the streamer so it picks up on the changed streaming parameters.
		if (FApp::CanEverRender() && !IsTemplate())
		{
			UE::SVT::GetStreamingManager().Remove_GameThread(this);
			UE::SVT::GetStreamingManager().Add_GameThread(this);
		}
		
		bRecacheFrames = false;
	}
	
	if (bRecacheFrames)
	{
		UE::SVT::GetSparseVolumeTextureBuildHost().RecacheFrames(*this);
	}
}
#endif // WITH_EDITOR

void UStreamableSparseVolumeTexture::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	SIZE_T SizeCPU = sizeof(*this) - sizeof(Super);
	SIZE_T SizeGPU = 0;
	SizeCPU += Frames.GetAllocatedSize();
	for (USparseVolumeTextureFrame* Frame : Frames)
	{
		if (Frame)
		{
			Frame->GetResourceSizeEx(CumulativeResourceSize);
		}
	}
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(SizeCPU);
	CumulativeResourceSize.AddDedicatedVideoMemoryBytes(SizeGPU);
}

void UStreamableSparseVolumeTexture::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

#if WITH_EDITORONLY_DATA
	UE::SVT::GetSparseVolumeTextureHost().GetAssetRegistryTags(*this, Context);
#endif
}

void UStreamableSparseVolumeTexture::AddAssetUserData(UAssetUserData* InUserData)
{
	if (InUserData != nullptr)
	{
		UAssetUserData* ExistingData = GetAssetUserDataOfClass(InUserData->GetClass());
		if (ExistingData != nullptr)
		{
			AssetUserData.Remove(ExistingData);
		}
		AssetUserData.Add(InUserData);
	}
}

UAssetUserData* UStreamableSparseVolumeTexture::GetAssetUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass)
{
	for (UAssetUserData* Datum : AssetUserData)
	{
		if (Datum != nullptr && Datum->IsA(InUserDataClass))
		{
			return Datum;
		}
	}
	return nullptr;
}

void UStreamableSparseVolumeTexture::RemoveUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass)
{
	for (int32 DataIdx = 0; DataIdx < AssetUserData.Num(); DataIdx++)
	{
		UAssetUserData* Datum = AssetUserData[DataIdx];
		if (Datum != nullptr && Datum->IsA(InUserDataClass))
		{
			AssetUserData.RemoveAt(DataIdx);
			return;
		}
	}
}

const TArray<UAssetUserData*>* UStreamableSparseVolumeTexture::GetAssetUserDataArray() const
{
	return &ToRawPtrTArrayUnsafe(AssetUserData);
}

#if WITH_EDITOR
void UStreamableSparseVolumeTexture::OnAssetsAddExtraObjectsToDelete(TArray<UObject*>& ObjectsToDelete)
{
	if (ObjectsToDelete.Contains(this))
	{
		// When UStreamableSparseVolumeTexture is deleted, we also want all owned USparseVolumeTextureFrame objects to be deleted.
		for (USparseVolumeTextureFrame* Frame : Frames)
		{
			if (Frame)
			{
				ObjectsToDelete.Add(Frame);
			}
		}
	}
}

void UStreamableSparseVolumeTexture::OnAddExtraObjectsToDelete(const TArray<UObject*>& InObjectsToDelete, TSet<UObject*>& OutSecondaryObjects)
{
	if (InObjectsToDelete.Contains(this))
	{
		// When UStreamableSparseVolumeTexture is deleted, we also want all owned USparseVolumeTextureFrame objects to be deleted.
		for (USparseVolumeTextureFrame* Frame : Frames)
		{
			if (Frame)
			{
				OutSecondaryObjects.Add(Frame);
			}
		}
	}
	
}
#endif

#if WITH_EDITOR
bool UStreamableSparseVolumeTexture::ShouldRegisterDelegates()
{
	return UE::SVT::GetSparseVolumeTextureHost().IsEditorEnginePresent() && !IsTemplate() && !IsRunningCookCommandlet();
}
void UStreamableSparseVolumeTexture::RegisterEditorDelegates()
{
	if (ShouldRegisterDelegates())
	{
		UnregisterEditorDelegates();
		UE::SVT::GetSparseVolumeTextureHost().RegisterEditorDelegates(*this);
	}
}
void UStreamableSparseVolumeTexture::UnregisterEditorDelegates()
{
	if (ShouldRegisterDelegates())
	{
		UE::SVT::GetSparseVolumeTextureHost().UnregisterEditorDelegates(*this);
	}
}
#endif // WITH_EDITOR

////////////////////////////////////////////////////////////////////////////////////////////////

UStaticSparseVolumeTexture::UStaticSparseVolumeTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

bool UStaticSparseVolumeTexture::AppendFrame(UE::SVT::FTextureData& UncookedFrame, const FTransform& InFrameTransform)
{
	if (!Frames.IsEmpty())
	{
		UE_LOGF(LogSparseVolumeTexture, Error, "Tried to initialize a UStaticSparseVolumeTexture with more than 1 frame");
		return false;
	}
	return Super::AppendFrame(UncookedFrame, InFrameTransform);
}

////////////////////////////////////////////////////////////////////////////////////////////////

UAnimatedSparseVolumeTexture::UAnimatedSparseVolumeTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

////////////////////////////////////////////////////////////////////////////////////////////////

UAnimatedSparseVolumeTextureController::UAnimatedSparseVolumeTextureController(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void UAnimatedSparseVolumeTextureController::Play()
{
	bIsPlaying = true;
}

void UAnimatedSparseVolumeTextureController::Pause()
{
	bIsPlaying = false;
}

void UAnimatedSparseVolumeTextureController::Stop()
{
	if (bIsPlaying)
	{
		bIsPlaying = false;
		Time = 0.0f;
	}
}

void UAnimatedSparseVolumeTextureController::Update(float DeltaTime)
{
	if (!IsValid(SparseVolumeTexture) || !bIsPlaying)
	{
		return;
	}

	// Update animation time
	const float AnimationDuration = GetDuration();
	Time = FMath::Fmod(Time + DeltaTime, AnimationDuration + UE_SMALL_NUMBER);
}

float UAnimatedSparseVolumeTextureController::GetFractionalFrameIndex()
{
	if (!IsValid(SparseVolumeTexture))
	{
		return 0.0f;
	}

	const int32 FrameCount = SparseVolumeTexture->GetNumFrames();
	const float FrameIndexF = FMath::Fmod(Time * FrameRate, (float)FrameCount);
	return FrameIndexF;
}

USparseVolumeTextureFrame* UAnimatedSparseVolumeTextureController::GetFrameByIndex(int32 FrameIndex)
{
	if (!IsValid(SparseVolumeTexture))
	{
		return nullptr;
	}

	return USparseVolumeTextureFrame::GetFrameAndIssueStreamingRequest(SparseVolumeTexture, GetTypeHash(this), 0.0f /*FrameRate*/, FrameIndex, MipLevel, bBlockingStreamingRequests, false /*bHasValidFrameRate*/);
}

USparseVolumeTextureFrame* UAnimatedSparseVolumeTextureController::GetCurrentFrame()
{
	if (!IsValid(SparseVolumeTexture))
	{
		return nullptr;
	}

	// Compute (fractional) index of frame to sample
	const float FrameIndexF = GetFractionalFrameIndex();

	return USparseVolumeTextureFrame::GetFrameAndIssueStreamingRequest(SparseVolumeTexture, GetTypeHash(this), FrameRate, FrameIndexF, MipLevel, bBlockingStreamingRequests, true /*bHasValidFrameRate*/);
}

void UAnimatedSparseVolumeTextureController::GetCurrentFramesForInterpolation(USparseVolumeTextureFrame*& Frame0, USparseVolumeTextureFrame*& Frame1, float& LerpAlpha)
{
	if (!IsValid(SparseVolumeTexture))
	{
		return;
	}

	// Compute (fractional) index of frame to sample
	const float FrameIndexF = GetFractionalFrameIndex();
	const int32 FrameIndex = (int32)FrameIndexF;
	LerpAlpha = FMath::Frac(FrameIndexF);

	const uint32 StreamingInstanceKey = GetTypeHash(this);
	Frame0 = USparseVolumeTextureFrame::GetFrameAndIssueStreamingRequest(SparseVolumeTexture, StreamingInstanceKey, FrameRate, FrameIndexF, MipLevel, bBlockingStreamingRequests, true /*bHasValidFrameRate*/);
	Frame1 = USparseVolumeTextureFrame::GetFrameAndIssueStreamingRequest(SparseVolumeTexture, StreamingInstanceKey, FrameRate, (FrameIndex + 1) % SparseVolumeTexture->GetNumFrames(), MipLevel, bBlockingStreamingRequests, true /*bHasValidFrameRate*/);
}

float UAnimatedSparseVolumeTextureController::GetDuration()
{
	if (!IsValid(SparseVolumeTexture))
	{
		return 0.0f;
	}

	const int32 FrameCount = SparseVolumeTexture->GetNumFrames();
	const float AnimationDuration = FrameCount / (FrameRate + UE_SMALL_NUMBER);
	return AnimationDuration;
}

////////////////////////////////////////////////////////////////////////////////////////////////
