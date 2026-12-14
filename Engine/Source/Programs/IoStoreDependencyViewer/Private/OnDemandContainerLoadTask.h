// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetCollection.h"
#include "ContainerLoadTask.h"
#include "IoStoreDependencyViewer.h"
#include "IoStoreLoader.h"
#include "IoStoreReaderZenBuild.h"

#include "CoreMinimal.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "IO/IoChunkId.h"
#include "IO/IoContainerHeader.h"
#include "IO/IoContainerId.h"
#include "IO/IoContainerMeta.h"
#include "IO/IoDispatcher.h"
#include "Misc/AES.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"
#include "Serialization/LargeMemoryReader.h"

/**
 * Per-container load task for the on-demand TOC (.uondemandtoc) path.
 *
 * Unlike FContainerLoadTask (.utoc path), this one does not own an
 * IoStoreReaderAdapter or run on the parallel task pool. V1 and V2 on-demand
 * TOCs are loaded sequentially within their own outer task, and the
 * per-container view (ChunkIds / ChunkEntries / TagSets / ContainerHeaderChunk)
 * is already fully resolved by the V1/V2 reader before this task runs.
 *
 * The class encapsulates the per-container state (DisplayContainerName,
 * LocalAssets, LocalChunkMap) and the work that operates on it. A single
 * templated `LoadFromView` is the entry point — kept inline so V1 and V2
 * ContainerView shapes both instantiate.
 */
class FOnDemandContainerLoadTask
{
public:
	FOnDemandContainerLoadTask(
		FString InContainerName,
		FString InDirectoryPath,
		const TMap<FGuid, FAES::FAESKey>& InEncryptionKeys,
		const FContainerLoadCloudContext& InCloudContext);

	/**
	 * Build per-container assets from the on-demand container view, register
	 * them with the collection, capture TagSets, then read the container
	 * header (either the embedded one in the view or a sibling-zen fetch in
	 * partial-download mode) and feed it through
	 * FAssetCollection::ProcessContainerHeader. Tags resolve from there, after
	 * the header read -- they are indexed against it, not against the chunks.
	 *
	 * @return false only when the view is internally inconsistent (ChunkIds and ChunkEntries
	 *         disagree) and no asset was registered from it, so the caller can count the
	 *         container. Returning void meant that container was logged and then silently absent
	 *         from the load stats. An unreadable header, and the unresolved tag sets that follow
	 *         from it, still return true: the chunks loaded, so that is a degraded view of a
	 *         container that loaded rather than a failure, and the warning it logs is the record.
	 */
	template<typename ContainerViewT>
	bool LoadFromView(
		const ContainerViewT& ContainerView,
		FAssetCollection& Assets,
		const TSharedPtr<FIoContainerMetaReader>& MetaReader);

	const FString& GetContainerName() const { return ContainerName; }

private:
	// Fetch the container header chunk from a sibling .utoc via zen.exe when
	// the on-demand TOC view didn't carry an embedded ContainerHeaderChunk.
	// Returns an empty buffer if the fetch failed or partial downloads aren't
	// configured.
	FIoBuffer FetchHeaderViaSiblingZen(const FIoChunkId& ContainerHeaderChunkId) const;

	// Deserialize the container header buffer and call
	// FAssetCollection::ProcessContainerHeader on success.
	void DeserializeAndProcessHeader(
		const FIoBuffer& ContainerHeaderData,
		FAssetCollection& Assets,
		const TSharedPtr<FIoContainerMetaReader>& MetaReader);

	// Apply PendingTagSets to their assets, mapping each package index through
	// ContainerHeader.PackageIds -> CreatePackageDataChunkId -> LocalChunkMap.
	// Requires a deserialized header, so it runs from DeserializeAndProcessHeader.
	void ResolveTagSets(const FIoContainerHeader& ContainerHeader);

	FString ContainerName;          // bare base ("pakchunk100iad-WindowsClient")
	FString DisplayContainerName;   // with extension ("pakchunk100iad-WindowsClient.uondemandtoc")
	FString DirectoryPath;
	TMap<FGuid, FAES::FAESKey> EncryptionKeys;
	FContainerLoadCloudContext CloudContext;

	// Per-container assets built in LoadFromView and consumed by
	// RegisterContainerAssets / DeserializeAndProcessHeader.
	TArray<TSharedPtr<FIoStoreAssetInfo>> LocalAssets;
	TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> LocalChunkMap;

	// Tag name -> package indices, captured in LoadFromView and resolved against
	// the container header in ResolveTagSets.
	TArray<TPair<FString, TArray<uint32>>> PendingTagSets;
};

template<typename ContainerViewT>
bool FOnDemandContainerLoadTask::LoadFromView(
	const ContainerViewT& ContainerView,
	FAssetCollection& Assets,
	const TSharedPtr<FIoContainerMetaReader>& MetaReader)
{
	if (ContainerView.ChunkIds.Num() != ContainerView.ChunkEntries.Num())
	{
		UE_LOGF(LogIoStoreDependencyViewer, Error, "  Container %ls has mismatched ChunkIds (%d) and ChunkEntries (%d) counts",
			*ContainerName, ContainerView.ChunkIds.Num(), ContainerView.ChunkEntries.Num());
		return false;
	}

	// Build the per-container asset list off-lock, then publish in one batch
	// (same rationale as the .utoc path: avoids ChunkCount global-lock round
	// trips per container). MetaReader lookups are read-only on a TSharedPtr
	// that's stable post-load, so safe to call without the lock held.
	const int32 NumChunks = ContainerView.ChunkIds.Num();
	LocalAssets.Reserve(NumChunks);

	for (int32 Idx = 0; Idx < NumChunks; ++Idx)
	{
		const FIoChunkId& ChunkId = ContainerView.ChunkIds[Idx];
		const auto& ChunkEntry = ContainerView.ChunkEntries[Idx];

		TSharedPtr<FIoStoreAssetInfo> Asset = MakeShared<FIoStoreAssetInfo>();
		Asset->ChunkId = ChunkId;
		Asset->ContainerName = DisplayContainerName;
		Asset->Size = ChunkEntry.RawSize;
		Asset->CompressedSize = ChunkEntry.EncodedSize;
		Asset->bIsCompressed = (ChunkEntry.RawSize != ChunkEntry.EncodedSize);

		if (MetaReader.IsValid())
		{
			TUtf8StringBuilder<256> FilenameBuilder;
			FUtf8StringView ResolvedContainerName;
			FUtf8StringView Filename = MetaReader->GetFilename(ChunkId, FilenameBuilder, ResolvedContainerName);
			if (!Filename.IsEmpty())
			{
				Asset->FileName = FString(Filename);
			}
		}

		if (Asset->FileName.IsEmpty())
		{
			Asset->FileName = FString::Printf(TEXT("Chunk_%s"), *LexToString(ChunkId));
		}

		LocalAssets.Add(MoveTemp(Asset));
	}

	// TagSets carry container-local tags (e.g. "BR_CORE", "STW") whose Offset/Count slice
	// into TagSetIndices. Each value there indexes FIoContainerHeader::PackageIds, not this
	// container's chunk array -- that is the space the writer resolves them in
	// (Upload.cpp CreateTagSets) and the space the runtime reads them back in
	// (OnDemandIoStore.cpp). Deferred to ResolveTagSets; the header is not deserialized yet.
	const uint32 NumTagSetIndices = static_cast<uint32>(ContainerView.TagSetIndices.Num());
	PendingTagSets.Reserve(ContainerView.TagSets.Num());
	for (const auto& TagSet : ContainerView.TagSets)
	{
		FUtf8StringView TagView = ContainerView.Header.GetString(TagSet.Tag);
		if (TagView.IsEmpty())
		{
			continue;
		}
		// Bounds check before any uint32 add to avoid an Offset+Count wrap producing a
		// false-pass EndIdx <= Num. Data is engine-generated and effectively trusted,
		// but cheap defense against future malformed TOCs.
		if (TagSet.Offset > NumTagSetIndices || TagSet.Count > NumTagSetIndices - TagSet.Offset)
		{
			continue;
		}
		TArray<uint32> PackageIndices;
		PackageIndices.Append(ContainerView.TagSetIndices.GetData() + TagSet.Offset, static_cast<int32>(TagSet.Count));
		PendingTagSets.Emplace(FString(TagView), MoveTemp(PackageIndices));
	}

	// Per-container chunkId map for FAssetCollection::ProcessContainerHeader.
	LocalChunkMap.Reserve(LocalAssets.Num());
	for (const TSharedPtr<FIoStoreAssetInfo>& Asset : LocalAssets)
	{
		LocalChunkMap.Add(Asset->ChunkId, Asset);
	}

	Assets.RegisterContainerAssets(DisplayContainerName, MoveTemp(LocalAssets), LocalChunkMap);

	FIoBuffer ContainerHeaderData;
	if (ContainerView.ContainerHeaderChunk.GetSize() > 0)
	{
		ContainerHeaderData = ContainerView.ContainerHeaderChunk;
	}
	else
	{
		const FIoChunkId ContainerHeaderChunkId = CreateIoChunkId(ContainerView.Header.ContainerId().Value(), 0, EIoChunkType::ContainerHeader);
		ContainerHeaderData = FetchHeaderViaSiblingZen(ContainerHeaderChunkId);
	}

	if (ContainerHeaderData.GetSize() > 0)
	{
		DeserializeAndProcessHeader(ContainerHeaderData, Assets, MetaReader);
	}
	else
	{
		UE_LOGF(LogIoStoreDependencyViewer, Warning, "    %ls: No container header data available. Dependency data will be missing.", *ContainerName);
		Assets.AssignPackageIdsFromChunkIds(LocalChunkMap);
	}

	// ResolveTagSets clears PendingTagSets, so anything left means it never ran -- covers
	// every way the header read can fail, not just the missing-buffer case above.
	if (!PendingTagSets.IsEmpty())
	{
		UE_LOGF(LogIoStoreDependencyViewer, Warning,
			"    %ls: %d tag set(s) unresolved because the container header was unavailable or unreadable; tags are absent from this view, not from the build.",
			*ContainerName, PendingTagSets.Num());
	}

	// Unresolved tag sets are a degraded view, not a failed load -- the chunks still came through,
	// so this stays a success and the warning above is the record.
	return true;
}
