// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compression/LZ4Dictionary.h"

#define LZ4_STATIC_LINKING_ONLY
#define LZ4_HC_STATIC_LINKING_ONLY
#include "Compression/lz4.h"
#include "Compression/lz4hc.h"
#include "HAL/PlatformMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"

namespace UE::Compression::LZ4
{
	namespace Private
	{
		/**
		 * The history index uses the byU32 table format of LZ4_loadDict in LZ4 1.9.4.
		 * It applies LZ4_hash5 to an 8-byte read at every third position with at least 8 bytes left.
		 * LZ4_compress_generic uses currentOffset to map table entries back to dictionary bytes.
		 */
		static_assert(LZ4_VERSION_NUMBER == 10904, "The history index reproduces LZ4_loadDict of LZ4 1.9.4: check it against the new version");
		static_assert(LZ4_MEMORY_USAGE == 14 && LZ4_HASHLOG == 12, "The history index hashes for a table of 4096 entries");
		static_assert(LZ4_DISTANCE_MAX == 65535, "The history index relies on LZ4 rejecting entries 64 KB or more behind");
		static_assert(PLATFORM_LITTLE_ENDIAN && sizeof(size_t) == 8, "LZ4 hashes with LZ4_hash5 for little-endian, 64-bit registers");

		/** The first dictionary byte starts one window past zero so empty hash slots stay out of range. */
		constexpr uint32 OffsetGap = 64 * 1024;

		constexpr uint32 TableTypeByU32 = 2;
		constexpr int32 HashedBytes = 8;
		constexpr int32 HashStep = 3;
		constexpr uint64 HashPrime = 889523592379ULL;

		/**
		 * For a first block over 4 KB, LZ4 copies the index into the working stream and starts the block at currentOffset.
		 * The limit leaves room for the 64 KB offset gap and the largest legal block.
		 * This keeps byU32 positions below 2 GB and prevents overflow in LZ4's renormalization check.
		 */
		constexpr int32 MaxHistoryBytes = MAX_int32 - LZ4_MAX_INPUT_SIZE - int32(OffsetGap);
		static_assert(MaxHistoryBytes == 33488895, "ExtendHistoryIndex documents this limit as a number");

		static uint32 HashPosition(const uint8* Position)
		{
			const uint64 Sequence = FPlatformMemory::ReadUnaligned<uint64>(Position);
			return uint32(((Sequence << 24) * HashPrime) >> (64 - LZ4_HASHLOG));
		}
	}

	void AttachDictionary(LZ4_stream_u* WorkingStream, const LZ4_stream_u* DictionaryStream)
	{
		checkSlow(DictionaryStream == nullptr || (WorkingStream->internal_donotuse.dictionary == nullptr && WorkingStream->internal_donotuse.dictSize == 0));

		LZ4_attach_dictionary(WorkingStream, DictionaryStream);

		// A smaller working offset can wrap old dictionary positions back into range during unsigned subtraction.
		if (DictionaryStream != nullptr && WorkingStream->internal_donotuse.currentOffset < DictionaryStream->internal_donotuse.currentOffset)
		{
			WorkingStream->internal_donotuse.currentOffset = DictionaryStream->internal_donotuse.currentOffset;
		}
	}

	void AttachHCDictionary(LZ4_streamHC_u* WorkingStream, const LZ4_streamHC_u* DictionaryStream)
	{
		LZ4_attach_HC_dictionary(WorkingStream, DictionaryStream);
	}

	void ResetHistoryIndex(LZ4_stream_u* Index, const uint8* History)
	{
		verify(LZ4_initStream(Index, sizeof(*Index)) != nullptr);

		LZ4_stream_t_internal& State = Index->internal_donotuse;
		State.dictionary = History;
		State.tableType = Private::TableTypeByU32;
		State.dictSize = 0;
		State.currentOffset = Private::OffsetGap;
	}

	void ExtendHistoryIndex(LZ4_stream_u* Index, const uint8* History, int32 HistoryBytes)
	{
		LZ4_stream_t_internal& State = Index->internal_donotuse;
		check(History == State.dictionary);
		check(HistoryBytes >= int32(State.dictSize) && HistoryBytes <= Private::MaxHistoryBytes);

		// An append can complete an eight-byte read that starts in the previous chunk.
		const int32 FirstUnhashed = FMath::Max(0, int32(State.dictSize) - (Private::HashedBytes - 1));
		const int32 FirstPosition = FMath::DivideAndRoundUp(FirstUnhashed, Private::HashStep) * Private::HashStep;

		State.dictSize = uint32(HistoryBytes);
		State.currentOffset = Private::OffsetGap + uint32(HistoryBytes);

		for (int32 Position = FirstPosition; Position + Private::HashedBytes <= HistoryBytes; Position += Private::HashStep)
		{
			State.hashTable[Private::HashPosition(History + Position)] = Private::OffsetGap + uint32(Position);
		}
	}
}
