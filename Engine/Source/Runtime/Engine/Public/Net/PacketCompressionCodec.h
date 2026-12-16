// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Net/PacketCompressionTypes.h"
#include "Templates/UniquePtr.h"

namespace UE::Net::PacketCompression
{
	/** Result of decoding an incoming packet */
	enum class EPacketHistoryDecodeResult : uint8
	{
		Ok,

		/** The packet references history that this endpoint no longer holds (for example, a packet arriving very late). Drop it as a lost packet. */
		Drop,

		/**
		 * The packet is malformed, but the decoder state remains intact. Drop it and record a network corruption fault;
		 * the connection closes if faults escalate.
		 */
		Malformed,

		/** The two endpoints have diverging histories, or the packet is malformed and may have corrupted the decoder state. Close the connection. */
		Corrupt,
	};

	/** Frames outgoing packets for one direction on a connection using a packet-framing codec */
	class IPacketEncoder
	{
	public:
		virtual ~IPacketEncoder() = default;

		/**
		 * Frames an outgoing packet. Modifies only Output and internal encoder/codec state, so it is safe to run inside AutoRTFM::Open.
		 * If compression does not reduce the packet size, or the compressed result exceeds MaxFramedBits, the packet is framed raw.
		 *
		 * @param Packet			Input packet starting with its packed FNetPacketNotify header, containing PacketBits bits
		 * @param bMayStore			Whether a history codec may record this packet in its history. False for sends inside a transaction, where an abort
		 *							cancels the send without rolling back state modified here.
		 * @param Output			Destination buffer for the framed packet. Sized to GetEncodeScratchBytes for the largest packet the connection sends.
		 * @param bOutCompressed	True if the framed packet was compressed
		 * @param bOutHistory		History codecs: true if the packet was compressed against history
		 * @param bOutNoStore		History codecs: true if neither endpoint should add the packet to history
		 * @return					Framed packet size in bits (at most MaxFramedBits and Output's bit capacity), or 0 if even the raw packet does
		 *							not fit. The connection drops any packet framed larger than this limit.
		 */
		virtual int32 EncodeOutgoingPacket(TConstArrayView<uint8> Packet, int32 PacketBits, int32 MaxFramedBits, bool bMayStore, TArrayView<uint8> Output,
											bool& bOutCompressed, bool& bOutHistory, bool& bOutNoStore) = 0;

		/** History codecs: reports the delivery result of an outgoing packet using its full connection packet ID, called in packet ID order */
		virtual void NotifyPacketDelivery(int32 PacketId, bool bDelivered)
		{
		}
	};

	/** Decodes incoming packets for one direction on a connection using a packet-framing codec */
	class IPacketDecoder
	{
	public:
		virtual ~IPacketDecoder() = default;

		/**
		 * Decodes a framed incoming packet. Returns Malformed or Corrupt for any malformed input.
		 *
		 * @param LastPacketId		History codecs: the newest packet ID processed by the connection, used to expand the notified ID in a History frame
		 * @param Packet			Framed input packet containing PacketBits bits
		 * @param Scratch			Buffer for decompressed output. Holds MAX_PACKET_SIZE bytes and remains valid while OutPacket is in use.
		 * @param OutPacket			Decoded packet view: points to the start of Scratch if compressed, or the tail of Packet after the codec frame if raw.
		 *							The connection treats a compressed view outside Scratch, or an uncompressed view outside Packet, as Corrupt.
		 *							The connection treats a compressed view outside Scratch, or an uncompressed view outside Packet, as Corrupt.
		 * @param OutPacketBits		Decoded packet size in bits. Matches the PacketBits given to the encoder, since an earlier handler component may not
		 *							send whole bytes. For uncompressed packets, this must equal the remaining bits of Packet after the codec frame.
		 *							A codec whose frame cannot store a compressed packet's exact bit count may return all bits of OutPacket only if it sets
		 *							bNeedsConnectionPackets; in that case it is first in the PacketHandler, and NetConnection locates the packet end via
		 *							the termination bit. The connection treats a bit count that does not end in the last byte of OutPacket, or an
		 *							uncompressed bit count other than the bits after the frame, as Corrupt.
		 * @param bOutCompressed	True if the packet was compressed
		 * @param bOutHistory		True if the packet was compressed against history
		 */
		virtual EPacketHistoryDecodeResult DecodeIncomingPacket(int32 LastPacketId, TConstArrayView<uint8> Packet, int32 PacketBits, TArrayView<uint8> Scratch,
																TConstArrayView<uint8>& OutPacket, int32& OutPacketBits, bool& bOutCompressed, bool& bOutHistory) = 0;

		/** History codecs: notifies the decoder that an incoming packet was accepted and acknowledged, providing the bytes before its termination bit */
		virtual void NotifyIncomingPacketAccepted(int32 PacketId, TConstArrayView<uint8> PacketBytes)
		{
		}
	};

	/**
	 * Registration descriptor providing the callbacks and capabilities required by the packet compression framework.
	 * Unregistered codec IDs are not usable; a connection selecting one falls back to the Default codec in both directions.
	 * Default and None do not require registration.
	 */
	struct FPacketCodecRegistration
	{
		/** Creates an encoder for the given direction and loads any send-side resources. Called on the game thread when a connection's codec is set. */
		TUniquePtr<IPacketEncoder> (*MakeEncoder)(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats) = nullptr;

		/** Creates a decoder for the given direction. Called on the game thread when a connection's codec is set. */
		TUniquePtr<IPacketDecoder> (*MakeDecoder)(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats) = nullptr;

		/** Optional: returns whether this process can use the codec in the given direction (for example, whether its dictionary loads). Called on the game thread. */
		bool (*IsUsable)(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction) = nullptr;

		/**
		 * Optional: reference-counts connections using this codec in either direction, from before encoder/decoder creation until after destruction.
		 * If both directions use codecs with the same functions, the connection is only counted once.
		 */
		void (*AddResourceUser)() = nullptr;
		void (*RemoveResourceUser)() = nullptr;

		/** Optional: releases shared codec resources when no active connections use them. Called on the game thread. */
		void (*ReleaseResourcesIfUnused)() = nullptr;

		/** Number of bits reserved per outgoing packet for this codec's frame */
		int32 ReservedBits = 0;

		/** True if the codec prepends a frame to each packet and therefore requires the packet compression handler component */
		bool bFramesPackets = true;

		/** True if the codec compresses against acknowledged packets and therefore requires PacketHandler packet notifications */
		bool bNeedsPacketNotices = false;

		/**
		 * True if the codec reads or stores raw NetConnection packet bytes (such as a history codec compressing against earlier packets).
		 * Requires the packet compression component to be first in the PacketHandler chain so earlier components cannot alter those bytes.
		 * Implied whenever bNeedsPacketNotices is true, regardless of this flag's value.
		 */
		bool bNeedsConnectionPackets = false;
	};

	/**
	 * Registers a codec under Name (used by config entries, Force CVars, and logs) and returns its ID: FPacketCompressionCodecId(Name).
	 * Both endpoints of a connection must register the codec under the same name.
	 * Rejects invalid names (FPacketCompressionCodecId::IsValidName) or names whose ID is Default or None with an ensure.
	 * Rejects "Default" or "None" (in any case), duplicate names, or names colliding with another registered codec's ID with an error.
	 * Returns Default when registration is rejected.
	 * Call on the game thread (for example, at module startup) before any connection selects the codec.
	 * Lookups are thread-safe: registrations are copied out under a lock, and connections retain what they need while their mode is active.
	 */
	ENGINE_API FPacketCompressionCodecId RegisterPacketCodec(FStringView Name, const FPacketCodecRegistration& Registration);

	/** Unregisters the codec and removes its name. Existing connections keep their encoders and decoders, so call only after no connections use it. */
	ENGINE_API void UnregisterPacketCodec(FPacketCompressionCodecId Codec);

	/** Returns the registration for the given codec, if registered. Safe to call from any thread. */
	ENGINE_API TOptional<FPacketCodecRegistration> FindPacketCodec(FPacketCompressionCodecId Codec);

	/**
	 * Returns FPacketCompressionCodecId(Name) if a codec is registered under Name (case-insensitive).
	 * A different name that happens to hash to a registered codec's ID is not matched.
	 * Default and None are not registered codecs. Safe to call from any thread.
	 */
	ENGINE_API TOptional<FPacketCompressionCodecId> FindPacketCodecByName(FStringView Name);

	/**
	 * Creates an encoder for a packet-framing codec in the given direction, or returns null for Default, None, and unregistered codecs.
	 * Loads resources needed by the codec, so call on the game thread when the codec is set.
	 *
	 * @param bRecordStats	Whether to record PacketCompression CSV stats
	 */
	[[nodiscard]] ENGINE_API TUniquePtr<IPacketEncoder> MakePacketEncoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats);

	/** Creates a decoder for a packet-framing codec in the given direction, or returns null for Default, None, and unregistered codecs. Call on the game thread when the codec is set. */
	[[nodiscard]] ENGINE_API TUniquePtr<IPacketDecoder> MakePacketDecoder(FPacketCompressionCodecId Codec, EPacketCompressionDirection Direction, bool bRecordStats);
}

namespace UE::Net::PacketCompression::Private
{
	/** Logs a LogNet error once per process for each distinct message, preventing log spam when a remote peer or many connections hit the same issue */
	ENGINE_API void LogErrorOnce(const FString& Message);
}
