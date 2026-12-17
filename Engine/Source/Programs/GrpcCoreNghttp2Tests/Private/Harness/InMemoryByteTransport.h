// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// FInMemoryByteTransport — the CLIENT-side IGrpcByteTransport seam impl for the harness. It substitutes
// the real FSocketByteTransport so a full unary/streaming/multiplexed RPC runs with NO sockets and NO
// TLS. Injected into FNghttp2Transport via SetByteTransportFactory.
//
//   Connect():  immediately (next Tick) transitions Idle -> Connected; GetNegotiatedAlpn() == "h2".
//   Tick():     pumps the embedded server session (FTestGrpcServer::Pump) so the server reacts to the
//               client bytes already written to the pipe this/last tick, then returns Ok (Connected).
//   Write():    appends to pipe.ClientToServer; Ok(full size) unless the pipe sets client write limits
//               (FInMemoryBytePipe::MaxClientWriteBytes: short writes; bClientWriteAlternateWaiting: every other
//               Write returns Waiting). After a short or Waiting write it wakes the client, as a socket that
//               becomes writable again would.
//   Read():     drains pipe.ServerToClient; Waiting if empty; Closed once empty after the server closed
//               (FTestGrpcServer::CloseConnection, a peer close); never Ok with NumBytes == 0.
//   Close():    marks Closed.
//   Readiness:  no socket. GetSocketInterest() reports bReadyNow while server bytes are unread; the transport
//               thread's wake callback is registered on the pipe and called by the server when it produces
//               bytes or queues output (e.g. a GOAWAY sent from the game thread).
//
// The whole thing is game-thread / ticker affine (no locking), matching the frozen threading model.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Templates/SharedPointer.h"

#include "ByteTransport/IGrpcByteTransport.h"

#include "Harness/InMemoryBytePipe.h"
#include "Harness/TestGrpcServer.h"

namespace UE::Grpc::Nghttp2::Test
{

class FInMemoryByteTransport : public IGrpcByteTransport
{
public:
	FInMemoryByteTransport(
		const TSharedRef<FInMemoryBytePipe>& InPipe,
		const TSharedRef<FTestGrpcServer>& InServer)
		: Pipe(InPipe)
		, Server(InServer)
	{
	}

	virtual void Connect(const FString& /*Host*/, uint16 /*Port*/, const FString& /*Authority*/) override
	{
		if (State == EGrpcByteConnState::Idle)
		{
			// Defer the actual transition to the first Tick (so the connection observes Connecting->Ready
			// like a real async connect, exercising the connectivity-state path).
			State = EGrpcByteConnState::Connecting;
		}
	}

	virtual FGrpcByteResult Tick() override
	{
		if (State == EGrpcByteConnState::Closed)
		{
			return FGrpcByteResult::Closed();
		}

		// Always advance the server so it consumes the client bytes already in the pipe and produces its
		// responses within the same tick cycle.
		Server->Pump();

		if (State == EGrpcByteConnState::Connecting)
		{
			// No TLS: connection is immediately usable; ALPN negotiated "h2".
			State = EGrpcByteConnState::Connected;
			return FGrpcByteResult::Ok();
		}
		if (State == EGrpcByteConnState::Connected)
		{
			return FGrpcByteResult::Ok();
		}
		return FGrpcByteResult::Waiting();
	}

	virtual FGrpcByteResult Write(TArrayView<const uint8> Bytes) override
	{
		if (State == EGrpcByteConnState::Closed)
		{
			return FGrpcByteResult::Closed();
		}
		if (Pipe->bClientWriteAlternateWaiting.load())
		{
			bLastWriteWaited = !bLastWriteWaited;
			if (bLastWriteWaited)
			{
				Pipe->ClientWaitingWrites.fetch_add(1);
				Pipe->WakeClient(); // "writable again": the connection retries its pending bytes on the next pass
				return FGrpcByteResult::Waiting();
			}
		}
		const int32 MaxBytes = Pipe->MaxClientWriteBytes.load();
		const int32 Accepted = (MaxBytes > 0) ? FMath::Min(MaxBytes, Bytes.Num()) : Bytes.Num();
		Pipe->ClientToServer.Write(Bytes.Left(Accepted));
		// Eagerly let the server consume so a single PumpUntil iteration makes maximal progress.
		Server->Pump();
		if (Accepted < Bytes.Num())
		{
			Pipe->ClientShortWrites.fetch_add(1);
			Pipe->WakeClient();
		}
		return FGrpcByteResult::Ok(Accepted);
	}

	virtual FGrpcByteResult Read(TArrayView<uint8> Out) override
	{
		if (Out.Num() == 0)
		{
			return FGrpcByteResult::Waiting();
		}
		const int32 Read = Pipe->ServerToClient.Read(Out);
		if (Read > 0)
		{
			return FGrpcByteResult::Ok(Read);
		}
		if (State == EGrpcByteConnState::Closed || Pipe->bServerClosed)
		{
			return FGrpcByteResult::Closed();
		}
		return FGrpcByteResult::Waiting();
	}

	virtual void Close() override
	{
		State = EGrpcByteConnState::Closed;
		Pipe->bClientClosed = true;
	}

	virtual EGrpcByteConnState GetState() const override { return State; }

	virtual FString GetNegotiatedAlpn() const override
	{
		return (State == EGrpcByteConnState::Connected) ? FString(TEXT("h2")) : FString();
	}

	virtual FGrpcSocketInterest GetSocketInterest() const override
	{
		FGrpcSocketInterest Interest;
		// Connecting completes on the next Tick without any event; unread server bytes need a Read.
		Interest.bReadyNow = State == EGrpcByteConnState::Connecting
			|| (State == EGrpcByteConnState::Connected && (Pipe->ServerToClient.NumAvailable() > 0 || Pipe->bServerClosed));
		return Interest;
	}

	virtual void SetWakeCallback(TFunction<void()> Wake) override
	{
		Pipe->SetClientWake(MoveTemp(Wake));
	}

private:
	TSharedRef<FInMemoryBytePipe> Pipe;
	TSharedRef<FTestGrpcServer> Server;
	EGrpcByteConnState State = EGrpcByteConnState::Idle;
	bool bLastWriteWaited = false; // bClientWriteAlternateWaiting toggle (pump thread only)
};

} // namespace UE::Grpc::Nghttp2::Test
