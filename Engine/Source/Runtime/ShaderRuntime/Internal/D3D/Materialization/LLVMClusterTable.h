// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/BitArray.h"
#include "Serialization/Archive.h"

inline constexpr int32 GLLVMClusterSlotModeCount = 8;

struct FLLVMClusterShape
{
	friend FArchive& operator<<(FArchive& Ar, FLLVMClusterShape& Shape)
	{
		Ar << Shape.TemplateOffset;
		Ar << Shape.TemplateLength;
		Ar << Shape.InstructionCount;
		Ar << Shape.ExternalCount;
		Ar << Shape.ProducedCount;
		Ar << Shape.Count;
		Ar << Shape.SuccessorOffset;
		Ar << Shape.SuccessorCount;
		Ar.Serialize(Shape.SlotModes, GLLVMClusterSlotModeCount);

		return Ar;
	}

	/** Byte offset of the operand template in the table */
	uint32 TemplateOffset = 0;

	/** Offset of the successor list in the table */
	uint32 SuccessorOffset = 0;

	/** Occurrences in the census sample */
	uint32 Count = 0;

	/** Operand template bytes */
	uint16 TemplateLength = 0;

	/** Instructions in the template */
	uint8 InstructionCount = 0;

	/** External value ports */
	uint8 ExternalCount = 0;

	/** Values produced by one tile */
	uint8 ProducedCount = 0;

	/** Successors listed */
	uint8 SuccessorCount = 0;

	/** Predicted tile address code per slot */
	uint8 SlotModes[GLLVMClusterSlotModeCount] = {};
};

struct FLLVMClusterPart
{
	friend FArchive& operator<<(FArchive& Ar, FLLVMClusterPart& Part)
	{
		Ar << Part.Hash;
		Ar << Part.Offset;
		Ar << Part.Length;

		return Ar;
	}

	/** Content hash of the part */
	uint64 Hash = 0;

	/** Byte offset of the part in the table */
	uint32 Offset = 0;

	/** Part bytes */
	uint32 Length = 0;
};

#define UE_API SHADERRUNTIME_API

struct FLLVMClusterTable
{
	FLLVMClusterTable();
	~FLLVMClusterTable();

	FLLVMClusterTable(const FLLVMClusterTable&) = delete;
	FLLVMClusterTable& operator=(const FLLVMClusterTable&) = delete;

	friend FArchive& operator<<(FArchive& Ar, FLLVMClusterTable& Table)
	{
		constexpr uint32 TableVersion = 2;

		// Versioned, an unknown version fails the archive
		uint32 Version = TableVersion;
		Ar << Version;

		if (Version != TableVersion)
		{
			Ar.SetError();
			return Ar;
		}

		// Sections in dependency order
		Ar << Table.bCommitted;
		Ar << Table.Shapes;
		Ar << Table.Templates;
		Ar << Table.Successors;
		Ar << Table.Parts;
		Ar << Table.PartBytes;

		return Ar;
	}

	UE_API void Reset();

	UE_API int32 FindPart(uint64 Hash) const;

	/** Shapes ordered by rank */
	TArray<FLLVMClusterShape> Shapes;

	/** Operand templates of all shapes */
	TArray<uint8> Templates;

	/** Successor rank lists of all shapes */
	TArray<uint16> Successors;

	/** Deduplicated container parts ordered by hash */
	TArray<FLLVMClusterPart> Parts;

	/** Bytes of all deduplicated parts */
	TArray<uint8> PartBytes;

	/** Canonical type index -> function type returns a value */
	TBitArray<> FunctionTypeHasValue;

	/** Template hash -> rank */
	TMap<uint64, uint32> RankOfHash;

	/** Whether shapes and parts have been selected under budget */
	bool bSelected = false;

	/** Whether the section is sealed for encoding */
	bool bCommitted = false;
};

#undef UE_API
