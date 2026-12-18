// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ZenShaderLibraryInput.h"

#include "ZenShaderLibrary.h"
#include "ZenShaderLibraryInputInternal.h"

#include "HAL/CriticalSection.h"
#include "IO/IoBuffer.h"
#include "Memory/SharedBuffer.h"
#include "Misc/ScopeLock.h"
#include "Serialization/CompactBinaryWriter.h"
#include "ShaderLibrary/ShaderLibraryInput.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "ZenStoreHttpClient.h"

namespace
{
class FZenShaderLibraryInput final : public IShaderLibraryInput
{
public:
	FZenShaderLibraryInput(FShaderLibraryMetadataState&& InState, uint32 InResourceHeaderSize,
		UE::FZenStoreHttpClient& InClient, TSharedPtr<UE::FZenStoreHttpClient> InOwnedClient)
		: State(MoveTemp(InState))
		, ResourceHeaderSize(InResourceHeaderSize)
		, Client(&InClient)
		, OwnedClient(MoveTemp(InOwnedClient))
	{
	}

	virtual const FSerializedShaderArchive& GetMetadata() const override { return State.Metadata; }

	virtual FShaderLibraryPlatformHash GetShaderPlatformHash(int32 ShaderIndex) const override
	{
		return State.PlatformHashes.IsValidIndex(ShaderIndex) ? State.PlatformHashes[ShaderIndex] : FShaderLibraryPlatformHash();
	}

	virtual bool ReadShaderCode(TConstArrayView<int32> ShaderIndices,
		TArray<FSharedBuffer>& OutCode, FString& OutError) override
	{
		OutCode.Reset();
		OutCode.SetNum(ShaderIndices.Num());
		OutError.Reset();
		if (ShaderIndices.IsEmpty()) { return true; }
		const TArray<FShaderLibraryResourceDescriptor>& Selected = State.SelectedResources;
		if (Selected.Num() != State.Metadata.GetNumShaders())
		{
			OutError = TEXT("Zen shader metadata has no complete selected-resource table");
			return false;
		}
		TArray<FIoHash> UniqueHashes;
		TSet<FIoHash> SeenHashes;
		UniqueHashes.Reserve(ShaderIndices.Num());
		SeenHashes.Reserve(ShaderIndices.Num());
		for (int32 Index : ShaderIndices)
		{
			if (!Selected.IsValidIndex(Index))
			{
				OutError = TEXT("Zen shader index outside selected view");
				return false;
			}
			const FIoHash& Hash = Selected[Index].RawHash;
			bool bAlreadySeen;
			SeenHashes.Add(Hash, &bAlreadySeen);
			if (!bAlreadySeen)
			{
				UniqueHashes.Add(Hash);
			}
		}

		TMap<FIoHash, FSharedBuffer> Resources;
		Resources.Reserve(UniqueHashes.Num());
		// Keep a small window of blocking batch reads in flight. Join the entire window,
		// including failures, after request cleanup and before reusing callback state.
		constexpr int32 MaxBatchResources = 64;
		constexpr int32 MaxConcurrentBatches = 4;
		constexpr int32 MaxWindowResources = MaxBatchResources * MaxConcurrentBatches;
		FCriticalSection ResultsLock;
		bool bReadError = false;
		for (int32 WindowFirst = 0; WindowFirst < UniqueHashes.Num(); WindowFirst += MaxWindowResources)
		{
			const int32 WindowCount = FMath::Min(MaxWindowResources, UniqueHashes.Num() - WindowFirst);
			TArray<UE::Tasks::FTask, TInlineAllocator<MaxConcurrentBatches>> Batches;
			for (int32 First = WindowFirst; First < WindowFirst + WindowCount; First += MaxBatchResources)
			{
				const int32 Count = FMath::Min(MaxBatchResources, WindowFirst + WindowCount - First);
				Batches.Add(UE::Tasks::Launch(TEXT("ReadShaderCode"), [&, First, Count]()
				{
					Client->ReadChunks(MakeArrayView(UniqueHashes).Mid(First, Count),
					[&](const FIoHash& Hash, TIoStatusOr<FIoBuffer> Result)
					{
						FScopeLock Lock(&ResultsLock);
						if (!Result.IsOk())
						{
							bReadError = true;
							OutError = FString::Printf(TEXT("Cannot read selected Zen shader resource %ls"), *LexToString(Hash));
							return;
						}
						FIoBuffer Body = Result.ConsumeValueOrDie();
						if (Body.DataSize() < ResourceHeaderSize)
						{
							bReadError = true;
							OutError = FString::Printf(TEXT("Selected Zen shader resource %ls has invalid bytes"), *LexToString(Hash));
							return;
						}
						const uint64 BodySize = Body.DataSize();
						TIoStatusOr<uint8*> Data = Body.Release();
						if (!Data.IsOk())
						{
							bReadError = true;
							OutError = TEXT("Selected Zen shader resource is not owned");
							return;
						}
						Resources.Add(Hash, FSharedBuffer::TakeOwnership(Data.ConsumeValueOrDie(), BodySize,
							[](void* Ptr) { FMemory::Free(Ptr); }));
					});
				}));
			}
			UE::Tasks::Wait(Batches);
			if (bReadError)
			{
				break;
			}
		}
		for (int32 RequestIndex = 0; RequestIndex < ShaderIndices.Num(); ++RequestIndex)
		{
			const FShaderLibraryResourceDescriptor& Descriptor = Selected[ShaderIndices[RequestIndex]];
			const FSharedBuffer* Resource = Resources.Find(Descriptor.RawHash);
			if (!Resource)
			{
				// A failed window can leave unread requests; retain all successful reads.
				check(bReadError);
				continue;
			}
			if (Resource->GetSize() != static_cast<uint64>(ResourceHeaderSize) + Descriptor.CompressedSize)
			{
				OutError = TEXT("Selected Zen shader resource size disagrees with its descriptor");
				bReadError = true;
				continue;
			}
			OutCode[RequestIndex] = FSharedBuffer::MakeView(
				static_cast<const uint8*>(Resource->GetData()) + ResourceHeaderSize,
				Descriptor.CompressedSize, *Resource);
		}
		return !bReadError;
	}

private:
	FShaderLibraryMetadataState State;
	uint32 ResourceHeaderSize = 0;
	UE::FZenStoreHttpClient* Client = nullptr;
	TSharedPtr<UE::FZenStoreHttpClient> OwnedClient;
};

bool PrepareSelectedInputs(FCbObject&& LoadedOplog, UE::FZenStoreHttpClient& Client,
	TSharedPtr<UE::FZenStoreHttpClient> OwnedClient,
	TArray<TPair<FString, TUniquePtr<IShaderLibraryInput>>>& OutOrdered, FString& OutError)
{
	OutOrdered.Reset();
	OutError.Reset();
	// The package libraries of a project publish their pieces of a Stage under the Stage's name.
	struct FStage
	{
		FString Name;
		uint32 ResourceHeaderSize = 0;
		bool bGlobal = false;
		TArray<FShaderLibraryStageMetadata> Pieces;
	};
	TArray<FStage> Stages;
	TMap<FString, int32> StageByName;
	// What a shader is in a Stage comes from every package library of its format: a library records its own packages' use.
	TMap<FName, TMap<FShaderHash, FShaderLibraryCombinedShader>> CombinedByFormat;
	// A successful empty native GetOplog response may omit "entries".
	FCbFieldView EntriesField = LoadedOplog["entries"];
	if (EntriesField && !EntriesField.IsArray())
	{
		OutError = TEXT("Selected Zen oplog has a non-array entries field");
		return false;
	}
	TArray<FZenShaderLibraryOpSelection> LibraryOps;
	if (!SelectZenShaderLibraryOps(EntriesField, LibraryOps, OutError))
	{
		return false;
	}
	// The metadata is read a batch at a time and consumed in the order of the ops, which is the order of the Stages.
	constexpr int32 BatchSize = 64;
	TMap<FIoHash, FIoBuffer> Batch;
	for (int32 OpIndex = 0; OpIndex < LibraryOps.Num(); ++OpIndex)
	{
		if (OpIndex % BatchSize == 0)
		{
			Batch.Reset();
			TArray<FIoHash> Hashes;
			for (const FZenShaderLibraryOpSelection& Op : MakeArrayView(LibraryOps).Mid(OpIndex, BatchSize))
			{
				Hashes.AddUnique(Op.MetadataHash);
			}
			Client.ReadChunks(Hashes, [&Batch](const FIoHash& RawHash, TIoStatusOr<FIoBuffer> Result)
				{
					if (Result.IsOk())
					{
						Batch.Add(RawHash, Result.ConsumeValueOrDie());
					}
				});
		}
		const FZenShaderLibraryOpSelection& Op = LibraryOps[OpIndex];
		const FString& Key = Op.Key;
		const FIoBuffer* RawMetadata = Batch.Find(Op.MetadataHash);
		// The cook publishes a library again when its metadata fails these checks: CheckPublishedShaderLibraryMetadata.
		if (!RawMetadata)
		{
			OutError = FString::Printf(TEXT("Cannot read ShaderLibrary metadata for %ls"), *Key);
			return false;
		}
		if (FIoHash::HashBuffer(RawMetadata->GetView()) != Op.MetadataHash)
		{
			OutError = FString::Printf(TEXT("ShaderLibrary metadata hash mismatch for %ls"), *Key);
			return false;
		}
		FZenShaderLibraryOutput Metadata;
		if (!LoadZenShaderLibraryMetadata(RawMetadata->GetView(), Metadata, OutError))
		{
			return false;
		}
		if (!Key.Equals(MakeZenShaderLibraryOpKey(Metadata.LibraryName, Metadata.FormatName), ESearchCase::IgnoreCase)
			|| Op.bGlobal != (Metadata.LibraryName == TEXT("Global")))
		{
			OutError = FString::Printf(TEXT("ShaderLibrary metadata identity mismatch for %ls"), *Key);
			return false;
		}
		for (FShaderLibraryStageMetadata& Stage : Metadata.StageViews)
		{
			if (Stage.Name.IsEmpty())
			{
				OutError = FString::Printf(TEXT("ShaderLibrary op %ls has an unnamed Stage view"), *Key);
				return false;
			}
			const int32* Known = StageByName.Find(Stage.Name);
			if (!Known)
			{
				Known = &StageByName.Add(Stage.Name, Stages.AddDefaulted());
				Stages[*Known].Name = Stage.Name;
				Stages[*Known].ResourceHeaderSize = Metadata.ResourceHeaderSize;
				Stages[*Known].bGlobal = Op.bGlobal;
			}
			FStage& Listed = Stages[*Known];
			if (Listed.bGlobal != Op.bGlobal || (Op.bGlobal && !Listed.Pieces.IsEmpty()))
			{
				OutError = FString::Printf(TEXT("ShaderLibrary op %ls publishes Stage %ls, which is not its own"), *Key, *Stage.Name);
				return false;
			}
			if (Listed.ResourceHeaderSize != Metadata.ResourceHeaderSize)
			{
				OutError = FString::Printf(TEXT("ShaderLibrary op %ls disagrees with another library on the resource header size"), *Key);
				return false;
			}
			Listed.Pieces.Add(MoveTemp(Stage));
		}
		if (!Op.bGlobal)
		{
			const FShaderLibraryMetadataState* Reusable = &Metadata.Reusable;
			CombineShaderLibraryPieces(MakeArrayView(&Reusable, 1), CombinedByFormat.FindOrAdd(Metadata.FormatName));
		}
	}
	for (FStage& Stage : Stages)
	{
		if (Stage.bGlobal)
		{
			OutOrdered.Emplace(Stage.Name, MakeUnique<FZenShaderLibraryInput>(
				MoveTemp(Stage.Pieces[0].State), Stage.ResourceHeaderSize, Client, OwnedClient));
			continue;
		}
		TArray<const FShaderLibraryStageMetadata*> Pieces;
		for (const FShaderLibraryStageMetadata& Piece : Stage.Pieces)
		{
			Pieces.Add(&Piece);
		}
		const TMap<FShaderHash, FShaderLibraryCombinedShader>* CombinedShaders = CombinedByFormat.Find(Stage.Pieces[0].FormatName);
		if (!CombinedShaders)
		{
			OutError = FString::Printf(TEXT("Stage %ls is of a format that none of the package libraries is of"), *Stage.Name);
			return false;
		}
		FShaderLibraryStageMetadata Merged;
		if (!MergeShaderLibraryStage(Pieces, *CombinedShaders, Merged, OutError))
		{
			OutError = FString::Printf(TEXT("Cannot merge the pieces of Stage %ls: %ls"), *Stage.Name, *OutError);
			return false;
		}
		Stage.Pieces.Empty();
		OutOrdered.Emplace(Stage.Name, MakeUnique<FZenShaderLibraryInput>(MoveTemp(Merged.State), Stage.ResourceHeaderSize, Client, OwnedClient));
	}
	return true;
}
}

/**
 * The fields of an op that SelectZenShaderLibraryOps reads. A live op keeps at least one of them besides its key, which
 * is what tells it from a retired one.
 */
static constexpr FStringView ShaderLibraryOpSelectionFields = TEXTVIEW("key,type,version,library,format,metadata,keys,build");

static bool IsRetiredShaderLibraryOp(FCbObjectView Op)
{
	// Only a key-only op retires a library or an index. Any other is live and has to be understood.
	int32 FieldCount = 0;
	for (FCbFieldView Field : Op) { ++FieldCount; }
	return FieldCount == 1;
}

/** SelectZenShaderLibraryOps without its promise about OutOps after a failure. */
static bool SelectShaderLibraryOps(FCbFieldView Entries, TArray<FZenShaderLibraryOpSelection>& OutOps, FString& OutError)
{
	TSet<FString> ListedKeys;
	TSet<FString> IndexedFormats;
	for (FCbFieldView EntryField : Entries.AsArrayView())
	{
		FCbObjectView EntryView = EntryField.AsObjectView();
		const FString Key(EntryView["key"].AsString());
		if (!Key.StartsWith(TEXT("ShaderLibraryIndex-"), ESearchCase::IgnoreCase) || IsRetiredShaderLibraryOp(EntryView))
		{
			continue;
		}
		const FString Format(EntryView["format"].AsString());
		if (!EntryView["type"].AsString().Equals(ZenShaderLibraryIndexOpType) || EntryView["version"].AsUInt32() != ZenShaderLibraryIndexOpVersion
			|| !EntryView["keys"].IsArray() || Format.IsEmpty())
		{
			OutError = FString::Printf(TEXT("Incompatible ShaderLibraryIndex op %ls"), *Key);
			return false;
		}
		if (EntryView["build"]["inputs"].AsHash().IsZero())
		{
			OutError = FString::Printf(TEXT("The shader libraries of the selected cook were not completely published (%ls)"), *Key);
			return false;
		}
		IndexedFormats.Add(Format);
		for (FCbFieldView ListedKey : EntryView["keys"])
		{
			ListedKeys.Add(FString(ListedKey.AsString()));
		}
	}
	TSet<FString> LiveListedKeys;
	for (FCbFieldView EntryField : Entries.AsArrayView())
	{
		FCbObjectView EntryView = EntryField.AsObjectView();
		FString Key(EntryView["key"].AsString());
		if (!Key.StartsWith(TEXT("ShaderLibrary-"), ESearchCase::IgnoreCase) || IsRetiredShaderLibraryOp(EntryView))
		{
			continue;
		}
		const bool bGlobal = EntryView["library"].AsString().Equals(UTF8TEXTVIEW("Global"));
		if (!bGlobal)
		{
			if (ListedKeys.Contains(Key))
			{
				LiveListedKeys.Add(Key);
			}
			else if (IndexedFormats.Contains(FString(EntryView["format"].AsString())))
			{
				continue; // Left over from an earlier publication: not judged, and its metadata is not read.
			}
			else
			{
				OutError = FString::Printf(TEXT("ShaderLibrary op %ls is of a format without a shader library index"), *Key);
				return false;
			}
		}
		if (!EntryView["type"].AsString().Equals(UTF8TEXTVIEW("ShaderLibrary")) || EntryView["version"].AsUInt32() != 1)
		{
			OutError = FString::Printf(TEXT("Incompatible ShaderLibrary op %ls"), *Key);
			return false;
		}
		const FIoHash MetadataHash = EntryView["metadata"].AsAttachment();
		if (MetadataHash.IsZero())
		{
			OutError = FString::Printf(TEXT("ShaderLibrary op %ls has no metadata attachment"), *Key);
			return false;
		}
		OutOps.Add({ MoveTemp(Key), MetadataHash, bGlobal });
	}
	// An index with inputs was published after every library it lists.
	for (const FString& ListedKey : ListedKeys)
	{
		if (!LiveListedKeys.Contains(ListedKey))
		{
			OutError = FString::Printf(TEXT("The shader library index of the selected cook lists ShaderLibrary op %ls, which the cook does not have"), *ListedKey);
			return false;
		}
	}
	return true;
}

bool SelectZenShaderLibraryOps(FCbFieldView Entries, TArray<FZenShaderLibraryOpSelection>& OutOps, FString& OutError)
{
	OutOps.Reset();
	OutError.Reset();
	if (!SelectShaderLibraryOps(Entries, OutOps, OutError))
	{
		OutOps.Reset();
		return false;
	}
	return true;
}

bool OpenZenShaderLibraryInputs(const FString& ProjectStorePath,
	TArray<TPair<FString, TUniquePtr<IShaderLibraryInput>>>& OutInputs, FString& OutError)
{
	OutInputs.Reset();
	OutError.Reset();
	UE::FZenProjectStoreInfo StoreInfo;
	if (!UE::FZenProjectStoreInfo::Load(*ProjectStorePath, StoreInfo))
	{
		OutError = FString::Printf(TEXT("Cannot load selected ProjectStore marker %ls"), *ProjectStorePath);
		return false;
	}
	TUniquePtr<UE::FZenStoreHttpClient> UniqueClient = StoreInfo.CreateClient();
	const FIoStatus Status = UniqueClient->TryInitializeReadOnly(StoreInfo.ProjectId, StoreInfo.OplogId);
	if (!Status.IsOk())
	{
		OutError = FString::Printf(TEXT("Cannot open selected ProjectStore %ls: %ls"), *ProjectStorePath, *Status.ToString());
		return false;
	}
	TIoStatusOr<FCbObject> Inventory = UniqueClient->GetOplog(true, ShaderLibraryOpSelectionFields).Get();
	if (!Inventory.IsOk())
	{
		OutError = FString::Printf(TEXT("Cannot fetch selected ProjectStore oplog for %ls"), *ProjectStorePath);
		return false;
	}
	// Projection can make a malformed live op look key-only. Resolve only those ambiguous
	// shader records in full before the common parser decides whether they are retirements.
	FCbObject Projected = Inventory.ConsumeValueOrDie();
	FCbFieldView Entries = Projected["entries"];
	if (Entries && !Entries.IsArray())
	{
		OutError = TEXT("Selected Zen oplog has a non-array entries field");
		return false;
	}
	TArray<FCbObject> ShaderOps;
	TArray<int32> AmbiguousIndices;
	TArray<FString> AmbiguousKeys;
	for (FCbFieldView Field : Entries.AsArrayView())
	{
		FCbObjectView Op = Field.AsObjectView();
		FUtf8StringView Key = Op["key"].AsString();
		if (!Key.StartsWith(UTF8TEXT("ShaderLibrary-"), ESearchCase::IgnoreCase) && !Key.StartsWith(UTF8TEXT("ShaderLibraryIndex-"), ESearchCase::IgnoreCase)) { continue; }
		const int32 Index = ShaderOps.Add(FCbObject::Clone(Op));
		if (IsRetiredShaderLibraryOp(Op))
		{
			AmbiguousIndices.Add(Index);
			AmbiguousKeys.Emplace(Key);
		}
	}
	Projected = FCbObject();
	if (!AmbiguousKeys.IsEmpty())
	{
		TArray<TIoStatusOr<FCbObject>> Resolved = UniqueClient->GetOplogEntries({}, {}, AmbiguousKeys).Get();
		for (int32 Index = 0; Index < AmbiguousIndices.Num(); ++Index)
		{
			if (!Resolved[Index].IsOk() || !Resolved[Index].ValueOrDie()["entry"].IsObject())
			{
				OutError = FString::Printf(TEXT("Cannot resolve ShaderLibrary op %ls"), *AmbiguousKeys[Index]);
				return false;
			}
			ShaderOps[AmbiguousIndices[Index]] = FCbObject::Clone(Resolved[Index].ValueOrDie()["entry"].AsObjectView());
		}
	}
	FCbWriter Writer;
	Writer.BeginObject();
	Writer.BeginArray("entries");
	for (const FCbObject& Op : ShaderOps) { Writer.AddObject(Op); }
	Writer.EndArray();
	Writer.EndObject();
	TSharedPtr<UE::FZenStoreHttpClient> Client = MakeShareable(UniqueClient.Release());
	if (!PrepareSelectedInputs(Writer.Save().AsObject(), *Client,
		Client, OutInputs, OutError))
	{
		OutInputs.Reset();
		return false;
	}
	return true;
}

bool SelectsZenShaderLibraryInputs(const FCbObject& LoadedOplog)
{
	for (FCbFieldView EntryField : LoadedOplog["entries"].AsArrayView())
	{
		const FUtf8StringView Key = EntryField["key"].AsString();
		if (Key.StartsWith(UTF8TEXT("ShaderLibrary-"), ESearchCase::IgnoreCase) || Key.StartsWith(UTF8TEXT("ShaderLibraryIndex-"), ESearchCase::IgnoreCase))
		{
			if (!IsRetiredShaderLibraryOp(EntryField.AsObjectView()))
			{
				return true;
			}
		}
	}
	return false;
}

bool PrepareZenShaderLibraryInputs(FCbObject&& LoadedOplog,
	UE::FZenStoreHttpClient& Client, TMap<FString, TUniquePtr<IShaderLibraryInput>>& OutInputs, FString& OutError)
{
	OutInputs.Reset();
	TArray<TPair<FString, TUniquePtr<IShaderLibraryInput>>> Ordered;
	if (!PrepareSelectedInputs(MoveTemp(LoadedOplog), Client, nullptr, Ordered, OutError))
	{
		return false;
	}
	for (auto& Pair : Ordered)
	{
		checkf(!OutInputs.Contains(Pair.Key), TEXT("The pieces of a Stage are merged by its name"));
		OutInputs.Add(MoveTemp(Pair.Key), MoveTemp(Pair.Value));
	}
	return true;
}
