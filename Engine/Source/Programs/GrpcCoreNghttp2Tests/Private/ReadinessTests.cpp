// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Socket-readiness wakeups of the transport thread ([TransportThread][Readiness]). The transport thread sleeps in
// ISocketSubsystem::QuerySocketStateMany on its loopback wake socket plus the sockets the pumps report, with a 1 s
// safety net. These tests run the real loop in real time (no lockstep, no test clock) and measure wakeups and
// latencies:
//   * an idle open stream must not make the loop poll (about one wakeup per second, was ~1000/s);
//   * Post, data arriving on a socketless transport and async DNS completion must wake a sleeping loop at once;
//   * buffered TLS plaintext (bReadyNow) must not wait for a socket event (Review Focus 1);
//   * a burst of posts from many threads coalesces wake datagrams and leaves the wake socket drained;
//   * a lost wake is bounded by the safety net, and a datagram lost after it was sent delays only its own command;
//   * a wake socket in error is recreated (or the thread switches to polling) instead of spinning;
//   * the polling fallback still works (forced through a test seam);
//   * a real plaintext socket: reads wake the loop, and an idle connection does not register write interest
//     (Review Focus 2: a writable socket in the poll set would busy-loop).
// Every test uses an explicit TransportThread policy, so it runs the same way in both process modes. Tests that
// need the readiness wait REQUIRE it where the platform supports it (bPlatformHasSocketWait and IsSocketWaitSupported())
// and SKIP on a platform that only has the polling fallback.
//
// Bounds are device tolerant (Horde devkits are slower and more contended than a Win64 desktop) but still catch the
// regressions they guard: see GMaxEventLatencySeconds, GMaxMedianWakeLatencySeconds and each iteration bound. Every
// measured value is also logged (UE_LOGF Display): device console logs carry no Catch2 INFO expansion.

#include "CoreMinimal.h"
#include "TestHarness.h"

#include "ByteTransport/FSocketByteTransport.h"
#include "ByteTransport/IGrpcByteTransport.h"
#include "GrpcCore/IGrpcTransport.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IPAddress.h"
#include "Misc/ScopeExit.h"
#include "Nghttp2/Nghttp2Transport.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "Threading/GrpcTransportThread.h"
#include "Threading/GrpcWakeSocket.h"

#include "Harness/GrpcNghttp2TestUtils.h"
#include "Harness/TestWorkerThread.h"

#include "echo.pb.h"
#include "echo.grpc.pb.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>

using namespace UE::Grpc;
using namespace UE::Grpc::Nghttp2;
using namespace UE::Grpc::Nghttp2::Test;

namespace
{
using grpc::test::v1::FEchoRequest;
using grpc::test::v1::FEchoResponse;
using grpc::test::v1::FEchoServiceStub;

// Single-event latency bound. A missed event waits for the 1 s safety net (ReadinessSafetyNetSeconds). Each test lets
// the loop fall asleep for at most 0.2 s before the event, so such a stall measures at least 0.8 s: 0.5 s still fails
// it, with 10x headroom over the Win64 values (1-20 ms) for slow or contended devices.
constexpr double GMaxEventLatencySeconds = 0.5;
// Median of repeated wake latencies (Win64: well below 1 ms). 20 ms tolerates device scheduling jitter, stays 50x
// below the safety net and below the ~25 ms median that waking only on the old 50 ms idle poll would give.
constexpr double GMaxMedianWakeLatencySeconds = 0.02;

// A self-signed CA used only as a trust anchor for the TLS test: CreateContext refuses a context with no trusted
// roots, and device root stores are not guaranteed (Android LowLevelTests have none). The test only needs the
// ClientHello; no certificate is ever verified against it.
const TCHAR* const GReadinessTestCaPem =
	TEXT("-----BEGIN CERTIFICATE-----\n")
	TEXT("MIIBujCCAV+gAwIBAgIUadLz+8L2NiBBpzFMYi7tLPs1hFEwCgYIKoZIzj0EAwIw\n")
	TEXT("MTEvMC0GA1UEAwwmR3JwY0NvcmVOZ2h0dHAyVGVzdHMgcmVhZGluZXNzIHRlc3Qg\n")
	TEXT("Q0EwIBcNMjYxMDI3MDcyOTMwWhgPMjEyNjEwMDMwNzI5MzBaMDExLzAtBgNVBAMM\n")
	TEXT("JkdycGNDb3JlTmdodHRwMlRlc3RzIHJlYWRpbmVzcyB0ZXN0IENBMFkwEwYHKoZI\n")
	TEXT("zj0CAQYIKoZIzj0DAQcDQgAEk7CjtyZIZO/+E0orhmxFloFSqe4Xte9Srh1betMq\n")
	TEXT("JjXIZtjwcocfJO6EzVNAAjFqMnyJ7Hqcq8wwY/mTkiNcEqNTMFEwHQYDVR0OBBYE\n")
	TEXT("FK3ZFt3gucDeeFR3RHMj7ign88nzMB8GA1UdIwQYMBaAFK3ZFt3gucDeeFR3RHMj\n")
	TEXT("7ign88nzMA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZIzj0EAwIDSQAwRgIhALmztzfv\n")
	TEXT("NUyf6B6IUvlZbx2qnUMZeOKzY7sd7xZb+yryAiEAuiLWLWi5AARd4kk5DSrqEJDM\n")
	TEXT("7Omm5CHMm41E0XMHA30=\n")
	TEXT("-----END CERTIFICATE-----\n");

template <typename TFn>
bool WaitFor(TFn Fn, double TimeoutSeconds = 5.0)
{
	const double End = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!Fn())
	{
		if (FPlatformTime::Seconds() > End)
		{
			return Fn();
		}
		FPlatformProcess::Sleep(0.0005f);
	}
	return true;
}

double Median(TArray<double> Values)
{
	check(Values.Num() > 0);
	Values.Sort();
	return Values[Values.Num() / 2];
}

double MaxOf(const TArray<double>& Values)
{
	double Max = 0.0;
	for (double Value : Values)
	{
		Max = FMath::Max(Max, Value);
	}
	return Max;
}

// Server-side HTTP/2 frames (RFC 9113 section 4.1: 9-byte header, then the payload).
TArray<uint8> ServerSettingsFrame()
{
	return TArray<uint8>({ 0, 0, 0, 4, 0, 0, 0, 0, 0 }); // SETTINGS, no parameters
}

TArray<uint8> PingFrame(uint8 Sequence)
{
	TArray<uint8> Frame({ 0, 0, 8, 6, 0, 0, 0, 0, 0 }); // PING, 8 bytes opaque data
	for (int32 Index = 0; Index < 8; ++Index)
	{
		Frame.Add(Sequence);
	}
	return Frame;
}

const uint8 GSettingsAck[] = { 0, 0, 0, 4, 1, 0, 0, 0, 0 };
const uint8 GPingAckHeader[] = { 0, 0, 8, 6, 1, 0, 0, 0, 0 };

bool ContainsSequence(const TArray<uint8>& Haystack, const uint8* Needle, int32 NeedleNum)
{
	for (int32 Start = 0; Start + NeedleNum <= Haystack.Num(); ++Start)
	{
		if (FMemory::Memcmp(Haystack.GetData() + Start, Needle, NeedleNum) == 0)
		{
			return true;
		}
	}
	return false;
}

// State shared between a test (any thread) and its FScriptedByteTransport (transport thread).
struct FScriptedState
{
	FCriticalSection Lock;
	TArray<TArray<uint8>> Inbound; // guarded by Lock; one entry per chunk ("TLS record")
	TFunction<void()> Wake;        // guarded by Lock; the transport thread's wake callback
	std::atomic<bool> bResolved{true};          // "DNS" done: Connecting -> Connected on the next Tick
	std::atomic<bool> bOneChunkPerPump{false};  // Read hands out at most one chunk per pump (rest stays buffered)
	std::atomic<bool> bReportBuffered{true};    // GetSocketInterest reports bReadyNow while chunks are buffered
	std::atomic<int32> Writes{0};
	std::atomic<double> LastWriteSeconds{0.0};
	std::atomic<double> ConnectedSeconds{0.0};

	void Push(TArray<uint8> Chunk)
	{
		FScopeLock Scope(&Lock);
		Inbound.Add(MoveTemp(Chunk));
	}

	void CallWake()
	{
		TFunction<void()> Local;
		{
			FScopeLock Scope(&Lock);
			Local = Wake;
		}
		if (Local)
		{
			Local();
		}
	}

	int32 NumBuffered()
	{
		FScopeLock Scope(&Lock);
		return Inbound.Num();
	}
};

// A socketless byte transport driven by the test: inbound chunks are pushed from the test thread, which then calls
// the wake callback (what the in-memory harness transport and a DNS completion do). Writes are counted.
class FScriptedByteTransport final : public IGrpcByteTransport
{
public:
	explicit FScriptedByteTransport(TSharedRef<FScriptedState> InShared) : Shared(MoveTemp(InShared)) {}

	virtual void Connect(const FString&, uint16, const FString&) override
	{
		if (State == EGrpcByteConnState::Idle)
		{
			State = EGrpcByteConnState::Connecting;
		}
	}

	virtual FGrpcByteResult Tick() override
	{
		bReadThisPump = false; // Tick starts every connection pump
		if (State == EGrpcByteConnState::Connecting && Shared->bResolved.load())
		{
			State = EGrpcByteConnState::Connected;
			Shared->ConnectedSeconds.store(FPlatformTime::Seconds());
		}
		switch (State)
		{
		case EGrpcByteConnState::Connected: return FGrpcByteResult::Ok();
		case EGrpcByteConnState::Closed: return FGrpcByteResult::Closed();
		default: return FGrpcByteResult::Waiting();
		}
	}

	virtual FGrpcByteResult Write(TArrayView<const uint8> Bytes) override
	{
		if (State == EGrpcByteConnState::Closed)
		{
			return FGrpcByteResult::Closed();
		}
		Shared->LastWriteSeconds.store(FPlatformTime::Seconds());
		Shared->Writes.fetch_add(1);
		return FGrpcByteResult::Ok(Bytes.Num());
	}

	virtual FGrpcByteResult Read(TArrayView<uint8> Out) override
	{
		if (State == EGrpcByteConnState::Closed)
		{
			return FGrpcByteResult::Closed();
		}
		if (Shared->bOneChunkPerPump.load() && bReadThisPump)
		{
			return FGrpcByteResult::Waiting(); // still buffered, like TLS plaintext left in OpenSSL
		}
		FScopeLock Scope(&Shared->Lock);
		if (Shared->Inbound.Num() == 0)
		{
			return FGrpcByteResult::Waiting();
		}
		TArray<uint8> Chunk = MoveTemp(Shared->Inbound[0]);
		Shared->Inbound.RemoveAt(0);
		check(Chunk.Num() > 0 && Chunk.Num() <= Out.Num());
		FMemory::Memcpy(Out.GetData(), Chunk.GetData(), Chunk.Num());
		bReadThisPump = true;
		return FGrpcByteResult::Ok(Chunk.Num());
	}

	virtual void Close() override { State = EGrpcByteConnState::Closed; }
	virtual EGrpcByteConnState GetState() const override { return State; }
	virtual FString GetNegotiatedAlpn() const override { return TEXT("h2"); }

	virtual FGrpcSocketInterest GetSocketInterest() const override
	{
		FGrpcSocketInterest Interest;
		Interest.bReadyNow = (State == EGrpcByteConnState::Connecting && Shared->bResolved.load())
			|| (State == EGrpcByteConnState::Connected && Shared->bReportBuffered.load() && Shared->NumBuffered() > 0);
		return Interest;
	}

	virtual void SetWakeCallback(TFunction<void()> InWake) override
	{
		FScopeLock Scope(&Shared->Lock);
		Shared->Wake = MoveTemp(InWake);
	}

private:
	TSharedRef<FScriptedState> Shared;
	EGrpcByteConnState State = EGrpcByteConnState::Idle;
	bool bReadThisPump = false;
};

// A TransportThread-policy transport over a scripted byte transport. Members are destroyed in reverse order: the
// thread reference, the stream and the transport go before the stop check waits for the thread to exit.
struct FScriptedConnection
{
	FTransportThreadStopCheck StopCheck;
	TSharedRef<FScriptedState> Shared = MakeShared<FScriptedState>();
	TSharedPtr<FNghttp2Transport> Transport;
	TSharedPtr<IGrpcClientStream> Stream;
	TSharedPtr<FGrpcTransportThread> Thread;

	explicit FScriptedConnection(bool bResolvedAtStart = true)
	{
		Shared->bResolved.store(bResolvedAtStart);
		FGrpcConnectionPolicy Policy;
		Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
		Transport = FNghttp2Transport::Create(Policy);
		TSharedRef<FScriptedState> LocalShared = Shared;
		Transport->SetByteTransportFactory([LocalShared](const FString&, uint16, const FString&) -> TSharedRef<IGrpcByteTransport>
		{
			return MakeShared<FScriptedByteTransport>(LocalShared);
		});
		if (Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread)
		{
			Thread = FGrpcTransportThread::Acquire(); // the singleton the transport runs on
		}
	}

	bool IsReadinessMode() const { return Thread.IsValid() && Thread->UsesReadinessWait(); }

	// Opens a stream that stays open and idle (the client never half-closes, the "server" never answers).
	void StartIdleStream()
	{
		Stream = Transport->StartStream(TEXT("readiness.test"), TEXT("https"), TEXT("/grpc.test.v1.EchoService/BidiEcho"), FGrpcMetadata());
	}

	// Connects, then completes the HTTP/2 SETTINGS exchange so the session is fully up.
	bool OpenIdleStream()
	{
		StartIdleStream();
		if (!WaitFor([this]() { return Shared->Writes.load() > 0; }))
		{
			return false; // preface, SETTINGS and HEADERS never written
		}
		const int32 Before = Shared->Writes.load();
		Shared->Push(ServerSettingsFrame());
		Shared->CallWake();
		return WaitFor([this, Before]() { return Shared->Writes.load() > Before; }); // SETTINGS ACK
	}

	uint64 Iterations() const { return Thread->GetLoopIterationsForTesting(); }
};

// True where the transport thread must use the socket readiness wait: the platform has poll() or select() and the
// socket subsystem supports the wait. Elsewhere (polling fallback) the readiness tests skip.
bool IsReadinessWaitExpected()
{
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	return FGrpcTransportThread::bPlatformHasSocketWait && Subsystem != nullptr && Subsystem->IsSocketWaitSupported();
}

// bHasThread: the test got a transport thread (false when this process forces GameThread mode or has no
// multithreading). Where the readiness wait is expected the thread must use it (REQUIRE); otherwise the test skips.
#define READINESS_REQUIRE_MODE(bHasThread, bReadiness) \
	if (!(bHasThread)) { SKIP("TransportThread mode unavailable in this process"); } \
	if (!IsReadinessWaitExpected()) { SKIP("Socket readiness wait unavailable on this platform (polling fallback)"); } \
	REQUIRE(bReadiness)
}

TEST_CASE("Readiness::An idle open stream wakes the transport thread about once per second",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FScriptedConnection Conn;
	READINESS_REQUIRE_MODE(Conn.Thread.IsValid(), Conn.IsReadinessMode());
	REQUIRE(Conn.OpenIdleStream());

	FPlatformProcess::Sleep(0.2f);
	const uint64 Before = Conn.Iterations();
	FPlatformProcess::Sleep(2.0f);
	const uint64 Iterations = Conn.Iterations() - Before;
	UE_LOGF(LogTemp, Display, "Readiness idle stream: %llu loop iterations in 2 s", (unsigned long long)Iterations);
	INFO("Loop iterations in 2 s with one idle open stream: " << Iterations);
	// The safety net (1 s) gives about 2; the polling fallback gives 40 (50 ms idle interval) to 2000 (1 ms; 129 were
	// measured on Win64). 10 leaves room for a few incidental wakes on a slow device and is still 4x below polling.
	CHECK(Iterations <= 10);
}

TEST_CASE("Readiness::A posted command runs promptly (median within 20 ms) while the loop sleeps",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	FPlatformProcess::Sleep(0.1f);

	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 20; ++Sample)
	{
		std::atomic<double> RanAt{0.0};
		const double PostedAt = FPlatformTime::Seconds();
		Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
		REQUIRE(WaitFor([&RanAt]() { return RanAt.load() > 0.0; }, 2.0));
		Latencies.Add(RanAt.load() - PostedAt);
		FPlatformProcess::Sleep(0.01f); // let it fall asleep again
	}
	UE_LOGF(LogTemp, Display, "Readiness post latency: median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	INFO("Post latency median " << Median(Latencies) * 1000.0 << " ms, max " << MaxOf(Latencies) * 1000.0 << " ms");
	CHECK(Median(Latencies) < GMaxMedianWakeLatencySeconds);
}

TEST_CASE("Readiness::Data on a socketless transport wakes the loop promptly (median within 20 ms)",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FScriptedConnection Conn;
	READINESS_REQUIRE_MODE(Conn.Thread.IsValid(), Conn.IsReadinessMode());
	REQUIRE(Conn.OpenIdleStream());

	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 10; ++Sample)
	{
		FPlatformProcess::Sleep(0.02f); // let it fall asleep
		const int32 Before = Conn.Shared->Writes.load();
		const double PushedAt = FPlatformTime::Seconds();
		Conn.Shared->Push(PingFrame(uint8(Sample)));
		Conn.Shared->CallWake();
		REQUIRE(WaitFor([&]() { return Conn.Shared->Writes.load() > Before; }, 2.0)); // the PING ACK
		Latencies.Add(Conn.Shared->LastWriteSeconds.load() - PushedAt);
	}
	UE_LOGF(LogTemp, Display, "Readiness socketless data -> PING ACK: median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	INFO("Inbound data -> PING ACK median " << Median(Latencies) * 1000.0 << " ms, max " << MaxOf(Latencies) * 1000.0 << " ms");
	CHECK(Median(Latencies) < GMaxMedianWakeLatencySeconds);
}

TEST_CASE("Readiness::The in-memory harness pipe wakes the client and reports unread bytes as ready",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	TSharedRef<FInMemoryBytePipe> Pipe = MakeShared<FInMemoryBytePipe>();
	TSharedRef<FTestGrpcServer> Server = FTestGrpcServer::Create(Pipe);
	FInMemoryByteTransport Transport(Pipe, Server);
	std::atomic<int32> Wakes{0};
	Transport.SetWakeCallback([&Wakes]() { ++Wakes; });

	Transport.Connect(TEXT("h"), 1, TEXT("h"));
	CHECK(Transport.GetSocketInterest().bReadyNow); // Connected on the next Tick, no event needed
	Transport.Tick(); // the server pump writes its SETTINGS to the pipe and wakes the client
	REQUIRE(Transport.GetState() == EGrpcByteConnState::Connected);
	CHECK(Wakes.load() >= 1);
	CHECK(Transport.GetSocketInterest().Socket == nullptr);
	CHECK(Transport.GetSocketInterest().bReadyNow); // unread server bytes
	uint8 Buffer[1024];
	while (Transport.Read(MakeArrayView(Buffer, UE_ARRAY_COUNT(Buffer))).IsOk())
	{
	}
	CHECK_FALSE(Transport.GetSocketInterest().bReadyNow);

	const int32 BeforeGoaway = Wakes.load();
	Server->SendGoaway(); // e.g. from the game thread: the client pump must run to flush it
	CHECK(Wakes.load() > BeforeGoaway);
	Transport.SetWakeCallback(TFunction<void()>()); // Wakes is about to go out of scope
}

TEST_CASE("Readiness::Buffered plaintext (bReadyNow) is consumed without waiting for a socket event",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FScriptedConnection Conn;
	READINESS_REQUIRE_MODE(Conn.Thread.IsValid(), Conn.IsReadinessMode());
	REQUIRE(Conn.OpenIdleStream());
	// From now on each pump reads at most one chunk; the rest stays "buffered in OpenSSL" with no socket event.
	Conn.Shared->bOneChunkPerPump.store(true);

	// Control: without bReadyNow the loop sleeps after the first chunk (until the 1 s safety net). Proves the test
	// would catch the stall.
	Conn.Shared->bReportBuffered.store(false);
	FPlatformProcess::Sleep(0.05f);
	int32 Before = Conn.Shared->Writes.load();
	for (int32 Index = 0; Index < 5; ++Index)
	{
		Conn.Shared->Push(PingFrame(uint8(Index)));
	}
	Conn.Shared->CallWake(); // the one socket event that delivered all records
	FPlatformProcess::Sleep(0.3f);
	const int32 ControlAcks = Conn.Shared->Writes.load() - Before;
	UE_LOGF(LogTemp, Display, "Readiness buffered control: %d PING ACKs within 300 ms without bReadyNow", ControlAcks);
	INFO("PING ACKs within 300 ms without bReadyNow: " << ControlAcks);
	CHECK(ControlAcks <= 2);
	Conn.Shared->bReportBuffered.store(true);
	Conn.Shared->CallWake();
	REQUIRE(WaitFor([&]() { return Conn.Shared->NumBuffered() == 0 && Conn.Shared->Writes.load() >= Before + 5; }, 3.0));

	// With bReadyNow: 20 buffered records drain back to back after one wake.
	FPlatformProcess::Sleep(0.05f);
	Before = Conn.Shared->Writes.load();
	for (int32 Index = 0; Index < 20; ++Index)
	{
		Conn.Shared->Push(PingFrame(uint8(100 + Index)));
	}
	const double Start = FPlatformTime::Seconds();
	Conn.Shared->CallWake();
	REQUIRE(WaitFor([&]() { return Conn.Shared->Writes.load() >= Before + 20; }, 3.0));
	const double Elapsed = FPlatformTime::Seconds() - Start;
	UE_LOGF(LogTemp, Display, "Readiness buffered: 20 records consumed in %.3f ms", Elapsed * 1000.0);
	INFO("20 buffered records consumed in " << Elapsed * 1000.0 << " ms");
	// A record left buffered without bReadyNow waits for the safety net (1 s each; the control above shows it).
	CHECK(Elapsed < GMaxEventLatencySeconds);
}

TEST_CASE("Readiness::Async DNS completion on a worker wakes the loop",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FScriptedConnection Conn(/*bResolvedAtStart*/ false);
	READINESS_REQUIRE_MODE(Conn.Thread.IsValid(), Conn.IsReadinessMode());
	Conn.StartIdleStream(); // connection created, "resolving": no socket, nothing ready
	FPlatformProcess::Sleep(0.2f);
	REQUIRE(Conn.Shared->ConnectedSeconds.load() == 0.0);

	std::atomic<double> ResolvedAt{0.0};
	TSharedRef<FScriptedState> Shared = Conn.Shared;
	TFuture<void> Worker = UE::Grpc::TestThreads::RunOnTestThread([Shared, &ResolvedAt]()
	{
		ResolvedAt.store(FPlatformTime::Seconds());
		Shared->bResolved.store(true);
		Shared->CallWake(); // what FSocketByteTransport's GetAddressInfoAsync callback does
	});
	Worker.Wait();
	REQUIRE(WaitFor([&]() { return Conn.Shared->ConnectedSeconds.load() > 0.0; }, 3.0));
	const double Latency = Conn.Shared->ConnectedSeconds.load() - ResolvedAt.load();
	UE_LOGF(LogTemp, Display, "Readiness DNS completion -> connect step: %.3f ms", Latency * 1000.0);
	INFO("DNS completion -> connect step " << Latency * 1000.0 << " ms");
	CHECK(Latency < GMaxEventLatencySeconds); // the safety net would be at least 0.8 s here
}

TEST_CASE("Readiness::Socket byte transport wakes on DNS completion and reports its socket interest",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(Subsystem != nullptr);
	FSocket* Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcReadinessDnsTest"), false);
	REQUIRE(Listener != nullptr);
	ON_SCOPE_EXIT { Listener->Close(); Subsystem->DestroySocket(Listener); };
	TSharedRef<FInternetAddr> BindAddress = Subsystem->CreateInternetAddr();
	BindAddress->SetIp(0x7f000001);
	BindAddress->SetPort(0);
	REQUIRE(Listener->Bind(*BindAddress));
	REQUIRE(Listener->Listen(1));

	FGrpcConnectionPolicy Policy;
	Policy.bUsePlaintext = true;
	TSharedRef<IGrpcByteTransport> Transport = FSocketByteTransport::Create(TEXT("127.0.0.1"), uint16(Listener->GetPortNo()), TEXT("127.0.0.1"), Policy);
	TSharedRef<std::atomic<int32>> Wakes = MakeShared<std::atomic<int32>>(0);
	Transport->SetWakeCallback([Wakes]() { ++(*Wakes); });
	CHECK(Transport->GetSocketInterest().Socket == nullptr);
	Transport->Connect(TEXT("127.0.0.1"), uint16(Listener->GetPortNo()), TEXT("127.0.0.1"));
	REQUIRE(WaitFor([&]() { return Wakes->load() > 0; }));
	{
		const FGrpcSocketInterest Interest = Transport->GetSocketInterest();
		CHECK(Interest.Socket == nullptr); // still resolving from the connection's point of view
		CHECK(Interest.bReadyNow);         // the result is in: the next Tick creates the socket
	}
	Transport->Tick();
	if (Transport->GetState() == EGrpcByteConnState::Connecting)
	{
		const FGrpcSocketInterest Interest = Transport->GetSocketInterest();
		CHECK(Interest.Socket != nullptr);
		CHECK(Interest.bWantWrite); // connect completion
		CHECK_FALSE(Interest.bReadyNow);
	}
	REQUIRE(WaitFor([&]() { Transport->Tick(); return Transport->GetState() == EGrpcByteConnState::Connected; }));
	{
		const FGrpcSocketInterest Interest = Transport->GetSocketInterest();
		CHECK(Interest.Socket != nullptr);
		CHECK(Interest.bWantRead);
		CHECK_FALSE(Interest.bWantWrite); // nothing blocked: no write interest (it would busy-loop)
		CHECK_FALSE(Interest.bReadyNow);
	}
	Transport->Close();
	CHECK(Transport->GetSocketInterest().Socket == nullptr);
}

TEST_CASE("Readiness::10000 posts from 4 threads all run, wakes coalesce and the wake socket ends drained",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	constexpr int32 NumProducers = 4;
	constexpr int32 PerProducer = 2500;
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);
	const uint64 SendsBefore = Wake->GetSendCountForTesting();

	std::atomic<int32> Ran{0};
	TArray<TFuture<void>> Producers;
	for (int32 Producer = 0; Producer < NumProducers; ++Producer)
	{
		Producers.Add(UE::Grpc::TestThreads::RunOnTestThread([&Thread, &Ran]()
		{
			for (int32 Index = 0; Index < PerProducer; ++Index)
			{
				Thread->Post([&Ran]() { ++Ran; });
			}
		}));
	}
	for (TFuture<void>& Future : Producers)
	{
		Future.Wait();
	}
	REQUIRE(WaitFor([&]() { return Ran.load() == NumProducers * PerProducer; }));
	const uint64 Sends = Wake->GetSendCountForTesting() - SendsBefore;
	UE_LOGF(LogTemp, Display, "Readiness coalescing: %llu wake datagrams for %d posts", (unsigned long long)Sends, NumProducers * PerProducer);
	INFO("Wake datagrams sent for " << NumProducers * PerProducer << " posts: " << Sends);
	// Coalescing: a datagram is sent only when none is pending, so producers racing ahead of the loop share one.
	// Without coalescing Sends == 10000. Half is a loose bound: an Enqueue is far cheaper than a datagram send, so
	// producers outrun the loop and most posts find a wake already pending.
	CHECK(Sends < uint64(NumProducers * PerProducer) / 2);

	// Drained: no wake left flagged, and no leftover datagram (one would make every wait return at once).
	FPlatformProcess::Sleep(0.1f);
	CHECK_FALSE(Wake->IsWakePendingForTesting());
	const uint64 Before = Thread->GetLoopIterationsForTesting();
	FPlatformProcess::Sleep(0.3f);
	const uint64 IdleIterations = Thread->GetLoopIterationsForTesting() - Before;
	UE_LOGF(LogTemp, Display, "Readiness coalescing: %llu loop iterations in 300 ms after the burst", (unsigned long long)IdleIterations);
	// Drained: 0-1 (safety net). A leftover datagram spins (thousands); 3 allows a late straggler pass on a slow device.
	CHECK(IdleIterations <= 3);
}

TEST_CASE("Readiness::A command and a timer posted from a pump on the transport thread run without the safety net",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FPlatformProcess::Sleep(0.05f);

	std::atomic<double> PostedAt{0.0};
	std::atomic<double> CommandRanAt{0.0};
	std::atomic<double> TimerRanAt{0.0};
	std::atomic<bool> bOnThread{false};
	// The pump has no interest: it runs once (when added) and removes itself. The command and the 0-delay timer
	// it adds are enqueued on the loop thread, so no wake datagram is sent; the loop must still see them.
	Thread->Post([&]()
	{
		Thread->AddPump([&](double)
		{
			bOnThread = Thread->IsCurrent();
			PostedAt.store(FPlatformTime::Seconds());
			Thread->Post([&]() { CommandRanAt.store(FPlatformTime::Seconds()); });
			Thread->AddTimer(0.0, [&]() { TimerRanAt.store(FPlatformTime::Seconds()); });
			return false;
		});
	});
	REQUIRE(WaitFor([&]() { return CommandRanAt.load() > 0.0 && TimerRanAt.load() > 0.0; }, 3.0));
	CHECK(bOnThread.load());
	UE_LOGF(LogTemp, Display, "Readiness on-thread post: command latency %.3f ms, timer latency %.3f ms",
		(CommandRanAt.load() - PostedAt.load()) * 1000.0, (TimerRanAt.load() - PostedAt.load()) * 1000.0);
	INFO("Command latency " << (CommandRanAt.load() - PostedAt.load()) * 1000.0 << " ms, timer latency "
		<< (TimerRanAt.load() - PostedAt.load()) * 1000.0 << " ms");
	CHECK(CommandRanAt.load() - PostedAt.load() < GMaxEventLatencySeconds); // the safety net would be up to 1 s
	CHECK(TimerRanAt.load() - PostedAt.load() < GMaxEventLatencySeconds);
}

namespace
{
// Re-arms itself every few milliseconds until Stop is set. Holds the thread weakly so it cannot keep it alive.
void ArmTickTimer(const TWeakPtr<FGrpcTransportThread>& WeakThread, const TSharedRef<std::atomic<int32>>& Count, const TSharedRef<std::atomic<bool>>& bStop, double Period)
{
	if (TSharedPtr<FGrpcTransportThread> Pinned = WeakThread.Pin())
	{
		Pinned->AddTimer(Period, [WeakThread, Count, bStop, Period]()
		{
			Count->fetch_add(1);
			if (!bStop->load())
			{
				ArmTickTimer(WeakThread, Count, bStop, Period);
			}
		});
	}
}
}

TEST_CASE("Readiness::Short timer waits that end early are not treated as wake socket errors",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);

	const TSharedRef<std::atomic<int32>> Count = MakeShared<std::atomic<int32>>(0);
	const TSharedRef<std::atomic<bool>> bStop = MakeShared<std::atomic<bool>>(false);
	ArmTickTimer(Thread, Count, bStop, 0.004);
	FPlatformProcess::Sleep(1.0f);
	bStop->store(true);
	const int32 Ticks = Count->load();
	UE_LOGF(LogTemp, Display, "Readiness short timers: %d ticks in 1 s, %d wake socket reopens", Ticks, Wake->GetReopenCountForTesting());
	CHECK(Ticks >= 50);
	CHECK(Wake->GetReopenCountForTesting() == 0);
	CHECK(Thread->UsesReadinessWait());
	FPlatformProcess::Sleep(0.05f); // let the last timer run before the captured state goes away
}

TEST_CASE("Readiness::A lost wake datagram delays a command by at most the safety net",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);

	Wake->SetFailSendsForTesting(true);
	ON_SCOPE_EXIT { Wake->SetFailSendsForTesting(false); };
	std::atomic<double> RanAt{0.0};
	const double PostedAt = FPlatformTime::Seconds();
	Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
	REQUIRE(WaitFor([&]() { return RanAt.load() > 0.0; }, 3.0));
	UE_LOGF(LogTemp, Display, "Readiness lost wake: command ran after %.3f ms", (RanAt.load() - PostedAt) * 1000.0);
	INFO("Command with a lost wake ran after " << (RanAt.load() - PostedAt) * 1000.0 << " ms");
	CHECK(RanAt.load() - PostedAt <= FGrpcTransportThread::ReadinessSafetyNetSeconds + GMaxEventLatencySeconds);

	// The failed send cleared the pending flag: the next notification sends again.
	Wake->SetFailSendsForTesting(false);
	FPlatformProcess::Sleep(0.05f);
	std::atomic<double> RanAgainAt{0.0};
	const double PostedAgainAt = FPlatformTime::Seconds();
	Thread->Post([&RanAgainAt]() { RanAgainAt.store(FPlatformTime::Seconds()); });
	REQUIRE(WaitFor([&]() { return RanAgainAt.load() > 0.0; }, 3.0));
	UE_LOGF(LogTemp, Display, "Readiness lost wake: next command after sends resumed ran after %.3f ms", (RanAgainAt.load() - PostedAgainAt) * 1000.0);
	CHECK(RanAgainAt.load() - PostedAgainAt < GMaxEventLatencySeconds); // a still-lost wake would take ~1 s
}

TEST_CASE("Readiness::A wake datagram lost after it was sent delays one command at most, later commands run promptly",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);

	// The datagram of this Post is "sent" but never arrives: the pending flag stays set (unlike a failed send).
	Wake->SetLoseSendsForTesting(true);
	ON_SCOPE_EXIT { Wake->SetLoseSendsForTesting(false); };
	std::atomic<double> RanAt{0.0};
	const double PostedAt = FPlatformTime::Seconds();
	Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
	Wake->SetLoseSendsForTesting(false); // only that one datagram is lost
	REQUIRE(WaitFor([&]() { return RanAt.load() > 0.0; }, 3.0));
	UE_LOGF(LogTemp, Display, "Readiness lost datagram: command ran after %.3f ms", (RanAt.load() - PostedAt) * 1000.0);
	CHECK(RanAt.load() - PostedAt <= FGrpcTransportThread::ReadinessSafetyNetSeconds + GMaxEventLatencySeconds);

	// The wait that ended without the datagram cleared the stale flag: every later Post sends and wakes the loop at
	// once. A flag left set would make each of them wait for the safety net (about 0.8 s after the 0.2 s sleep).
	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 5; ++Sample)
	{
		FPlatformProcess::Sleep(0.2f); // the loop falls asleep in a long wait
		std::atomic<double> SampleRanAt{0.0};
		const double SamplePostedAt = FPlatformTime::Seconds();
		Thread->Post([&SampleRanAt]() { SampleRanAt.store(FPlatformTime::Seconds()); });
		REQUIRE(WaitFor([&]() { return SampleRanAt.load() > 0.0; }, 3.0));
		Latencies.Add(SampleRanAt.load() - SamplePostedAt);
	}
	UE_LOGF(LogTemp, Display, "Readiness lost datagram: later posts median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	INFO("Later post latency median " << Median(Latencies) * 1000.0 << " ms, max " << MaxOf(Latencies) * 1000.0 << " ms");
	CHECK(MaxOf(Latencies) < GMaxEventLatencySeconds);
	CHECK(Median(Latencies) < GMaxMedianWakeLatencySeconds);
}

TEST_CASE("Readiness::A wake socket in error is recreated without spinning and the loop keeps waking promptly",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);

	// Every wait now returns at once with Error on the wake socket, as poll() does for a socket in error.
	const uint64 BeforeError = Thread->GetLoopIterationsForTesting();
	Wake->SetSimulatedErrorForTesting(FGrpcWakeSocket::ESimulatedError::UntilReopen);
	ON_SCOPE_EXIT { Wake->SetSimulatedErrorForTesting(FGrpcWakeSocket::ESimulatedError::None); };
	Thread->Wake(); // end the current wait
	REQUIRE(WaitFor([&]() { return Wake->GetReopenCountForTesting() >= 1; }, 3.0));
	const uint64 ErrorIterations = Thread->GetLoopIterationsForTesting() - BeforeError;
	CHECK(Thread->UsesReadinessWait());
	CHECK(Wake->GetSimulatedErrorForTesting() == FGrpcWakeSocket::ESimulatedError::None);

	FPlatformProcess::Sleep(0.1f);
	const uint64 Before = Thread->GetLoopIterationsForTesting();
	FPlatformProcess::Sleep(0.5f);
	const uint64 IdleIterations = Thread->GetLoopIterationsForTesting() - Before;
	UE_LOGF(LogTemp, Display, "Readiness wake socket error: %llu iterations until recreated, %llu in 500 ms after",
		(unsigned long long)ErrorIterations, (unsigned long long)IdleIterations);
	// Recreated after MaxConsecutiveWakeErrors passes (plus a pass or two around it); a socket in error that is never
	// handled spins (thousands of passes per second).
	CHECK(ErrorIterations <= uint64(FGrpcTransportThread::MaxConsecutiveWakeErrors + 3));
	CHECK(IdleIterations <= 3); // safety net: 0-1

	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 10; ++Sample)
	{
		std::atomic<double> RanAt{0.0};
		const double PostedAt = FPlatformTime::Seconds();
		Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
		REQUIRE(WaitFor([&]() { return RanAt.load() > 0.0; }, 3.0));
		Latencies.Add(RanAt.load() - PostedAt);
		FPlatformProcess::Sleep(0.01f);
	}
	UE_LOGF(LogTemp, Display, "Readiness wake socket error: posts on the recreated socket median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	CHECK(Median(Latencies) < GMaxMedianWakeLatencySeconds);
	CHECK(MaxOf(Latencies) < GMaxEventLatencySeconds);
}

TEST_CASE("Readiness::A wake socket that cannot be recreated switches the thread to the polling loop",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	// The thread is created here and stopped at the end (it stays on the polling loop for the rest of its life).
	REQUIRE(FGrpcTransportThread::WaitForAllInstancesStopped(10.0));
	std::atomic<bool> bFired{false};
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FGrpcWakeSocket* Wake = Thread->GetWakeSocketForTesting();
	REQUIRE(Wake != nullptr);
	FPlatformProcess::Sleep(0.05f);

	Wake->SetSimulatedErrorForTesting(FGrpcWakeSocket::ESimulatedError::Persistent); // Reopen fails too
	ON_SCOPE_EXIT { Wake->SetSimulatedErrorForTesting(FGrpcWakeSocket::ESimulatedError::None); };
	Thread->Wake();
	REQUIRE(WaitFor([&]() { return !Thread->UsesReadinessWait(); }, 3.0));
	CHECK(Wake->GetReopenCountForTesting() == 0);

	FPlatformProcess::Sleep(0.1f);
	const uint64 Before = Thread->GetLoopIterationsForTesting();
	FPlatformProcess::Sleep(0.5f);
	const uint64 IdleIterations = Thread->GetLoopIterationsForTesting() - Before;
	UE_LOGF(LogTemp, Display, "Readiness wake socket failed: %llu iterations in 500 ms on the polling loop", (unsigned long long)IdleIterations);
	// Polling loop idle interval 50 ms: about 10. A spin would be thousands.
	CHECK(IdleIterations <= 25);

	// Wake() now triggers the polling loop's event: posts still run promptly, timers still fire.
	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 5; ++Sample)
	{
		FPlatformProcess::Sleep(0.06f); // past one idle interval
		std::atomic<double> RanAt{0.0};
		const double PostedAt = FPlatformTime::Seconds();
		Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
		REQUIRE(WaitFor([&]() { return RanAt.load() > 0.0; }, 3.0));
		Latencies.Add(RanAt.load() - PostedAt);
	}
	UE_LOGF(LogTemp, Display, "Readiness wake socket failed: posts on the polling loop median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	CHECK(MaxOf(Latencies) < GMaxEventLatencySeconds);
	Thread->AddTimer(0.02, [&bFired]() { bFired = true; });
	CHECK(WaitFor([&]() { return bFired.load(); }, 2.0));
}

TEST_CASE("Readiness::Forced polling fallback still runs commands, pumps, timers and an RPC",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	REQUIRE(FGrpcTransportThread::WaitForAllInstancesStopped(10.0)); // the seam applies to new instances
	FGrpcTransportThread::SetForcePollingForTesting(true);
	ON_SCOPE_EXIT { FGrpcTransportThread::SetForcePollingForTesting(false); };

	{
		// Declared before the thread: closures referencing them can run until the thread has stopped.
		std::atomic<bool> bRan{false};
		std::atomic<int32> Calls{0};
		std::atomic<bool> bStop{false};
		std::atomic<bool> bSynced{false};
		std::atomic<bool> bFired{false};
		FTransportThreadStopCheck StopCheck;
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		CHECK_FALSE(Thread->UsesReadinessWait());
		CHECK(Thread->GetWakeSocketForTesting() == nullptr);

		Thread->Post([&bRan]() { bRan = true; });
		CHECK(WaitFor([&]() { return bRan.load(); }));

		// No interest, no MarkActive: the idle polling interval (50 ms) still runs the pump repeatedly.
		Thread->Post([&]() { Thread->AddPump([&](double) { ++Calls; return !bStop.load(); }); });
		CHECK(WaitFor([&]() { return Calls.load() >= 5; }, 2.0));
		bStop = true;
		Thread->Post([&bSynced]() { bSynced = true; });
		REQUIRE(WaitFor([&]() { return bSynced.load(); }));
		FPlatformProcess::Sleep(0.1f); // the pump saw bStop and removed itself

		Thread->AddTimer(0.02, [&bFired]() { bFired = true; });
		CHECK(WaitFor([&]() { return bFired.load(); }, 2.0));
	}

	FGrpcConnectionPolicy Policy;
	Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
	FNghttp2Harness Harness(Policy);
	if (!Harness.IsTransportThreadMode())
	{
		SKIP("TransportThread mode unavailable in this process; the RPC part needs it");
	}
	{
		TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
		REQUIRE(Thread.IsValid());
		CHECK_FALSE(Thread->UsesReadinessWait());
	}
	Harness.SetHandler(TEXT("/grpc.test.v1.EchoService/Echo"),
		[](const FString&, const FGrpcMetadata&, const TArray<TArray<uint8>>& RequestMessages, FServerResponder& Responder)
		{
			FEchoRequest Req;
			FEchoResponse Resp;
			if (RequestMessages.Num() == 1 && ParseUnframed(RequestMessages[0], Req))
			{
				Resp.Message = Req.Message;
			}
			Responder.PushMessage(Frame(Resp));
			Responder.Finish((int32)EGrpcStatus::Ok);
		});
	FEchoServiceStub Stub(Harness.GetChannel());
	FEchoRequest Request;
	Request.Message = TEXT("polling");
	TFuture<FGrpcResult<FEchoResponse>> Future = Stub.Echo(Request);
	REQUIRE(PumpUntilReady(Future));
	REQUIRE(Future.Get().IsOk());
	CHECK(Future.Get().GetResponse().Message == TEXT("polling"));
}

TEST_CASE("Readiness::The polling loop at 5 ms runs about 200 passes per second on an open stream and Post still wakes it at once",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	REQUIRE(FGrpcTransportThread::WaitForAllInstancesStopped(10.0)); // the seam applies to new instances
	IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Grpc.TransportThread.PollIntervalMs"));
	REQUIRE(CVar != nullptr);
	const float OldInterval = CVar->GetFloat();
	CVar->Set(5.0f, ECVF_SetByCode);
	FGrpcTransportThread::SetForcePollingForTesting(true);
	ON_SCOPE_EXIT
	{
		FGrpcTransportThread::SetForcePollingForTesting(false);
		CVar->Set(OldInterval, ECVF_SetByCode);
	};

	FScriptedConnection Conn;
	if (!Conn.Thread.IsValid())
	{
		SKIP("TransportThread mode unavailable in this process");
	}
	REQUIRE_FALSE(Conn.IsReadinessMode());
	REQUIRE(Conn.OpenIdleStream());
	FPlatformProcess::Sleep(0.2f);

	const uint64 Before = Conn.Iterations();
	const double Start = FPlatformTime::Seconds();
	FPlatformProcess::Sleep(1.0f);
	const double Elapsed = FPlatformTime::Seconds() - Start;
	const double PassesPerSecond = double(Conn.Iterations() - Before) / Elapsed;
	UE_LOGF(LogTemp, Display, "Polling loop at 5 ms with an open idle stream: %.0f passes/s", PassesPerSecond);
	// 5 ms: about 200/s (about 65/s where the OS timer rounds waits up to 15.6 ms, as on Windows). A 1 ms loop would
	// be about 1000/s; the idle 50 ms interval about 20/s.
	CHECK(PassesPerSecond >= 35.0);
	CHECK(PassesPerSecond <= 260.0);

	// A cross-thread Post wakes the loop through its event: it does not wait for the poll interval.
	TArray<double> Latencies;
	for (int32 Sample = 0; Sample < 20; ++Sample)
	{
		FPlatformProcess::Sleep(0.013f); // land at a random point in a poll interval
		std::atomic<double> RanAt{0.0};
		const double PostedAt = FPlatformTime::Seconds();
		Conn.Thread->Post([&RanAt]() { RanAt.store(FPlatformTime::Seconds()); });
		REQUIRE(WaitFor([&]() { return RanAt.load() > 0.0; }, 3.0));
		Latencies.Add(RanAt.load() - PostedAt);
	}
	UE_LOGF(LogTemp, Display, "Polling loop at 5 ms: post latency median %.3f ms, max %.3f ms", Median(Latencies) * 1000.0, MaxOf(Latencies) * 1000.0);
	CHECK(Median(Latencies) <= 0.005); // not more than one poll interval
	CHECK(MaxOf(Latencies) < GMaxEventLatencySeconds);
}

TEST_CASE("Readiness::The readiness wait is used only where the platform has poll() or select()",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	// The compile-time platform check wins over IsSocketWaitSupported(), which is true on platforms without poll()/select() although its
	// QuerySocketStateMany is a Fatal error (no poll() or select()).
	CHECK(FGrpcTransportThread::GetReadinessUnavailableReason(false, true) != nullptr);
	CHECK(FGrpcTransportThread::GetReadinessUnavailableReason(false, false) != nullptr);
	CHECK(FGrpcTransportThread::GetReadinessUnavailableReason(true, false) != nullptr);
	CHECK(FGrpcTransportThread::GetReadinessUnavailableReason(true, true) == nullptr);

	// This build: without the readiness wait an instance has no wake socket and polls, the state the forced-polling
	// seam produces (covered end to end by "Forced polling fallback still runs commands, pumps, timers and an RPC").
	FTransportThreadStopCheck StopCheck;
	TSharedPtr<FGrpcTransportThread> Thread = FGrpcTransportThread::Acquire();
	REQUIRE(Thread.IsValid());
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	const bool bSubsystemWait = Subsystem != nullptr && Subsystem->IsSocketWaitSupported();
	UE_LOGF(LogTemp, Display, "Readiness platform: poll/select %d, IsSocketWaitSupported %d, readiness wait in use %d",
		int32(FGrpcTransportThread::bPlatformHasSocketWait), int32(bSubsystemWait), int32(Thread->UsesReadinessWait()));
	if (!FGrpcTransportThread::bPlatformHasSocketWait || !bSubsystemWait)
	{
		CHECK_FALSE(Thread->UsesReadinessWait());
		CHECK(Thread->GetWakeSocketForTesting() == nullptr);
	}
	else
	{
		CHECK(Thread->UsesReadinessWait()); // supported: the readiness wait must be in use, not the polling fallback
	}
	CHECK(Thread->UsesReadinessWait() == (Thread->GetWakeSocketForTesting() != nullptr));
}

TEST_CASE("Readiness::Real plaintext socket: server bytes wake the loop and an idle connection does not poll",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(Subsystem != nullptr);
	FSocket* Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcReadinessListener"), false);
	REQUIRE(Listener != nullptr);
	ON_SCOPE_EXIT { Listener->Close(); Subsystem->DestroySocket(Listener); };
	TSharedRef<FInternetAddr> BindAddress = Subsystem->CreateInternetAddr();
	BindAddress->SetIp(0x7f000001);
	BindAddress->SetPort(0);
	REQUIRE(Listener->Bind(*BindAddress));
	REQUIRE(Listener->Listen(1));

	FGrpcConnectionPolicy Policy;
	Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
	Policy.bUsePlaintext = true;
	TSharedPtr<FNghttp2Transport> Transport = FNghttp2Transport::Create(Policy);
	TSharedPtr<FGrpcTransportThread> Thread;
	if (Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread)
	{
		Thread = FGrpcTransportThread::Acquire();
	}
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());

	const FString Authority = FString::Printf(TEXT("127.0.0.1:%d"), Listener->GetPortNo());
	TSharedPtr<IGrpcClientStream> Stream = Transport->StartStream(Authority, TEXT("http"), TEXT("/grpc.test.v1.EchoService/BidiEcho"), FGrpcMetadata());

	bool bPending = false;
	REQUIRE(WaitFor([&]() { return Listener->WaitForPendingConnection(bPending, FTimespan::FromMilliseconds(10.0)) && bPending; }));
	FSocket* Server = Listener->Accept(TEXT("GrpcReadinessServer"));
	REQUIRE(Server != nullptr);
	ON_SCOPE_EXIT { Server->Close(); Subsystem->DestroySocket(Server); };
	REQUIRE(Server->SetNonBlocking(true));

	TArray<uint8> Received;
	auto ReadAvailable = [&]()
	{
		uint8 Buffer[4096];
		int32 Read = 0;
		while (Server->Recv(Buffer, sizeof(Buffer), Read, ESocketReceiveFlags::None) && Read > 0)
		{
			Received.Append(Buffer, Read);
		}
	};
	auto SendAll = [&](const TArray<uint8>& Bytes)
	{
		int32 Sent = 0;
		return Server->Send(Bytes.GetData(), Bytes.Num(), Sent) && Sent == Bytes.Num();
	};

	// The client preface proves the connect completed through write readiness.
	REQUIRE(WaitFor([&]() { ReadAvailable(); return Received.Num() >= 24; }));
	CHECK(FMemory::Memcmp(Received.GetData(), "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24) == 0);

	// Server SETTINGS -> client SETTINGS ACK: read readiness on the client socket wakes the loop.
	FPlatformProcess::Sleep(0.2f);
	Received.Reset();
	double Start = FPlatformTime::Seconds();
	REQUIRE(SendAll(ServerSettingsFrame()));
	REQUIRE(WaitFor([&]() { ReadAvailable(); return ContainsSequence(Received, GSettingsAck, UE_ARRAY_COUNT(GSettingsAck)); }, 3.0));
	const double SettingsLatency = FPlatformTime::Seconds() - Start;

	// Idle with one open stream: read interest only, so the loop sleeps (a write interest would spin).
	FPlatformProcess::Sleep(0.2f);
	const uint64 Before = Thread->GetLoopIterationsForTesting();
	FPlatformProcess::Sleep(1.5f);
	const uint64 IdleIterations = Thread->GetLoopIterationsForTesting() - Before;

	// A PING while idle is acknowledged promptly.
	Received.Reset();
	Start = FPlatformTime::Seconds();
	REQUIRE(SendAll(PingFrame(7)));
	REQUIRE(WaitFor([&]() { ReadAvailable(); return ContainsSequence(Received, GPingAckHeader, UE_ARRAY_COUNT(GPingAckHeader)); }, 3.0));
	const double PingLatency = FPlatformTime::Seconds() - Start;

	UE_LOGF(LogTemp, Display, "Readiness real socket: SETTINGS ACK %.3f ms, PING ACK %.3f ms, %llu idle iterations in 1.5 s",
		SettingsLatency * 1000.0, PingLatency * 1000.0, (unsigned long long)IdleIterations);
	INFO("SETTINGS ACK " << SettingsLatency * 1000.0 << " ms, PING ACK " << PingLatency * 1000.0 << " ms, idle iterations in 1.5 s " << IdleIterations);
	CHECK(SettingsLatency < GMaxEventLatencySeconds);
	CHECK(PingLatency < GMaxEventLatencySeconds);
	// The safety net gives 1-2; polling gives 30 (50 ms idle interval) or more (97 measured on Win64), and a writable
	// socket in the poll set spins. 8 tolerates incidental wakes on a slow device and is still ~4x below polling.
	CHECK(IdleIterations <= 8);

	Stream.Reset();
	Thread.Reset();
	Transport.Reset();
}

TEST_CASE("Readiness::TLS: the handshake starts right after the TCP connect, without waiting for a socket event",
	"[GrpcCoreNghttp2][TransportThread][Readiness][MustPass]")
{
	FTransportThreadStopCheck StopCheck;
	ISocketSubsystem* Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	REQUIRE(Subsystem != nullptr);
	FSocket* Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcReadinessTlsListener"), false);
	REQUIRE(Listener != nullptr);
	ON_SCOPE_EXIT { Listener->Close(); Subsystem->DestroySocket(Listener); };
	TSharedRef<FInternetAddr> BindAddress = Subsystem->CreateInternetAddr();
	BindAddress->SetIp(0x7f000001);
	BindAddress->SetPort(0);
	REQUIRE(Listener->Bind(*BindAddress));
	REQUIRE(Listener->Listen(4));
	const uint16 Port = uint16(Listener->GetPortNo());

	auto MakeTlsPolicy = []()
	{
		FGrpcConnectionPolicy Policy; // TLS
		Policy.TrustedCaCertificatesPem = GReadinessTestCaPem; // a trusted root on every platform (see the constant)
		return Policy;
	};

	auto AcceptOne = [&]() -> FSocket*
	{
		bool bPending = false;
		if (!WaitFor([&]() { return Listener->WaitForPendingConnection(bPending, FTimespan::FromMilliseconds(10.0)) && bPending; }))
		{
			return nullptr;
		}
		return Listener->Accept(TEXT("GrpcReadinessTlsServer"));
	};

	// (1) Interest computation. TickConnecting enters Handshaking without calling SSL_do_handshake, so the ClientHello
	// is not sent yet: no socket event will announce that work. The transport must report it as ready (or writable),
	// never as read-only (the peer waits for the ClientHello: the wait would last until the safety net).
	{
		const FGrpcConnectionPolicy Policy = MakeTlsPolicy();
		TSharedRef<IGrpcByteTransport> Transport = FSocketByteTransport::Create(TEXT("127.0.0.1"), Port, TEXT("127.0.0.1"), Policy);
		Transport->Connect(TEXT("127.0.0.1"), Port, TEXT("127.0.0.1"));
		REQUIRE(WaitFor([&]() { Transport->Tick(); return Transport->GetState() != EGrpcByteConnState::Connecting; }));
		UE_LOGF(LogTemp, Display, "Readiness TLS: state after the TCP connect %d (Handshaking is %d)",
			int32(Transport->GetState()), int32(EGrpcByteConnState::Handshaking));
		REQUIRE(Transport->GetState() == EGrpcByteConnState::Handshaking);
		const FGrpcSocketInterest NotStarted = Transport->GetSocketInterest();
		CHECK(NotStarted.Socket != nullptr);
		CHECK((NotStarted.bReadyNow || NotStarted.bWantWrite));

		Transport->Tick(); // SSL_do_handshake: ClientHello sent, now waiting for the ServerHello
		REQUIRE(Transport->GetState() == EGrpcByteConnState::Handshaking);
		const FGrpcSocketInterest Started = Transport->GetSocketInterest();
		CHECK(Started.bWantRead);
		CHECK_FALSE(Started.bWantWrite);
		CHECK_FALSE(Started.bReadyNow);
		Transport->Close();

		FSocket* Accepted = AcceptOne(); // the backlog entry of this connection
		if (Accepted != nullptr)
		{
			Accepted->Close();
			Subsystem->DestroySocket(Accepted);
		}
	}

	// (2) End to end on the transport thread: the ClientHello reaches the server within milliseconds of the stream
	// start (with a read-only interest it arrived only after the 1 s safety net).
	FGrpcConnectionPolicy Policy = MakeTlsPolicy();
	Policy.ThreadPolicy = EGrpcThreadPolicy::TransportThread;
	TSharedPtr<FNghttp2Transport> Transport = FNghttp2Transport::Create(Policy);
	TSharedPtr<FGrpcTransportThread> Thread;
	if (Transport->GetThreadPolicy() == EGrpcThreadPolicy::TransportThread)
	{
		Thread = FGrpcTransportThread::Acquire();
	}
	READINESS_REQUIRE_MODE(Thread.IsValid(), Thread->UsesReadinessWait());
	FPlatformProcess::Sleep(0.05f); // let the loop fall asleep

	const FString Authority = FString::Printf(TEXT("127.0.0.1:%d"), int32(Port));
	const double Start = FPlatformTime::Seconds();
	TSharedPtr<IGrpcClientStream> Stream = Transport->StartStream(Authority, TEXT("https"), TEXT("/grpc.test.v1.EchoService/BidiEcho"), FGrpcMetadata());
	FSocket* Server = AcceptOne();
	REQUIRE(Server != nullptr);
	ON_SCOPE_EXIT { Server->Close(); Subsystem->DestroySocket(Server); };
	REQUIRE(Server->SetNonBlocking(true));
	int32 Received = 0;
	REQUIRE(WaitFor([&]()
	{
		uint8 Buffer[4096];
		int32 Read = 0;
		while (Server->Recv(Buffer, sizeof(Buffer), Read, ESocketReceiveFlags::None) && Read > 0)
		{
			Received += Read;
		}
		return Received > 0;
	}, 3.0));
	const double Latency = FPlatformTime::Seconds() - Start;
	UE_LOGF(LogTemp, Display, "Readiness TLS: stream start -> ClientHello at the server %.3f ms", Latency * 1000.0);
	INFO("Stream start -> ClientHello at the server: " << Latency * 1000.0 << " ms");
	CHECK(Latency < GMaxEventLatencySeconds);

	Stream.Reset();
	Thread.Reset();
	Transport.Reset();
}
