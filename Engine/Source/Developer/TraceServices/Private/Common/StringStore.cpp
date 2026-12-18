// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Common/StringStore.h"

#include "Async/UniqueLock.h"
#include "Hash/xxhash.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"

namespace TraceServices
{

FStringStore::FStringStore(FSlabAllocator& InAllocator)
	: Allocator(InAllocator)
{
}

FStringStore::~FStringStore()
{
}

FStringStore::FKey::FKey(const FStringView& String)
	: Hash(GetTypeHash(FXxHash64::HashBuffer(String.GetData(), String.Len() * sizeof(TCHAR))))
	, Len(String.Len())
{
}

const TCHAR* FStringStore::FindInShard(const FShard& Shard, const FKey& Key, const FStringView& String)
{
	for (TMultiMap<FKey, const TCHAR*>::TConstKeyIterator It = Shard.StoredStrings.CreateConstKeyIterator(Key); It; ++It)
	{
		if (FMemory::Memcmp(It.Value(), String.GetData(), Key.Len * sizeof(TCHAR)) == 0)
		{
			return It.Value();
		}
	}
	return nullptr;
}

const TCHAR* FStringStore::Find(const TCHAR* String) const
{
	return Find(FStringView(String));
}

const TCHAR* FStringStore::Find(const FStringView& String) const
{
	const FKey Key(String);
	const FShard& Shard = Shards[Key.GetShardIndex()];
	UE::TUniqueLock Lock(Shard.Mutex);
	return FindInShard(Shard, Key, String);
}

const TCHAR* FStringStore::Store(const TCHAR* String)
{
	return Store(FStringView(String));
}

const TCHAR* FStringStore::Store(const FStringView& String)
{
	const FKey Key(String);
	FShard& Shard = Shards[Key.GetShardIndex()];
	UE::TUniqueLock Lock(Shard.Mutex);

	if (const TCHAR* Found = FindInShard(Shard, Key, String))
	{
		return Found;
	}

	const uint64 StringLength = uint64(Key.Len) + 1;
	if (Shard.BufferLeft < StringLength)
	{
		const uint64 AllocationLength = FMath::Max(BlockSize, StringLength);
		Shard.BufferPtr = static_cast<TCHAR*>(Allocator.Allocate(AllocationLength * sizeof(TCHAR)));
		Shard.BufferLeft = AllocationLength;
	}
	TCHAR* Stored = Shard.BufferPtr;
	FMemory::Memcpy(Stored, String.GetData(), Key.Len * sizeof(TCHAR));
	Stored[Key.Len] = TEXT('\0');
	Shard.BufferLeft -= StringLength;
	Shard.BufferPtr += StringLength;

	Shard.StoredStrings.Add(Key, Stored);

	return Stored;
}

} // namespace TraceServices
