// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Columns/ShaderColumnFormat.h"
#include "HAL/CriticalSection.h"
#include "IShaderRuntimeMaterializer.h"

#define UE_API SHADERRUNTIME_API

struct FShaderColumnCursors
{
	UE_API int32 FindColumn(uint64 Key) const;

	UE_API FShaderColumnCursor* Find(uint64 Key);

	UE_API void ResetDeltas();

	/** Column cursors in payload order */
	FShaderColumnCursor* Columns = nullptr;

	/** Column keys in payload order */
	const uint64* Keys = nullptr;

	/** Columns in the group */
	int32 ColumnCount = 0;
};

struct FShaderColumnGroupState
{
	UE_API FShaderColumnGroupState();

	UE_API ~FShaderColumnGroupState();

	UE_API int64 GetBytes() const;

	UE_API bool ClaimIndexing();

	UE_API void ReleaseIndexing(bool bIndexedNow);

	UE_API bool IsIndexed() const;

	UE_API void AddEntry(int32 Ordinal, const FShaderColumnCursors& Cursors, const uint8* Base);

	UE_API const FShaderColumnCursorEntry* FindEntry(int32 Ordinal) const;

	/** Guards the entries and the flags */
	mutable FCriticalSection Lock;

	/** Directory shared by every creation of the group */
	FShaderColumnDirectory Directory;

	/** Cursor positions per ordinal */
	TArray<TUniquePtr<FShaderColumnCursorEntry>> Entries;

	/** Whether a walk recorded every ordinal */
	bool bIndexed = false;

	/** Whether a walk is recording now */
	bool bIndexing = false;

	/** Bytes held by the entries */
	int64 Bytes = 0;

	/** Bytes the entries are expected to reach */
	int64 ReservedBytes = 0;

	/** Lookup cache of the materializer that reads the group */
	TUniquePtr<IShaderColumnFormatCache> FormatCache;
};

class FShaderColumnGroup
{
public:
	static UE_API int32 GetShaderCount(TConstArrayView<uint8> Group);

	static UE_API int64 EstimateStateBytes(int32 ShaderCount);

	static UE_API bool Index(TConstArrayView<uint8> Group, FShaderColumnGroupState& State, IShaderRuntimeMaterializer& Materializer);

	static UE_API bool Materialize(TConstArrayView<uint8> Group, int32 ShaderIndex, FShaderColumnGroupState* State, IShaderRuntimeMaterializer& Materializer, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out);
};

#undef UE_API
