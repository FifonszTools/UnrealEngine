// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

union LZ4_stream_u;
union LZ4_streamHC_u;

/**
 * Working streams can share a prepared dictionary to compress many small blocks without reloading it for each block.
 * LZ4 marks its attach calls for static linking only, so Core does not export them directly.
 * These wrappers let other modules attach dictionaries.
 * The history index functions write the internal stream fields defined by Core's copy of LZ4 1.9.4.
 */
namespace UE::Compression::LZ4
{
	/**
	 * Attaches DictionaryStream to WorkingStream by reference. Prepare DictionaryStream with LZ4_loadDict or ResetHistoryIndex.
	 * Call LZ4_resetStream_fast on WorkingStream immediately before attaching a dictionary.
	 * The dictionary detaches when compression of the first nonempty block returns. An empty block leaves it attached.
	 * Keep DictionaryStream and its bytes in place and unchanged while attached. Pass null to detach early.
	 */
	CORE_API void AttachDictionary(LZ4_stream_u* WorkingStream, const LZ4_stream_u* DictionaryStream);

	/**
	 * Attaches DictionaryStream by reference. Prepare it with LZ4_loadDictHC.
	 * Call LZ4_resetStreamHC_fast on WorkingStream immediately before attaching a dictionary.
	 * Keep DictionaryStream and its bytes in place and unchanged while attached. Pass null to detach.
	 * HC drops the attachment on reset, at a noncontiguous block or at the start of a block after compressing at least 64 KB.
	 * If the first block exceeds 4 KB, HC copies the dictionary state and can still reference the original bytes.
	 * Keep those bytes in place and unchanged until the next reset, even if you detach the dictionary.
	 */
	CORE_API void AttachHCDictionary(LZ4_streamHC_u* WorkingStream, const LZ4_streamHC_u* DictionaryStream);

	/**
	 * Starts an empty index for AttachDictionary. Append bytes to History and call ExtendHistoryIndex as the buffer grows.
	 * This avoids hashing the whole history before each compression. Matches can reach back up to 64 KB.
	 *
	 * The index hashes every third position from the start of History. LZ4_loadDict starts at the beginning of the newest 64 KB.
	 * The two sample the same positions in that window only when its start offset in History is a multiple of three.
	 * Otherwise they sample different positions at the same density.
	 *
	 * Keep the indexed bytes in place and unchanged. Reset the index if you move them.
	 * Multiple working streams can attach to the same index concurrently.
	 * Do not call ExtendHistoryIndex while any stream attaches to the index or compresses against it.
	 */
	CORE_API void ResetHistoryIndex(LZ4_stream_u* Index, const uint8* History);

	/**
	 * Indexes positions for which the appended bytes complete an 8-byte read. HistoryBytes is the new total size.
	 * The function checks that History is the original buffer and that its size never decreases or exceeds 33488895 bytes.
	 * The limit is 2^31 - 1 minus LZ4_MAX_INPUT_SIZE and the 64 KB starting offset.
	 * It keeps LZ4's 32-bit positions below 2 GB even when compressing the largest allowed block.
	 */
	CORE_API void ExtendHistoryIndex(LZ4_stream_u* Index, const uint8* History, int32 HistoryBytes);
}
