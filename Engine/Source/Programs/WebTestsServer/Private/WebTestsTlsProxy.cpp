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
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonWriter.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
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

	struct FSslCtxDeleter
	{
		void operator()(SSL_CTX* Context) const
		{
			SSL_CTX_free(Context);
		}
	};
	using FSslCtxPtr = TUniquePtr<SSL_CTX, FSslCtxDeleter>;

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
		FSslCtxPtr Context;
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
	 * The TLS engine works on memory BIOs: ciphertext received from the client socket is written into NetworkIn,
	 * and whatever OpenSSL produces in NetworkOut is sent to the client socket. Once the handshake completes, the
	 * decrypted request headers decide the backend, and from then on plaintext is pumped in both directions.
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

		~FTlsProxySession()
		{
			// Also frees NetworkIn and NetworkOut, which SSL_set_bio handed over to Ssl.
			SSL_free(Ssl);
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

			Ssl = SSL_new(Listener.Context.Get());
			BIO* NewNetworkIn = BIO_new(BIO_s_mem());
			BIO* NewNetworkOut = BIO_new(BIO_s_mem());
			if (Ssl == nullptr || NewNetworkIn == nullptr || NewNetworkOut == nullptr)
			{
				BIO_free(NewNetworkIn);
				BIO_free(NewNetworkOut);
				UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to create the TLS session: %ls", *Describe(), *ConsumeOpenSslErrors());
				return false;
			}

			// An empty BIO means "no data yet" (retry), not end of stream. The end of the client stream is tracked
			// separately through bClientReceiveClosed.
			BIO_set_mem_eof_return(NewNetworkIn, -1);
			BIO_set_mem_eof_return(NewNetworkOut, -1);
			SSL_set_bio(Ssl, NewNetworkIn, NewNetworkOut);
			NetworkIn = NewNetworkIn;
			NetworkOut = NewNetworkOut;
			SSL_set_accept_state(Ssl);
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
				DrainNetworkOut();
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
			/** Waiting for SSL_accept to complete. */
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

		/** Queues close_notify for the client and closes. Only valid once the handshake has completed. */
		void ShutdownTlsAndClose(double Now)
		{
			ERR_clear_error();
			SSL_shutdown(Ssl);
			ERR_clear_error();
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
			if (PlaintextToBackend.Num() >= MaxBufferedBytes || static_cast<int64>(BIO_ctrl_pending(NetworkIn)) >= MaxBufferedBytes)
			{
				return;
			}

			for (int32 Iteration = 0; Iteration < 4; ++Iteration)
			{
				int32 BytesRead = 0;
				if (!Client->Recv(Buffer, IoChunkSize, BytesRead))
				{
					// End of stream or connection error. OpenSSL sees whatever was received before it.
					bClientReceiveClosed = true;
					return;
				}
				if (BytesRead <= 0)
				{
					return;
				}

				if (BIO_write(NetworkIn, Buffer, BytesRead) != BytesRead)
				{
					UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to buffer received data: %ls", *Describe(), *ConsumeOpenSslErrors());
					Abort();
					return;
				}
				bOutDidWork = true;
				LastActivityTime = Now;
			}
		}

		void ContinueHandshake(double Now)
		{
			ERR_clear_error();
			const int Result = SSL_accept(Ssl);
			if (Result == 1)
			{
				if (Listener.bClientMustReject)
				{
					// Still forwarded, so the client test sees a successful request and reports the missing validation.
					// Some clients verify the certificate only after the handshake and close the connection then, which is
					// why this is not a warning.
					UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: handshake completed although a validating client must reject this port; forwarding whatever the client sends (%hs)",
						*Describe(), SSL_get_version(Ssl));
				}
				else
				{
					UE_LOGF(LogWebTestsTlsProxy, Verbose, "%ls: handshake completed (%hs, %hs)", *Describe(), SSL_get_version(Ssl), SSL_get_cipher_name(Ssl));
				}
				EnterState(EState::SniffRequest, Now);
				return;
			}

			const int Error = SSL_get_error(Ssl, Result);
			if (Error == SSL_ERROR_WANT_READ || Error == SSL_ERROR_WANT_WRITE)
			{
				if (bClientReceiveClosed)
				{
					UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: the client closed the connection during the TLS handshake", *Describe());
					BeginClose(Now);
				}
				return;
			}

			// Expected for every port a validating client must reject, so not reported as a server error.
			UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS handshake failed (SSL error %d): %ls", *Describe(), Error, *ConsumeOpenSslErrors());
			// Whatever alert OpenSSL queued is still sent before closing.
			BeginClose(Now);
		}

		void ReadPlaintext(double Now)
		{
			uint8 Buffer[IoChunkSize];
			while (!bClientStreamEnded && PlaintextToBackend.Num() < MaxBufferedBytes && State != EState::Close && State != EState::Done)
			{
				ERR_clear_error();
				const int Result = SSL_read(Ssl, Buffer, IoChunkSize);
				if (Result > 0)
				{
					DeliverPlaintext(Buffer, Result, Now);
					continue;
				}

				const int Error = SSL_get_error(Ssl, Result);
				if (Error == SSL_ERROR_WANT_READ)
				{
					// Every complete record has been read. If the socket has also ended, nothing more can arrive.
					if (bClientReceiveClosed)
					{
						bClientStreamEnded = true;
					}
					break;
				}
				if (Error == SSL_ERROR_WANT_WRITE)
				{
					break;
				}
				if (Error == SSL_ERROR_ZERO_RETURN)
				{
					// close_notify from the client.
					bClientStreamEnded = true;
					break;
				}

				UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS read failed (SSL error %d): %ls", *Describe(), Error, *ConsumeOpenSslErrors());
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
					|| ClientOut.Num() + static_cast<int64>(BIO_ctrl_pending(NetworkOut)) >= MaxBufferedBytes)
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
				ERR_clear_error();
				const int Result = SSL_write(Ssl, PlaintextToClient.GetData(), FMath::Min(PlaintextToClient.Num(), IoChunkSize));
				if (Result > 0)
				{
					PlaintextToClient.Consume(Result);
					continue;
				}

				const int Error = SSL_get_error(Ssl, Result);
				if (Error == SSL_ERROR_WANT_READ || Error == SSL_ERROR_WANT_WRITE)
				{
					// Retried with the same bytes on the next tick.
					return;
				}

				UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: TLS write failed (SSL error %d): %ls", *Describe(), Error, *ConsumeOpenSslErrors());
				Abort();
				return;
			}
		}

		void DrainNetworkOut()
		{
			uint8 Buffer[IoChunkSize];
			while (BIO_ctrl_pending(NetworkOut) > 0)
			{
				const int BytesRead = BIO_read(NetworkOut, Buffer, IoChunkSize);
				if (BytesRead <= 0)
				{
					break;
				}
				ClientOut.Append(Buffer, BytesRead);
			}
		}

		void SendToClient(double Now, bool& bOutDidWork)
		{
			while (!ClientOut.IsEmpty())
			{
				int32 BytesSent = 0;
				if (!Client->Send(ClientOut.GetData(), FMath::Min(ClientOut.Num(), 4 * IoChunkSize), BytesSent))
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

				ClientOut.Consume(BytesSent);
				bOutDidWork = true;
				LastActivityTime = Now;
			}
		}

		void ContinueClose(double Now)
		{
			const bool bTimedOut = Now - StateStartTime > CloseTimeoutSeconds;
			if (!ClientOut.IsEmpty())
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

		SSL* Ssl = nullptr;
		/** Ciphertext from the client, read by OpenSSL. Owned by Ssl. */
		BIO* NetworkIn = nullptr;
		/** Ciphertext produced by OpenSSL for the client. Owned by Ssl. */
		BIO* NetworkOut = nullptr;

		/** Ciphertext waiting to be sent to the client socket. */
		FByteQueue ClientOut;
		/** Decrypted client bytes waiting to be sent to the backend. */
		FByteQueue PlaintextToBackend;
		/** Backend bytes waiting to be encrypted for the client. */
		FByteQueue PlaintextToClient;
		/** Decrypted client bytes received before the backend was chosen. */
		TArray<uint8> RequestHead;

		EState State = EState::Handshake;
		double StateStartTime = 0.0;
		double LastActivityTime = 0.0;

		/** The client socket reported end of stream or an error; everything it sent is in NetworkIn. */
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

	/** Whether a port also offers the cipher suites TLS 1.0 and 1.1 need, which OpenSSL 3 refuses by default */
	enum class ELegacyCiphers : uint8
	{
		Refuse,
		Allow,
	};

	static FSslCtxPtr CreateServerContext(const TCHAR* Name, const FWebTestsTlsCredential& Leaf, const FWebTestsTlsCredential* ChainCa, int MinVersion, int MaxVersion, ELegacyCiphers LegacyCiphers)
	{
		ERR_clear_error();
		FSslCtxPtr Context(SSL_CTX_new(TLS_server_method()));
		if (!Context.IsValid())
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to create the TLS context: %ls", Name, *ConsumeOpenSslErrors());
			return nullptr;
		}
		SSL_CTX* const Ctx = Context.Get();

		// Every connection performs a full handshake. A resumed session skips certificate verification and
		// pinning on the client, which would let validation tests pass on the strength of an earlier connection.
		SSL_CTX_set_options(Ctx, SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION | SSL_OP_CIPHER_SERVER_PREFERENCE);
		SSL_CTX_set_session_cache_mode(Ctx, SSL_SESS_CACHE_OFF);
		SSL_CTX_set_num_tickets(Ctx, 0);

		// NO_AUTO_CHAIN: only the chain set below is sent, never one OpenSSL builds by itself.
		// The write modes let SSL_write be retried after the plaintext queue has moved in memory.
		SSL_CTX_set_mode(Ctx, SSL_MODE_NO_AUTO_CHAIN | SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
		SSL_CTX_set_verify(Ctx, SSL_VERIFY_NONE, nullptr);

		if (LegacyCiphers == ELegacyCiphers::Allow)
		{
			// OpenSSL 3 refuses TLS 1.0 and 1.1 at security level 1 and above.
			SSL_CTX_set_security_level(Ctx, 0);
			if (SSL_CTX_set_cipher_list(Ctx, "DEFAULT:@SECLEVEL=0") != 1)
			{
				UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: legacy cipher suites are not available: %ls", Name, *ConsumeOpenSslErrors());
				return nullptr;
			}
		}

		if (SSL_CTX_set_min_proto_version(Ctx, MinVersion) != 1 || SSL_CTX_set_max_proto_version(Ctx, MaxVersion) != 1)
		{
			UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: the protocol versions are not available: %ls", Name, *ConsumeOpenSslErrors());
			return nullptr;
		}

		if (SSL_CTX_use_certificate(Ctx, Leaf.Certificate.Get()) != 1
			|| SSL_CTX_use_PrivateKey(Ctx, Leaf.PrivateKey.Get()) != 1
			|| SSL_CTX_check_private_key(Ctx) != 1
			|| (ChainCa != nullptr && SSL_CTX_add1_chain_cert(Ctx, ChainCa->Certificate.Get()) != 1))
		{
			UE_LOGF(LogWebTestsTlsProxy, Error, "%ls: failed to load the certificate chain: %ls", Name, *ConsumeOpenSslErrors());
			return nullptr;
		}

		// A library built without some protocol versions accepts the version range above but has no cipher
		// suite left to negotiate with.
		SSL* Probe = SSL_new(Ctx);
		STACK_OF(SSL_CIPHER)* SupportedCiphers = Probe ? SSL_get1_supported_ciphers(Probe) : nullptr;
		const bool bHasCiphers = SupportedCiphers != nullptr && sk_SSL_CIPHER_num(SupportedCiphers) > 0;
		sk_SSL_CIPHER_free(SupportedCiphers);
		SSL_free(Probe);
		if (!bHasCiphers)
		{
			UE_LOGF(LogWebTestsTlsProxy, Display, "%ls: no cipher suite is available for the configured protocol versions: %ls", Name, *ConsumeOpenSslErrors());
			return nullptr;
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

	static FString BuildInfoJson(const FWebTestsTlsPki& Pki, const uint32 (&Ports)[ScenarioCount])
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
}

bool StartTlsProxies(const FWebTestsTlsSettings& Settings, uint32 HttpBackendPort, uint32 WsBackendPort)
{
	using namespace UE::WebTestsServer::Private;

	if (GTlsProxyThread != nullptr)
	{
		UE_LOGF(LogWebTestsTlsProxy, Warning, "The TLS ports are already running");
		return true;
	}

	if (Settings.BasePort == 0 || Settings.BasePort > 65535 - (ScenarioCount - 1))
	{
		UE_LOGF(LogWebTestsTlsProxy, Error, "-ssl_base_port=%u leaves no room for the %d TLS ports", Settings.BasePort, ScenarioCount);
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
		int MinVersion;
		int MaxVersion;
		ELegacyCiphers LegacyCiphers;
	};

	// The mismatch scenarios differ from "valid" in one property only.
	const FScenarioConfig Configs[] =
	{
		/* Valid */               { &Pki.ValidLeaf,               &Pki.Intermediate,          TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* WrongHost */           { &Pki.WrongHostLeaf,           &Pki.Intermediate,          TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* Expired */             { &Pki.ExpiredLeaf,             &Pki.Intermediate,          TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* NotYetValid */         { &Pki.NotYetValidLeaf,         &Pki.Intermediate,          TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* SelfSigned */          { &Pki.SelfSignedLeaf,          nullptr,                    TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* UntrustedCa */         { &Pki.UntrustedLeaf,           &Pki.UntrustedIntermediate, TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* MissingIntermediate */ { &Pki.MissingIntermediateLeaf, nullptr,                    TLS1_2_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* Tls12Only */           { &Pki.ValidLeaf,               &Pki.Intermediate,          TLS1_2_VERSION, TLS1_2_VERSION, ELegacyCiphers::Refuse },
		/* Tls13Only */           { &Pki.ValidLeaf,               &Pki.Intermediate,          TLS1_3_VERSION, TLS1_3_VERSION, ELegacyCiphers::Refuse },
		/* LegacyTls */           { &Pki.ValidLeaf,               &Pki.Intermediate,          TLS1_VERSION,   TLS1_1_VERSION, ELegacyCiphers::Allow },
	};
	static_assert(UE_ARRAY_COUNT(Configs) == ScenarioCount, "Every scenario needs a configuration");

	uint32 Ports[ScenarioCount] = {};
	TArray<TUniquePtr<FTlsProxyListener>> Listeners;
	for (int32 ScenarioIndex = 0; ScenarioIndex < ScenarioCount; ++ScenarioIndex)
	{
		const FTlsScenarioDescription& Description = ScenarioDescriptions[ScenarioIndex];
		const FScenarioConfig& Config = Configs[ScenarioIndex];
		const uint32 Port = Settings.BasePort + ScenarioIndex;

		FSslCtxPtr Context = CreateServerContext(Description.Name, *Config.Leaf, Config.ChainCa, Config.MinVersion, Config.MaxVersion, Config.LegacyCiphers);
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

	GSslTestInfoJson = BuildInfoJson(Pki, Ports);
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
