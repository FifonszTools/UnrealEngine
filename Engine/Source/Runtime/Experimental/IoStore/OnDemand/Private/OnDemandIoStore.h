// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "Async/Async.h"
#include "Async/Mutex.h"
#include "Async/SharedMutex.h"
#include "Containers/AnsiString.h"
#include "Containers/BitArray.h"
#include "Containers/StaticBitArray.h"
#include "DiskCacheGovernor.h"
#include "IasCache.h"
#include "IO/HttpIoDispatcher.h"
#include "IO/IoBuffer.h"
#include "IO/IoChunkEncoding.h"
#include "IO/IoChunkId.h"
#include "IO/IoContainerHeader.h"
#include "IO/IoDispatcherDebugInfo.h"
#include "IO/IoDispatcherRequestObserver.h"
#include "IO/IoHash.h"
#include "IO/IoStoreOnDemandInternals.h"
#include "IO/PlatformIoDispatcher.h"
#include "IO/OnDemandDevelopmentExtension.h"
#include "IO/Serialization/OnDemandContainerToc.h"
#include "OnDemandContentFilter.h"
#include "OnDemandContentInstallReplay.h"
#include "OnDemandHostGroupRegistry.h"
#include "OnDemandPackageLookup.h"
#include "Misc/AES.h"
#include "Misc/EnumClassFlags.h"
#include "Serialization/AsyncPackageImportObserver.h"
#include "Templates/Function.h"

#include <atomic>

class FPackageId;
class IAsyncReadFileHandle;
enum class EForkProcessRole : uint8;

namespace UE::IoStore
{

class FOnDemandDebugCommands;
class FOnDemandContentInstaller;
struct FOnDemandInstallCacheConfig;
enum class ELogOnDemandCacheUsage : uint8;

using FSharedPackageStoreBackend	= TSharedPtr<class IOnDemandPackageStoreBackend>;
using FSharedInstallCache			= TSharedPtr<class IOnDemandInstallCache>;
using FSharedHttpIoBackend			= TSharedPtr<class IOnDemandHttpIoDispatcherBackend>;

///////////////////////////////////////////////////////////////////////////////
bool IsDevModeEnabled();
bool IsPackageStreamingEnabled();

///////////////////////////////////////////////////////////////////////////////
enum class EOnDemandContainerFlags : uint8
{
	None					= 0,
	PendingEncryptionKey	= (1 << 0),
	Mounted					= (1 << 1),
	StreamOnDemand			= (1 << 2),
	InstallOnDemand			= (1 << 3),
	Encrypted				= (1 << 4),
	WithSoftReferences		= (1 << 5),
	PendingHostGroup		= (1 << 6),
	Patch					= (1 << 7),
	Last = Patch
};
ENUM_CLASS_FLAGS(EOnDemandContainerFlags);

///////////////////////////////////////////////////////////////////////////////
using FOnDemandPartitionEntry			= UE::IoStore::Serialization::V2::FOnDemandPartitionEntry;
using FOnDemandChunkEntry				= UE::IoStore::Serialization::V2::FOnDemandChunkEntry;
using FOnDemandAttachedChunkEntry		= UE::IoStore::Serialization::V2::FOnDemandAttachedChunkEntry;
using FOnDemandTagSet					= UE::IoStore::Serialization::V2::FOnDemandTagSetEntry;
using FOnDemandTocStorage				= UE::IoStore::Serialization::FOnDemandTocStorage;
using FOnDemandContainerTocHeaderView	= UE::IoStore::Serialization::V2::FOnDemandContainerTocHeaderView;
using FOnDemandPartitionHash			= UE::IoStore::Serialization::V2::FOnDemandPartitionHash;
using FOnDemandChunkHash				= UE::IoStore::Serialization::V2::FOnDemandChunkHash;
using FSharedOnDemandContainer			= TSharedPtr<struct FOnDemandContainer>;
using FWeakOnDemandContainer			= TWeakPtr<struct FOnDemandContainer>;

///////////////////////////////////////////////////////////////////////////////
struct FOnDemandChunkEntryReferences
{
	inline void		Init(int32 NumChunks);
	inline void		AddRef(int32 Index);
	inline bool		TryAddRef(int32 Index);
	inline void		Release(int32 Index);
	inline int32	GetRefCount(int32 Index) const;

	mutable TArray<std::atomic_int32_t> RefCounts;
};

///////////////////////////////////////////////////////////////////////////////
void FOnDemandChunkEntryReferences::Init(int32 NumChunks)
{
	RefCounts.SetNum(NumChunks);
	for (std::atomic_int32_t& RefCont : RefCounts)
	{
		RefCont.store(0);
	}
}

void FOnDemandChunkEntryReferences::AddRef(int32 Index)
{
	const int32 Prev = RefCounts[Index].fetch_add(1, std::memory_order_acq_rel);
	check(Prev >= 0);
}

bool FOnDemandChunkEntryReferences::TryAddRef(int32 Index)
{
	int32 RefCount = RefCounts[Index].load(std::memory_order_relaxed);
	while (RefCount > 0)
	{
		if (RefCounts[Index].compare_exchange_weak(RefCount, RefCount + 1, std::memory_order_relaxed, std::memory_order_relaxed))
		{
			return true;
		}
	}
	return false;
}

void FOnDemandChunkEntryReferences::Release(int32 Index)
{
	const int32 Prev = RefCounts[Index].fetch_sub(1, std::memory_order_acq_rel);
	check(Prev > 0);
}

int32 FOnDemandChunkEntryReferences::GetRefCount(int32 Index) const
{
	return RefCounts[Index].load(std::memory_order_relaxed);
}

///////////////////////////////////////////////////////////////////////////////
/** The TOC file the attached chunks of a container are read from. The handles are opened on the first read and closed with the container. */
struct FOnDemandAttachedChunkFile
{
	UE_NONCOPYABLE(FOnDemandAttachedChunkFile);

											FOnDemandAttachedChunkFile(FString InPath, int64 InSectionOffset)
												: Path(MoveTemp(InPath))
												, SectionOffset(InSectionOffset) { }
											~FOnDemandAttachedChunkFile();

	const FString							Path;
	/** Offset of the attached chunk section in the file, the entry offsets are relative to it. */
	const int64								SectionOffset;
	UE::FMutex								Mutex;
	FIoFileHandle							PlatformHandle;
	TSharedPtr<IAsyncReadFileHandle>		AsyncHandle;
};

///////////////////////////////////////////////////////////////////////////////
/**
 * Unique package IDs in the order of their chunks in a container's ChunkIds, for FOnDemandContainer::ForEachPackageChunk.
 * The constructor sorts and removes duplicates, so the order cannot be broken after construction.
 */
class FPackageIdsInChunkIdOrder
{
public:
	explicit FPackageIdsInChunkIdOrder(TArray<FPackageId>&& InPackageIds);

	TConstArrayView<FPackageId> GetPackageIds() const
	{
		return PackageIds;
	}

private:
	TArray<FPackageId> PackageIds;
};

///////////////////////////////////////////////////////////////////////////////
struct FOnDemandContainer
{
	FString									UniqueName() const;
	inline FString							Name() const;
	FIoContainerId							ContainerId() const { return HeaderView.ContainerId(); }
	const FGuid&							EncryptionKeyGuid() const { return HeaderView.EncryptionKeyGuid(); }
	uint32									BlockSize() const { return HeaderView.BlockSize(); }
	inline int32							GetNumChunks() const;
	inline int32							FindChunkEntryIndex(const FIoChunkId& ChunkId) const;
	inline const FOnDemandChunkEntry*		FindChunkEntry(const FIoChunkId& ChunkId, int32* OutIndex = nullptr) const;
	/**
	 * Visits every chunk of each package in this container, whatever its chunk index, cooked index or type, with
	 * one pass over the chunk IDs. PackageIndex is the index in PackageIds.GetPackageIds().
	 */
	void									ForEachPackageChunk(
												const FPackageIdsInChunkIdOrder& PackageIds,
												TFunctionRef<void(int32 PackageIndex, const FIoChunkId& ChunkId, int32 EntryIndex)> Visitor) const;
	inline TBitArray<>						GetReferencedChunkEntries() const;
	inline bool								IsContainerHeaderMounted() const;
											/** Finds the entry of an encoded chunk stored in the TOC, readable without being installed. */
	inline const FOnDemandAttachedChunkEntry* FindAttachedChunkEntry(const FIoChunkId& ChunkId) const;

											// NOTE: Reference tracking are only setup for containers
											// with EOnDemandContainerFlags::InstallOnDemand or when package streaming is enabled.
	inline bool								IsReferenced(int32 ChunkEntryIndex) const;
	inline bool								IsReferenced() const;

	inline FAnsiString						GetTestUrl();
	bool									HasAnyFlags(EOnDemandContainerFlags Contains) const { return EnumHasAnyFlags(Flags, Contains); }
	bool									HasAllFlags(EOnDemandContainerFlags Contains) const { return EnumHasAllFlags(Flags, Contains); }

	FAES::FAESKey							EncryptionKey;
	FOnDemandTocStorage						Storage;
	FOnDemandContainerTocHeaderView			HeaderView;
	FIoBuffer								ContainerHeaderChunk;
	/** A header read in place borrows its bytes from Storage's mapping. */
	FIoContainerHeaderStorage				ContainerHeaderStorage;
	FIoContainerHeaderView					ContainerHeader;
	/** Per package of ContainerHeader, set for patch containers only. */
	TArray<EIoContainerHeaderPatchFlags>	PackagePatchFlags;
	/** The TOC's unchecked tables until the header is mounted, then only tables validated against a header read in place. */
	FOnDemandPackageLookup					PackageLookup;
	/** iax.CompactPackageStoreEnabled when the container was mounted. */
	bool									bCompactPackageStore = false;
	FString									MountId;
	int32									MountOrder = 0;
	uint32									MountSeqNo = 0;
	/** Path of the .uondemandtoc this container was read from. MountIds are chosen by callers, so this is the only link back to a file. */
	FString									TocPath;
	TConstArrayView<FOnDemandPartitionEntry> PartitionEntries;
	TConstArrayView<FIoChunkId>				ChunkIds;
	TConstArrayView<FOnDemandChunkEntry> 	ChunkEntries;
	TConstArrayView<uint32>					BlockSizes;
	TConstArrayView<FIoBlockHash>			BlockHashes;
	TConstArrayView<FOnDemandTagSet>		TagSets;
	TConstArrayView<uint32>					TagSetIndices;
	/** Sorted by chunk ID, points into Storage. Only set for install on-demand containers. */
	TConstArrayView<FOnDemandAttachedChunkEntry> AttachedChunkEntries;
	/** The attached chunk section in Storage, the entry offsets are relative to it. Empty when the chunks are read from AttachedChunkFile. */
	FMemoryView								AttachedChunks;
	/** Set when the attached chunks stay in the TOC file, which isn't memory mapped. */
	TUniquePtr<FOnDemandAttachedChunkFile>	AttachedChunkFile;
	FOnDemandChunkEntryReferences			ChunkReferences;
	FIoRelativeUrl							RelativeUrl;
	FName									CompressionFormat;
	FName									HostGroupName = FOnDemandHostGroupRegistry::DefaultHostGroupName;
	EOnDemandContainerFlags 				Flags = EOnDemandContainerFlags::None;
	EOnDemandInstallCasType					InstallCasType = EOnDemandInstallCasType::General;
};

///////////////////////////////////////////////////////////////////////////////
inline FString FOnDemandContainer::Name() const
{
	return FString(HeaderView.ContainerName());
}

bool FOnDemandContainer::IsContainerHeaderMounted() const
{
	return ContainerHeaderStorage.GetStorageType() != EIoContainerHeaderStorageType::Empty;
}

/** Returns true for an optional segment (.o) container, whose packages replace the same packages of its base container. */
bool IsOptionalSegmentContainer(const FOnDemandContainer& Container);
int32 FOnDemandContainer::GetNumChunks() const
{
	return ChunkIds.Num();
}

int32 FOnDemandContainer::FindChunkEntryIndex(const FIoChunkId& ChunkId) const
{
	if (const int32 Index = Algo::LowerBound(ChunkIds, ChunkId); Index < ChunkIds.Num())
	{
		if (ChunkIds[Index] == ChunkId)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

const FOnDemandChunkEntry* FOnDemandContainer::FindChunkEntry(const FIoChunkId& ChunkId, int32* OutIndex) const
{
	if (int32 Index = FindChunkEntryIndex(ChunkId); Index != INDEX_NONE)
	{
		if (OutIndex != nullptr)
		{
			*OutIndex = Index;
		}
		return &ChunkEntries[Index];
	}

	return nullptr;
}

TBitArray<> FOnDemandContainer::GetReferencedChunkEntries() const
{
	const int32 Num = ChunkEntries.Num();
	TBitArray<> Indices;
	Indices.SetNum(Num, false);

	for (int32 Idx = 0; Idx < Num; ++Idx)
	{
		Indices[Idx] = ChunkReferences.GetRefCount(Idx) > 0;
	}

	return Indices;
}

const FOnDemandAttachedChunkEntry* FOnDemandContainer::FindAttachedChunkEntry(const FIoChunkId& ChunkId) const
{
	const int32 Index = Algo::BinarySearchBy(AttachedChunkEntries, ChunkId, &FOnDemandAttachedChunkEntry::ChunkId);
	return Index != INDEX_NONE ? &AttachedChunkEntries[Index] : nullptr;
}

bool FOnDemandContainer::IsReferenced(int32 ChunkEntryIndex) const
{
	return ChunkReferences.GetRefCount(ChunkEntryIndex) > 0;
}

bool FOnDemandContainer::IsReferenced() const
{
	// By default content tracking is only used for installed content
	if (HasAnyFlags(EOnDemandContainerFlags::StreamOnDemand) && !IsPackageStreamingEnabled())
	{
		return false;
	}

	for (int32 Idx = 0, Num = ChunkEntries.Num(); Idx < Num; ++Idx)
	{
		if (ChunkReferences.GetRefCount(Idx) > 0)
		{
			return true;
		}
	}

	return false;
}

FAnsiString FOnDemandContainer::GetTestUrl()
{
	if (ChunkEntries.IsEmpty())
	{
		return FAnsiString();
	}

	TAnsiStringBuilder<41> HashString;
	HashString << PartitionEntries[ChunkEntries[0].PartitionIndex].Hash;

	TAnsiStringBuilder<256> Url;
	Url << RelativeUrl.GetView()
		<< "/" << HashString.ToView().Left(2)
		<< "/" << HashString
		<< UE::IoStore::Serialization::FOnDemandFileExt::Partition;

	return Url.ToString();
}

///////////////////////////////////////////////////////////////////////////////
struct FOnDemandChunkInfo
{
											FOnDemandChunkInfo() = default;
											FOnDemandChunkInfo(const FOnDemandChunkInfo& Other)
												: SharedContainer(Other.SharedContainer)
												, Entry(Other.Entry) { }
											FOnDemandChunkInfo(FOnDemandChunkInfo&& Other)
												: SharedContainer(MoveTemp(Other.SharedContainer))
												, Entry(Other.Entry) { }

	const FOnDemandChunkHash&				Hash() const { return Entry.Hash; }
	inline const FIoChunkId&				Id() const;
	const FIoHash&							PartitionHash() const { return SharedContainer->PartitionEntries[Entry.PartitionIndex].Hash; }
	uint32									PartitionOffset() const { return Entry.PartitionOffset; }
	uint32									RawSize() const { return Entry.RawSize; }
	uint32									EncodedSize() const { return Entry.EncodedSize; }
	uint32									DiskSize() const { return Entry.GetDiskSize(); }
	uint32									BlockSize() const { return SharedContainer->BlockSize(); }
	FName									CompressionFormat() const { return SharedContainer->CompressionFormat; }
	FMemoryView								EncryptionKey() const { return FMemoryView(SharedContainer->EncryptionKey.Key, FAES::FAESKey::KeySize); }
	inline TConstArrayView<uint32>			Blocks() const;
	inline TConstArrayView<FIoBlockHash>	BlockHashes() const;
	FIoRelativeUrl							RelativeUrl() const { return SharedContainer->RelativeUrl; }
	const FOnDemandChunkEntry&				ChunkEntry() const { return Entry; }
	FName									HostGroupName() const { return SharedContainer->HostGroupName; }
	FString									ContainerName() const { return SharedContainer->Name(); }

	bool									IsEncrypted() const { return SharedContainer->HasAnyFlags(EOnDemandContainerFlags::Encrypted); }
	bool									IsValid() const { return SharedContainer.IsValid(); }
	operator								bool() const { return IsValid(); }
	
	inline static FOnDemandChunkInfo		Find(FSharedOnDemandContainer Container, const FIoChunkId& ChunkId);

	static const FOnDemandChunkEntry		NullEntry;

	explicit FOnDemandChunkInfo(FSharedOnDemandContainer InContainer, const FOnDemandChunkEntry& InEntry = FOnDemandChunkInfo::NullEntry)
		: SharedContainer(InContainer)
		, Entry(InEntry)
	{
		check(
			(&Entry == &NullEntry) || (
				(SharedContainer != nullptr) &&
				(SharedContainer->ChunkEntries.Num() > 0) &&
				(&Entry >= SharedContainer->ChunkEntries.GetData()) && 
				(&Entry <= &SharedContainer->ChunkEntries.Last())
			)
		);
	}

	FSharedOnDemandContainer	SharedContainer;
	const FOnDemandChunkEntry&	Entry = NullEntry;
};

const FIoChunkId& FOnDemandChunkInfo::Id() const
{
	if (&Entry == &NullEntry)
	{
		return FIoChunkId::InvalidChunkId;
	}

	const int32 Index = IntCastChecked<int32>(&Entry - SharedContainer->ChunkEntries.GetData());
	return SharedContainer->ChunkIds[Index];
}

TConstArrayView<uint32> FOnDemandChunkInfo::Blocks() const
{
	// When the chunk entry has a single compression block the block size is inlined into the block info as the first 4 bytes
	return Entry.BlockInfo.Count() > 1
		? TConstArrayView<uint32>(SharedContainer->BlockSizes.GetData() + Entry.BlockInfo.Offset(), Entry.BlockInfo.Count())
		: TConstArrayView<uint32>(Entry.BlockInfo.Data(), 1);
}

TConstArrayView<FIoBlockHash> FOnDemandChunkInfo::BlockHashes() const
{
	// When the chunk entry has a single compression block the block hash is inlined into the block info as the second 4 bytes.
	// A container whose chunks all have a single block has an empty block table, but its hashes are still inlined.
	if (Entry.BlockInfo.Count() > 1)
	{
		return SharedContainer->BlockHashes.IsEmpty()
			? TConstArrayView<FIoBlockHash>()
			: TConstArrayView<FIoBlockHash>(SharedContainer->BlockHashes.GetData() + Entry.BlockInfo.Offset(), Entry.BlockInfo.Count());
	}
	return TConstArrayView<FIoBlockHash>(Entry.BlockInfo.Data() + 1, 1);
}

FOnDemandChunkInfo FOnDemandChunkInfo::Find(FSharedOnDemandContainer Container, const FIoChunkId& ChunkId)
{
	check(Container.IsValid());
	if (const FOnDemandChunkEntry* Entry = Container->FindChunkEntry(ChunkId))
	{
		return FOnDemandChunkInfo(Container, *Entry);
	}

	return FOnDemandChunkInfo();
}

///////////////////////////////////////////////////////////////////////////////
struct FOnDemandChunkInfoListBase
{
											FOnDemandChunkInfoListBase() = default;
											explicit FOnDemandChunkInfoListBase(FSharedOnDemandContainer InContainer)
												: SharedContainer(MoveTemp(InContainer))
											{}

	const FOnDemandChunkHash&				Hash(int32 Index) const { return ChunkEntry(Index).Hash; }
	const FIoChunkId&						Id(int32 Index) const { return SharedContainer->ChunkIds[Index]; }
	const FIoHash&							PartitionHash(int32 Index) const { return SharedContainer->PartitionEntries[ChunkEntry(Index).PartitionIndex].Hash; }
	uint32									PartitionOffset(int32 Index) const { return ChunkEntry(Index).PartitionOffset; }
	uint32									RawSize(int32 Index) const { return ChunkEntry(Index).RawSize; }
	uint32									EncodedSize(int32 Index) const { return ChunkEntry(Index).EncodedSize; }
	uint32									DiskSize(int32 Index) const { return ChunkEntry(Index).GetDiskSize(); }
	uint32									BlockSize() const { return SharedContainer->BlockSize(); }
	FName									CompressionFormat() const { return SharedContainer->CompressionFormat; }
	FMemoryView								EncryptionKey() const { return FMemoryView(SharedContainer->EncryptionKey.Key, FAES::FAESKey::KeySize); }
	inline TConstArrayView<uint32>			Blocks(int32 Index) const;
	inline TConstArrayView<FIoBlockHash>	BlockHashes(int32 Index) const;
	FIoRelativeUrl							RelativeUrl() const { return SharedContainer->RelativeUrl; }
	const FOnDemandChunkEntry&				ChunkEntry(int32 Index) const { return SharedContainer->ChunkEntries[Index]; }
	FName									HostGroupName() const { return SharedContainer->HostGroupName; }

	bool									IsValid() const { return SharedContainer.IsValid(); }
	operator								bool() const { return IsValid(); }

	FSharedOnDemandContainer				SharedContainer;
};

TConstArrayView<uint32> FOnDemandChunkInfoListBase::Blocks(int32 Index) const
{
	const FOnDemandChunkEntry& E = ChunkEntry(Index);
	// When the chunk entry has a single compression block the block size is inlined into the block info as the first 4 bytes
	return E.BlockInfo.Count() > 1
		? TConstArrayView<uint32>(SharedContainer->BlockSizes.GetData() + E.BlockInfo.Offset(), E.BlockInfo.Count())
		: TConstArrayView<uint32>(E.BlockInfo.Data(), 1);
}

TConstArrayView<FIoBlockHash> FOnDemandChunkInfoListBase::BlockHashes(int32 Index) const
{
	const FOnDemandChunkEntry& E = ChunkEntry(Index);
	// When the chunk entry has a single compression block the block hash is inlined into the block info as the second 4 bytes.
	// A container whose chunks all have a single block has an empty block table, but its hashes are still inlined.
	if (E.BlockInfo.Count() > 1)
	{
		return SharedContainer->BlockHashes.IsEmpty()
			? TConstArrayView<FIoBlockHash>()
			: TConstArrayView<FIoBlockHash>(SharedContainer->BlockHashes.GetData() + E.BlockInfo.Offset(), E.BlockInfo.Count());
	}
	return TConstArrayView<FIoBlockHash>(E.BlockInfo.Data() + 1, 1);
}

///////////////////////////////////////////////////////////////////////////////
// NOTE: Hash and equality only used the index part 
struct FOnDemandChunkInfoIndex
{
	static constexpr uint32 MaxIndexBits = 30;
	static constexpr uint32 InvalidIndex = (1u << MaxIndexBits) - 1; // reserved sentinel

	FOnDemandChunkInfoIndex()
		: Data(~uint32(0))
	{ }

	FOnDemandChunkInfoIndex(int32 ChunkEntryIndex, bool bInReferenced = false)
	{
		if (ChunkEntryIndex < 0)
		{
			Data = ~uint32(0);
		}
		else
		{
			check(uint32(ChunkEntryIndex) < InvalidIndex);
			Index		= uint32(ChunkEntryIndex);
			bReferenced = bInReferenced ? 1u : 0u;
			_NotUsed	= 0;
		}
	}

	int32	ChunkIndex() const			{ return int32(Index); }
	bool	IsReferenced() const		{ return bReferenced != 0; }
	void	SetReferenced(bool bValue)	{ bReferenced = bValue ? 1u : 0u; }
	bool	IsValid() const				{ return Index != InvalidIndex; }

	friend inline bool operator==(FOnDemandChunkInfoIndex LHS, FOnDemandChunkInfoIndex RHS)
	{
		return LHS.Index == RHS.Index;
	}

	friend inline bool operator!=(FOnDemandChunkInfoIndex LHS, FOnDemandChunkInfoIndex RHS)
	{
		return LHS.Index != RHS.Index;
	}

	friend inline bool operator<(FOnDemandChunkInfoIndex LHS, FOnDemandChunkInfoIndex RHS)
	{
		return LHS.Index < RHS.Index;
	}

	friend inline uint32 GetTypeHash(FOnDemandChunkInfoIndex Idx)
	{
		return GetTypeHash(Idx.Index);
	}

private:
	union
	{
		struct
		{
			uint32 Index: 30;
			uint32 bReferenced: 1;
			uint32 _NotUsed: 1;
		};
		uint32 Data;
	};
};
static_assert(sizeof(FOnDemandChunkInfoIndex) == sizeof(uint32));

///////////////////////////////////////////////////////////////////////////////
template<typename Allocator /*= FDefaultAllocator*/>
struct TOnDemandChunkInfoList : public FOnDemandChunkInfoListBase
{
	/** Sorted by entry index, without duplicates. */
	using FStorage = TArray<FOnDemandChunkInfoIndex, Allocator>;

	TOnDemandChunkInfoList() = default;

	explicit TOnDemandChunkInfoList(FSharedOnDemandContainer InContainer)
		: FOnDemandChunkInfoListBase(MoveTemp(InContainer))
	{}

	int32 Num() const { return Indices.Num(); }

	void Add(int32 EntryIndex)
	{
		FindOrAdd(EntryIndex);
	}

	/** Adds entry indices in any order. They are sorted once and merged in, where Add moves the tail of the list for each one. */
	void AddUnsorted(TArray<int32>&& InEntryIndices)
	{
		// Takes the storage, so it is freed on return rather than when the caller's array is
		TArray<int32> EntryIndices = MoveTemp(InEntryIndices);
		Algo::Sort(EntryIndices);
		EntryIndices.SetNum(Algo::Unique(EntryIndices), EAllowShrinking::No);
		check(EntryIndices.IsEmpty() || EntryIndices[0] >= 0);

		MergeSorted(EntryIndices, [](FOnDemandChunkInfoIndex&)
		{
		});
	}

	inline uint64 TotalDiskSize() const
	{
		uint64 OutDiskSize = 0;
		for (FOnDemandChunkInfoIndex Idx : Indices)
		{
			OutDiskSize += DiskSize(Idx.ChunkIndex());
		}

		return OutDiskSize;
	}

	void AddRef(int32 ChunkEntryIndex)
	{
		const int32 FoundIndex = Algo::BinarySearch(Indices, FOnDemandChunkInfoIndex(ChunkEntryIndex));
		if (FoundIndex == INDEX_NONE)
		{
			checkNoEntry();
			return;
		}

		AddRef(Indices[FoundIndex]);
	}

	void AddRef(FOnDemandChunkInfoIndex& Idx)
	{
		if (Idx.IsReferenced() == false)
		{
			SharedContainer->ChunkReferences.AddRef(Idx.ChunkIndex());
			Idx.SetReferenced(true);
		}
	}

	void AddRefs()
	{
		for (FOnDemandChunkInfoIndex& Idx : Indices)
		{
			if (Idx.IsReferenced() == false)
			{
				SharedContainer->ChunkReferences.AddRef(Idx.ChunkIndex());
				Idx.SetReferenced(true);
			}
		}
	}

	/** On failure, the caller must release any references acquired so far. */
	bool TryAddRefs()
	{
		for (FOnDemandChunkInfoIndex& Idx : Indices)
		{
			if (Idx.IsReferenced() == false)
			{
				if (SharedContainer->ChunkReferences.TryAddRef(Idx.ChunkIndex()) == false)
				{
					return false;
				}
				Idx.SetReferenced(true);
			}
		}
		return true;
	}

	void ReleaseRefs()
	{
		for (FOnDemandChunkInfoIndex& Idx : Indices)
		{
			if (Idx.IsReferenced())
			{
				SharedContainer->ChunkReferences.Release(Idx.ChunkIndex());
				Idx.SetReferenced(false);
			}
		}
	}

	/** Drop the entries that hold no reference, so only the chunks that were pinned remain. */
	void RemoveUnreferenced()
	{
		Indices.RemoveAll([](const FOnDemandChunkInfoIndex& Idx)
		{
			return Idx.IsReferenced() == false;
		});
	}

	void AddRefsFrom(TOnDemandChunkInfoList&& Other)
	{
		// Append entries from the other list and update the container ref counts accordingly. Both lists are sorted, so they
		// are merged rather than inserting each entry
		check(SharedContainer == Other.SharedContainer);

		MergeSorted(Other.Indices, [this](FOnDemandChunkInfoIndex& Idx)
		{
			AddRef(Idx);
		});

		Other.ReleaseRefs();
	}

	SIZE_T GetAllocatedSize() const
	{
		return Indices.GetAllocatedSize();
	}

	void ReleaseRefsAndEmpty()
	{
		ReleaseRefs();
		Indices.Empty();
	}

	template<typename Callable>
	void ForEachChunkEntry(Callable&& Fn) const
	{
		for (const FOnDemandChunkInfoIndex& Idx : Indices)
		{
			const int32 EntryIndex = Idx.ChunkIndex();
			Fn(SharedContainer->ChunkIds[EntryIndex], SharedContainer->ChunkEntries[EntryIndex]);
		}
	}

	auto begin()		{ return Indices.begin(); }
	auto end()			{ return Indices.end(); }
	auto begin() const	{ return Indices.begin(); }
	auto end() const	{ return Indices.end(); }

private:
	/** Up to this many added entries, inserting each one costs less than the merge, which reads the whole list twice. */
	static constexpr int32 MaxInsertedEntries = 32;

	static int32 GetEntryIndex(int32 EntryIndex)
	{
		return EntryIndex;
	}

	static int32 GetEntryIndex(FOnDemandChunkInfoIndex Idx)
	{
		return Idx.ChunkIndex();
	}

	FOnDemandChunkInfoIndex& FindOrAdd(int32 EntryIndex)
	{
		check(EntryIndex != INDEX_NONE);
		const FOnDemandChunkInfoIndex Idx(EntryIndex);
		const int32 InsertIndex = Algo::LowerBound(Indices, Idx);
		if (InsertIndex < Indices.Num() && Indices[InsertIndex] == Idx)
		{
			return Indices[InsertIndex];
		}

		return Indices.Insert_GetRef(Idx, InsertIndex);
	}

	/**
	 * Adds an array of entries or entry indices that is sorted by entry index without duplicates. OnEntry is called with the
	 * list's element for each one, whether it was added or the list already had it, in which case it keeps its reference.
	 * The merge grows the list by the number of missing entries and fills it from the back, so it allocates nothing when
	 * every entry is already in the list.
	 */
	template<typename RangeType, typename OnEntryType>
	void MergeSorted(const RangeType& Added, OnEntryType&& OnEntry)
	{
		using FAddedElement = typename RangeType::ElementType;

#if DO_GUARD_SLOW
		for (int32 AddedIndex = 1; AddedIndex < Added.Num(); ++AddedIndex)
		{
			checkSlow(GetEntryIndex(Added[AddedIndex - 1]) < GetEntryIndex(Added[AddedIndex]));
		}
#endif // DO_GUARD_SLOW

		if (Added.IsEmpty())
		{
			return;
		}

		if (Added.Num() <= MaxInsertedEntries)
		{
			for (const FAddedElement& AddedElement : Added)
			{
				OnEntry(FindOrAdd(GetEntryIndex(AddedElement)));
			}

			return;
		}

		const int32 NumExisting = Indices.Num();
		int32 NumMissing = 0;
		int32 ExistingIndex = 0;
		for (const FAddedElement& AddedElement : Added)
		{
			const int32 AddedEntryIndex = GetEntryIndex(AddedElement);
			while (ExistingIndex < NumExisting && Indices[ExistingIndex].ChunkIndex() < AddedEntryIndex)
			{
				++ExistingIndex;
			}

			if (ExistingIndex < NumExisting && Indices[ExistingIndex].ChunkIndex() == AddedEntryIndex)
			{
				++ExistingIndex;
			}
			else
			{
				++NumMissing;
			}
		}

		Indices.AddUninitialized(NumMissing);

		// Filled from the back, the write position stays at or after the read position, so no unread entry is overwritten
		int32 ReadIndex = NumExisting - 1;
		int32 WriteIndex = Indices.Num() - 1;
		for (int32 AddedIndex = Added.Num() - 1; AddedIndex >= 0; --AddedIndex)
		{
			const int32 AddedEntryIndex = GetEntryIndex(Added[AddedIndex]);
			while (ReadIndex >= 0 && Indices[ReadIndex].ChunkIndex() > AddedEntryIndex)
			{
				Indices[WriteIndex] = Indices[ReadIndex];
				--WriteIndex;
				--ReadIndex;
			}

			if (ReadIndex >= 0 && Indices[ReadIndex].ChunkIndex() == AddedEntryIndex)
			{
				Indices[WriteIndex] = Indices[ReadIndex];
				--ReadIndex;
			}
			else
			{
				Indices[WriteIndex] = FOnDemandChunkInfoIndex(AddedEntryIndex);
			}

			OnEntry(Indices[WriteIndex]);
			--WriteIndex;
		}

		checkSlow(WriteIndex == ReadIndex);
	}

	FStorage Indices;
};

using FOnDemandChunkInfoList = TOnDemandChunkInfoList<FDefaultAllocator>;

///////////////////////////////////////////////////////////////////////////////
struct FOnDemandResolvedChunkEntries
{
	inline FOnDemandChunkInfoList&	AddContainer(const FSharedOnDemandContainer& Container);
	inline void						AddRefsFrom(FOnDemandResolvedChunkEntries&& Other);
	inline void						ReleaseRefsAndEmpty();
	inline int32					ChunkCount() const;
	inline SIZE_T					GetAllocatedSize() const;
	
	auto begin()					{ return Entries.begin(); }
	auto end()						{ return Entries.end(); }
	auto begin() const				{ return Entries.begin(); }
	auto end() const				{ return Entries.end(); }

	FOnDemandChunkInfoList&			operator[](int32 Idx)		{ return Entries[Idx]; }
	const FOnDemandChunkInfoList&	operator[](int32 Idx) const { return Entries[Idx]; }

	TArray<FOnDemandChunkInfoList> Entries;
};

///////////////////////////////////////////////////////////////////////////////
FOnDemandChunkInfoList& FOnDemandResolvedChunkEntries::AddContainer(const FSharedOnDemandContainer& Container)
{
	for (FOnDemandChunkInfoList& Indices : Entries)
	{
		if (Indices.SharedContainer == Container)
		{
			return Indices;
		}
	}

	return Entries.Emplace_GetRef(Container);
}

void FOnDemandResolvedChunkEntries::AddRefsFrom(FOnDemandResolvedChunkEntries&& Other)
{
	for (FOnDemandChunkInfoList& OtherEntries : Other.Entries)
	{
		FOnDemandChunkInfoList& NewOrExisting = AddContainer(OtherEntries.SharedContainer);
		NewOrExisting.AddRefsFrom(MoveTemp(OtherEntries));
	}
}

void FOnDemandResolvedChunkEntries::ReleaseRefsAndEmpty()
{
	for (FOnDemandChunkInfoList& List : Entries)
	{
		List.ReleaseRefsAndEmpty();
	}	
}

int32 FOnDemandResolvedChunkEntries::ChunkCount() const
{
	int32 Total = 0;
	for (const FOnDemandChunkInfoList& List : Entries)
	{
		Total += List.Num();
	}
	return Total;
}

SIZE_T FOnDemandResolvedChunkEntries::GetAllocatedSize() const
{
	SIZE_T Total = 0;
	for (const FOnDemandChunkInfoList& List : Entries)
	{
		Total += List.GetAllocatedSize();
	}
	return Total;
}

using FSharedOnDemandResolvedChunkEntries = TSharedPtr<FOnDemandResolvedChunkEntries, ESPMode::ThreadSafe>;

///////////////////////////////////////////////////////////////////////////////
class FOnDemandIoStore
	: public TSharedFromThis<FOnDemandIoStore, ESPMode::ThreadSafe>
	, public IOnDemandIoStore
#if UE_WITH_IODISPATCHER_DEBUG_INFO
	, public UE::IoDispatcherDebug::IIoDispatcherDebugInfoProvider
#endif
#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER
	, public IIoDispatcherRequestObserver
#endif
#if UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
	, public IAsyncPackageImportObserver
#endif
{
	struct FMountRequest
	{
		FOnDemandMountArgs		Args;
		FOnDemandMountCompleted	OnCompleted;
		double					DurationInSeconds = 0.0;
		EOnDemandTocContainerTypes	ContainerTypes = EOnDemandTocContainerTypes::None;
	};

	using FSharedMountRequest	= TSharedRef<FMountRequest>;

public:
	UE_NONCOPYABLE(FOnDemandIoStore);

										FOnDemandIoStore();
										~FOnDemandIoStore();

	FOnDemandChunkInfo					GetStreamingChunkInfo(const FIoChunkId& ChunkId);
	FOnDemandChunkInfo					GetInstalledChunkInfo(const FIoChunkId& ChunkId, EIoErrorCode& OutErrorCode);
	/**
	 * Like GetInstalledChunkInfo, where a chunk attached to the TOC of an install on-demand container counts as installed.
	 * OutAttachedChunk is set when the chunk is attached. Its chunk is in the container's AttachedChunks, or in its
	 * AttachedChunkFile when that is empty, and the returned chunk info keeps the container alive.
	 */
	FOnDemandChunkInfo					GetReadableChunkInfo(const FIoChunkId& ChunkId, EIoErrorCode& OutErrorCode, TOptional<FOnDemandAttachedChunkEntry>& OutAttachedChunk);

#if !UE_BUILD_SHIPPING
	/** Used to access a number of FIoChunkId that exist in the system when running tests and is not intended for production use */
	TArray<FIoChunkId>					DebugFindStreamingChunkIds(int32 NumToFind);
#endif //!UE_BUILD_SHIPPING
	void								GetReferencedContent(TArray<FSharedOnDemandContainer>& OutContainers, TArray<TBitArray<>>& OutChunkEntryIndices);
	/**
	 * The containers mounted with one of MountIds, including those still waiting on an encryption key or host group. Fails
	 * if a mount request for one of them is still pending, as its containers aren't known yet.
	 */
	FIoStatus							GetContainersWithMountIds(TConstArrayView<FString> MountIds, TArray<FSharedOnDemandContainer>& OutContainers);
	virtual bool						GatherOnScreenStatLines(TArray<FIaxStatLine>& OutLines, const FIaxStatLineOptions& Options) const override;

	// IOnDemandIoStore interface
	virtual FIoStatus					Initialize() override;
	virtual FIoStatus					InitializePostHotfix() override;
	virtual void						Mount(FOnDemandMountArgs&& Args, FOnDemandMountCompleted&& OnCompleted) override;
	virtual FOnDemandInstallRequest 	Install(FOnDemandInstallArgs&& Args,
											FOnDemandInstallCompleted&& OnCompleted,
											FOnDemandInstallProgressed&& OnProgress = nullptr) override;
	virtual void						Purge(FOnDemandPurgeArgs&& Args, FOnDemandPurgeCompleted&& OnCompleted) override;
	virtual void						Defrag(FOnDemandDefragArgs&& Args, FOnDemandDefragCompleted&& OnCompleted) override;
	virtual void						Resize(FOnDemandResizeArgs&& Args, FOnDemandResizeCompleted&& OnCompleted) override;
	virtual void						Prune(FOnDemandPruneArgs&& Args, FOnDemandPruneCompleted&& OnCompleted) override;
	virtual bool						IsInstallCachePrunePending(EOnDemandInstallCasType CasType) const override;
	virtual void						DryRunInstall(FOnDemandInstallArgs&& Args, FOnDemandDryRunCompleted&& OnCompleted) override;
	virtual void						Verify(FOnDemandVerifyCacheCompleted&& OnCompleted) override;	
	virtual FIoStatus					Unmount(FStringView MountId) override;
	virtual FOnDemandRegisterHostGroupResult RegisterHostGroup(FOnDemandRegisterHostGroupArgs&& Args) override;
	virtual bool						IsHostGroupRegistered(FName HostGroupName) const override;
	virtual TIoStatusOr<FOnDemandInstallSizeResult> GetInstallSize(const FOnDemandGetInstallSizeArgs& Args) const override;
	virtual FIoStatus					GetInstallSizesByMountId(const FOnDemandGetInstallSizeArgs& Args, TMap<FString, uint64>& OutSizesByMountId) const override;
	virtual FIoStatus					GetIsOnDemand(TConstArrayView<FOnDemandIsOnDemandArgs> Args, TArrayView<FOnDemandIsOnDemandResult> OutResults) const override;
	virtual FOnDemandCacheUsage			GetCacheUsage(const FOnDemandGetCacheUsageArgs& Args) const override;
	virtual bool						IsInstallCacheEnabled() const override;
	virtual void						DumpMountedContainersToLog() const override;
	virtual bool						IsOnDemandStreamingEnabled() const override;
	virtual void						SetStreamingOptions(EOnDemandStreamingOptions Options) override;
	virtual void						GetHttpStats(FOnDemandHttpStats& Out) const override;
	virtual void						GetHttpDownloadedBytes(uint64& OutIasBytes, uint64& OutIadBytes) const override;
	virtual void						ReportAnalytics(TArray<FAnalyticsEventAttribute>& OutAnalyticsArray) const override;
	virtual TUniquePtr<IAnalyticsRecording> StartAnalyticsRecording() const override;
	virtual void						OnImmediateAnalytic(FOnDemandImmediateAnalyticHandler EventHandler) override;
	virtual void						OnInitialConnectionResult(FOnDemandHostGroupConnectionResultHandler Handler) override;
	virtual bool						IsDevelopmentModeEnabled() const override;
	virtual void						CancelInstallRequest(FSharedInternalInstallRequest InstallRequest) override;
	virtual void						UpdateInstallRequestPriority(FSharedInternalInstallRequest InstallRequest, int32 NewPriority) override;
	virtual void						ReleaseContent(FOnDemandInternalContentHandle& ContentHandle) override;
	virtual EOnDemandInstallPressure	GetInstallPressure() const override;
	virtual FOnDemandInstallPressureChanged* TryGetOnInstallPressureChangedDelegate() override;

#if UE_WITH_IODISPATCHER_DEBUG_INFO
	// UE::IoDispatcherDebug::IIoDispatcherDebugInfoProvider interface. Reports one record per .uondemandtoc file.
	virtual FName						GetProviderName() const override;
	virtual void						GatherMountInfo(UE::IoDispatcherDebug::FMountInfoBuilder& Builder) const override;
	virtual void						GetActions(const FString& TargetId, TArray<UE::IoDispatcherDebug::FActionInfo>& OutActions) const override;
	virtual void						ExecuteAction(
											FName ActionName,
											const FString& TargetId,
											TConstArrayView<TPair<FString, FString>> Params,
											TUniqueFunction<void(UE::IoDispatcherDebug::FActionResult&&)>&& OnComplete) override;
#endif // UE_WITH_IODISPATCHER_DEBUG_INFO

	// Forwarded to the registered development extension. Only registered when dev mode is on,
	// so these are not on the hot path of a normal build.
#if UE_WITH_IODISPATCHER_REQUEST_OBSERVER
	virtual void						OnRequestIssued(const FIoChunkId& ChunkId) override;
	virtual void						OnRequestCompleted(const FIoChunkId& ChunkId) override;
#endif
#if UE_WITH_ASYNC_PACKAGE_IMPORT_OBSERVER
	virtual void						OnAsyncPackageImport(FName PackageName, FName ImportingPackageName) override;
#endif

	IOnDemandDevelopmentExtension*		TryGetDevelopmentExtension() { return DevExt; }
	TArray<FSharedOnDemandContainer>	GetMountedContainers(EOnDemandContainerFlags ContainerFlags = EOnDemandContainerFlags::None) const;

	TConstArrayView<FSharedInstallCache> GetInstallCachesForRead() const;

private:
	friend class FOnDemandContentInstaller;

	const FSharedInstallCache&			GetInstallCacheForWrite() const;
	/** Whether this process has an install cache to write to, which GetInstallCacheForWrite then returns */
	bool								HasInstallCacheForWrite() const;
	/**
	 * Complete a cache request on the game thread if it can't run, before the installer and this process's install cache
	 * exist or with the install cache disabled. Returns whether it did.
	 */
	template <typename FResultType, typename FCompletedType>
	bool								CompleteIfInstallCacheUnavailable(const TCHAR* RequestName, FCompletedType& OnCompleted);
	bool								IsCasConfigured(EOnDemandInstallCasType CasType) const { return ConfiguredCasTypes[CasType]; }

	FIoStatus							GetContainersForInstall(
											FStringView MountId, 
											TSet<FSharedOnDemandContainer>& OutContainersForInstallation) const;
	FIoStatus							GetContainersAndPackagesForInstall(
											FStringView MountId,
											const TArray<FString>& TagSets,
											const TArray<FPackageId>& PackageIds,
											const TArray<FPackageId>& ExcludedPackageIds,
											TConstArrayView<FName> EnabledContentFilters,
											TConstArrayView<FName> DisabledContentFilters,
											TSet<FSharedOnDemandContainer>& OutContainersForInstallation,
											TSet<FPackageId>& OutPackageIdsToInstall,
											FOnDemandContentFilterSet& OutContentFilters) const;
	static void							RemoveFilteredPackages(
											FStringView MountId,
											const FOnDemandContentFilterSet& ContentFilters,
											TSet<FPackageId>& InOutPackageIds);
	FOnDemandContentFilterSet			MakeContentFilterSet(
											FStringView MountId,
											TConstArrayView<FName> EnabledContentFilters,
											TConstArrayView<FName> DisabledContentFilters,
											const TSet<FSharedOnDemandContainer>& ContainersForInstallation) const;
	FIoStatus							InitializeInstallCache(const FOnDemandInstallCacheConfig& OnDemandInstallCacheConfig);
	void								TryEnterTickLoop();
	void								TickLoop();
	bool								Tick();
	void								EnqueueMountRequest(FOnDemandMountArgs&& Args, FOnDemandMountCompleted&& OnCompleted);
	FIoStatus							ProcessMountRequest(FMountRequest& MountRequest);
	void								CompleteMountRequest(FMountRequest& MountRequest, FOnDemandMountResult&& MountResult);
	void								OnEncryptionKeyAdded(const FGuid& Id, const FAES::FAESKey& Key);
	void								OnHostGroupRegistered(const FName& HostGroup);
	/** Mounts a container waiting on its host group if the host group is registered now. Requires ContainerMutex. */
	static bool							TryResolvePendingHostGroup(const FSharedOnDemandContainer& Container);
	static FIoStatus					CreateContainersFromToc(
											FOnDemandMountArgs& MountArgs,
											const TMap<FIoContainerId, EOnDemandContainerFlags>& Existing,
											TArray<FSharedOnDemandContainer>& Out,
											EOnDemandTocContainerTypes& OutContainerTypes);
	static FIoStatus					SetupHostGroup(const FSharedOnDemandContainer& Container, const FOnDemandMountArgs& MountArgs);
	EOnDemandInstallCasType				GetMountCasType(EOnDemandMountOptions Options) const;
	void								ForEachInstalledChunkEntry(
											TConstArrayView<FIoChunkId> ChunkIds,
											TFunctionRef<bool(const FIoChunkId&, EIoErrorCode, const FSharedOnDemandContainer&, int32)> Visit) const;
	bool								TryAddInstalledChunkRefs(
											TConstArrayView<FIoChunkId> ChunkIds,
											FOnDemandResolvedChunkEntries& OutChunks);

#if !UE_BUILD_SHIPPING
	TUniquePtr<FOnDemandDebugCommands>		DebugCommands;
#endif
#if UE_ONDEMAND_INSTALL_REPLAY_ENABLED
	FString									ReplayOnExitFilename;
	bool									bSaveReplayOnExit = false;
#endif

	TUniquePtr<FOnDemandContentInstaller>	Installer;
	/** Set once the install cache is known to be unavailable for the rest of the session. */
	bool									bInstallCacheDisabled = false;
	/** Install cache CAS types that are configured, indexed by EOnDemandInstallCasType. Containers are only mapped to a configured CAS. */
	TStaticBitArray<EOnDemandInstallCasType::Count> ConfiguredCasTypes;
	/** CAS for containers mounted without EOnDemandMountOptions::GeneralCache or EOnDemandMountOptions::GfpCache. */
	EOnDemandInstallCasType				DefaultMountCasType = EOnDemandInstallCasType::General;
	
#if UE_SERVER
	FSharedInstallCache						InstallCaches[2];
#else
	FSharedInstallCache						InstallCache;
#endif

	/** Priority the install cache is mounted with in the I/O dispatcher. Set before the mount. */
	int32									InstallCacheBackendPriority = -5;
	
	FSharedPackageStoreBackend				PackageStoreBackend;
	FSharedHttpIoBackend					HttpIoBackend;
#if UE_IAS_CACHE_LAYOUT_DEBUG
	/** Weak, as FHttpIoDispatcher owns the dispatcher. Only read for the IAS cache debug layout. */
	TWeakPtr<class IOnDemandHttpIoDispatcher>	DebugHttpDispatcher;
	/** Held shared while the layout is read, and unique while the dispatcher is set or cleared, so a query cannot outlive the dispatcher shutdown. */
	mutable UE::FSharedMutex				DebugHttpDispatcherMutex;
#endif
	TUniquePtr<IDiskCacheGovernor>			DiskCacheGovernor;

	FDelegateHandle							OnMountPakHandle;
	FDelegateHandle							OnServerPostForkHandle;
	TArray<FSharedOnDemandContainer>		Containers;
	std::atomic_uint32_t					NextMountSeqNo{1};
	/** Weak; live while anything holds them. Their referenced chunks stay readable and purge-protected. */
	TArray<FWeakOnDemandContainer>			UnmountedContainers;
	mutable UE::FSharedMutex				ContainerMutex;

	TArray<FSharedMountRequest>				MountRequests;
	UE::FMutex								RequestMutex;

	/**
	 * Set by InitializePostHotfix and not re-read afterwards, so changing [OnDemandInstall] ContentFilters requires a restart.
	 * Requests hold a reference for their duration. Requests made before InitializePostHotfix are not filtered.
	 */
	FSharedOnDemandContentFilters			ContentFilters;
	mutable TSet<FName>						WarnedUnknownContentFilters;
	mutable bool							bWarnedContentFiltersNotInitialized = false;
	mutable UE::FMutex						ContentFiltersMutex;

	EOnDemandStreamingOptions				StreamingOptions = EOnDemandStreamingOptions::Default;
	bool									bTicking = false;
	bool									bTickRequested = false;
	TFuture<void>							TickFuture;
	// non-owning; the implementation is a game-registered modular feature that owns its own lifetime
	IOnDemandDevelopmentExtension*			DevExt = nullptr;
	FDelegateHandle							DevExtRegisteredHandle;
	FDelegateHandle							DevExtUnregisteredHandle;
};

} // namespace UE::IoStore

////////////////////////////////////////////////////////////////////////////////
FStringBuilderBase& operator<<(FStringBuilderBase& Sb, UE::IoStore::EOnDemandContainerFlags Flags);
FString LexToString(UE::IoStore::EOnDemandContainerFlags Flags);

