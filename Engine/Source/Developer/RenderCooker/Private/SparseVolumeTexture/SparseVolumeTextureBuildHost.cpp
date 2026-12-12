// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SparseVolumeTexture/ISparseVolumeTextureBuildHost.h"

#if WITH_EDITOR

#include "Async/ParallelFor.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataRequestOwner.h"
#include "Misc/App.h"
#include "Misc/ScopedSlowTask.h"
#include "Serialization/EditorBulkDataReader.h"
#include "Serialization/EditorBulkDataWriter.h"
#include "Serialization/LargeMemoryWriter.h"
#include "Serialization/MemoryReader.h"
#include "SparseVolumeTexture/ISparseVolumeTextureStreamingManager.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "SparseVolumeTexture/SparseVolumeTextureUtility.h"
#include "SparseVolumeTextureDerivedData.h"
#include "UObject/Package.h"

#define LOCTEXT_NAMESPACE "USparseVolumeTexture"

DEFINE_LOG_CATEGORY_STATIC(LogSparseVolumeTexture, Log, All);

static int32 GSVTRemoteDDCBehavior = 0;
static FAutoConsoleVariableRef CVarSVTRemoteDDCBehavior(
	TEXT("r.SparseVolumeTexture.RemoteDDCBehavior"),
	GSVTRemoteDDCBehavior,
	TEXT("Controls how SVTs use remote DDC. 0: The bLocalDDCOnly property controls per-SVT caching behavior, 1: Force local DDC only usage for all SVTs, 2: Force local + remote DDC usage for all SVTs"),
	ECVF_Default
);

static int32 GSVTStreamingDDCChunkSize = 2;
static FAutoConsoleVariableRef CVarSVTStreamingDDCChunkSize(
	TEXT("r.SparseVolumeTexture.Streaming.DDCChunkSize"),
	GSVTStreamingDDCChunkSize,
	TEXT("Size of DDC chunks the streaming data is split into (in MiB). A smaller size leads to more requests but can improve streaming performance. Default: 2 MiB"),
	ECVF_Default | ECVF_ReadOnly
);

namespace UE
{
namespace SVT
{

static const FString& GetDerivedDataVersion()
{
	static FString CachedVersionString = "C9CD1136-8E72-4E0B-A846-15B339414160";	// Bump this if you want to ignore all cached data so far.
	return CachedVersionString;
}

// The SparseVolumeTexture build host: builds the derived data (FResources) of SparseVolumeTexture frames and caches it in the DDC.
// FResources, USparseVolumeTextureFrame and UStreamableSparseVolumeTexture make it a friend.
struct FSparseVolumeTextureBuilder final : ISparseVolumeTextureBuildHost
{
	using EDDCRebuildState = FResources::EDDCRebuildState;

	FSparseVolumeTextureBuilder()
	{
		SetSparseVolumeTextureBuildHost(this);
	}

	virtual void WriteSourceData(UE::Serialization::FEditorBulkData& SourceData, FTextureData& UncookedFrame) override
	{
		UE::Serialization::FEditorBulkDataWriter SourceDataArchiveWriter(SourceData);
		SourceDataArchiveWriter << UncookedFrame;
	}

	virtual void CreateDefaultTextureData(FTextureData& TextureData) override
	{
		SVT::CreateDefaultTextureData(TextureData);
	}

	static bool IsInitialState(EDDCRebuildState State)
	{
		return State == EDDCRebuildState::Initial || State == EDDCRebuildState::InitialAfterFailed;
	}

	// Removes the StreamableMipLevels bulk data if it was successfully cached to DDC.
	static void DropBulkData(FResources& Resources)
	{
		if (Resources.HasStreamingData() && (Resources.ResourceFlags & EResourceFlag_StreamingDataInDDC))
		{
			Resources.StreamableMipLevels.RemoveBulkData();
		}
	}

	static bool HasBuildFromDDCError(const FResources& Resources)
	{
		return Resources.DDCRebuildState.load() == EDDCRebuildState::InitialAfterFailed;
	}

	static void SetHasBuildFromDDCError(FResources& Resources, bool bHasError)
	{
		if (bHasError)
		{
			EDDCRebuildState ExpectedState = EDDCRebuildState::Initial;
			Resources.DDCRebuildState.compare_exchange_strong(ExpectedState, EDDCRebuildState::InitialAfterFailed);
		}
		else
		{
			EDDCRebuildState ExpectedState = EDDCRebuildState::InitialAfterFailed;
			Resources.DDCRebuildState.compare_exchange_strong(ExpectedState, EDDCRebuildState::Initial);
		}
	}

	// Fills StreamableMipLevels with data from DDC. Returns true when done.
	static bool RebuildBulkDataFromCacheAsync(FResources& Resources, const UObject* Owner, bool& bFailed)
	{
		bFailed = false;
		if (!Resources.HasStreamingData() || (Resources.ResourceFlags & EResourceFlag_StreamingDataInDDC) == 0u)
		{
			return true;
		}
		if (IsInitialState(Resources.DDCRebuildState.load()))
		{
			if (Resources.StreamableMipLevels.IsBulkDataLoaded())
			{
				return true;
			}
			// Handle Initial state first so we can transition directly to Succeeded/Failed if the data was immediately available from the cache.
			check(!(*Resources.DDCRequestOwner).IsValid());
			BeginRebuildBulkDataFromCache(Resources, Owner);
		}
		switch (Resources.DDCRebuildState.load())
		{
		case EDDCRebuildState::Pending:
			return false;
		case EDDCRebuildState::Succeeded:
			check(Resources.StreamableMipLevels.GetBulkDataSize() > 0);
			EndRebuildBulkDataFromCache(Resources);
			return true;
		case EDDCRebuildState::Failed:
			bFailed = true;
			EndRebuildBulkDataFromCache(Resources);
			return true;
		default:
			check(false);
			return true;
		}
	}

	// Builds all the data from SourceData. Is called by Cache().
	static bool Build(FResources& Resources, USparseVolumeTextureFrame* Owner, UE::Serialization::FEditorBulkData& SourceData)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Build);

		// Check if the virtualized bulk data payload is available
		if (SourceData.HasPayloadData())
		{
			UE::Serialization::FEditorBulkDataReader SourceDataReader(SourceData);
			FTextureData SourceTextureData;
			SourceDataReader << SourceTextureData;

			FTextureDataAddressingInfo AddressingInfo{};
			AddressingInfo.VolumeResolution = Owner->GetVolumeResolution();
			AddressingInfo.AddressX = Owner->GetTextureAddressX();
			AddressingInfo.AddressY = Owner->GetTextureAddressY();
			AddressingInfo.AddressZ = Owner->GetTextureAddressZ();

			const int32 NumMipLevelsGlobal = Owner->GetNumMipLevels();
			const bool bMoveMip0FromSource = true; // we have no need to keep SourceTextureData around
			FDerivedTextureData DerivedTextureData;
			if (!BuildDerivedTextureData(SourceTextureData, AddressingInfo, NumMipLevelsGlobal, bMoveMip0FromSource, DerivedTextureData))
			{
				return false;
			}

			// Now unload the source data
			SourceData.UnloadData();

			Resources.Header = DerivedTextureData.Header;
			Resources.NumMipLevels = DerivedTextureData.MipPageRanges.Num();
			Resources.RootData.Reset();
			Resources.Topology.Reset();
			Resources.ResourceFlags = 0;
			Resources.ResourceName.Reset();
			Resources.DDCKeyHash.Reset();
			Resources.DDCChunkIds.Reset();
			Resources.DDCChunkMaxTileIndices.Reset();
			Resources.DDCRebuildState.store(EDDCRebuildState::Initial);

			// Build page topology
			FPageTopology& Topology = Resources.Topology;
			Topology.Reset();
			Topology.MipInfo.Reserve(DerivedTextureData.MipPageRanges.Num());
			for (const FDerivedTextureData::FMipPageRange& MipRange : DerivedTextureData.MipPageRanges)
			{
				FPageTopology::FMip& Mip = Topology.MipInfo.AddDefaulted_GetRef();
				Mip.PageOffset = MipRange.PageOffset;
				Mip.PageCount = MipRange.PageCount;
			}
			Topology.PackedPageTableCoords = MoveTemp(DerivedTextureData.PageTableCoords);
			Topology.TileIndices = MoveTemp(DerivedTextureData.PageTableTileIndices);
			Topology.ParentIndices = MoveTemp(DerivedTextureData.PageTableParentIndices);

			// Compress tile data
			TArray64<uint8> StreamableBulkData;
			Resources.StreamingMetaData = CompressTiles(Topology, DerivedTextureData, Resources.RootData, StreamableBulkData);

			// Store StreamableMipLevels
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Build::StoreStreamableMipLevels);

				FByteBulkData& StreamableMipLevels = Resources.StreamableMipLevels;
				StreamableMipLevels.Lock(LOCK_READ_WRITE);
				uint8* Ptr = (uint8*)StreamableMipLevels.Realloc(StreamableBulkData.Num());
				FMemory::Memcpy(Ptr, StreamableBulkData.GetData(), StreamableBulkData.Num());
				StreamableMipLevels.Unlock();
				StreamableMipLevels.SetBulkDataFlags(BULKDATA_Force_NOT_InlinePayload);
			}

			return true;
		}
		return false;
	}

	// Cache the built data to/from DDC. If bLocalCachingOnly is true, the read/write queries will only use the local DDC; otherwise the remote DDC will also be used.
	static void Cache(FResources& Resources, USparseVolumeTextureFrame* Owner, UE::Serialization::FEditorBulkData& SourceData, bool bLocalCachingOnly)
	{
		if (Owner->GetPackage()->bIsCookedForEditor)
		{
			// Don't cache for cooked packages
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Cache);

		using namespace UE::DerivedData;

		static const FValueId SVTDataId = FValueId::FromName("SparseVolumeTextureData");
		const int32 DDCChunkSizeInMiB = FMath::Max(GSVTStreamingDDCChunkSize, 1);
		const FString KeySuffix = SourceData.GetIdentifier().ToString() + FString::Format(TEXT("{0}_{1}_{2}_{3}_{4}"), { Owner->GetNumMipLevels(), Owner->GetTextureAddressX(), Owner->GetTextureAddressY(), Owner->GetTextureAddressZ(), DDCChunkSizeInMiB });
		FString DerivedDataKey = BuildLegacyCacheKeyString(TEXT("SPARSEVOLUMETEXTURE"), GetDerivedDataVersion(), KeySuffix);

		FCacheKey CacheKey;
		CacheKey.Bucket = FCacheBucket(TEXT("SparseVolumeTexture"));
		CacheKey.Hash = FIoHash::HashBuffer(MakeMemoryView(FTCHARToUTF8(DerivedDataKey)));

		// Set the cache policy (local only vs local+remote)
		ECachePolicy DefaultCachePolicy = ECachePolicy::Default;
		switch (GSVTRemoteDDCBehavior)
		{
		case 1:	DefaultCachePolicy = ECachePolicy::Local; break;
		case 2:	DefaultCachePolicy = ECachePolicy::Default; break;
		default: DefaultCachePolicy = bLocalCachingOnly ? ECachePolicy::Local : ECachePolicy::Default; break;
		}

		// Check if the data already exists in DDC
		FSharedBuffer ResourcesDataBuffer;

		bool bTryLoadingFromDDC = !HasBuildFromDDCError(Resources);
		if (bTryLoadingFromDDC)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Cache::CheckDDC);

			FCacheRecordPolicyBuilder PolicyBuilder(DefaultCachePolicy | ECachePolicy::KeepAlive | ECachePolicy::SkipData);
			PolicyBuilder.AddValuePolicy(SVTDataId, DefaultCachePolicy);

			FCacheGetRequest Request;
			Request.Name = Owner->GetPathName();
			Request.Key = CacheKey;
			Request.Policy = PolicyBuilder.Build();

			FRequestOwner RequestOwner(EPriority::Blocking);
			GetCache().Get(MakeArrayView(&Request, 1), RequestOwner,
				[&ResourcesDataBuffer](FCacheGetResponse&& Response)
				{
					if (Response.Status == EStatus::Ok)
					{
						const FCompressedBuffer& CompressedBuffer = Response.Record.GetValue(SVTDataId).GetData();
						ResourcesDataBuffer = CompressedBuffer.Decompress();
					}
				});
			RequestOwner.Wait();
		}

		if (!ResourcesDataBuffer.IsNull())
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Cache::SerializeFromDDC);

			// Found it!
			// We can serialize the data from the DDC buffer and are done.
			FMemoryReaderView Ar(ResourcesDataBuffer.GetView(), /*bIsPersistent=*/ true);
			Resources.Serialize(Ar, Owner, /*bCooked=*/ false);

			check(Resources.StreamableMipLevels.GetBulkDataSize() == 0);
			if (Resources.ResourceFlags & EResourceFlag_StreamingDataInDDC)
			{
				Resources.DDCKeyHash = CacheKey.Hash;
			}
		}
		else
		{
			// DDC lookup failed! Build the data again.
			const bool bBuiltSuccessfully = Build(Resources, Owner, SourceData);
			check(bBuiltSuccessfully);

			FCacheRecordBuilder RecordBuilder(CacheKey);
			if (Resources.HasStreamingData())
			{
				const FTileStreamingMetaData& StreamingMetaData = Resources.StreamingMetaData;
				FByteBulkData& BulkData = Resources.StreamableMipLevels;
				const uint8* SrcPtr = static_cast<const uint8*>(BulkData.LockReadOnly());
				const int64 SrcSize = BulkData.GetBulkDataSize();
				const int64 TargetChunkSize = DDCChunkSizeInMiB * 1024LL * 1024LL;

				check(Resources.DDCChunkMaxTileIndices.IsEmpty());
				check(Resources.DDCChunkIds.IsEmpty());
				static_assert(sizeof(FValueId::ByteArray) == 12);

				uint32 FirstTileIndexInChunk = StreamingMetaData.FirstStreamingTileIndex;
				for (uint32 TileIndex = StreamingMetaData.FirstStreamingTileIndex; TileIndex < StreamingMetaData.GetNumTiles(); ++TileIndex)
				{
					bool bCreateChunk = !StreamingMetaData.TileDataOffsets.IsValidIndex(TileIndex + 2); // Create a chunk if this is the last tile.
					if (!bCreateChunk)
					{
						const int64 RangeSizeIncludingNextTile = StreamingMetaData.TileDataOffsets[TileIndex + 2] - StreamingMetaData.TileDataOffsets[FirstTileIndexInChunk];
						bCreateChunk = RangeSizeIncludingNextTile > TargetChunkSize; // Create a chunk if the next tile would exceed the target chunk size
					}

					if (bCreateChunk)
					{
						const int64 ChunkOffset = StreamingMetaData.TileDataOffsets[FirstTileIndexInChunk] - StreamingMetaData.GetRootTileSize();
						const int64 ChunkSize = StreamingMetaData.TileDataOffsets[TileIndex + 1] - StreamingMetaData.TileDataOffsets[FirstTileIndexInChunk];
						const uint8* ChunkPtr = SrcPtr + ChunkOffset;
						const FValue Value = FValue::Compress(FSharedBuffer::MakeView(ChunkPtr, ChunkSize));

						const FString ChunkName = FString::Printf(TEXT("SparseVolumeTextureDataChunk%i"), Resources.DDCChunkMaxTileIndices.Num());
						const FValueId ChunkId = FValueId::FromName(ChunkName.GetCharArray());
						const uint8* ChunkIdBytes = ChunkId.GetBytes();

						RecordBuilder.AddValue(ChunkId, Value);

						Resources.DDCChunkMaxTileIndices.Add(TileIndex);
						FMemory::Memcpy(Resources.DDCChunkIds.AddDefaulted_GetRef().GetData(), ChunkIdBytes, 12);
						FirstTileIndexInChunk = TileIndex + 1;
					}
				}

				BulkData.Unlock();
				Resources.ResourceFlags |= EResourceFlag_StreamingDataInDDC;
				Resources.DDCKeyHash = CacheKey.Hash;
			}

			// Serialize to a buffer and store into DDC.
			FLargeMemoryWriter Ar(0, /*bIsPersistent=*/ true);
			Resources.Serialize(Ar, Owner, /*bCooked=*/ false);

			bool bSavedToDDC = false;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Cache::SaveToDDC);

				FValue Value = FValue::Compress(FSharedBuffer::MakeView(Ar.GetData(), Ar.TotalSize()));
				RecordBuilder.AddValue(SVTDataId, Value);

				FRequestOwner RequestOwner(UE::DerivedData::EPriority::Blocking);
				const FCachePutRequest PutRequest = { FSharedString(Owner->GetPathName()), RecordBuilder.Build(), DefaultCachePolicy | ECachePolicy::KeepAlive };
				GetCache().Put(MakeArrayView(&PutRequest, 1), RequestOwner,
					[&bSavedToDDC](FCachePutResponse&& Response)
					{
						if (Response.Status == EStatus::Ok)
						{
							bSavedToDDC = true;
						}
					});

				RequestOwner.Wait();

				if (bSavedToDDC)
				{
					SetHasBuildFromDDCError(Resources, false);
					if (Resources.HasStreamingData())
					{
						// Drop streaming data from memory when it has been successfully committed to DDC
						DropBulkData(Resources);
					}
				}
			}

			if (Resources.HasStreamingData() && !bSavedToDDC)
			{
				// Streaming data was not pushed to DDC. Disable DDC streaming flag.
				check(Resources.StreamableMipLevels.GetBulkDataSize() > 0);
				Resources.ResourceFlags &= ~EResourceFlag_StreamingDataInDDC;
			}
		}
	}

	// Sets empty default data. This is used when caching/building is canceled but some form of valid data is needed.
	static void SetDefault(FResources& Resources, EPixelFormat FormatA, EPixelFormat FormatB, const FVector4f& FallbackValueA, const FVector4f& FallbackValueB)
	{
		Resources.Header = FHeader(FIntVector(0, 0, 0), FIntVector(1, 1, 1), FormatA, FormatB, FallbackValueA, FallbackValueB);
		Resources.ResourceFlags = 0;
		Resources.NumMipLevels = 1;
		Resources.StreamingMetaData.Reset();
		Resources.RootData.Reset();
		Resources.StreamableMipLevels.RemoveBulkData();
		Resources.ResourceName.Reset();
		Resources.DDCKeyHash.Reset();
		Resources.DDCChunkIds.Reset();
		Resources.DDCChunkMaxTileIndices.Reset();
		Resources.DDCRebuildState.store(EDDCRebuildState::Initial);
	}

	static void BeginRebuildBulkDataFromCache(FResources& Resources, const UObject* Owner)
	{
		check(IsInitialState(Resources.DDCRebuildState.load()));
		if (!Resources.HasStreamingData() || (Resources.ResourceFlags & EResourceFlag_StreamingDataInDDC) == 0u)
		{
			return;
		}

		using namespace UE::DerivedData;

		const FTileStreamingMetaData& StreamingMetaData = Resources.StreamingMetaData;
		check(!Resources.DDCKeyHash.IsZero());
		*Resources.DDCRequestOwner = MakePimpl<FRequestOwner>(EPriority::Normal);
		Resources.DDCRebuildState.store(EDDCRebuildState::Pending);
		Resources.DDCRebuildNumFinishedRequests.store(0);

		// Lock and realloc bulk data
		Resources.StreamableMipLevels.Lock(LOCK_READ_WRITE);
		const int64 StreamableBulkDataSize = StreamingMetaData.TileDataOffsets.Last() - StreamingMetaData.GetRootTileSize();
		uint8* BulkDataPtr = (uint8*)Resources.StreamableMipLevels.Realloc(StreamableBulkDataSize);

		// Generate requests
		const int32 NumChunks = Resources.DDCChunkIds.Num();
		check(NumChunks > 0);
		TArray<FCacheGetChunkRequest> DDCRequests;
		DDCRequests.Reserve(NumChunks);
		uint32 FirstTileIndexInChunk = StreamingMetaData.FirstStreamingTileIndex;
		for (int32 ChunkIndex = 0; ChunkIndex < NumChunks; ++ChunkIndex)
		{
			FCacheGetChunkRequest& Request = DDCRequests.AddDefaulted_GetRef();
			Request.Name = Owner->GetPathName();
			Request.Key.Bucket = FCacheBucket(TEXT("SparseVolumeTexture"));
			Request.Key.Hash = Resources.DDCKeyHash;
			Request.Id = FValueId(FMemoryView(Resources.DDCChunkIds[ChunkIndex].GetData(), 12));
			Request.UserData = StreamingMetaData.TileDataOffsets[FirstTileIndexInChunk] - StreamingMetaData.GetRootTileSize(); // Store write offset in UserData
			FirstTileIndexInChunk = Resources.DDCChunkMaxTileIndices[ChunkIndex] + 1;
		}

		// Issue requests
		GetCache().GetChunks(DDCRequests, **Resources.DDCRequestOwner,
			[ResourcesPtr = &Resources, BulkDataPtr, NumChunks](FCacheGetChunkResponse&& Response)
			{
				if (Response.Status == EStatus::Ok)
				{
					FMemory::Memcpy(BulkDataPtr + Response.UserData, Response.RawData.GetData(), Response.RawData.GetSize());

					// The last request to finish sets the Succeeded flag
					const int32 NumFinishedRequests = ResourcesPtr->DDCRebuildNumFinishedRequests.fetch_add(1) + 1;
					if (NumFinishedRequests == NumChunks)
					{
						ResourcesPtr->DDCRebuildState.store(EDDCRebuildState::Succeeded);
					}
				}
				else
				{
					ResourcesPtr->DDCRebuildState.store(EDDCRebuildState::Failed);
				}
			});
	}

	static void EndRebuildBulkDataFromCache(FResources& Resources)
	{
		Resources.StreamableMipLevels.Unlock();
		Resources.StreamableMipLevels.SetBulkDataFlags(BULKDATA_Force_NOT_InlinePayload);
		if (*Resources.DDCRequestOwner)
		{
			(*Resources.DDCRequestOwner)->Wait();
			(*Resources.DDCRequestOwner).Reset();
		}
		EDDCRebuildState NewState = Resources.DDCRebuildState.load() != EDDCRebuildState::Failed ?
			EDDCRebuildState::Initial : EDDCRebuildState::InitialAfterFailed;
		Resources.DDCRebuildState.store(NewState);
	}

	static FTileStreamingMetaData CompressTiles(const FPageTopology& Topology, const FDerivedTextureData& DerivedTextureData, TArray<uint8>& OutRootBulkData, TArray64<uint8>& OutStreamingBulkData)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SVT::FResources::Build::CompressTiles);

		const EPixelFormat Formats[] = { DerivedTextureData.Header.AttributesFormats[0], DerivedTextureData.Header.AttributesFormats[1] };
		const int64 FormatSize[] = { GPixelFormats[Formats[0]].BlockBytes, GPixelFormats[Formats[1]].BlockBytes };
		uint8 NullTileValuesU8[2][sizeof(float) * 4] = {};
		int32 NumTextures = 0;
		for (int32 i = 0; i < 2; ++i)
		{
			if (Formats[i] != PF_Unknown)
			{
				++NumTextures;
				SVT::WriteVoxel(0, NullTileValuesU8[i], DerivedTextureData.Header.AttributesFormats[i], DerivedTextureData.Header.FallbackValues[i]);
			}
		}
		const uint8* PhysicalTileData[] = { DerivedTextureData.PhysicalTileDataA.GetData(), DerivedTextureData.PhysicalTileDataB.GetData() };

		const uint32 NumTiles = DerivedTextureData.NumPhysicalTiles;
		const uint32 NumOccupancyWordsPerTexture = NumTiles * SVT::NumOccupancyWordsPerPaddedTile;
		const uint32 NumOccupancyWords = NumTextures * NumOccupancyWordsPerTexture;
		TArray<uint32> OccupancyBits;
		OccupancyBits.SetNumZeroed(NumOccupancyWords);
		uint32* OccupancyBitsPtr[2];
		OccupancyBitsPtr[0] = FormatSize[0] ? OccupancyBits.GetData() : nullptr;
		OccupancyBitsPtr[1] = FormatSize[1] ? (OccupancyBits.GetData() + (FormatSize[0] ? NumOccupancyWordsPerTexture : 0)) : nullptr;

		TStaticArray<TArray<uint16>, 2> NumVoxels;
		NumVoxels[0].SetNumZeroed(NumTiles);
		NumVoxels[1].SetNum((FormatSize[1] > 0) ? NumTiles : 0);

		// Compute occupancy bitmasks and count number of non-fallback voxels per tile
		ParallelFor(NumTiles, [&](int32 TileIndex)
		{
			for (int32 AttributesIdx = 0; AttributesIdx < 2; ++AttributesIdx)
			{
				if (Formats[AttributesIdx] != PF_Unknown)
				{
					NumVoxels[AttributesIdx][TileIndex] = 0;
					for (int64 VoxelIndex = 0; VoxelIndex < SVT::NumVoxelsPerPaddedTile; ++VoxelIndex)
					{
						const uint8* Src = PhysicalTileData[AttributesIdx] + FormatSize[AttributesIdx] * (TileIndex * SVT::NumVoxelsPerPaddedTile + VoxelIndex);
						bool bIsFallbackValue = FMemory::Memcmp(Src, NullTileValuesU8[AttributesIdx], FormatSize[AttributesIdx]) == 0;
						if (!bIsFallbackValue)
						{
							const int64 WordIndex = TileIndex * SVT::NumOccupancyWordsPerPaddedTile + (VoxelIndex / 32);
							OccupancyBitsPtr[AttributesIdx][WordIndex] |= 1u << (static_cast<uint32>(VoxelIndex) % 32u);
							NumVoxels[AttributesIdx][TileIndex]++;
						}
					}
				}
			}
		});

		TArray<uint32> TileDataOffsets;
		TileDataOffsets.SetNum(NumTiles + 1);

		// Compute actual tile data offsets. Each tile stores data like this: | OccupancyBitsA | OccupancyBitsB | VoxelsA | VoxelsB |
		// OccupancyBits A and B always have the same size, but VoxelsA and VoxelsB can vary
		uint32 CurrentOffset = 0;
		for (uint32 TileIndex = 0; TileIndex < NumTiles; ++TileIndex)
		{
			uint32 PrevOffset = CurrentOffset;
			TileDataOffsets[TileIndex] = CurrentOffset;
			CurrentOffset += SVT::NumOccupancyWordsPerPaddedTile * sizeof(uint32) * NumTextures;
			for (int32 AttributesIdx = 0; AttributesIdx < 2; ++AttributesIdx)
			{
				if (Formats[AttributesIdx] != PF_Unknown)
				{
					CurrentOffset += NumVoxels[AttributesIdx][TileIndex] * FormatSize[AttributesIdx];
				}
			}
			checkf(PrevOffset < CurrentOffset, TEXT("SVT streaming data overflowed the uint32 range!"));
		}

		// Write final size at the end of the array so we can compute individual tile sizes as (Offsets[N+1] - Offsets[N])
		TileDataOffsets[NumTiles] = CurrentOffset;

		// Reuse the allocations
		FTileStreamingMetaData StreamingMetaData;
		StreamingMetaData.TileDataOffsets = MoveTemp(TileDataOffsets);
		StreamingMetaData.NumVoxelsA = MoveTemp(NumVoxels[0]);
		StreamingMetaData.FirstStreamingTileIndex = Topology.MipInfo.Last().PageOffset + Topology.MipInfo.Last().PageCount;

		// We're assuming that the very first tile belongs to the root mip and that there is only a maximum of one such tile
		check(Topology.MipInfo.Last().PageOffset == 0);
		check(Topology.MipInfo.Last().PageCount <= 1);
		check(Topology.MipInfo.Last().PageCount == 0 || Topology.TileIndices[0] == 0);

		// Allocate memory for all tiles
		const uint32 RootTileSize = StreamingMetaData.GetRootTileSize();
		OutRootBulkData.SetNum(RootTileSize);
		OutStreamingBulkData.SetNum(CurrentOffset - RootTileSize);

		uint8* RootTileData = OutRootBulkData.GetData();
		uint8* StreamingTileData = OutStreamingBulkData.GetData();

		// Copy tile data to compacted locations
		ParallelFor(NumTiles, [&](uint32 TileIndex)
		{
			const bool bStreamingTile = TileIndex >= StreamingMetaData.FirstStreamingTileIndex;
			uint8* WritePtr = bStreamingTile ? (StreamingTileData + StreamingMetaData.TileDataOffsets[TileIndex] - RootTileSize) : RootTileData;

			const FTileInfo TileInfo = StreamingMetaData.GetTileInfo(TileIndex, FormatSize[0], FormatSize[1]);
			const uint8* BaseWritePtr = WritePtr;

			// Write occupancy bits
			for (int32 AttributesIdx = 0; AttributesIdx < 2; ++AttributesIdx)
			{
				if (Formats[AttributesIdx] != PF_Unknown)
				{
					check(WritePtr == (BaseWritePtr + TileInfo.OccupancyBitsOffsets[AttributesIdx]));
					FMemory::Memcpy(WritePtr, OccupancyBitsPtr[AttributesIdx] + TileIndex * SVT::NumOccupancyWordsPerPaddedTile, SVT::NumOccupancyWordsPerPaddedTile * sizeof(uint32));
					WritePtr += SVT::NumOccupancyWordsPerPaddedTile * sizeof(uint32);
				}
			}

			// Write voxel data
			for (int32 AttributesIdx = 0; AttributesIdx < 2; ++AttributesIdx)
			{
				if (Formats[AttributesIdx] != PF_Unknown)
				{
					check(WritePtr == (BaseWritePtr + TileInfo.VoxelDataOffsets[AttributesIdx]));
					const uint32* TileOccupancyBits = OccupancyBitsPtr[AttributesIdx] + TileIndex * SVT::NumOccupancyWordsPerPaddedTile;

					for (int64 VoxelIndex = 0; VoxelIndex < SVT::NumVoxelsPerPaddedTile; ++VoxelIndex)
					{
						const int64 WordIndex = (VoxelIndex / 32);

						if (TileOccupancyBits[WordIndex] & (1u << (static_cast<uint32>(VoxelIndex) % 32u)))
						{
							const uint8* Src = PhysicalTileData[AttributesIdx] + FormatSize[AttributesIdx] * (TileIndex * SVT::NumVoxelsPerPaddedTile + VoxelIndex);
							FMemory::Memcpy(WritePtr, Src, FormatSize[AttributesIdx]);
							WritePtr += FormatSize[AttributesIdx];
						}
					}
				}
			}
			check((WritePtr - BaseWritePtr) == TileInfo.Size);
		});

		return StreamingMetaData;
	}

	// Caches the derived data (FResources) of Frame to/from DDC and ensures that its FTextureRenderResources exists.
	static void CacheFrame(USparseVolumeTextureFrame& Frame, bool bSkipDDCAndSetResourcesToDefault)
	{
		if (bSkipDDCAndSetResourcesToDefault)
		{
			SetDefault(Frame.Resources, Frame.GetFormat(0), Frame.GetFormat(1), Frame.GetFallbackValue(0), Frame.GetFallbackValue(1));
		}
		else
		{
			Cache(Frame.Resources, &Frame, Frame.SourceData, CastChecked<UStreamableSparseVolumeTexture>(Frame.Owner)->bLocalDDCOnly);
		}
		Frame.CreateTextureRenderResources();
	}

	// Ensures all frames have derived data (based on the source data and the current settings like TextureAddress modes etc.) cached to DDC and are ready for rendering.
	// Disconnects Texture from the streaming manager, caches all frames and finally connects to the streaming manager again.
	virtual void RecacheFrames(UStreamableSparseVolumeTexture& Texture) override
	{
		if (Texture.IsTemplate())
		{
			return;
		}

		if (Texture.InitState != UStreamableSparseVolumeTexture::EInitState_Done)
		{
			UE_LOGF(LogSparseVolumeTexture, Warning, "Tried to cache derived data of an uninitialized SVT: %ls", *Texture.GetName());
			return;
		}

		FScopedSlowTask RecacheTask(static_cast<float>(Texture.Frames.Num() + 2), LOCTEXT("SparseVolumeTextureCacheFrames", "Caching SparseVolumeTexture frames in Derived Data Cache"));
		RecacheTask.MakeDialog(true);

		const bool bCanEverRender = FApp::CanEverRender();
		if (bCanEverRender)
		{
			GetStreamingManager().Remove_GameThread(&Texture);
		}

		RecacheTask.EnterProgressFrame(1.0f);

		bool bCanceled = false;
		for (USparseVolumeTextureFrame* Frame : Texture.Frames)
		{
			check(Frame); // RecacheFrames() is assumed to never be called when the Frames array is invalid (has nullptr elements). Elements may be nulled as part of deleting the SVT.
			if (!bCanceled && RecacheTask.ShouldCancel())
			{
				bCanceled = true;
				UE_LOGF(LogSparseVolumeTexture, Warning, "Canceled '%ls' SparseVolumeTexture caching. All frames not yet cached will be empty!", *Texture.GetName());
			}
			if (!bCanceled)
			{
				RecacheTask.EnterProgressFrame(1.0f);
			}

			// Even when the user cancels the caching, we still need valid data, so skip any DDC interactions and any actual building and instead just set the FResources
			// of the frame to (valid) empty/default data.
			const bool bSkipDDCAndSetResourcesToDefault = bCanceled;
			CacheFrame(*Frame, bSkipDDCAndSetResourcesToDefault);
		}

		if (!bCanceled)
		{
			RecacheTask.EnterProgressFrame(1.0f);
		}

		if (bCanEverRender)
		{
			GetStreamingManager().Add_GameThread(&Texture);
		}
	}

	virtual bool IsCachedCookedPlatformDataLoaded(USparseVolumeTextureFrame& Frame) override
	{
		bool bFailed = false;
		if (!RebuildBulkDataFromCacheAsync(Frame.Resources, &Frame, bFailed))
		{
			return false;
		}

		if (bFailed)
		{
			UE_LOGF(LogSparseVolumeTexture, Log, "Failed to recover SparseVolumeTexture streaming from DDC for '%ls' Frame %i. Rebuilding and retrying.", *Frame.Owner->GetPathName(), Frame.FrameIndex);

			Cache(Frame.Resources, &Frame, Frame.SourceData, CastChecked<UStreamableSparseVolumeTexture>(Frame.Owner)->bLocalDDCOnly);
			return false;
		}

		return true;
	}

	virtual void ClearCachedCookedPlatformData(USparseVolumeTextureFrame& Frame) override
	{
		DropBulkData(Frame.Resources);
	}
};

static FSparseVolumeTextureBuilder GSparseVolumeTextureBuilder;

}
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_EDITOR
