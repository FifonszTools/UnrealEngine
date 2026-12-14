// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/ARFilter.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "DerivedDataCacheKey.h"
#include "HAL/CriticalSection.h"
#include "Interfaces/IAssetProcessor.h"
#include "IO/IoHash.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTypeTraits.h"
#include "UObject/TopLevelAssetPath.h"

#include <atomic>
#include <type_traits>

namespace UE::DerivedData
{
class FRequestOwner;
}

namespace UE::SemanticSearch
{

/**
 * Three-way slow-path mode driven by the indexing commandlet (`-SlowPath=off|fallback|force`).
 *  - Disabled: fast path only (default; matches editor behaviour).
 *  - Fallback: try fast first; on failure, try slow.
 *  - Force:    slow path only — skip the fast attempt entirely.
 */
enum class ESlowPathMode : uint8
{
	Disabled = 0,
	Fallback = 1,
	Force    = 2,
};

/** Capture on the game thread and pass unchanged to worker batch submissions. */
struct FAssetIndexingContext
{
	TSharedPtr<IEmbeddingProvider> EmbeddingProvider;
	uint32 ProviderConfigHash = 0;
	uint64 SubmissionGeneration = 0;
	TSharedPtr<const std::atomic<uint64>> CurrentGeneration;
	ESlowPathMode SlowPathMode = ESlowPathMode::Disabled;

	/** Invalidated immediately, before request owners finish draining on a worker. */
	bool IsCanceled() const
	{
		return !CurrentGeneration || SubmissionGeneration != CurrentGeneration->load(std::memory_order_relaxed);
	}
};

namespace Private
{
class FSemanticSearchBuildCacheTask;
struct FBatchDDCEntry;
}

struct FAssetCaptionResult
{
	FString Caption;
	TArray<FString> Keywords;
};

struct FAssetEmbeddingResult
{
	TArray<float> Embedding;
};

struct FAssetQuantizedEmbeddingResult
{
	TArray<uint8> QuantizedCodes;
};

/** Combined result for a single-call indexing data fetch (caption + embedding or quantized codes). */
struct FAssetIndexingResult
{
	FString Caption;
	TArray<FString> Keywords;
	TArray<float> Embedding;        // Non-empty for flat path
	TArray<uint8> QuantizedCodes;   // Non-empty for quantized path
};

/**
 * Indexing data requests may run on any thread with a context captured on the game thread.
 * Rejected single-asset requests return false without invoking their callback.
 * Accepted callbacks may run inline or on a worker thread.
 */
class FAssetProcessorManager
{
public:

	SEMANTICSEARCH_API static FAssetProcessorManager& Get();

	/** Fetch the caption and keywords, building them on a cache miss. */
	SEMANTICSEARCH_API bool GetCaptionData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetCaptionResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable);

	/** Fetch the float embedding, optionally building it on a cache miss. */
	SEMANTICSEARCH_API bool GetEmbeddingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetEmbeddingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss = true);

	/** Fetch the embedding quantized with the given codebook. */
	SEMANTICSEARCH_API bool GetQuantizedEmbeddingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TUniqueFunction<void(FAssetQuantizedEmbeddingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss = true);

	/**
	 * Fetch caption + float embedding in a single call (both DDC requests issued in parallel).
	 * The callback fires once, after both have completed. Reason classifies any failure.
	 */
	SEMANTICSEARCH_API bool GetIndexingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss = true);

	/**
	 * Fetch caption + quantized codes in a single call (both DDC requests issued in parallel).
	 * The callback fires once, after both have completed. Reason classifies any failure.
	 */
	SEMANTICSEARCH_API bool GetQuantizedIndexingData(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TUniqueFunction<void(FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)>&& InOnDataAvailable,
		bool bBuildOnMiss = true);

	/**
	 * Batch-fetch indexing data for multiple assets in a single DDC Get() call.
	 * On cache hit, the per-asset callback fires with the result.
	 * On cache miss, falls back to per-asset BuildDerivedData().
	 * May run on a worker with a context captured on the game thread. Cancellation invalidates the context.
	 */
	SEMANTICSEARCH_API void BatchGetIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		TFunction<void(const FAssetData& Asset, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		bool bBuildOnMiss = true);

	/** Same as BatchGetIndexingData but for the quantized path. */
	SEMANTICSEARCH_API void BatchGetQuantizedIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		TFunction<void(const FAssetData& Asset, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		bool bBuildOnMiss = true);

	/** Capture the active provider, configuration and cancellation generation on the game thread. */
	SEMANTICSEARCH_API FAssetIndexingContext CaptureIndexingContext() const;

	/** Safe on any thread; false after cancellation or when no provider was captured. */
	SEMANTICSEARCH_API bool IsIndexingContextCurrent(const FAssetIndexingContext& Context) const;

	/** Game thread only. Invalidate submissions immediately and drain detached requests on a worker. */
	SEMANTICSEARCH_API void CancelAllTasks();

	/** Game thread only. Call after CancelAllTasks to drain cancellation workers before unloading the module. */
	SEMANTICSEARCH_API void WaitForCancellation();

	/**
	 * Returns the processor for the asset's class, or else that of its nearest ancestor class whose processor supports
	 * derived classes. The result is cached. May return null. Any thread.
	 */
	SEMANTICSEARCH_API TSharedPtr<IAssetProcessor> GetProcessorForAsset(const FAssetData& InAssetData) const;

	/** Returns short class names of every asset class currently handled by a registered processor,
	 *  including derived subclasses populated via PopulateChildClassesCache. Any thread.
	 */
	SEMANTICSEARCH_API TSet<FName> GetSupportedClassNames() const;

	/** Returns one entry per class with a directly-registered processor: the class, and whether its
	 *  subclasses are also handled by the same processor (i.e. whether PopulateChildClassesCache
	 *  expanded it). Unlike GetSupportedClassNames, this does not expand to those derived subclasses.
	 *  Game thread only.
	 */
	SEMANTICSEARCH_API TArray<TPair<UClass*, bool>> GetSupportedRootClasses() const;

	/** Full asset-registry sweep; game thread only, including OnComplete. Not for per-tick callers. */
	SEMANTICSEARCH_API void GetSupportedAssetCountAsync(TUniqueFunction<void(int32)>&& OnComplete) const;

	/** A filter matching every asset class with a registered processor; ClassPaths is empty if none are.
	 *  Callable on any thread. On-disk only, so it is safe to enumerate with on any thread.
	 */
	SEMANTICSEARCH_API FARFilter MakeSupportedAssetFilter() const;

	/** Cancel existing submissions and clear cached tasks before a fresh indexing pass. Game thread only. */
	SEMANTICSEARCH_API void ClearBuildCache();

	/** Set the global slow-path mode (commandlet entry point). Game thread only. */
	SEMANTICSEARCH_API void SetSlowPathMode(ESlowPathMode InMode);

	/** Register the processor and its supported classes. Game thread only. */
	template<typename FAssetProcessor>
	void RegisterAssetProcessor();

	/** Remove the processor and its supported classes. Game thread only. */
	template<typename FAssetProcessor>
	void UnregisterAssetProcessor();

private:

	FAssetProcessorManager();
	~FAssetProcessorManager();

	SEMANTICSEARCH_API void RegisterAssetProcessor(TSharedRef<IAssetProcessor>&& AssetProcessor);
	SEMANTICSEARCH_API void UnregisterAssetProcessor(UClass& Class);
	void PopulateChildClassesCache(UClass& Class, TSharedPtr<IAssetProcessor> Processor);
	int32 ComputeSupportedAssetCount(TConstArrayView<FString> IndexedPaths) const;

	bool GetOrCreateTask(
		const FAssetData& InAssetData,
		const FAssetIndexingContext& Context,
		TFunctionRef<void(const TSharedRef<Private::FSemanticSearchBuildCacheTask>&)> InApply);

	TSharedPtr<Private::FSemanticSearchBuildCacheTask> FindOrCreateTask(
		const FAssetData& Asset,
		const TSharedRef<IAssetProcessor>& Processor,
		const DerivedData::FCacheKey& CacheKey,
		const FAssetIndexingContext& Context);
	TSharedPtr<DerivedData::FRequestOwner> CreateBatchRequestOwner(const FAssetIndexingContext& Context);
	bool PrepareBatchEntries(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		TFunctionRef<void(const FAssetData&, FAssetIndexingResult&&, FString&&, EAssetIndexFailureReason)> OnAssetResult,
		TArray<Private::FBatchDDCEntry>& OutEntries);

	void OnObjectsReinstanced(const TMap<UObject*, UObject*>& InReplacementObjects);
	void OnModuleUnloaded(TConstArrayView<UPackage*> UnloadingPackages);
	void OnHotReloadComplete();

	FDelegateHandle OnObjectsReinstancedHandle;
	FDelegateHandle OnModuleUnloadedHandle;
	FDelegateHandle OnHotReloadCompleteHandle;

	mutable FRWLock AssetTypeToProcessorLock;
	// Mutable for the subclasses GetProcessorForAsset resolves and caches; a null value caches a class with no processor.
	mutable TMap<FTopLevelAssetPath, TSharedPtr<IAssetProcessor>> AssetTypeToProcessor;

	// Set disabled as default
	ESlowPathMode SlowPathMode = ESlowPathMode::Disabled;

	// Only admission and cancellation snapshots hold this lock; hashing and callbacks run outside it.
	FCriticalSection SubmissionLock;
	TSharedRef<std::atomic<uint64>> SubmissionGeneration = MakeShared<std::atomic<uint64>>(0);
	FGraphEventArray CancellationTasks;
	TArray<TWeakPtr<DerivedData::FRequestOwner>> BatchRequestOwners;

	TMap<DerivedData::FCacheKey, TSharedRef<Private::FSemanticSearchBuildCacheTask>> BuildsJobs;
};

template<typename FAssetProcessor>
void FAssetProcessorManager::RegisterAssetProcessor()
{
	check(IsInGameThread());
	static_assert(std::is_base_of_v<IAssetProcessor, FAssetProcessor>, "Asset Processors must derive from IAssetProcessor");
	RegisterAssetProcessor(MakeShared<FAssetProcessor>());
}

template<typename FAssetProcessor>
void FAssetProcessorManager::UnregisterAssetProcessor()
{
	check(IsInGameThread());
	static_assert(std::is_base_of_v<IAssetProcessor, FAssetProcessor>, "Asset Processors must derive from IAssetProcessor");
	FAssetProcessor AssetProcessor;
	UnregisterAssetProcessor(AssetProcessor.GetSupportedClass());
}

}