// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AssetDependency.h"
#include "AssetCollection.h"
#include "LoadedAssetView.h"
#include "ContainerLoadTask.h"
#include "IoStoreConfigHelpers.h"
#include "Tasks/Task.h"
#include "IO/IoContainerId.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"
#include "IO/IoContainerHeader.h"
#include <atomic>

// Only ever named through TSharedPtr in this header; the definition is a .cpp concern.
class FJsonObject;

/** Defined in ContainerGraph.h; forward-declared so this header does not pull the graph in. */
enum class EContainerJustificationDirection : uint8;

class FIoContainerMetaReader;
class FIoStoreReaderAdapter;

/** Represents a chunk/asset in the container */
struct FIoStoreAssetInfo
{
	FIoChunkId ChunkId;
	FPackageId PackageId;
	// PackageId was derived from the chunk id, not read from a container header; it carries no dependency data.
	bool bPackageIdFromChunkId = false;
	FString FileName;
	FString PackageName;
	FString ContainerName;
	uint64 Size = 0;
	uint64 CompressedSize = 0;
	bool bIsCompressed = false;
	TArray<FAssetDependency> HardDependencies;
	TArray<FAssetDependency> SoftDependencies;
	TArray<FString> Tags;
	int32 PartitionIndex = 0;

	// Transitive size summary, computed by FIoStoreLoader::ComputeInclusiveSizes
	// after loading completes. "Inclusive" = this asset's own size plus the sizes
	// of every asset reachable through hard dependencies (visited-set guards
	// cycles and shared deps so each contributor is counted once). The exclusive
	// size is just the Size / CompressedSize fields above.
	uint64 InclusiveSize = 0;
	uint64 InclusiveCompressedSize = 0;

	FIoStoreAssetInfo() = default;

	/** True when this entry came from a .uondemandtoc rather than a .utoc. */
	bool IsOnDemandContainer() const { return ContainerName.EndsWith(TEXT(".uondemandtoc")); }
};

/**
 * Which container variant to follow when a dependency exists in BOTH a .utoc and
 * its same-named .uondemandtoc twin. Purely a tie-breaker: a dependency present in
 * only one of the two always resolves to that one.
 *
 * The two files carry different metadata for the same chunks -- the .utoc has the
 * directory index (file names, container flags) and the .uondemandtoc has the tag
 * sets -- so which one you follow changes what the dependency view can show.
 */
enum class EContainerVariantPreference : uint8
{
	Utoc,
	OnDemandToc,
};

/**
 * Callbacks for container loading progress - allows GUI and CLI to handle progress differently.
 * GUI provides Slate-based implementations; CLI provides console logging implementations.
 */
struct FLoadingProgressCallbacks
{
	TFunction<void(const FString&)> OnProgressText;              // Progress text update
	TFunction<void(const FString&, const FString&)> OnError;     // Container name + error message
	TFunction<void(const FString&, const FString&)> OnWarning;   // Container name + warning message
	TFunction<void(const FString&)> OnStatusMessage;             // Status log message
	TFunction<void()> OnTick;                                    // Pump messages / sleep
	TFunction<void()> OnLoadComplete;                            // Called when loading finishes (GUI waits for OK, CLI returns)

	/** Create callbacks that log to console (for CLI / headless mode) */
	static FLoadingProgressCallbacks CreateConsoleCallbacks();
};

/**
 * Outcome of a container-load pass.
 *
 * A load that rejects containers still produces assets from the ones it accepted, so an asset
 * count cannot tell a complete read from a partial one. Seen on a Main build where all 90 .utoc
 * files were rejected as a newer TOC version and the 51 .uondemandtoc files still yielded 1.9M
 * assets, which reported -- and exported -- as success.
 */
struct FContainerLoadStats
{
	/**
	 * Every .utoc plus every .uondemandtoc the load found, unfiltered -- a .utoc with a
	 * .uondemandtoc twin is counted once for each, because both variants are loaded.
	 */
	int32 Attempted = 0;

	/** Derived as Attempted - Failed once both passes have finished; not counted independently. */
	int32 Loaded = 0;

	int32 Failed = 0;

	/** Failure text -> container count, so one version gap reports once, not ninety times. */
	TMap<FString, int32> FailureReasons;

	/** Set when a load pass reaches its summary. See IsComplete. */
	bool bFinished = false;

	/**
	 * Needs bFinished as well as Failed == 0. Failed only accrues as containers finish, so
	 * without it a pass reports complete for its whole duration -- and a load refused before it
	 * reached any container (a partial cloud download, say) would report complete forever.
	 */
	bool IsComplete() const { return bFinished && Failed == 0; }

	void Reset()
	{
		Attempted = 0;
		Loaded = 0;
		Failed = 0;
		bFinished = false;
		FailureReasons.Reset();
	}
};

/**
 * Every FContainerLoadStats failure reason recorded for a .uondemandtoc starts with this, so they
 * stay recognisable as one family. Build the reason strings from it rather than retyping the
 * phrase.
 */
inline const TCHAR* const OnDemandFailureReasonPrefix = TEXT("On-demand container");

/**
 * Substring of the failure reason recorded when a container's TOC version is outside what this
 * build can read. Produced by FContainerLoadTask::Run in ContainerLoadTask.cpp -- reword it there
 * and here together, and TestContainerLoadUnit will fail loudly if they drift apart.
 *
 * Named because two tests key off it: this is the one container failure that says nothing about
 * the build or the fetch path, only about the age of the binary reading it, so it is the only
 * failure TestCliPartialDownload excuses under -AllowPartialLoad.
 */
inline const TCHAR* const UnreadableTocVersionReason = TEXT("built by a newer engine than this tool");

/** Current state of the loader's async operation */
enum class ELoaderState : uint8
{
	Idle,       // No operation in progress
	Loading,    // Container loading in progress (background thread)
	Exporting,  // JSON export in progress (background thread)
};

/** Thread-safe progress communication between background task and main thread */
struct FAsyncOperationProgress
{
	FCriticalSection Lock;
	FString ProgressText;
	TArray<TPair<FString, FString>> Errors;    // Container name + error message
	TArray<TPair<FString, FString>> Warnings;  // Container name + warning message
	TArray<FString> StatusMessages;
	std::atomic<bool> bComplete{false};
	std::atomic<bool> bCancelled{false};
	std::atomic<bool> bSuccess{false};
};

/**
 * Core data + operations for loading IoStore containers and exporting JSON.
 * Pure data class — no Slate dependencies.
 *
 * Used by:
 *   - SIoStoreDependencyViewer (Slate widget): via async API (Begin* + PollProgress)
 *   - CLI modes: via sync API (*Sync methods)
 */
class FIoStoreLoader : public TSharedFromThis<FIoStoreLoader>
{
public:
	FIoStoreLoader();
	~FIoStoreLoader();

	// ========================================================================
	// Synchronous API (blocks until complete) — used by CLI
	// ========================================================================

	/** Load IoStore containers from a local directory (blocking) */
	bool LoadFromDirectorySync(const FString& DirectoryPath, const FLoadingProgressCallbacks& Callbacks);

	/** Load a cloud build (resolve crypto, clean PartCache, load containers) — blocking */
	bool LoadCloudBuildSync(const IoStoreConfig::FCloudBuildConfig& Config, const FLoadingProgressCallbacks& Callbacks);

	/** Export loaded assets to JSON (blocking) */
	bool ExportAssetsToJsonSync(const FString& OutputPath);

	/** Export dependency graph to JSON (blocking). Empty RootPackage = full flat export. */
	bool ExportDepsToJsonSync(const FString& OutputPath, const FString& RootPackage = FString(), int32 Depth = -1);

	// ========================================================================
	// Asynchronous API (returns immediately; poll via PollProgress) — used by Slate widget
	// ========================================================================

	/** Start loading from directory on a background task. Returns false if another operation is in progress. */
	bool BeginLoadFromDirectory(const FString& DirectoryPath);

	/** Start loading cloud build on a background task. */
	bool BeginLoadCloudBuild(const IoStoreConfig::FCloudBuildConfig& Config);

	/** Start exporting assets on a background task. */
	bool BeginExportAssetsToJson(const FString& OutputPath);

	/** Start exporting deps on a background task. */
	bool BeginExportDepsToJson(const FString& OutputPath, const FString& RootPackage = FString(), int32 Depth = -1);

	// ========================================================================
	// Progress / state
	// ========================================================================

	/** Progress snapshot returned by PollProgress — move-accumulated new errors/warnings/status since last poll. */
	struct FProgressSnapshot
	{
		FString ProgressText;
		TArray<TPair<FString, FString>> NewErrors;
		TArray<TPair<FString, FString>> NewWarnings;
		TArray<FString> NewStatusMessages;
		bool bComplete = false;
		bool bSuccess = false;
		ELoaderState State = ELoaderState::Idle;
	};

	/** Drain pending progress updates and return a snapshot. Call periodically from the main thread. */
	FProgressSnapshot PollProgress();

	/** True if a background operation is in progress. */
	bool IsOperationInProgress() const { return State != ELoaderState::Idle; }

	/** Get current state. */
	ELoaderState GetState() const { return State; }

	/** Request cancellation of the current operation. The background task checks this periodically. */
	void RequestCancel();

	/** Block until the current background task completes. Safe to call from destructors. */
	void WaitForBackgroundTask();

	// ========================================================================
	// Data access
	// ========================================================================


	/**
	 * Outcome of the last container-load pass. Check this before trusting an asset count.
	 *
	 * By value, and guarded by its own lock: the load writes these from background container
	 * tasks, so a reference would let a paint-thread reader walk FailureReasons while FindOrAdd
	 * rehashes it.
	 */
	FContainerLoadStats GetContainerLoadStats() const;

	/**
	 * Stamp the container-load outcome onto an export's root object. Every export carries it so a
	 * consumer can tell a whole-build file from a partial one without re-running the load.
	 */
	void AddContainerLoadStatsToJson(const TSharedPtr<FJsonObject>& RootObj) const;

	/**
	 * Write the pak-to-pak dependency graph as JSON: containers, the edges between them with
	 * hard/soft crossing counts and a sample of the assets responsible, and any dependency
	 * cycles. See ContainerGraph.h for what the numbers mean.
	 */
	bool ExportContainerGraphToJsonSync(const FString& OutputPath) const;

	/**
	 * Write every asset reference behind one pak-to-pak edge -- the full list, not the
	 * capped sample the graph carries for display. This is the "why does chunk A need
	 * chunk B?" answer, and on a real build it can run to hundreds of thousands of rows,
	 * which is why it is a separate pass asked for by name.
	 */
	bool ExportEdgeAssetsToJsonSync(const FString& OutputPath,
		const FString& FromContainer, const FString& ToContainer) const;

	/**
	 * The same answer for every edge touching one container at once, in both directions, with each
	 * row marked as outgoing or incoming.
	 *
	 * Costs one pass over the asset graph rather than one per edge, but a busy container is the sum
	 * of all its edges, so this is the call to make off the game thread.
	 */
	bool ExportContainerAssetsToJsonSync(const FString& OutputPath, const FString& Container,
		EContainerJustificationDirection Direction) const;

	/**
	 * The shared body of both dependency exports: builds the JSON tree the two of them write.
	 * See the definition for why this is one function rather than a copy in each.
	 *
	 * @return the populated root object, or null when there is nothing to export.
	 */
	TSharedPtr<FJsonObject> BuildDepsJsonRoot(
		const IAssetGraph& Graph,
		const FString& RootPackage,
		int32 Depth) const;
	TSharedPtr<FIoContainerMetaReader> GetMetaReader() const { return MetaReader; }

	/**
	 * The graph to read from: the last published view, or the empty one if no load has finished.
	 *
	 * Deliberately never the collection that a load is currently filling. That is what keeps the
	 * loading phase private to the load pipeline, and it is doing more work than it looks like:
	 *  - the publish moves five containers out of the collection, which would be a race against
	 *    any outside reader walking them,
	 *  - the dependency-name resolve pass mutates assets and referencer edges in place, which
	 *    would be a race against any outside reader copying them,
	 *  - and neither can happen to a reader that cannot reach the collection in the first place.
	 * Patching those individually means a lock around each one; this removes them.
	 *
	 * The visible consequence is that during a load the UI keeps showing the previous build
	 * rather than a half-filled one, which is the better answer anyway. Load progress comes from
	 * the progress callbacks, which report the collection from inside the pipeline that owns it.
	 *
	 * Returns a shared reference, not a raw one: an async load publishes from a worker thread
	 * while the game thread is reading, so a caller keeps whatever it was handed.
	 */
	TSharedRef<const FLoadedAssetView> ActiveGraph() const
	{
		FScopeLock Lock(&CurrentBuildLock);
		return LoadedView.IsValid() ? LoadedView.ToSharedRef() : FLoadedAssetView::Empty();
	}

	/** Source of currently-loaded data (path or "cloud: <namespace>/<bucket>/<buildid>"). Thread-safe. */
	FString GetLoadedBuildSource() const
	{
		FScopeLock Lock(&CurrentBuildLock);
		return LoadedBuildSource;
	}

	/**
	 * Record which build is loaded. A setter rather than a raw assignment because the field is
	 * written from both the game thread and the async load completion, and this is the only way
	 * to make taking the lock not something each of the five write sites has to remember.
	 */
	void SetLoadedBuildSource(const FString& InSource)
	{
		FScopeLock Lock(&CurrentBuildLock);
		LoadedBuildSource = InSource;
	}

	// ========================================================================
	// Reset
	// ========================================================================

	/** Clear all loaded data. Blocks if an operation is in progress. */
	void ClearData();

private:
	// ========================================================================
	// Internal loading implementation (runs on background thread in async mode)
	// ========================================================================

	bool LoadAllContainersWithProgress(const FString& DirectoryPath, const FLoadingProgressCallbacks& Callbacks);
	bool LoadOnDemandContainers(const FString& DirectoryPath, const TMap<FGuid, FAES::FAESKey>& EncryptionKeys);
	bool LoadMetaData(const FString& DirectoryPath);

	// Container-header parsing and the inclusive-size walk live on FAssetCollection;
	// the loader's task bodies call Assets.ProcessContainerHeader(...) / Assets.Canonicalize() /
	// Assets.ComputeInclusiveSizes() directly. The loader still owns MetaReader so it
	// passes that in.

	// On-demand TOC format detection + per-version loaders.
	// V1 and V2 are separate side-by-side namespaces in the engine
	// (UE::IoStore::Serialization::V1 / V2) with different ContainerView types,
	// so we dispatch on the file's Header.Version.Minor and run the right reader.
	enum class EOnDemandTocFormat : uint8
	{
		Unknown,
		V1_MemoryMapped,  // Header.Version.Minor == EOnDemandTocMinorVersion::MemoryMapped (1)
		V2_Partitions,    // Header.Version.Minor == EOnDemandTocMinorVersion::Partitions   (2, current Latest)
	};

	/** Peek a .uondemandtoc file's header and return its format. */
	static EOnDemandTocFormat DetectOnDemandTocFormat(const FString& TocFilename);

	/** Load + process all containers from a single V1 (MemoryMapped) on-demand TOC. */
	void LoadOnDemandTocV1(const FString& TocFile, const FString& DirectoryPath, const TMap<FGuid, FAES::FAESKey>& EncryptionKeys);

	/** Load + process all containers from a single V2 (Partitions) on-demand TOC. */
	void LoadOnDemandTocV2(const FString& TocFile, const FString& DirectoryPath, const TMap<FGuid, FAES::FAESKey>& EncryptionKeys);

	/**
	 * Per-container processing shared between V1 and V2.
	 * V2's ContainerView differs from V1's (extra PartitionEntries field), but
	 * the fields the viewer reads (Header.ContainerName/ContainerId, ChunkIds,
	 * ChunkEntries[i].RawSize/EncodedSize, ContainerHeaderChunk) are present
	 * in both. Defined in the .cpp because all callers live there.
	 *
	 * @return false if the view could not be loaded. The caller accumulates this across the TOC's
	 *         containers rather than recording a failure per container -- ContainerLoadStats
	 *         counts TOC files in Attempted, so one failure per TOC file is all it can carry.
	 */
	template<typename ContainerViewT>
	bool ProcessOnDemandContainerView(const ContainerViewT& ContainerView, const FString& DirectoryPath, const TMap<FGuid, FAES::FAESKey>& EncryptionKeys);

	FString FindDirectoryWithTocFiles(const FString& RootDirectory);

	/** Helper: build FLoadingProgressCallbacks that write to ActiveProgress (for async path). */
	FLoadingProgressCallbacks MakeAsyncProgressCallbacks();

	/**
	 * Count one failed container against ContainerLoadStats, under ContainerLoadStatsLock. The
	 * parallel pass, the sequential header-retry pass and the on-demand pass all route through
	 * here, because a site that increments the fields directly is easy to forget -- which is how
	 * the retry pass went uncounted.
	 *
	 * On-demand failures are recorded at TOC-file granularity, never per inner container, because
	 * Attempted counts TOC files: the TOC read, the unsupported-format rejection, the
	 * per-container read and FOnDemandContainerLoadTask::LoadFromView all collapse into at most
	 * one call per .uondemandtoc. Recording per container lets Failed exceed Attempted and makes Loaded
	 * (Attempted - Failed) meaningless. A container that loads but drops individual chunks, or
	 * whose tag sets stay unresolved because the header could not be fetched, is still only
	 * logged -- that is a degraded view of a container that loaded, not a container that failed.
	 *
	 * GroupedReason is the map key, so a reason that embeds a container name or path gets one
	 * entry per container instead of one per cause. Keep it container-independent where the cause
	 * is. The parallel .utoc pass knowingly does not: it forwards the task's raw error message,
	 * which groups for the version rejections (the 90-of-90 case) and stays per-container for the
	 * ones that carry an FIoStatus path, which is the honest split for those.
	 */
	void RecordContainerFailure(const FString& GroupedReason);

	// ========================================================================
	// Data
	// ========================================================================

	// The cross-container result store. Owns AllAssets / ChunkIdToAsset /
	// PackageIdToAsset / PackageIdToReferencers / ContainerChunkMaps and the
	// data lock that guards them.
	// The loading phase. Worker tasks write it; reads go through its IAssetGraph operations,
	// which take its lock.
	/**
	 * The loading phase. Private to the load pipeline -- see ActiveGraph(), which never hands it
	 * out. Shared rather than held by value because the publish replaces it wholesale.
	 */
	TSharedRef<FAssetCollection> Assets = MakeShared<FAssetCollection>();

	/**
	 * Guards each of the fields that say which build is loaded: the graph pointers and
	 * LoadedBuildSource.
	 *
	 * Each, not all together. The view is published in one acquisition and the source string is
	 * set in another, so a reader between the two sees the new graph with the previous source.
	 * That is a stale status label for the width of two function calls, which is why it is left
	 * alone; it would need the source to be committed inside the publish to be a transaction.
	 *
	 * It lives on the loader rather than inside the collection because it has to outlive
	 * whichever collection is current -- a lock held inside the object being replaced cannot
	 * guard the replacement. That is also why these fields no longer use the collection's
	 * DataLock: once a load publishes, Assets points at a different collection with a different
	 * DataLock, so a writer and a reader could take two different locks and both think they were
	 * synchronised.
	 */
	mutable FCriticalSection CurrentBuildLock;

	// The loaded phase, published once the load pipeline has finished with Assets. Held by
	// shared pointer so a consumer that is still reading an old graph keeps a valid one when
	// the next load replaces it.
	TSharedPtr<const FLoadedAssetView> LoadedView;

	// IoStore readers — live for the lifetime of the loaded build
	TArray<TSharedPtr<FIoStoreReaderAdapter>> IoStoreAdapters;

	// Written from the parallel container tasks and the parallel on-demand tasks. The rule is
	// "hold ContainerLoadStatsLock for any read or write", not "go through RecordContainerFailure"
	// -- Reset, Attempted and the Loaded derivation take the lock directly.
	FContainerLoadStats ContainerLoadStats;
	mutable FCriticalSection ContainerLoadStatsLock;

	TSharedPtr<FIoContainerMetaReader> MetaReader;

	// Tasks whose header read failed during parallel load so the orchestrator can
	// retry them sequentially (without concurrent zen.exe contention) in a final
	// pass. Each task already carries every field the retry needs (adapter,
	// container name, chunk-id, per-container LocalChunkMap).
	TArray<TSharedPtr<FContainerLoadTask>> FailedHeaderLoads;
	FCriticalSection FailedHeaderLoadsLock;

	// Cloud build parameters
	bool bUsePartialDownloads = false;
	FString ZenExePath;
	FString OidcExePath;
	FString CloudNamespace;
	FString CloudBucket;
	FString CloudBuildId;
	FString CloudProxyUrl;
	FString BaseDownloadDirectory;

	// Currently-loaded build source (for status display)
	FString LoadedBuildSource;

	// ========================================================================
	// Async operation state
	// ========================================================================

	ELoaderState State = ELoaderState::Idle;
	TSharedPtr<FAsyncOperationProgress> ActiveProgress;
	UE::Tasks::FTask ActiveBackgroundTask;
};
