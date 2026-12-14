// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

#if WITH_WEBSOCKETSERVER

#include "IWebSocketClientConnection.h"
#include "Containers/ArrayView.h"
#include "Containers/Queue.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#include "Templates/Atomic.h"

#if PLATFORM_WINDOWS
#	include "Windows/AllowWindowsPlatformTypes.h"
#endif
THIRD_PARTY_INCLUDES_START
#include "libwebsockets.h"
THIRD_PARTY_INCLUDES_END
#if PLATFORM_WINDOWS
#	include "Windows/HideWindowsPlatformTypes.h"
#endif

class FLwsWebSocketServer;

/** Whether more pieces of the message being received follow. */
enum class ELwsMessagePiece : uint8
{
	NotLast,
	Last
};

enum class ELwsReceiveResult : uint8
{
	Incomplete,
	Complete,
	TooLarge
};

// ─────────────────────────────────────────────────────────────────────────────
// Per-connection object — created on ESTABLISHED, destroyed after CLOSED
// ─────────────────────────────────────────────────────────────────────────────
class FLwsWebSocketClientConnection final
	: public IWebSocketClientConnection
	, public TSharedFromThis<FLwsWebSocketClientConnection>
{
public:
	FLwsWebSocketClientConnection(lws* InWsi, const FString& InPath, FLwsWebSocketServer* InServer);

	// IWebSocketClientConnection
	virtual void    SendText(const FString& Message) override;
	virtual void    Close(int32 Code = 1000, const FString& Reason = FString()) override;
	virtual FString GetPath() const override { return Path; }

	// Called on the lws thread from SERVER_WRITEABLE: flush send queue and handle pending close.
	// Returns true if the connection should be closed (caller must return -1 from callback).
	bool LwsThreadFlushAndCheckClose();

	// Called on the lws thread with each piece of a message, in order. Complete gives the whole message in OutMessage,
	// once its last piece arrived and the message is not empty. TooLarge means the message passed MaxMessageBytes and
	// what was received of it is dropped: the caller closes the connection.
	ELwsReceiveResult LwsThreadAppendReceived(TConstArrayView<uint8> Piece, ELwsMessagePiece PieceKind, int32 MaxMessageBytes, FString& OutMessage);

	// Called on the lws thread: how much is kept of a message whose last piece has not arrived
	int32 LwsThreadGetBufferedReceiveBytes() const { return ReceivedPieces.Num(); }

	// Called on the lws thread when LWS_CALLBACK_CLOSED / WSI_DESTROY fires
	void LwsThreadOnClosed();

	// Called on the lws thread: returns true once after SendText or Close, then the lws thread requests SERVER_WRITEABLE
	bool LwsThreadConsumeWritePending() { return bWritePending.Exchange(false); }

private:
	FCriticalSection           WsiLock;
	lws*                       Wsi;          // Nulled on close
	FLwsWebSocketServer*       Server;       // Non-owning
	FString                    Path;

	// UTF-8 pieces of the message being received, lws thread only. Converted once whole: a piece can end inside a character.
	TArray<uint8> ReceivedPieces;

	// SPSC: game/any thread pushes, lws thread pops
	TQueue<TArray<uint8>, EQueueMode::Spsc> SendQueue;

	// Set from the game thread when there is something to send or close, lws_callback_on_writable isn't thread safe
	TAtomic<bool>  bWritePending   { false };

	// Close request — set from game thread, read on lws thread
	TAtomic<bool>  bCloseRequested { false };
	TAtomic<int32> CloseCode       { 1000 };
	// CloseReason is written once before bCloseRequested is set true; safe to read after
	FString        CloseReason;
};

#endif // WITH_WEBSOCKETSERVER
