// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Templates/TypeHash.h"

// What a handle is to the FHandleTable of its session. Not valid until a table gives one: no handle.
// The index of the metadata of a handle is the index of the handle with MetadataBit.
struct FHandleIndex
{
	bool IsValid() const { return Value != 0; }

	bool IsMetadata() const { return (Value & MetadataBit) != 0; }

	// The handle that this is, or is the metadata of
	FHandleIndex GetHandle() const { return FHandleIndex{Value & ~MetadataBit}; }

	FHandleIndex GetMetadata() const { return FHandleIndex{Value | MetadataBit}; }

	bool operator==(const FHandleIndex& Other) const { return Value == Other.Value; }
	bool operator!=(const FHandleIndex& Other) const { return Value != Other.Value; }

	friend uint32 GetTypeHash(const FHandleIndex& Index) { return ::GetTypeHash(Index.Value); }

	// Bits of Value that a table uses. FHandleIndexAndFlags has the others as flags.
	static constexpr uint32 NumBits = 30;

	static constexpr uint32 MetadataBit = 1u << (NumBits - 1);

	uint32 Value = 0;
};

// A handle index, and the bits it does not use as flags that mean what its holder says
struct FHandleIndexAndFlags
{
	static constexpr uint32 NumFlagBits = 32 - FHandleIndex::NumBits;

	FHandleIndexAndFlags() = default;
	explicit FHandleIndexAndFlags(FHandleIndex InIndex, uint32 InFlags = 0) : Index(InIndex.Value), Flags(InFlags) {}

	FHandleIndex GetIndex() const { return FHandleIndex{Index}; }

	bool HasFlag(uint32 Flag) const { return (Flags & Flag) != 0; }
	void SetFlag(uint32 Flag) { Flags |= Flag; }

	uint32 Index : FHandleIndex::NumBits = 0;
	uint32 Flags : NumFlagBits = 0;
};
