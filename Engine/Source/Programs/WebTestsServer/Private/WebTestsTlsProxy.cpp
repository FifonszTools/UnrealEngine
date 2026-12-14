// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebTestsTlsProxy.h"
#include "WebTestsTlsCerts.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "IPAddress.h"
#include "Misc/Paths.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "SslServer.h"
#include "SslServerChannel.h"
#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogWebTestsTlsProxy, Log, All);

namespace UE::WebTestsServer::Private
{
	/** Bytes moved per socket or OpenSSL call. Matches the maximum TLS record payload. */
	constexpr int32 IoChunkSize = 16 * 1024;

	/** Most plaintext buffered while looking for the end of the request headers. */
	constexpr int32 MaxRequestHeadBytes = 32 * 1024;

	/** Reading from one side stops while this much data is still waiting to be sent to the other side. */
	constexpr int32 MaxBufferedBytes = 256 * 1024;

	constexpr int32 MaxSessions = 512;
	constexpr int32 MaxAcceptsPerListenerPerLoop = 64;
	constexpr int32 ListenBacklog = 256;

	constexpr double HandshakeTimeoutSeconds = 15.0;
	constexpr double BackendConnectTimeoutSeconds = 5.0;
	constexpr double IdleTimeoutSeconds = 120.0;
	constexpr double CloseTimeoutSeconds = 5.0;

	/** The TLS ports, in port offset order. */
	enum class ETlsScenario : uint8
	{
		Valid,
		WrongHost,
		Expired,
		NotYetValid,
		SelfSigned,
		UntrustedCa,
		MissingIntermediate,
		Tls12Only,
		Tls13Only,
		LegacyTls,
		Count
	};

	struct FTlsScenarioDescription
	{
		/** Key of the port in /webtests/ssltests/info. */
		const TCHAR* Name;

		/** Whether a client validating the certificate and protocol version correctly must fail the handshake. */
		bool bClientMustReject;
	};

	static const FTlsScenarioDescription ScenarioDescriptions[] =
	{
		{ TEXT("valid"),                false },
		{ TEXT("wrong_host"),           true },
		{ TEXT("expired"),              true },
		{ TEXT("not_yet_valid"),        true },
		{ TEXT("self_signed"),          true },
		{ TEXT("untrusted_ca"),         true },
		{ TEXT("missing_intermediate"), true },
		{ TEXT("tls12_only"),           false },
		{ TEXT("tls13_only"),           false },
		{ TEXT("legacy_tls"),           true },
	};
	static_assert(UE_ARRAY_COUNT(ScenarioDescriptions) == static_cast<int32>(ETlsScenario::Count), "Every scenario needs a description");

	constexpr int32 ScenarioCount = static_cast<int32>(ETlsScenario::Count);

	/** Offset from the base port, and key in /webtests/ssltests/info, of the port whose TLS the HTTP server terminates. */
	constexpr int32 DirectHttpsPortOffset = ScenarioCount;
	static const TCHAR* const DirectHttpsPortName = TEXT("direct_https");

	/** Same, of the port whose TLS the WebSocket server terminates. */
	constexpr int32 DirectWssPortOffset = DirectHttpsPortOffset + 1;
	static const TCHAR* const DirectWssPortName = TEXT("direct_wss");

	constexpr int32 LastPortOffset = DirectWssPortOffset;

	/** Byte FIFO that consumes from the front without moving the remaining bytes on every call. */
	class FByteQueue
	{
	public:
		int32 Num() const
		{
			return Data.Num() - Head;
		}

		bool IsEmpty() const
		{
			return Num() == 0;
		}

		const uint8* GetData() const
		{
			return Data.GetData() + Head;
		}

		void Append(const uint8* Bytes, int32 Count)
		{
			Data.Append(Bytes, Count);
		}

		void Consume(int32 Count)
		{
			check(Count >= 0 && Count <= Num());
			Head += Count;
			if (Head == Data.Num())
			{
				Data.Reset();
				Head = 0;
			}
			else if (Head >= 64 * 1024 && Head * 2 >= Data.Num())
			{
				Data.RemoveAt(0, Head, EAllowShrinking::No);
				Head = 0;
			}
		}

		void Reset()
		{
			Data.Reset();
			Head = 0;
		}

	private:
		TArray<uint8> Data;
		int32 Head = 0;
	};

	/** One TLS port. */
	struct FTlsProxyListener
	{
		FString Name;
		uint32 Port = 0;
		bool bClientMustReject = false;
		TSharedPtr<ISslServerContext> Context;
		FUniqueSocket Socket;
	};

	/** Returns the offset just past the first "\r\n\r\n" at or after SearchFrom, or INDEX_NONE. */
	static int32 FindHeaderEnd(const TArray<uint8>& Bytes, int32 SearchFrom)
	{
		for (int32 Index = FMath::Max(SearchFrom, 0); Index + 3 < Bytes.Num(); ++Index)
		{
			if (Bytes[Index] == '\r' && Bytes[Index + 1] == '\n' && Bytes[Index + 2] == '\r' && Bytes[Index + 3] == '\n')
			{
				return Index + 4;
			}
		}
		return INDEX_NONE;
	}

	/** Whether the request headers carry "Upgrade: websocket" (case-insensitive), the start of a WebSocket handshake. */
	static bool IsWebSocketUpgrade(const TArray<uint8>& RequestHead)
	{
		int32 HeaderEnd = FindHeaderEnd(RequestHead, 0);
		if (HeaderEnd == INDEX_NONE)
		{
			HeaderEnd = RequestHead.Num();
		}

		const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(RequestHead.GetData()), HeaderEnd);
		const FString Head = FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());

		TArray<FString> Lines;
		Head.ParseIntoArray(Lines, TEXT("\r\n"), true);
		// Line 0 is the request line.
		for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
		{
			const FString& Line = Lines[LineIndex];
			int32 ColonIndex = INDEX_NONE;
			if (!Line.FindChar(TCHAR(':'), ColonIndex))
			{
				continue;
			}

			if (Line.Left(ColonIndex).TrimStartAndEnd().Equals(TEXT("Upgrade"), ESearchCase::IgnoreCase)
				&& Line.Mid(ColonIndex + 1).Contains(TEXT("websocket"), ESearchCase::IgnoreCase))
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * One client connection on a TLS port.
	 *
	 * The TLS session is an ISslServerChannel: ciphertext received from the client socket goes into the channel,
	 * and whatever outbound ciphertext the channel holds is sent to the client socket. Once the handshake completes,
	 * the decrypted request headers decide the backend, and from then on plaintext is pumped in both directions.
	 * The backend connection is only opened after a successful handshake.
	 */
	class FTlsProxySession
	{
	public:
		FTlsProxySession(const FTlsProxyListener& InListener, ISocketSubsystem& InSocketSubsystem, FUniqueSocket&& InClient, uint64 InId, uint32 InHttpBackendPort, uint32 InWsBackendPort)
			: Listener(InListener)
			, SocketSubsystem(InSocketSubsystem)
			, Client(MoveTemp(InClient))
			, Id(InId)
			, HttpBackendPort(InHttpBackendPort)
			, WsBackendPort(InWsBackendPort)
		{
		}

		FTlsProxySession(const FTlsProxySession&) = delete;
		FTlsProxySession& operator=(const FTlsProxySession&) = delete;

		bool Init(double Now)
		{
			StateStartTime = Now;
			LastActivityTime = Now;

			TSharedRef<FInternetAddr> PeerAddress = SocketSubsystem.CreateInternetAddr();
			if (Client->GetPeerAddress(*PeerAddress))
			{
				PeerDescription = PeerAddress->ToString(true);
			}

			Client->SetNonBlocking(true);
			Client->SetNoDelay(true);

			// The proxy runs TLS sessions itself, which outside the engine's own servers only a test server has reason to do.
			PRAGMA_DISABLE_INTERNAL_WARNINGS
			Channel = Listener.Context->CreateChannel();
			PRAGMA_ENABLE_INTERNAL_WARNINGS
			if (!Channel.IsValid())
			{
				UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to create the TLS session", *Describe());
				return false;
			}
			return true;
		}

		/** Moves data as far as possible without blocking. Returns false once the session is finished. */
		bool Tick(double Now, bool& bOutDidWork)
		{
			ReceiveFromClient(Now, bOutDidWork);

			switch (State)
			{
			case EState::Handshake:
				ContinueHandshake(Now);
				break;

			case EState::SniffRequest:
			case EState::ConnectBackend:
			case EState::Proxy:
				ReadPlaintext(Now);
				break;

			default:
				break;
			}

			if (State == EState::ConnectBackend)
			{
				ContinueBackendConnect(Now);
			}

			if (State == EState::Proxy)
			{
				SendToBackend(Now, bOutDidWork);
			}

			if (State == EState::Proxy)
			{
				ReceiveFromBackend(Now, bOutDidWork);
				WritePlaintextToTls();
				if (bBackendReceiveClosed && PlaintextToClient.IsEmpty())
				{
					// The backend has finished and everything it sent is encrypted: end the TLS stream with close_notify.
					ShutdownTlsAndClose(Now);
				}
			}

			if (State != EState::Done)
			{
				SendToClient(Now, bOutDidWork);
			}

			if (State == EState::Close)
			{
				ContinueClose(Now);
			}

			CheckTimeouts(Now);
			return State != EState::Done;
		}

	private:
		enum class EState : uint8
		{
			/** Waiting for the TLS handshake to complete. */
			Handshake,
			/** Handshake done, buffering decrypted bytes until the request headers are complete. */
			SniffRequest,
			/** Waiting for the non-blocking connect to the backend. Decrypted bytes are queued meanwhile. */
			ConnectBackend,
			/** Pumping plaintext between the TLS stream and the backend. */
			Proxy,
			/** Sending what is left for the client, then closing. Nothing is forwarded to the backend any more. */
			Close,
			/** Finished, ready to be destroyed. */
			Done
		};

		FString Describe() const
		{
			return FString::Printf(TEXT("[%s :%u #%llu %s]"), *Listener.Name, Listener.Port, Id, *PeerDescription);
		}

		void EnterState(EState NewState, double Now)
		{
			State = NewState;
			StateStartTime = Now;
		}

		bool IsLastSocketErrorWouldBlock() const
		{
			return SocketSubsystem.GetLastErrorCode() == SE_EWOULDBLOCK;
		}

		/** Ends the session immediately, without flushing anything. */
		void Abort()
		{
			State = EState::Done;
		}

		/** Stops forwarding, closes the backend, and lets Tick send what is queued for the client before closing. */
		void BeginClose(double Now)
		{
			Backend.Reset();
			PlaintextToBackend.Reset();
			PlaintextToClient.Reset();
			RequestHead.Empty();
			EnterState(EState::Close, Now);
		}

		/** Queues close_notify for the client and closes. */
		void ShutdownTlsAndClose(double Now)
		{
			Channel->Shutdown();
			BeginClose(Now);
		}

		void ReceiveFromClient(double Now, bool& bOutDidWork)
		{
			if (bClientReceiveClosed || State == EState::Done)
			{
				return;
			}

			uint8 Buffer[IoChunkSize];

			if (State == EState::Close)
			{
				// Read and discard until the client closes. Closing a socket with unread data would reset the
				// connection, which can discard the alert or close_notify still in flight to the client.
				for (int32 Iteration = 0; Iteration < 16; ++Iteration)
				{
					int32 BytesRead = 0;
					if (!Client->Recv(Buffer, IoChunkSize, BytesRead))
					{
						bClientReceiveClosed = true;
						return;
					}
					if (BytesRead <= 0)
					{
						return;
					}
					bOutDidWork = true;
				}
				return;
			}

			// Applies back pressure: no more ciphertext is accepted while the backend is not draining plaintext.
			if (PlaintextToBackend.Num() >= MaxBufferedBytes || Channel->GetBufferedInboundSize() >= MaxBufferedBytes)
			{
				return;
			}

			for (int32 Iteration = 0; Iteration < 4; ++Iteration)
			{
				int32 BytesRead = 0;
				if (!Client->Recv(Buffer, IoChunkSize, BytesRead))
				{
					// End of stream or connection error. The channel has whatever was received before it.
					bClientReceiveClosed = true;
					return;
				}
				if (BytesRead <= 0)
				{
					return;
				}

				Channel->ReceiveCiphertext(MakeConstArrayView(Buffer, BytesRead));
				bOutDidWork = true;
				LastActivityTime = Now;
			}
		}

		void ContinueHandshake(double Now)
		{
			const ESslChannelResult Result = Channel->Handshake();
			if (Result == ESslChannelResult::Ok)
			{
				if (Listener.bClientMustReject)
				{
					// Still forwarded, so the client test sees a successful request and reports the missing validation.
					// Some clients verify the certificate only after the handshake and close the connection then, which is
					// why this is not a warning.
					UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: handshake completed although a validating client must reject this port; forwarding whatever the client sends (%ls)",
						*Describe(), *Channel->GetProtocolName());
				}
				else
				{
					UE_LOGF(LogWebTestsTlsProxy, Verbose, "%ls: handshake completed (%ls, %ls)", *Describe(), *Channel->GetProtocolName(), *Channel->GetCipherName());
				}
				EnterState(EState::SniffRequest, Now);
				return;
			}

			if (Result == ESslChannelResult::WouldBlock)
			{
				if (bClientReceiveClosed)
				{
					UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: the client closed the connection during the TLS handshake", *Describe());
					BeginClose(Now);
				}
				return;
			}

			// Expected for every port a validating client must reject, so not reported as a server error.
			UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS handshake failed: %ls", *Describe(), *Channel->GetErrorString());
			// Whatever alert the channel queued is still sent before closing.
			BeginClose(Now);
		}

		void ReadPlaintext(double Now)
		{
			uint8 Buffer[IoChunkSize];
			while (!bClientStreamEnded && PlaintextToBackend.Num() < MaxBufferedBytes && State != EState::Close && State != EState::Done)
			{
				int32 BytesRead = 0;
				const ESslChannelResult Result = Channel->ReadPlaintext(MakeArrayView(Buffer, IoChunkSize), BytesRead);
				if (Result == ESslChannelResult::Ok)
				{
					DeliverPlaintext(Buffer, BytesRead, Now);
					continue;
				}
				if (Result == ESslChannelResult::WouldBlock)
				{
					// Every complete record has been read. If the socket has also ended, nothing more can arrive.
					if (bClientReceiveClosed)
					{
						bClientStreamEnded = true;
					}
					break;
				}
				if (Result == ESslChannelResult::Closed)
				{
					// close_notify from the client.
					bClientStreamEnded = true;
					break;
				}

				UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS read failed: %ls", *Describe(), *Channel->GetErrorString());
				Abort();
				return;
			}

			if (State == EState::SniffRequest && bClientStreamEnded)
			{
				if (RequestHead.IsEmpty())
				{
					ShutdownTlsAndClose(Now);
				}
				else
				{
					ConnectBackend(Now);
				}
			}
		}

		void DeliverPlaintext(const uint8* Bytes, int32 Count, double Now)
		{
			if (State != EState::SniffRequest)
			{
				PlaintextToBackend.Append(Bytes, Count);
				return;
			}

			const int32 SearchFrom = RequestHead.Num() - 3;
			RequestHead.Append(Bytes, Count);
			if (FindHeaderEnd(RequestHead, SearchFrom) != INDEX_NONE || RequestHead.Num() >= MaxRequestHeadBytes)
			{
				ConnectBackend(Now);
			}
		}

		void ConnectBackend(double Now)
		{
			const bool bWebSocket = IsWebSocketUpgrade(RequestHead);
			const uint32 BackendPort = bWebSocket ? WsBackendPort : HttpBackendPort;

			PlaintextToBackend.Append(RequestHead.GetData(), RequestHead.Num());
			RequestHead.Empty();

			TSharedRef<FInternetAddr> BackendAddress = SocketSubsystem.CreateInternetAddr(FNetworkProtocolTypes::IPv4);
			BackendAddress->SetLoopbackAddress();
			BackendAddress->SetPort(static_cast<int32>(BackendPort));

			Backend = SocketSubsystem.CreateUniqueSocket(NAME_Stream, TEXT("WebTestsTlsProxyBackend"), BackendAddress->GetProtocolType());
			if (!Backend.IsValid())
			{
				UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to create the backend socket", *Describe());
				Abort();
				return;
			}

			Backend->SetNonBlocking(true);
			Backend->SetNoDelay(true);
			if (!Backend->Connect(*BackendAddress))
			{
				UE_LOGF(LogWebTestsTlsProxy, Warning, "%ls: failed to connect to %ls", *Describe(), *BackendAddress->ToString(true));
				Abort();
				return;
			}

			UE_LOGF(LogWebTestsTlsProxy, Verbose, "%ls: forwarding to %ls (%ls)", *Describe(), *BackendAddress->ToString(true), bWebSocket ? TEXT("WebSocket") : TEXT("HTTP"));
			EnterState(EState::ConnectBackend, Now);
		}

		void ContinueBackendConnect(double Now)
		{
			// A non-blocking connect has completed once the socket becomes writable.
			if (Backend->Wait(ESocketWaitConditions::WaitForWrite, FTimespan::Zero()))
			{
				EnterState(EState::Proxy, Now);
				LastActivityTime = Now;
				return;
			}

			if (Backend->GetConnectionState() == SCS_ConnectionError || Now - StateStartTime > BackendConnectTimeoutSeconds)
			{
				UE_LOGF(LogWebTestsTlsProxy, Warning, "%ls: could not connect to the backend", *Describe());
				Abort();
			}
		}

		void SendToBackend(double Now, bool& bOutDidWork)
		{
			while (!PlaintextToBackend.IsEmpty())
			{
				int32 BytesSent = 0;
				if (!Backend->Send(PlaintextToBackend.GetData(), FMath::Min(PlaintextToBackend.Num(), 4 * IoChunkSize), BytesSent))
				{
					if (IsLastSocketErrorWouldBlock())
					{
						break;
					}
					UE_LOGF(LogWebTestsTlsProxy, Log, "%ls: the backend connection failed while sending", *Describe());
					Abort();
					return;
				}
				if (BytesSent <= 0)
				{
					break;
				}

				PlaintextToBackend.Consume(BytesSent);
				bOutDidWork = true;
				LastActivityTime = Now;
			}

			// Passes the end of the client stream on as a half-close, so the backend still sends its response.
			if (PlaintextToBackend.IsEmpty() && bClientStreamEnded && !bBackendWriteShutdown)
			{
				Backend->Shutdown(ESocketShutdownMode::Write);
				bBackendWriteShutdown = true;
			}
		}

		void ReceiveFromBackend(double Now, bool& bOutDidWork)
		{
			if (bBackendReceiveClosed)
			{
				return;
			}

			uint8 Buffer[IoChunkSize];
			for (int32 Iteration = 0; Iteration < 4; ++Iteration)
			{
				// Applies back pressure: the backend is not read while the client is not draining ciphertext.
				if (PlaintextToClient.Num() >= MaxBufferedBytes
					|| Channel->GetOutboundCiphertext().Num() >= MaxBufferedBytes)
				{
					return;
				}

				int32 BytesRead = 0;
				if (!Backend->Recv(Buffer, IoChunkSize, BytesRead))
				{
					bBackendReceiveClosed = true;
					return;
				}
				if (BytesRead <= 0)
				{
					return;
				}

				PlaintextToClient.Append(Buffer, BytesRead);
				bOutDidWork = true;
				LastActivityTime = Now;
			}
		}

		void WritePlaintextToTls()
		{
			while (!PlaintextToClient.IsEmpty())
			{
				int32 BytesWritten = 0;
				const ESslChannelResult Result = Channel->WritePlaintext(MakeConstArrayView(PlaintextToClient.GetData(), FMath::Min(PlaintextToClient.Num(), IoChunkSize)), BytesWritten);
				if (Result == ESslChannelResult::Ok && BytesWritten > 0)
				{
					PlaintextToClient.Consume(BytesWritten);
					continue;
				}
				if (Result == ESslChannelResult::Ok || Result == ESslChannelResult::WouldBlock)
				{
					// Retried with the same bytes on the next tick.
					return;
				}

				UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS write failed: %ls", *Describe(), *Channel->GetErrorString());
				Abort();
				return;
			}
		}

		void SendToClient(double Now, bool& bOutDidWork)
		{
			while (true)
			{
				const TConstArrayView<uint8> Ciphertext = Channel->GetOutboundCiphertext();
				if (Ciphertext.IsEmpty())
				{
					break;
				}

				int32 BytesSent = 0;
				if (!Client->Send(Ciphertext.GetData(), FMath::Min(Ciphertext.Num(), 4 * IoChunkSize), BytesSent))
				{
					if (IsLastSocketErrorWouldBlock())
					{
						break;
					}
					UE_LOGF(LogWebTestsTlsProxy, Log, "%ls: the client connection failed while sending", *Describe());
					Abort();
					return;
				}
				if (BytesSent <= 0)
				{
					break;
				}

				Channel->ConsumeOutboundCiphertext(BytesSent);
				bOutDidWork = true;
				LastActivityTime = Now;
			}
		}

		void ContinueClose(double Now)
		{
			const bool bTimedOut = Now - StateStartTime > CloseTimeoutSeconds;
			if (!Channel->GetOutboundCiphertext().IsEmpty())
			{
				if (bTimedOut)
				{
					Abort();
				}
				return;
			}

			if (!bClientWriteShutdown)
			{
				Client->Shutdown(ESocketShutdownMode::Write);
				bClientWriteShutdown = true;
			}

			if (bClientReceiveClosed || bTimedOut)
			{
				State = EState::Done;
			}
		}

		void CheckTimeouts(double Now)
		{
			switch (State)
			{
			case EState::Handshake:
				if (Now - StateStartTime > HandshakeTimeoutSeconds)
				{
					UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS handshake timed out", *Describe());
					Abort();
				}
				break;

			case EState::SniffRequest:
			case EState::Proxy:
				if (Now - LastActivityTime > IdleTimeoutSeconds)
				{
					UE_LOGF(LogWebTestsTlsProxy, Verbose, "%ls: closing idle connection", *Describe());
					ShutdownTlsAndClose(Now);
				}
				break;

			default:
				break;
			}
		}

		const FTlsProxyListener& Listener;
		ISocketSubsystem& SocketSubsystem;
		FUniqueSocket Client;
		FUniqueSocket Backend;
		const uint64 Id;
		const uint32 HttpBackendPort;
		const uint32 WsBackendPort;
		FString PeerDescription;

		/** The TLS session with the client. Its outbound ciphertext is what waits to be sent to the client socket. */
		TUniquePtr<ISslServerChannel> Channel;

		/** Decrypted client bytes waiting to be sent to the backend. */
		FByteQueue PlaintextToBackend;
		/** Backend bytes waiting to be encrypted for the client. */
		FByteQueue PlaintextToClient;
		/** Decrypted client bytes received before the backend was chosen. */
		TArray<uint8> RequestHead;

		EState State = EState::Handshake;
		double StateStartTime = 0.0;
		double LastActivityTime = 0.0;

		/** The client socket reported end of stream or an error; everything it sent is in the channel. */
		bool bClientReceiveClosed = false;
		/** No more plaintext can come from the client (close_notify, or end of stream after the last record). */
		bool bClientStreamEnded = false;
		bool bClientWriteShutdown = false;
		bool bBackendWriteShutdown = false;
		bool bBackendReceiveClosed = false;
	};

	/**
	 * Owns every listener and session. All of them are only touched by this thread once it runs, so no locking
	 * is needed.
	 */
	class FTlsProxyThread final : public FRunnable
	{
	public:
		FTlsProxyThread(ISocketSubsystem& InSocketSubsystem, TArray<TUniquePtr<FTlsProxyListener>>&& InListeners, uint32 InHttpBackendPort, uint32 InWsBackendPort)
			: SocketSubsystem(InSocketSubsystem)
			, Listeners(MoveTemp(InListeners))
			, HttpBackendPort(InHttpBackendPort)
			, WsBackendPort(InWsBackendPort)
		{
		}

		virtual uint32 Run() override
		{
			while (!bStopRequested.load(std::memory_order_relaxed))
			{
				const double Now = FPlatformTime::Seconds();
				bool bDidWork = false;

				AcceptConnections(Now, bDidWork);

				for (int32 SessionIndex = Sessions.Num() - 1; SessionIndex >= 0; --SessionIndex)
				{
					if (!Sessions[SessionIndex]->Tick(Now, bDidWork))
					{
						Sessions.RemoveAtSwap(SessionIndex, EAllowShrinking::No);
					}
				}

				if (!bDidWork)
				{
					FPlatformProcess::SleepNoStats(0.001f);
				}
			}

			Sessions.Empty();
			// Frees this thread's OpenSSL error queue and other thread-local state.
			OPENSSL_thread_stop();
			return 0;
		}

		virtual void Stop() override
		{
			bStopRequested.store(true, std::memory_order_relaxed);
		}

	private:
		void AcceptConnections(double Now, bool& bOutDidWork)
		{
			for (const TUniquePtr<FTlsProxyListener>& Listener : Listeners)
			{
				for (int32 AcceptIndex = 0; AcceptIndex < MaxAcceptsPerListenerPerLoop; ++AcceptIndex)
				{
					bool bHasPendingConnection = false;
					if (!Listener->Socket->HasPendingConnection(bHasPendingConnection) || !bHasPendingConnection)
					{
						break;
					}

					FUniqueSocket ClientSocket(Listener->Socket->Accept(TEXT("WebTestsTlsProxyClient")), FSocketDeleter(&SocketSubsystem));
					if (!ClientSocket.IsValid())
					{
						break;
					}
					bOutDidWork = true;

					if (Sessions.Num() >= MaxSessions)
					{
						UE_LOGF(LogWebTestsTlsProxy, Warning, "[%ls :%u] refusing a connection: %d connections are already open", *Listener->Name, Listener->Port, MaxSessions);
						continue;
					}

					TUniquePtr<FTlsProxySession> Session = MakeUnique<FTlsProxySession>(*Listener, SocketSubsystem, MoveTemp(ClientSocket), NextSessionId++, HttpBackendPort, WsBackendPort);
					if (Session->Init(Now))
					{
						Sessions.Add(MoveTemp(Session));
					}
				}
			}
		}

		ISocketSubsystem& SocketSubsystem;
		/** Declared before Sessions so that sessions, which reference their listener, are destroyed first. */
		TArray<TUniquePtr<FTlsProxyListener>> Listeners;
		TArray<TUniquePtr<FTlsProxySession>> Sessions;
		const uint32 HttpBackendPort;
		const uint32 WsBackendPort;
		uint64 NextSessionId = 1;
		std::atomic<bool> bStopRequested { false };
	};

	static TSharedPtr<ISslServerContext> CreateServerContext(const TCHAR* Name, const FWebTestsTlsCredential& Leaf, const FWebTestsTlsCredential* ChainCa, ESslServerProtocol MinimumProtocol, ESslServerProtocol MaximumProtocol, const TCHAR* AlpnProtocol = nullptr)
	{
		TArray<uint8> CertificateChainPem;
		TArray<uint8> PrivateKeyPem;
		if (!WebTestsTlsCredentialToPem(Leaf, ChainCa, CertificateChainPem, PrivateKeyPem))
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to write the certificate chain: %ls", Name, *ConsumeOpenSslErrors());
			return nullptr;
		}

		FSslServerContextOptions Options;
		Options.MinimumProtocol = MinimumProtocol;
		Options.MaximumProtocol = MaximumProtocol;
		// Every connection performs a full handshake. A resumed session skips certificate verification and
		// pinning on the client, which would let validation tests pass on the strength of an earlier connection.
		Options.bAllowSessionResumption = false;
		if (AlpnProtocol != nullptr)
		{
			Options.AlpnProtocols.Add(AlpnProtocol);
		}

		FString Error;
		TSharedPtr<ISslServerContext> Context = ISslServerContext::Create(Options, CertificateChainPem, PrivateKeyPem, Error);
		if (!Context.IsValid())
		{
			// Not an error: a library built without some protocol versions cannot serve every scenario.
			UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: %ls", Name, *Error);
		}
		return Context;
	}

	static FUniqueSocket CreateListenSocket(ISocketSubsystem& SocketSubsystem, uint32 Port)
	{
		TSharedRef<FInternetAddr> BindAddress = SocketSubsystem.CreateInternetAddr();
		BindAddress->SetAnyAddress();
		BindAddress->SetPort(static_cast<int32>(Port));

		FUniqueSocket Socket = SocketSubsystem.CreateUniqueSocket(NAME_Stream, TEXT("WebTestsTlsProxyListener"), BindAddress->GetProtocolType());
		if (!Socket.IsValid())
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "Failed to create the listen socket for port %u", Port);
			return nullptr;
		}

		Socket->SetNonBlocking(true);
#if !PLATFORM_WINDOWS
		// Lets a restarted server bind while connections of the previous run linger in TIME_WAIT. On Windows the
		// same option would let two processes bind one port, so it is left off there.
		Socket->SetReuseAddr(true);
#endif

		if (!Socket->Bind(*BindAddress) || !Socket->Listen(ListenBacklog))
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "Failed to listen on %ls: %ls", *BindAddress->ToString(true), SocketSubsystem.GetSocketError());
			return nullptr;
		}
		return Socket;
	}

	static FString BuildInfoJson(const FWebTestsTlsPki& Pki, const uint32 (&Ports)[ScenarioCount], uint32 DirectHttpsPort, uint32 DirectWssPort)
	{
		FString Json;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("ca_pem"), Pki.RootPem);

		Writer->WriteObjectStart(TEXT("pins"));
		Writer->WriteValue(TEXT("root"), Pki.RootPin);
		Writer->WriteValue(TEXT("intermediate"), Pki.IntermediatePin);
		Writer->WriteValue(TEXT("leaf"), Pki.LeafPin);
		Writer->WriteValue(TEXT("bogus"), Pki.BogusPin);
		Writer->WriteObjectEnd();

		// 0 marks a scenario this server could not set up.
		Writer->WriteObjectStart(TEXT("ports"));
		for (int32 ScenarioIndex = 0; ScenarioIndex < ScenarioCount; ++ScenarioIndex)
		{
			Writer->WriteValue(ScenarioDescriptions[ScenarioIndex].Name, static_cast<int32>(Ports[ScenarioIndex]));
		}
		Writer->WriteValue(DirectHttpsPortName, static_cast<int32>(DirectHttpsPort));
		Writer->WriteValue(DirectWssPortName, static_cast<int32>(DirectWssPort));
		Writer->WriteObjectEnd();

		Writer->WriteArrayStart(TEXT("san"));
		for (const FString& SubjectAltName : Pki.SubjectAltNames)
		{
			Writer->WriteValue(SubjectAltName);
		}
		Writer->WriteArrayEnd();

		Writer->WriteObjectEnd();
		Writer->Close();
		return Json;
	}

	static TUniquePtr<FTlsProxyThread> GTlsProxy;
	static FRunnableThread* GTlsProxyThread = nullptr;
	static FString GSslTestInfoJson;
	static FString GSslTestRootPem;
	static TSharedPtr<ISslServerContext> GDirectHttpsContext;
	static uint32 GDirectHttpsPort = 0;
	static TSharedPtr<ISslServerContext> GDirectWssContext;
	static uint32 GDirectWssPort = 0;

	/** Reports a port of GSslTestInfoJson as 0, which tells the tests the server does not provide it. */
	static void ReportPortAsUnavailable(const TCHAR* PortName)
	{
		TSharedPtr<FJsonObject> Info;
		const TSharedPtr<FJsonObject>* Ports = nullptr;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(GSslTestInfoJson), Info) || !Info.IsValid() || !Info->TryGetObjectField(TEXT("ports"), Ports))
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "Could not report port %ls as unavailable: the TLS test info could not be read", PortName);
			return;
		}
		(*Ports)->SetNumberField(PortName, 0);

		FString Json;
		if (!FJsonSerializer::Serialize(Info.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json)))
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "Could not report port %ls as unavailable: the TLS test info could not be written", PortName);
			return;
		}
		GSslTestInfoJson = MoveTemp(Json);
	}

	static void ResetDirectPorts()
	{
		GDirectHttpsContext.Reset();
		GDirectHttpsPort = 0;
		GDirectWssContext.Reset();
		GDirectWssPort = 0;
	}
}

bool StartTlsProxies(const FWebTestsTlsSettings& Settings, uint32 HttpBackendPort, uint32 WsBackendPort)
{
	using namespace UE::WebTestsServer::Private;

	if (GTlsProxyThread != nullptr)
	{
		UE_LOGF(LogWebTestsTlsProxy, Warning, "The TLS ports are already running");
		return true;
	}

	if (Settings.BasePort == 0 || Settings.BasePort > 65535 - LastPortOffset)
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "-ssl_base_port=%u leaves no room for the %d TLS ports", Settings.BasePort, LastPortOffset + 1);
		return false;
	}

	ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (SocketSubsystem == nullptr)
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "No socket subsystem, the TLS ports are not started");
		return false;
	}

	const FString CaDirectory = Settings.CaDirectory.IsEmpty()
		? FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WebTestsServer"), TEXT("Certs"))
		: Settings.CaDirectory;

	FWebTestsTlsPki Pki;
	if (!CreateWebTestsTlsPki(CaDirectory, Settings.ExtraSubjectAltNames, Pki))
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "Failed to create the test certificates, the TLS ports are not started");
		return false;
	}

	struct FScenarioConfig
	{
		const FWebTestsTlsCredential* Leaf;
		const FWebTestsTlsCredential* ChainCa;
		ESslServerProtocol MinimumProtocol;
		ESslServerProtocol MaximumProtocol;
	};

	// The mismatch scenarios differ from "valid" in one property only.
	const FScenarioConfig Configs[] =
	{
		/* Valid */               { &Pki.ValidLeaf,               &Pki.Intermediate,          ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* WrongHost */           { &Pki.WrongHostLeaf,           &Pki.Intermediate,          ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* Expired */             { &Pki.ExpiredLeaf,             &Pki.Intermediate,          ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* NotYetValid */         { &Pki.NotYetValidLeaf,         &Pki.Intermediate,          ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* SelfSigned */          { &Pki.SelfSignedLeaf,          nullptr,                    ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* UntrustedCa */         { &Pki.UntrustedLeaf,           &Pki.UntrustedIntermediate, ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* MissingIntermediate */ { &Pki.MissingIntermediateLeaf, nullptr,                    ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3 },
		/* Tls12Only */           { &Pki.ValidLeaf,               &Pki.Intermediate,          ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_2 },
		/* Tls13Only */           { &Pki.ValidLeaf,               &Pki.Intermediate,          ESslServerProtocol::TLSv1_3, ESslServerProtocol::TLSv1_3 },
		/* LegacyTls */           { &Pki.ValidLeaf,               &Pki.Intermediate,          ESslServerProtocol::TLSv1,   ESslServerProtocol::TLSv1_1 },
	};
	static_assert(UE_ARRAY_COUNT(Configs) == ScenarioCount, "Every scenario needs a configuration");

	uint32 Ports[ScenarioCount] = {};
	TArray<TUniquePtr<FTlsProxyListener>> Listeners;
	for (int32 ScenarioIndex = 0; ScenarioIndex < ScenarioCount; ++ScenarioIndex)
	{
		const FTlsScenarioDescription& Description = ScenarioDescriptions[ScenarioIndex];
		const FScenarioConfig& Config = Configs[ScenarioIndex];
		const uint32 Port = Settings.BasePort + ScenarioIndex;

		TSharedPtr<ISslServerContext> Context = CreateServerContext(Description.Name, *Config.Leaf, Config.ChainCa, Config.MinimumProtocol, Config.MaximumProtocol);
		if (!Context.IsValid())
		{
			UE_LOGF(LogWebTestsTlsProxy, Display, "TLS scenario %ls is unavailable and reported with port 0", Description.Name);
			continue;
		}

		FUniqueSocket Socket = CreateListenSocket(*SocketSubsystem, Port);
		if (!Socket.IsValid())
		{
			continue;
		}

		TUniquePtr<FTlsProxyListener> Listener = MakeUnique<FTlsProxyListener>();
		Listener->Name = Description.Name;
		Listener->Port = Port;
		Listener->bClientMustReject = Description.bClientMustReject;
		Listener->Context = MoveTemp(Context);
		Listener->Socket = MoveTemp(Socket);
		Listeners.Add(MoveTemp(Listener));
		Ports[ScenarioIndex] = Port;

		UE_LOGF(LogWebTestsTlsProxy, Display, "TLS scenario %ls listening on https://0.0.0.0:%u/ and wss://0.0.0.0:%u/", Description.Name, Port, Port);
	}

	if (Listeners.IsEmpty())
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "No TLS port could be started");
		return false;
	}

	// The server speaks HTTP/1.x only, so this port refuses clients that insist on another protocol.
	GDirectHttpsContext = CreateServerContext(DirectHttpsPortName, Pki.ValidLeaf, &Pki.Intermediate, ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3, TEXT("http/1.1"));
	GDirectHttpsPort = GDirectHttpsContext.IsValid() ? Settings.BasePort + DirectHttpsPortOffset : 0;

	GDirectWssContext = CreateServerContext(DirectWssPortName, Pki.ValidLeaf, &Pki.Intermediate, ESslServerProtocol::TLSv1_2, ESslServerProtocol::TLSv1_3);
	GDirectWssPort = GDirectWssContext.IsValid() ? Settings.BasePort + DirectWssPortOffset : 0;

	GSslTestInfoJson = BuildInfoJson(Pki, Ports, GDirectHttpsPort, GDirectWssPort);
	GSslTestRootPem = Pki.RootPem;

	// The contexts hold their own references to the certificates and keys, so Pki can go out of scope.
	GTlsProxy = MakeUnique<FTlsProxyThread>(*SocketSubsystem, MoveTemp(Listeners), HttpBackendPort, WsBackendPort);
	GTlsProxyThread = FRunnableThread::Create(GTlsProxy.Get(), TEXT("WebTestsTlsProxy"), 0, TPri_Normal);
	if (GTlsProxyThread == nullptr)
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "Failed to start the TLS proxy thread");
		GTlsProxy.Reset();
		GSslTestInfoJson.Empty();
		GSslTestRootPem.Empty();
		ResetDirectPorts();
		return false;
	}

	UE_LOGF(LogWebTestsTlsProxy, Display, "TLS test root: %ls (install it in the OS trust store for clients whose HTTP stack only trusts that store)",
		*FPaths::Combine(Pki.RootDirectory, TEXT("root.pem")));
	return true;
}

void StopTlsProxies()
{
	using namespace UE::WebTestsServer::Private;

	if (GTlsProxyThread != nullptr)
	{
		// Calls FTlsProxyThread::Stop and waits for Run to return.
		GTlsProxyThread->Kill(true);
		delete GTlsProxyThread;
		GTlsProxyThread = nullptr;
	}
	GTlsProxy.Reset();
	GSslTestInfoJson.Empty();
	GSslTestRootPem.Empty();
	ResetDirectPorts();
}

void WithdrawDirectHttpsPort()
{
	using namespace UE::WebTestsServer::Private;

	ReportPortAsUnavailable(DirectHttpsPortName);
	GDirectHttpsContext.Reset();
	GDirectHttpsPort = 0;
}

TSharedPtr<ISslServerContext> GetDirectWssContext(uint32& OutPort)
{
	using namespace UE::WebTestsServer::Private;

	OutPort = GDirectWssPort;
	return GDirectWssContext;
}

void WithdrawDirectWssPort()
{
	using namespace UE::WebTestsServer::Private;

	ReportPortAsUnavailable(DirectWssPortName);
	GDirectWssContext.Reset();
	GDirectWssPort = 0;
}

TSharedPtr<ISslServerContext> GetDirectHttpsContext(uint32& OutPort)
{
	using namespace UE::WebTestsServer::Private;

	OutPort = GDirectHttpsPort;
	return GDirectHttpsContext;
}

bool GetSslTestInfo(FString& OutInfoJson, FString& OutRootPem)
{
	using namespace UE::WebTestsServer::Private;

	if (GSslTestInfoJson.IsEmpty())
	{
		return false;
	}
	OutInfoJson = GSslTestInfoJson;
	OutRootPem = GSslTestRootPem;
	return true;
}
