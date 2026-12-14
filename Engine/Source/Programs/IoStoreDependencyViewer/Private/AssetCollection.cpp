// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetCollection.h"

#include "IoStoreLoader.h"
#include "IoStoreDependencyViewer.h"
#include "IO/IoContainerMeta.h"
#include "IO/IoStore.h"
#include "Async/ParallelFor.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"

namespace
{
	// Per-container build product of the lock-free phase of ProcessContainerHeader.
	// Drained into the cross-container maps in the merge phase under DataLock.
	struct FContainerHeaderResult
	{
		// (PackageId, AssetPtr) pairs to splice into PackageIdToAsset.
		TArray<TPair<FPackageId, TSharedPtr<FIoStoreAssetInfo>>> PackageIdEntries;

		// Reverse-edges keyed by ImportedPackage so the merge phase does one
		// FindOrAdd per unique target instead of per-edge. The TArray value is the
		// list of edges that point AT this ImportedPackage from this container.
		TMap<FPackageId, TArray<FAssetDependency>> PendingReferencers;
	};

	// Lock-free body of ProcessContainerHeader. Writes per-asset fields directly
	// (safe because the per-container LocalChunkMap hands this container its own
	// assets and no two containers ever touch the same asset). Accumulates the
	// shared-map adds in the returned result for the caller to splice under lock.
	FContainerHeaderResult BuildContainerHeaderResult(
		const FIoContainerHeader& Header,
		const FString& ContainerName,
		const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap,
		const TSharedPtr<FIoContainerMetaReader>& MetaReader)
	{
		FContainerHeaderResult Result;
		Result.PackageIdEntries.Reserve(Header.PackageIds.Num());

		// StoreEntries is an opaque blob: a fixed-size FFilePackageStoreEntry per package, followed by
		// the variable-length data its CArrayViews point into. So the blob is larger than the entry
		// array, but never smaller. Falling short means a truncated container header, and the
		// per-package capacity check below would otherwise stop emitting hard deps part way through
		// without saying so.
		//
		// This cannot detect the opposite skew - a container whose entry is larger than the compiled
		// one leaves the blob oversized, which reads as valid. That case is caught earlier instead:
		// growing FFilePackageStoreEntry bumps EIoContainerHeaderVersion, and ContainerLoadTask
		// refuses a header version above EIoContainerHeaderVersion::Latest rather than striding it.
		const int64 StoreEntryArrayBytes = static_cast<int64>(Header.PackageIds.Num()) * sizeof(FFilePackageStoreEntry);
		if (Header.StoreEntries.Num() < StoreEntryArrayBytes)
		{
			UE_LOGF(LogIoStoreDependencyViewer, Warning,
				"Container %ls: store entry blob is %d bytes but %d packages need at least %lld at %d bytes per entry. Hard dependencies will be incomplete.",
				*ContainerName, Header.StoreEntries.Num(), Header.PackageIds.Num(), StoreEntryArrayBytes, (int32)sizeof(FFilePackageStoreEntry));
		}

		int32 MatchedCount = 0;
		int32 MissedCount = 0;

		for (int32 PackageIndex = 0; PackageIndex < Header.PackageIds.Num(); ++PackageIndex)
		{
			FPackageId PackageId = Header.PackageIds[PackageIndex];

			FIoChunkId PackageChunkId = CreatePackageDataChunkId(PackageId);

			// Per-container lookup — see header comment for the race this prevents.
			TSharedPtr<FIoStoreAssetInfo> LocalAsset = LocalChunkMap.FindRef(PackageChunkId);
			TSharedPtr<FIoStoreAssetInfo>* AssetPtr = LocalAsset.IsValid() ? &LocalAsset : nullptr;
			if (AssetPtr && AssetPtr->IsValid())
			{
				(*AssetPtr)->PackageId = PackageId;

				if (MetaReader.IsValid())
				{
					TUtf8StringBuilder<256> FilenameBuilder;
					FUtf8StringView ResolvedContainerName;
					FUtf8StringView Filename = MetaReader->GetFilename(PackageChunkId, FilenameBuilder, ResolvedContainerName);
					if (!Filename.IsEmpty())
					{
						(*AssetPtr)->FileName = FString(Filename);
						(*AssetPtr)->PackageName = FString(Filename);
					}
					else
					{
						FString PackageIdString = LexToString(PackageId);
						(*AssetPtr)->FileName = PackageIdString;
						(*AssetPtr)->PackageName = PackageIdString;
					}
				}
				else
				{
					FString PackageIdString = LexToString(PackageId);
					(*AssetPtr)->FileName = PackageIdString;
					(*AssetPtr)->PackageName = PackageIdString;
				}

				Result.PackageIdEntries.Emplace(PackageId, *AssetPtr);
				MatchedCount++;

				// Extract hard dependencies (imported packages) from store entries
				const int32 EntrySize = sizeof(FFilePackageStoreEntry);
				if (PackageIndex < INT32_MAX / EntrySize &&
					Header.StoreEntries.Num() >= (PackageIndex + 1) * EntrySize)
				{
					const uint8* EntryPtr = Header.StoreEntries.GetData() + PackageIndex * EntrySize;

					if (!IsAligned(EntryPtr, alignof(FFilePackageStoreEntry)))
					{
						UE_LOGF(LogIoStoreDependencyViewer, Warning,
							"Skipping misaligned FFilePackageStoreEntry at %p (expected %d-byte alignment) for package %ls",
							EntryPtr, (int32)alignof(FFilePackageStoreEntry), *(*AssetPtr)->PackageName);
						continue;
					}

					const FFilePackageStoreEntry* StoreEntry = reinterpret_cast<const FFilePackageStoreEntry*>(EntryPtr);

					// The capacity check above only proves the fixed-size entry itself is inside the
					// blob. ImportedPackages is a self-relative view whose elements live in the
					// variable-length region after the entry array, so its target range needs its own
					// check - otherwise a truncated container header walks off the end of the TArray.
					// Computing Data() is pointer arithmetic only; nothing is dereferenced until the
					// range is known to be in bounds.
					const uint8* const BlobStart = Header.StoreEntries.GetData();
					const uint8* const BlobEnd = BlobStart + Header.StoreEntries.Num();
					const uint8* const ImportsStart = reinterpret_cast<const uint8*>(StoreEntry->ImportedPackages.Data());
					const int64 ImportsBytes = static_cast<int64>(StoreEntry->ImportedPackages.Num()) * sizeof(FPackageId);

					if (ImportsStart < BlobStart || ImportsBytes < 0 || ImportsStart + ImportsBytes > BlobEnd)
					{
						UE_LOGF(LogIoStoreDependencyViewer, Warning,
							"Container %ls: imported-package list for %ls points outside the store entry blob (%d entries). Skipping its hard dependencies.",
							*ContainerName, *(*AssetPtr)->PackageName, StoreEntry->ImportedPackages.Num());
						continue;
					}

					for (const FPackageId& ImportedPackage : StoreEntry->ImportedPackages)
					{
						FAssetDependency HardDep(ImportedPackage, false);
						(*AssetPtr)->HardDependencies.Add(HardDep);

						Result.PendingReferencers.FindOrAdd(ImportedPackage).Emplace(PackageId, false);
					}
				}
			}
			else
			{
				MissedCount++;
			}
		}

		// Extract soft dependencies from soft package references
		if (Header.SoftPackageReferences.bContainsSoftPackageReferences && Header.SoftPackageReferences.PackageIds.Num() > 0)
		{
			const uint8* IndicesData = Header.SoftPackageReferences.PackageIndices.GetData();
			int32 CurrentOffset = 0;

			for (int32 PackageIndex = 0; PackageIndex < Header.PackageIds.Num() && CurrentOffset < Header.SoftPackageReferences.PackageIndices.Num(); ++PackageIndex)
			{
				FPackageId PackageId = Header.PackageIds[PackageIndex];
				FIoChunkId PackageChunkId = CreatePackageDataChunkId(PackageId);

				const int32 HeaderSize = sizeof(uint32) * 2;
				if (CurrentOffset <= Header.SoftPackageReferences.PackageIndices.Num() - HeaderSize)
				{
					uint32 ArrayHeader[2];
					FMemory::Memcpy(ArrayHeader, IndicesData + CurrentOffset, sizeof(uint32) * 2);
					uint32 NumSoftRefs = ArrayHeader[0];
					uint32 OffsetToData = ArrayHeader[1];

					// Per-container lookup, same reason as the hard-deps path above.
					TSharedPtr<FIoStoreAssetInfo> LocalSoftAsset = LocalChunkMap.FindRef(PackageChunkId);
					TSharedPtr<FIoStoreAssetInfo>* AssetPtr = LocalSoftAsset.IsValid() ? &LocalSoftAsset : nullptr;
					if (AssetPtr && AssetPtr->IsValid())
					{
						const int64 RequiredSize = (int64)OffsetToData + (int64)NumSoftRefs * sizeof(uint32);
						if (NumSoftRefs > 0 && RequiredSize >= 0 && CurrentOffset <= Header.SoftPackageReferences.PackageIndices.Num() - RequiredSize)
						{
							for (uint32 i = 0; i < NumSoftRefs; ++i)
							{
								uint32 RefIndex;
								FMemory::Memcpy(&RefIndex, IndicesData + CurrentOffset + OffsetToData + i * sizeof(uint32), sizeof(uint32));

								if (RefIndex < (uint32)Header.SoftPackageReferences.PackageIds.Num())
								{
									FPackageId SoftRefPackageId = Header.SoftPackageReferences.PackageIds[RefIndex];
									FAssetDependency SoftDep(SoftRefPackageId, true);
									(*AssetPtr)->SoftDependencies.Add(SoftDep);

									Result.PendingReferencers.FindOrAdd(SoftRefPackageId).Emplace(PackageId, true);
								}
							}
						}
					}

					CurrentOffset += sizeof(uint32) * 2;
				}
			}
		}

		return Result;
	}
} // namespace

void FAssetCollection::Empty()
{
	FScopeLock Lock(&DataLock);
	AllAssets.Empty();
	ChunkIdToAsset.Empty();
	PackageIdToAsset.Empty();
	PackageIdToReferencers.Empty();
	ContainerChunkMaps.Empty();
}

void FAssetCollection::RegisterContainerAssets(
	const FString& DisplayContainerName,
	TArray<TSharedPtr<FIoStoreAssetInfo>>&& LocalAssets,
	const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap)
{
	FScopeLock Lock(&DataLock);
	AllAssets.Reserve(AllAssets.Num() + LocalAssets.Num());
	ChunkIdToAsset.Reserve(ChunkIdToAsset.Num() + LocalAssets.Num());
	for (TSharedPtr<FIoStoreAssetInfo>& Asset : LocalAssets)
	{
		ChunkIdToAsset.Add(Asset->ChunkId, Asset);
		AllAssets.Add(MoveTemp(Asset));
	}
	// Persist the per-container chunkId map for ComputeInclusiveSizes — key
	// matches Asset->ContainerName (which the loader sets to DisplayContainerName
	// at EnumerateChunks time). Copied so the caller can still pass LocalChunkMap
	// into ProcessContainerHeader.
	ContainerChunkMaps.Add(DisplayContainerName, LocalChunkMap);
}

void FAssetCollection::ProcessContainerHeader(
	const FIoContainerHeader& Header,
	const FString& ContainerName,
	const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap,
	const TSharedPtr<FIoContainerMetaReader>& MetaReader)
{
	// Two-phase. The expensive work (per-asset MetaReader filename lookups,
	// FString allocations, building HardDependencies/SoftDependencies arrays)
	// runs lock-free in BuildContainerHeaderResult — those writes touch only
	// this container's assets, which by the per-container LocalChunkMap
	// invariant no other container touches. The lock is held only for the
	// shared-map splice at the end (PackageIdToAsset / PackageIdToReferencers).
	FContainerHeaderResult Result = BuildContainerHeaderResult(Header, ContainerName, LocalChunkMap, MetaReader);

	FScopeLock Lock(&DataLock);
	PackageIdToAsset.Reserve(PackageIdToAsset.Num() + Result.PackageIdEntries.Num());
	for (TPair<FPackageId, TSharedPtr<FIoStoreAssetInfo>>& Entry : Result.PackageIdEntries)
	{
		PackageIdToAsset.Add(Entry.Key, MoveTemp(Entry.Value));
	}
	for (TPair<FPackageId, TArray<FAssetDependency>>& Entry : Result.PendingReferencers)
	{
		TArray<FAssetDependency>& Existing = PackageIdToReferencers.FindOrAdd(Entry.Key);
		Existing.Append(MoveTemp(Entry.Value));
	}
}

int32 FAssetCollection::AssignPackageIdsFromChunkIds(const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& LocalChunkMap, bool bRegisterLookup)
{
	FScopeLock Lock(&DataLock);
	int32 NumAssigned = 0;
	for (const TPair<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& Pair : LocalChunkMap)
	{
		if (Pair.Key.GetChunkType() != EIoChunkType::ExportBundleData || !Pair.Value.IsValid() || Pair.Value->PackageId.IsValid())
		{
			continue;
		}
		uint64 PackageIdValue = 0;
		FMemory::Memcpy(&PackageIdValue, Pair.Key.GetData(), sizeof(PackageIdValue));
		const FPackageId PackageId = FPackageId::FromValue(PackageIdValue);
		// Optional segments share the package id prefix but are not the package itself.
		if (Pair.Key != CreatePackageDataChunkId(PackageId))
		{
			continue;
		}
		Pair.Value->PackageId = PackageId;
		Pair.Value->bPackageIdFromChunkId = true;
		const FString PackageIdString = LexToString(PackageId);
		Pair.Value->PackageName = PackageIdString;
		if (bRegisterLookup && !PackageIdToAsset.Contains(PackageId))
		{
			PackageIdToAsset.Add(PackageId, Pair.Value);
		}
		++NumAssigned;
	}
	return NumAssigned;
}

void FAssetCollection::Canonicalize()
{
	// Mutating methods take DataLock (class contract). This one rebuilds ChunkIdToAsset and
	// compacts PackageIdToReferencers in place, and the GUI reads both through locked
	// accessors while a load is still in flight, so without this those readers would be
	// unprotected against the Empty()/Reserve()/Add() churn below.
	FScopeLock Lock(&DataLock);

	// Container load tasks complete in non-deterministic order (especially in
	// partial-download mode where header fetches vary by network latency), so
	// the natural last-writer-wins .Add inside ProcessContainerHeader yielded
	// a different winner across runs. Sort AllAssets in place by
	// (HasValidPackageId, ContainerName, ChunkId) ascending. Downstream:
	//  - PackageIdToAsset rebuild — lexicographically last container wins for a
	//    shared packageId (e.g. ".utoc" beats ".o.utoc").
	//  - ExportDepsToJsonSync — its assets map is keyed by ChunkId, and the
	//    same ChunkId can appear in multiple containers (e.g. rich entry in
	//    .uondemandtoc with a valid PackageId+deps, raw-payload twin in .o.utoc
	//    with PackageId=0). Sorting invalid-PackageId entries FIRST guarantees
	//    the rich entry is the lex-last writer and wins the map slot — without
	//    this, runs would deterministically drop dep edges for any chunkId
	//    whose raw-payload container sorts after its rich one.
	//  - ExportAssetsToJsonSync — JSON output is byte-stable across runs.
	//  - .utoc / .uondemandtoc twins — LOAD-BEARING, do not reorder without reading this.
	//    Both variants of a twinned container are loaded and share every ChunkId, so this
	//    sort decides which one wins every ChunkId- and PackageId-keyed collapse.
	//    ".uondemandtoc" < ".utoc" ('o' < 't'), so the .utoc entry is the lex-last writer
	//    and wins — which is required, because its directory index is the only source of
	//    file names for those chunks (the .uondemandtoc carries none). Reversing this
	//    sends ~26% of a real build back to exporting as Chunk_<hex>, silently.
	//    Pinned by RunVariantResolveTest in TestAssetCollectionUnit.cpp.
	// Invalid shared_ptr entries sort to the end (treated as greater than valid).
	// ChunkId comparison uses FIoChunkId::operator< (memcmp-based, no allocation).
	AllAssets.Sort([](const TSharedPtr<FIoStoreAssetInfo>& A, const TSharedPtr<FIoStoreAssetInfo>& B)
	{
		if (!A.IsValid()) return false;
		if (!B.IsValid()) return true;
		// A chunk-id-derived id sorts with the invalid ones so a header-backed twin always wins the collapse.
		const bool AHasPkg = A->PackageId.IsValid() && !A->bPackageIdFromChunkId;
		const bool BHasPkg = B->PackageId.IsValid() && !B->bPackageIdFromChunkId;
		if (AHasPkg != BHasPkg) return !AHasPkg;
		if (A->ContainerName != B->ContainerName) return A->ContainerName < B->ContainerName;
		return A->ChunkId < B->ChunkId;
	});
	PackageIdToAsset.Empty();
	PackageIdToAsset.Reserve(AllAssets.Num());
	// ChunkIdToAsset was filled in container-load order; rebuild it last-wins in the same sorted
	// order so a chunk in several containers resolves to the same entry the flat deps export writes.
	ChunkIdToAsset.Empty();
	ChunkIdToAsset.Reserve(AllAssets.Num());
	for (const TSharedPtr<FIoStoreAssetInfo>& Asset : AllAssets)
	{
		if (!Asset.IsValid())
		{
			continue;
		}
		ChunkIdToAsset.Add(Asset->ChunkId, Asset);
		if (Asset->PackageId.IsValid())
		{
			PackageIdToAsset.Add(Asset->PackageId, Asset);
		}
	}

	// Every container that lists a package (a .utoc and its .uondemandtoc twin, a .o.utoc)
	// contributes the same referencer edges from its header, so keep the first of each.
	TSet<TPair<FPackageId, bool>> SeenReferencers;
	for (TPair<FPackageId, TArray<FAssetDependency>>& Entry : PackageIdToReferencers)
	{
		SeenReferencers.Reset();
		Entry.Value.RemoveAll([&SeenReferencers](const FAssetDependency& Referencer)
		{
			bool bAlreadySeen = false;
			SeenReferencers.Add(TPair<FPackageId, bool>(Referencer.PackageId, Referencer.bIsSoftReference), &bAlreadySeen);
			return bAlreadySeen;
		});
	}
}

void FAssetCollection::ComputeInclusiveSizes()
{
	const int32 NumAssets = AllAssets.Num();

	ParallelFor(NumAssets, [this](int32 AssetIdx)
	{
		const TSharedPtr<FIoStoreAssetInfo>& Root = AllAssets[AssetIdx];
		if (!Root.IsValid())
		{
			return;
		}

		// Default to exclusive size — covers chunks with no package metadata
		// (no PackageId so they can't appear in PackageIdToAsset) and assets
		// with no hard deps.
		uint64 InclusiveSize = Root->Size;
		uint64 InclusiveCompressed = Root->CompressedSize;

		if (Root->PackageId.IsValid() && Root->HardDependencies.Num() > 0)
		{
			// Per-iteration scratch — ParallelFor invokes the body on worker
			// threads, so each call gets its own stack frame and these never
			// race. Cheaper than thread-local storage and matches the prior
			// per-source semantics exactly.
			TSet<FPackageId> Visited;
			TArray<TSharedPtr<FIoStoreAssetInfo>> Stack;

			// Same-container lookup avoids the .o vs .utoc size mismatch. Captured
			// once per Root — ContainerChunkMaps is immutable after load completes.
			const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>* RootLocalMap =
				ContainerChunkMaps.Find(Root->ContainerName);

			Visited.Add(Root->PackageId);
			Stack.Add(Root);

			while (Stack.Num() > 0)
			{
				const TSharedPtr<FIoStoreAssetInfo> Current = Stack.Pop(EAllowShrinking::No);
				for (const FAssetDependency& Dep : Current->HardDependencies)
				{
					if (!Dep.PackageId.IsValid())
					{
						continue;
					}
					bool bAlready = false;
					Visited.Add(Dep.PackageId, &bAlready);
					if (bAlready)
					{
						continue;
					}

					// Prefer the dep variant from Root's own container so size attribution
					// is stable regardless of which container won the shared PackageIdToAsset.
					TSharedPtr<FIoStoreAssetInfo> DepAsset;
					if (RootLocalMap)
					{
						const FIoChunkId DepChunkId = CreatePackageDataChunkId(Dep.PackageId);
						if (const TSharedPtr<FIoStoreAssetInfo>* Local = RootLocalMap->Find(DepChunkId); Local && Local->IsValid())
						{
							DepAsset = *Local;
						}
					}
					if (!DepAsset.IsValid())
					{
						if (const TSharedPtr<FIoStoreAssetInfo>* Global = PackageIdToAsset.Find(Dep.PackageId); Global && Global->IsValid())
						{
							DepAsset = *Global;
						}
					}
					if (DepAsset.IsValid())
					{
						InclusiveSize += DepAsset->Size;
						InclusiveCompressed += DepAsset->CompressedSize;
						Stack.Add(MoveTemp(DepAsset));
					}
				}
			}
		}

		Root->InclusiveSize = InclusiveSize;
		Root->InclusiveCompressedSize = InclusiveCompressed;
	});
}

void FAssetCollection::AddReferencer(const FPackageId& Referenced, const FAssetDependency& Referencer)
{
	FScopeLock Lock(&DataLock);
	PackageIdToReferencers.FindOrAdd(Referenced).Add(Referencer);
}

void FAssetCollection::ForEachReferencerForResolve(TFunctionRef<void(FAssetDependency&)> Visitor)
{
	FScopeLock Lock(&DataLock);
	for (TPair<FPackageId, TArray<FAssetDependency>>& Pair : PackageIdToReferencers)
	{
		for (FAssetDependency& Referencer : Pair.Value)
		{
			Visitor(Referencer);
		}
	}
}

void FAssetCollection::ForEachAssetForResolve(TFunctionRef<void(FIoStoreAssetInfo&)> Visitor)
{
	FScopeLock Lock(&DataLock);
	for (const TSharedPtr<FIoStoreAssetInfo>& Asset : AllAssets)
	{
		if (Asset.IsValid())
		{
			Visitor(*Asset);
		}
	}
}
