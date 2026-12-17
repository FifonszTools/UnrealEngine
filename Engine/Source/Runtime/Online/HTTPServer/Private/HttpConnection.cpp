// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HttpConnection.h"
#include "HttpConnectionContext.h"
#include "HttpConnectionRequestReadContext.h"
#include "HttpConnectionResponseWriteContext.h"
#include "HttpRouter.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "HttpRequestHandlerIterator.h"
#include "HttpServerConstants.h"
#include "HttpServerConstantsPrivate.h"

#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Stats/Stats.h"
#include "Containers/Array.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"

DEFINE_LOG_CATEGORY(LogHttpConnection)

static TAutoConsoleVariable<bool> CVarHttpServerClosingEnabled(TEXT("HTTPServer.ClosingEnabled"), true, TEXT("Drain unread input after the final response. Disable to skip the drain. The listener can still flush pending TLS output."));

static constexpr float DefaultClosingTimeoutSeconds = 5.0f;
static TAutoConsoleVariable<float> CVarHttpServerClosingTimeoutSeconds(TEXT("HTTPServer.ClosingTimeoutSeconds"), DefaultClosingTimeoutSeconds, TEXT("Maximum time in seconds to drain input after the final response. Nonpositive or nonfinite values use the default."));

namespace HttpConnectionUtils
{
	static TUniquePtr<IHttpConnectionStream> MakeSocketStream(FSocket* Socket)
	{
		check(nullptr != Socket);
		// Windows has no SIGPIPE, and Apple sockets use SO_NOSIGPIPE, so the send flag is optional on those platforms.
		Socket->SetSendFlags(ESocketSendFlags::NoSignal);

		return MakeUnique<FHttpSocketConnectionStream>(FUniqueSocket(Socket, FSocketDeleter(ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))));
	}

	static TUniquePtr<IHttpConnectionStream> RequireStream(TUniquePtr<IHttpConnectionStream> Stream)
	{
		check(Stream.IsValid());
		return Stream;
	}

	static bool ContainsConnectionOption(const TArray<FString>& ConnectionHeaders, const TCHAR* ConnectionOption);
	static void RemoveConnectionOption(TArray<FString>& ConnectionHeaders, const TCHAR* ConnectionOption);

	static bool IsValidResponseDate(const FString& Date)
	{
		if (Date.Len() != 29)
		{
			return false;
		}
		// FDateTime cannot represent a leap second, so validate the same calendar date at second 59.
		if (FStringView(Date).Mid(17, 8).Equals(TEXT("23:59:60"), ESearchCase::CaseSensitive))
		{
			FString AdjustedDate = Date;
			AdjustedDate[23] = TEXT('5');
			AdjustedDate[24] = TEXT('9');
			return IsValidResponseDate(AdjustedDate);
		}
		FDateTime Parsed;
		return FDateTime::ParseHttpDate(Date, Parsed) && Parsed.GetYear() >= 1900 && Date.Equals(Parsed.ToHttpDate(), ESearchCase::CaseSensitive);
	}
}

FHttpConnection::FHttpConnection(FSocket* InSocket, TSharedPtr<FHttpRouter> InRouter, uint32 InOriginPort, uint32 InConnectionId)
	: FHttpConnection(HttpConnectionUtils::MakeSocketStream(InSocket), MoveTemp(InRouter), InOriginPort, InConnectionId)
{
}

FHttpConnection::FHttpConnection(TUniquePtr<IHttpConnectionStream> InStream, TSharedPtr<FHttpRouter> InRouter, uint32 InOriginPort, uint32 InConnectionId)
	: Stream(HttpConnectionUtils::RequireStream(MoveTemp(InStream)))
	,Router(InRouter)
	,OriginPort(InOriginPort)
	,ConnectionId(InConnectionId)
	,ReadContext(*Stream)
	,WriteContext(*Stream)
	,ConnectionLiveness(MakeShared<FHttpConnectionLiveness>())
{
	Config = FHttpServerConfig::GetConnectionConfig();
}

FHttpConnection::~FHttpConnection()
{
	check(EHttpConnectionState::Destroyed == State);
}

bool FHttpConnection::HasDeferredCloseTimedOut() const
{
	return bGracefulDestroyRequested && (State == EHttpConnectionState::AwaitingProcessing || State == EHttpConnectionState::Writing) && FPlatformTime::Seconds() - GracefulDestroyStartTime > Config.ConnectionTimeoutSeconds;
}

void FHttpConnection::Tick(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_Tick);
	const float AwaitReadTimeout = bKeepAlive ?
		ConnectionKeepAliveTimeout : Config.ConnectionTimeoutSeconds;

	if (HasDeferredCloseTimedOut())
	{
		Destroy(EConnectionDestroyReason::DeferredCloseTimeout);
		return;
	}

	// Progress before timeout checks preserves bytes that become ready during the final interval.
	switch (State)
	{
	case EHttpConnectionState::AwaitingRead:
		BeginRead(DeltaTime);
		if (State == EHttpConnectionState::AwaitingRead && (ReadContext.GetElapsedIdleTime() > AwaitReadTimeout || ReadContext.GetSecondsWaitingForReadableSocket() > AwaitReadTimeout))
		{
			Destroy(EConnectionDestroyReason::AwaitReadTimeout);
		}
		break;

	case EHttpConnectionState::Reading:
		ContinueRead(DeltaTime);
		if (State == EHttpConnectionState::Reading && ReadContext.GetElapsedIdleTime() > Config.ConnectionTimeoutSeconds)
		{
			Destroy(EConnectionDestroyReason::ReadTimeout);
		}
		break;

	case EHttpConnectionState::AwaitingProcessing:
		// The route opt-in limits the extra peeking read to handlers that accept losing half-closed responses.
		if (bDetectClientDisconnect && HasPeerClosed())
		{
			Destroy(EConnectionDestroyReason::ClientDisconnect);
		}
		break;

	case EHttpConnectionState::Writing:
		ContinueWrite(DeltaTime);
		if (State == EHttpConnectionState::Writing && WriteContext.GetElapsedIdleTime() > Config.ConnectionTimeoutSeconds)
		{
			Destroy(EConnectionDestroyReason::WriteTimeout);
		}
		break;

	case EHttpConnectionState::Closing:
		ContinueClose();
		if (State == EHttpConnectionState::Closing && FPlatformTime::Seconds() - ClosingStartTime > ClosingTimeoutSeconds)
		{
			Destroy(EConnectionDestroyReason::CloseTimeout);
		}
		break;

	case EHttpConnectionState::Destroyed:
		ensure(false);
		break;
	}
}

void FHttpConnection::ChangeState(EHttpConnectionState NewState)
{
	check(EHttpConnectionState::Destroyed != State);
	check(NewState != State);

	UE_LOGF(LogHttpConnection, Verbose,
				 "ChangingState: %d => %d", int(State), int(NewState));
	State = NewState;
}

void FHttpConnection::TransferState(EHttpConnectionState CurrentState, EHttpConnectionState NextState)
{
	check(CurrentState == State);
	check(NextState != CurrentState);
	ChangeState(NextState);
}

void FHttpConnection::BeginRead(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_BeginRead);

	// A client can send its next request before the previous response (RFC 9112 Section 9.3.2). Those bytes were
	// already received with the previous request, so the socket will not report them as readable again.
	ReadContext.DiscardRetainedLeadingEmptyLines();
	const FTimespan WaitTime = FTimespan::FromMilliseconds(Config.BeginReadWaitTimeMS);
	const EHttpConnectionStreamReadState ReadState = ReadContext.HasRetainedRequestBytes() ? EHttpConnectionStreamReadState::DataAvailable : Stream->PollRead(WaitTime);
	if (ReadState == EHttpConnectionStreamReadState::NotReady)
	{
		const float SecondsPollingSocketThisFrame = WaitTime.GetTotalSeconds();
		// We don't add DeltaTime on the first attempt as only 1ms has passed since we started waiting for the socket to be reachable.
		const float SecondsPollingSocketSinceLastFrame = ReadContext.GetSecondsWaitingForReadableSocket() == 0.f ? SecondsPollingSocketThisFrame : DeltaTime + SecondsPollingSocketThisFrame;
		ReadContext.AddSecondsWaitingForReadableSocket(SecondsPollingSocketSinceLastFrame);
	}
	else
	{
		UE_LOGF(LogHttpConnection, Verbose,
			"SecondsWaitingForReadableSocket\t [%d][%u]-%u : %f",
				OriginPort, ConnectionId, LastRequestNumber, ReadContext.GetSecondsWaitingForReadableSocket());

		const float SecondsWaitedForReadableSocket = ReadContext.GetSecondsWaitingForReadableSocket();
		ReadContext.ResetSecondsWaitingForReadableSocket();

		// The socket is reachable, however there may not be data in the pipe
		if (ReadState == EHttpConnectionStreamReadState::DataAvailable)
		{
			TransferState(EHttpConnectionState::AwaitingRead, EHttpConnectionState::Reading);
			LastRequestNumber++;
			ReadContext.ResetContext();
			ContinueRead(DeltaTime);
		}
		else if (ReadState == EHttpConnectionStreamReadState::Closed)
		{
			// Keeping the connection until the keep-alive timeout would hold the client's socket half-closed that long,
			// which exhausts clients that open many connections.
			Destroy(EConnectionDestroyReason::ClientClosed);
		}
		else
		{
			// Bytes that are not request data, such as a TLS handshake sent a few bytes at a time, must not restart the wait for a request.
			ReadContext.AddSecondsWaitingForReadableSocket(SecondsWaitedForReadableSocket + DeltaTime);
		}
	}
}

void FHttpConnection::ContinueRead(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_ContinueRead);
	check(State == EHttpConnectionState::Reading);

	auto ReaderState = ReadContext.ReadStream(DeltaTime);

	switch (ReaderState)
	{
	case EHttpConnectionContextState::Continue:
		if (ReadContext.HasOnlyEmptyLines())
		{
			TransferState(EHttpConnectionState::Reading, EHttpConnectionState::AwaitingRead);
		}
		break;

	case EHttpConnectionContextState::Done:
		CompleteRead(ReadContext.GetRequest());
		break;

	case EHttpConnectionContextState::Error:
		if (ReadContext.HasPartialInterimResponse())
		{
			HandleWriteError(*ReadContext.GetErrorStr());
		}
		else
		{
			HandleReadError(ReadContext.GetErrorCode(), *ReadContext.GetErrorStr());
		}
		break;
	}
}

void FHttpConnection::CompleteRead(const TSharedPtr<FHttpServerRequest>& Request)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_CompleteRead);
	const TArray<FString>* ConnectionHeaders = Request->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_CONNECTION);
	const TArray<FString> EmptyConnectionHeaders;
	bKeepAlive = ResolveKeepAlive(Request->HttpVersion, ConnectionHeaders ? *ConnectionHeaders : EmptyConnectionHeaders);
	bIsHeadRequest = (Request->Verb == EHttpServerRequestVerbs::VERB_HEAD);

	// Handlers must copy the token because ReadContext.ResetContext releases the request on the next read, while the connection can survive across requests.
	// Set even once `Destroy` reset the token, so the request still reads as connection-backed rather than synthesised.
	Request->ConnectionLiveness = TWeakPtr<const FHttpConnectionLiveness>(ConnectionLiveness);

	TWeakPtr<FHttpConnection> WeakThisPtr(AsShared());
	FHttpResultCallback OnProcessingComplete =
		[WeakThisPtr,
		OriginPortCapture = OriginPort,
		ConnectionIdCapture = ConnectionId,
		LastRequestNumberCapture = LastRequestNumber,
		ResponseVersionCapture = Request->HttpVersion,
		bIsConnectRequest = (Request->Verb == EHttpServerRequestVerbs::VERB_CONNECT),
		bIsHeadRequest = (Request->Verb == EHttpServerRequestVerbs::VERB_HEAD)]
	(TUniquePtr<FHttpServerResponse>&& Response)
	{
		TSharedPtr<FHttpConnection> SharedThisPtr = WeakThisPtr.Pin();
		if (SharedThisPtr.IsValid())
		{
			UE_LOGF(LogHttpConnection, Verbose,
				"EndProcessRequest\t [%d][%u]-%u : %u",
						 OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));

			// A streaming handler using `MultipleWriteStream | HasAdditionalWrites` may invoke this callback again after the connection has already been torn down by `HandleWriteError` mid-stream. The `WeakThisPtr` still pins during the window before `FHttpListener::RemoveDestroyedConnections` runs, so the only way to detect the disconnect here is the connection state. Drop the response silently.
			if (EHttpConnectionState::Destroyed == SharedThisPtr->GetState())
			{
				UE_LOGF(LogHttpConnection, Verbose,
					"EndProcessRequest dropped (connection destroyed)\t [%d][%u]-%u : %u",
							 OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));
				return;
			}

			if (SharedThisPtr->HasDeferredCloseTimedOut())
			{
				SharedThisPtr->Destroy(EConnectionDestroyReason::DeferredCloseTimeout);
				return;
			}

			if (LastRequestNumberCapture != SharedThisPtr->LastRequestNumber || !SharedThisPtr->ExpectsAnotherResponse())
			{
				UE_LOGF(LogHttpConnection, Verbose, "EndProcessRequest dropped (request no longer expects a response)\t [%d][%u]-%u : %u", OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));
				return;
			}

			// A continuation without an open stream from this request would send raw bytes without a status line, and headers inside an open stream would corrupt its framing.
			const bool bIsContinuation = EnumHasAnyFlags(Response->Flags, EHttpServerResponseFlags::SkipHeaderWrite);
			const bool bStreamOpen = SharedThisPtr->IsStreamOpen();
			if (bIsContinuation && !bStreamOpen)
			{
				UE_LOGF(LogHttpConnection, Verbose, "EndProcessRequest dropped (no open stream to continue)\t [%d][%u]-%u : %u", OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));
				return;
			}
			if (!bIsContinuation && bStreamOpen)
			{
				UE_LOGF(LogHttpConnection, Warning, "EndProcessRequest closing connection (headers inside an open stream)\t [%d][%u]-%u : %u", OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));
				SharedThisPtr->Destroy(EConnectionDestroyReason::WriteError);
				return;
			}

			const uint16 ResponseCode = static_cast<uint16>(Response->Code);
			// The response API cannot transfer the connection to a tunnel or an upgraded protocol.
			if (!bIsContinuation && (Response->Code == EHttpServerResponseCodes::SwitchProtocol || (bIsConnectRequest && ResponseCode >= 200 && ResponseCode < 300)))
			{
				UE_LOGF(LogHttpConnection, Error, "%ls\t [%d][%u]-%u", UE_HTTP_SERVER_ERROR_STR_UNSUPPORTED_PROTOCOL_TRANSITION, OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture);
				Response = FHttpServerResponse::Error(EHttpServerResponseCodes::ServerError, UE_HTTP_SERVER_ERROR_STR_UNSUPPORTED_PROTOCOL_TRANSITION);
			}
			// A continuation never sends its status line.
			else if (ResponseVersionCapture != HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1 && ResponseCode >= 100 && ResponseCode < 200 && !bIsContinuation)
			{
				UE_LOGF(LogHttpConnection, Verbose, "EndProcessRequest dropped (informational responses need HTTP/1.1)\t [%d][%u]-%u : %u", OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, int(Response->Code));
				return;
			}

			// Normalise headers up-front so the response is ready to write whether we dispatch now or queue.
			Response->HttpVersion = ResponseVersionCapture;

			// The callback contract does not bound cross-tick invocations, so every response accepted while a write is still draining keeps its order until `CompleteWrite` reaches it.
			if (EHttpConnectionState::Writing == SharedThisPtr->GetState())
			{
				if (!bIsContinuation)
				{
					SharedThisPtr->PendingInheritedFramingBodyless = FHttpConnectionResponseWriteContext::IsBodyless(*Response, bIsHeadRequest);
				}
				SharedThisPtr->PendingResponses.PushLast(MoveTemp(Response));
				UE_LOGF(LogHttpConnection, Verbose,
					"EndProcessRequest queued (mid-Writing)\t [%d][%u]-%u : %d pending",
					OriginPortCapture, ConnectionIdCapture, LastRequestNumberCapture, SharedThisPtr->PendingResponses.Num());
				return;
			}

			// Ensure this result callback was called at least once
			check(EHttpConnectionState::AwaitingProcessing == SharedThisPtr->GetState());

			SharedThisPtr->BeginWrite(MoveTemp(Response), LastRequestNumberCapture);
		}
	};

	ProcessRequest(Request, OnProcessingComplete);
}

void FHttpConnection::ProcessRequest(const TSharedPtr<FHttpServerRequest>& Request, const FHttpResultCallback& OnProcessingComplete)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_ProcessRequest);
	TransferState(EHttpConnectionState::Reading, EHttpConnectionState::AwaitingProcessing);

	UE_LOGF(LogHttpConnection, Verbose,
		"BeginProcessRequest\t [%d][%u]-%u : %ls", 
		OriginPort, ConnectionId, LastRequestNumber, *Request->RelativePath.GetPath());

	bool bRequestHandled = false;
	bDetectClientDisconnect = false;
	auto RequestHandlerIterator = Router->CreateRequestHandlerIterator(Request);
	while (const FHttpRequestHandler* RequestHandlerPtr = RequestHandlerIterator.Next())
	{
		if (!RequestHandlerPtr->IsBound())
		{
			UE_LOGF(LogHttpConnection, Verbose, "Skipping an unbound FHttpRequestHandler.");
			continue;
		}

		// Resolved before `Execute`, which may park the request and reach `Tick` before this loop unwinds.
		bDetectClientDisconnect = RequestHandlerIterator.GetMatchedRouteOptions().bDetectClientDisconnect;

		bRequestHandled = RequestHandlerPtr->Execute(*Request, OnProcessingComplete);
		if (bRequestHandled)
		{
			break;
		}

		// A nested tick can destroy us inside `Execute` now that `AwaitingProcessing` is ticked, and nothing is owed to a peer that already left.
		if (State == EHttpConnectionState::Destroyed)
		{
			return;
		}

		bDetectClientDisconnect = false;
		// If this handler didn't accept, ensure they did not invoke the result callback
		check(State == EHttpConnectionState::AwaitingProcessing);
	}

	if (!bRequestHandled)
	{
		auto Response = FHttpServerResponse::Error(EHttpServerResponseCodes::NotFound, UE_HTTP_SERVER_ERROR_STR_ROUTE_HANDLER_NOT_FOUND);
		OnProcessingComplete(MoveTemp(Response));
	}
}

void FHttpConnection::BeginWrite(TUniquePtr<FHttpServerResponse>&& Response, uint32 RequestNumber)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_BeginWrite);
	// Ensure the passed-in request number is the one we expect
	check(RequestNumber == LastRequestNumber);

	ChangeState(EHttpConnectionState::Writing);

	const auto ReplaceWithServerError = [this, &Response](const TCHAR* ErrorCode)
	{
		// The replacement is a final response, so callbacks queued after the replaced response, such as stream continuations, cannot follow it.
		PendingResponses.Empty();
		PendingInheritedFramingBodyless.Reset();
		const HttpVersion::EHttpServerHttpVersion ResponseHttpVersion = Response->HttpVersion;
		Response = FHttpServerResponse::Error(EHttpServerResponseCodes::ServerError, ErrorCode);
		Response->HttpVersion = ResponseHttpVersion;
	};

	const uint16 ResponseCode = static_cast<uint16>(Response->Code);
	if (!EnumHasAnyFlags(Response->Flags, EHttpServerResponseFlags::SkipHeaderWrite) && (ResponseCode < 100 || ResponseCode > 599))
	{
		UE_LOGF(LogHttpConnection, Error, "%ls (%u)\t [%d][%u]-%u", UE_HTTP_SERVER_ERROR_STR_INVALID_RESPONSE_STATUS, static_cast<uint32>(ResponseCode), OriginPort, ConnectionId, LastRequestNumber);
		ReplaceWithServerError(UE_HTTP_SERVER_ERROR_STR_INVALID_RESPONSE_STATUS);
	}

	if (FHttpConnectionResponseWriteContext::IsBodyStreamCombinedWithOtherBody(*Response))
	{
		// The response may open or continue a stream that later callbacks write to. Only closing the
		// connection keeps them from writing into a message that cannot be framed.
		UE_LOGF(LogHttpConnection, Warning,
			"BodyStream combined with Body=%d bytes, Flags=0x%x, StreamingBodyQueue=%d; closing without a response	 [%d][%u]-%u",
			Response->Body.Num(), static_cast<uint32>(Response->Flags), Response->StreamingBodyQueue.IsValid() ? 1 : 0,
			OriginPort, ConnectionId, LastRequestNumber);
		HandleWriteError(UE_HTTP_SERVER_ERROR_STR_BODY_STREAM_COMBINED_WITH_BODY);
		return;
	}
	if (Response->BodyStream.IsValid() && !FHttpConnectionResponseWriteContext::IsReadableBodyStream(*Response->BodyStream))
	{
		UE_LOGF(LogHttpConnection, Error, "%ls (%ls); sending a 500	 [%d][%u]-%u",
			UE_HTTP_SERVER_ERROR_STR_INVALID_BODY_STREAM, *FHttpConnectionResponseWriteContext::DescribeBodyStream(*Response->BodyStream),
			OriginPort, ConnectionId, LastRequestNumber);
		ReplaceWithServerError(UE_HTTP_SERVER_ERROR_STR_INVALID_BODY_STREAM);
	}
	// RFC 9110 section 5 and RFC 9112 section 11.1: invalid or repeated singleton fields can change how recipients interpret the response.
	// None of this response is on the wire, so a 500 keeps the message framed. A continuation sends no field lines, so it is not checked.
	FString FieldError;
	if (!EnumHasAnyFlags(Response->Flags, EHttpServerResponseFlags::SkipHeaderWrite) && !FHttpConnectionResponseWriteContext::HasOnlyValidFields(*Response, FieldError))
	{
		UE_LOGF(LogHttpConnection, Error, "%ls (%ls). Sending a 500\t [%d][%u]-%u", UE_HTTP_SERVER_ERROR_STR_INVALID_RESPONSE_FIELD, *FieldError, OriginPort, ConnectionId, LastRequestNumber);
		ReplaceWithServerError(UE_HTTP_SERVER_ERROR_STR_INVALID_RESPONSE_FIELD);
	}

	// Close-delimited content needs EOF to mark the end of the message.
	if (bGracefulDestroyRequested || FHttpConnectionResponseWriteContext::ResponseForcesConnectionClose(*Response, bIsHeadRequest))
	{
		bKeepAlive = false;
	}

	// Only a final response head ends the exchange. An interim response precedes the final response on this connection, and a continuation writes no fields.
	const bool bWritesResponseHead = !EnumHasAnyFlags(Response->Flags, EHttpServerResponseFlags::SkipHeaderWrite);
	const bool bWritesFinalResponseHead = bWritesResponseHead && static_cast<uint16>(Response->Code) >= 200;
	if (bWritesResponseHead)
	{
		TArray<FString>* ResponseConnectionHeaders = Response->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_CONNECTION);
		if (ResponseConnectionHeaders)
		{
			// RFC 9110 section 5.6.1.2: strip any empty list elements from handler-supplied Connection fields.
			HttpConnectionUtils::RemoveConnectionOption(*ResponseConnectionHeaders, TEXT(""));
		}
		if (ResponseConnectionHeaders && HttpConnectionUtils::ContainsConnectionOption(*ResponseConnectionHeaders, TEXT("close")))
		{
			bKeepAlive = false;
			if (!bWritesFinalResponseHead)
			{
				// RFC 9112 section 9.6 requires the client to close after the response that carries the option.
				HttpConnectionUtils::RemoveConnectionOption(*ResponseConnectionHeaders, TEXT("close"));
			}
		}

		if (!bKeepAlive)
		{
			if (ResponseConnectionHeaders)
			{
				HttpConnectionUtils::RemoveConnectionOption(*ResponseConnectionHeaders, TEXT("keep-alive"));
			}
			Response->Headers.Remove(UE_HTTP_SERVER_HEADER_KEYS_KEEP_ALIVE);
			if (bWritesFinalResponseHead)
			{
				TArray<FString>& ConnectionHeaders = Response->Headers.FindOrAdd(UE_HTTP_SERVER_HEADER_KEYS_CONNECTION);
				if (!HttpConnectionUtils::ContainsConnectionOption(ConnectionHeaders, TEXT("close")))
				{
					ConnectionHeaders.Add(TEXT("close"));
				}
			}
		}

		const TArray<FString>* UpgradeProtocols = Response->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_UPGRADE);
		if (UpgradeProtocols && !UpgradeProtocols->IsEmpty())
		{
			TArray<FString>& ConnectionHeaders = Response->Headers.FindOrAdd(UE_HTTP_SERVER_HEADER_KEYS_CONNECTION);
			if (!HttpConnectionUtils::ContainsConnectionOption(ConnectionHeaders, TEXT("upgrade")))
			{
				ConnectionHeaders.Add(TEXT("upgrade"));
			}
		}

		TArray<FString>* DateValues = Response->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_DATE);
		FString Date = DateValues && DateValues->Num() == 1 ? (*DateValues)[0].TrimStartAndEnd() : FString();
		if (HttpConnectionUtils::IsValidResponseDate(Date))
		{
			(*DateValues)[0] = MoveTemp(Date);
		}
		else if (bWritesFinalResponseHead)
		{
			Response->Headers.Add(UE_HTTP_SERVER_HEADER_KEYS_DATE, { FDateTime::UtcNow().ToHttpDate() });
		}
		else if (DateValues)
		{
			Response->Headers.Remove(UE_HTTP_SERVER_HEADER_KEYS_DATE);
		}
	}

	if (bKeepAlive)
	{
		TArray<FString>& ConnectionHeaders = Response->Headers.FindOrAdd(UE_HTTP_SERVER_HEADER_KEYS_CONNECTION);
		if (!HttpConnectionUtils::ContainsConnectionOption(ConnectionHeaders, TEXT("keep-alive")))
		{
			ConnectionHeaders.Add(TEXT("keep-alive"));
		}
		FString KeepAliveTimeoutStr = FString::Printf(TEXT("timeout=%f"), ConnectionKeepAliveTimeout);
		TArray<FString> KeepAliveTimeoutValue = { MoveTemp(KeepAliveTimeoutStr) };
		Response->Headers.Add(UE_HTTP_SERVER_HEADER_KEYS_KEEP_ALIVE, MoveTemp(KeepAliveTimeoutValue));
	}

	// The listener's writing pass writes a BodyStream response, so a request dispatched earlier in the
	// same tick does not get a second budget of archive reads from this call.
	const bool bWaitForWritingPass = Response->BodyStream.IsValid() && !bIsHeadRequest;
	bAwaitingStreamFlush = false;
	WriteContext.ResetContext(MoveTemp(Response), bIsHeadRequest);
	if (!bWaitForWritingPass)
	{
		ContinueWrite(0.0f);
	}
}

void FHttpConnection::ContinueWrite(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_ContinueWrite);
	check(State == EHttpConnectionState::Writing);

	if (bAwaitingStreamFlush)
	{
		CompleteWriteAfterFlush(DeltaTime);
		return;
	}

	auto WriterState = WriteContext.WriteStream(DeltaTime);
	switch (WriterState)
	{
	case EHttpConnectionContextState::Continue:
	{
		// A streaming response that waits for its producer writes nothing, which would leave what the stream still holds unsent.
		const int32 PendingSendSizeBeforeFlush = Stream->GetPendingSendSize();
		if (!Stream->Flush())
		{
			HandleWriteError(UE_HTTP_SERVER_ERROR_STR_SOCKET_SEND_FAILURE);
		}
		else if (Stream->GetPendingSendSize() < PendingSendSizeBeforeFlush)
		{
			WriteContext.ResetElapsedIdleTime();
		}
		break;
	}

	case EHttpConnectionContextState::Done:
		CompleteWriteAfterFlush(0.0f);
		break;

	case EHttpConnectionContextState::Error:
		HandleWriteError(*WriteContext.GetErrorStr());
		break;
	}
}

void FHttpConnection::CompleteWriteAfterFlush(float DeltaTime)
{
	// Reading the next request, or closing, before the stream has sent the whole response would leave its end unsent.
	const int32 PendingSendSizeBeforeFlush = Stream->GetPendingSendSize();
	if (!Stream->Flush())
	{
		HandleWriteError(UE_HTTP_SERVER_ERROR_STR_SOCKET_SEND_FAILURE);
		return;
	}

	const int32 PendingSendSize = Stream->GetPendingSendSize();
	bAwaitingStreamFlush = PendingSendSize > 0;
	if (!bAwaitingStreamFlush)
	{
		CompleteWrite();
	}
	else if (PendingSendSize == PendingSendSizeBeforeFlush)
	{
		// Counts toward the write timeout `Tick` checks.
		WriteContext.AddElapsedIdleTime(DeltaTime);
	}
	else
	{
		WriteContext.ResetElapsedIdleTime();
	}
}

void FHttpConnection::CompleteWrite()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_CompleteWrite);
	check(EHttpConnectionState::Writing == State);

	// Drain a response queued by `OnProcessingComplete` while we were mid-`Writing`. Transition
	// through `AwaitingProcessing` so `BeginWrite` can re-enter `Writing` cleanly. `LastRequestNumber`
	// is reused as-is: the queued response was produced for the same request as the
	// in-flight one, and `LastRequestNumber` only advances on a new read - which cannot happen
	// while state is `Writing`.
	if (!PendingResponses.IsEmpty())
	{
		// A queued response can finish inside `BeginWrite`, so only the outermost call starts queued responses, in a loop, to keep the stack depth constant for any backlog.
		bPendingResponseReady = true;
		if (bDrainingPendingResponses)
		{
			return;
		}
		TGuardValue<bool> DrainGuard(bDrainingPendingResponses, true);
		while (bPendingResponseReady && State == EHttpConnectionState::Writing && !PendingResponses.IsEmpty())
		{
			bPendingResponseReady = false;
			TUniquePtr<FHttpServerResponse> NextResponse = MoveTemp(PendingResponses.First());
			PendingResponses.PopFirst();
			if (PendingResponses.IsEmpty())
			{
				// Releasing the backing storage keeps a drained backlog from holding its peak allocation for the rest of a keep-alive connection.
				PendingResponses.Empty();
				PendingInheritedFramingBodyless.Reset();
			}
			UE_LOGF(LogHttpConnection, Verbose,
				"EndProcessRequest drained (queued mid-Writing)\t [%d][%u]-%u : %d pending",
				OriginPort, ConnectionId, LastRequestNumber, PendingResponses.Num());
			ChangeState(EHttpConnectionState::AwaitingProcessing);
			BeginWrite(MoveTemp(NextResponse), LastRequestNumber);
		}
		return;
	}

	// `HasAdditionalWrites` wins over `bKeepAlive`, because a close-delimited stream opener clears `bKeepAlive` while its continuations still flow, and an informational response still waits for its final response.
	if (WriteContext.HasAdditionalWrites())
	{
		ChangeState(EHttpConnectionState::AwaitingProcessing);
	}
	else if (bKeepAlive && !bGracefulDestroyRequested)
	{
		ChangeState(EHttpConnectionState::AwaitingRead);
	}
	else
	{
		BeginClose();
	}
}

void FHttpConnection::BeginClose()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_BeginClose);
	if (!CVarHttpServerClosingEnabled.GetValueOnAnyThread())
	{
		Destroy(EConnectionDestroyReason::WriteComplete);
		return;
	}
	ChangeState(EHttpConnectionState::Closing);
	const float ConfiguredTimeout = CVarHttpServerClosingTimeoutSeconds.GetValueOnAnyThread();
	ClosingTimeoutSeconds = FMath::IsFinite(ConfiguredTimeout) && ConfiguredTimeout > 0.0f ? ConfiguredTimeout : DefaultClosingTimeoutSeconds;
	ClosingStartTime = FPlatformTime::Seconds();

	// No response can follow, so observers learn the exchange ended without waiting for the client to close.
	ConnectionLiveness.Reset();
	WriteContext.ResetContext(nullptr);
	ReadContext.AbandonRequest();

	// RFC 9112 section 9.6: closing both directions while request bytes remain unread can cause a reset that discards unread response bytes.
	if (!Stream->ShutdownWrite())
	{
		Destroy(EConnectionDestroyReason::WriteComplete);
		return;
	}
	ContinueClose();
}

void FHttpConnection::ContinueClose()
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_FHttpConnection_ContinueClose);
	check(State == EHttpConnectionState::Closing);

	uint8 DiscardBuffer[4096];
	for (int32 BytesDiscarded = 0; BytesDiscarded < ClosingDiscardBytesPerTick;)
	{
		const int32 ReadSize = FMath::Min(static_cast<int32>(sizeof(DiscardBuffer)), ClosingDiscardBytesPerTick - BytesDiscarded);
		int32 BytesRead = 0;
		if (!Stream->DiscardInbound(DiscardBuffer, ReadSize, BytesRead))
		{
			Destroy(EConnectionDestroyReason::ClientClosed);
			return;
		}
		if (BytesRead == 0)
		{
			return;
		}
		BytesDiscarded += BytesRead;
	}
}

bool FHttpConnection::ExpectsAnotherResponse() const
{
	if (State == EHttpConnectionState::AwaitingProcessing)
	{
		return true;
	}
	if (State != EHttpConnectionState::Writing)
	{
		return false;
	}
	return LastAcceptedResponseHasAdditionalWrites();
}

bool FHttpConnection::LastAcceptedResponseHasAdditionalWrites() const
{
	return PendingResponses.IsEmpty() ? WriteContext.HasAdditionalWrites() : FHttpConnectionResponseWriteContext::HasAdditionalWrites(*PendingResponses.Last(), bIsHeadRequest);
}

bool FHttpConnection::IsStreamOpen() const
{
	// The previous request's last response never expects more writes, so its framing cannot open a stream for the current request.
	const bool bLastResponseExpectsMore = LastAcceptedResponseHasAdditionalWrites();
	return bLastResponseExpectsMore && !IsInheritedFramingBodyless();
}

bool FHttpConnection::IsInheritedFramingBodyless() const
{
	return PendingInheritedFramingBodyless.IsSet() ? PendingInheritedFramingBodyless.GetValue() : WriteContext.IsBodyless();
}

void FHttpConnection::RequestDestroy(bool bGraceful)
{
	if (EHttpConnectionState::Destroyed == State)
	{
		return;
	}

	if (bGraceful && !bGracefulDestroyRequested)
	{
		GracefulDestroyStartTime = FPlatformTime::Seconds();
	}
	bGracefulDestroyRequested = bGraceful;

	if (!bGracefulDestroyRequested)
	{
		Destroy(EConnectionDestroyReason::DestroyRequest);
	}
	else if (State == EHttpConnectionState::AwaitingRead || State == EHttpConnectionState::Reading)
	{
		// Deferred stop may finish a dispatched request, but must not dispatch a new one.
		BeginClose();
	}
}

void FHttpConnection::Destroy(EConnectionDestroyReason Reason)
{
	check(State != EHttpConnectionState::Destroyed);
	const bool bResponseCutShort = (State == EHttpConnectionState::Writing && Reason != EConnectionDestroyReason::WriteComplete) || (Reason == EConnectionDestroyReason::DeferredCloseTimeout && WriteContext.HasAdditionalWrites());
	ChangeState(EHttpConnectionState::Destroyed);

	// Unconditional: a socketless connection carries a response no better than one still holding a socket.
	ConnectionLiveness.Reset();

	if (!PendingResponses.IsEmpty())
	{
		UE_LOGF(LogHttpConnection, Verbose, "EndProcessRequest dropped (%ls)\t [%d][%u]-%u : %d pending", LexToString(Reason), OriginPort, ConnectionId, LastRequestNumber, PendingResponses.Num());
		PendingResponses.Empty();
		PendingInheritedFramingBodyless.Reset();
	}

	// `ReadContext` and `WriteContext` keep referring to the stream, so every entry into them stays state-gated behind `Destroyed`.
	if (bResponseCutShort)
	{
		// An orderly end would tell the client that a response delimited by the end of the connection is complete.
		Stream->Abort();
	}
	else
	{
		// Closes the socket, unless the stream still holds the end of the response for `ReleaseStreamForLingeringClose`.
		Stream->Close();
	}

	if (Reason == EConnectionDestroyReason::ClientDisconnect || Reason == EConnectionDestroyReason::ReadTimeout || Reason == EConnectionDestroyReason::WriteTimeout || Reason == EConnectionDestroyReason::DeferredCloseTimeout)
	{
		// Handler authors need to identify disconnects that abandon an outstanding response, and a timeout that cuts a request or response short is otherwise invisible on the server.
		UE_LOGF(LogHttpConnection, Log, "ConnectionDestroyed, Reason: %ls\t [%d][%u]-%u", LexToString(Reason), OriginPort, ConnectionId, LastRequestNumber);
	}
	else
	{
		UE_LOGF(LogHttpConnection, Verbose, "ConnectionDestroyed, Reason: %ls", LexToString(Reason));
	}
}

bool FHttpConnection::HasPendingCloseOutput() const
{
	return State == EHttpConnectionState::Destroyed && Stream.IsValid() && Stream->GetPendingSendSize() > 0;
}

TUniquePtr<IHttpConnectionStream> FHttpConnection::ReleaseStreamForLingeringClose()
{
	check(EHttpConnectionState::Destroyed == State);
	if (HasPendingCloseOutput())
	{
		return MoveTemp(Stream);
	}
	return nullptr;
}

void FHttpConnection::HandleReadError(EHttpServerResponseCodes ErrorCode, const TCHAR* ErrorCodeStr)
{
	if (ErrorCode == EHttpServerResponseCodes::ServerError)
	{
		UE_LOGF(LogHttpConnection, Error, "%ls", ErrorCodeStr);
	}
	else
	{
		UE_LOGF(LogHttpConnection, Warning, "%ls", ErrorCodeStr);
	}

	// Forcibly Reply
	bKeepAlive = false;
	// RFC 9110 section 9.3.2: a response to a recognized HEAD request has no content, including this error response.
	bIsHeadRequest = ReadContext.IsHeadRequest();
	TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Error(ErrorCode == EHttpServerResponseCodes::Unknown ? EHttpServerResponseCodes::BadRequest : ErrorCode, ErrorCodeStr);
	TSharedPtr<FHttpServerRequest> Request = ReadContext.GetRequest();
	if (Request.IsValid() && Request->HttpVersion != HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_UNKNOWN)
	{
		Response->HttpVersion = Request->HttpVersion;
	}
	else
	{
		// RFC 9112 sections 2.3 and 4 require a valid HTTP-version in the status line. RFC 9110 section 6.2 permits HTTP/1.1 for any HTTP/1.x request.
		UE_LOGF(LogHttpConnection, Verbose, "Request version unavailable. Responding with HTTP/1.1.");
		Response->HttpVersion = HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
	}

	BeginWrite(MoveTemp(Response), LastRequestNumber);
}

void FHttpConnection::HandleWriteError(const TCHAR* ErrorCodeStr)
{
	UE_LOGF(LogHttpConnection, Error, "%ls	 [%d][%u]-%u", ErrorCodeStr, OriginPort, ConnectionId, LastRequestNumber);

	// Forcibly Close
	bKeepAlive = false;
	Destroy(EConnectionDestroyReason::WriteError);
}

bool FHttpConnection::HasPeerClosed() const
{
	// A write-side-only shutdown is indistinguishable from a close here and costs an opted-in awaiting peer its response.
	// A peer that pipelines and then closes reads as still present until its bytes are consumed, which a parked request does not do.
	// Sound only here, where nothing drains the read side, so end-of-file is the peer's and not ours.
	check(State == EHttpConnectionState::AwaitingProcessing || State == EHttpConnectionState::AwaitingRead);

	return Stream->HasPeerClosed();
}

namespace HttpConnectionUtils
{
	static bool ContainsConnectionOption(const TArray<FString>& ConnectionHeaders, const TCHAR* ConnectionOption)
	{
		for (const FString& FieldLineValue : ConnectionHeaders)
		{
			const TArray<FString> Members = HttpRequestHeaderUtils::ParseCommaSeparatedMembers(FieldLineValue);
			for (const FString& Member : Members)
			{
				if (Member.Equals(ConnectionOption, ESearchCase::IgnoreCase))
				{
					return true;
				}
			}
		}

		return false;
	}

	static void RemoveConnectionOption(TArray<FString>& ConnectionHeaders, const TCHAR* ConnectionOption)
	{
		for (FString& FieldLineValue : ConnectionHeaders)
		{
			TArray<FString> Members = HttpRequestHeaderUtils::ParseCommaSeparatedMembers(FieldLineValue);
			Members.RemoveAll([ConnectionOption](const FString& Member)
			{
				return Member.IsEmpty() || (ConnectionOption && ConnectionOption[0] != TEXT('\0') && Member.Equals(ConnectionOption, ESearchCase::IgnoreCase));
			});
			FieldLineValue = FString::Join(Members, TEXT(", "));
		}
		ConnectionHeaders.RemoveAll([](const FString& FieldLineValue) { return FieldLineValue.IsEmpty(); });
	}
}

bool FHttpConnection::ResolveKeepAlive(HttpVersion::EHttpServerHttpVersion HttpVersion, const TArray<FString>& ConnectionHeaders)
{
	if (HttpConnectionUtils::ContainsConnectionOption(ConnectionHeaders, TEXT("close")))
	{
		return false;
	}

	return HttpVersion == HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1 || HttpConnectionUtils::ContainsConnectionOption(ConnectionHeaders, TEXT("keep-alive"));
}
