// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PacketCompressionHistory.h"

#include "AutoRTFM.h"
#include "EngineLogs.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMath.h"
#include "HAL/UnrealMemory.h"
#include "Hash/xxhash.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Net/NetPacketNotify.h"
#include "Net/PacketCompression.h"
#include "PacketCompressionLZ4.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/CoreNet.h"

#include "Compression/LZ4Dictionary.h"
#include "Compression/lz4.h"
#include "Compression/lz4hc.h"

namespace UE::Net::LZ4PacketCodec::Private
{
	static int32 HistoryDefaultHCLevel = 4;
	static FAutoConsoleVariableRef CVarHistoryDefaultHCLevel(
		TEXT("net.PacketCompression.History.DefaultHCLevel"),
		HistoryDefaultHCLevel,
		TEXT("The LZ4 HC level (3 to 12) of the LZ4HCHist codec and of LZ4HCHist profiles which set no HCLevel. Read when an encoder is created."));

	static int32 HistorySenderBufferBytes = 256 * 1024;
	static FAutoConsoleVariableRef CVarHistorySenderBufferBytes(
		TEXT("net.PacketCompression.History.SenderBufferBytes"),
		HistorySenderBufferBytes,
		TEXT("The linear history buffer of each sender of the LZ4HCHist codec and of LZ4HCHist profiles which set no SenderBufferBytes, at least 131072. ")
		TEXT("A smaller buffer saves memory, and rebuilds the history index more often. Read when an encoder is created."));

	static int32 HistoryLZ4WindowBytes = 4 * 1024;
	static FAutoConsoleVariableRef CVarHistoryLZ4WindowBytes(
		TEXT("net.PacketCompression.History.LZ4WindowBytes"),
		HistoryLZ4WindowBytes,
		TEXT("The newest history (at most 65536 bytes) which an LZ4Hist sender without an index loads before each packet, unless its profile sets ")
		TEXT("LZ4WindowBytes. A larger window compresses slightly better and costs more sender CPU for each packet. Read when an encoder is created."));

	static bool bHistoryLZ4Index = true;
	static FAutoConsoleVariableRef CVarHistoryLZ4Index(
		TEXT("net.PacketCompression.History.LZ4Index"),
		bHistoryLZ4Index,
		TEXT("LZ4Hist senders whose profile sets no LZ4Index: whether each connection keeps an index of its history, extended as packets join it, which ")
		TEXT("each packet is compressed against (matches reach back 64 KB). 0 loads the newest LZ4WindowBytes of the history before each packet instead, ")
		TEXT("which costs more sender CPU. Read when an encoder is created."));

	static int32 HistoryMaxPendingBytes = 64 * 1024;
	static FAutoConsoleVariableRef CVarHistoryMaxPendingBytes(
		TEXT("net.PacketCompression.History.MaxPendingBytes"),
		HistoryMaxPendingBytes,
		TEXT("The most bytes (at most 65536) of sent packets which a sender of the bare history codecs (LZ4HCHist, LZ4Hist) keeps until their notification. ")
		TEXT("Packets beyond it are kept out of the history. A profile's MaxPendingBytes, which sizes its receivers, replaces it. Read when an encoder is created."));

	static int32 HistoryMaxPendingPackets = 256;
	static FAutoConsoleVariableRef CVarHistoryMaxPendingPackets(
		TEXT("net.PacketCompression.History.MaxPendingPackets"),
		HistoryMaxPendingPackets,
		TEXT("The most sent packets (at most 256) which a history codec sender whose profile sets no MaxPendingPackets keeps until their notification. ")
		TEXT("Packets beyond it are kept out of the history. Read when an encoder is created."));

#if !UE_BUILD_SHIPPING
	static bool bHistoryVerifyHistory = false;
	static FAutoConsoleVariableRef CVarHistoryVerifyHistory(
		TEXT("net.PacketCompression.History.VerifyHistory"),
		bHistoryVerifyHistory,
		TEXT("Senders of the history codecs (LZ4HCHist, LZ4Hist), for debugging: each History frame also carries a hash of the history window it ")
		TEXT("was compressed against, which the receiver compares with its own. A mismatch is logged with the packet id and both hashes, and closes ")
		TEXT("the connection. Receivers check such frames whatever this says. Read for each packet. Not in shipping builds."));
#endif

	static_assert(MaxPendingPacketsLimit == FNetPacketNotify::MaxSequenceHistoryLength, "A sender keeps at most one pending packet per sequence number which a notification can report.");

	/** The LZ4Hist sender buffer of the built-in codec and of profiles that set no SenderBufferBytes. */
	static constexpr int32 DefaultFastSenderBufferBytes = 2 * MaxWindowBytes;

	static constexpr int32 MaxHistoryPacketBytes = MAX_PACKET_SIZE;

	/** Extra history reserved for late packets. */
	static constexpr int32 DecoderSlackBytes = 32 * 1024;

	/** Minimum free space left after compaction and the pending append. */
	static constexpr int32 DecoderCompactionMarginBytes = 32 * 1024;

	static constexpr int32 ClientToServerDecoderBytes = 200 * 1024;
	static constexpr int32 ServerToClientDecoderBytes = 256 * 1024;

	static_assert(ClientToServerDecoderBytes - DecoderCompactionMarginBytes - MaxHistoryPacketBytes >= MaxWindowBytes + MaxPendingBytesLimit + DecoderSlackBytes,
					"After a compaction, a decoder must still hold the window of the newest packet the sender may reference, the packets the sender may be waiting to be notified of, and the slack.");

	static constexpr int32 GetProfileDecoderBytes(int32 MaxPendingBytes)
	{
		return MaxWindowBytes + MaxPendingBytes + DecoderSlackBytes + DecoderCompactionMarginBytes + MaxHistoryPacketBytes;
	}

	static_assert(GetProfileDecoderBytes(MaxPendingBytesLimit) <= ClientToServerDecoderBytes, "A profile's receiver never holds more than the bare codecs' receivers.");

	static constexpr int32 MaxDecoderEntries = 4096;

	static constexpr uint32 SequenceMask = (1u << FNetPacketNotify::SequenceNumberBits) - 1;

	static_assert(FNetPacketNotify::SequenceNumberBits == 14, "A History frame holds a 14 bit notified packet id.");

	/** Returns the latest packet ID at or before ReferenceId with sequence number Seq. */
	static int32 ExpandPacketId(int32 ReferenceId, uint32 Seq)
	{
		return ReferenceId - static_cast<int32>((static_cast<uint32>(ReferenceId) - Seq) & SequenceMask);
	}

	/** Returns the packet ID nearest to ReferenceId with sequence number Seq. Ties favor the older ID. */
	static int32 ExpandNearestPacketId(int32 ReferenceId, uint32 Seq)
	{
		const int32 Delta = static_cast<int32>((Seq - static_cast<uint32>(ReferenceId)) & SequenceMask);

		return ReferenceId + (Delta > static_cast<int32>(SequenceMask / 2) ? Delta - static_cast<int32>(SequenceMask + 1) : Delta);
	}

	/**
	 * Returns the byte count before the termination bit, rounded up, or zero if the last byte has no set bit.
	 * For nonempty history data, OutLastByte holds the final byte with any termination bit cleared.
	 */
	static int32 GetHistoryBytes(TConstArrayView<uint8> Packet, uint8& OutLastByte)
	{
		if (Packet.Num() <= 0 || Packet.Last() == 0)
		{
			return 0;
		}

		const int32 NumBits = ((Packet.Num() - 1) * 8) + static_cast<int32>(FPlatformMath::FloorLog2(Packet.Last()));
		const int32 NumBytes = (NumBits + 7) >> 3;
		const uint32 PartialBits = static_cast<uint32>(NumBits & 7);

		if (NumBytes > 0)
		{
			OutLastByte = PartialBits != 0 ? static_cast<uint8>(Packet[NumBytes - 1] & ((1u << PartialBits) - 1)) : Packet[NumBytes - 1];
		}

		return NumBytes;
	}

	static uint32 HashHistoryWindow(TConstArrayView<uint8> Window)
	{
		return static_cast<uint32>(FXxHash64::HashBuffer(Window.GetData(), Window.Num()).Hash);
	}
}

namespace UE::Net::LZ4PacketCodec
{
	FHistoryEncoderSettings MakeHistoryEncoderSettings(const FCodecProfile& Profile)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		check(IsHistoryKind(Profile.Kind));

		FHistoryEncoderSettings Settings;
		const bool bHC = Profile.Kind == ELZ4CodecKind::LZ4HCHist;

		Settings.Encoder = bHC ? ELZ4Encoder::HC : ELZ4Encoder::Fast;
		Settings.HCLevel = FMath::Clamp(Profile.HCLevel.Get(HistoryDefaultHCLevel), LZ4HC_CLEVEL_MIN, LZ4HC_CLEVEL_MAX);
		Settings.BufferBytes = bHC ? FMath::Clamp(Profile.SenderBufferBytes.Get(HistorySenderBufferBytes), MinHCSenderBufferBytes, MaxSenderBufferBytes) :
								FMath::Clamp(Profile.SenderBufferBytes.Get(DefaultFastSenderBufferBytes), MinFastSenderBufferBytes, MaxSenderBufferBytes);
		Settings.bLZ4Index = !bHC && Profile.LZ4Index.Get(bHistoryLZ4Index);
		Settings.LZ4WindowBytes = FMath::Clamp(Profile.LZ4WindowBytes.Get(HistoryLZ4WindowBytes), 1, MaxWindowBytes);
		Settings.MaxPendingBytes = FMath::Clamp(Profile.bBuiltIn ? HistoryMaxPendingBytes : Profile.MaxPendingBytes, MinPendingBytes, MaxPendingBytesLimit);
		Settings.MaxPendingPackets = FMath::Clamp(Profile.MaxPendingPackets.Get(HistoryMaxPendingPackets), 1, MaxPendingPacketsLimit);

		return Settings;
	}

	int32 GetHistoryDecoderBytes(const FCodecProfile& Profile, EPacketCompressionDirection Direction)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		if (Profile.bBuiltIn)
		{
			return Direction == EPacketCompressionDirection::ServerToClient ? ServerToClientDecoderBytes : ClientToServerDecoderBytes;
		}

		return GetProfileDecoderBytes(FMath::Clamp(Profile.MaxPendingBytes, MinPendingBytes, MaxPendingBytesLimit));
	}

	/** Stores pending packets in ID order. Each entry points to a contiguous span in the circular byte buffer. */
	struct FPacketHistoryEncoder::FPendingPackets
	{
		/** Location of one unacknowledged packet in the byte buffer. */
		struct FEntry
		{
			int32 PacketId;
			int32 Offset;
			int32 NumBytes;
		};

		FPendingPackets(int32 InMaxBytes, int32 InMaxPackets)
		{
			Bytes.SetNumUninitialized(InMaxBytes);
			Entries.SetNumUninitialized(InMaxPackets);
		}

		const FEntry& PeekFirst() const
		{
			return Entries[FirstEntry];
		}

		const FEntry& PeekLast() const
		{
			return Entries[(FirstEntry + NumEntries - 1) % Entries.Num()];
		}

		TConstArrayView<uint8> GetBytes(const FEntry& Entry) const
		{
			return MakeArrayView(Bytes.GetData() + Entry.Offset, Entry.NumBytes);
		}

		bool Contains(int32 PacketId) const
		{
			for (int32 EntryIdx=NumEntries - 1; EntryIdx>=0; EntryIdx--)
			{
				const int32 EntryPacketId = Entries[(FirstEntry + EntryIdx) % Entries.Num()].PacketId;

				if (EntryPacketId - PacketId <= 0)
				{
					return EntryPacketId == PacketId;
				}
			}

			return false;
		}

		/** Queues the first NumBytes of Packet with the final byte replaced by LastByte. Returns false if the packet cannot fit contiguously. */
		bool TryPush(int32 PacketId, TConstArrayView<uint8> Packet, int32 NumBytes, uint8 LastByte)
		{
			check(NumBytes > 0 && NumBytes <= Packet.Num());

			if (NumEntries == Entries.Num() || NumBytes > Bytes.Num())
			{
				return false;
			}

			int32 Offset = 0;

			if (NumEntries > 0)
			{
				const int32 ReadOffset = Entries[FirstEntry].Offset;

				if (WriteOffset > ReadOffset)
				{
					if (WriteOffset + NumBytes <= Bytes.Num())
					{
						Offset = WriteOffset;
					}
					else if (NumBytes >= ReadOffset)
					{
						return false;
					}
				}
				else if (WriteOffset + NumBytes < ReadOffset)
				{
					Offset = WriteOffset;
				}
				else
				{
					return false;
				}
			}

			FMemory::Memcpy(Bytes.GetData() + Offset, Packet.GetData(), NumBytes - 1);
			Bytes[Offset + NumBytes - 1] = LastByte;

			Entries[(FirstEntry + NumEntries) % Entries.Num()] = { PacketId, Offset, NumBytes };
			NumEntries++;
			WriteOffset = Offset + NumBytes;
			NumBytesUsed += NumBytes;

			return true;
		}

		void PopFirst()
		{
			check(NumEntries > 0);

			NumBytesUsed -= Entries[FirstEntry].NumBytes;
			FirstEntry = (FirstEntry + 1) % Entries.Num();
			NumEntries--;
		}

		/** Rolls back the newest insertion, including any wrap at the end of the buffer. */
		void PopLast(int32 PreviousWriteOffset)
		{
			check(NumEntries > 0);

			NumBytesUsed -= PeekLast().NumBytes;
			NumEntries--;
			WriteOffset = PreviousWriteOffset;
		}

		TArray<uint8> Bytes;
		TArray<FEntry> Entries;
		int32 FirstEntry = 0;
		int32 NumEntries = 0;
		int32 WriteOffset = 0;
		int32 NumBytesUsed = 0;
	};

	FPacketHistoryEncoder::FPacketHistoryEncoder(FCodecResourcesRef InResources, const FHistoryEncoderSettings& InSettings, bool bInRecordStats)
		: Resources(MoveTemp(InResources))
		, Settings(InSettings)
		, bRecordStats(bInRecordStats)
	{
		check(Settings.BufferBytes >= Private::MaxWindowBytes + Private::MaxHistoryPacketBytes && Settings.MaxPendingBytes >= Private::MaxHistoryPacketBytes &&
				Settings.MaxPendingPackets > 0);
	}

	FPacketHistoryEncoder::~FPacketHistoryEncoder() = default;

	int32 FPacketHistoryEncoder::GetBufferBytes() const
	{
		return Settings.BufferBytes;
	}

	bool FPacketHistoryEncoder::TryStore(int32 NewestPacketId, TConstArrayView<uint8> Packet, FPacketHistoryFramePlan& Plan)
	{
		FNetPacketNotify::SequenceNumberT Seq;

		if (NewestPacketId == INDEX_NONE || !FNetPacketNotify::PeekSequence(Packet, Seq))
		{
			return false;
		}

		const int32 PacketId = Private::ExpandPacketId(NewestPacketId, Seq.Get());

		Plan.PacketId = PacketId;

		if (bHasNotified && PacketId - NotifiedId <= 0)
		{
			return false;
		}

		if (bHasLastPlanned && PacketId == LastPlannedId)
		{
			return bLastPlannedStore;
		}

		if (bHasPending && (PacketId == LastPendingId || (PacketId - LastPendingId < 0 && Pending.IsValid() && Pending->Contains(PacketId))))
		{
			return true;
		}

		// A late send must not turn an earlier NoStore decision into Store.
		if (bHasLastPlanned && PacketId - LastPlannedId < 0)
		{
			return false;
		}

		Plan.bPreviousHasLastPlanned = bHasLastPlanned;
		Plan.PreviousLastPlannedId = LastPlannedId;
		Plan.bPreviousLastPlannedStore = bLastPlannedStore;

		bHasLastPlanned = true;
		LastPlannedId = PacketId;
		bLastPlannedStore = false;

		if (bHasPending && PacketId - LastPendingId < 0)
		{
			return false;
		}

		uint8 LastByte = 0;
		const int32 NumBytes = Private::GetHistoryBytes(Packet, LastByte);

		if (NumBytes <= 0 || NumBytes > Private::MaxHistoryPacketBytes)
		{
			return false;
		}

		if (!Pending.IsValid())
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			Pending = MakeUnique<FPendingPackets>(Settings.MaxPendingBytes, Settings.MaxPendingPackets);
		}

		const int32 PreviousWriteOffset = Pending->WriteOffset;

		if (!Pending->TryPush(PacketId, Packet, NumBytes, LastByte))
		{
			return false;
		}

		Plan.bPushedPending = true;
		Plan.bPreviousHasPending = bHasPending;
		Plan.PreviousLastPendingId = LastPendingId;
		Plan.PreviousPendingWriteOffset = PreviousWriteOffset;

		LastPendingId = PacketId;
		bHasPending = true;
		bLastPlannedStore = true;

		if (bRecordStats)
		{
			CSV_CUSTOM_STAT(PacketCompression, PendingBytes, Pending->NumBytesUsed, ECsvCustomStatOp::Max);
		}

		return true;
	}

	FPacketHistoryFramePlan FPacketHistoryEncoder::PlanPacket(int32 NewestPacketId, TConstArrayView<uint8> Packet)
	{
		UE_MT_SCOPED_WRITE_ACCESS(AccessDetector);

		FPacketHistoryFramePlan Plan;

		Plan.bStore = TryStore(NewestPacketId, Packet, Plan);
		Plan.bAgainstHistory = AppendCount > 0;

		return Plan;
	}

	void FPacketHistoryEncoder::UndoPlan(const FPacketHistoryFramePlan& Plan)
	{
		UE_MT_SCOPED_WRITE_ACCESS(AccessDetector);

		if (!Plan.bPushedPending)
		{
			return;
		}

		if (Pending.IsValid() && Pending->NumEntries > 0 && Pending->PeekLast().PacketId == Plan.PacketId)
		{
			Pending->PopLast(Plan.PreviousPendingWriteOffset);
		}

		LastPendingId = Plan.PreviousLastPendingId;
		bHasPending = Plan.bPreviousHasPending;
		LastPlannedId = Plan.PreviousLastPlannedId;
		bHasLastPlanned = Plan.bPreviousHasLastPlanned;
		bLastPlannedStore = Plan.bPreviousLastPlannedStore;
	}

	int32 FPacketHistoryEncoder::EncodePacket(const FPacketHistoryFramePlan& Plan, TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits,
												FScopedCodecState& CodecState, TArrayView<uint8> Output) const
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		UE_MT_SCOPED_READ_ACCESS(AccessDetector);

		const int32 PacketBytes = FMath::DivideAndRoundUp(PacketBits, 8);

		if (PacketBits <= 0 || PacketBytes > Packet.Num())
		{
			return 0;
		}

		const TConstArrayView<uint8> PacketData = Packet.Left(PacketBytes);
		const uint8 NoStoreFlag = Plan.bStore ? 0 : FrameNoStoreFlag;
		const uint8 RawFrameByte = static_cast<uint8>(EFrameKind::Raw) | NoStoreFlag;
		const ELZ4Encoder Encoder = Settings.Encoder;
		const int32 HCLevel = Settings.HCLevel;
		FLZ4CompressDictionary Dictionary;

		auto Compress = [&CodecState, Encoder, HCLevel, &Dictionary, PacketData](TArrayView<uint8> Dest)
			{
				return CompressBlock(CodecState, Encoder, HCLevel, Dictionary, PacketData, Dest);
			};

		if (Plan.bAgainstHistory && HistoryEnd > 0)
		{
#if !UE_BUILD_SHIPPING
			const bool bVerifyHistory = bHistoryVerifyHistory;
#else
			constexpr bool bVerifyHistory = false;
#endif
			const uint32 NotifiedSeq = static_cast<uint32>(NotifiedId) & SequenceMask;
			uint8 Header[HistoryFrameHeaderBytes + HistoryFrameVerifyBytes] =
			{
				static_cast<uint8>(static_cast<uint8>(EFrameKind::History) | NoStoreFlag | ((AppendCount & FrameCheckMask) << FrameCheckShift) |
									(bVerifyHistory ? FrameVerifyHistoryFlag : 0)),
				static_cast<uint8>(NotifiedSeq & 0xFF),
				static_cast<uint8>(NotifiedSeq >> 8),
			};
			int32 HeaderBytes = HistoryFrameHeaderBytes;

			if (bVerifyHistory)
			{
				const TConstArrayView<uint8> Window = GetHistory().Right(MaxWindowBytes);
				const uint32 WindowHash = HashHistoryWindow(Window);
				FNetPacketNotify::SequenceNumberT Seq;
				const uint32 PacketSeq = FNetPacketNotify::PeekSequence(PacketData, Seq) ? Seq.Get() : 0xFFFF;

				for (int32 ByteIdx = 0; ByteIdx < 4; ByteIdx++)
				{
					Header[HistoryFrameHeaderBytes + ByteIdx] = static_cast<uint8>(WindowHash >> (ByteIdx * 8));
				}

				Header[HistoryFrameHeaderBytes + 4] = static_cast<uint8>(PacketSeq & 0xFF);
				Header[HistoryFrameHeaderBytes + 5] = static_cast<uint8>(PacketSeq >> 8);
				HeaderBytes += HistoryFrameVerifyBytes;
			}

			if (Encoder == ELZ4Encoder::HC)
			{
				Dictionary.HCStream = HistoryIndex.Get();
			}
			else if (FastHistoryIndex.IsValid())
			{
				Dictionary.FastStream = FastHistoryIndex.Get();
			}
			else
			{
				Dictionary.FastBytes = GetWindow();
			}

			return FramePacket(PacketData, PacketBits, MaxFramedBits, Output, MakeArrayView(Header, HeaderBytes), RawFrameByte, Compress);
		}

		const uint8 Header[] = { static_cast<uint8>(static_cast<uint8>(EFrameKind::Block) | NoStoreFlag) };

		return FramePacket(PacketData, PacketBits, MaxFramedBits, Output, Header, RawFrameByte, Compress);
	}

	int32 FPacketHistoryEncoder::EncodeOutgoingPacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, bool bMayStore, TArrayView<uint8> Output,
														bool& bOutCompressed, bool& bOutHistory, bool& bOutNoStore)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		const TConstArrayView<uint8> PacketData = Packet.Left(FMath::DivideAndRoundUp(PacketBits, 8));
		FNetPacketNotify::SequenceNumberT Seq;
		int32 NewestPacketId = INDEX_NONE;

		if (FNetPacketNotify::PeekSequence(PacketData, Seq))
		{
			const int32 PacketId = bHasSentId ? Private::ExpandNearestPacketId(NewestSentId, Seq.Get()) : static_cast<int32>(Seq.Get());

			NewestSentId = bHasSentId ? FMath::Max(NewestSentId, PacketId) : PacketId;
			bHasSentId = true;
			NewestPacketId = bMayStore ? NewestSentId : INDEX_NONE;
		}

		const FPacketHistoryFramePlan Plan = PlanPacket(NewestPacketId, PacketData);

		if (Plan.bPushedPending)
		{
			AutoRTFM::OnAbort<AutoRTFM::EOpenBehavior::SameAsClosed>([this, Plan]()
				{
					UndoPlan(Plan);
				});
		}

		FScopedCodecState CodecState(*Resources, 0);
		const int32 FramedBits = EncodePacket(Plan, PacketData, PacketBits, MaxFramedBits, CodecState, Output);
		const uint8 FrameByte = FramedBits > 0 ? Output[0] : 0;

		bOutCompressed = GetFrameKind(FrameByte) != EFrameKind::Raw;
		bOutHistory = GetFrameKind(FrameByte) == EFrameKind::History;
		bOutNoStore = (FrameByte & FrameNoStoreFlag) != 0;

		return FramedBits;
	}

	void FPacketHistoryEncoder::NotifyPacketDelivery(int32 PacketId, bool bDelivered)
	{
		const uint32 Seq = static_cast<uint32>(PacketId) & Private::SequenceMask;

		OnPacketNotified(bHasSentId ? Private::ExpandPacketId(NewestSentId, Seq) : PacketId, bDelivered);
	}

	void FPacketHistoryEncoder::Append(TConstArrayView<uint8> Bytes)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		CSV_SCOPED_TIMING_STAT_EXCLUSIVE_CONDITIONAL(PacketCompressionOutHistoryAppend, bRecordStats);

		const int32 BufferBytes = GetBufferBytes();

		check(Bytes.Num() > 0 && Bytes.Num() <= MaxHistoryPacketBytes);

		if (History.Num() == 0)
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			History.SetNumUninitialized(BufferBytes);

			if (Settings.Encoder == ELZ4Encoder::HC)
			{
				HistoryIndex = MakeUnique<LZ4_streamHC_t>();
				LZ4_initStreamHC(HistoryIndex.Get(), sizeof(LZ4_streamHC_t));
				LZ4_resetStreamHC_fast(HistoryIndex.Get(), 1);
				InsertScratch.SetNumUninitialized(LZ4_COMPRESSBOUND(MaxHistoryPacketBytes));
			}
			else if (Settings.bLZ4Index)
			{
				FastHistoryIndex = MakeUnique<LZ4_stream_t>();
				UE::Compression::LZ4::ResetHistoryIndex(FastHistoryIndex.Get(), History.GetData());
			}
		}

		if (HistoryEnd + Bytes.Num() > BufferBytes)
		{
			const int32 KeptBytes = FMath::Min(HistoryEnd, MaxWindowBytes);

			FMemory::Memmove(History.GetData(), History.GetData() + HistoryEnd - KeptBytes, KeptBytes);
			HistoryEnd = KeptBytes;

			if (HistoryIndex.IsValid())
			{
				LZ4_loadDictHC(HistoryIndex.Get(), reinterpret_cast<const char*>(History.GetData()), KeptBytes);
			}

			if (FastHistoryIndex.IsValid())
			{
				UE::Compression::LZ4::ResetHistoryIndex(FastHistoryIndex.Get(), History.GetData());
				UE::Compression::LZ4::ExtendHistoryIndex(FastHistoryIndex.Get(), History.GetData(), KeptBytes);
			}

			RebuildCount++;

			if (bRecordStats)
			{
				CSV_CUSTOM_STAT(PacketCompression, HistoryRebuilds, 1, ECsvCustomStatOp::Accumulate);
			}
		}

		uint8* AppendedBytes = History.GetData() + HistoryEnd;

		FMemory::Memcpy(AppendedBytes, Bytes.GetData(), Bytes.Num());

		if (HistoryIndex.IsValid())
		{
			// Compressing the appended bytes updates the HC index. Only the index is needed.
			LZ4_compress_HC_continue(HistoryIndex.Get(), reinterpret_cast<const char*>(AppendedBytes), reinterpret_cast<char*>(InsertScratch.GetData()), Bytes.Num(),
										InsertScratch.Num());
		}

		HistoryEnd += Bytes.Num();
		AppendCount++;

		if (FastHistoryIndex.IsValid())
		{
			UE::Compression::LZ4::ExtendHistoryIndex(FastHistoryIndex.Get(), History.GetData(), HistoryEnd);
		}

		if (bRecordStats)
		{
			CSV_CUSTOM_STAT(PacketCompression, OutHistoryAppends, 1, ECsvCustomStatOp::Accumulate);
			CSV_CUSTOM_STAT(PacketCompression, OutHistoryBytesInUse, HistoryEnd, ECsvCustomStatOp::Max);
		}
	}

	void FPacketHistoryEncoder::OnPacketNotified(int32 PacketId, bool bDelivered)
	{
		UE_MT_SCOPED_WRITE_ACCESS(AccessDetector);

		NotifiedId = PacketId;
		bHasNotified = true;

		if (!Pending.IsValid())
		{
			return;
		}

		while (Pending->NumEntries > 0 && Pending->PeekFirst().PacketId - PacketId < 0)
		{
			Pending->PopFirst();
		}

		if (Pending->NumEntries > 0 && Pending->PeekFirst().PacketId == PacketId)
		{
			if (bDelivered)
			{
				Append(Pending->GetBytes(Pending->PeekFirst()));
			}

			Pending->PopFirst();
		}
	}

	TConstArrayView<uint8> FPacketHistoryEncoder::GetWindow() const
	{
		const int32 WindowBytes = Settings.Encoder == Private::ELZ4Encoder::HC || FastHistoryIndex.IsValid() ? Private::MaxWindowBytes : Settings.LZ4WindowBytes;

		return GetHistory().Right(WindowBytes);
	}

	TConstArrayView<uint8> FPacketHistoryEncoder::GetHistory() const
	{
		return MakeArrayView(History.GetData(), HistoryEnd);
	}

	int32 FPacketHistoryEncoder::GetPendingPacketCount() const
	{
		return Pending.IsValid() ? Pending->NumEntries : 0;
	}

	int64 FPacketHistoryEncoder::GetMaxAllocatedBytes() const
	{
		int64 Bytes = sizeof(*this) + sizeof(FPendingPackets) + GetBufferBytes() + Settings.MaxPendingBytes + (Settings.MaxPendingPackets * sizeof(FPendingPackets::FEntry));

		if (Settings.Encoder == Private::ELZ4Encoder::HC)
		{
			Bytes += sizeof(LZ4_streamHC_t) + LZ4_COMPRESSBOUND(Private::MaxHistoryPacketBytes);
		}
		else if (Settings.bLZ4Index)
		{
			Bytes += sizeof(LZ4_stream_t);
		}

		return Bytes;
	}

	FPacketHistoryDecoder::FPacketHistoryDecoder(int32 InCapacity, bool bInRecordStats)
		: Capacity(InCapacity)
		, bRecordStats(bInRecordStats)
	{
		static_assert(sizeof(NoStoreBits) * 8 == Private::SequenceMask + 1, "One NoStore bit per sequence number.");

		check(InCapacity >= Private::GetProfileDecoderBytes(Private::MinPendingBytes));
	}

	FPacketHistoryDecoder::~FPacketHistoryDecoder() = default;

	int32 FPacketHistoryDecoder::FindNewestEntry(int32 PacketId) const
	{
		int32 FirstNewerIdx = 0;
		int32 EndIdx = NumEntries;

		while (FirstNewerIdx < EndIdx)
		{
			const int32 MidIdx = (FirstNewerIdx + EndIdx) / 2;

			if (GetEntry(MidIdx).PacketId - PacketId <= 0)
			{
				FirstNewerIdx = MidIdx + 1;
			}
			else
			{
				EndIdx = MidIdx;
			}
		}

		return FirstNewerIdx - 1;
	}

	const FPacketHistoryDecoder::FEntry& FPacketHistoryDecoder::GetEntry(int32 EntryIdx) const
	{
		return Entries[(FirstEntry + EntryIdx) % Private::MaxDecoderEntries];
	}

	void FPacketHistoryDecoder::PopEntry()
	{
		FirstEntry = (FirstEntry + 1) % Private::MaxDecoderEntries;
		NumEntries--;
		bEntriesTrimmed = true;
	}

	TConstArrayView<uint8> FPacketHistoryDecoder::GetHistory() const
	{
		return MakeArrayView(History.GetData(), static_cast<int32>(EndTotal - TrimmedTotal));
	}

	PacketCompression::EPacketHistoryDecodeResult FPacketHistoryDecoder::Decode(int32 LastPacketId, TConstArrayView<uint8> Packet, TArrayView<uint8> Scratch, TConstArrayView<uint8>& OutPacket,
																bool& bOutHistory)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		if (Packet.Num() <= 0 || !IsValidFrameByte(Packet[0], true))
		{
			return PacketCompression::EPacketHistoryDecodeResult::Malformed;
		}

		const EFrameKind Kind = GetFrameKind(Packet[0]);

		if (Kind == EFrameKind::Raw)
		{
			OutPacket = Packet.RightChop(1);

			return PacketCompression::EPacketHistoryDecodeResult::Ok;
		}

		if (Kind == EFrameKind::Block)
		{
			const int32 DecodedBytes = Packet.Num() > 1 ? DecompressBlock(Packet.RightChop(1), Scratch, TConstArrayView<uint8>()) : 0;

			if (DecodedBytes <= 0)
			{
				return PacketCompression::EPacketHistoryDecodeResult::Malformed;
			}

			OutPacket = Scratch.Left(DecodedBytes);

			return PacketCompression::EPacketHistoryDecodeResult::Ok;
		}

		const bool bVerifyFrame = (Packet[0] & FrameVerifyHistoryFlag) != 0;
		const int32 HeaderBytes = HistoryFrameHeaderBytes + (bVerifyFrame ? HistoryFrameVerifyBytes : 0);
		const uint32 NotifiedSeq = static_cast<uint32>(Packet.Num() > HeaderBytes ? Packet[1] | (Packet[2] << 8) : 0xFFFF);

		if (NotifiedSeq > SequenceMask)
		{
			return PacketCompression::EPacketHistoryDecodeResult::Malformed;
		}

		const int32 ReferencedId = ExpandPacketId(LastPacketId, NotifiedSeq);
		const int32 EntryIdx = FindNewestEntry(ReferencedId);

		if (EntryIdx == INDEX_NONE)
		{
			return bEntriesTrimmed ? PacketCompression::EPacketHistoryDecodeResult::Drop : PacketCompression::EPacketHistoryDecodeResult::Corrupt;
		}

		const FEntry& Entry = GetEntry(EntryIdx);

		if (((Entry.Ordinal + 1) & FrameCheckMask) != ((Packet[0] >> FrameCheckShift) & FrameCheckMask))
		{
			return PacketCompression::EPacketHistoryDecodeResult::Corrupt;
		}

		const uint64 DictionaryStart = Entry.EndTotal - FMath::Min<uint64>(Entry.EndTotal, MaxWindowBytes);

		if (DictionaryStart < TrimmedTotal)
		{
			return PacketCompression::EPacketHistoryDecodeResult::Drop;
		}

		const TConstArrayView<uint8> Dictionary = GetHistory().Slice(static_cast<int32>(DictionaryStart - TrimmedTotal), static_cast<int32>(Entry.EndTotal - DictionaryStart));
#if !UE_BUILD_SHIPPING
		if (bVerifyFrame)
		{
			const uint32 SenderHash = static_cast<uint32>(Packet[3]) | (static_cast<uint32>(Packet[4]) << 8) | (static_cast<uint32>(Packet[5]) << 16) |
										(static_cast<uint32>(Packet[6]) << 24);
			const uint32 ReceiverHash = HashHistoryWindow(Dictionary);

			if (SenderHash != ReceiverHash)
			{
				const uint32 PacketSeq = static_cast<uint32>(Packet[7] | (Packet[8] << 8));
				const int32 PacketId = PacketSeq <= SequenceMask ? ExpandNearestPacketId(LastPacketId, PacketSeq) : INDEX_NONE;

				UE_LOGF(LogNet, Error, "History check failed for packet %d, compressed against the history up to packet %d: sender window hash 0x%08X, receiver window hash 0x%08X.",
						PacketId, ReferencedId, SenderHash, ReceiverHash);
				ensureMsgf(false, TEXT("The packet compression histories of the two ends of a connection differ (net.PacketCompression.History.VerifyHistory)."));

				return PacketCompression::EPacketHistoryDecodeResult::Corrupt;
			}
		}
#endif

		const int32 DecodedBytes = DecompressBlock(Packet.RightChop(HeaderBytes), Scratch, Dictionary);

		if (DecodedBytes <= 0)
		{
			return PacketCompression::EPacketHistoryDecodeResult::Malformed;
		}

#if WITH_DEV_AUTOMATION_TESTS
		LastDictionaryStartForTests = DictionaryStart;
		LastDictionaryEndForTests = Entry.EndTotal;
#endif

		OutPacket = Scratch.Left(DecodedBytes);
		bOutHistory = true;

		return PacketCompression::EPacketHistoryDecodeResult::Ok;
	}

	PacketCompression::EPacketHistoryDecodeResult FPacketHistoryDecoder::DecodePacket(int32 LastPacketId, TConstArrayView<uint8> Packet, FScopedCodecState& CodecState,
																	TConstArrayView<uint8>& OutPacket, bool& bOutCompressed, bool& bOutHistory)
	{
		return DecodeInto(LastPacketId, Packet, CodecState.GetScratch(), OutPacket, bOutCompressed, bOutHistory);
	}

	PacketCompression::EPacketHistoryDecodeResult FPacketHistoryDecoder::DecodeInto(int32 LastPacketId, TConstArrayView<uint8> Packet, TArrayView<uint8> Scratch,
																	TConstArrayView<uint8>& OutPacket, bool& bOutCompressed, bool& bOutHistory)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		UE_MT_SCOPED_WRITE_ACCESS(AccessDetector);

		bOutCompressed = false;
		bOutHistory = false;

		const PacketCompression::EPacketHistoryDecodeResult Result = Decode(LastPacketId, Packet, Scratch, OutPacket, bOutHistory);

		if (Result == PacketCompression::EPacketHistoryDecodeResult::Ok)
		{
			FNetPacketNotify::SequenceNumberT Seq;

			if (FNetPacketNotify::PeekSequence(OutPacket, Seq))
			{
				const uint32 SeqValue = Seq.Get();
				const uint64 Bit = uint64(1) << (SeqValue & 63);

				NoStoreBits[SeqValue >> 6] = (Packet[0] & FrameNoStoreFlag) != 0 ? (NoStoreBits[SeqValue >> 6] | Bit) : (NoStoreBits[SeqValue >> 6] & ~Bit);
			}

			bOutCompressed = GetFrameKind(Packet[0]) != EFrameKind::Raw;
		}

		return Result;
	}

	void FPacketHistoryDecoder::Compact(int32 NumNewBytes)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		const uint64 KeepStart = FMath::Max(TrimmedTotal, EndTotal + NumNewBytes + DecoderCompactionMarginBytes - Capacity);

		FMemory::Memmove(History.GetData(), History.GetData() + (KeepStart - TrimmedTotal), EndTotal - KeepStart);
		TrimmedTotal = KeepStart;

		while (NumEntries > 0 && GetEntry(0).EndTotal <= KeepStart)
		{
			PopEntry();
		}

		CompactionCount++;
	}

	void FPacketHistoryDecoder::Append(int32 PacketId, TConstArrayView<uint8> Bytes)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		CSV_SCOPED_TIMING_STAT_EXCLUSIVE_CONDITIONAL(PacketCompressionInHistoryAppend, bRecordStats);

		if (History.Num() == 0)
		{
			LLM_SCOPE_BYTAG(PacketCompressionLZ4);

			History.SetNumUninitialized(Capacity);
			Entries.SetNumUninitialized(MaxDecoderEntries);
		}

		if (EndTotal - TrimmedTotal + Bytes.Num() > static_cast<uint64>(Capacity))
		{
			Compact(Bytes.Num());
		}

		FMemory::Memcpy(History.GetData() + (EndTotal - TrimmedTotal), Bytes.GetData(), Bytes.Num());
		EndTotal += Bytes.Num();

		if (NumEntries == MaxDecoderEntries)
		{
			PopEntry();
		}

		Entries[(FirstEntry + NumEntries) % MaxDecoderEntries] = { PacketId, AppendCount, EndTotal };
		NumEntries++;
		AppendCount++;

		if (bRecordStats)
		{
			CSV_CUSTOM_STAT(PacketCompression, InHistoryAppends, 1, ECsvCustomStatOp::Accumulate);
			CSV_CUSTOM_STAT(PacketCompression, InHistoryBytesInUse, static_cast<int32>(EndTotal - TrimmedTotal), ECsvCustomStatOp::Max);
		}
	}

	PacketCompression::EPacketHistoryDecodeResult FPacketHistoryDecoder::DecodeIncomingPacket(int32 LastPacketId, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch,
																			TConstArrayView<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed, bool& bOutHistory)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		if (PacketBits < FrameBits || Packet.Num() <= 0 || (GetFrameKind(Packet[0]) != EFrameKind::Raw && (PacketBits % 8) != 0))
		{
			bOutCompressed = false;
			bOutHistory = false;
			OutPacketBits = 0;

			return PacketCompression::EPacketHistoryDecodeResult::Malformed;
		}

		const PacketCompression::EPacketHistoryDecodeResult Result = DecodeInto(LastPacketId, Packet, Scratch, OutPacket, bOutCompressed, bOutHistory);

		OutPacketBits = bOutCompressed ? OutPacket.Num() * 8 : PacketBits - FrameBits;

		return Result;
	}

	void FPacketHistoryDecoder::NotifyIncomingPacketAccepted(int32 PacketId, TConstArrayView<uint8> PacketBytes)
	{
		OnPacketAcknowledged(PacketId, PacketBytes);
	}

	void FPacketHistoryDecoder::OnPacketAcknowledged(int32 PacketId, TConstArrayView<uint8> PacketBytes)
	{
		using namespace UE::Net::LZ4PacketCodec::Private;

		UE_MT_SCOPED_WRITE_ACCESS(AccessDetector);

		const uint32 Seq = static_cast<uint32>(PacketId) & SequenceMask;
		const bool bNoStore = ((NoStoreBits[Seq >> 6] >> (Seq & 63)) & 1) != 0;

		if (!bNoStore && PacketBytes.Num() > 0 && PacketBytes.Num() <= MaxHistoryPacketBytes)
		{
			Append(PacketId, PacketBytes);
		}
	}

#if WITH_DEV_AUTOMATION_TESTS
	TArray<uint8> FPacketHistoryDecoder::GetLastDictionaryForTests() const
	{
		LLM_SCOPE_BYTAG(PacketCompressionLZ4);

		if (LastDictionaryStartForTests < TrimmedTotal || LastDictionaryEndForTests > EndTotal)
		{
			return TArray<uint8>();
		}

		return TArray<uint8>(GetHistory().Slice(static_cast<int32>(LastDictionaryStartForTests - TrimmedTotal),
												static_cast<int32>(LastDictionaryEndForTests - LastDictionaryStartForTests)));
	}

	TConstArrayView<uint8> FPacketHistoryDecoder::GetHistoryUpToForTests(int32 PacketId, uint32& OutAppendCount) const
	{
		const int32 EntryIdx = FindNewestEntry(PacketId);

		OutAppendCount = 0;

		if (EntryIdx == INDEX_NONE)
		{
			return TConstArrayView<uint8>();
		}

		const FEntry& Entry = GetEntry(EntryIdx);

		OutAppendCount = Entry.Ordinal + 1;

		return GetHistory().Left(static_cast<int32>(Entry.EndTotal - TrimmedTotal));
	}
#endif

	int64 FPacketHistoryDecoder::GetMaxAllocatedBytes() const
	{
		return sizeof(*this) + Capacity + (Private::MaxDecoderEntries * sizeof(FEntry));
	}
}
