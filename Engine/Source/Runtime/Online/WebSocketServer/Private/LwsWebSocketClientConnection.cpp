// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LwsWebSocketClientConnection.h"

#if WITH_WEBSOCKETSERVER

#include "LwsWebSocketServer.h"
#include "Misc/ScopeLock.h"
#include "WebSocketServerModule.h"

FLwsWebSocketClientConnection::FLwsWebSocketClientConnection(lws* InWsi, const FString& InPath, FLwsWebSocketServer* InServer)
	: Wsi(InWsi)
	, Server(InServer)
	, Path(InPath)
{
}

void FLwsWebSocketClientConnection::SendText(const FString& Message)
{
	FScopeLock Lock(&WsiLock);
	if (!Wsi)
	{
		return;
	}

	// Build lws frame: LWS_PRE bytes of header space + UTF-8 payload
	FTCHARToUTF8 Utf8(*Message);
	const int32 PayloadLen = Utf8.Length();
	TArray<uint8> Frame;
	Frame.AddZeroed(LWS_PRE);
	Frame.Append(reinterpret_cast<const uint8*>(Utf8.Get()), PayloadLen);

	SendQueue.Enqueue(MoveTemp(Frame));
	// lws_callback_on_writable isn't thread safe in this lws build, the lws thread requests it for flagged connections
	bWritePending.Store(true, EMemoryOrder::SequentiallyConsistent);
	Server->WakeService();
}

void FLwsWebSocketClientConnection::Close(int32 Code, const FString& Reason)
{
	FScopeLock Lock(&WsiLock);
	if (!Wsi)
	{
		return;
	}

	// Store close params — lws_close_reason() must be called on the lws thread
	UE_LOGF(LogWebSocketServer, Display, "WS Close(): storing close request code=%d, waking the lws thread", Code);
	CloseReason = Reason;
	CloseCode.Store(Code, EMemoryOrder::Relaxed);
	bCloseRequested.Store(true, EMemoryOrder::SequentiallyConsistent);

	// The lws thread then schedules SERVER_WRITEABLE, where LwsThreadFlushAndCheckClose() is called
	bWritePending.Store(true, EMemoryOrder::SequentiallyConsistent);
	Server->WakeService();
}

bool FLwsWebSocketClientConnection::LwsThreadFlushAndCheckClose()
{
	// lws allows a single write per writeable callback (a second one is dropped as an illegal back-to-back write), so send
	// one frame and ask for another callback for the remaining frames. The close frame is a write too, so it waits as well.
	TArray<uint8> Frame;
	if (SendQueue.Dequeue(Frame))
	{
		const int32 PayloadLen = Frame.Num() - LWS_PRE;
		if (PayloadLen > 0)
		{
			UE_LOGF(LogWebSocketServer, Display, "WS lws_write: %d bytes", PayloadLen);
			int32 Written = lws_write(Wsi, Frame.GetData() + LWS_PRE, static_cast<size_t>(PayloadLen), LWS_WRITE_TEXT);
			UE_LOGF(LogWebSocketServer, Display, "WS lws_write returned: %d", Written);
		}

		if (!SendQueue.IsEmpty() || bCloseRequested.Load(EMemoryOrder::SequentiallyConsistent))
		{
			lws_callback_on_writable(Wsi);
		}
		return false;
	}

	// If a close was requested, initiate it now on the lws thread
	if (bCloseRequested.Load(EMemoryOrder::SequentiallyConsistent))
	{
		UE_LOGF(LogWebSocketServer, Display, "WS lws_close_reason: code=%d reason='%ls'", CloseCode.Load(EMemoryOrder::Relaxed), *CloseReason);
		FTCHARToUTF8 ReasonUtf8(*CloseReason);
		lws_close_reason(Wsi,
			static_cast<lws_close_status>(CloseCode.Load(EMemoryOrder::Relaxed)),
			reinterpret_cast<unsigned char*>(const_cast<ANSICHAR*>(ReasonUtf8.Get())),
			static_cast<size_t>(ReasonUtf8.Length()));
		return true; // caller must return -1 from callback to initiate close
	}
	return false;
}

ELwsReceiveResult FLwsWebSocketClientConnection::LwsThreadAppendReceived(TConstArrayView<uint8> Piece, ELwsMessagePiece PieceKind, int32 MaxMessageBytes, FString& OutMessage)
{
	// A peer decides how long a message is and whether it ever ends, so what is kept of it has to be bounded.
	if (static_cast<int64>(ReceivedPieces.Num()) + Piece.Num() > MaxMessageBytes)
	{
		ReceivedPieces.Empty();
		return ELwsReceiveResult::TooLarge;
	}
	ReceivedPieces.Append(Piece);

	if (PieceKind != ELwsMessagePiece::Last || ReceivedPieces.IsEmpty())
	{
		return ELwsReceiveResult::Incomplete;
	}

	FUTF8ToTCHAR Convert(reinterpret_cast<const ANSICHAR*>(ReceivedPieces.GetData()), ReceivedPieces.Num());
	OutMessage = FString::ConstructFromPtrSize(Convert.Get(), Convert.Length());

	// The memory of an unusually large message is not kept for the rest of the connection.
	constexpr int32 MaxRetainedBytes = 64 * 1024;
	if (ReceivedPieces.Max() > MaxRetainedBytes)
	{
		ReceivedPieces.Empty();
	}
	else
	{
		ReceivedPieces.Reset();
	}
	return ELwsReceiveResult::Complete;
}

void FLwsWebSocketClientConnection::LwsThreadOnClosed()
{
	// The connection object can be held long after the connection closed
	ReceivedPieces.Empty();

	FScopeLock Lock(&WsiLock);
	Wsi = nullptr;
}

#endif // WITH_WEBSOCKETSERVER
