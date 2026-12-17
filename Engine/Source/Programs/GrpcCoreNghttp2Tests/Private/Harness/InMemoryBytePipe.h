// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// FInMemoryBytePipe — a paired, two-buffer in-memory duplex pipe that stands in for the TCP/TLS byte
// stream between the client (FNghttp2Transport via FInMemoryByteTransport) and the test gRPC server
// (FTestGrpcServer). It carries opaque, post-"TLS" plaintext bytes (there is no TLS at all): the client
// nghttp2 session's mem_send2 output is appended to ClientToServer, the server's mem_send2 output to
// ServerToClient.
//
// THREAD-AFFINE: the byte buffers are touched only from the pump thread (game thread or transport thread), so
// they need no locking. The wake callback is the exception: WakeClient may be called from any thread (a test
// thread driving the server) and is guarded by WakeMutex.
// Each direction is a growable byte buffer with a read cursor; reads drain from the cursor and the
// buffer is compacted opportunistically so it does not grow without bound across a long stream.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#include "Templates/Function.h"

#include <atomic>

namespace UE::Grpc::Nghttp2::Test
{

// One unidirectional FIFO of bytes with a read cursor.
class FByteChannel
{
public:
	void Write(TArrayView<const uint8> Bytes)
	{
		Buffer.Append(Bytes.GetData(), Bytes.Num());
	}

	// Drains up to Out.Num() bytes into Out. Returns the number actually copied (0 if empty).
	int32 Read(TArrayView<uint8> Out)
	{
		const int32 Available = Buffer.Num() - ReadPos;
		if (Available <= 0)
		{
			Compact();
			return 0;
		}
		const int32 ToCopy = FMath::Min(Available, Out.Num());
		FMemory::Memcpy(Out.GetData(), Buffer.GetData() + ReadPos, ToCopy);
		ReadPos += ToCopy;
		Compact();
		return ToCopy;
	}

	int32 NumAvailable() const { return Buffer.Num() - ReadPos; }

private:
	// Reclaim consumed bytes once the buffer is fully drained (or has grown large) to bound memory.
	void Compact()
	{
		if (ReadPos == 0)
		{
			return;
		}
		if (ReadPos >= Buffer.Num())
		{
			Buffer.Reset();
			ReadPos = 0;
		}
		else if (ReadPos > 64 * 1024)
		{
			Buffer.RemoveAt(0, ReadPos, EAllowShrinking::No);
			ReadPos = 0;
		}
	}

	TArray<uint8> Buffer;
	int32 ReadPos = 0;
};

// The duplex pipe: two channels shared by the client transport and the server. The client writes to
// ClientToServer and reads from ServerToClient; the server does the reverse.
class FInMemoryBytePipe : public TSharedFromThis<FInMemoryBytePipe>
{
public:
	FByteChannel ClientToServer; // client mem_send2 -> server mem_recv2
	FByteChannel ServerToClient; // server mem_send2 -> client mem_recv2

	bool bClientClosed = false;
	bool bServerClosed = false;

	// Client write limits (a socket whose send buffer fills up), set by a test from the game thread, read by the
	// client byte transport on the pump thread. MaxClientWriteBytes > 0: each Write accepts at most that many bytes
	// (a short write). bClientWriteAlternateWaiting: every other Write returns Waiting (would block) without
	// accepting anything. Either way the byte transport wakes the client afterwards, as a socket that becomes
	// writable again would. The counters record how often each happened.
	std::atomic<int32> MaxClientWriteBytes{0};
	std::atomic<bool> bClientWriteAlternateWaiting{false};
	std::atomic<int32> ClientShortWrites{0};
	std::atomic<int32> ClientWaitingWrites{0};

	// Readiness: the client byte transport registers the transport thread's wake callback here; the server calls
	// WakeClient after it produced bytes or queued output, so a sleeping transport thread runs the client pump.
	// Any thread (the callback is safe to call at any time).
	void SetClientWake(TFunction<void()> InWake)
	{
		FScopeLock Lock(&WakeMutex);
		ClientWake = MoveTemp(InWake);
	}

	void WakeClient()
	{
		TFunction<void()> Wake;
		{
			FScopeLock Lock(&WakeMutex);
			Wake = ClientWake;
		}
		if (Wake)
		{
			Wake();
		}
	}

private:
	FCriticalSection WakeMutex;
	TFunction<void()> ClientWake; // guarded by WakeMutex
};

} // namespace UE::Grpc::Nghttp2::Test
