// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Serialization/Archive.h"

namespace UE::Net
{
	/**
	 * Identifies the packet compression codec used for one direction of a connection, negotiated in the stateless handshake.
	 * Default and None are built-in IDs. All other IDs are derived by hashing the codec's name, allowing codecs from any
	 * module to agree on wire IDs without a central registry list. Codecs register their name via RegisterPacketCodec.
	 */
	struct FPacketCompressionCodecId
	{
		/** Leaves packets untouched by this framework; other PacketHandler components (e.g. OodleNetwork) compress them as configured. */
		static const FPacketCompressionCodecId Default;

		/**
		 * Disables packet compression in this direction. Compression/marking handler components (e.g. OodleNetwork)
		 * leave packets untouched, while non-compression components such as encryption still run.
		 */
		static const FPacketCompressionCodecId None;

		constexpr FPacketCompressionCodecId() = default;

		/**
		 * Computes the codec ID from Name: the low 32 bits of FXxHash64 over the lowercased ASCII bytes, consistent across all platforms.
		 * Because this value is transmitted in the handshake, the hash algorithm must never change.
		 * Name must satisfy IsValidName. Values 0 and 1 are reserved for Default and None and cannot be registered.
		 */
		ENGINE_API explicit FPacketCompressionCodecId(FStringView Name);

		/** Returns true if Name is valid for a codec (non-empty and ASCII-only, with no null characters). */
		static bool IsValidName(FStringView Name)
		{
			for (int32 CharIdx = 0; CharIdx < Name.Len(); CharIdx++)
			{
				if (Name.GetData()[CharIdx] == TEXT('\0') || Name.GetData()[CharIdx] > 127)
				{
					return false;
				}
			}

			return Name.Len() > 0;
		}

		/** Returns the 32-bit wire value sent in the stateless handshake. */
		constexpr uint32 GetWireValue() const
		{
			return Value;
		}

		/** Returns true if this ID is a built-in codec (Default or None) that requires no registration. */
		constexpr bool IsBuiltIn() const
		{
			return Value <= 1;
		}

		constexpr bool operator==(FPacketCompressionCodecId Other) const
		{
			return Value == Other.Value;
		}

		constexpr bool operator!=(FPacketCompressionCodecId Other) const
		{
			return Value != Other.Value;
		}

		friend uint32 GetTypeHash(FPacketCompressionCodecId Id)
		{
			return Id.Value;
		}

		/** Serializes the wire value; this is the only path used by the stateless handshake to read codec IDs. */
		friend FArchive& operator<<(FArchive& Ar, FPacketCompressionCodecId& Id)
		{
			return Ar << Id.Value;
		}

	private:
		constexpr explicit FPacketCompressionCodecId(uint32 InValue)
			: Value(InValue)
		{
		}

		uint32 Value = 0;
	};

	inline constexpr FPacketCompressionCodecId FPacketCompressionCodecId::Default{0u};
	inline constexpr FPacketCompressionCodecId FPacketCompressionCodecId::None{1u};

	/** Direction of packet flow on a connection. */
	enum class EPacketCompressionDirection : uint8
	{
		ServerToClient,
		ClientToServer,
	};

	inline const TCHAR* LexToString(EPacketCompressionDirection Direction)
	{
		return Direction == EPacketCompressionDirection::ServerToClient ? TEXT("ServerToClient") : TEXT("ClientToServer");
	}

	/**
	 * Returns the codec's display name: "Default", "None", the registered codec's name, or the hexadecimal ID if unregistered.
	 * Acquires the registry lock, so use only for config, logging, and handshakes -- never on the per-packet hot path.
	 */
	ENGINE_API FString LexToString(FPacketCompressionCodecId Codec);

	/** Parses "Default", "None", or a registered codec name (case-insensitive). Returns false and leaves OutCodec unchanged on failure. */
	ENGINE_API bool LexTryParseString(FPacketCompressionCodecId& OutCodec, const TCHAR* Buffer);

	/**
	 * Specifies the compression codec for both directions of a connection. Selected by the server and sent to the client
	 * during the stateless handshake.
	 * Either both directions must be Default or neither may be: if one direction were framed or None while the other stayed Default,
	 * OodleNetwork's WhenCompressedPacketReceived mode would never trigger compression for the Default direction.
	 * Asymmetric non-Default pairs (e.g. a compressing codec paired with None) are valid.
	 */
	struct FPacketCompressionMode
	{
		FPacketCompressionCodecId ServerToClient = FPacketCompressionCodecId::Default;
		FPacketCompressionCodecId ClientToServer = FPacketCompressionCodecId::Default;

		/** Returns true if both codecs are known (Default, None, or registered) and either both directions are Default or neither is. */
		ENGINE_API bool IsValid() const;

		/** Returns true if both directions are Default (packet compression framework inactive). */
		bool IsDefault() const
		{
			return ServerToClient == FPacketCompressionCodecId::Default && ClientToServer == FPacketCompressionCodecId::Default;
		}

		bool operator==(const FPacketCompressionMode& Other) const
		{
			return ServerToClient == Other.ServerToClient && ClientToServer == Other.ClientToServer;
		}

		bool operator!=(const FPacketCompressionMode& Other) const
		{
			return !(*this == Other);
		}
	};

	/** Per-connection packet and byte counters for directions using a non-Default codec. */
	struct FPacketCompressionStats
	{
		/** Total outgoing packets sent. */
		uint64 OutPackets = 0;

		/** Outgoing packets sent compressed. */
		uint64 OutCompressedPackets = 0;

		/** Total outgoing bytes before packet compression. */
		uint64 OutRawBytes = 0;

		/** Total outgoing bytes after packet compression. */
		uint64 OutWireBytes = 0;

		/** Total incoming packets received. */
		uint64 InPackets = 0;

		/** Incoming packets received compressed. */
		uint64 InCompressedPackets = 0;

		/** Total incoming bytes after decoding. */
		uint64 InRawBytes = 0;

		/** Total incoming bytes before decoding. */
		uint64 InWireBytes = 0;

		/** History codecs: outgoing packets compressed against packet history. */
		uint64 OutHistoryPackets = 0;

		/** History codecs: outgoing packets that neither endpoint adds to packet history. */
		uint64 OutNoStorePackets = 0;

		/** History codecs: incoming packets compressed against packet history. */
		uint64 InHistoryPackets = 0;

		/** History codecs: incoming packets dropped as packet loss because they referenced history this endpoint no longer retains. */
		uint64 InHistoryDrops = 0;

		/** History codecs: incoming packets that failed to decode against history, each causing the connection to close. */
		uint64 InHistoryCorrupt = 0;
	};
}
