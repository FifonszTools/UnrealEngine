// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Interfaces/IVectorIndex.h"
#include "IO/IoHash.h"
#include "Misc/Optional.h"
#include "Settings/SemanticSearchSettings.h"
#include "Tasks/Task.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Delegates/Delegate.h"

#include <atomic>

namespace UE::SemanticSearch
{

struct FHybridSearchResult
{
	int64 ID = -1;
	float RRFScore = 0.0f;
	float VectorDistance = -1.0f;	// -1 if not in vector results
	float BM25Score = -1.0f;		// -1 if not in BM25 results
};

/**
 * Classification of an indexing failure. Populated by the layer that knows the cause
 * (processor vs. embedding provider) and carried through to FHybridSearchIndex::MarkFailed
 * so retryable (Provider) failures can be separated from permanent (PreProcessor) ones.
 */
enum class EAssetIndexFailureReason : uint8
{
	None         = 0, // Success.
	PreProcessor = 1, // Error before the backend call (e.g. missing thumbnail). Permanent, persisted.
	Provider     = 2, // Error from the backend (connection, HTTP status, parse, server error). Retryable.
};

/** Pre-processor failures are permanent; Provider failures are retryable. */
inline bool IsPreProcessorFailure(EAssetIndexFailureReason Reason)
{
	return Reason == EAssetIndexFailureReason::PreProcessor;
}

struct FSemanticSearchIndexStats
{
	ESemanticSearchIndexType IndexType = ESemanticSearchIndexType::Flat;
	int32 VectorCount = 0;
	int32 BM25Count = 0;
	int32 Dimension = 0;
	int64 EstimatedVectorMemoryBytes = 0;
	int64 EstimatedBM25MemoryBytes = 0;
	bool bIsTrained = false;
	bool bSupportsQuantization = false;
	bool bIsInitialized = false;
	/** Cached assets are being selected or loaded for the current permissions. */
	bool bIsLoading = false;
	/** Retryable failures (e.g. provider/connection errors). Cleared on restart. */
	int32 FailedCount = 0;
	/** Retryable failures inside the scope set by FHybridSearchIndex::SetRetryScope, i.e. what "Retry failed" picks up. */
	int32 FailedInRetryScopeCount = 0;
	/** Permanent failures (e.g. asset has no thumbnail). Persisted in the index file; skipped by auto-retry. */
	int32 PreProcessorFailedCount = 0;
	bool bIsIndexing = false;
	/** Target policy owns the index type and codebook; manual switching/retraining is disabled. */
	bool bIsIndexTypeLocked = false;
};

/** An asset encoded with the live codebook, for FHybridSearchIndex::AddQuantizedBatch. */
struct FQuantizedAssetRecord
{
	FAssetData Asset;
	TArray<uint8> Codes;
	FString Caption;
	TArray<FString> Keywords;
	/** FAssetPackageData::GetPackageSavedHash of the asset's package when the record was made. A record whose package
	 *  changes or goes away before the batch is applied is dropped, so capture it next to the registry lookup. */
	FIoHash PackageHash;
};

class FAssetVisibilityFilter;
class FSearchCacheCollection;
struct FAssetSearchCacheMetadata;
struct FAssetSearchCacheRecord;
struct FSearchCacheSession;
namespace Private { class FSemanticSearchModule; }
class FBM25Index;
struct FCommandQueueData;
struct FMutationAddQuantized;
struct FObservedPackageSave;

DECLARE_MULTICAST_DELEGATE_OneParam(FOnIndexChanged, bool /*bSuccess*/);

/**
 * Singleton that owns all search indices (vector + BM25) and fuses results
 * using Reciprocal Rank Fusion (RRF).
 * The disk cache is permission-independent. Only visible payloads reside in the
 * search indices; granting access reloads cached records without requesting embeddings.
 */
class FHybridSearchIndex
{
public:
	SEMANTICSEARCH_API static FHybridSearchIndex& Get();

	// --- Command queue management ---

	/** Enable background consumer tasks. */
	SEMANTICSEARCH_API void StartCommandQueue();

	/** Stop and wait for consumer and visibility work. */
	SEMANTICSEARCH_API void StopCommandQueue();

	/** Stop work and hand persistence and memory release to a worker. Game thread only.
	 *  Pending changes remain owned until saved or restored by a later initialization. */
	UE_INTERNAL bool Unload();

	/** Discard queued indexing results; retain lifecycle and persistence commands. */
	SEMANTICSEARCH_API void DiscardPendingMutations();

	// --- Mutations (enqueued to background thread, return immediately) ---

	/** Add a single asset to both indices. Lazily creates vector index on first call. */
	SEMANTICSEARCH_API void Add(FAssetData Asset, TArray<float> Embedding,
		FString Caption, TArray<FString> Keywords, uint32 IndexId);

	/** Add a single asset using pre-quantized codes (no float embedding). */
	SEMANTICSEARCH_API void AddQuantized(FAssetData Asset, TArray<uint8> QuantizedCodes,
		FString Caption, TArray<FString> Keywords, uint32 IndexId);

	/**
	 * Add pre-quantized assets as one queued command. Records identical to their cached copy are skipped, so
	 * re-adding records the search cache already holds (the shipped index on every launch) costs a cache read
	 * instead of a replacement each.
	 * Background producers may wait for the worker to catch up. Calls from the game thread or from a consumer-thread
	 * callback never wait for queue space.
	 */
	SEMANTICSEARCH_API void AddQuantizedBatch(TArray<FQuantizedAssetRecord> Records, uint32 IndexId);

	UE_INTERNAL void AddQuantizedBatchWithIDs(TArray<FQuantizedAssetRecord> Records, uint32 IndexId, TConstArrayView<int64> AssetIDs);

	/**
	 * Queue after the last batch of a bulk add to compact the text postings it staged and trim vector capacity.
	 * Does nothing while a cache load is pending, since that load shrinks the indices when it finishes.
	 */
	SEMANTICSEARCH_API void ShrinkAfterBulkAdd();

	/**
	 * Record that an asset failed to index. The reason decides which bucket it lands in:
	 * - EAssetIndexFailureReason::PreProcessor  → permanent bucket (persisted; not auto-retried).
	 * - EAssetIndexFailureReason::Provider      → retryable bucket (in-session; cleared by "Retry failed").
	 */
	SEMANTICSEARCH_API void MarkFailed(FAssetData Asset, EAssetIndexFailureReason Reason, uint32 IndexId);

	/**
	 * Set which retryable failures FSemanticSearchIndexStats::FailedInRetryScopeCount counts. Recounts
	 * every retryable failure on the consumer thread, so only call it when the scope actually changes.
	 * The predicate runs on the consumer thread and must own any captured data. Unset counts all.
	 */
	SEMANTICSEARCH_API void SetRetryScope(TUniqueFunction<bool(const FAssetData&)> IsInScope);

	/** Remove an asset ID from both failed sets. Used by the retry button. */
	SEMANTICSEARCH_API void ClearFailedState(int64 AssetId);

	/** Purge pre-processor-failed IDs that are not in the given set of currently-valid IDs. */
	SEMANTICSEARCH_API void PurgePreProcessorFailedNotIn(TSet<int64> ValidIDs);

	/**
	 * Purge pre-processor-failed IDs for which IsValidID returns false.
	 * The predicate runs on the consumer thread and must own any captured data needed there.
	 */
	SEMANTICSEARCH_API void PurgePreProcessorFailedNotIn(TUniqueFunction<bool(int64)> IsValidID);

	/** Remove a single asset from both indices. */
	SEMANTICSEARCH_API void Remove(FAssetData Asset);

	/** Remove by path string (for when the asset has already been deleted). */
	SEMANTICSEARCH_API void RemoveByPath(FString AssetPath);

	/** Remove by pre-computed ID. */
	SEMANTICSEARCH_API void RemoveById(int64 AssetId);

	/** Replace the vector index. Used during index type switching. */
	SEMANTICSEARCH_API void SetVectorIndex(TSharedPtr<IVectorIndex> NewIndex);

	/** Clear the BM25 text index. */
	SEMANTICSEARCH_API void ClearBM25();

	/** Save the destination cache, preserving hidden payloads by streaming from its previous file.
	 *  Prunes permanent failures outside the configured folders, which are captured here (game thread only).
	 *  Stale index generations discard the save. */
	SEMANTICSEARCH_API void Save(FString FilePath, uint32 IndexId);

	/** Publish current editor permissions. Coalesced on the worker; disk records remain intact. */
	UE_INTERNAL void SetAssetVisibilityFilter(TSharedRef<const FAssetVisibilityFilter> Visibility);

	/**
	 * Queue registry metadata that can change who may see an asset, such as loaded-object tag refreshes.
	 * Never treated as new content. Possible revocations are withheld from results immediately; searches
	 * submitted afterwards wait for the update so a grant is not missed. Copies the metadata; any thread.
	 */
	UE_INTERNAL void UpdateAssetMetadata(TConstArrayView<FAssetData> Assets);

	/**
	 * Queue assets whose saved version may have changed. Affected results are withheld until the worker
	 * validates the cached record; an obsolete version is excluded without discarding unrelated results.
	 * SavedHash is the package's new saved hash when known from the save itself, since the registry keeps
	 * reporting the previous hash until it rescans the file. Any thread.
	 */
	UE_INTERNAL void UpdateSavedAssets(TConstArrayView<FAssetData> Assets, TOptional<FIoHash> SavedHash = {});

	/** UpdateAssetMetadata and UpdateSavedAssets for a registry rescan, computing each asset's ID once. Any thread. */
	UE_INTERNAL void UpdateAssetsOnDisk(TConstArrayView<FAssetData> Assets);

	/**
	 * Async search. Fuses vector + BM25 results via RRF.
	 * @param QueryText			Text query for BM25 search.
	 * @param QueryEmbedding	Embedding for vector search. Can be empty if not yet available.
	 * @param K					Number of results to return.
	 * @param IDFilter			If non-empty, only search among these IDs.
	 * @param DistanceCutoff	Forwarded to the vector search; results with
	 *							Distance >= cutoff are dropped before fusion.
	 *							Pass TNumericLimits<float>::Max() for "no cutoff".
	 * @param Callback			Receives results on the game thread.
	 */
	SEMANTICSEARCH_API void SearchAsync(FString QueryText, TArray<float> QueryEmbedding,
		int32 K, TArray<int64> IDFilter, float DistanceCutoff,
		TFunction<void(TArray<FHybridSearchResult>&&)> Callback);

	/**
	 * Async quantize. Encodes a float embedding into quantized codes on the consumer thread,
	 * avoiding races with concurrent index mutations.
	 * @param Embedding		Float embedding to quantize.
	 * @param Callback		Receives quantized codes on the consumer thread. bSuccess is false
	 *						if no trained quantized index is available.
	 */
	SEMANTICSEARCH_API void QuantizeAsync(TArray<float> Embedding,
		TFunction<void(TArray<uint8>&&, bool bSuccess)> Callback);

	/**
	 * Check which IDs have current cached data, including nonresident records, on the consumer thread.
	 * @param IDs		IDs to check.
	 * @param Callback	Receives the matching IDs on the game thread.
	 */
	SEMANTICSEARCH_API void ContainsAsync(TArray<int64> IDs,
		TFunction<void(TSet<int64>&&)> Callback);

	/**
	 * Async extraction of all stored vectors for training. Runs on the consumer thread.
	 * @param CandidateIDs	IDs to try extracting embeddings for.
	 * @param Callback		Receives matched IDs, concatenated vectors, and dimension on the game thread.
	 */
	SEMANTICSEARCH_API void ExtractEmbeddingsAsync(TArray<int64> CandidateIDs,
		TFunction<void(TArray<int64>&& IDs, TArray<float>&& Vectors, int32 Dimension)> Callback);

	// --- Read-only queries ---

	/** Whether BM25 hybrid search is enabled (from settings). */
	UE_INTERNAL bool IsHybridEnabled() const;

	/** Reset BM25 and failed sets (enqueued to consumer thread). Used when re-indexing all assets from scratch. */
	SEMANTICSEARCH_API void ResetBM25AndFailedState();

	/**
	 * Async failed-set check. Returns the union of retryable and pre-processor failed IDs
	 * on the game thread. Used by pre-index skip paths that treat any failure as "don't retry".
	 */
	SEMANTICSEARCH_API void IsFailedAsync(TArray<int64> IDs,
		TFunction<void(TSet<int64>&&)> Callback);

	/**
	 * Async retryable-failed check. Returns only the in-session retryable failed IDs
	 * (NOT pre-processor failures). Used by the "Retry failed" button so permanent
	 * failures are excluded from retries.
	 */
	SEMANTICSEARCH_API void IsRetryableFailedAsync(TArray<int64> IDs,
		TFunction<void(TSet<int64>&&)> Callback);
	/**
	 * Get a cached snapshot of index stats. Safe to call from any thread.
	 * IndexType reflects the live vector index, independently of saved user preferences.
	 */
	SEMANTICSEARCH_API FSemanticSearchIndexStats GetCachedIndexStats() const;

	/** Get the codebook hash from cached stats. Returns default FIoHash if not quantized/trained. */
	SEMANTICSEARCH_API FIoHash GetCachedCodebookHash() const;

	/**
	 * Load a previously saved index from a file. Replaces current index state.
	 * Must be called before StartCommandQueue (not thread-safe with the consumer thread).
	 * @param ExpectedIndex Optional resolved index policy; saved type, dimension and codebook must match.
	 * Opens only cache metadata and the codebook. Payloads load after visibility is captured.
	 * On an initial load, FilePath becomes the cache path even when this returns false, so a cache created afterwards
	 * (EnsureInitialized) is written over the rejected file.
	 */
	SEMANTICSEARCH_API bool LoadFromFile(const FString& FilePath, const IVectorIndex* ExpectedIndex = nullptr);

	/** Get the path to the shared codebook file for the given index type. */
	SEMANTICSEARCH_API static FString GetCodebookPath(ESemanticSearchIndexType Type);

	/**
	 * While Directory is not empty, GetCodebookPath returns paths in Directory instead of the project's Config/SemanticSearch, so a test
	 * can load and train codebooks without touching Config/. An empty Directory undoes it. Game thread only, while no switch or retrain
	 * runs and the index is initialized or its command queue is stopped.
	 */
	UE_INTERNAL static void SetCodebookDirectoryForTesting(FString Directory);

	/** Get the current index ID. */
	SEMANTICSEARCH_API uint32 GetIndexId() const;

	/** Invalidate the current IndexId so stale callbacks are dropped. */
	SEMANTICSEARCH_API void InvalidateIndexId();

	/** Ensure the index is initialized with a valid (possibly empty) vector index.
	 *  InitialIndex overrides user preferences. Call before StartCommandQueue or on the consumer thread.
	 *  A fallback to Flat shows in GetCachedIndexStats().IndexType. On the game thread it never changes the settings;
	 *  on the consumer thread it posts the Flat preference to the game thread. */
	SEMANTICSEARCH_API void EnsureInitialized(int32 EmbeddingDimension, TSharedPtr<IVectorIndex> InitialIndex = nullptr);

	/** Delegate broadcast when the index changes (e.g. after switching type or retraining). Game thread only. */
	FOnIndexChanged& OnIndexChanged()
	{
		check(IsInGameThread());
		return OnIndexChangedDelegate;
	}

private:

	friend class Private::FSemanticSearchModule;

	void OpenProjectCaches(FString BasePath, TArray<FString> BaseRoots);
	void MountProjectCache(TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session);
	void UnmountProjectCache(TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session);
	/** Remove the records under none of Roots from the session's cache file, including those of roots it does not own. */
	void PruneRoots(TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session, TArray<FString> Roots);
	void SaveProjectCaches();
	void Shutdown();
	void AddForSession(FAssetData Asset, TArray<float> Embedding, FString Caption, TArray<FString> Keywords, const FIoHash& PackageHash, uint32 InIndexId, TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session);
	void AddQuantizedForSession(FAssetData Asset, TArray<uint8> Codes, FString Caption, TArray<FString> Keywords, const FIoHash& PackageHash, uint32 InIndexId, TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session);
	void MarkFailedForSession(FAssetData Asset, EAssetIndexFailureReason Reason, const FIoHash& PackageHash, uint32 InIndexId, TSharedPtr<FSearchCacheSession, ESPMode::ThreadSafe> Session);

	FHybridSearchIndex();
	~FHybridSearchIndex();

	// --- Task graph processing ---

	void ProcessCommandBatch();
	void EnsureProcessingTask(UE::Tasks::ETaskPriority Priority = UE::Tasks::ETaskPriority::BackgroundNormal);
	void UpdateCachedStats();
	void RefreshAssetVisibility();
	void ApplyAssetVisibilityUpdates();
	void QueueAccessUpdates(TConstArrayView<FAssetData> Assets, TConstArrayView<int64> IDs);
	void QueueSavedUpdates(TConstArrayView<FAssetData> Assets, TConstArrayView<int64> IDs, TOptional<FIoHash> SavedHash);
	void ProcessAssetMetadataUpdates();
	/** Share the searchable set with notifying threads. Call after every change to VisibleAssetIDs. */
	void PublishVisibleAssetIDs();
	void InitializeDiskCache();
	void BeginResidentLoad(TSharedPtr<const TArray<int64>> IDs, uint32 Revision);
	void LoadResidentBatch();
	void LoadCachedAssets(TConstArrayView<int64> IDs);
	void RemoveResidentAssets(TConstArrayView<int64> IDs);
	void CacheRecord(
		const FAssetData& Asset,
		FAssetSearchCacheRecord Record,
		TConstArrayView<float> Embedding,
		TConstArrayView<uint8> Codes,
		FStringView Caption,
		TConstArrayView<FString> Keywords);
	bool IsCached(int64 ID) const;
	/** A visibility refresh or cache load is underway or about to start; it loads visible cached records and then shrinks. */
	bool IsResidentLoadPending() const;
	void UpdateAssetVisibility(const FAssetData& Asset);
	TSharedPtr<const TArray<int64>> BuildVisibleAssetIDs(
		const FAssetVisibilityFilter& Visibility,
		FSearchCacheCollection& Cache,
		const TMap<FName, FObservedPackageSave>& ObservedSaves,
		uint32 Revision,
		uint64 Generation) const;
	TSharedPtr<const TArray<int64>> RestrictSearchIDs(TArray<int64> IDFilter) const;

	// --- Internal accessors (consumer thread or pre-queue only) ---

	TSharedPtr<IVectorIndex> GetVectorIndex() const;
	FBM25Index& GetBM25Index();

	// --- Direct implementations (only called by ProcessCommandBatch) ---

	void AddDirect(const FAssetData& Asset,
		TConstArrayView<float> Embedding, FStringView Caption, TConstArrayView<FString> Keywords, const FIoHash& PackageHash);

	void AddQuantizedDirect(const FAssetData& Asset,
		TConstArrayView<uint8> QuantizedCodes, FStringView Caption, TConstArrayView<FString> Keywords, const FIoHash& PackageHash);

	void AddQuantizedBatchDirect(TArrayView<FMutationAddQuantized> Records);

	void RemoveDirect(const FAssetData& Asset);
	void RemoveDirect(FStringView AssetPath);
	void RemoveDirect(int64 AssetID);
	void RemoveDirect(TConstArrayView<int64> AssetIDs);

	void SetVectorIndexDirect(TSharedPtr<IVectorIndex> NewIndex);

	void MarkFailedDirect(FAssetData&& Asset, EAssetIndexFailureReason Reason);
	void PersistPermanentFailures(TMap<int64, FAssetSearchCacheMetadata> Failures);
	void RemoveRetryableFailureDirect(int64 AssetID);
	void SetRetryScopeDirect(TUniqueFunction<bool(const FAssetData&)>&& IsInScope);
	void PurgePreProcessorFailedNotInDirect(TFunctionRef<bool(int64)> IsValidID);

	void SearchDirect(
		FString QueryText,
		TArray<float> QueryEmbedding,
		int32 K,
		TSharedRef<const TArray<int64>> IDFilter,
		float DistanceCutoff,
		FGraphEventArray* OutIndexReadEvents,
		TFunction<void(TArray<FHybridSearchResult>&&)> Continuation) const;

	// --- Data (both failed sets owned exclusively by consumer thread) ---

	struct FRetryableFailure
	{
		/** Kept so the retry scope can be re-evaluated without looking the asset up again. */
		FAssetData Asset;
		bool bInRetryScope = true;
	};

	/**
	 * Retryable failures. In-session only; cleared by the "Retry failed" button and on force-rebuild.
	 * Remove entries through RemoveRetryableFailureDirect so FailedInRetryScopeCount stays in sync.
	 */
	TMap<int64, FRetryableFailure> FailedAssets;
	int32 FailedInRetryScopeCount = 0;
	TUniqueFunction<bool(const FAssetData&)> IsInRetryScope;

	/** Permanent failures. Persisted in the index file; skipped by auto-retry and the "Retry failed" button. */
	TSet<int64> PreProcessorFailedAssets;
	std::atomic<bool> bInitialized{false};
	std::atomic<uint32> IndexId{0};
	TSharedPtr<IVectorIndex> VectorIndex;
	TUniquePtr<FBM25Index> BM25Index;
	TUniquePtr<FCommandQueueData> QueueData;
	TSharedPtr<FSearchCacheCollection, ESPMode::ThreadSafe> AssetCache;
	FString CachePath;
	std::atomic<uint32> CacheGeneration{0};
	TSharedPtr<const TArray<int64>> PendingResidentIDs;
	uint32 ResidentLoadRevision = 0;
	std::atomic<uint32> VisibilityRevision{0};
	std::atomic<uint32> AccessUpdateRevision{0};
	uint32 AppliedVisibilityRevision = 0;
	bool bVisibilityDirty = true;
	/** Null means unrestricted; a non-null empty array means no visible assets. Worker-owned. */
	TSharedPtr<const TArray<int64>> VisibleAssetIDs;
	TSharedPtr<const FAssetVisibilityFilter> ActiveVisibilityFilter;
	TMap<int64, bool> PendingVisibilityUpdates;
	FOnIndexChanged OnIndexChangedDelegate;
};

/** Compute the stable int64 ID used for an asset in the indices. */
SEMANTICSEARCH_API int64 GetAssetIndexID(const FAssetData& Asset);
SEMANTICSEARCH_API int64 GetAssetIndexID(FStringView AssetPath);

} // namespace UE::SemanticSearch
