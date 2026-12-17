// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LocalChunkStore.h"

#include "Async/UniqueLock.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "IoStoreBackgroundHandoffLog.h"
#include "Templates/UniquePtr.h"

namespace UE::IoStore::BackgroundHandoff
{

void FLocalChunkStore::Add(FStoredPart&& Part)
{
	UE::TUniqueLock _(Lock);
	PartsByChunkHash.FindOrAdd(Part.ChunkHash).Add(MoveTemp(Part));
}

TArray<FStoredPart> FLocalChunkStore::GetParts() const
{
	UE::TUniqueLock _(Lock);

	TArray<FStoredPart> Parts;
	for (const TPair<FIoHash, TArray<FStoredPart>>& Kv : PartsByChunkHash)
	{
		Parts.Append(Kv.Value);
	}
	return Parts;
}

void FLocalChunkStore::Reset()
{
	UE::TUniqueLock _(Lock);

	ReadCount = 0;
	ReadBytes = 0;
	PartsByChunkHash.Empty();
}

bool FLocalChunkStore::Contains(const FIoHash& ChunkHash, const FIoHttpRange& Range) const
{
	UE::TUniqueLock _(Lock);
	return FindLocked(ChunkHash, Range) != nullptr;
}

bool FLocalChunkStore::IsEmpty() const
{
	UE::TUniqueLock _(Lock);
	return PartsByChunkHash.IsEmpty();
}

FIoBuffer FLocalChunkStore::Read(const FIoHash& ChunkHash, const FIoHttpRange& Range)
{
	FString Path;
	int64 Offset = 0;
	{
		UE::TUniqueLock _(Lock);
		const FStoredPart* Part = FindLocked(ChunkHash, Range);
		if (Part == nullptr)
		{
			return FIoBuffer();
		}
		Path	= Part->Path;
		Offset	= int64(Range.GetMin()) - int64(Part->Range.GetMin());
	}

	FIoBuffer Data(Range.GetSize());
	bool bRead = false;
	{
		TUniquePtr<IFileHandle> File(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Path));
		bRead = File.IsValid() && File->Seek(Offset) && File->Read(Data.GetData(), int64(Data.GetSize()));
	}

	if (!bRead)
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Warning, "Failed to read %u bytes at offset %lld from '%ls', dropping it", Range.GetSize(), Offset, *Path);
		Data = FIoBuffer();
	}

	FString PathToDelete;
	int32 FinalReadCount = 0;
	uint64 FinalReadBytes = 0;
	{
		UE::TUniqueLock _(Lock);
		PathToDelete = OnReadLocked(ChunkHash, Range, Path, !bRead);
		if (bRead)
		{
			++ReadCount;
			ReadBytes += Range.GetSize();
		}
		if (PartsByChunkHash.IsEmpty())
		{
			FinalReadCount	= ReadCount;
			FinalReadBytes	= ReadBytes;
			ReadCount		= 0;
			ReadBytes		= 0;
		}
	}

	if (!PathToDelete.IsEmpty())
	{
		IFileManager::Get().Delete(*PathToDelete, /*bRequireExists*/ false, /*bEvenReadOnly*/ true, /*bQuiet*/ true);
	}

	if (FinalReadCount > 0)
	{
		UE_LOGF(LogIoStoreBackgroundHandoff, Log, "No downloaded ranges left, served %d chunk request(s), %.2f MiB, from them",
			FinalReadCount, double(FinalReadBytes) / (1024.0 * 1024.0));
	}

	return Data;
}

const FStoredPart* FLocalChunkStore::FindLocked(const FIoHash& ChunkHash, const FIoHttpRange& Range) const
{
	if (const TArray<FStoredPart>* Parts = PartsByChunkHash.Find(ChunkHash))
	{
		for (const FStoredPart& Part : *Parts)
		{
			if (Part.Range.GetMin() <= Range.GetMin() && Range.GetMax() <= Part.Range.GetMax())
			{
				return &Part;
			}
		}
	}

	return nullptr;
}

FString FLocalChunkStore::OnReadLocked(const FIoHash& ChunkHash, const FIoHttpRange& Range, const FString& Path, bool bDropPart)
{
	TArray<FStoredPart>* Parts = PartsByChunkHash.Find(ChunkHash);
	if (Parts == nullptr)
	{
		return FString();
	}

	const int32 PartIndex = Parts->IndexOfByPredicate([&Path](const FStoredPart& Part) { return Part.Path == Path; });
	if (PartIndex == INDEX_NONE)
	{
		return FString();
	}

	FStoredPart& Part = (*Parts)[PartIndex];
	if (!bDropPart)
	{
		// Two requests for the same range each remove one, so the part stays until both were read
		Part.Members.RemoveSingleSwap(Range, EAllowShrinking::No);
		if (!Part.Members.IsEmpty())
		{
			return FString();
		}
	}

	Parts->RemoveAtSwap(PartIndex);
	if (Parts->IsEmpty())
	{
		PartsByChunkHash.Remove(ChunkHash);
	}

	return Path;
}

} // namespace UE::IoStore::BackgroundHandoff
