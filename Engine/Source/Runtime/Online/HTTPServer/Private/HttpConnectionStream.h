// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Timespan.h"
#include "SocketSubsystem.h"
#include "Templates/UniquePtr.h"

class FInternetAddr;
class FSocket;
class ISslServerChannel;

/** What a connection can read from its stream. */
enum class EHttpConnectionStreamReadState : uint8
{
	/** Nothing arrived from the peer. */
	NotReady,
	/** Bytes arrived from the peer but none of them is request data yet, such as part of a TLS handshake. */
	Idle,
	/** Request data can be read. */
	DataAvailable,
	/** The peer closed the connection, or the stream failed. */
	Closed,
};

/**
 * The byte stream below one HTTP connection: the accepted socket itself, or a TLS session on top of it.
 *
 * Nothing here blocks beyond the wait PollRead is asked for. Used only on the thread that ticks the listener.
 */
class IHttpConnectionStream
{
public:
	virtual ~IHttpConnectionStream() = default;

	/** Reports what Recv would find, waiting up to WaitTime for bytes from the peer when nothing is buffered. */
	virtual EHttpConnectionStreamReadState PollRead(FTimespan WaitTime) = 0;

	/** Reads request bytes. Returns true with no bytes when none are available yet, false once the peer closed or the stream failed. */
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead) = 0;

	/**
	 * Takes the start of Data for sending. Returns true with fewer bytes than Count, down to none, while the peer is
	 * not receiving fast enough, and false once the stream failed. Bytes taken can still be pending, see GetPendingSendSize.
	 */
	virtual bool Send(const uint8* Data, int32 Count, int32& OutBytesSent) = 0;

	/** Sends as much of the pending bytes as the peer accepts. Returns false once the stream failed. */
	virtual bool Flush() = 0;

	/** Returns the number of bytes Send took, or Close produced, that the socket has not accepted yet. */
	virtual int32 GetPendingSendSize() const = 0;

	/**
	 * Determines whether the peer closed the connection, without consuming request bytes.
	 * A peer that closes after sending bytes nobody reads still counts as present.
	 */
	virtual bool HasPeerClosed() = 0;

	virtual bool GetPeerAddress(FInternetAddr& OutAddress) const = 0;
	virtual bool GetLocalAddress(FInternetAddr& OutAddress) const { return false; }

	/** Whether the peer is talking TLS to this stream. */
	virtual bool IsSecure() const = 0;

	/** Begins a write-side shutdown. A successful call may leave bytes for Flush. */
	virtual bool ShutdownWrite() { return false; }

	/** During Closing, consumes up to BufferSize incoming bytes without handling another request. */
	virtual bool DiscardInbound(uint8* Buffer, int32 BufferSize, int32& OutBytesRead)
	{
		return Recv(Buffer, BufferSize, OutBytesRead);
	}

	/**
	 * Ends the stream. The socket is closed immediately unless GetPendingSendSize is above zero afterwards, which means
	 * the owner has to keep calling Flush for the peer to receive the end of the response, and destroy the stream to close.
	 */
	virtual void Close() = 0;

	/** Closes the socket immediately and without an orderly end, for a response that was not sent completely. */
	virtual void Abort() = 0;
};

/** A plain TCP connection. */
class FHttpSocketConnectionStream final : public IHttpConnectionStream
{
public:
	/** Uses a socket the caller keeps ownership of. Close does not close it. */
	explicit FHttpSocketConnectionStream(FSocket* InSocket);

	explicit FHttpSocketConnectionStream(FUniqueSocket InSocket);

	virtual EHttpConnectionStreamReadState PollRead(FTimespan WaitTime) override;
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead) override;
	virtual bool Send(const uint8* Data, int32 Count, int32& OutBytesSent) override;
	virtual bool Flush() override;
	virtual int32 GetPendingSendSize() const override;
	virtual bool HasPeerClosed() override;
	virtual bool GetPeerAddress(FInternetAddr& OutAddress) const override;
	virtual bool GetLocalAddress(FInternetAddr& OutAddress) const override;
	virtual bool IsSecure() const override;
	virtual bool ShutdownWrite() override;
	virtual void Close() override;
	virtual void Abort() override;

private:
	FUniqueSocket OwnedSocket;
	FSocket* Socket;
};

/**
 * A TLS session over a TCP connection (RFC 9110 section 4.2.2, RFC 9112 section 9.7).
 *
 * The channel turns ciphertext into plaintext and back, and this class moves the ciphertext between the channel and
 * the socket. Encrypted bytes the socket has not accepted yet stay in the channel, so a response is only on its way
 * to the peer once GetPendingSendSize returns zero.
 */
class FHttpSecureConnectionStream final : public IHttpConnectionStream
{
public:
	FHttpSecureConnectionStream(FUniqueSocket InSocket, TUniquePtr<ISslServerChannel> InChannel);
	virtual ~FHttpSecureConnectionStream() override;

	virtual EHttpConnectionStreamReadState PollRead(FTimespan WaitTime) override;
	virtual bool Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead) override;
	virtual bool Send(const uint8* Data, int32 Count, int32& OutBytesSent) override;
	virtual bool Flush() override;
	virtual int32 GetPendingSendSize() const override;
	virtual bool HasPeerClosed() override;
	virtual bool GetPeerAddress(FInternetAddr& OutAddress) const override;
	virtual bool GetLocalAddress(FInternetAddr& OutAddress) const override;
	virtual bool IsSecure() const override;
	virtual bool ShutdownWrite() override;
	virtual bool DiscardInbound(uint8* Buffer, int32 BufferSize, int32& OutBytesRead) override;
	virtual void Close() override;
	virtual void Abort() override;

private:
	/** Moves ciphertext from the socket into the channel, as far as the read-ahead limit allows. */
	void ReceiveCiphertext();

	/** Polls the channel, logging the first handshake completion or failure. */
	EHttpConnectionStreamReadState PollChannel();

	/** Returns the peer's address for log lines, which is what ties them to a client. */
	FString DescribePeer() const;

	FUniqueSocket Socket;
	TUniquePtr<ISslServerChannel> Channel;

	/** The socket reported end of stream or an error. Everything it delivered before is in the channel. */
	bool bSocketReceiveClosed = false;
	bool bSocketSendFailed = false;
	bool bWriteShutdownStarted = false;
	bool bSocketWriteShutdown = false;
	bool bHandshakeLogged = false;
};
