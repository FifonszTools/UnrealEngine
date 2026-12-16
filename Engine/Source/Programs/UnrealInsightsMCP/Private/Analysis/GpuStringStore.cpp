// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuStringStore.h"

#include "HAL/UnrealMemory.h"
#include "Hash/CityHash.h"

FGpuStringStore::FGpuStringStore()
	: Allocator(BlockNumChars * sizeof(TCHAR))
{
}

uint32 FGpuStringStore::Store(FStringView String)
{
	int32 NullIndex = INDEX_NONE;
	if (String.FindChar(TEXT('\0'), NullIndex))
	{
		String.LeftInline(NullIndex);
	}

	// A hash of the exact text, as the compare: strings that differ only by case get different hashes.
	const uint32 Hash = uint32(CityHash64(String.GetData(), String.Len() * sizeof(TCHAR)));
	for (TMultiMap<uint32, uint32>::TConstKeyIterator It(IndexesByHash, Hash); It; ++It)
	{
		if (String.Equals(FStringView(Strings[It.Value()]), ESearchCase::CaseSensitive))
		{
			return It.Value();
		}
	}

	const uint64 NumChars = uint64(String.Len()) + 1;
	TCHAR* Stored = nullptr;
	if (NumChars > BlockNumChars)
	{
		// A string that is longer than a block gets its own memory.
		Stored = reinterpret_cast<TCHAR*>(Allocator.Allocate(NumChars * sizeof(TCHAR)));
	}
	else
	{
		if (BufferLeft < NumChars)
		{
			BufferPtr = reinterpret_cast<TCHAR*>(Allocator.Allocate(BlockNumChars * sizeof(TCHAR)));
			BufferLeft = BlockNumChars;
		}
		Stored = BufferPtr;
		BufferPtr += NumChars;
		BufferLeft -= NumChars;
	}
	FMemory::Memcpy(Stored, String.GetData(), String.Len() * sizeof(TCHAR));
	Stored[String.Len()] = TEXT('\0');

	const uint32 Index = uint32(Strings.Num());
	Strings.Add(Stored);
	IndexesByHash.Add(Hash, Index);
	return Index;
}

void FGpuStringStore::EndStore()
{
	IndexesByHash.Empty();
	Strings.Shrink();
}
