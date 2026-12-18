// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_ENGINE

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Features/IModularFeature.h"
#include "Features/IModularFeatures.h"
#include "UObject/NameTypes.h"
#include "VersePredictsTypes.h"

class UNetConnection;

/**
 * Carries <predicts> replication over data streams instead of AVersePredictsClientConnection's reliable RPC. VersePredicts owns
 * what is sent; an implementation (VersePredictsIris) owns the streams and registers as the modular feature GetModularFeatureName().
 * Every call is made on the game thread.
 */
class IVersePredictsStreamTransport : public IModularFeature
{
public:
	virtual ~IVersePredictsStreamTransport() = default;

	static FName GetModularFeatureName()
	{
		static const FName FeatureName(TEXT("VersePredictsStreamTransport"));
		return FeatureName;
	}

	/** Server: opens the predicts streams on Connection. False when the connection can't carry them, which keeps that client on the RPC. */
	virtual bool ServerOpenStreams(UNetConnection& Connection) = 0;

	/** Server: queues one definitions payload for reliable, ordered delivery on Connection. False when the stream can't take it; the caller drops the client. */
	virtual bool ServerEnqueueDefinitions(UNetConnection& Connection, TArray64<uint8>&& Payload) = 0;

	/** Server: closes the predicts streams on Connection, dropping what they still have to send. */
	virtual void ServerCloseStreams(UNetConnection& Connection) = 0;

	/** Either side: whether a predicts stream on Connection is still closing; new ones can't open until it's gone on both sides. */
	virtual bool AreStreamsClosing(UNetConnection& Connection) const = 0;

	/** How well a connection's predicts streams keep up; see ServerGetStreamsHealth. */
	struct FStreamsHealth
	{
		/** Definition bytes queued and not yet acknowledged by the client. */
		int64 DefinitionsQueuedBytes = 0;
		/** The streams' shared send rate and the lowest one packet loss can bring it to, in bytes per second; 0 when unknown. */
		double SendBytesPerSecond = 0.0;
		double MinSendBytesPerSecond = 0.0;
		/** The connection's round trip time, 0 when unknown, and the share, 0 to 1, of its outgoing packets recently lost. */
		double RoundTripSeconds = 0.0;
		double PacketLossRatio = 0.0;
		/** Whether the streams' rate controller judged the route congested, a queue building up on it, and whether it judged at all. */
		bool bHasCongestionVerdict = false;
		bool bCongested = false;
	};

	/** Server: fills OutHealth for Connection's open predicts streams; false without them. */
	virtual bool ServerGetStreamsHealth(UNetConnection& Connection, FStreamsHealth& OutHealth) const = 0;

	/** The send state of one rate group of a connection's predicts streams. */
	struct FStreamGroupSendInfo
	{
		/** The position, among the predicts streams in their configured order, of the group's first stream: 0 is the definitions stream. */
		int32 StreamGroup = 0;
		float BytesPerSecond = 0.0f;
		uint32 CreditBytes = 0U;
		uint32 PacketsDelivered = 0U;
		uint32 PacketsLost = 0U;
		uint32 IndependentPacketsInFlight = 0U;
		float RoundTripTimeSeconds = 0.0f;
		float ConnectionPacketLossRatio = 0.0f;
		float SmoothedRoundTripTimeSeconds = 0.0f;
		float BaselineRoundTripTimeSeconds = 0.0f;
		bool bCongested = false;
		float DelaySeverity = 0.0f;
		float LossSeverity = 0.0f;
		bool bHeldBack = false;
	};

	/** Server: appends one entry per rate group of Connection's open predicts streams to OutGroups, in stream order; nothing without them. */
	virtual void ServerGetStreamGroupSendInfos(UNetConnection& Connection, TArray<FStreamGroupSendInfo>& OutGroups) const
	{
	}
};

namespace UE::VersePredicts
{
	/** The registered stream transport, or nullptr. */
	inline IVersePredictsStreamTransport* GetStreamTransport()
	{
		IModularFeatures& Features = IModularFeatures::Get();
		const FName FeatureName = IVersePredictsStreamTransport::GetModularFeatureName();
		return Features.IsModularFeatureAvailable(FeatureName) ? &Features.GetModularFeature<IVersePredictsStreamTransport>(FeatureName) : nullptr;
	}

	/**
	 * Client: what one connection keeps between its field packets, freed with the connection's streams.
	 * A client receives on the game thread only, so it takes no lock.
	 */
	struct FClientFieldPacketBuffers
	{
		/** What a compressed packet decodes in, empty until the first one. */
		TArray<uint8> DecodedRecords;
		/**
		 * Sections with records received so far.
		 * A section without a record says how many the server counts, and a client short of that takes nothing from it.
		 */
		uint32 NumSectionsWithRecordsReceived = 0;
	};

	/** Client: one definitions payload received on Connection, in the order the server queued it. */
	VERSEPREDICTS_API void ClientReceiveDefinitions(UNetConnection& Connection, TConstArrayView64<uint8> Payload);

	/** Closes the network connection. Only the server counts the closure and records the reason for each player. */
	VERSEPREDICTS_API void CloseConnection(UNetConnection& Connection, EPredictsConnectionCloseReason Reason);

	/**
	 * Server, during Connection's send (any thread): whether the field lane of a client on Connection has fields waiting to be written.
	 * A section without a field that is due counts as well.
	 */
	VERSEPREDICTS_API bool ServerHasFieldData(UNetConnection& Connection);

	/**
	 * Server, during Connection's send (any thread): writes waiting fields of Connection's clients into at most MaxBytes of OutBytes,
	 * one section per client; returns the number of sections written, 0 when nothing fit.
	 * A section without a field carries its server frame, and how many sections with fields the client must have received by then.
	 */
	VERSEPREDICTS_API int32 ServerWriteFieldPacket(UNetConnection& Connection, int32 MaxBytes, TArray<uint8>& OutBytes);

	/** Server, game thread: the delivery status of the oldest SectionCount field packet sections written for Connection. */
	VERSEPREDICTS_API void ServerOnFieldPacketDelivery(UNetConnection& Connection, int32 SectionCount, bool bLost);

	/** Client, game thread: one field-lane packet received on Connection. */
	VERSEPREDICTS_API void ClientReceiveFields(UNetConnection& Connection, TConstArrayView<uint8> Packet, FClientFieldPacketBuffers& Buffers);
}

#endif // WITH_ENGINE
