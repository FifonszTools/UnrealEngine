// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Hash/xxhash.h"

/**
 * The hash of the query engine: the identity of a query or a handle, and the hash of content, a schema or a version.
 * Not cryptographic. Its bytes are in the order of the machine.
 */
struct FQueryHash
{
	using ByteArray = uint8[16];

	static FQueryHash HashBuffer(const void* Data, uint64 Size);

	uint8* GetBytes() { return reinterpret_cast<uint8*>(&Value); }
	const uint8* GetBytes() const { return reinterpret_cast<const uint8*>(&Value); }

	bool IsZero() const { return Value.IsZero(); }

	bool operator==(const FQueryHash& Other) const { return Value == Other.Value; }
	bool operator!=(const FQueryHash& Other) const { return Value != Other.Value; }
	bool operator<(const FQueryHash& Other) const { return Value < Other.Value; }

	friend uint32 GetTypeHash(const FQueryHash& Hash) { return GetTypeHash(Hash.Value); }

	FXxHash128 Value;
};

static_assert(sizeof(FQueryHash) == sizeof(FQueryHash::ByteArray) && alignof(FQueryHash) == alignof(uint64));

/** The hash as 32 hex digits. */
FString LexToString(const FQueryHash& Hash);

class FQueryHashBuilder
{
public:
	void Update(const void* Data, uint64 Size);
	void Update(const FQueryHash& Hash);

	FQueryHash Finalize() const;

private:
	FXxHash128Builder Builder;
};
