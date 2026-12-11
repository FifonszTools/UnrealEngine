// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetData.h"
#include "Containers/Map.h"
#include "Delegates/Delegate.h"
#include "HybridSearchIndex.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

namespace UE::SemanticSearch
{
	class FAssetVisibilityFilter;

	class ISemanticSearchModule : public IModuleInterface
	{
	public:
		/**
		 * Whether SemanticSearch.Enabled permits search, indexing, providers, tools and editor UI.
		 * This is a feature policy, not a backend health check. Any thread.
		 */
		SEMANTICSEARCH_API static bool IsEnabled();

		/** Broadcast on the game thread after a live feature transition. */
		SEMANTICSEARCH_API static FSimpleMulticastDelegate& OnEnabledChanged();

		/**
		 * Seconds until the embedding service accepts requests again, after it rejected one for exceeding its rate
		 * limit. 0 while it isn't limiting. Any thread.
		 */
		SEMANTICSEARCH_API static double GetRateLimitRemainingSeconds();

		/** Explains the current rate limit to a user or an agent, including when to try again. Any thread. */
		SEMANTICSEARCH_API static FString GetRateLimitMessage();

		/**
		 * Broadcast on the game thread when the embedding service starts rejecting requests for exceeding its rate
		 * limit. Not broadcast again until the limit has lifted.
		 */
		SEMANTICSEARCH_API static FSimpleMulticastDelegate& OnRateLimited();

		/** Load the module. Check IsEnabled() before starting feature operations. */
		static ISemanticSearchModule& Get()
		{
			static const FName ModuleName = "SemanticSearch";
			return FModuleManager::LoadModuleChecked<ISemanticSearchModule>(ModuleName);
		}
		
		/** Register or replace a provider, including while disabled. Provider use requires IsEnabled(). Game thread only. */
		virtual void RegisterEmbeddingProvider(TUniquePtr<IEmbeddingProvider>&& EmbeddingProvider, bool bRebuildIndex) = 0;

		/** Returns the active provider, or nullptr while disabled or if none is registered. Re-query per operation. */
		virtual TSharedPtr<IEmbeddingProvider> GetEmbeddingProvider() const = 0;

		/**
		 * Load the saved index, start the consumer queue, and subscribe to asset-registry events
		 * using the currently registered embedding provider. Idempotent — repeat calls are no-ops.
		 *
		 * StartupModule() invokes this automatically unless the console variable
		 * `SemanticSearch.DelayInitialization=true` is set. Modules that want to install a custom
		 * embedding provider before the index is built must set this CVar via a config file —
		 * for example, add to a project's DefaultEngine.ini:
		 *
		 *     [ConsoleVariables]
		 *     SemanticSearch.DelayInitialization=1
		 *
		 * Then register the provider via RegisterEmbeddingProvider() and call Initialize() to
		 * finalize startup. Must be invoked on the game thread.
		 */
		virtual void Initialize() = 0;

		/** True while enabled and Initialize() has run successfully. */
		virtual bool IsInitialized() const = 0;

		/** Attach a project's cache and package roots. Roots identify ownership, not permissions.
		 *  Game thread only. Definitions survive feature disable/re-enable. Disk work is asynchronous. */
		virtual void MountProjectCache(const FString& CacheFilePath, TConstArrayView<FString> PackageRoots) = 0;

		/** Invalidate project indexing, save pending changes, and evict its resident assets asynchronously.
		 *  Call on the game thread before unloading the project's plugins. Failed saves remain retryable. */
		virtual void UnmountProjectCache(const FString& CacheFilePath) = 0;

		/** Attach the cooked content projects reference to a cache, such as one shared by every project, as package roots
		 *  mapped to a version that changes with the root's content, then index the visible assets not indexed yet. Call
		 *  again when the references change. Ignored while SemanticSearch.ReferencedContent is off. Game thread only. */
		virtual void MountReferencedContent(const FString& CacheFilePath, const TMap<FString, FString>& RootVersions) = 0;

		/** Remove the records of a mounted referenced content cache that are under none of the given roots, such as those
		 *  of content no longer installed. Ignored while SemanticSearch.ReferencedContent is off. Returns whether the
		 *  prune was queued. Game thread only. */
		virtual bool PruneReferencedContent(const FString& CacheFilePath, TConstArrayView<FString> InstalledRoots) = 0;

		/** Index a single asset, always building from the backend if not already cached. */
		virtual void IndexAsset(const FAssetData& AssetData) = 0;

		/** Index a batch of assets. Filters through processor check, uses batch DDC paths, and shows progress. */
		virtual void IndexAssets(TConstArrayView<FAssetData> Assets) = 0;

		/** Index supported saved assets missing from the index, excluding failures. Prepares off-thread. Game thread only. */
		virtual void IndexUnindexedAssets() = 0;

		/** Index supported saved assets under the package roots, such as a project's plugins, missing from the index,
		 *  excluding failures. Prepares off-thread and shows no toast when nothing needs indexing. Game thread only. */
		virtual void IndexUnindexedAssets(TConstArrayView<FString> PackageRoots) = 0;

		/** Retry saved assets with retryable failures. Prepares off-thread; permanent failures remain excluded. Game thread only. */
		virtual void RetryFailedAssets() = 0;

		/**
		 * Number of retryable failures RetryFailedAssets() would pick up: in an indexed folder and visible to
		 * the user. Cheap enough to call every frame; visibility changes show up within a fraction of a second
		 * and folder changes within a second. Game thread only.
		 */
		virtual int32 GetRetryableFailedCount() = 0;

		/** Returns true if the asset is in a folder configured for indexing. */
		SEMANTICSEARCH_API static bool IsInIndexedFolder(const FAssetData& AssetData);

		/** Returns true if the given package path is in a folder configured for indexing. */
		SEMANTICSEARCH_API static bool IsInIndexedFolder(FStringView PackagePath);

		/** Returns true if the package path is in one of IndexedPaths or a subfolder of it. Empty entries match nothing, and an empty path is in no folder. Any thread. */
		SEMANTICSEARCH_API static bool IsInIndexedFolder(FStringView PackagePath, TConstArrayView<FString> IndexedPaths);

		/** Copy of the folders configured for indexing, for use off the game thread. Game thread only. */
		SEMANTICSEARCH_API static TArray<FString> GetIndexedPaths();

		/**
		 * Returns the current copy of the editor's asset visibility rules, which can be queried from
		 * any thread. See FAssetVisibilityFilter. Game thread only.
		 */
		SEMANTICSEARCH_API static TSharedRef<const FAssetVisibilityFilter> GetAssetVisibilityFilter();

		/** Returns true if the editor user may see the asset. Game thread only; see GetAssetVisibilityFilter. */
		SEMANTICSEARCH_API static bool IsAssetVisible(const FAssetData& AssetData);

		/** Get current index statistics. */
		virtual FSemanticSearchIndexStats GetIndexStats() const = 0;

		/** Switch to a different index type. Re-indexes all assets. */
		virtual void SwitchIndexType(ESemanticSearchIndexType NewType) = 0;

		/** Re-index all supported assets. When bForceBuild is true, clears the index and always builds on DDC miss. */
		virtual void IndexAllAssets(bool bForceBuild = false) = 0;

		/** Retrain the current quantized index from scratch (new codebook). No-op for flat index. */
		virtual void RetrainIndex() = 0;

		/** Cancel all in-flight indexing tasks, drop the job queue, and dismiss progress UI. */
		virtual void CancelIndexing() = 0;

		/** Returns true while a batch indexing operation is in flight (safe to call from any thread). */
		virtual bool IsIndexingInProgress() const = 0;

		/**
		 * Mark an indexing-related operation as pending. Call from UI button handlers immediately
		 * on click so `FSemanticSearchIndexStats::bIsIndexing` flips true synchronously (before the
		 * async enumeration / filter / DDC work that would normally set it), keeping the button
		 * visibly disabled instead of clickable while we spin up. Cleared automatically when real
		 * indexing activity starts (OnIndexingStarted / OnBatchIndexingStarted), when no work ends
		 * up being queued, or on a safety timeout.
		 */
		virtual void SetIndexingPending() = 0;

		virtual void ClearIndexingPending() = 0;

		/**
		 * Perform a hybrid search asynchronously via the index command queue.
		 * The callback is invoked on the game thread with results, or an empty array if the
		 * feature is disabled, uninitialized, or disabled before completion.
		 *
		 * @param DistanceCutoff  Forwarded to the vector search; results with
		 *                        Distance >= cutoff are dropped before fusion.
		 *                        Pass TNumericLimits<float>::Max() for "no cutoff".
		 */
		virtual void SearchAsync(
			const FString& QueryText,
			TConstArrayView<float> QueryEmbedding,
			int32 K,
			TConstArrayView<int64> IDFilter,
			float DistanceCutoff,
			TFunction<void(TArray<FHybridSearchResult>&&)> Callback) = 0;
	};
}
