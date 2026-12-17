// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Harness/TestGrpcServer.h"

#include "GrpcCore/GrpcFraming.h"
#include "GrpcCore/GrpcHeaders.h"
#include "Containers/StringConv.h"
#include "Misc/ScopeLock.h"

namespace UE::Grpc::Nghttp2::Test
{

// ---------------------------------------------------------------------------------------------------
// FServerResponder
// ---------------------------------------------------------------------------------------------------

void FServerResponder::PushMessage(const TArray<uint8>& Framed)
{
	Server.QueueResponseMessage(StreamId, Framed);
}

void FServerResponder::Finish(int32 GrpcStatus, const FString& GrpcMessage)
{
	Server.FinishResponse(StreamId, GrpcStatus, GrpcMessage);
}

void FServerResponder::FinishTrailersOnly(int32 GrpcStatus, const FString& GrpcMessage)
{
	Server.FinishTrailersOnlyResponse(StreamId, GrpcStatus, GrpcMessage);
}

void FServerResponder::SetResponseHeaders(const FGrpcMetadata& Headers)
{
	Server.SetResponseHeaders(StreamId, Headers);
}

void FServerResponder::FinishWithHttpStatus(int32 HttpStatus, const FString& Body, const FString& ContentType)
{
	Server.FinishWithHttpStatusResponse(StreamId, HttpStatus, Body, ContentType);
}

void FServerResponder::PushRepeated(const TArray<uint8>& Framed, int32 Count)
{
	Server.QueueRepeatedResponseMessage(StreamId, Framed, Count);
}

void FServerResponder::SendInformational(int32 HttpStatus, const FGrpcMetadata& Headers)
{
	Server.SendInformationalResponse(StreamId, HttpStatus, Headers);
}

// ---------------------------------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------------------------------

TSharedRef<FTestGrpcServer> FTestGrpcServer::Create(
	const TSharedRef<FInMemoryBytePipe>& InPipe, int32 InMaxConcurrentStreams, bool bInAutoPingAck)
{
	TSharedRef<FTestGrpcServer> Server = MakeShareable(new FTestGrpcServer(InPipe, InMaxConcurrentStreams, bInAutoPingAck));
	Server->Initialize();
	return Server;
}

FTestGrpcServer::FTestGrpcServer(const TSharedRef<FInMemoryBytePipe>& InPipe, int32 InMaxConcurrentStreams, bool bInAutoPingAck)
	: Pipe(InPipe)
	, MaxConcurrentStreams(InMaxConcurrentStreams)
	, bAutoPingAck(bInAutoPingAck)
{
	FMemory::Memzero(RecvBuffer, sizeof(RecvBuffer));
}

void FTestGrpcServer::Initialize()
{
	nghttp2_session_callbacks_new(&Callbacks);
	nghttp2_session_callbacks_set_on_begin_headers_callback(Callbacks, &FTestGrpcServer::OnBeginHeaders);
	nghttp2_session_callbacks_set_on_header_callback2(Callbacks, &FTestGrpcServer::OnHeaderCallback);
	nghttp2_session_callbacks_set_on_frame_recv_callback(Callbacks, &FTestGrpcServer::OnFrameRecv);
	nghttp2_session_callbacks_set_on_data_chunk_recv_callback(Callbacks, &FTestGrpcServer::OnDataChunkRecv);
	nghttp2_session_callbacks_set_on_stream_close_callback(Callbacks, &FTestGrpcServer::OnStreamClose);
	nghttp2_session_callbacks_set_on_frame_send_callback(Callbacks, &FTestGrpcServer::OnFrameSend);
	nghttp2_session_callbacks_set_on_invalid_frame_recv_callback(Callbacks, &FTestGrpcServer::OnInvalidFrameRecv);

	// Optionally suppress nghttp2's automatic PING ack (so a keepalive-timeout test gets no PONG).
	nghttp2_option* Option = nullptr;
	if (!bAutoPingAck)
	{
		nghttp2_option_new(&Option);
		nghttp2_option_set_no_auto_ping_ack(Option, 1);
	}
	nghttp2_session_server_new3(&Session, Callbacks, this, Option, &GetNghttp2Allocator());
	if (Option != nullptr)
	{
		nghttp2_option_del(Option);
	}

	// Server SETTINGS (ENABLE_PUSH is implicitly off for servers; advertise a generous window/frame).
	const nghttp2_settings_entry SettingsEntries[] = {
		{ NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, GrpcRecvWindowSize },
		{ NGHTTP2_SETTINGS_MAX_FRAME_SIZE,      GrpcRecvWindowSize >> 2 },
		{ NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, (uint32)MaxConcurrentStreams },
	};
	nghttp2_submit_settings(Session, NGHTTP2_FLAG_NONE, SettingsEntries, UE_ARRAY_COUNT(SettingsEntries));
}

FTestGrpcServer::~FTestGrpcServer()
{
	if (Session != nullptr)
	{
		nghttp2_session_del(Session);
		Session = nullptr;
	}
	if (Callbacks != nullptr)
	{
		nghttp2_session_callbacks_del(Callbacks);
		Callbacks = nullptr;
	}
}

void FTestGrpcServer::SetHandler(const FString& Path, FServerHandler Handler)
{
	FScopeLock Lock(&Mutex);
	Handlers.Add(Path, MoveTemp(Handler));
}

void FTestGrpcServer::SetMessageHandler(const FString& Path, FServerMessageHandler Handler)
{
	FScopeLock Lock(&Mutex);
	MessageHandlers.Add(Path, MoveTemp(Handler));
}

void FTestGrpcServer::SetInitialWindowSize(int32 Bytes)
{
	FScopeLock Lock(&Mutex);
	if (Session != nullptr)
	{
		const nghttp2_settings_entry Entry = { NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, (uint32)Bytes };
		nghttp2_submit_settings(Session, NGHTTP2_FLAG_NONE, &Entry, 1);
	}
	Pipe->WakeClient(); // flushed by the next Pump
}

int32 FTestGrpcServer::GetWindowUpdatesSent() const
{
	FScopeLock Lock(&Mutex);
	return WindowUpdatesSent;
}

TArray<int32> FTestGrpcServer::GetRecvErrors() const
{
	FScopeLock Lock(&Mutex);
	return RecvErrors;
}

TArray<uint32> FTestGrpcServer::GetSentErrorCodes() const
{
	FScopeLock Lock(&Mutex);
	return SentErrorCodes;
}

bool FTestGrpcServer::HasProtocolErrors() const
{
	FScopeLock Lock(&Mutex);
	return RecvErrors.Num() > 0 || SentErrorCodes.Num() > 0;
}

void FTestGrpcServer::ExpectProtocolErrors()
{
	FScopeLock Lock(&Mutex);
	bProtocolErrorsExpected = true;
}

bool FTestGrpcServer::AreProtocolErrorsExpected() const
{
	FScopeLock Lock(&Mutex);
	return bProtocolErrorsExpected;
}

FString FTestGrpcServer::DescribeProtocolErrors() const
{
	FScopeLock Lock(&Mutex);
	FString Out = TEXT("recv errors:");
	for (const int32 Error : RecvErrors)
	{
		Out += FString::Printf(TEXT(" %d (%hs)"), Error, nghttp2_strerror(Error));
	}
	Out += TEXT("; sent RST_STREAM/GOAWAY error codes:");
	for (const uint32 Code : SentErrorCodes)
	{
		Out += FString::Printf(TEXT(" %u (%hs)"), Code, nghttp2_http2_strerror(Code));
	}
	return Out;
}

void FTestGrpcServer::SetRespondOnHeaders(const FString& Path)
{
	FScopeLock Lock(&Mutex);
	RespondOnHeadersPaths.Add(Path);
}

TArray<int32> FTestGrpcServer::GetSeenStreamIds() const
{
	FScopeLock Lock(&Mutex);
	return SeenStreamIds;
}

bool FTestGrpcServer::DidObserveRstStream() const
{
	FScopeLock Lock(&Mutex);
	return bObservedRstStream;
}

int32 FTestGrpcServer::GetOpenStreamCount() const
{
	FScopeLock Lock(&Mutex);
	return Streams.Num();
}

int32 FTestGrpcServer::GetPingsReceived() const
{
	FScopeLock Lock(&Mutex);
	return PingsReceived;
}

int64 FTestGrpcServer::GetDataBytesSent() const
{
	FScopeLock Lock(&Mutex);
	return DataBytesSent;
}

// ---------------------------------------------------------------------------------------------------
// Pump
// ---------------------------------------------------------------------------------------------------

void FTestGrpcServer::Pump()
{
	FScopeLock Lock(&Mutex);
	if (Session == nullptr || Pipe->bServerClosed)
	{
		return;
	}
	PumpRecv();
	PumpSend();
	if (bCloseAfterFlush)
	{
		Pipe->bServerClosed = true; // the client reads end of stream once it drained the bytes above
		Pipe->WakeClient();
	}
}

void FTestGrpcServer::PumpRecv()
{
	for (;;)
	{
		const int32 Read = Pipe->ClientToServer.Read(MakeArrayView(RecvBuffer, (int32)sizeof(RecvBuffer)));
		if (Read <= 0)
		{
			break;
		}
		const nghttp2_ssize Consumed = nghttp2_session_mem_recv2(Session, RecvBuffer, (size_t)Read);
		if (Consumed < 0)
		{
			RecvErrors.Add((int32)Consumed); // checked clean at harness teardown
			break;
		}
	}
}

void FTestGrpcServer::PumpSend()
{
	bool bWrote = false;
	for (;;)
	{
		const uint8* Data = nullptr;
		const nghttp2_ssize Result = nghttp2_session_mem_send2(Session, &Data);
		if (Result <= 0)
		{
			break;
		}
		Pipe->ServerToClient.Write(MakeArrayView(Data, (int32)Result));
		bWrote = true;
	}
	if (PendingRawBytes.Num() > 0)
	{
		Pipe->ServerToClient.Write(MakeArrayView(PendingRawBytes.GetData(), PendingRawBytes.Num()));
		PendingRawBytes.Reset();
		bWrote = true;
	}
	if (bWrote)
	{
		Pipe->WakeClient(); // data "arrived" for the client: wake its transport thread
	}
}

// ---------------------------------------------------------------------------------------------------
// Stream / response management
// ---------------------------------------------------------------------------------------------------

FTestGrpcServer::FServerStream* FTestGrpcServer::FindStream(int32 StreamId)
{
	FScopeLock Lock(&Mutex);
	return Streams.Find(StreamId);
}

void FTestGrpcServer::QueueResponseMessage(int32 StreamId, const TArray<uint8>& Framed)
{
	FScopeLock Lock(&Mutex);
	if (FServerStream* Stream = Streams.Find(StreamId))
	{
		EnsureResponseStarted(*Stream);
		Stream->OutboundFrames.Add(Framed);
		nghttp2_session_resume_data(Session, StreamId);
		Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
	}
}

void FTestGrpcServer::FinishResponse(int32 StreamId, int32 GrpcStatus, const FString& GrpcMessage)
{
	FScopeLock Lock(&Mutex);
	if (FServerStream* Stream = Streams.Find(StreamId))
	{
		EnsureResponseStarted(*Stream);

		// Store the trailer values on the stream; the actual nghttp2_submit_trailer happens in the data
		// provider read callback once the body has fully drained and EOF|NO_END_STREAM is emitted.
		Stream->bBodyDone = true;
		PendingTrailerStatus.Add(StreamId, GrpcStatus);
		PendingTrailerMessage.Add(StreamId, GrpcMessage);

		nghttp2_session_resume_data(Session, StreamId);
		Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
	}
}

void FTestGrpcServer::SetResponseHeaders(int32 StreamId, const FGrpcMetadata& Headers)
{
	FScopeLock Lock(&Mutex);
	if (FServerStream* Stream = Streams.Find(StreamId))
	{
		Stream->ExtraResponseHeaders = Headers;
	}
}

void FTestGrpcServer::QueueRepeatedResponseMessage(int32 StreamId, const TArray<uint8>& Framed, int32 Count)
{
	FScopeLock Lock(&Mutex);
	if (FServerStream* Stream = Streams.Find(StreamId))
	{
		EnsureResponseStarted(*Stream);
		Stream->RepeatFrame = Framed;
		Stream->RepeatRemaining = Count;
		nghttp2_session_resume_data(Session, StreamId);
		Pipe->WakeClient();
	}
}

void FTestGrpcServer::SendInformationalResponse(int32 StreamId, int32 HttpStatus, const FGrpcMetadata& Headers)
{
	FScopeLock Lock(&Mutex);
	FServerStream* Stream = Streams.Find(StreamId);
	if (Stream == nullptr || Stream->bHeadersSubmitted)
	{
		return; // the final response already started
	}
	// A HEADERS block without END_STREAM carrying a 1xx :status: an interim response before the final one.
	const FTCHARToUTF8 StatusConv(*FString::FromInt(HttpStatus));
	TArray<TArray<uint8>> Storage;
	Storage.Reserve(1 + Headers.Entries.Num() * 2);
	TArray<uint8>& StatusBuf = Storage.Emplace_GetRef();
	StatusBuf.Append((const uint8*)StatusConv.Get(), StatusConv.Length());
	TArray<nghttp2_nv> Nva;
	nghttp2_nv StatusNv;
	StatusNv.name = (uint8_t*)":status"; StatusNv.namelen = 7;
	StatusNv.value = StatusBuf.GetData(); StatusNv.valuelen = (size_t)StatusBuf.Num();
	StatusNv.flags = NGHTTP2_NV_FLAG_NONE;
	Nva.Add(StatusNv);
	for (const TPair<FString, FString>& Pair : Headers.Entries)
	{
		const FTCHARToUTF8 NameConv(*Pair.Key);
		TArray<uint8>& NameBuf = Storage.Emplace_GetRef();
		NameBuf.Append((const uint8*)NameConv.Get(), NameConv.Length());
		const FTCHARToUTF8 ValueConv(*Pair.Value);
		TArray<uint8>& ValueBuf = Storage.Emplace_GetRef();
		ValueBuf.Append((const uint8*)ValueConv.Get(), ValueConv.Length());
		nghttp2_nv Nv;
		Nv.name = NameBuf.GetData();   Nv.namelen = (size_t)NameBuf.Num();
		Nv.value = ValueBuf.GetData(); Nv.valuelen = (size_t)ValueBuf.Num();
		Nv.flags = NGHTTP2_NV_FLAG_NONE;
		Nva.Add(Nv);
	}
	nghttp2_submit_headers(Session, NGHTTP2_FLAG_NONE, StreamId, nullptr, Nva.GetData(), (size_t)Nva.Num(), nullptr);
	Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
}

void FTestGrpcServer::FinishWithHttpStatusResponse(int32 StreamId, int32 HttpStatus, const FString& Body, const FString& ContentType)
{
	FScopeLock Lock(&Mutex);
	FServerStream* Stream = Streams.Find(StreamId);
	if (Stream == nullptr || Stream->bHeadersSubmitted)
	{
		return;
	}
	Stream->bHeadersSubmitted = true;
	const FString StatusStr = FString::FromInt(HttpStatus);
	const FTCHARToUTF8 StatusConv(*StatusStr);
	TArray<uint8> StatusBuf;
	StatusBuf.Append((const uint8*)StatusConv.Get(), StatusConv.Length());
	const FTCHARToUTF8 CtConv(*ContentType);
	TArray<uint8> CtBuf;
	CtBuf.Append((const uint8*)CtConv.Get(), CtConv.Length());
	nghttp2_nv Nva[2];
	Nva[0].name = (uint8_t*)":status";  Nva[0].namelen = 7;
	Nva[0].value = StatusBuf.GetData(); Nva[0].valuelen = (size_t)StatusBuf.Num();
	Nva[0].flags = NGHTTP2_NV_FLAG_NONE;
	Nva[1].name = (uint8_t*)"content-type"; Nva[1].namelen = 12;
	Nva[1].value = CtBuf.GetData();          Nva[1].valuelen = (size_t)CtBuf.Num();
	Nva[1].flags = NGHTTP2_NV_FLAG_NONE;
	if (Body.IsEmpty())
	{
		nghttp2_submit_response2(Session, StreamId, Nva, UE_ARRAY_COUNT(Nva), /*data_prd*/ nullptr); // END_STREAM on HEADERS
	}
	else
	{
		// The body goes out through the normal data provider, which ends the stream without trailers.
		const FTCHARToUTF8 BodyConv(*Body);
		TArray<uint8>& BodyBuf = Stream->OutboundFrames.Emplace_GetRef();
		BodyBuf.Append((const uint8*)BodyConv.Get(), BodyConv.Length());
		Stream->bBodyDone = true;
		Stream->bNoTrailers = true;
		nghttp2_data_provider2 Provider;
		Provider.source.ptr = this;
		Provider.read_callback = &FTestGrpcServer::ResponseDataRead;
		nghttp2_submit_response2(Session, StreamId, Nva, UE_ARRAY_COUNT(Nva), &Provider);
	}
	Pipe->WakeClient();
}

void FTestGrpcServer::SendGoaway(int32 LastStreamId, uint32 ErrorCode, const ANSICHAR* DebugData)
{
	FScopeLock Lock(&Mutex);
	if (Session != nullptr)
	{
		const int32 EffectiveLastStreamId = LastStreamId >= 0 ? LastStreamId : nghttp2_session_get_last_proc_stream_id(Session);
		const size_t DebugLen = DebugData != nullptr ? (size_t)FCStringAnsi::Strlen(DebugData) : 0;
		nghttp2_submit_goaway(Session, NGHTTP2_FLAG_NONE, EffectiveLastStreamId, ErrorCode, (const uint8_t*)DebugData, DebugLen);
	}
	Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
}

void FTestGrpcServer::SendRawBytes(TArrayView<const uint8> Bytes)
{
	FScopeLock Lock(&Mutex);
	PendingRawBytes.Append(Bytes.GetData(), Bytes.Num());
	Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
}

void FTestGrpcServer::CloseConnection()
{
	FScopeLock Lock(&Mutex);
	bCloseAfterFlush = true;
	Pipe->WakeClient(); // closed by the next Pump, which runs inside the client pump
}

void FTestGrpcServer::FinishTrailersOnlyResponse(int32 StreamId, int32 GrpcStatus, const FString& GrpcMessage)
{
	FScopeLock Lock(&Mutex);
	FServerStream* Stream = Streams.Find(StreamId);
	if (Stream == nullptr || Stream->bHeadersSubmitted)
	{
		return; // a normal (HEADERS + body + trailers) response was already started
	}
	Stream->bHeadersSubmitted = true;

	// A single HEADERS block with :status + grpc-status (+ grpc-message). Passing a null data provider to
	// nghttp2_submit_response2 makes nghttp2 emit END_STREAM on the HEADERS frame => Trailers-Only.
	const FTCHARToUTF8 CtConv(UE::Grpc::ContentType_Grpc);
	TArray<uint8> CtBuf; CtBuf.Append((const uint8*)CtConv.Get(), CtConv.Length());

	const FString StatusStr = FString::FromInt(GrpcStatus);
	const FTCHARToUTF8 StatusConv(*StatusStr);
	TArray<uint8> StatusBuf; StatusBuf.Append((const uint8*)StatusConv.Get(), StatusConv.Length());

	// grpc-message is percent-encoded UTF-8 (gRPC spec), as in the trailers path.
	const FString EncodedMessage = UE::Grpc::PercentEncodeGrpcMessage(GrpcMessage);
	const FTCHARToUTF8 MsgConv(*EncodedMessage);
	TArray<uint8> MsgBuf; MsgBuf.Append((const uint8*)MsgConv.Get(), MsgConv.Length());

	TArray<nghttp2_nv> Nva;
	auto AddNv = [&Nva](const char* Name, size_t NameLen, const uint8_t* Value, size_t ValueLen)
	{
		nghttp2_nv Nv;
		Nv.name = (uint8_t*)Name; Nv.namelen = NameLen;
		Nv.value = (uint8_t*)Value; Nv.valuelen = ValueLen;
		Nv.flags = NGHTTP2_NV_FLAG_NONE; // nghttp2 copies the name/value, so local buffers are fine
		Nva.Add(Nv);
	};
	AddNv(":status", 7, (const uint8_t*)"200", 3);
	AddNv("content-type", 12, CtBuf.GetData(), (size_t)CtBuf.Num());
	AddNv("grpc-status", 11, StatusBuf.GetData(), (size_t)StatusBuf.Num());
	if (MsgBuf.Num() > 0)
	{
		AddNv("grpc-message", 12, MsgBuf.GetData(), (size_t)MsgBuf.Num());
	}

	nghttp2_submit_response2(Session, StreamId, Nva.GetData(), (size_t)Nva.Num(), /*data_prd*/ nullptr);
	Pipe->WakeClient(); // flushed by the next Pump, which runs inside the client pump
}

void FTestGrpcServer::EnsureResponseStarted(FServerStream& Stream)
{
	if (Stream.bHeadersSubmitted)
	{
		return;
	}
	Stream.bHeadersSubmitted = true;

	// Response HEADERS: :status=200, content-type=application/grpc. Names/values copied (NV_FLAG_NONE).
	const FTCHARToUTF8 CtConv(UE::Grpc::ContentType_Grpc);
	TArray<uint8> CtBuf;
	CtBuf.Append((const uint8*)CtConv.Get(), CtConv.Length());

	TArray<nghttp2_nv> Nva;
	Nva.AddUninitialized(2);
	Nva[0].name = (uint8_t*)":status";  Nva[0].namelen = 7;
	Nva[0].value = (uint8_t*)"200";     Nva[0].valuelen = 3;
	Nva[0].flags = NGHTTP2_NV_FLAG_NONE;
	Nva[1].name = (uint8_t*)"content-type"; Nva[1].namelen = 12;
	Nva[1].value = CtBuf.GetData();          Nva[1].valuelen = (size_t)CtBuf.Num();
	Nva[1].flags = NGHTTP2_NV_FLAG_NONE;

	// SetResponseHeaders fields (copied by nghttp2; the UTF-8 buffers live until submit returns).
	TArray<TArray<uint8>> ExtraStorage;
	ExtraStorage.Reserve(Stream.ExtraResponseHeaders.Entries.Num() * 2);
	for (const TPair<FString, FString>& Pair : Stream.ExtraResponseHeaders.Entries)
	{
		const FTCHARToUTF8 NameConv(*Pair.Key);
		TArray<uint8>& NameBuf = ExtraStorage.Emplace_GetRef();
		NameBuf.Append((const uint8*)NameConv.Get(), NameConv.Length());
		const FTCHARToUTF8 ValueConv(*Pair.Value);
		TArray<uint8>& ValueBuf = ExtraStorage.Emplace_GetRef();
		ValueBuf.Append((const uint8*)ValueConv.Get(), ValueConv.Length());
		nghttp2_nv Nv;
		Nv.name = NameBuf.GetData();   Nv.namelen = (size_t)NameBuf.Num();
		Nv.value = ValueBuf.GetData(); Nv.valuelen = (size_t)ValueBuf.Num();
		Nv.flags = NGHTTP2_NV_FLAG_NONE;
		Nva.Add(Nv);
	}

	nghttp2_data_provider2 Provider;
	Provider.source.ptr = this; // resolve the stream by id inside the callback
	Provider.read_callback = &FTestGrpcServer::ResponseDataRead;

	nghttp2_submit_response2(Session, Stream.StreamId, Nva.GetData(), (size_t)Nva.Num(), &Provider);
}

void FTestGrpcServer::DispatchStream(FServerStream& Stream)
{
	if (Stream.bDispatched)
	{
		return;
	}
	Stream.bDispatched = true;

	// Reply-per-message path: every message was handled as it arrived; the half-close ends the RPC with OK unless
	// the handler already finished it.
	if (MessageHandlers.Contains(Stream.Path))
	{
		HandleIncrementalMessages(Stream);
		if (!Stream.bBodyDone && !PendingTrailerStatus.Contains(Stream.StreamId))
		{
			FinishResponse(Stream.StreamId, (int32)EGrpcStatus::Ok, FString());
		}
		return;
	}

	// De-frame the accumulated request DATA into discrete request message payloads.
	FGrpcFrameReader Reader;
	Reader.Append(MakeArrayView(Stream.InboundFrameBuffer.GetData(), Stream.InboundFrameBuffer.Num()));
	FGrpcFrame Frame;
	while (Reader.NextFrame(Frame))
	{
		Stream.RequestMessages.Add(MoveTemp(Frame.Payload));
	}

	const FServerHandler* Handler = Handlers.Find(Stream.Path);
	if (Handler == nullptr)
	{
		// Unimplemented: just send headers + an UNIMPLEMENTED trailer.
		FServerResponder Responder(*this, Stream.StreamId);
		Responder.Finish((int32)EGrpcStatus::Unimplemented, TEXT("no handler"));
		return;
	}

	FServerResponder Responder(*this, Stream.StreamId);
	(*Handler)(Stream.Path, Stream.RequestHeaders, Stream.RequestMessages, Responder);
}

// ---------------------------------------------------------------------------------------------------
// nghttp2 server callbacks
// ---------------------------------------------------------------------------------------------------

int FTestGrpcServer::OnBeginHeaders(nghttp2_session* /*Session*/, const nghttp2_frame* Frame, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr || Frame == nullptr)
	{
		return 0;
	}
	if (Frame->hd.type == NGHTTP2_HEADERS && Frame->headers.cat == NGHTTP2_HCAT_REQUEST)
	{
		const int32 StreamId = Frame->hd.stream_id;
		FServerStream& Stream = Self->Streams.Add(StreamId);
		Stream.StreamId = StreamId;
		Self->SeenStreamIds.AddUnique(StreamId);
	}
	return 0;
}

int FTestGrpcServer::OnHeaderCallback(nghttp2_session* /*Session*/, const nghttp2_frame* Frame,
	nghttp2_rcbuf* Name, nghttp2_rcbuf* Value, uint8_t /*Flags*/, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr || Frame == nullptr)
	{
		return 0;
	}
	FServerStream* Stream = Self->Streams.Find(Frame->hd.stream_id);
	if (Stream == nullptr)
	{
		return 0;
	}

	const nghttp2_vec NameVec = nghttp2_rcbuf_get_buf(Name);
	const nghttp2_vec ValueVec = nghttp2_rcbuf_get_buf(Value);
	const FString NameStr(FUTF8ToTCHAR((const ANSICHAR*)NameVec.base, (int32)NameVec.len));
	const FString ValueStr(FUTF8ToTCHAR((const ANSICHAR*)ValueVec.base, (int32)ValueVec.len));

	if (NameStr == TEXT(":path"))
	{
		Stream->Path = ValueStr;
	}
	else if (NameStr.Len() > 0 && NameStr[0] == TEXT(':'))
	{
		// other pseudo-headers (:method/:scheme/:authority): ignore for dispatch.
	}
	else
	{
		Stream->RequestHeaders.Add(NameStr, ValueStr);
	}
	return 0;
}

int FTestGrpcServer::OnDataChunkRecv(nghttp2_session* /*Session*/, uint8_t /*Flags*/, int32_t StreamId,
	const uint8_t* Data, size_t Len, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr)
	{
		return 0;
	}
	if (FServerStream* Stream = Self->Streams.Find(StreamId))
	{
		if (Self->MessageHandlers.Contains(Stream->Path))
		{
			Stream->IncrementalReader.Append(MakeArrayView(Data, (int32)Len));
			Self->HandleIncrementalMessages(*Stream);
		}
		else
		{
			Stream->InboundFrameBuffer.Append(Data, (int32)Len);
		}
	}
	return 0;
}

void FTestGrpcServer::HandleIncrementalMessages(FServerStream& Stream)
{
	const FServerMessageHandler* Handler = MessageHandlers.Find(Stream.Path);
	if (Handler == nullptr)
	{
		return;
	}
	const int32 StreamId = Stream.StreamId;
	FGrpcFrame Frame;
	while (Stream.IncrementalReader.NextFrame(Frame))
	{
		const int32 Index = Stream.MessagesHandled++;
		FServerResponder Responder(*this, StreamId);
		(*Handler)(Frame.Payload, Index, Responder);
		if (Streams.Find(StreamId) == nullptr)
		{
			return; // the handler's response closed the stream
		}
	}
}

int FTestGrpcServer::OnFrameSend(nghttp2_session* /*Session*/, const nghttp2_frame* Frame, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr || Frame == nullptr)
	{
		return 0;
	}
	switch (Frame->hd.type)
	{
	case NGHTTP2_RST_STREAM:
		// nghttp2 sends RST_STREAM(NO_ERROR) after a response that ended before the request: not an error.
		if (Frame->rst_stream.error_code != NGHTTP2_NO_ERROR)
		{
			Self->SentErrorCodes.Add(Frame->rst_stream.error_code);
		}
		break;
	case NGHTTP2_GOAWAY:
		if (Frame->goaway.error_code != NGHTTP2_NO_ERROR)
		{
			Self->SentErrorCodes.Add(Frame->goaway.error_code);
		}
		break;
	case NGHTTP2_WINDOW_UPDATE:
		++Self->WindowUpdatesSent;
		break;
	default:
		break;
	}
	return 0;
}

int FTestGrpcServer::OnInvalidFrameRecv(nghttp2_session* /*Session*/, const nghttp2_frame* /*Frame*/, int LibErrorCode, void* UserData)
{
	if (FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData))
	{
		Self->RecvErrors.Add(LibErrorCode);
	}
	return 0;
}

int FTestGrpcServer::OnFrameRecv(nghttp2_session* /*Session*/, const nghttp2_frame* Frame, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr || Frame == nullptr)
	{
		return 0;
	}

	// Count inbound client keepalive PINGs (the ACK/PONG is sent automatically by nghttp2). The non-ACK
	// PING is the client's keepalive probe.
	if (Frame->hd.type == NGHTTP2_PING && ((Frame->hd.flags & NGHTTP2_FLAG_ACK) == 0))
	{
		++Self->PingsReceived;
	}

	// Early dispatch for paths registered via SetRespondOnHeaders: run the handler on request HEADERS.
	if (Frame->hd.type == NGHTTP2_HEADERS && Frame->headers.cat == NGHTTP2_HCAT_REQUEST)
	{
		if (FServerStream* Stream = Self->Streams.Find(Frame->hd.stream_id))
		{
			if (Self->RespondOnHeadersPaths.Contains(Stream->Path))
			{
				Self->DispatchStream(*Stream);
			}
		}
	}

	// Client END_STREAM on HEADERS or DATA means the request is complete -> dispatch the handler.
	const bool bIsHeadersOrData = (Frame->hd.type == NGHTTP2_HEADERS || Frame->hd.type == NGHTTP2_DATA);
	if (bIsHeadersOrData && (Frame->hd.flags & NGHTTP2_FLAG_END_STREAM))
	{
		if (FServerStream* Stream = Self->Streams.Find(Frame->hd.stream_id))
		{
			Self->DispatchStream(*Stream);
		}
	}
	return 0;
}

int FTestGrpcServer::OnStreamClose(nghttp2_session* /*Session*/, int32_t StreamId, uint32_t ErrorCode, void* UserData)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(UserData);
	if (Self == nullptr)
	{
		return 0;
	}
	if (ErrorCode == NGHTTP2_CANCEL || ErrorCode == NGHTTP2_INTERNAL_ERROR)
	{
		// A client RST_STREAM (Cancel) closes the stream with a non-zero error code.
		if (ErrorCode == NGHTTP2_CANCEL)
		{
			Self->bObservedRstStream = true;
		}
	}
	Self->Streams.Remove(StreamId);
	Self->PendingTrailerStatus.Remove(StreamId);
	Self->PendingTrailerMessage.Remove(StreamId);
	return 0;
}

nghttp2_ssize FTestGrpcServer::ResponseDataRead(nghttp2_session* /*Session*/, int32_t StreamId, uint8_t* Buf,
	size_t Length, uint32_t* DataFlags, nghttp2_data_source* Source, void* /*UserData*/)
{
	FTestGrpcServer* Self = static_cast<FTestGrpcServer*>(Source->ptr);
	check(Self != nullptr);

	FServerStream* Stream = Self->Streams.Find(StreamId);
	if (Stream == nullptr)
	{
		// Stream gone: emit a clean EOF so the library closes it.
		*DataFlags |= NGHTTP2_DATA_FLAG_EOF;
		return 0;
	}

	size_t Written = 0;
	while (Written < Length && (Stream->OutboundFrames.Num() > 0 || Stream->RepeatRemaining > 0))
	{
		if (Stream->OutboundFrames.Num() == 0)
		{
			// PushRepeated: one more copy, only when nghttp2 asks for bytes (bounded server memory).
			Stream->OutboundFrames.Add(Stream->RepeatFrame);
			--Stream->RepeatRemaining;
		}
		TArray<uint8>& Front = Stream->OutboundFrames[0];
		const int32 Available = Front.Num() - Stream->OutboundReadCursor;
		if (Available <= 0)
		{
			Stream->OutboundFrames.RemoveAt(0);
			Stream->OutboundReadCursor = 0;
			continue;
		}
		const size_t ToCopy = FMath::Min<size_t>(Length - Written, (size_t)Available);
		FMemory::Memcpy(Buf + Written, Front.GetData() + Stream->OutboundReadCursor, ToCopy);
		Written += ToCopy;
		Stream->OutboundReadCursor += (int32)ToCopy;
		if (Stream->OutboundReadCursor >= Front.Num())
		{
			Stream->OutboundFrames.RemoveAt(0);
			Stream->OutboundReadCursor = 0;
		}
	}

	if (Written > 0)
	{
		Self->DataBytesSent += (int64)Written;
		return (nghttp2_ssize)Written;
	}

	// No more body queued.
	if (Stream->bBodyDone && Stream->bNoTrailers)
	{
		*DataFlags |= NGHTTP2_DATA_FLAG_EOF; // END_STREAM on this DATA frame: a plain HTTP response, no trailers
		return 0;
	}
	if (Stream->bBodyDone)
	{
		// Emit END-of-body but NOT END_STREAM, so we can append trailers carrying grpc-status.
		*DataFlags |= NGHTTP2_DATA_FLAG_EOF;
		*DataFlags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;

		const int32 Status = Self->PendingTrailerStatus.FindRef(StreamId);
		const FString Message = Self->PendingTrailerMessage.FindRef(StreamId);

		const FString StatusStr = FString::FromInt(Status);
		const FTCHARToUTF8 StatusConv(*StatusStr);
		TArray<uint8> StatusBuf;
		StatusBuf.Append((const uint8*)StatusConv.Get(), StatusConv.Length());

		TArray<nghttp2_nv> Trailers;
		{
			nghttp2_nv Nv;
			Nv.name = (uint8_t*)"grpc-status"; Nv.namelen = 11;
			Nv.value = StatusBuf.GetData();    Nv.valuelen = (size_t)StatusBuf.Num();
			Nv.flags = NGHTTP2_NV_FLAG_NONE;
			Trailers.Add(Nv);
		}

		TArray<uint8> MsgBuf;
		if (!Message.IsEmpty())
		{
			const FString Encoded = UE::Grpc::PercentEncodeGrpcMessage(Message);
			const FTCHARToUTF8 MsgConv(*Encoded);
			MsgBuf.Append((const uint8*)MsgConv.Get(), MsgConv.Length());
			nghttp2_nv Nv;
			Nv.name = (uint8_t*)"grpc-message"; Nv.namelen = 12;
			Nv.value = MsgBuf.GetData();         Nv.valuelen = (size_t)MsgBuf.Num();
			Nv.flags = NGHTTP2_NV_FLAG_NONE;
			Trailers.Add(Nv);
		}

		// submit_trailer is allowed inside the read callback (copies the nva).
		nghttp2_submit_trailer(Self->Session, StreamId, Trailers.GetData(), (size_t)Trailers.Num());
		return 0;
	}

	// Handler has not finished yet (e.g. server-stream still producing): pause.
	return NGHTTP2_ERR_DEFERRED;
}

} // namespace UE::Grpc::Nghttp2::Test
