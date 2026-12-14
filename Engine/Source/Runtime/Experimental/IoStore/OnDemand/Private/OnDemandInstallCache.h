// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IO/IoDispatcherBackend.h"
#include "IO/IoStoreOnDemand.h"
#include "IO/OnDemandError.h"
#include "IO/GenericHash.h"
#include "Templates/SharedPointer.h"

namespace UE::IoStore
{

class FOnDemandIoStore;
struct FOnDemandInstallCacheUsage;

using FSharedOnDemandContainer	= TSharedPtr<struct FOnDemandContainer, ESPMode::ThreadSafe>;
using FCasAddr					= FHash96;

template<typename Allocator>
struct TOnDemandChunkInfoList;
using FOnDemandChunkInfoList = TOnDemandChunkInfoList<FDefaultAllocator>;
using FEagerDefragChunkList = TOnDemandChunkInfoList<TInlineAllocator<64>>;

using FSharedInstallCache = TSharedPtr<class IOnDemandInstallCache>;

class FInstallCacheHandle
{
public:
	virtual ~FInstallCacheHandle();
};

class FInstallCachePurgeHandle
{
private:
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
	uint64 BytesToPurge = 0;

	friend class FOnDemandInstallCache;
};

class IOnDemandInstallCache
	: public IIoDispatcherBackend
{
public:
	virtual										~IOnDemandInstallCache() = default;
	virtual TUniquePtr<FInstallCacheHandle>		BeginInstall() = 0;
	/** Starts a pass of PinCachedChunks over every chunk list of the install, clearing the eager defrag candidates of any previous pass. */
	virtual void								BeginPinCachedChunks(FInstallCacheHandle& Handle) = 0;
	virtual void								PinCachedChunks(
		FInstallCacheHandle& Handle,
		FOnDemandChunkInfoList& Chunks,
		TFunctionRef<void(int32, bool)> OnChunkFound) = 0;
	/**
	 * Memory mapped chunks can't be read until they are on disk, so a reference to one that is only in the pending buffer
	 * is deferred and added by the first flush that writes it. PinPendingChunks flushes so the install's deferred
	 * references from PinCachedChunks are added now. Call it once after PinCachedChunks has run for every chunk list of
	 * the install, so a purge during the flush can't evict cached chunks that are not pinned yet. Fails if the flush fails.
	 */
	virtual FResult								PinPendingChunks(FInstallCacheHandle& Handle) = 0;
	/** References a chunk put by this install, deferring the reference until it is flushed if it is a pending memory mapped chunk. */
	virtual void								PinWhenFlushed(FInstallCacheHandle& Handle, FOnDemandChunkInfoList& Chunks, int32 EntryIndex) = 0;
	/** Drops the install's deferred references. Must be called before the chunk lists passed to PinCachedChunks or PinWhenFlushed are destroyed or moved. */
	virtual void								ReleaseDeferredPins(FInstallCacheHandle& Handle) = 0;
	virtual FResult								PutChunk(EOnDemandInstallCasType CasType, FIoBuffer&& Chunk, const FCasAddr& CasAddr) = 0;
	virtual void								PostPutChunk(FInstallCacheHandle& Handle, EOnDemandInstallCasType CasType) = 0;
	virtual FInstallCachePurgeHandle			BeginPurge(EOnDemandInstallCasType CasType) = 0;
	virtual void								AddToPurge(FInstallCachePurgeHandle& Handle, EOnDemandInstallCasType CasType, uint64 Size) = 0;
	virtual FResult								Purge(const FInstallCachePurgeHandle& Handle) = 0;
	virtual FResult								PurgeAllUnreferenced(EOnDemandInstallCasType CasType, bool bDefrag, const uint64* BytesToPurge = nullptr) = 0;
	virtual FResult								DefragAll(EOnDemandInstallCasType CasType, const uint64* BytesToFree = nullptr) = 0;
	/**
	 * Set the disk quota, at least the configured DiskQuota, and persist it so it replaces the configured one on later starts.
	 * Shrinking purges and defrags down to the new quota first. If referenced blocks keep the cache above it, the quota is
	 * set just large enough to hold them and the purge error is returned.
	 * @param DiskQuota			The new quota, or unset for the configured DiskQuota.
	 * @param OutNewDiskQuota	The quota in effect afterwards, unchanged if it could not be persisted.
	 */
	virtual FResult								SetDiskQuota(EOnDemandInstallCasType CasType, TOptional<uint64> DiskQuota, uint64& OutOldDiskQuota, uint64& OutNewDiskQuota) = 0;
	/** The disk quota in effect, or unset if the CAS is not configured. */
	virtual TOptional<uint64>					GetDiskQuota(EOnDemandInstallCasType CasType) const = 0;
	/**
	 * Drop the chunks that are neither in a container mounted with one of MountIds nor referenced, compacting the blocks
	 * that held them oldest first. Blocks keep their order of eviction. A block is only rewritten once at least the CAS's
	 * PruneMinStaleRatio of it is dropped, or to merge it into a small block written just before it, otherwise it is kept
	 * whole until it is evicted. Records the running build version, which clears the pending prune. Pending chunks are
	 * flushed to the CAS first, which can purge like any flush. After that, fails without dropping anything if MountIds is
	 * empty, or any of them has no container or a pending mount request. A container mounted while the prune runs isn't
	 * kept.
	 * @param MountIds			MountIds of the containers whose chunks are kept.
	 * @param OutPrunedSize		Bytes freed.
	 * @param OutRewrittenSize	Bytes of kept chunks moved to new blocks.
	 */
	virtual FResult								Prune(EOnDemandInstallCasType CasType, TConstArrayView<FString> MountIds, uint64& OutPrunedSize, uint64& OutRewrittenSize) = 0;
	/** Whether the CAS has not been pruned for the running build version. False if the CAS is not configured. */
	virtual bool								IsPrunePending(EOnDemandInstallCasType CasType) const = 0;
	/**
	 * Estimate what downloading DownloadSizeByCasType would do to each cache, while InFlightSizeByCasType is being
	 * downloaded for other requests. Both are indexed by EOnDemandInstallCasType. Content that must be kept, such as the
	 * cached part of the content being estimated, must be referenced when this is called.
	 */
	virtual TStaticArray<FOnDemandInstallCacheEstimate, EOnDemandInstallCasType::Count> EstimateInstall(
		const TStaticArray<uint64, EOnDemandInstallCasType::Count>& DownloadSizeByCasType,
		const TStaticArray<uint64, EOnDemandInstallCasType::Count>& InFlightSizeByCasType) = 0;
	virtual FResult								EagerDefrag(FInstallCacheHandle& Handle) = 0;
	virtual bool								IsEagerDefragRequired(FInstallCacheHandle& Handle) = 0;
	virtual FResult								ConditionallyFlushInstall(FInstallCacheHandle& Handle) = 0;
	virtual FResult								Verify() = 0;
	/** Only IncludeLayout changes the result, adding the per-block usage. */
	virtual FOnDemandInstallCacheUsage			GetCacheUsage(EOnDemandGetCacheUsageOptions Options) = 0;
};

struct FOnDemandInstallCasConfig
{
	EOnDemandInstallCasType Type = EOnDemandInstallCasType::None;
	FString CasSubdirectory;
	// Starting disk quota, and the smallest that can be set at runtime
	uint64	DiskQuota = 1ull << 30;
	// The command line quota takes precedence over iostore.InstallCacheDiskQuota
	bool	bDiskQuotaFromCommandLine = false;
	// Persistent storage category whose optional quota follows the disk quotas of the CAS that name it. The General CAS's
	// category also counts the journal, which is in the cache root.
	FString	StorageCategory;
	uint64	MinBlockSize = 32 << 19;
	uint64	MaxBlockSize = 32 << 20;
	uint32	EagerDefragBlockCount = 0;
	// Seconds per count for individual iochunk timestamps. Counters are stored as int16, so
	// smaller values will lead to a smaller addressable timespan. Set to 0 to disable
	// iochunk timestamp tracking.
	uint32	ChunkCreationTimeUnitSeconds = 0;
	// Prune only rewrites a block once at least this fraction of it is no longer needed, or to merge it into a small block
	// written just before it. Unneeded chunks in other blocks stay until the block is evicted. 0 rewrites every block with
	// anything unneeded.
	float	PruneMinStaleRatio = 0.25f;
};

struct FOnDemandInstallCacheConfig
{
	TArray<FOnDemandInstallCasConfig> CasConfig;
	// CAS used for containers mounted without EOnDemandMountOptions::GeneralCache or EOnDemandMountOptions::GfpCache.
	EOnDemandInstallCasType DefaultMountCasType = EOnDemandInstallCasType::General;

	FString IndexedCacheStorageName;
	uint64	JournalMaxSize	= 2ull << 20;
	uint64	MemoryQuota		= 4ull << 20;
	bool	bDropCache		= false;
};

TSharedPtr<IOnDemandInstallCache> MakeOnDemandInstallCache(
	FOnDemandIoStore& IoStore,
	const FOnDemandInstallCacheConfig& Config,
	FString RootDirectory,
	class IDiskCacheGovernor& Governor);

} // namespace UE::IoStore
