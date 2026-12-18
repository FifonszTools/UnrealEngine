// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Async/Mutex.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "TraceServices/Containers/Allocators.h"
#include "TraceServices/Containers/SlabAllocator.h"

namespace TraceServices
{

class FStringStore : public IStringStore
{
public:
	FStringStore(FSlabAllocator& Allocator);
	virtual ~FStringStore();

	virtual const TCHAR* Find(const TCHAR* String) const override;
	virtual const TCHAR* Find(const FStringView& String) const override;

	virtual const TCHAR* Store(const TCHAR* String) override;
	virtual const TCHAR* Store(const FStringView& String) override;

private:
	static constexpr uint32 ShardBits = 4;
	static constexpr uint32 NumShards = 1 << ShardBits;
	static constexpr uint64 BlockSize = (4 << 20) / NumShards;

	struct FKey
	{
		explicit FKey(const FStringView& String);

		bool operator==(const FKey&) const = default;

		friend uint32 GetTypeHash(const FKey& Key)
		{
			return Key.Hash;
		}

		// The high bits, because the TMultiMap of a shard buckets on the low bits.
		uint32 GetShardIndex() const
		{
			return Hash >> (32 - ShardBits);
		}

		uint32 Hash;
		int32 Len;
	};

	struct alignas(PLATFORM_CACHE_LINE_SIZE) FShard
	{
		mutable UE::FMutex Mutex;
		TMultiMap<FKey, const TCHAR*> StoredStrings;
		TCHAR* BufferPtr = nullptr;
		uint64 BufferLeft = 0;
	};

	static const TCHAR* FindInShard(const FShard& Shard, const FKey& Key, const FStringView& String);

	FSlabAllocator& Allocator;
	FShard Shards[NumShards];
};

} // namespace TraceServices
