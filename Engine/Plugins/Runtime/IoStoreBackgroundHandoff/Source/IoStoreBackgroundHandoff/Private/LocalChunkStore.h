// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Async/Mutex.h"
#include "IO/HttpIoDispatcher.h"
#include "IO/IoHash.h"
#include "Misc/DateTime.h"
#include "Templates/SharedPointer.h"

namespace UE::IoStore::BackgroundHandoff
{

/** A downloaded range of a remote file, kept until every chunk range it was downloaded for has been read. */
struct FStoredPart
{
	FIoHash					ChunkHash;
	FIoHttpRange			Range;
	/** Chunk ranges inside Range that have not been read yet. */
	TArray<FIoHttpRange>	Members;
	FString					Path;
	FDateTime				CreationTime;
};

/**
 * Serves chunk requests from downloaded parts. The HTTP dispatcher unregisters it as its local
 * chunk source once it is empty. A part's file is deleted once all its chunk ranges were read.
 */
class FLocalChunkStore final
	: public IIoHttpLocalChunkSource
{
public:
	void					Add(FStoredPart&& Part);
	[[nodiscard]] TArray<FStoredPart> GetParts() const;
	/** Forgets all parts, leaving the files. */
	void					Reset();

	// IIoHttpLocalChunkSource
	virtual bool			Contains(const FIoHash& ChunkHash, const FIoHttpRange& Range) const override;
	virtual FIoBuffer		Read(const FIoHash& ChunkHash, const FIoHttpRange& Range) override;
	virtual bool			IsEmpty() const override;

private:
	const FStoredPart*		FindLocked(const FIoHash& ChunkHash, const FIoHttpRange& Range) const;
	/** Removes Range from the part's unread chunk ranges, or the whole part if bDropPart. Returns the path to delete, if any. */
	FString					OnReadLocked(const FIoHash& ChunkHash, const FIoHttpRange& Range, const FString& Path, bool bDropPart);

	mutable UE::FMutex					Lock;
	TMap<FIoHash, TArray<FStoredPart>>	PartsByChunkHash;
	/** Chunk ranges served since the store was last empty. */
	int32								ReadCount = 0;
	uint64								ReadBytes = 0;
};

} // namespace UE::IoStore::BackgroundHandoff
