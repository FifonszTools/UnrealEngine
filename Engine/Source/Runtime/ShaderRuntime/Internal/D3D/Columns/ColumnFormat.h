// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ShaderRuntimeColumnGroup.h"

inline constexpr uint32 GColumnFieldSlots = 8;
inline constexpr uint32 GColumnAbbreviationWidthBits = 3;
inline constexpr uint32 GColumnKeyKindShift = 56;
inline constexpr uint32 GColumnKeyBlockShift = 48;
inline constexpr uint32 GColumnKeyRecordShift = 16;
inline constexpr int32 GColumnCachedBlockIds = 32;
inline constexpr int32 GColumnCachedRecordIds = 256;

enum class EColumnKind : uint8
{
	Wrapper,
	Container,
	Part,
	ModuleHeader,
	Lengths,
	BlobHeader,
	Tags,
	Tags2,
	Rank,
	Near,
	Far,
	FieldIds,
	FieldCounts,
	OpsModule,
	OpsType,
	OpsConstants,
	OpsMetadata,
	OpsFunction,
	OpsOther,
	FieldArrays
};

struct FColumnRecordCache
{
	/** Field count column, none until resolved */
	int32 Counts = INDEX_NONE;

	/** First slot column, none until resolved */
	int32 Ops = INDEX_NONE;

	/** Array column, none until resolved */
	int32 Arrays = INDEX_NONE;
};

class FColumnFormatCache : public IShaderColumnFormatCache
{
public:
	/** Lengths column per block id */
	int32 LengthsColumns[GColumnCachedBlockIds];

	/** Field id column per block id */
	int32 FieldIdsColumns[GColumnCachedBlockIds];

	/** First record column slot per block id */
	int32 RecordBases[GColumnCachedBlockIds];

	/** Record ids with a slot per block id */
	int32 RecordLimits[GColumnCachedBlockIds];

	/** Record columns per block id and record id */
	TArray<FColumnRecordCache> RecordColumns;
};

struct FColumnShaderView
{
	/** Bytes ahead of the container */
	TConstArrayView<uint8> Prefix;

	/** Bytes after the container */
	TConstArrayView<uint8> Suffix;
};

struct FColumnBlobStreams
{
	/** Items in the blob */
	uint32 ItemCount = 0;

	/** Header bytes ahead of the tag bits */
	uint32 HeaderBytes = 0;

	/** Rank stream bytes */
	uint32 RankBytes = 0;

	/** Near stream bytes */
	uint32 NearBytes = 0;

	/** Far stream bytes */
	uint32 FarBytes = 0;
};
