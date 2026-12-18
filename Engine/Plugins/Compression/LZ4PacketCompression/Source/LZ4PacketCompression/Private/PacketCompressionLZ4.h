// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/LowLevelMemTracker.h"
#include "Misc/Optional.h"
#include "Net/PacketCompressionTypes.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/CoreNet.h"

LLM_DECLARE_TAG(PacketCompressionLZ4);

union LZ4_stream_u;
union LZ4_streamHC_u;

namespace UE::Net::LZ4PacketCodec::Private
{
	struct FCodecState;
	struct FLZ4Dictionary;
	struct FLZ4DictionaryIndex;
	class FCodecResources;
}

namespace UE::Net::LZ4PacketCodec
{
	/**
	 * Each profile registers one codec kind and its settings under the profile name.
	 * LZ4, LZ4HCHist and LZ4Hist also register under their own names with their cvar defaults. Dictionary codecs require a profile.
	 * All kinds try a raw frame with a one-byte header if the compressed frame is too large or saves no space.
	 * If neither frame fits, the sender drops the packet.
	 *
	 * If either direction uses LZ4HCHist or LZ4Hist, packet compression must come first in the PacketHandler chain.
	 * Both codecs build history from acknowledged packets in that direction. They compress packets independently until history is available.
	 * Each receiver needs a 64 KB ring of packet entries per connection and direction, plus the following history buffer.
	 * - Built-in codecs use 200 KB from client to server and 256 KB from server to client.
	 * - Configured profiles use 64 KB + MaxPendingBytes + 65 KB in either direction.
	 *
	 * A History frame has a 3-byte header, plus 6 bytes with VerifyHistory.
	 * The receiver drops late packets that need discarded history. Malformed packets are dropped and counted by fault recovery.
	 * If the receiver detects that the histories differ, it closes the connection.
	 */
	enum class ELZ4CodecKind : uint8
	{
		/**
		 * Fast LZ4 looks for matches only within the packet. Use it for large, repetitive packets such as bulk data or text, or as a baseline.
		 * Encoding and decoding usually cost the least CPU. The codec needs no dictionary or packet history.
		 * Loss and reordering do not affect decoding.
		 * Small, varied game packets often have too few matches to shrink and go out raw with one extra byte.
		 */
		LZ4,

		/**
		 * Fast LZ4 compresses each packet independently against the last 64 KB of the dictionary file for that direction.
		 * Use it when CPU is tight at both ends and traffic is stable enough to train a dictionary.
		 * Small packets like those in the training data often compress much better than with plain LZ4. Retrain as traffic changes.
		 * Loss and reordering do not affect decoding.
		 *
		 * Connections share the dictionary for each profile and direction. Each end loads up to 64 KB on first use.
		 * The sender also shares a prepared 16 KB index. No connection needs its own history.
		 * Both ends must configure the profile with identical dictionary bytes. An unreadable file disables that direction.
		 * The wire format has no dictionary check. A mismatch can cause decoding to fail or silently return incorrect data.
		 */
		LZ4Dict,

		/**
		 * LZ4 high compression (HC) uses the same per-direction dictionary, independent frames and fast decoder as LZ4Dict.
		 * Use it when only the sender can spare CPU, typically from server to client. HC can compress more than fast LZ4.
		 * Higher HCLevel values cost more CPU. Levels range from 3 to 12 and default to net.PacketCompression.Dictionary.DefaultHCLevel (4).
		 *
		 * Connections share up to 64 KB of dictionary bytes per direction at each end. Only the sender needs the shared 256 KB HC index.
		 * Each pooled encoder state allocates about 256 KB more on first use of HC. There is no per-connection history.
		 * Both ends need identical dictionary bytes. A missing file disables that direction.
		 * The wire format does not check the dictionary. Mismatches can cause decoding errors or silently corrupt data.
		 */
		LZ4HCDict,

		/**
		 * LZ4 HC looks for matches in the newest 64 KB of acknowledged packet data on this connection.
		 * Use it when the sender can trade CPU and memory for bandwidth, typically from server to client.
		 * It often compresses repetitive game traffic best. It needs no dictionary file and uses a fast LZ4 block decoder.
		 *
		 * HC compression and indexing acknowledged packets give this codec the highest sender CPU cost.
		 * HCLevel defaults to net.PacketCompression.History.DefaultHCLevel (4).
		 * At default settings the sender needs about 590 KB per connection per direction for history, its HC index and pending packets.
		 * SenderBufferBytes defaults to net.PacketCompression.History.SenderBufferBytes (256 KB).
		 */
		LZ4HCHist,

		/**
		 * Fast LZ4 uses up to 64 KB of acknowledged packet data on this connection. It needs no dictionary file.
		 * It uses the same History frames and decoder as LZ4HCHist.
		 * Use it from client to server or on servers with many connections. It usually saves less bandwidth than HC but costs much less sender CPU.
		 *
		 * At about 210 KB per connection per direction, the default sender uses less than half the memory of LZ4HCHist.
		 * This covers 128 KB of history, a 16 KB index and pending packets.
		 * Profiles can reduce SenderBufferBytes to 96 KB. LZ4Index defaults to net.PacketCompression.History.LZ4Index (1).
		 * The sender extends the index as packets enter history, so LZ4 only hashes the new packet during compression.
		 * Without the index, the sender reloads the newest LZ4WindowBytes for each packet.
		 */
		LZ4Hist,
	};

	/** Whether this codec needs delivery notices to build its dictionary. */
	inline bool IsHistoryKind(ELZ4CodecKind Kind)
	{
		return Kind == ELZ4CodecKind::LZ4HCHist || Kind == ELZ4CodecKind::LZ4Hist;
	}

	/** Whether this codec requires a static dictionary file. */
	inline bool UsesDictionary(ELZ4CodecKind Kind)
	{
		return Kind == ELZ4CodecKind::LZ4Dict || Kind == ELZ4CodecKind::LZ4HCDict;
	}

	/** Codec ID for the built-in LZ4 block codec. */
	FPacketCompressionCodecId LZ4();

	/** Codec ID for the built-in LZ4HCHist codec. */
	FPacketCompressionCodecId LZ4HCHistory();

	/** Codec ID for the built-in LZ4Hist codec. */
	FPacketCompressionCodecId LZ4History();

	/**
	 * A profile registers a codec kind and its settings under one name. Profiles are immutable after registration.
	 * The module reads Profiles from the engine ini once at startup. Each entry requires Name and Codec. All other fields are optional.
	 * The module warns and skips entries with unknown or unsupported fields. It clamps numeric settings to their allowed ranges.
	 * Shared settings must match on both ends. The handshake checks only the codec ID. Sender-only settings may differ.
	 *
	 * Put each entry on one line. The dictionary entry below spans three lines for readability.
	 *
	 *	[LZ4PacketCompression]
	 *
	 *	; Server to client uses HC with a 32 KB budget for packets awaiting acknowledgement.
	 *	+Profiles=(Name=LZ4.ServerHistory, Codec=LZ4HCHist, HCLevel=6, MaxPendingBytes=32768)
	 *
	 *	; Client to server uses fast LZ4 with a 16 KB budget for packets awaiting acknowledgement.
	 *	+Profiles=(Name=LZ4.ClientHistory, Codec=LZ4Hist, LZ4Index=True, MaxPendingBytes=16384)
	 *
	 *	; Each direction uses its own dictionary file relative to the project directory.
	 *	+Profiles=(Name=LZ4.Dictionary, Codec=LZ4HCDict,
	 *	           ServerToClientDictionary=Content/PacketCompression/ServerToClient.dict,
	 *	           ClientToServerDictionary=Content/PacketCompression/ClientToServer.dict)
	 *
	 * Select a profile by name in NetDriverModes, RequestedModes or AllowedClientRequestedModes.
	 *
	 *	[PacketCompression]
	 *	+NetDriverModes=(NetDriverDefinition=GameNetDriver, ServerToClient=LZ4.ServerHistory, ClientToServer=LZ4.ClientHistory)
	 *
	 * OnSelectPacketCompressionMode can also select profiles. The server can override either direction.
	 * Use net.PacketCompression.ForceServerToClient or net.PacketCompression.ForceClientToServer.
	 */
	struct FCodecProfile
	{
		/**
		 * Shared codec name, required for every profile. Use the exact prefix "LZ4." followed by a nonempty ASCII name.
		 * Omit whitespace, nulls, commas, parentheses, equals signs and double quotes.
		 * Built-in codecs use the kind name. The handshake ID is the low 32 bits of the XXH3 hash of the lowercased name.
		 */
		FString Name;

		/** Handshake ID derived from Name. */
		FPacketCompressionCodecId Codec;

		/**
		 * Required shared Codec field. Both ends must specify the same kind.
		 * Choose LZ4, LZ4Dict, LZ4HCDict, LZ4HCHist or LZ4Hist.
		 */
		ELZ4CodecKind Kind = ELZ4CodecKind::LZ4;

		/**
		 * Both ends set this flag internally for the built-in LZ4, LZ4HCHist and LZ4Hist codecs. It is false for configured profiles.
		 * Built-in history senders take their pending byte limit from net.PacketCompression.History.MaxPendingBytes (65536).
		 * Their receivers reserve 256 KB of history from server to client and 200 KB from client to server.
		 */
		bool bBuiltIn = false;

		/**
		 * Shared ServerToClientDictionary and ClientToServerDictionary paths for LZ4Dict and LZ4HCDict, indexed by EPacketCompressionDirection.
		 * Relative paths are relative to the project directory; absolute and volume-qualified paths are used as is. Omit a path to disable that direction. An explicitly empty path rejects the profile.
		 * The first usability check for a direction loads the last 64 KB of its file, or the entire file if smaller.
		 * The project must stage the files for cooked builds, for example with DirectoriesToAlwaysStageAsUFS.
		 */
		FString DictionaryPaths[2];

		/**
		 * Shared limit for LZ4HCHist and LZ4Hist profiles, from 1024 to 65536 bytes. The default is 65536.
		 * This bounds the packet data the sender keeps until delivery notices arrive. Packets that do not fit stay out of history.
		 * The receiver reserves 64 KB + MaxPendingBytes + 65 KB of history and a 64 KB ring of entries.
		 * A smaller limit saves memory at both ends but lets fewer packets in flight join history.
		 */
		int32 MaxPendingBytes = 64 * 1024;

		/**
		 * Sender-only HC compression level from 3 to 12. Higher levels can improve compression slightly at a substantial CPU cost.
		 * LZ4HCDict defaults to net.PacketCompression.Dictionary.DefaultHCLevel (4).
		 * LZ4HCHist defaults to net.PacketCompression.History.DefaultHCLevel (4).
		 */
		TOptional<int32> HCLevel;

		/**
		 * Size of the sender's linear history buffer in bytes. Only the sender uses this setting.
		 * A larger buffer reduces how often the sender moves and reindexes history. Matches still reach back at most 64 KB.
		 * LZ4HCHist accepts 128 KB to 4 MB and defaults to net.PacketCompression.History.SenderBufferBytes (256 KB).
		 * LZ4Hist accepts 96 KB to 4 MB and defaults to 128 KB.
		 */
		TOptional<int32> SenderBufferBytes;

		/**
		 * Sender-only option for LZ4Hist. The default comes from net.PacketCompression.History.LZ4Index (True).
		 * True (1) maintains a 16 KB index as history grows, so LZ4 hashes only the current packet during compression.
		 * False (0) reloads the newest LZ4WindowBytes for each packet at a higher CPU cost.
		 */
		TOptional<bool> LZ4Index;

		/**
		 * Sender-only setting for LZ4Hist with LZ4Index disabled. The range is 1 to 65536 bytes.
		 * The default comes from net.PacketCompression.History.LZ4WindowBytes (4096).
		 * The sender loads this much recent history before each packet. A larger window can improve compression but costs more CPU.
		 */
		TOptional<int32> LZ4WindowBytes;

		/**
		 * Sender-only limit for LZ4HCHist and LZ4Hist. Set the maximum number of packets awaiting delivery notices from 1 to 256.
		 * The default comes from net.PacketCompression.History.MaxPendingPackets (256). Packets beyond the limit stay out of history.
		 */
		TOptional<int32> MaxPendingPackets;

#if WITH_DEV_AUTOMATION_TESTS
		/** Test override for each dictionary file. An explicitly empty array disables that direction. */
		TOptional<TArray<uint8>> DictionaryContentForTests[2];
#endif
	};

	using FCodecProfilePtr = TSharedPtr<const FCodecProfile, ESPMode::ThreadSafe>;

	/** Shared dictionary bytes for one profile and direction. */
	using FLZ4DictionaryPtr = TSharedPtr<const Private::FLZ4Dictionary, ESPMode::ThreadSafe>;

	/** Shared encoder index that keeps its dictionary bytes alive. */
	using FLZ4DictionaryIndexPtr = TSharedPtr<const Private::FLZ4DictionaryIndex, ESPMode::ThreadSafe>;

	/**
	 * Parses one Profiles entry and clamps numeric settings to their supported ranges.
	 * Invalid entries produce a warning and return null.
	 */
	FCodecProfilePtr ParseCodecProfile(const FString& Entry);

	/** Looks up a registered profile on the game thread. Returns null for an unknown codec. */
	FCodecProfilePtr FindCodecProfile(FPacketCompressionCodecId Codec);

	/** Shared ownership of the profile registry, dictionary cache and codec state pool. */
	using FCodecResourcesRef = TSharedRef<Private::FCodecResources, ESPMode::ThreadSafe>;

	/** Creates the shared resources for one set of LZ4 codec registrations. */
	FCodecResourcesRef MakeCodecResources();

	/**
	 * Registers built-in codecs and configured profiles on the game thread. The last valid entry with an identical name wins.
	 * Keep Resources alive until unregistration. Registration leaves dictionary files unloaded.
	 */
	void RegisterLZ4PacketCodecs(const FCodecResourcesRef& Resources);

	/** Unregisters all LZ4 codecs on the game thread. Existing connections retain their resources. */
	void UnregisterLZ4PacketCodecs();

	/** Returns the shared resources. The codecs must be registered. */
	FCodecResourcesRef GetCodecResources();

	/**
	 * Borrows working memory for one packet on any thread. The resources must outlive this scope.
	 * Destruction returns the state to the pool or frees it if no users remain.
	 */
	class FScopedCodecState
	{
	public:
		/** Reserves InScratchBytes of temporary storage for the lifetime of this scope. */
		FScopedCodecState(Private::FCodecResources& InResources, int32 InScratchBytes);
		~FScopedCodecState();

		UE_NONCOPYABLE(FScopedCodecState);

		/** Returns a view limited to the requested scratch size. */
		TArrayView<uint8> GetScratch() const;

		/** Returns the borrowed working state for this scope. */
		Private::FCodecState* GetState() const
		{
			return State;
		}

	private:
		Private::FCodecResources& Resources;
		int32 ScratchBytes = 0;
		Private::FCodecState* State = nullptr;
	};

	/** Counts a connection that uses LZ4 in either direction. Remove each user once. */
	void AddPacketCompressionUser();
	/** Releases one user. The last user clears the dictionary cache and pool. */
	void RemovePacketCompressionUser();

	/** Settings for one end of a connection using independent LZ4 blocks. */
	struct FBlockCodecSettings
	{
		ELZ4CodecKind Kind = ELZ4CodecKind::LZ4;

		/** LZ4HCDict sender compression level, from 3 to 12. */
		int32 HCLevel = 4;

		/** Dictionary bytes for this direction. Dictionary decoders reject compressed frames when these are missing. */
		FLZ4DictionaryPtr Dictionary;

		/** Prepared index for a dictionary encoder. Without it the encoder sends raw frames. */
		FLZ4DictionaryIndexPtr EncoderIndex;
	};

	/** Role for which to prepare the block codec settings. */
	enum class ECodecEnd : uint8
	{
		Encoder,
		Decoder,
	};

	/**
	 * Resolves block settings on the game thread. Dictionary codecs load the bytes for this direction on demand.
	 * Only encoders need a prepared index.
	 */
	FBlockCodecSettings MakeBlockCodecSettings(const FCodecProfile& Profile, EPacketCompressionDirection Direction, ECodecEnd End);

	/**
	 * Frames PacketBits bits as an independent LZ4 block or a raw packet. Returns the frame size in bits, or zero on failure.
	 * Compressed frames record the padding bit count. Concurrent calls require separate codec states.
	 */
	int32 EncodePacket(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, FScopedCodecState& CodecState,
						TArrayView<uint8> Output, bool& bOutCompressed);

	/**
	 * Decodes a raw frame or independent block and restores the original bit count in OutPacketBits.
	 * On success, OutPacket borrows raw bytes from Packet or decompressed bytes from CodecState.
	 */
	bool DecodePacket(const FBlockCodecSettings& Settings, TConstArrayView<uint8> Packet, int32 PacketBits, FScopedCodecState& CodecState, TConstArrayView<uint8>& OutPacket,
						int32& OutPacketBits, bool& bOutCompressed);

	/**
	 * The file a profile's dictionary path names: absolute and volume-qualified paths (such as cache:/File.dict) as is,
	 * other paths relative to the project directory.
	 */
	FString GetDictionaryFilePath(const FString& ConfiguredPath);

#if WITH_DEV_AUTOMATION_TESTS
	/** Registers a test profile and returns its ID, or Default if parsing or registration fails. */
	FPacketCompressionCodecId RegisterCodecProfileForTests(const FString& Entry);

	/**
	 * Registers a test profile using the last 64 KB of each supplied dictionary. Empty input disables that direction.
	 * Returns the codec ID or Default on failure.
	 */
	FPacketCompressionCodecId RegisterCodecProfileForTests(const FString& Entry, TConstArrayView<uint8> ServerToClientDictionary, TConstArrayView<uint8> ClientToServerDictionary);

	/** Unregisters a test profile and releases its cached dictionaries and indexes. */
	void UnregisterCodecProfileForTests(FPacketCompressionCodecId Codec);

	/** Snapshot of registered profiles, resource users and cached state for tests. */
	struct FResourcesForTests
	{
		int32 NumUsers = 0;
		int32 NumPooledCodecStates = 0;

		/** IDs of built-in codecs and configured profiles. */
		TArray<FPacketCompressionCodecId> Profiles;

		/** Profile and direction of each cached dictionary. */
		TArray<TPair<FPacketCompressionCodecId, EPacketCompressionDirection>> HeldDictionaries;

		/** Profile and direction of each prepared encoder index. */
		TArray<TPair<FPacketCompressionCodecId, EPacketCompressionDirection>> HeldEncoderIndexes;

		/** Whether the cache holds dictionary bytes for this profile and direction. */
		bool IsDictionaryHeld(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction) const
		{
			return HeldDictionaries.Contains(TPair<FPacketCompressionCodecId, EPacketCompressionDirection>(Codec, Direction));
		}

		/** Whether an encoder index is cached for this profile and direction. */
		bool IsEncoderIndexHeld(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction) const
		{
			return HeldEncoderIndexes.Contains(TPair<FPacketCompressionCodecId, EPacketCompressionDirection>(Codec, Direction));
		}
	};

	/** Samples the registered codecs and their resource usage for tests. */
	FResourcesForTests GetResourcesForTests();
#endif
}

namespace UE::Net::LZ4PacketCodec::Private
{
	/**
	 * Byte 0 identifies the frame kind in bits 0-1. All unused bits must be zero. All multibyte header fields are little-endian.
	 * For history codecs, bit 2 (NoStore) excludes the packet from both histories in any frame kind.
	 *
	 * Raw (0) carries the original packet bits immediately after byte 0.
	 * Block (1) carries an LZ4 block after byte 0. Dictionary codecs use the static dictionary for that direction.
	 * In Block frames without a history codec, bits 3-5 count unused bits in the last decoded byte.
	 * This preserves partial bytes from earlier components.
	 * History codecs use the connection's termination bit to mark the end of the packet and carry no padding count.
	 *
	 * History (2) carries an LZ4 block compressed against history through packet A, the last packet with a delivery notice.
	 * - Bits 3-6 of byte 0 hold the history check. It counts packets added through A modulo 16, including those later trimmed.
	 * - Bytes 1-2 hold the 14-bit sequence number of A in bits 0-13. Bits 14-15 are zero.
	 * - Bit 7 of byte 0 (VerifyHistory) adds six bytes before the block. Only non-shipping builds send and compare hashes.
	 *   Bytes 3-6 hold the low 32 bits of the XXH3 hash of up to 64 KB of recent history through A, even with a smaller encoder window.
	 *   Bytes 7-8 hold this packet's sequence number or 0xFFFF if unavailable.
	 * The block starts at byte 3 without VerifyHistory or byte 9 with it.
	 *
	 * Kind 3 is invalid. No frame carries the packet length. LZ4 checks that the decoded block fits the scratch buffer.
	 */
	enum class EFrameKind : uint8
	{
		/** The original packet bits follow the frame byte. */
		Raw = 0,

		/** An independent LZ4 block follows the frame byte. */
		Block = 1,

		/**
		 * The next two bytes hold the latest notified sequence number in the low 14 bits, little-endian.
		 * An optional verification field precedes the LZ4 block compressed against history through that packet.
		 */
		History = 2,

		Invalid = 3,
	};

	inline constexpr uint8 FrameKindMask = 0x03;

	/** Bit 2 excludes this packet from both histories, even if delivered. */
	inline constexpr uint8 FrameNoStoreFlag = 0x04;

	/** Bits 3-6 of a History frame hold the number of stored packets through the notified sequence, modulo 16. */
	inline constexpr int32 FrameCheckShift = 3;
	inline constexpr uint8 FrameCheckMask = 0x0F;

	/** Bits 3-5 count unused bits in the last decoded byte of a Block frame for codecs without history. */
	inline constexpr int32 FramePaddingShift = 3;
	inline constexpr uint8 FramePaddingMask = 0x38;

	inline constexpr int32 FrameBits = 8;

	/** Bit 7 signals extra verification data in a History frame. Only non-shipping builds compare hashes. */
	inline constexpr uint8 FrameVerifyHistoryFlag = 0x80;

	/** Size of the fixed History header, including the frame byte and notified sequence number. */
	inline constexpr int32 HistoryFrameHeaderBytes = 3;

	/**
	 * Optional little-endian fields after the notified sequence number. The first four bytes hold the low 32 bits of the XXH3 hash.
	 * The hash covers up to 64 KB of recent history even when the encoder loads a smaller window.
	 * The last two bytes hold the packet's own sequence number or 0xFFFF if unavailable.
	 */
	inline constexpr int32 HistoryFrameVerifyBytes = 6;

	/** Maximum dictionary window in bytes. */
	inline constexpr int32 MaxWindowBytes = 64 * 1024;

	inline constexpr int32 MinHCSenderBufferBytes = 128 * 1024;
	inline constexpr int32 MinFastSenderBufferBytes = 96 * 1024;
	inline constexpr int32 MaxSenderBufferBytes = 4 * 1024 * 1024;
	inline constexpr int32 MinPendingBytes = MAX_PACKET_SIZE;
	inline constexpr int32 MaxPendingBytesLimit = 64 * 1024;
	inline constexpr int32 MaxPendingPacketsLimit = 256;

	/** Extracts the frame kind without validating flags. */
	inline EFrameKind GetFrameKind(uint8 FrameByte)
	{
		return static_cast<EFrameKind>(FrameByte & FrameKindMask);
	}

	/** Checks that the frame kind and flags are allowed for this codec. Does not inspect the payload. */
	bool IsValidFrameByte(uint8 FrameByte, bool bHistoryCodec);

	/** LZ4 encoders that produce the same block format. */
	enum class ELZ4Encoder : uint8
	{
		/** Fast compression at acceleration 1 with a hash table in every pooled state. */
		Fast,

		/** High compression at levels 3 to 12. Each pooled state allocates its HC working memory on first use. */
		HC,
	};

	/** Optional source of matches outside the packet. Leave empty to compress the packet on its own. */
	struct FLZ4CompressDictionary
	{
		/** Prepared dictionary or incremental history index for the fast encoder. */
		const LZ4_stream_u* FastStream = nullptr;

		/** Unindexed history to load before fast compression. Takes precedence over FastStream. */
		TConstArrayView<uint8> FastBytes;

		/** Dictionary or history index for HC compression. */
		const LZ4_streamHC_u* HCStream = nullptr;
	};

	/**
	 * Compresses one block and returns its byte count, or zero on failure.
	 * Allow LZ4_COMPRESSBOUND(Packet.Num()) bytes in Dest. Running out of space forces a full HC reset.
	 */
	int32 CompressBlock(FScopedCodecState& CodecState, ELZ4Encoder Encoder, int32 HCLevel, const FLZ4CompressDictionary& Dictionary, TConstArrayView<uint8> Packet,
						TArrayView<uint8> Dest);

	/** Decodes a block using the end of Dictionary for external matches. Returns the decoded byte count or a nonpositive value on failure. */
	int32 DecompressBlock(TConstArrayView<uint8> Block, TArrayView<uint8> Dest, TConstArrayView<uint8> Dictionary);

	/**
	 * Uses a compressed frame only if it fits MaxFramedBits and is smaller than the raw frame. Otherwise attempts a raw frame.
	 * Output must fit the compressed header and the worst-case block size to try compression.
	 * Returns the frame size in bits, or zero if neither frame fits.
	 */
	int32 FramePacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, TArrayView<uint8> Output, TConstArrayView<uint8> CompressedHeader,
						uint8 RawFrameByte, TFunctionRef<int32(TArrayView<uint8>)> Compress);
}
