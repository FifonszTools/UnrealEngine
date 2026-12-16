// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Net/PacketCompressionFaultHandler.h"
#include "Net/PacketCompressionTypes.h"
#include "PacketHandler.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

namespace UE::Net::PacketCompression
{
	class IPacketDecoder;
	class IPacketEncoder;
	struct FPacketCompressionConnectionState;
}

/**
 * PacketHandler component that applies the packet compression mode negotiated during the stateless handshake.
 * It encodes and decodes packets for any direction using a framing codec, and records stats for non-Default directions
 * on game net driver connections.
 *
 * Projects opt in by adding Engine.EngineHandlerComponentFactory(PacketCompressionHandlerComponent) to
 * [PacketHandlerComponents] Components or to a net driver's PacketHandlerProfileConfig. The component remains inactive
 * and reserves no packet bits until a mode that requires it is set.
 *
 * Codecs that read or store the connection's raw packet bytes (NeedsConnectionPackets), such as history codecs,
 * require this component to be first in the handler chain; if another component precedes it, those modes are rejected
 * and fall back to Default. Other framing codecs only need it to appear anywhere in the chain, and will also compress
 * data added by preceding components.
 */
class FPacketCompressionHandlerComponent final : public HandlerComponent
{
public:
	/** Component name and option string passed to UEngineHandlerComponentFactory. */
	static constexpr const TCHAR* ComponentName = TEXT("PacketCompressionHandlerComponent");

	FPacketCompressionHandlerComponent();
	virtual ~FPacketCompressionHandlerComponent() override;

	/** Finds the packet compression component in Handler, or returns nullptr if it is not in the chain. */
	static ENGINE_API FPacketCompressionHandlerComponent* Find(const PacketHandler& Handler);

	/**
	 * Returns true if the PacketHandler component chain configured for NetDriverDefinition can support Mode.
	 * Modes without a framing codec need no component. Otherwise, this component must be present in the chain,
	 * and must be first if NeedsFirstPacketHandlerComponent(Mode) is true.
	 * Config entries are parsed using the same rules as PacketHandler: empty entries are skipped, and entries that
	 * would not instantiate this component do not match.
	 */
	static ENGINE_API bool CanConfiguredChainTakeMode(FName NetDriverDefinition, UE::Net::FPacketCompressionMode Mode);

	/** Returns true if this component can apply Mode (any mode if it is first in its PacketHandler, otherwise only modes whose codecs do not need raw connection packets). */
	ENGINE_API bool CanTakeMode(UE::Net::FPacketCompressionMode Mode) const;

	/** Returns true if this component is first in its PacketHandler and can therefore apply any compression mode. */
	ENGINE_API bool CanTakeAnyMode() const;

	/**
	 * Configures the compression mode for this connection. Setting Default releases all state held by the component.
	 * The caller is responsible for verifying that Mode is usable.
	 *
	 * @param bRecordStats	Whether to record packet compression stats (enabled only for game net driver connections).
	 * @return				False (leaving existing state unchanged) if CanTakeMode returns false or a framing codec fails to create its encoder or decoder.
	 */
	ENGINE_API bool SetPacketCompressionMode(UE::Net::FPacketCompressionMode Mode, bool bRecordStats);

	/** Returns packet compression counters for non-Default directions on this connection, or nullptr if stats recording is disabled. */
	const UE::Net::FPacketCompressionStats* GetStats() const;

	//~ Begin HandlerComponent Interface
	virtual void Initialize() override;
	virtual void InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery) override;
	virtual bool IsValid() const override;
	virtual void Incoming(FIncomingPacketRef PacketRef) override;
	virtual void Outgoing(FBitWriter& Packet, FOutPacketTraits& Traits) override;
	virtual bool SupportsParallelConnectionOutgoing() const override;
	ENGINE_API virtual int32 GetReservedPacketBits() const override;
	virtual void NotifyLastIncomingPacketId(int32 PacketId) override;
	virtual void NotifyIncomingPacketAccepted(int32 PacketId, TConstArrayView<uint8> PacketBytes) override;
	virtual void NotifyPacketDelivery(int32 PacketId, bool bDelivered) override;
	//~ End HandlerComponent Interface

private:
	friend struct FPacketCompressionHandlerComponentTestAccess;

	ENGINE_API const UE::Net::PacketCompression::IPacketEncoder* GetEncoder() const;
	ENGINE_API const UE::Net::PacketCompression::IPacketDecoder* GetDecoder() const;
	ENGINE_API int32 GetLastIncomingPacketId() const;

	/** Allocated only while the active compression mode requires this component. */
	TUniquePtr<UE::Net::PacketCompression::FPacketCompressionConnectionState> ConnectionState;

	/** Tracks incoming packets reported as Malformed by the decoder, dropping them until connection faults escalate. */
	FPacketCompressionFaultHandler FaultHandler;
};
