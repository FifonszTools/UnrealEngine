// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// FTestGrpcServer — a minimal SERVER-side nghttp2 session (nghttp2_session_server_new3 with the
// FMemory allocator) that plays the gRPC server for the in-memory harness. It reads the
// client->server side of an FInMemoryBytePipe, decodes the request (:path + gRPC-framed request DATA),
// dispatches to a per-path handler, and replies with response HEADERS (:status=200,
// content-type=application/grpc), gRPC-framed response DATA, and grpc-status/grpc-message trailers
// (via nghttp2_submit_trailer — the trailers path a real gRPC server uses).
//
// It is driven by FInMemoryByteTransport::Tick (which calls Pump each tick) so the server reacts to
// client bytes within the same tick cycle: PumpRecv (drain pipe -> mem_recv2) then PumpSend
// (mem_send2 -> pipe). No sockets, no TLS.
//
// PROTOCOL ERRORS: the server records nghttp2_session_mem_recv2 failures, invalid frames received from the client and
// every RST_STREAM / GOAWAY it SENDS with a non-zero error code (RST_STREAM NO_ERROR, which nghttp2 sends after an
// early response, is not an error). FNghttp2Harness CHECKs at teardown that none were recorded, unless the test
// declared them expected (FNghttp2Harness::ExpectServerProtocolErrors / FTestGrpcServer::ExpectProtocolErrors).
//
// THREADING: the server is pumped on the thread that runs the client transport (the game thread, or the
// transport thread in TransportThread mode). Every public member takes the server lock (recursive, so handlers
// running inside Pump can use the responder), so a test may register handlers, read the diagnostics or send a
// GOAWAY from the game thread while the transport thread pumps. Handlers run on the pumping thread.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include "GrpcCore/GrpcFraming.h"
#include "GrpcCore/GrpcMetadata.h"
#include "GrpcCore/GrpcStatus.h"

#include "Harness/InMemoryBytePipe.h"

// nghttp2 (server side). Reuse the backend's frozen include guard.
#include "Nghttp2/Nghttp2Common.h"

namespace UE::Grpc::Nghttp2::Test
{

class FTestGrpcServer;

// The API a handler uses to produce a response: push framed messages, then finish with a status.
class FServerResponder
{
public:
	FServerResponder(FTestGrpcServer& InServer, int32 InStreamId) : Server(InServer), StreamId(InStreamId) {}

	// Queues an already gRPC-framed (EncodeFrame'd) response message as response DATA.
	void PushMessage(const TArray<uint8>& Framed);

	// Finishes the RPC: sends the body END (NO_END_STREAM) + grpc-status / grpc-message trailers.
	void Finish(int32 GrpcStatus, const FString& GrpcMessage = FString());

	// "Trailers-Only" finish: a SINGLE HEADERS block carrying :status + grpc-status (+ grpc-message) with
	// END_STREAM and NO body — what real gRPC servers send for fast errors. Must be the only response
	// call for the stream (no PushMessage/Finish).
	void FinishTrailersOnly(int32 GrpcStatus, const FString& GrpcMessage = FString());

	// Extra fields for the response HEADERS (after :status and content-type). Call before PushMessage / Finish /
	// PushRepeated (the response headers go out with the first of those).
	void SetResponseHeaders(const FGrpcMetadata& Headers);

	// A non-gRPC answer (what a proxy or load balancer sends): HEADERS with :status = HttpStatus and ContentType,
	// no grpc-status. Without a Body the HEADERS carry END_STREAM; with one, the Body bytes follow as DATA and the
	// last DATA frame carries END_STREAM (no trailers). Must be the only response call for the stream.
	void FinishWithHttpStatus(int32 HttpStatus, const FString& Body = FString(), const FString& ContentType = TEXT("text/plain"));

	// Queues Framed Count times without holding Count copies: the data provider refills it as the client's flow
	// control lets bytes out. Finish afterwards to end the stream once every copy was sent.
	void PushRepeated(const TArray<uint8>& Framed, int32 Count);

	// Sends a 1xx informational HEADERS block (:status = HttpStatus, e.g. 100 or 103, plus Headers) before the response.
	// Call before PushMessage / Finish / FinishWithHttpStatus.
	void SendInformational(int32 HttpStatus, const FGrpcMetadata& Headers = FGrpcMetadata());

private:
	FTestGrpcServer& Server;
	int32 StreamId;
};

// A handler: given the decoded request (path, request headers, and the de-framed request message
// payloads received so far) plus a responder, produces the response. Invoked once the client signals
// END_STREAM on the request (so all request messages are available — sufficient for unary,
// server-stream, and the bidi-echo used here).
using FServerHandler = TFunction<void(
	const FString& Path,
	const FGrpcMetadata& RequestHeaders,
	const TArray<TArray<uint8>>& RequestMessages, // de-framed request payloads
	FServerResponder& Responder)>;

// Reply-per-message handler (SetMessageHandler): called for EACH request message as soon as it is complete (before
// the client half-closes), with its 0-based index, so a test can run an interleaved bidi (ping-pong). The server
// finishes the RPC with OK when the client half-closes (unless the handler already finished it).
using FServerMessageHandler = TFunction<void(
	const TArray<uint8>& RequestMessage, // de-framed request payload
	int32 MessageIndex,
	FServerResponder& Responder)>;

class FTestGrpcServer : public TSharedFromThis<FTestGrpcServer>
{
public:
	// InMaxConcurrentStreams is advertised via SETTINGS_MAX_CONCURRENT_STREAMS (a low value drives the
	// client's subchannel-pool growth). bInAutoPingAck=false suppresses nghttp2's automatic PING ack so a
	// test can exercise the client's keepalive-PONG-timeout path.
	static TSharedRef<FTestGrpcServer> Create(
		const TSharedRef<FInMemoryBytePipe>& InPipe,
		int32 InMaxConcurrentStreams = 100, bool bInAutoPingAck = true);
	~FTestGrpcServer();

	// Registers a handler for an exact :path (e.g. "/grpc.test.v1.EchoService/Echo").
	void SetHandler(const FString& Path, FServerHandler Handler);

	// Registers a reply-per-message handler for an exact :path (see FServerMessageHandler). Takes precedence over a
	// SetHandler handler for the same path.
	void SetMessageHandler(const FString& Path, FServerMessageHandler Handler);

	// Advertises SETTINGS_INITIAL_WINDOW_SIZE = Bytes (a new SETTINGS frame, sent on the next Pump), so the client may
	// only send Bytes per stream before the server's WINDOW_UPDATE. The server's connection window stays at the
	// HTTP/2 default (65535). Small values drive the client's outbound flow control.
	void SetInitialWindowSize(int32 Bytes);

	// Makes the server run the handler for Path as soon as the request HEADERS arrive (before the request
	// body completes), like a real gRPC server that replies/rejects early. The response can then close the
	// client stream while the client still has request DATA queued.
	void SetRespondOnHeaders(const FString& Path);

	// One server step: PumpRecv (client bytes -> mem_recv2 -> callbacks/dispatch) then PumpSend
	// (mem_send2 -> pipe). Called by FInMemoryByteTransport::Tick.
	void Pump();

	// Diagnostics for tests: the distinct stream ids the server has seen (proves multiplexing). A copy.
	TArray<int32> GetSeenStreamIds() const;

	// Whether an RST_STREAM (client cancel) was observed for any stream.
	bool DidObserveRstStream() const;

	// Number of streams the server still tracks (a stream is removed when it closes, including by RST_STREAM).
	int32 GetOpenStreamCount() const;

	// Number of keepalive PING probes (non-ACK) received from the client.
	int32 GetPingsReceived() const;

	// Response DATA bytes handed to nghttp2 so far (what the client's flow control let out), all streams.
	int64 GetDataBytesSent() const;

	// WINDOW_UPDATE frames the server sent (stream or connection). Proves the client was flow controlled.
	int32 GetWindowUpdatesSent() const;

	// Submits a GOAWAY to the client (server draining). In-flight streams complete; the client routes new
	// RPCs to a fresh connection. Flush happens on the next Pump. A non-zero ErrorCode (an nghttp2_error_code) is
	// recorded as a protocol error: call ExpectProtocolErrors in that test. DebugData (ASCII, optional) is the GOAWAY
	// additional debug data, e.g. "too_many_pings".
	void SendGoaway(int32 LastStreamId = -1, uint32 ErrorCode = NGHTTP2_NO_ERROR, const ANSICHAR* DebugData = nullptr);

	// Writes Bytes to the client verbatim (e.g. a hand-built HTTP/2 frame that violates the protocol), after
	// everything the server session produced so far. Flushed on the next Pump.
	void SendRawBytes(TArrayView<const uint8> Bytes);

	// The server closes the connection (TCP FIN / peer close) once the next Pump flushed what is queued (so a
	// GOAWAY submitted first still reaches the client): the client then reads end of stream. The server pumps
	// nothing after that.
	void CloseConnection();

	// --- protocol error diagnostics (see the header comment) ---
	// nghttp2_session_mem_recv2 failures and invalid frames received (nghttp2 error codes, negative).
	TArray<int32> GetRecvErrors() const;
	// Error codes of RST_STREAM / GOAWAY frames the server sent with a non-zero code.
	TArray<uint32> GetSentErrorCodes() const;
	bool HasProtocolErrors() const;
	// The test causes protocol errors on purpose: skip the clean-teardown check for this server.
	void ExpectProtocolErrors();
	bool AreProtocolErrorsExpected() const;
	// One line describing the recorded errors (for INFO / logs).
	FString DescribeProtocolErrors() const;

	// --- internal: used by FServerResponder (public so the responder can reach them) ---
	struct FServerStream
	{
		int32 StreamId = -1;
		FString Path;
		FGrpcMetadata RequestHeaders;
		TArray<uint8> InboundFrameBuffer;     // raw request DATA accumulated, de-framed on END_STREAM
		TArray<TArray<uint8>> RequestMessages; // de-framed request payloads

		// Response state.
		bool bHeadersSubmitted = false;
		TArray<TArray<uint8>> OutboundFrames; // framed response messages queued by the handler
		int32 OutboundReadCursor = 0;
		bool bBodyDone = false; // handler called Finish: emit END (NO_END_STREAM) then trailers
		bool bDispatched = false;
		FGrpcMetadata ExtraResponseHeaders; // SetResponseHeaders
		TArray<uint8> RepeatFrame;           // PushRepeated: refilled into OutboundFrames while RepeatRemaining > 0
		int32 RepeatRemaining = 0;
		bool bNoTrailers = false;            // FinishWithHttpStatus with a body: END_STREAM on the last DATA
		FGrpcFrameReader IncrementalReader;  // SetMessageHandler paths: request messages de-framed as DATA arrives
		int32 MessagesHandled = 0;
	};

	FServerStream* FindStream(int32 StreamId);
	void QueueResponseMessage(int32 StreamId, const TArray<uint8>& Framed);
	void FinishResponse(int32 StreamId, int32 GrpcStatus, const FString& GrpcMessage);
	// Trailers-Only: single HEADERS block (:status + grpc-status + grpc-message) with END_STREAM, no body.
	void FinishTrailersOnlyResponse(int32 StreamId, int32 GrpcStatus, const FString& GrpcMessage);
	void SetResponseHeaders(int32 StreamId, const FGrpcMetadata& Headers);
	void FinishWithHttpStatusResponse(int32 StreamId, int32 HttpStatus, const FString& Body, const FString& ContentType);
	void SendInformationalResponse(int32 StreamId, int32 HttpStatus, const FGrpcMetadata& Headers);
	void QueueRepeatedResponseMessage(int32 StreamId, const TArray<uint8>& Framed, int32 Count);

private:
	FTestGrpcServer(const TSharedRef<FInMemoryBytePipe>& InPipe, int32 InMaxConcurrentStreams, bool bInAutoPingAck);
	void Initialize();

	void PumpRecv();
	void PumpSend();

	// Ensures response HEADERS + the data provider are submitted for a stream (idempotent).
	void EnsureResponseStarted(FServerStream& Stream);

	// Dispatches the handler for a stream once its request is complete.
	void DispatchStream(FServerStream& Stream);

	// --- static nghttp2 server callbacks (user_data == FTestGrpcServer*) ---
	static int OnBeginHeaders(nghttp2_session* Session, const nghttp2_frame* Frame, void* UserData);
	static int OnHeaderCallback(nghttp2_session* Session, const nghttp2_frame* Frame,
		nghttp2_rcbuf* Name, nghttp2_rcbuf* Value, uint8_t Flags, void* UserData);
	static int OnFrameRecv(nghttp2_session* Session, const nghttp2_frame* Frame, void* UserData);
	static int OnDataChunkRecv(nghttp2_session* Session, uint8_t Flags, int32_t StreamId,
		const uint8_t* Data, size_t Len, void* UserData);
	static int OnStreamClose(nghttp2_session* Session, int32_t StreamId, uint32_t ErrorCode, void* UserData);
	static int OnFrameSend(nghttp2_session* Session, const nghttp2_frame* Frame, void* UserData);
	static int OnInvalidFrameRecv(nghttp2_session* Session, const nghttp2_frame* Frame, int LibErrorCode, void* UserData);

	// SetMessageHandler paths: runs the handler for every complete request message buffered on the stream.
	void HandleIncrementalMessages(FServerStream& Stream);

	// Server-side outbound DATA provider: drains OutboundFrames; when empty + bBodyDone emits
	// EOF | NO_END_STREAM (so trailers can follow), else DEFERRED.
	static nghttp2_ssize ResponseDataRead(nghttp2_session* Session, int32_t StreamId, uint8_t* Buf,
		size_t Length, uint32_t* DataFlags, nghttp2_data_source* Source, void* UserData);

	// Guards everything below (and Pump). Recursive: handlers call back into the server from inside Pump.
	mutable FCriticalSection Mutex;

	TSharedRef<FInMemoryBytePipe> Pipe;
	nghttp2_session* Session = nullptr;
	nghttp2_session_callbacks* Callbacks = nullptr;

	TMap<FString, FServerHandler> Handlers;
	TMap<FString, FServerMessageHandler> MessageHandlers;
	TSet<FString> RespondOnHeadersPaths;
	TMap<int32, FServerStream> Streams;

	// Trailer values captured by Finish(); emitted in the data provider callback once the body drains.
	TMap<int32, int32> PendingTrailerStatus;
	TMap<int32, FString> PendingTrailerMessage;

	TArray<int32> SeenStreamIds;
	bool bObservedRstStream = false;
	int32 PingsReceived = 0;
	int64 DataBytesSent = 0;
	int32 WindowUpdatesSent = 0;
	TArray<int32> RecvErrors;
	TArray<uint32> SentErrorCodes;
	bool bProtocolErrorsExpected = false;
	TArray<uint8> PendingRawBytes; // SendRawBytes, written after the session output on the next Pump
	bool bCloseAfterFlush = false;  // CloseConnection: set Pipe->bServerClosed after the next flush
	int32 MaxConcurrentStreams = 100;
	bool bAutoPingAck = true;

	uint8 RecvBuffer[16 * 1024];
};

} // namespace UE::Grpc::Nghttp2::Test
