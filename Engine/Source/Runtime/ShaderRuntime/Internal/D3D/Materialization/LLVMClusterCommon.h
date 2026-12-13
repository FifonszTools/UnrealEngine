// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GPU Reshape and the D3D runtime headers are only on the include path for Desktop platforms
#if WITH_SHADER_RUNTIME_D3D

#include "CoreMinimal.h"
#include "Serialization/VarInt.h"
#include "GPUReshape/LibCommon/ArenaAllocator.h"

struct LLVMBlock;
struct FModuleMaterializationContext;

inline constexpr int32 GClusterWindowMin = 1;
inline constexpr uint32 GClusterMaxPort = 7;
inline constexpr uint32 GClusterTilesBackShift = 3;
inline constexpr uint32 GClusterDefaultAbbreviationWidth = 4;
inline constexpr uint32 GClusterForwardReferenceThreshold = 1u << 31;
inline constexpr int32 GClusterWindowMax = 6;
inline constexpr uint32 GClusterOperandKindBits = 3;
inline constexpr uint32 GClusterOperandKindMask = (1u << GClusterOperandKindBits) - 1;
inline constexpr uint32 GClusterInstructionHasValue = 1;
inline constexpr uint32 GClusterInstructionTerminator = 2;
inline constexpr uint32 GClusterReferenceBytes = 3;
inline constexpr uint32 GClusterExternalRefBytes = 1;
inline constexpr uint32 GClusterMinPartBytes = 16;
inline constexpr uint32 GClusterPartTokenBytes = 8;
inline constexpr uint32 GClusterCallFunctionTypeOperand = 2;
inline constexpr uint32 GClusterInvalidAddressCode = 0xFF;
inline constexpr int32 GClusterCacheSize = 61;
inline constexpr uint8 GClusterCacheNodeNone = 0xFF;
inline constexpr int32 GClusterCacheTableGrow = 256;
inline constexpr uint32 GClusterBlobRecordId = 60;
inline constexpr uint32 GClusterHeaderVBRWidth = 6;
inline constexpr uint64 GClusterHeaderFlagClustered = 1ull;
inline constexpr uint32 GClusterHeaderWidthShift = 8;
inline constexpr uint64 GClusterHeaderWidthMask = 0xFF;
inline constexpr uint32 GClusterCodePrevSlotEnd = 0x08;
inline constexpr uint32 GClusterCodeCacheBase = 0xC0;
inline constexpr uint32 GClusterCodeFarFirst = 0xFD;
inline constexpr uint32 GClusterCodeFarIndex = 0xFE;
inline constexpr uint32 GClusterRankDirectBase = 0x40;
inline constexpr uint32 GClusterRankTwoByteBase = 0x80;
inline constexpr uint32 GClusterRankThreeByteBase = 0xC0;
inline constexpr uint32 GClusterRankThreeByteMask = 0x2F;
inline constexpr uint32 GClusterRankDirectRange = 64;
inline constexpr uint32 GClusterRankTwoByteRange = 16384;
inline constexpr uint32 GClusterInstructionFlagBits = 2;

enum class EClusterOperandKind : uint8
{
	Literal,
	RelativeBlock,
	CanonicalType,
	CanonicalValue,
	Internal,
	External,
	Runtime
};

struct FClusterNumbering
{
	/** Canonical bias of the type table */
	uint32 TypeBias = 0;

	/** Canonical bias of the function block */
	uint32 ValueBias = 0;
};

struct FClusterExpandContext
{
	/** Canonical bias of the type table */
	uint32 TypeBias = 0;

	/** Materialization context answering runtime typed calls, null when the record flags are exact */
	FModuleMaterializationContext* Materialization = nullptr;
};

struct FClusterFarList
{
	void Reserve(int32 Count)
	{
		Values.Reserve(Count);
		Next.Reserve(Count);
		Prev.Reserve(Count);
	}

	int32 Num() const
	{
		return Values.Num();
	}

	void PushFront(int64 Value)
	{
		const int32 Node = Values.Add(Value);
		Next.Add(Head);
		Prev.Add(INDEX_NONE);
		if (Head != INDEX_NONE)
		{
			Prev[Head] = Node;
		}

		Head = Node;
	}

	int32 NodeAt(int32 Rank) const
	{
		int32 Node = Head;
		for (int32 i = 0; i < Rank && Node != INDEX_NONE; i++)
		{
			Node = Next[Node];
		}

		return Node;
	}

	int64 Touch(int32 Node)
	{
		if (Node != Head)
		{
			Next[Prev[Node]] = Next[Node];
			if (Next[Node] != INDEX_NONE)
			{
				Prev[Next[Node]] = Prev[Node];
			}

			Next[Node] = Head;
			Prev[Node] = INDEX_NONE;
			Prev[Head] = Node;
			Head = Node;
		}

		return Values[Node];
	}

	/** Far values in first use order */
	TArray<int64, TArenaAllocator<>> Values;

	/** Next node towards the least recent */
	TArray<int32, TArenaAllocator<>> Next;

	/** Previous node towards the most recent */
	TArray<int32, TArenaAllocator<>> Prev;

	/** Most recently used node */
	int32 Head = INDEX_NONE;
};

struct FClusterValueCache
{
	void Reserve(int32 LocalCount)
	{
		NodeOf.SetNumUninitialized(LocalCount);
		FMemory::Memset(NodeOf.GetData(), GClusterCacheNodeNone, LocalCount);
	}

	int32 Num() const
	{
		return Count;
	}

	int32 Find(int64 Local) const
	{
		const uint8 Node = NodeFor(Local);
		if (Node == GClusterCacheNodeNone)
		{
			return INDEX_NONE;
		}

		// Steps from the front
		int32 Index = 0;
		for (uint8 Walk = Head; Walk != Node; Walk = Next[Walk])
		{
			Index++;
		}

		return Index;
	}

	int64 At(int32 Index) const
	{
		uint8 Walk = Head;
		for (int32 i = 0; i < Index; i++)
		{
			Walk = Next[Walk];
		}

		return Values[Walk];
	}

	void Touch(int64 Local)
	{
		uint8 Node = NodeFor(Local);
		if (Node != GClusterCacheNodeNone)
		{
			Unlink(Node);
		}
		else if (Count == GClusterCacheSize)
		{
			// The tail leaves, its node carries the new value
			Node = Tail;
			Unlink(Node);
			Forget(Values[Node]);
		}
		else
		{
			Node = static_cast<uint8>(Count++);
		}

		Values[Node] = Local;
		Remember(Local, Node);

		// Link at the front
		Prev[Node] = GClusterCacheNodeNone;
		Next[Node] = Head;
		if (Head != GClusterCacheNodeNone)
		{
			Prev[Head] = Node;
		}
		else
		{
			Tail = Node;
		}
		Head = Node;
	}

	uint8 NodeFor(int64 Local) const
	{
		if (Local >= 0)
		{
			return Local < NodeOf.Num() ? NodeOf[static_cast<int32>(Local)] : GClusterCacheNodeNone;
		}

		// Keys outside the table are rare and scanned
		for (int32 Node = 0; Node < Count; Node++)
		{
			if (Values[Node] == Local)
			{
				return static_cast<uint8>(Node);
			}
		}

		return GClusterCacheNodeNone;
	}

	void Remember(int64 Local, uint8 Node)
	{
		if (Local < 0)
		{
			return;
		}

		// Grow the table in steps
		if (Local >= NodeOf.Num())
		{
			const int32 OldNum = NodeOf.Num();
			const int32 NewNum = Align(static_cast<int32>(Local) + 1, GClusterCacheTableGrow);
			NodeOf.SetNumUninitialized(NewNum);
			FMemory::Memset(NodeOf.GetData() + OldNum, GClusterCacheNodeNone, NewNum - OldNum);
		}

		NodeOf[static_cast<int32>(Local)] = Node;
	}

	void Forget(int64 Local)
	{
		if (Local >= 0)
		{
			NodeOf[static_cast<int32>(Local)] = GClusterCacheNodeNone;
		}
	}

	void Unlink(uint8 Node)
	{
		if (Prev[Node] != GClusterCacheNodeNone)
		{
			Next[Prev[Node]] = Next[Node];
		}
		else
		{
			Head = Next[Node];
		}

		if (Next[Node] != GClusterCacheNodeNone)
		{
			Prev[Next[Node]] = Prev[Node];
		}
		else
		{
			Tail = Prev[Node];
		}
	}

	/** Cached value per node */
	int64 Values[GClusterCacheSize];

	/** Node one step towards the back */
	uint8 Next[GClusterCacheSize];

	/** Node one step towards the front */
	uint8 Prev[GClusterCacheSize];

	/** Node holding each defined value */
	TArray<uint8, TArenaAllocator<>> NodeOf;

	/** Most recent node */
	uint8 Head = GClusterCacheNodeNone;

	/** Least recent node */
	uint8 Tail = GClusterCacheNodeNone;

	/** Nodes in use */
	int32 Count = 0;
};

inline uint64 ClusterReadVarUInt(const uint8*& Ptr)
{
	// Single byte?
	if (*Ptr < 0x80)
	{
		return *Ptr++;
	}

	uint32 ByteCount = 0;
	const uint64 Value = ReadVarUInt(Ptr, ByteCount);
	Ptr += ByteCount;

	return Value;
}

#endif // WITH_SHADER_RUNTIME_D3D
