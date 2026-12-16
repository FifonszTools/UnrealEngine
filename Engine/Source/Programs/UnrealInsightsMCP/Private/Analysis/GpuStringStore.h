// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "TraceServices/Containers/SlabAllocator.h"

/**
 * Unique strings, each kept once and found by its index. The text is in blocks of a slab allocator. Strings are
 * compared by their exact text, so two strings that differ only by case are two strings.
 */
class FGpuStringStore
{
public:
	FGpuStringStore();

	// Finds or adds a string, and returns its index. The text ends at its first null character.
	uint32 Store(FStringView String);

	// Frees the data that Store needs to find a string. No string can be stored after it.
	void EndStore();

	const TCHAR* operator[](uint32 Index) const { return Strings[Index]; }
	int32 Num() const { return Strings.Num(); }

private:
	static constexpr uint64 BlockNumChars = 64 * 1024;

	TraceServices::FSlabAllocator Allocator;
	TArray<const TCHAR*> Strings;
	TMultiMap<uint32, uint32> IndexesByHash; // freed by EndStore
	TCHAR* BufferPtr = nullptr; // the free part of the last block
	uint64 BufferLeft = 0;      // in characters
};
