// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ISemanticSearchModule.h"
#include "SearchCacheCollection.h"

#include "AssetVisibilityFilter.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/Ticker.h"
#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Modules/ModuleInterface.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "AssetRegistry/AssetData.h"
#include "IO/IoHash.h"
#include "Tasks/Task.h"
#include "TimerManager.h"

#include <atomic>

class UPackage;
class FObjectPostSaveContext;

DECLARE_LOG_CATEGORY_EXTERN(LogSemanticSearch, Log, All);

namespace UE::SemanticSearch
{
struct FAssetIndexingContext;
}

namespace UE::SemanticSearch::Private
{

enum class EIndexingMode : uint8;
struct FIndexingRequest;

/** The provider GetEffectiveProvider picks: Configured when this build can use it, otherwise Loci, then Fab, then OpenAI. Any thread. */
ESemanticSearchEmbeddingProvider ResolveEmbeddingProvider(ESemanticSearchEmbeddingProvider Configured, bool bLociAvailable, bool bFabAvailable);

class FSemanticSearchModule : public ISemanticSearchModule
{
public:
	static FSemanticSearchModule& Get();

	/**
	 * Returns the module, or nullptr once it has unloaded. Use from completions that can outlive the module, such as
	 * callbacks the index cancels at shutdown, which run in game thread tasks after ShutdownModule. Any thread.
	 */
	static FSemanticSearchModule* GetIfLoaded();

	/** Capture before async work to reject completions from before a feature transition. Any thread. */
	static uint32 GetEnabledStateRevision();

	/** Records that the embedding service rejected a request for exceeding its rate limit. Any thread. */
	static void NoteRateLimited(double RetryAfterSeconds);

	/** The Retry-After of the rate limit SemanticSearch.Debug.SimulateRateLimitSeconds simulates, or 0. Any thread. */
	static double GetSimulatedRateLimitSeconds();

	/** Lifts the recorded rate limit, so a test can start from a known state. */
	static void ResetRateLimitForTesting();

	/**
	 * Runs the SetIndexingPending safety timeout now instead of after 5 s, as if no indexing had started. Returns false
	 * when no timeout is armed. Game thread only.
	 */
	bool ExpirePendingOpTimeoutForTesting();

	/**
	 * While bForce is true, the module follows the shipped-codebook policy of SEMANTICSEARCH_USE_SHIPPED_CODEBOOK editors
	 * on any target: the index type is locked, SwitchIndexType and RetrainIndex are rejected, and provider rebuilds use
	 * the shipped codebook or fall back to Flat. Set it after the feature is initialized and clear it before disabling,
	 * because Initialize also follows the policy. Game thread only.
	 */
	static void ForceShippedCodebookPolicyForTesting(bool bForce);

	/**
	 * Makes the next GetRetryableFailedCount refresh the retry scope, after a change with no notification such as an
	 * IndexedPaths edit. Game thread only.
	 */
	void MarkRetryScopeStale()
	{
		check(IsInGameThread());
		NextRetryScopeUpdateTime = 0.0;
	}

	/** The provider RegisterEmbeddingProvider stored last, also while the feature is disabled. Game thread only. */
	TSharedPtr<IEmbeddingProvider> GetRegisteredEmbeddingProvider() const
	{
		return RegisteredEmbeddingProvider;
	}

	/**
	 * Puts back a provider object from GetRegisteredEmbeddingProvider, so a test can undo a replacement. Cancels
	 * indexing like RegisterEmbeddingProvider, but never rebuilds the index. Game thread only.
	 */
	void RestoreEmbeddingProviderForTesting(TSharedPtr<IEmbeddingProvider> Provider)
	{
		check(IsInGameThread());
		CancelIndexing();
		RegisteredEmbeddingProvider = MoveTemp(Provider);
	}

	/**
	 * While Path is not empty, Initialize loads and SaveIndex saves the index at Path instead of the project's saved
	 * index, so a test never reads or replaces a developer's index. An empty Path undoes it. Game thread only.
	 */
	static void SetSavedIndexPathForTesting(FString Path)
	{
		check(IsInGameThread());
		SavedIndexPathForTesting = MoveTemp(Path);
	}

	/**
	 * While bSuppress is true, index type changes update the preference in memory but never save the settings, so a test can switch,
	 * retrain or rebuild without writing the user's config. Game thread only.
	 */
	static void SetSettingsSaveSuppressedForTesting(bool bSuppress)
	{
		check(IsInGameThread());
		bSettingsSaveSuppressedForTesting = bSuppress;
	}

	/** Sets the index type preference and saves the settings to the user's per-project config, unless a test suppressed saving. Game thread only. */
	void SetIndexTypePreference(ESemanticSearchIndexType Type);

	virtual TSharedPtr<IEmbeddingProvider> GetEmbeddingProvider() const override;

	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	virtual void RegisterEmbeddingProvider(TUniquePtr<IEmbeddingProvider>&& EmbeddingProvider, bool bRebuildIndex) override;
	virtual void Initialize() override;
	virtual void MountProjectCache(const FString& CacheFilePath, TConstArrayView<FString> PackageRoots) override;
	virtual void UnmountProjectCache(const FString& CacheFilePath) override;
	virtual void MountReferencedContent(const FString& CacheFilePath, const TMap<FString, FString>& RootVersions) override;
	virtual bool PruneReferencedContent(const FString& CacheFilePath, TConstArrayView<FString> InstalledRoots) override;
	virtual bool IsInitialized() const override
	{
		return IsEnabled() && bIsInitialized;
	}
	virtual void IndexAsset(const FAssetData& AssetData) override;
	virtual void IndexAssets(TConstArrayView<FAssetData> Assets) override;
	virtual void IndexUnindexedAssets() override;
	virtual void IndexUnindexedAssets(TConstArrayView<FString> PackageRoots) override;
	virtual void RetryFailedAssets() override;
	virtual int32 GetRetryableFailedCount() override;
	virtual FSemanticSearchIndexStats GetIndexStats() const override;
	virtual void SwitchIndexType(ESemanticSearchIndexType NewType) override;
	virtual void IndexAllAssets(bool bForceBuild = false) override;
	virtual void RetrainIndex() override;
	virtual void CancelIndexing() override;
	virtual void SetIndexingPending() override;
	virtual void ClearIndexingPending() override;
	virtual bool IsIndexingInProgress() const override;
	virtual void SearchAsync(const FString& QueryText, TConstArrayView<float> QueryEmbedding,
		int32 K, TConstArrayView<int64> IDFilter, float DistanceCutoff,
		TFunction<void(TArray<FHybridSearchResult>&&)> Callback) override;

	/** Returns the cached visibility rules, recapturing them if a permission list or alias changed. Game thread only. */
	TSharedRef<const FAssetVisibilityFilter> GetVisibilityFilter();

private:
	void UpdateEnabledState();
	void RegisterCommands();
	void UnregisterCommands();
	[[nodiscard]] static TUniquePtr<FAutoConsoleCommand> CreateCaptureCommand();
	void StartTrackingEvents();
	void StopTrackingEvents();

	TArray<TUniquePtr<FAutoConsoleCommand>> ConsoleCommands;
	TUniquePtr<FAutoConsoleVariableSink> EnabledStateSink;
	bool bFeatureEnabled = false;

	void MarkVisibilityFilterStale() { bVisibilityFilterStale = true; }

	void SwitchToFlatIndex();
	void SwitchToQuantizedIndex( ESemanticSearchIndexType NewType, bool bForceTrain = false, 
		bool bFailIfNoCodebook = false, bool bForceBuild = true);
	void TriggerIndexing(const FAssetData& AssetData, bool bBuildOnMiss);
	void IndexReferencedContent(TConstArrayView<FString> Roots);

	/** Load the shipped PQ codebook for this dimension, or return an empty Flat fallback. */
	TSharedPtr<IVectorIndex> CreateShippedVectorIndex(int32 Dimension) const;

	/** Discard the vector index and BM25 state, respecting the target's shipped-codebook policy.
	 *  Other targets reset to Flat and persist that preference. */
	void RebuildVectorIndexForProvider(int32 NewDimension);

	/** Removes the assets no active cache can hold. Any thread. */
	void FilterIndexableAssets(TArray<FAssetData>& Assets, TConstArrayView<FSearchCacheSessionPtr> Sessions) const;

	/**
	 * Index saved assets: filter them on a worker, then start progress on the game thread and transfer them to a worker
	 * for bounded DDC batch submission. Game thread.
	 */
	void IndexAssetsBatch(TArray<FAssetData>&& AssetsToIndex, bool bBuildOnMiss, TArray<FSearchCacheSessionPtr> Sessions);

	/** The game thread part of IndexAssetsBatch, once its assets are filtered. */
	void StartIndexingBatch(TArray<FAssetData>&& AssetsToIndex, bool bBuildOnMiss, TArray<FSearchCacheSessionPtr> Sessions,
		const FAssetIndexingContext& Context, uint32 IndexId);

	void StartIndexingPreparation(EIndexingMode Mode, bool bBuildOnMiss = true, bool bSkipFailed = true);
	void SubmitPreparedIndexing();
	void CancelIndexingPreparation();
	void ReleaseIndexingRequest();
	void OnAssetAdded(const FAssetData& AssetData);
	void OnPackageSaved(const FString& PackageFileName, UPackage* Package, FObjectPostSaveContext ObjectSaveContext);
	void OnPackageSavedDeferred(FName PackageName, FIoHash ExpectedHash, int32 RetryCount);
	void OnAssetRenamed(const FAssetData& NewAssetData, const FString& OldObjectPath);
	void OnAssetRemoved(const FAssetData& AssetData);
	void OnFilesLoaded();
	/** Adds the shipped index to the search index in the background, when the target ships one. */
	void ApplyShippedIndex();

	void OnIndexingStarted();
	void OnBatchIndexingStarted(int32 Count);
	/** Reason is None on success and on "not-really-failed" outcomes (cancel, cache miss without build);
	 *  PreProcessor / Provider on actual failures. The progress notification splits PreProcessor out of
	 *  "Failed" so the progress chip reconciles with the persistent retryable-only FailedCount. */
	void OnIndexingFinished(bool bSuccess, uint32 Epoch, EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None);
	void UpdateProgressNotification();
	void DismissProgressNotification();
	void ResetProgressState();
	void SaveIndex();

	static FString GetSavedIndexPath();
	static inline FString SavedIndexPathForTesting;
	static inline bool bSettingsSaveSuppressedForTesting = false;

	TArray<FSearchCacheSessionPtr> CaptureProjectSessions() const;
	/** Check registered destinations before preprocessing; pending mounts are ordered ahead of resulting adds. */
	bool CanIndexAsset(FStringView Path, TConstArrayView<FSearchCacheSessionPtr> Sessions) const;
	mutable FCriticalSection ProjectCacheLock;
	/** Null for an unrestricted single-file cache; otherwise mirrors the base roots sent to the index. */
	FSearchCacheSessionPtr BaseCache;
	TArray<FSearchCacheSessionPtr> ProjectCaches;
	TSharedPtr<IEmbeddingProvider> RegisteredEmbeddingProvider;

	/** Startup snapshot so rebuilds keep the same quantizer even if the file changes during the session. */
	TArray<uint8> ShippedCodebookData;

	/** True after Initialize() has loaded the index and started the consumer queue. */
	bool bIsInitialized = false;

	FDelegateHandle AssetAddedDelegateHandle;
	FDelegateHandle AssetUpdatedDelegateHandle;
	FDelegateHandle AssetUpdatedOnDiskDelegateHandle;
	FDelegateHandle PackageSavedDelegateHandle;
	FDelegateHandle AssetRenamedDelegateHandle;
	FDelegateHandle AssetRemovedDelegateHandle;
	FDelegateHandle FilesLoadedDelegateHandle;

	TSharedPtr<const FAssetVisibilityFilter> VisibilityFilter;
	FTSTicker::FDelegateHandle VisibilityTickerHandle;
	/** Defer Content Browser subscriptions until visibility rules are first requested. */
	bool bTrackVisibilityChanges = false;
	std::atomic<bool> bVisibilityFilterStale{true};
	uint32 VisibilityFilterAliasesRevision = 0;
	/** Permission lists whose OnFilterChanged marks VisibilityFilter stale. */
	TArray<TPair<TWeakPtr<FPathPermissionList>, FDelegateHandle>> VisibilityListSubscriptions;
	/** Package-name list whose OnFilterChanged marks VisibilityFilter stale. */
	TPair<TWeakPtr<FNamePermissionList>, FDelegateHandle> AssetPermissionListSubscription;

	/** Push the indexed folders and visibility rules to the index if they changed since the last push. */
	void UpdateRetryScope();
	/** Scope last pushed to FHybridSearchIndex::SetRetryScope. */
	TArray<FString> RetryScopeIndexedPaths;
	TSharedPtr<const FAssetVisibilityFilter> RetryScopeVisibility;
	double NextRetryScopeUpdateTime = 0.0;
	static constexpr double RetryScopeUpdateIntervalSeconds = 1.0;

	FProgressNotificationHandle ProgressHandle;
	FProgressNotificationHandle TrainingProgressHandle;
	int32 IndexingTotal = 0;
	int32 IndexingCompleted = 0;
	/** Retryable failures (Provider). Progress chip shows this under "Failed". */
	int32 IndexingFailed = 0;
	/** Pre-processor failures (permanent). Progress chip shows this under "Errors" separately. */
	int32 IndexingPreProcessorFailed = 0;
	uint32 IndexingEpoch = 0;
	/** Latest shipped index load. Each load waits for the previous one. */
	UE::Tasks::FTask ShippedIndexTask;
	FTimerHandle DismissTimerHandle;
	FTimerHandle ProgressUpdateTimerHandle;
	FTimerHandle PeriodicSaveTimerHandle;
	FTimerHandle PendingOpTimeoutHandle;

	/** Set synchronously by UI handlers on click; makes bIsIndexing true before async indexing actually
	 *  starts, so buttons disable visibly at click time. Cleared in OnIndexingStarted/OnBatchIndexingStarted,
	 *  by a safety timer, or by ClearIndexingPending. Game-thread only. */
	bool bHasPendingIndexingOp = false;

	/** Guards against concurrent SwitchIndexType calls. Only accessed on game thread. */
	bool bIsSwitchingIndexType = false;


	/** Minimum number of completed indexing operations before auto-saving on dismiss. */
	static constexpr int32 SaveIndexThreshold = 100;

	TMap<FName, FTimerHandle> PendingPackageSavedTimers;
	std::atomic<bool> bFilesLoaded{false};

	TSharedPtr<FIndexingRequest, ESPMode::ThreadSafe> IndexingRequest;
	FGraphEventArray IndexingPreparationTasks;
	/** Stays true throughout background preparation and submission. Any thread. */
	std::atomic<bool> bPreparingIndexing{false};

	/** Tracks whether a batch indexing operation is in flight (thread-safe, Slate-independent). */
	std::atomic<bool> bIndexingInProgress{false};
};
}
