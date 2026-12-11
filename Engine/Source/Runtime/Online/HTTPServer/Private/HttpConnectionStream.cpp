// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HttpConnectionStream.h"

#include "Containers/ArrayView.h"
#include "HttpConnection.h"
#include "IPAddress.h"
#include "Logging/LogMacros.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Sockets.h"
#include "SslServerChannel.h"

namespace UE::HttpServer::Private
{
	/** Bytes moved per socket or channel call. Matches the maximum TLS record payload. */
	constexpr int32 IoChunkSize = 16 * 1024;

	/** No more ciphertext is read from the socket while this much is waiting to be decrypted. */
	constexpr int32 MaxBufferedCiphertext = 64 * 1024;

	/** Socket reads per call, so one fast peer cannot hold the tick. */
	constexpr int32 MaxReceivesPerCall = 4;

	/** Sends on a non-blocking socket, reporting a full send buffer as success with no bytes sent. */
	static bool SendNonBlocking(FSocket& Socket, const uint8* Data, int32 Count, int32& OutBytesSent)
	{
		OutBytesSent = 0;
		if (Socket.Send(Data, Count, OutBytesSent))
		{
			return true;
		}

		OutBytesSent = 0;
		ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		const ESocketErrors Error = SocketSubsystem ? SocketSubsystem->GetLastErrorCode() : SE_NO_ERROR;
		return Error == SE_EWOULDBLOCK || Error == SE_TRY_AGAIN;
	}
}

FHttpSocketConnectionStream::FHttpSocketConnectionStream(FSocket* InSocket)
	: Socket(InSocket)
{
}

FHttpSocketConnectionStream::FHttpSocketConnectionStream(FUniqueSocket InSocket)
	: OwnedSocket(MoveTemp(InSocket))
	, Socket(OwnedSocket.Get())
{
}

EHttpConnectionStreamReadState FHttpSocketConnectionStream::PollRead(FTimespan WaitTime)
{
	if (Socket == nullptr)
	{
		return EHttpConnectionStreamReadState::Closed;
	}
	if (!Socket->Wait(ESocketWaitConditions::WaitForRead, WaitTime))
	{
		return EHttpConnectionStreamReadState::NotReady;
	}

	// The socket is reachable, however there may not be data in the pipe
	uint32 PendingDataSize = 0;
	if (Socket->HasPendingData(PendingDataSize))
	{
		return EHttpConnectionStreamReadState::DataAvailable;
	}
	// Readable without data is the client's end-of-file.
	return HasPeerClosed() ? EHttpConnectionStreamReadState::Closed : EHttpConnectionStreamReadState::Idle;
}

bool FHttpSocketConnectionStream::Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead)
{
	OutBytesRead = 0;
	return Socket != nullptr && Socket->Recv(Data, BufferSize, OutBytesRead, ESocketReceiveFlags::None);
}

bool FHttpSocketConnectionStream::Send(const uint8* Data, int32 Count, int32& OutBytesSent)
{
	OutBytesSent = 0;
	return Socket != nullptr && UE::HttpServer::Private::SendNonBlocking(*Socket, Data, Count, OutBytesSent);
}

bool FHttpSocketConnectionStream::Flush()
{
	return Socket != nullptr;
}

int32 FHttpSocketConnectionStream::GetPendingSendSize() const
{
	return 0;
}

bool FHttpSocketConnectionStream::HasPeerClosed()
{
	// A write-side-only shutdown is indistinguishable from a close here and costs an awaiting peer its response.
	// A peer that pipelines and then closes reads as still present until its bytes are consumed.
	// Sound only while nothing drains the read side, so end-of-file is the peer's and not ours.
	if (Socket == nullptr)
	{
		return false;
	}

	// One peek, because a pending-data test paired with a readable test lets a byte arriving between them read as end-of-file and tear down a live connection.
	// Idle answers `SE_EWOULDBLOCK`, so this relies on the non-blocking socket `FHttpListener::AcceptConnections` sets.
	// A peer that sends neither FIN nor RST can look idle indefinitely, so this probe cannot guarantee reachability.
	uint8 PeekedByte = 0;
	int32 PeekedBytesRead = 0;
	return !Socket->Recv(&PeekedByte, 1, PeekedBytesRead, ESocketReceiveFlags::Peek);
}

bool FHttpSocketConnectionStream::GetPeerAddress(FInternetAddr& OutAddress) const
{
	return Socket != nullptr && Socket->GetPeerAddress(OutAddress);
}

bool FHttpSocketConnectionStream::IsSecure() const
{
	return false;
}

void FHttpSocketConnectionStream::Close()
{
	if (OwnedSocket.IsValid())
	{
		OwnedSocket.Reset();
		Socket = nullptr;
	}
}

void FHttpSocketConnectionStream::Abort()
{
	Close();
}

FHttpSecureConnectionStream::FHttpSecureConnectionStream(FUniqueSocket InSocket, TUniquePtr<ISslServerChannel> InChannel)
	: Socket(MoveTemp(InSocket))
	, Channel(MoveTemp(InChannel))
{
	check(Socket.IsValid());
	check(Channel.IsValid());
}

FHttpSecureConnectionStream::~FHttpSecureConnectionStream() = default;

EHttpConnectionStreamReadState FHttpSecureConnectionStream::PollRead(FTimespan WaitTime)
{
	if (!Socket.IsValid())
	{
		return EHttpConnectionStreamReadState::Closed;
	}

	// Records received with an earlier request can hold the next one, and the socket stays silent for those.
	EHttpConnectionStreamReadState ReadState = PollChannel();
	if (ReadState == EHttpConnectionStreamReadState::Idle)
	{
		if (bSocketReceiveClosed)
		{
			return EHttpConnectionStreamReadState::Closed;
		}
		if (!Socket->Wait(ESocketWaitConditions::WaitForRead, WaitTime))
		{
			return Flush() ? EHttpConnectionStreamReadState::NotReady : EHttpConnectionStreamReadState::Closed;
		}

		ReceiveCiphertext();
		ReadState = PollChannel();
		if (ReadState == EHttpConnectionStreamReadState::Idle && bSocketReceiveClosed)
		{
			ReadState = EHttpConnectionStreamReadState::Closed;
		}
	}

	// Sends what the handshake produced, or the alert that explains a failure to the peer.
	if (!Flush())
	{
		return EHttpConnectionStreamReadState::Closed;
	}
	return ReadState;
}

bool FHttpSecureConnectionStream::Recv(uint8* Data, int32 BufferSize, int32& OutBytesRead)
{
	OutBytesRead = 0;
	if (!Socket.IsValid())
	{
		return false;
	}

	// A read returns one record at most, so stopping after the first would take one record per call however fast the
	// peer sends. The socket is read once per call, which keeps one fast peer from holding the tick.
	bool bReceivedCiphertext = false;
	while (OutBytesRead < BufferSize)
	{
		int32 BytesRead = 0;
		const ESslChannelResult Result = Channel->ReadPlaintext(MakeArrayView(Data + OutBytesRead, BufferSize - OutBytesRead), BytesRead);
		if (Result == ESslChannelResult::Ok && BytesRead > 0)
		{
			OutBytesRead += BytesRead;
		}
		else if (Result == ESslChannelResult::WouldBlock && !bReceivedCiphertext && !bSocketReceiveClosed)
		{
			bReceivedCiphertext = true;
			ReceiveCiphertext();
		}
		else if (Result == ESslChannelResult::Ok || OutBytesRead > 0)
		{
			// The next call reports an end of the session that follows these bytes.
			break;
		}
		else if (Result == ESslChannelResult::WouldBlock)
		{
			if (bSocketReceiveClosed)
			{
				// RFC 9112 section 9.8: without close_notify the request may be cut short, so it is not completed.
				UE_LOGF(LogHttpConnection, Log, "TLS session of %ls ended without close_notify", *DescribePeer());
				return false;
			}
			break;
		}
		else
		{
			Flush();
			return false;
		}
	}
	return Flush();
}

bool FHttpSecureConnectionStream::Send(const uint8* Data, int32 Count, int32& OutBytesSent)
{
	OutBytesSent = 0;
	if (!Flush())
	{
		return false;
	}

	// A write takes one record at most, so stopping after the first would send one record per call however fast the
	// peer reads. Records the socket has not accepted hold back new ones, which passes the peer's pace on to the writer.
	while (OutBytesSent < Count && GetPendingSendSize() == 0)
	{
		int32 BytesWritten = 0;
		const ESslChannelResult Result = Channel->WritePlaintext(MakeConstArrayView(Data + OutBytesSent, Count - OutBytesSent), BytesWritten);
		if (Result == ESslChannelResult::Closed || Result == ESslChannelResult::Error)
		{
			UE_LOGF(LogHttpConnection, Log, "TLS write to %ls failed: %ls", *DescribePeer(), *Channel->GetErrorString());
			return false;
		}
		if (BytesWritten <= 0)
		{
			break;
		}
		OutBytesSent += BytesWritten;
		if (!Flush())
		{
			return false;
		}
	}
	return true;
}

bool FHttpSecureConnectionStream::Flush()
{
	if (!Socket.IsValid() || bSocketSendFailed)
	{
		return false;
	}

	while (true)
	{
		const TConstArrayView<uint8> Ciphertext = Channel->GetOutboundCiphertext();
		if (Ciphertext.IsEmpty())
		{
			return true;
		}

		int32 BytesSent = 0;
		if (!UE::HttpServer::Private::SendNonBlocking(*Socket, Ciphertext.GetData(), FMath::Min(Ciphertext.Num(), 4 * UE::HttpServer::Private::IoChunkSize), BytesSent))
		{
			bSocketSendFailed = true;
			return false;
		}
		if (BytesSent <= 0)
		{
			return true;
		}
		Channel->ConsumeOutboundCiphertext(BytesSent);
	}
}

int32 FHttpSecureConnectionStream::GetPendingSendSize() const
{
	return Socket.IsValid() && !bSocketSendFailed ? Channel->GetOutboundCiphertext().Num() : 0;
}

bool FHttpSecureConnectionStream::HasPeerClosed()
{
	if (!Socket.IsValid())
	{
		return false;
	}

	ReceiveCiphertext();
	const EHttpConnectionStreamReadState ReadState = PollChannel();
	const bool bFlushed = Flush();
	return !bFlushed || ReadState == EHttpConnectionStreamReadState::Closed || (ReadState == EHttpConnectionStreamReadState::Idle && bSocketReceiveClosed);
}

bool FHttpSecureConnectionStream::GetPeerAddress(FInternetAddr& OutAddress) const
{
	return Socket.IsValid() && Socket->GetPeerAddress(OutAddress);
}

bool FHttpSecureConnectionStream::IsSecure() const
{
	return true;
}

void FHttpSecureConnectionStream::Close()
{
	if (!Socket.IsValid())
	{
		return;
	}

	// RFC 8446 section 6.1 and RFC 9112 section 9.8: close_notify tells the peer the response was not cut short.
	Channel->Shutdown();
	if (!Flush() || GetPendingSendSize() == 0)
	{
		Socket.Reset();
	}
}

void FHttpSecureConnectionStream::Abort()
{
	// RFC 9112 section 9.8: without close_notify the client knows the response was cut short.
	Socket.Reset();
}

void FHttpSecureConnectionStream::ReceiveCiphertext()
{
	using namespace UE::HttpServer::Private;

	uint8 Buffer[IoChunkSize];
	for (int32 ReceiveIndex = 0; ReceiveIndex < MaxReceivesPerCall && !bSocketReceiveClosed && Channel->GetBufferedInboundSize() < MaxBufferedCiphertext; ++ReceiveIndex)
	{
		int32 BytesRead = 0;
		if (!Socket->Recv(Buffer, IoChunkSize, BytesRead))
		{
			bSocketReceiveClosed = true;
			return;
		}
		if (BytesRead <= 0)
		{
			return;
		}
		Channel->ReceiveCiphertext(MakeConstArrayView(Buffer, BytesRead));
	}
}

EHttpConnectionStreamReadState FHttpSecureConnectionStream::PollChannel()
{
	const ESslChannelResult Result = Channel->Poll();
	if (!bHandshakeLogged && (Result == ESslChannelResult::Error || Channel->IsHandshakeComplete()))
	{
		bHandshakeLogged = true;
		if (Result == ESslChannelResult::Error)
		{
			UE_LOGF(LogHttpConnection, Log, "TLS handshake with %ls failed: %ls", *DescribePeer(), *Channel->GetErrorString());
		}
		else
		{
			UE_LOGF(LogHttpConnection, Verbose, "TLS handshake with %ls completed, Protocol: %ls, Cipher: %ls, Alpn: %ls",
				*DescribePeer(), *Channel->GetProtocolName(), *Channel->GetCipherName(), *Channel->GetAlpnProtocol());
		}
	}

	switch (Result)
	{
	case ESslChannelResult::Ok:
		return EHttpConnectionStreamReadState::DataAvailable;
	case ESslChannelResult::WouldBlock:
		return EHttpConnectionStreamReadState::Idle;
	default:
		return EHttpConnectionStreamReadState::Closed;
	}
}

FString FHttpSecureConnectionStream::DescribePeer() const
{
	if (ISocketSubsystem* const SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
	{
		const TSharedRef<FInternetAddr> PeerAddress = SocketSubsystem->CreateInternetAddr();
		if (GetPeerAddress(*PeerAddress))
		{
			return PeerAddress->ToString(true);
		}
	}
	return TEXT("unknown peer");
}
