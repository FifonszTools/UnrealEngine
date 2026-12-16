// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Net/PacketCompressionTypes.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/NameTypes.h"

class UWorld;

/** Packet counts and byte totals for connection directions using a non-Default packet compression codec. */
CSV_DECLARE_CATEGORY_MODULE_EXTERN(ENGINE_API, PacketCompression);

namespace UE::Net
{
	/**
	 * Server-side delegate that lets game code override the [PacketCompression] config and choose the packet compression mode for new connections.
	 * The delegate is invoked for every net driver definition; return SelectConfiguredPacketCompressionMode for any definition that should still use config.
	 * World is the net driver's UWorld, or nullptr. RequestedMode is the mode the client requested in its handshake (Default in both directions if none was requested).
	 * Because RequestedMode is client-controlled, only honor modes that the server permits.
	 * Called on the game thread for each handshake that passes the challenge, excluding restarted handshakes (which retain the connection's existing mode).
	 */
	DECLARE_DELEGATE_RetVal_ThreeParams(FPacketCompressionMode, FSelectPacketCompressionMode, FName /*NetDriverDefinition*/, const UWorld* /*World*/, FPacketCompressionMode /*RequestedMode*/);

	ENGINE_API FSelectPacketCompressionMode& OnSelectPacketCompressionMode();

	/**
	 * Server-side: selects the packet compression mode for a new connection on the given net driver definition.
	 * Returns Default when net.PacketCompression.Enabled is 0. Otherwise uses OnSelectPacketCompressionMode if bound,
	 * falling back to SelectConfiguredPacketCompressionMode. The net.PacketCompression.ForceServerToClient and
	 * net.PacketCompression.ForceClientToServer CVars then override their respective directions; forcing an unregistered
	 * codec name falls back to Default with a warning. If IsPacketCompressionModeUsable rejects the resulting mode,
	 * it falls back to Default with an error.
	 */
	ENGINE_API FPacketCompressionMode SelectPacketCompressionMode(FName NetDriverDefinition, const UWorld* World, FPacketCompressionMode RequestedMode);

	/**
	 * Server-side: selects the packet compression mode from the [PacketCompression] config for the given net driver definition.
	 * Looks up the definition's NetDriverModes entry (e.g. +NetDriverModes=(NetDriverDefinition=GameNetDriver,ServerToClient=MyCodec,ClientToServer=None)),
	 * or returns Default if none is configured. Codec names match RegisterPacketCodec registrations case-insensitively.
	 * If RequestedMode is usable and matches an AllowedClientRequestedModes entry for the definition
	 * (e.g. +AllowedClientRequestedModes=(NetDriverDefinition=GameNetDriver,ServerToClient=MyCodec,ClientToServer=MyCodec)),
	 * RequestedMode is used instead.
	 * NetDriverModes entries missing a definition or either direction, or mixing Default with another codec, are ignored with a warning.
	 * If multiple entries exist for the same definition, the last one wins with a warning. Naming an unregistered codec selects Default with a warning.
	 * AllowedClientRequestedModes entries missing a definition or either direction are ignored with a warning, and entries naming an unregistered codec allow nothing.
	 */
	ENGINE_API FPacketCompressionMode SelectConfiguredPacketCompressionMode(FName NetDriverDefinition, FPacketCompressionMode RequestedMode);

	/**
	 * Client-side: returns the mode a connection requests in its handshake for the given net driver definition.
	 * Reads the [PacketCompression] RequestedModes entry (e.g. +RequestedModes=(NetDriverDefinition=GameNetDriver,ServerToClient=MyCodec,ClientToServer=MyCodec))
	 * using the same parsing rules as NetDriverModes, or returns Default if none is configured.
	 * Falls back to Default with a warning if this client cannot use the configured mode.
	 */
	ENGINE_API FPacketCompressionMode GetRequestedPacketCompressionMode(FName NetDriverDefinition);

	/**
	 * Parses a compression mode from a config entry such as "(ServerToClient=MyCodec,ClientToServer=None)". Both directions are required.
	 * Returns false and leaves OutMode unchanged if either direction is missing or names a codec other than Default, None, or a registered codec.
	 */
	ENGINE_API bool ParsePacketCompressionMode(const TCHAR* Entry, FPacketCompressionMode& OutMode);

	/** Returns true if this process can send and receive packets using Mode (the mode is valid, and every non-built-in codec is registered and usable). */
	ENGINE_API bool IsPacketCompressionModeUsable(FPacketCompressionMode Mode);

	/** Returns Mode if IsPacketCompressionModeUsable accepts it; otherwise logs a warning once per distinct mode and returns Default. */
	ENGINE_API FPacketCompressionMode MakeUsablePacketCompressionMode(FPacketCompressionMode Mode);
}

namespace UE::Net::PacketCompression
{
	/**
	 * Releases shared resources held by registered codecs when no active connection uses them.
	 * Call this when a handshake that checked a mode via IsPacketCompressionModeUsable finishes without creating a connection using that mode,
	 * so that the usability check does not leave resources loaded.
	 */
	ENGINE_API void ReleasePacketCompressionResourcesIfUnused();

	/** Returns true if the codec is registered and prepends a frame to each packet. */
	ENGINE_API bool IsFramingCodec(FPacketCompressionCodecId Codec);

	/** Returns true if the codec is registered and compresses packets using the connection's acknowledged packet history (requiring PacketHandler packet notifications). */
	ENGINE_API bool IsHistoryCodec(FPacketCompressionCodecId Codec);

	/**
	 * Returns true if the codec is registered, frames packets, and reads or stores the connection's raw packet bytes
	 * (bNeedsConnectionPackets or bNeedsPacketNotices). Connections using such a codec require the packet compression component to be first in their PacketHandler.
	 */
	ENGINE_API bool NeedsConnectionPackets(FPacketCompressionCodecId Codec);

	/** Returns true if either direction in Mode uses a framing codec and therefore requires the packet compression component. */
	ENGINE_API bool UsesPacketCompressionResources(FPacketCompressionMode Mode);

	/** Returns true if either direction in Mode needs the connection's raw packet bytes and therefore requires the packet compression component to be first in the PacketHandler. */
	ENGINE_API bool NeedsFirstPacketHandlerComponent(FPacketCompressionMode Mode);

	/** Returns the number of bits reserved per outgoing packet for the codec's frame, or 0 if the codec is not registered. */
	ENGINE_API int32 GetReservedBits(FPacketCompressionCodecId Codec);

	/**
	 * Returns the size of the Output scratch buffer passed to an encoder for packets up to MaxPacketBytes.
	 * Encoders must fit each framed packet within this Output buffer or fail; the component drops any packet reported as larger.
	 */
	constexpr int32 GetEncodeScratchBytes(int32 MaxPacketBytes)
	{
		return 3 + MaxPacketBytes + (MaxPacketBytes / 255) + 16;
	}

#if WITH_DEV_AUTOMATION_TESTS
	/** Test helper: clears the deduplication cache so once-per-process log messages can be emitted again. */
	ENGINE_API void ResetLoggedMessagesForTests();
#endif
}
