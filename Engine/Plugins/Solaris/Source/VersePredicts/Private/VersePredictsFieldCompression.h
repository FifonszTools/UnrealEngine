// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"

class FArchive;

namespace VersePredictsNet
{
	/**
	 * The first byte of a field packet.
	 * A Raw or LZ4 section without a record ends with the server frame and the count given to FFieldPacketWriter::EndEmptySection.
	 * Compressed, the count is a varint.
	 */
	enum class EFieldPacketFormat : uint8
	{
		/**
		 * Sections as the lane writes them: node ID, section size, records, end-of-records.
		 * End-of-sections follows the last section.
		 */
		Raw,
		/**
		 * One section: node ID, then LZ4 stream blocks, each a varint size and its bytes, that decode to its records.
		 * A zero size ends them.
		 */
		LZ4,
		/** Node ID, then the decoded layout size and one LZ4 block: group descriptions, fragment order and byte planes. */
		LZ4FieldColumns = 3, // Wire value 2 is reserved.
	};

	/** What a section without a record carries: the server frame its lane had reached, and the sections with records written before it. */
	struct FEmptyFieldSection
	{
		uint64 ServerFrame{0};
		uint32 NumSectionsWithRecordsBefore{0};
	};

	/** Most record bytes one compressed field packet decodes to: the LZ4 stream window. */
	inline constexpr int32 MaxFieldPacketRecordBytes = 64 * 1024;

	/** Most bytes a compressed fields payload decodes to; fixed, so a server and client with different settings agree on it. */
	inline constexpr int64 MaxFieldPayloadRawBytes = 64 * 1024 * 1024;

	/** The wire index and the serialized bytes of a field value, or the slice this record carries. */
	using FFieldRecordEntry = TPair<uint16, TConstArrayView<uint8>>;

	/**
	 * Server: the buffers field packet writers work in, kept between packets. Connections can send in parallel, so each writer takes a scratch
	 * of its own for its packet and gives it back: there are as many as sends ever ran at once. A client never writes field packets, so it never
	 * holds any.
	 */
	class FFieldPacketWriterBuffers
	{
	public:
		FFieldPacketWriterBuffers();
		~FFieldPacketWriterBuffers();

		FFieldPacketWriterBuffers(const FFieldPacketWriterBuffers&) = delete;
		FFieldPacketWriterBuffers& operator=(const FFieldPacketWriterBuffers&) = delete;

		/** Frees every scratch. No writer may be alive. */
		void Trim();

	private:
		friend class FFieldPacketWriter;
		struct FScratch;

		FScratch& Acquire();
		void Release(FScratch& Scratch);
		void LeakScratchesInUse();

		UE::FMutex Mutex;
		TArray<TUniquePtr<FScratch>> Scratches;
		TArray<FScratch*> FreeScratches;
	};

	/**
	 * Builds one field packet of at most MaxBytes with one section. A record written to BeginRecord's archive goes in only when
	 * TryCommitRecord takes it, so the caller changes lane state for the records that went in and no others.
	 *
	 * Compressed, records gather in a pending LZ4 block while the worst case of the whole block still fits; the block is compressed when the
	 * next record wouldn't, which frees most of its room, and every block matches against the packet's earlier ones. A record that doesn't
	 * fit by the worst case is tried compressed on its own, until one of those doesn't fit. Once the packet is complete, the same records
	 * can be tried once in byte planes; only a smaller complete packet replaces the row packet.
	 */
	class FFieldPacketWriter
	{
	public:
		FFieldPacketWriter(FFieldPacketWriterBuffers& InBuffers, TArray<uint8>& InOutBytes, int32 InMaxBytes, bool bInCompress, bool bInAllowColumns);
		~FFieldPacketWriter();

		FFieldPacketWriter(const FFieldPacketWriter&) = delete;
		FFieldPacketWriter& operator=(const FFieldPacketWriter&) = delete;

		/** Starts the section; false when MaxBytes can't hold the smallest record. */
		bool BeginSection(int32 NodeID);

		/** Whether another record may still go in. */
		bool CanTakeMore() const;

		/** Whether a record of RawBytes may go in: false when TryCommitRecord would surely refuse it, so the caller can skip writing it. */
		bool MightFit(int32 RawBytes) const;

		/** Raw bytes the next record may take and be sure to go in; compresses the pending block when that leaves more. */
		int32 MakeRoom();

		/** The archive the next record is written to, empty. */
		FArchive& BeginRecord();

		/** Takes the record written since BeginRecord when it fits. A zero HeaderBytes means to treat the whole record as opaque. */
		bool TryCommitRecord(int32 HeaderBytes = 0, TConstArrayView<FFieldRecordEntry> Fields = {});

		/** Ends the section; false when it has no record, and the packet is left empty. */
		bool EndSection();

		/**
		 * Ends a section that took no record: ServerFrame and NumSectionsWithRecordsBefore go out after its node.
		 * DecodeFieldPacket hands both back.
		 */
		void EndEmptySection(uint64 ServerFrame, uint32 NumSectionsWithRecordsBefore);

	private:
		using FScratch = FFieldPacketWriterBuffers::FScratch;

		bool FitsCompressed(int32 RawBytes) const;
		void WriteSectionEnd(TOptional<FEmptyFieldSection> EmptySection);
		void FlushPending();
		bool TryCommitAlone(int32 RecordBytes);
		void AppendBlock(int32 CompressedBytes);
		void TryWriteFieldColumns();

		FFieldPacketWriterBuffers& Buffers;
		TArray<uint8>& Bytes;
		FScratch& Scratch;
		int32 MaxBytes;
		int32 SectionStart{0};
		int32 PendingStart{0};
		int32 NumRecords{0};
		bool bCompress;
		bool bAllowColumns;
		bool bAloneFailed{false};
	};

	/**
	 * Calls OnSection with the node ID and bytes of each section of Packet, laid out as the raw form carries them; false when Packet is malformed.
	 * A section without a record comes with what its writer gave EndEmptySection, which is not among its bytes.
	 * EmptySection is unset for a section with records.
	 * A compressed section decodes into DecodeBuffer, which the caller keeps between packets so each one doesn't allocate.
	 */
	bool DecodeFieldPacket(TConstArrayView<uint8> Packet, TArray<uint8>& DecodeBuffer,
		TFunctionRef<void(int32 NodeID, TConstArrayView<uint8> Section, TOptional<FEmptyFieldSection> EmptySection)> OnSection);

	/** LZ4-compresses Raw into Out: its size, then one block. False when that isn't smaller or Raw is over MaxFieldPayloadRawBytes, and Out is unchanged. */
	bool CompressFieldPayload(TConstArrayView64<uint8> Raw, TArray64<uint8>& Out);

	/** Decompresses what CompressFieldPayload wrote; false when it is malformed or decodes to more than MaxFieldPayloadRawBytes. */
	bool DecompressFieldPayload(TConstArrayView64<uint8> Compressed, TArray64<uint8>& OutRaw);
}
