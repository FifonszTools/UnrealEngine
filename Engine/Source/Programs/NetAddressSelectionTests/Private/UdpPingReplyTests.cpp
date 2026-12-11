// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Ticker.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Icmp.h"
#include "IPAddress.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
// SKIP expands to Catch::Detail::Unreachable, which catch_test_macros.hpp does not declare.
#include <catch2/internal/catch_unreachable.hpp>

namespace
{
	// A loopback echo responder of one family. Each request waits about 200 ms, as a loading server's frame would make it, and the reply carries
	// the delay actually taken, as a server's kernel timestamp would give it; without the subtraction the loopback round trip would read as
	// 200 ms. The delay is timed from after the read, so the gap between arrival and read stays in the measurement; the socket is waited on
	// rather than polled to keep that gap small. The delay is long so that a loaded workstation's scheduling stays well inside the margins below.
	struct FLoopbackResponder
	{
		static constexpr float DelaySeconds = 0.2f;

		ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
		FSocket* Socket = nullptr;
		int32 Port = 0;
		int32 Answered = 0;
		// When false, the responder reads and drops requests, so the ping runs to its timeout.
		bool bAnswer = true;

		~FLoopbackResponder()
		{
			if (Socket != nullptr)
			{
				SocketSubsystem->DestroySocket(Socket);
			}
		}

		// Returns false when this host cannot bind the family's loopback address.
		bool Bind(const FName Protocol, const TCHAR* LoopbackIp)
		{
			Socket = SocketSubsystem->CreateSocket(NAME_DGram, TEXT("EchoReplyTest"), Protocol);
			REQUIRE(Socket != nullptr);
			TSharedRef<FInternetAddr> BindAddr = SocketSubsystem->CreateInternetAddr(Protocol);
			bool bValid = false;
			BindAddr->SetIp(LoopbackIp, bValid);
			REQUIRE(bValid);
			BindAddr->SetPort(0);
			if (!Socket->Bind(*BindAddr))
			{
				return false;
			}
			REQUIRE(Socket->SetNonBlocking(true));
			TSharedRef<FInternetAddr> BoundAddr = SocketSubsystem->CreateInternetAddr();
			Socket->GetAddress(*BoundAddr);
			Port = BoundAddr->GetPort();
			return true;
		}

		// Answers requests and pumps the core ticker, which delivers the ping's results, until bComplete is set or 5 s pass.
		void ServeUntil(const bool& bComplete)
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			while (!bComplete && FPlatformTime::Seconds() < Deadline)
			{
				uint8 Request[64];
				int32 Read = 0;
				TSharedRef<FInternetAddr> From = SocketSubsystem->CreateInternetAddr();
				if (Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(5)) && Socket->RecvFrom(Request, sizeof(Request), Read, *From) && Read > 0)
				{
					const double DelayFrom = FPlatformTime::Seconds();
					FPlatformProcess::Sleep(DelaySeconds);
					const uint32 ServerDelayMicroseconds = static_cast<uint32>((FPlatformTime::Seconds() - DelayFrom) * 1000000.0);
					uint8 Reply[FUDPPing::EchoPacketSize];
					if (bAnswer && FUDPPing::MakeEchoReply(Request, Read, ServerDelayMicroseconds, Reply))
					{
						int32 Sent = 0;
						Socket->SendTo(Reply, sizeof(Reply), Sent, *From);
						++Answered;
					}
				}
				FTSTicker::GetCoreTicker().Tick(0.01f);
			}
		}
	};

	// What a ping reported. Shared with the ping's delegates: a ping that outlives a failed REQUIRE may still report.
	struct FPingState
	{
		TArray<FIcmpEchoResult> Results;
		EIcmpEchoManyStatus Status = EIcmpEchoManyStatus::Invalid;
		bool bComplete = false;
	};

	// Ticks the core ticker until the ping completes or five seconds pass.
	void TickUntilComplete(const FPingState& State)
	{
		const double Deadline = FPlatformTime::Seconds() + 5.0;
		while (!State.bComplete && FPlatformTime::Seconds() < Deadline)
		{
			FTSTicker::GetCoreTicker().Tick(0.01f);
			FPlatformProcess::Sleep(0.005f);
		}
	}

	// Pings the targets as one batch and returns once the batch completes or five seconds pass.
	TSharedRef<FPingState> PingTargets(const TArray<FIcmpTarget>& Targets)
	{
		TSharedRef<FPingState> State = MakeShared<FPingState>();
		FIcmpEchoManyResultDelegate OnResult;
		OnResult.BindLambda([State](FIcmpEchoManyResult Result) { State->Results.Add(Result.EchoResult); });
		FIcmpEchoManyCompleteDelegate OnComplete;
		OnComplete.BindLambda([State](FIcmpEchoManyCompleteResult Result) { State->Status = Result.Status; State->bComplete = true; });
		FUDPPing::UDPEchoMany(Targets, 0.25f, OnResult, OnComplete);
		TickUntilComplete(*State);
		return State;
	}

	// Pings the responder once, via FUDPPing::UDPEcho with the target as text or UDPEchoMany with one target; returns the ping's result.
	FIcmpEchoResult PingLoopback(FLoopbackResponder& Responder, const FName Protocol, const TCHAR* LoopbackIp, const bool bSingleTarget)
	{
		TSharedRef<FPingState> State = MakeShared<FPingState>();
		if (bSingleTarget)
		{
			const FString Target = Protocol == FNetworkProtocolTypes::IPv6 ? FString::Printf(TEXT("[%s]:%d"), LoopbackIp, Responder.Port) : FString::Printf(TEXT("%s:%d"), LoopbackIp, Responder.Port);
			FUDPPing::UDPEcho(Target, 2.0f, [State](FIcmpEchoResult Result) { State->Results.Add(Result); State->bComplete = true; });
		}
		else
		{
			FIcmpEchoManyResultDelegate OnResult;
			OnResult.BindLambda([State](FIcmpEchoManyResult Result) { State->Results.Add(Result.EchoResult); });
			FIcmpEchoManyCompleteDelegate OnComplete;
			OnComplete.BindLambda([State](FIcmpEchoManyCompleteResult) { State->bComplete = true; });
			FUDPPing::UDPEchoMany({ FIcmpTarget(LoopbackIp, Responder.Port) }, 2.0f, OnResult, OnComplete);
		}

		Responder.ServeUntil(State->bComplete);

		REQUIRE(State->bComplete);
		REQUIRE(State->Results.Num() == 1);
		return State->Results[0];
	}

	void LoopbackReplyTest(const FName Protocol, const TCHAR* LoopbackIp, const bool bSingleTarget = false)
	{
		FLoopbackResponder Responder;
		if (!Responder.Bind(Protocol, LoopbackIp))
		{
			SKIP("the loopback address of this family cannot be bound here");
		}

		const FIcmpEchoResult Result = PingLoopback(Responder, Protocol, LoopbackIp, bSingleTarget);
		CHECK(Responder.Answered >= 1);
		CHECK(Result.Status == EIcmpResponseStatus::Success);
		// Without the subtraction the time would be at least the delay; the margin below it is for the test thread's own scheduling.
		CHECK(Result.Time < FLoopbackResponder::DelaySeconds * 0.5f);
	}
}

TEST_CASE("Net::EchoResponder::ClientTakesTheServerDelayOffAMarkedReply", "[Net][AddressSelection]")
{
	LoopbackReplyTest(FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1"));
}

// The ping resolves its targets through the ICMP module's shared resolver; an IPv6 literal has to come through it whole.
TEST_CASE("Net::EchoResponder::ClientTakesTheServerDelayOffAMarkedReplyOverIPv6", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> EnableIPv6(TEXT("net.DisableIPv6"), 0);
	LoopbackReplyTest(FNetworkProtocolTypes::IPv6, TEXT("::1"));
}

// The single-target ping names its target as text and takes the result of a one-target run.
TEST_CASE("Net::EchoResponder::SingleTargetPingTakesTheServerDelayOffAMarkedReply", "[Net][AddressSelection]")
{
	LoopbackReplyTest(FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1"), true);
}

// Both ways of naming one target report the same round-trip time. Against one responder and one delay the two figures differ by the pinging
// thread's wake-up jitter, which on a loaded workstation can reach tens of milliseconds; a path that kept the delay would differ by the whole delay.
TEST_CASE("Net::EchoResponder::SingleAndManyTargetPingsAgreeOnLoopback", "[Net][AddressSelection]")
{
	FLoopbackResponder Responder;
	if (!Responder.Bind(FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1")))
	{
		SKIP("the loopback address cannot be bound here");
	}

	const FIcmpEchoResult Single = PingLoopback(Responder, FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1"), true);
	const FIcmpEchoResult Many = PingLoopback(Responder, FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1"), false);
	REQUIRE(Single.Status == EIcmpResponseStatus::Success);
	REQUIRE(Many.Status == EIcmpResponseStatus::Success);
	CHECK(Single.Time == Catch::Approx(Many.Time).margin(FLoopbackResponder::DelaySeconds * 0.5f));
}

// The batch reports the IPv4 target alone while IPv6 is off (net.DisableIPv6=1). The IPv6 target has no usable address.
TEST_CASE("Net::EchoResponder::TargetOfADisabledFamilyGetsNoResult", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> DisableIPv6(TEXT("net.DisableIPv6"), 1);

	const TSharedRef<FPingState> State = PingTargets({ FIcmpTarget(TEXT("127.0.0.1"), 65536), FIcmpTarget(TEXT("::1"), 65536) });
	REQUIRE(State->bComplete);
	CHECK(State->Status == EIcmpEchoManyStatus::Success);
	REQUIRE(State->Results.Num() == 1);
	CHECK(State->Results[0].ResolvedAddress == TEXT("127.0.0.1"));
}

// The IPv4 address has no IPv6 address to ping, and the IPv6 address is unusable while IPv6 is off (net.DisableIPv6=1).
TEST_CASE("Net::EchoResponder::BatchOfUnusableTargetsSucceedsWithNoResults", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> DisableIPv6(TEXT("net.DisableIPv6"), 1);

	const TSharedRef<FPingState> State = PingTargets(
		{ FIcmpTarget(TEXT("127.0.0.1"), 65536, FNetworkProtocolTypes::IPv6), FIcmpTarget(TEXT("::1"), 65536) });
	REQUIRE(State->bComplete);
	CHECK(State->Results.Num() == 0);
	CHECK(State->Status == EIcmpEchoManyStatus::Success);
}

TEST_CASE("Net::EchoResponder::IPv6AddressTargetOfTheIPv4FamilyGetsNoResult", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> EnableIPv6(TEXT("net.DisableIPv6"), 0);

	const TSharedRef<FPingState> State = PingTargets({ FIcmpTarget(TEXT("::1"), 65536, FNetworkProtocolTypes::IPv4) });
	REQUIRE(State->bComplete);
	CHECK(State->Results.Num() == 0);
	CHECK(State->Status == EIcmpEchoManyStatus::Success);
}

TEST_CASE("Net::EchoResponder::TargetThatDoesNotResolveReportsUnresolvable", "[Net][AddressSelection]")
{
	const TSharedRef<FPingState> State = PingTargets(
		{ FIcmpTarget(TEXT("not a host name"), 65536, FNetworkProtocolTypes::IPv4), FIcmpTarget(TEXT("not a host name"), 65536) });
	REQUIRE(State->bComplete);
	REQUIRE(State->Results.Num() == 2);
	for (const FIcmpEchoResult& Result : State->Results)
	{
		CHECK(Result.Status == EIcmpResponseStatus::Unresolvable);
		CHECK(Result.ResolvedAddress.IsEmpty());
	}
}

// The IPv6 address is unusable while IPv6 is off (net.DisableIPv6=1).
TEST_CASE("Net::EchoResponder::SingleTargetPingOfAnUnusableAddressReportsUnresolvable", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> DisableIPv6(TEXT("net.DisableIPv6"), 1);

	TSharedRef<FPingState> State = MakeShared<FPingState>();
	FUDPPing::UDPEcho(TEXT("[::1]:7"), 0.25f, [State](FIcmpEchoResult Result) { State->Results.Add(Result); State->bComplete = true; });
	TickUntilComplete(*State);
	REQUIRE(State->Results.Num() == 1);
	CHECK(State->Results[0].Status == EIcmpResponseStatus::Unresolvable);
}

// An unanswered ping reports a timeout of the length asked for, soon after it: the worker's wait ends at the deadline.
TEST_CASE("Net::EchoResponder::TargetWithAnInvalidPortGetsNoReply", "[Net][AddressSelection]")
{
	TGuardConsoleVariable<int32> EnableIPv6(TEXT("net.DisableIPv6"), 0);

	const TSharedRef<FPingState> State = PingTargets({ FIcmpTarget(TEXT("127.0.0.1"), 65536), FIcmpTarget(TEXT("::1"), 65536) });
	REQUIRE(State->bComplete);
	REQUIRE(State->Results.Num() == 2);
	CHECK(State->Results[0].Status != EIcmpResponseStatus::Success);
	CHECK(State->Results[1].Status != EIcmpResponseStatus::Success);
}

TEST_CASE("Net::EchoResponder::SingleTargetPingTimesOutUnanswered", "[Net][AddressSelection]")
{
	FLoopbackResponder Responder;
	if (!Responder.Bind(FNetworkProtocolTypes::IPv4, TEXT("127.0.0.1")))
	{
		SKIP("the loopback address cannot be bound here");
	}
	Responder.bAnswer = false;

	constexpr float Timeout = 0.25f;
	TSharedRef<FPingState> State = MakeShared<FPingState>();
	const double Start = FPlatformTime::Seconds();
	FUDPPing::UDPEcho(FString::Printf(TEXT("127.0.0.1:%d"), Responder.Port), Timeout, [State](FIcmpEchoResult Result) { State->Results.Add(Result); State->bComplete = true; });
	Responder.ServeUntil(State->bComplete);
	const double Elapsed = FPlatformTime::Seconds() - Start;

	REQUIRE(State->Results.Num() == 1);
	const FIcmpEchoResult& Reported = State->Results[0];
	CHECK(Reported.Status == EIcmpResponseStatus::Timeout);
	CHECK(Reported.Time == Catch::Approx(Timeout).margin(0.001));
	CHECK(Elapsed < 1.0);
}
