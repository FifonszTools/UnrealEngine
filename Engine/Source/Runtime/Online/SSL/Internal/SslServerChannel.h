// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"

/** Outcome of an ISslServerChannel operation. */
enum class ESslChannelResult : uint8
{
	/** The operation made progress. */
	Ok,
	/** The operation needs ciphertext the peer has not sent yet. Retry after ReceiveCiphertext. */
	WouldBlock,
	/** The peer ended its side of the session with close_notify. No more plaintext will arrive. */
	Closed,
	/** The session failed and cannot be used any more. Any alert for the peer is in the outbound ciphertext. */
	Error,
};

/**
 * The server side of one TLS session, as a transformation between ciphertext and plaintext.
 *
 * The channel does no I/O. The owner moves ciphertext between the channel and the transport: bytes received from the
 * peer go into ReceiveCiphertext, and whatever GetOutboundCiphertext holds has to be sent to the peer. Every other
 * call can add outbound ciphertext, during the handshake as well as after it.
 *
 * A channel is used by one thread at a time, which can be any thread.
 */
class ISslServerChannel
{
public:
	virtual ~ISslServerChannel() = default;

	/** Hands ciphertext received from the peer to the session. It is processed by the calls below, not by this one. */
	virtual void ReceiveCiphertext(TConstArrayView<uint8> Ciphertext) = 0;

	/** Returns the number of received ciphertext bytes not processed yet, for limiting how much the owner reads ahead. */
	virtual int32 GetBufferedInboundSize() const = 0;

	/** Returns the ciphertext waiting to be sent to the peer. Any other call on this channel invalidates the view. */
	virtual TConstArrayView<uint8> GetOutboundCiphertext() const = 0;

	/** Removes the first Count bytes of the outbound ciphertext, once the transport has taken them. */
	virtual void ConsumeOutboundCiphertext(int32 Count) = 0;

	/** Continues the handshake. Returns Ok once it has completed. ReadPlaintext, WritePlaintext and Poll also continue it. */
	virtual ESslChannelResult Handshake() = 0;

	virtual bool IsHandshakeComplete() const = 0;

	/** Returns Ok if ReadPlaintext would return data, without consuming it. */
	virtual ESslChannelResult Poll() = 0;

	/** Decrypts up to Buffer.Num() bytes into Buffer. OutBytesRead is only above zero with Ok. */
	virtual ESslChannelResult ReadPlaintext(TArrayView<uint8> Buffer, int32& OutBytesRead) = 0;

	/**
	 * Encrypts the start of Plaintext into the outbound ciphertext. OutBytesWritten can be less than Plaintext.Num().
	 * Limiting how much outbound ciphertext accumulates is up to the owner.
	 */
	virtual ESslChannelResult WritePlaintext(TConstArrayView<uint8> Plaintext, int32& OutBytesWritten) = 0;

	/**
	 * Queues close_notify for the peer, which tells it that everything sent before arrived complete (RFC 8446 section 6.1).
	 * Has no effect before the handshake completes, after a failure, or when called again.
	 */
	virtual void Shutdown() = 0;

	/** Returns the reason for the first Error result, or an empty string. */
	virtual const FString& GetErrorString() const = 0;

	/** Returns the negotiated protocol version, such as "TLSv1.3". Only meaningful once the handshake has completed. */
	virtual FString GetProtocolName() const = 0;

	/** Returns the negotiated cipher suite. Only meaningful once the handshake has completed. */
	virtual FString GetCipherName() const = 0;

	/** Returns the application protocol selected through ALPN, or an empty string if the client did not use ALPN. */
	virtual FString GetAlpnProtocol() const = 0;
};
