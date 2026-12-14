// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"
#include "IO/IoContainerHeader.h"
#include "AssetDependency.h"
#include "AssetGraph.h"

class FIoContainerMetaReader;
struct FIoStoreAssetInfo;
// Defined in IoStoreLoader.h, which includes this header -- forward-declared here to
// keep the include one-directional.
enum class EContainerVariantPreference : uint8;

/**
 * Cross-container result store for the IoStoreDependencyViewer loader.
 *
 * Owns every map that spans containers (the flat asset list, the chunkId and
 * packageId lookups, the reverse-referencer index, and the per-container
 * chunkId maps used to resolve dep sizes back to the same container).
 *
 * Per-container concerns (the IoStoreReaderAdapter, the FIoContainerHeader
 * bytes, the staged LocalAssets array, the staged LocalChunkMap) belong to
 * the loader's container-load task and are passed into the methods below at
 * publish time. Keeping that split was the point of the 55220889 race fix —
 * this class makes the boundary an object instead of a convention.
 *
 * Mutating methods take DataLock internally. Reads come from IAssetGraph, which takes it too
 * -- see GetReadLock() below. Neither leaves it to the caller.
 */
class FAssetCollection : public IAssetGraph
{
public:
	FAssetCollection() = default;

	/** Drop every entry. Safe to call between loads. */
	void Empty();

	/**
	 * Move the per-container LocalAssets into the flat AllAssets / ChunkIdToAsset
	 * tables, and stash a copy of LocalChunkMap under DisplayContainerName so
	 * ComputeInclusiveSizes can resolve same-container deps later. LocalAssets
	 * is consumed; LocalChunkMap is copied (the caller still needs it to pass
	 * into ProcessContainerHeader).
	 */
	void RegisterContainerAssets(
		const FString& DisplayContainerName,
		TArray<TSharedPtr<FIoStoreAssetInfo>>&& LocalAssets,
		const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap);

	/**
	 * Walk the container header's PackageIds + StoreEntries, populate each
	 * matched asset's HardDependencies / SoftDependencies, and update
	 * PackageIdToAsset / PackageIdToReferencers.
	 *
	 * LocalChunkMap must be the calling container's own chunkId->asset map (the
	 * one passed to RegisterContainerAssets, or a copy retained for retry).
	 * Looking up via this per-container map (instead of the shared
	 * ChunkIdToAsset) is what prevents the EnumerateChunks publish race.
	 */
	void ProcessContainerHeader(
		const FIoContainerHeader& Header,
		const FString& ContainerName,
		const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap,
		const TSharedPtr<FIoContainerMetaReader>& MetaReader);

	/**
	 * For a container with no readable header: set PackageId on every package-data chunk from the
	 * chunk id (its first 8 bytes are the FPackageId) and register it in PackageIdToAsset. Names
	 * and dependencies stay unavailable. Returns the number of assets assigned.
	 */
	int32 AssignPackageIdsFromChunkIds(const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap, bool bRegisterLookup = true);

	/**
	 * Rebuild PackageIdToAsset deterministically. Container load tasks complete
	 * in non-deterministic order so the natural last-writer-wins .Add inside
	 * ProcessContainerHeader yields a different winner across runs. Sort by
	 * (ContainerName, ChunkId) ascending and rebuild last-wins — the
	 * lexicographically last container (e.g. ".utoc" beats ".o.utoc") becomes
	 * the canonical asset for the packageId, and cross-container dep size
	 * fallback is stable. Also drops duplicate referencer entries, which arise
	 * when several containers list the same package.
	 *
	 * Run once after all container loads finish, before ComputeInclusiveSizes.
	 */
	void Canonicalize();

	/**
	 * Roll up transitive InclusiveSize / InclusiveCompressedSize on every
	 * AllAssets entry. Dep targets are resolved per-container first (via
	 * ContainerChunkMaps[Root->ContainerName]) and fall back to the canonical
	 * PackageIdToAsset only for cross-container deps. Not thread-safe to call
	 * concurrently with loading.
	 */
	void ComputeInclusiveSizes();

	// ------------------------------------------------------------------------
	// Reads come from IAssetGraph, which locks for itself. What is left here is the load-phase
	// mutation the interface deliberately does not offer.
	// ------------------------------------------------------------------------

	// Load-phase mutation, paired with the referencer accessor below: the dep-name resolve pass
	// fills in PackageName on every asset. Takes DataLock for the walk so the caller does not
	// have to, and is on the collection rather than IAssetGraph because that interface is
	// read-only by design.
	void ForEachAssetForResolve(TFunctionRef<void(FIoStoreAssetInfo&)> Visitor);

	// The referencer half of the same pass, and locked for the same reason: these are the exact
	// arrays GetReferencersFor() copies, so writing PackageName into one while a reader copies
	// it is a race on the FString buffer, not a torn read of an int.
	void ForEachReferencerForResolve(TFunctionRef<void(FAssetDependency&)> Visitor);

	// Add one reverse-dependency edge. A load builds these in bulk inside Canonicalize from the
	// per-container maps; this is the single-edge form, which is what a caller constructing a
	// graph without containers needs.
	void AddReferencer(const FPackageId& Referenced, const FAssetDependency& Referencer);

protected:
	// This phase is written by worker tasks, so reads take DataLock. The base class
	// acquires it around every operation; nothing else needs to know.
	FCriticalSection* GetReadLock() const override { return &DataLock; }

	const TArray<TSharedPtr<FIoStoreAssetInfo>>& GetAllAssetsUnlocked() const override { return AllAssets; }
	const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& GetChunkIdToAssetUnlocked() const override { return ChunkIdToAsset; }
	const TMap<FPackageId, TSharedPtr<FIoStoreAssetInfo>>& GetPackageIdToAssetUnlocked() const override { return PackageIdToAsset; }
	const TMap<FPackageId, TArray<FAssetDependency>>& GetPackageIdToReferencersUnlocked() const override { return PackageIdToReferencers; }
	const TMap<FString, TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>>& GetContainerChunkMapsUnlocked() const override { return ContainerChunkMaps; }

private:
	// The view takes these by move when the load finishes; see LoadedAssetView.h for why the
	// loaded phase is a separate type.
	friend class FLoadedAssetView;

	TArray<TSharedPtr<FIoStoreAssetInfo>> AllAssets;
	TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> ChunkIdToAsset;
	TMap<FPackageId, TSharedPtr<FIoStoreAssetInfo>> PackageIdToAsset;
	TMap<FPackageId, TArray<FAssetDependency>> PackageIdToReferencers;
	// Per-container chunkId->asset map, keyed by ContainerName (incl. extension,
	// matching FIoStoreAssetInfo::ContainerName). ComputeInclusiveSizes uses it
	// so each asset's transitive walk resolves dep chunkIds to the variant in
	// its OWN container first — avoids the optional/.o vs primary/.utoc race
	// where the same packageId lives in two containers with slightly different
	// on-disk sizes.
	TMap<FString, TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>> ContainerChunkMaps;
	mutable FCriticalSection DataLock;
};
