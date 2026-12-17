// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Misc/MTAccessDetector.h"
#include "Net/PacketCompressionCodec.h"
#include "Net/PacketCompressionTypes.h"
#include "PacketCompressionLZ4.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

union LZ4_stream_u;
union LZ4_streamHC_u;

namespace UE::Net::LZ4PacketCodec
{
	/** History settings captured when the encoder is created. */
	struct FHistoryEncoderSettings
	{
		/** Fast for LZ4Hist or HC for LZ4HCHist. */
		Private::ELZ4Encoder Encoder = Private::ELZ4Encoder::HC;

		/** Compression level for HC, from 3 to 12. */
		int32 HCLevel = 4;

		/** Sender buffer capacity in bytes. Compaction preserves the newest 64 KB. */
		int32 BufferBytes = 256 * 1024;

		/** Whether the fast encoder maintains an index as packets join the history. */
		bool bLZ4Index = true;

		/** Number of recent history bytes to load per packet without a fast index, from 1 to 65536. */
		int32 LZ4WindowBytes = 4 * 1024;

		/** Byte limit for packets awaiting delivery notices. Packets that exceed either pending limit stay out of history. */
		int32 MaxPendingBytes = 64 * 1024;
		/** Packet count limit for the pending queue. */
		int32 MaxPendingPackets = 256;
	};

	/** Resolves a history profile's sender settings using the defaults for its codec. */
	FHistoryEncoderSettings MakeHistoryEncoderSettings(const FCodecProfile& Profile);

	/**
	 * Returns the receiver's history capacity in bytes. Built-in codecs use fixed sizes per direction.
	 * Configured profiles reserve space for the sender's pending bytes in addition to the history window and slack.
	 */
	int32 GetHistoryDecoderBytes(const FCodecProfile& Profile, EPacketCompressionDirection Direction);

	/** Storage and compression decisions for one send, with the state needed to undo a pending insertion. */
	struct FPacketHistoryFramePlan
	{
		/** Expanded packet ID, or INDEX_NONE if the reference ID or sequence number is missing. */
		int32 PacketId = INDEX_NONE;

		/** Whether both ends should add this packet to history on delivery. */
		bool bStore = false;

		/** Whether to try compressing against history. The packet can still go out raw. */
		bool bAgainstHistory = false;

		/** Whether this send added a pending entry that needs rollback on abort. */
		bool bPushedPending = false;

	private:
		friend class FPacketHistoryEncoder;

		/** Sender state before the pending insertion. */
		bool bPreviousHasPending = false;
		bool bPreviousHasLastPlanned = false;
		bool bPreviousLastPlannedStore = false;
		int32 PreviousLastPendingId = 0;
		int32 PreviousLastPlannedId = 0;
		int32 PreviousPendingWriteOffset = 0;
	};

	/**
	 * Encodes one direction of a connection using acknowledged Store packets in packet ID order.
	 * The history excludes each packet's termination bit. Serialize sends and delivery notifications for this encoder.
	 */
	class FPacketHistoryEncoder final : public PacketCompression::IPacketEncoder
	{
	public:
		/** Uses the shared codec pool and optionally records packet compression statistics. */
		FPacketHistoryEncoder(FCodecResourcesRef InResources, const FHistoryEncoderSettings& InSettings, bool bInRecordStats = true);
		virtual ~FPacketHistoryEncoder() override;

		UE_NONCOPYABLE(FPacketHistoryEncoder);

		/**
		 * Frames the first PacketBits bits and returns the frame size in bits, or zero on failure.
		 * The sequence number determines the packet ID. A transaction abort rolls back a new pending entry.
		 */
		virtual int32 EncodeOutgoingPacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, bool bMayStore, TArrayView<uint8> Output,
											bool& bOutCompressed, bool& bOutHistory, bool& bOutNoStore) override;

		/** Resolves the delivery notice's sequence number against the newest sent ID. Supply notices in packet ID order. */
		virtual void NotifyPacketDelivery(int32 PacketId, bool bDelivered) override;

		/**
		 * Chooses storage and compression independently. Resends of pending packets keep the original Store decision.
		 * Pass the newest sent or current packet ID to expand the sequence number, or INDEX_NONE to disable storage.
		 * Include the notification header and termination bit. In an open transaction, undo new pending entries on abort.
		 */
		FPacketHistoryFramePlan PlanPacket(int32 NewestPacketId, TConstArrayView<uint8> Packet);

		/** Undoes a pending insertion for a canceled send. Undo plans newest first. */
		void UndoPlan(const FPacketHistoryFramePlan& Plan);

		/**
		 * Frames the packet according to Plan. Returns the frame size in bits, or zero on failure.
		 * Compression requires room in Output for the header and LZ4's worst-case block size.
		 */
		int32 EncodePacket(const FPacketHistoryFramePlan& Plan, TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, FScopedCodecState& CodecState,
							TArrayView<uint8> Output) const;

		/** Processes a delivery notice in packet ID order. Only delivered Store packets enter history. */
		void OnPacketNotified(int32 PacketId, bool bDelivered);

		/** The recent history available for the next compression attempt. */
		TConstArrayView<uint8> GetWindow() const;

		/** All retained history bytes, oldest first. */
		TConstArrayView<uint8> GetHistory() const;

		/** Total packets added to history, including packets discarded during compaction. */
		uint32 GetAppendCount() const
		{
			return AppendCount;
		}

		/** Number of times the sender moved the latest window to the start of the buffer. */
		int32 GetRebuildCount() const
		{
			return RebuildCount;
		}

		/** Latest packet ID reported as delivered or lost. History frames carry its sequence number. */
		int32 GetNotifiedId() const
		{
			return NotifiedId;
		}

		/** Number of Store packets awaiting delivery notices. */
		int32 GetPendingPacketCount() const;

		/** Size in bytes of the encoder and all its buffers at full capacity. */
		int64 GetMaxAllocatedBytes() const;

	private:
		struct FPendingPackets;

		bool TryStore(int32 NewestPacketId, TConstArrayView<uint8> Packet, FPacketHistoryFramePlan& Plan);
		void Append(TConstArrayView<uint8> Bytes);
		int32 GetBufferBytes() const;

		FCodecResourcesRef Resources;
		FHistoryEncoderSettings Settings;

		/** LZ4 needs a contiguous dictionary, so the history stays in a linear buffer. */
		TArray<uint8> History;
		int32 HistoryEnd = 0;

		/** HC index over the retained history. */
		TUniquePtr<LZ4_streamHC_u> HistoryIndex;

		/** Temporary output for HC compression used only to update the index. */
		TArray<uint8> InsertScratch;

		/** Optional incremental index for the fast encoder. */
		TUniquePtr<LZ4_stream_u> FastHistoryIndex;

		TUniquePtr<FPendingPackets> Pending;

		uint32 AppendCount = 0;
		int32 RebuildCount = 0;
		bool bRecordStats = true;

		/** History includes all delivered Store packets through this ID. */
		int32 NotifiedId = 0;
		bool bHasNotified = false;

		/** ID of the most recent pending insertion, even after the packet leaves the queue. */
		int32 LastPendingId = 0;
		bool bHasPending = false;

		/** Latest planned packet ID and its Store decision for repeat sends. */
		int32 LastPlannedId = 0;
		bool bHasLastPlanned = false;
		bool bLastPlannedStore = false;

		/** Highest packet ID inferred from outgoing sequence numbers. */
		int32 NewestSentId = 0;
		bool bHasSentId = false;

		UE_MT_DECLARE_RW_ACCESS_DETECTOR(AccessDetector);
	};

	/**
	 * Decodes one direction of a connection using acknowledged Store packets. Serialize decoding and acknowledgement.
	 * A frame whose window was trimmed yields Drop. A frame showing that the two histories differ yields Corrupt, which closes the connection.
	 * Invalid frames yield Malformed.
	 */
	class FPacketHistoryDecoder final : public PacketCompression::IPacketDecoder
	{
	public:
		/** Sets the history capacity in bytes and optionally enables packet compression statistics. */
		explicit FPacketHistoryDecoder(int32 InCapacity, bool bInRecordStats = true);
		virtual ~FPacketHistoryDecoder() override;

		UE_NONCOPYABLE(FPacketHistoryDecoder);

		/**
		 * Decodes a frame into Scratch or returns a view of the raw payload. Raw packets retain their bit count.
		 * Compressed frames require whole bytes. Their decoded size includes any bits after the termination bit.
		 */
		virtual PacketCompression::EPacketHistoryDecodeResult DecodeIncomingPacket(int32 LastPacketId, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch,
																TConstArrayView<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed, bool& bOutHistory) override;

		/** Records the accepted packet for future frames unless it was marked NoStore. */
		virtual void NotifyIncomingPacketAccepted(int32 PacketId, TConstArrayView<uint8> PacketBytes) override;

		/**
		 * Decodes a whole-byte frame using LastPacketId to expand the notified sequence number.
		 * OutPacket borrows the raw payload from Packet or the decompressed bytes from CodecState.
		 */
		PacketCompression::EPacketHistoryDecodeResult DecodePacket(int32 LastPacketId, TConstArrayView<uint8> Packet, FScopedCodecState& CodecState, TConstArrayView<uint8>& OutPacket,
												bool& bOutCompressed, bool& bOutHistory);

		/** Adds an acknowledged Store packet to history. Supply the bytes before the termination bit, with unused bits cleared. */
		void OnPacketAcknowledged(int32 PacketId, TConstArrayView<uint8> PacketBytes);

#if WITH_DEV_AUTOMATION_TESTS
		/** Copies the dictionary used for the last successful History decode, or returns an empty array if it was trimmed. */
		TArray<uint8> GetLastDictionaryForTests() const;

		/**
		 * Returns retained bytes through the last entry at or before PacketId, or an empty view if none remains.
		 * OutAppendCount includes earlier packets even if their bytes were trimmed.
		 */
		TConstArrayView<uint8> GetHistoryUpToForTests(int32 PacketId, uint32& OutAppendCount) const;
#endif

		/** All retained bytes, including packets the sender may still consider pending. */
		TConstArrayView<uint8> GetHistory() const;

		/** Total packets appended since creation, including trimmed packets. */
		uint32 GetAppendCount() const
		{
			return AppendCount;
		}

		/** Number of times the receiver discarded old bytes to make room for new packets. */
		int32 GetCompactionCount() const
		{
			return CompactionCount;
		}

		/** Size in bytes of the decoder and all its buffers at full capacity. */
		int64 GetMaxAllocatedBytes() const;

		/** Maximum number of history bytes the decoder retains. */
		int32 GetCapacity() const
		{
			return Capacity;
		}

	private:
		/** End of an acknowledged packet in the history before trimming. */
		struct FEntry
		{
			int32 PacketId;

			/** Zero-based position among all packets added to history. */
			uint32 Ordinal;

			/** Cumulative byte count through this packet, including trimmed bytes. */
			uint64 EndTotal;
		};

		PacketCompression::EPacketHistoryDecodeResult Decode(int32 LastPacketId, TConstArrayView<uint8> Packet, TArrayView<uint8> Scratch, TConstArrayView<uint8>& OutPacket,
											bool& bOutHistory);

		PacketCompression::EPacketHistoryDecodeResult DecodeInto(int32 LastPacketId, TConstArrayView<uint8> Packet, TArrayView<uint8> Scratch, TConstArrayView<uint8>& OutPacket,
												bool& bOutCompressed, bool& bOutHistory);
		void Append(int32 PacketId, TConstArrayView<uint8> Bytes);

		void Compact(int32 NumNewBytes);

		int32 FindNewestEntry(int32 PacketId) const;

		const FEntry& GetEntry(int32 EntryIdx) const;
		void PopEntry();

		int32 Capacity = 0;

		/** Retained bytes in the half-open range [TrimmedTotal, EndTotal). */
		TArray<uint8> History;
		uint64 TrimmedTotal = 0;
		uint64 EndTotal = 0;

		/** Circular buffer of packet boundaries in packet ID order. */
		TArray<FEntry> Entries;
		int32 FirstEntry = 0;
		int32 NumEntries = 0;
		bool bEntriesTrimmed = false;

		uint32 AppendCount = 0;
		int32 CompactionCount = 0;
		bool bRecordStats = true;

		/** One NoStore bit per sequence number, saved at decode time for acknowledgement. */
		uint64 NoStoreBits[256] = {};

#if WITH_DEV_AUTOMATION_TESTS
		uint64 LastDictionaryStartForTests = 0;
		uint64 LastDictionaryEndForTests = 0;
#endif

		UE_MT_DECLARE_RW_ACCESS_DETECTOR(AccessDetector);
	};
}
