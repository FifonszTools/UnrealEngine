// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/ConfigCacheIni.h"
#include "HAL/ThreadSafeBool.h"
#include "Containers/Ticker.h"
#include "Async/Future.h"
#include "Async/Async.h"
#include "IcmpPrivate.h"
#include "HostPort.h"
#include "Containers/Queue.h"
#include "Icmp.h"
#include "Algo/RandomShuffle.h"
#include "Algo/Rotate.h"
#include "SocketSubsystem.h"
#include "IPAddress.h"

#include "Sockets.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogPing, Log, All)

extern uint16 NtoHS(uint16 val);
extern uint16 HtoNS(uint16 val);
extern uint32 NtoHL(uint32 val);
extern uint32 HtoNL(uint32 val);

// ----------------------------------------------------------------------------
// UDPEchoMany private interface
// ----------------------------------------------------------------------------

namespace UDPPing
{
	struct FUdpPingHeader
	{
		uint16 Id;
		uint16 Sequence;
		uint16 Checksum;

		void HostToNetwork();
		void NetworkToHost();
	};

	struct FUdpPingBody
	{
		uint64 TimeCode;
		uint32 Data[2];

		void HostToNetwork();
		void NetworkToHost();
	};

	struct FUdpPingPacket
	{
		FUdpPingHeader Header;
		FUdpPingBody Body;

		void HostToNetwork();
		void NetworkToHost();

		bool Validate(uint16 ExpectedId, uint16 ExpectedSequenceNum) const;

		static FUdpPingPacket Create(uint16 Id, uint16 SequenceNum);
	};

	static const SIZE_T HeaderSize = sizeof(FUdpPingHeader);
	static const SIZE_T BodySize = sizeof(FUdpPingBody);
	static const SIZE_T SizePacked = HeaderSize + BodySize;

	bool Pack(uint8* OutBuf, const SIZE_T BufSize, const FUdpPingPacket& Packet);
	bool Unpack(FUdpPingPacket& OutPacket, uint8* const Buf, const SIZE_T BufSize);
	bool UpdatePacketChecksum(uint8* const PingPacketBuf, const SIZE_T BufSize, const bool ToNetworkByteOrder);
	uint16 CalculatePacketChecksum(uint8* const PingPacketBuf, const SIZE_T BufSize);

} // namespace UDPPing

// ----------------------------------------------------------------------------

namespace
{
	typedef TFunction<void(FIcmpEchoManyResult)> FGotResultCallback;
	DECLARE_DELEGATE_OneParam(FGotResultDelegate, FIcmpEchoManyResult);

	typedef TFunction<void(EIcmpEchoManyStatus)> FStatusCallback;
	DECLARE_DELEGATE_OneParam(FStatusDelegate, EIcmpEchoManyStatus);

	static constexpr uint32 PingDataHigh = 0xaaaaaaaa;
	static constexpr uint32 PingDataLow = 0xbbbbbbbb;
	// In place of PingDataLow in a reply from a game server's echo responder, which puts its delay where PingDataHigh was; an echo service
	// sends the request back unchanged.
	static constexpr uint32 PingReplyLow = 0x45504943;

	// Subtracts the responder's delay, its frame rather than the path; a delay the trip cannot contain is ignored.
	static double SubtractServerDelay(const double DurationSeconds, const double ServerDelaySeconds)
	{
		return (ServerDelaySeconds > 0.0 && ServerDelaySeconds < DurationSeconds) ? DurationSeconds - ServerDelaySeconds : DurationSeconds;
	}

	FSocket* CreateDatagramSocket(ISocketSubsystem& SocketSub, const FName& ProtocolType, bool blocking);

	uint64 NtoHLL(uint64 Val);
	uint64 HtoNLL(uint64 Val);

	int32 CalcStackSize();
} // namespace

// ----------------------------------------------------------------------------

class FUdpPingWorker
	: public FRunnable
{
	struct FProgress
	{
		/* Unresolved target address */
		FString Address;

		/* Target port */
		int32 Port;

		/* Time at which ping was sent to address (used by timeout check) */
		double StartTime;

		/* Duration after sending that the ping times out */
		double TimeoutDuration;

		/* Identifying number for the ping, to distinguish between multiple pings to same host (or over entire target list) */
		uint16 EchoId;

		/* Sequence number, i.e. which send attempt sent the ping associated with this progress data */
		uint16 SequenceNum;

		/* Ping result */
		FIcmpEchoResult Result;

		/* Address family to ping the target's DNS name in, NAME_None for any */
		FName ProtocolType;

		/* The shared socket used to send/receive the ping */
		FSocket* SocketPtr;

		/* The socket IP address for sending to the target host */
		TSharedPtr<FInternetAddr> ToAddr;

	public:
		FProgress();

	}; // struct FProgress

	struct FProgressKey
	{
		/* Resolved IP address if resolvable, for faster lookup on receiving replies */
		FString Address;

		/* Identifier used when sending to same address multiple times */
		int UniqueId;

		FProgressKey(const FString& InAddress, int InUniqueId);
		bool operator ==(const FProgressKey& Rhs) const;
		uint32 CalcHash() const;

		friend uint32 GetTypeHash(const FProgressKey& Key) { return Key.CalcHash(); }

	}; // struct FProgressKey

	enum class ESendStatus
	{
		None,
		Ok,
		Busy,
		NoTarget,
		BadTarget,
		NoSocket,
		BadBuffer,
		SocketSendFail,
		BadSendSize
	};

public:
	FUdpPingWorker(ISocketSubsystem *const InSocketSub, const TArray<FIcmpTarget>& InTargets, float Timeout,
		const FGotResultDelegate& InGotResultDelegate, const FStatusDelegate& InCompletionDelegate);

	virtual ~FUdpPingWorker();

	virtual bool Init() override;
	virtual uint32 Run() override;
	virtual void Stop() override;
	virtual void Exit() override;

	bool IsCanceled() const;

private:
	bool InitProgressTable(const TArray<FIcmpTarget>& PingTargets);

	FSocket* GetOrCreateSocket(const FName& ProtocolType);
	bool DestroySockets();

	bool SendPings(ISocketSubsystem& SocketSub);

	int CheckAwaitReplies();

	// Returns the receive wait on Socket: to the earliest reply deadline once every ping is out and Socket alone awaits replies, else RecvWaitTime,
	// so sends and the other socket get their turn.
	FTimespan ReplyWaitTime(bool bMoreToSend, const FSocket& Socket) const;
	// Waits for Socket to become readable, in slices, so Stop() ends a wait to a deadline; false on cancel or when WaitTime runs out.
	bool WaitForReply(FSocket& Socket, FTimespan WaitTime) const;

	ESendStatus SendPing(ISocketSubsystem& SocketSub, uint8* SendBuf, const uint32 BufSize, FProgress& Progress);

	static ESendStatus SendPing(FSocket& Socket, uint8* SendBuf, const uint32 BufSize,
		const FInternetAddr& ToAddr, UDPPing::FUdpPingPacket& Packet, double& OutSendTimeSecs);

	static bool HasReplyData(FSocket& Socket, const uint32 MinSize);

	static bool RecvReplyFrom(FSocket& Socket, uint8* RecvBuf, const uint32 RecvSize, FInternetAddr& OutRecvFrom, uint64& OutRecvTimeCode);

	static FProgress* ProcessReply(const FInternetAddr& FromAddr, uint8* const RecvBuf, const uint32 RecvSize,
		const uint64 RecvTimeCode, TMap<FProgressKey, FProgress>& ProgressTable);

	static bool CalculateTripTime(const uint64 ReplyTimeCode, const uint64 CurrentTimeCode, const double ServerDelaySeconds, const double TimeoutSecs,
		float& OutTime, EIcmpResponseStatus& OutStatus);

	static void ResetSequenceNum();
	static int NextSequenceNum();

private:
	float Timeout;
	int NumAwaitingReplies;
	int NumValidRepliesReceived;
	bool bCancelOperation;

	double MinPingSendWaitTimeMs;

	ISocketSubsystem* SocketSubsystem;

	TArray<FIcmpTarget> Targets;
	TMap<FProgressKey, FProgress> ProgressTable;

	TMap<FName, FSocket *> SocketTable;

	FGotResultDelegate GotResultDelegate;
	FStatusDelegate CompletionDelegate;

	// Shared by every worker thread.
	static std::atomic<int> SequenceNum;

	static const SIZE_T SendDataSize;
	static const SIZE_T RecvDataSize;

	static const FTimespan RecvWaitTime;
	static const FTimespan SendWaitTime;

	static const double MaxTripTimeSecs;
	static const double MaxInactivityWaitTimeSecs;

}; // class FUdpPingWorker

// ----------------------------------------------------------------------------

class FUdpPingManyAsync
	: public FTSTickerObjectBase
{
public:
	FUdpPingManyAsync(ISocketSubsystem* const InSocketSub, const FIcmpEchoManyResultDelegate& InResultDelegate, const FIcmpEchoManyCompleteDelegate& InCompletionDelegate);

	virtual ~FUdpPingManyAsync();

	// Runs the worker on its own thread with StackSize (0 for the default), or on the thread pool, which suits a lone target.
	void Start(const TArray<FIcmpTarget>& Targets, float Timeout, uint32 StackSize, bool bOwnThread);

protected:
	virtual bool Tick(float DeltaTime) override;

private:
	FIcmpEchoManyCompleteResult RunWorker(const TArray<FIcmpTarget>& Targets, float Timeout);
	void DeliverPendingResults();

private:
	ISocketSubsystem* SocketSub;

	FIcmpEchoManyResultDelegate ResultDelegate;
	FIcmpEchoManyCompleteDelegate CompletionDelegate;
	// IsBound() is evaluated at construction, on the game thread; the worker reads only this bool.
	bool bReportEachResult;

	FThreadSafeBool bThreadCompleted;
	// The completion status when no worker ran.
	EIcmpEchoManyStatus NoRunStatus = EIcmpEchoManyStatus::Invalid;

	// Results the worker thread has produced and the game thread has not yet reported; empty unless ResultDelegate is bound.
	TQueue<FIcmpEchoManyResult, EQueueMode::Spsc> PendingResults;

	TFuture<FIcmpEchoManyCompleteResult> FutureResult;

}; // class FUdpPingManyAsync

// ----------------------------------------------------------------------------
// UDPEchoMany implementation
// ----------------------------------------------------------------------------

const SIZE_T FUdpPingWorker::SendDataSize = UDPPing::SizePacked;
const SIZE_T FUdpPingWorker::RecvDataSize = UDPPing::SizePacked;

const FTimespan FUdpPingWorker::RecvWaitTime = FTimespan::FromMilliseconds(0.25);
const FTimespan FUdpPingWorker::SendWaitTime = FTimespan::FromMilliseconds(0.25);

const double FUdpPingWorker::MaxTripTimeSecs = 60.0 * 1000.0; // 1000 minutes
const double FUdpPingWorker::MaxInactivityWaitTimeSecs = 60.0 * 10.0; // 10 minutes

std::atomic<int> FUdpPingWorker::SequenceNum = 0;

FUdpPingWorker::FUdpPingWorker(ISocketSubsystem *const InSocketSub, const TArray<FIcmpTarget>& InTargets, float InTimeout,
	const FGotResultDelegate& InGotResultDelegate, const FStatusDelegate& InCompletionDelegate)
	: FRunnable()
	, Timeout(InTimeout)
	, NumAwaitingReplies(0)
	, NumValidRepliesReceived(0)
	, bCancelOperation(false)
	, MinPingSendWaitTimeMs(0)
	, SocketSubsystem(InSocketSub)
	, Targets(InTargets)
	, GotResultDelegate(InGotResultDelegate)
	, CompletionDelegate(InCompletionDelegate)
{
}

FUdpPingWorker::~FUdpPingWorker()
{
	DestroySockets();
	SocketTable.Empty();
}

bool FUdpPingWorker::Init()
{
	ProgressTable.Empty();

	DestroySockets();
	SocketTable.Empty();

	NumAwaitingReplies = 0;
	NumValidRepliesReceived = 0;
	bCancelOperation = false;

	MinPingSendWaitTimeMs = FUdpPingWorker::SendWaitTime.GetTotalMilliseconds();
	GConfig->GetDouble(TEXT("Ping"), TEXT("MinPingSendWaitTimeMs"), MinPingSendWaitTimeMs, GEngineIni);

	return true;
}

uint32 FUdpPingWorker::Run()
{
	bool bOk = true;

	// Setup

	if (bOk && !SocketSubsystem)
	{
		UE_LOGF(LogPing, Warning, "Run: no socket subsystem");
		bOk = false;
	}

	if (bOk && (Targets.Num() == 0))
	{
		UE_LOGF(LogPing, Warning, "Run; no ping targets");
		bOk = false;
	}

	if (bOk && !InitProgressTable(Targets))
	{
		UE_LOGF(LogPing, Warning, "Run; cannot init progress table");
		bOk = false;
	}

	// Loop

	bOk = bOk && !IsCanceled() && SendPings(*SocketSubsystem);

	// Completion

	EIcmpEchoManyStatus CompletionStatus = EIcmpEchoManyStatus::Invalid;
	if (IsCanceled())
	{
		CompletionStatus = EIcmpEchoManyStatus::Canceled;
	}
	else if (bOk)
	{
		CompletionStatus = EIcmpEchoManyStatus::Success;
	}
	else
	{
		CompletionStatus = EIcmpEchoManyStatus::Failure;
	}

	CompletionDelegate.ExecuteIfBound(CompletionStatus);

	return 0;
}

void FUdpPingWorker::Stop()
{
	bCancelOperation = true;
}

void FUdpPingWorker::Exit()
{
}

bool FUdpPingWorker::IsCanceled() const
{
	return bCancelOperation;
}

/**
 * Parses an IPv6 literal, zone included, while IPv6 is on (net.DisableIPv6=0); null for anything else, which the caller resolves. The resolver's
 * lookup (AI_ADDRCONFIG) can drop a link-local literal on a host with no other IPv6 address, and the resolved text would lose the zone the send
 * needs; while IPv6 is off the resolver rejects IPv6 literals with every other IPv6 result.
 */
static TSharedPtr<FInternetAddr> ParseIPv6Literal(ISocketSubsystem* SocketSubsystem, const FString& Text)
{
	TSharedPtr<FInternetAddr> Literal = SocketSubsystem != nullptr && Text.Contains(TEXT(":")) && ISocketSubsystem::IsIPv6Enabled() ? SocketSubsystem->GetAddressFromString(Text) : nullptr;
	return Literal.IsValid() && Literal->IsValid() ? Literal : nullptr;
}

/** Shuffles addresses with a seed from the platform's random bytes. FMath::Rand() repeats its sequence on each new thread on some platforms. */
static void ShuffleAddresses(TArray<TSharedRef<FInternetAddr>>& Addresses)
{
	int32 Seed = 0;
	FPlatformMisc::GetFastRandomBytes(&Seed, sizeof(Seed));
	FRandomStream RandomStream(Seed);
	Algo::RandomShuffle(Addresses, RandomStream);
}

/** Looks up a DNS name and returns its addresses by address family, each family's in random order, and the lookup's return code. */
static TMap<FName, TArray<TSharedRef<FInternetAddr>>> ResolveByFamily(ISocketSubsystem* SocketSubsystem, const FString& Host,
	ESocketErrors& OutReturnCode)
{
	const FAddressInfoResult Result = SocketSubsystem->GetAddressInfo(*Host, nullptr, EAddressInfoFlags::OnlyUsableAddresses, NAME_None,
		ESocketType::SOCKTYPE_Datagram);
	OutReturnCode = Result.ReturnCode;

	TMap<FName, TArray<TSharedRef<FInternetAddr>>> Families;
	if (Result.ReturnCode == SE_NO_ERROR)
	{
		for (const FAddressInfoResultData& Found : Result.Results)
		{
			Families.FindOrAdd(Found.Address->GetProtocolType()).Add(Found.Address);
		}
	}
	for (TPair<FName, TArray<TSharedRef<FInternetAddr>>>& Family : Families)
	{
		ShuffleAddresses(Family.Value);
	}
	return Families;
}

/** Returns whether the host resolves to an address of either family, usable or not. */
static bool HostResolves(ISocketSubsystem* SocketSubsystem, const FString& Host)
{
	const FAddressInfoResult Result = SocketSubsystem->GetAddressInfo(*Host, nullptr, EAddressInfoFlags::Default, NAME_None,
		ESocketType::SOCKTYPE_Datagram);
	return Result.ReturnCode == SE_NO_ERROR;
}

bool FUdpPingWorker::InitProgressTable(const TArray<FIcmpTarget>& PingTargets)
{
	if (!SocketSubsystem)
	{
		return false;
	}

	ProgressTable.Empty();

	TMap<FString, TMap<FName, TArray<TSharedRef<FInternetAddr>>>> Lookups;
	// Whether each host resolved to an address, regardless of usability.
	TMap<FString, bool> ResolvedHosts;
	int Index = 0;

	for (const FIcmpTarget& Target : PingTargets)
	{
		const int EchoId = ++Index;

		FProgress Progress;
		Progress.Address = Target.Address;
		Progress.Port = Target.Port;
		Progress.ProtocolType = Target.ProtocolType;
		Progress.TimeoutDuration = Timeout;
		Progress.EchoId = static_cast<uint16>(EchoId);

		TSharedPtr<FInternetAddr> ToAddr = ParseIPv6Literal(SocketSubsystem, Target.Address);
		FString ResolvedAddress;
		bool bResolveOk = false;
		if (ToAddr.IsValid())
		{
			if (Target.ProtocolType == FNetworkProtocolTypes::IPv4)
			{
				continue;
			}
			bResolveOk = true;
		}
		else if (Target.ProtocolType.IsNone())
		{
			bResolveOk = ResolveIp(SocketSubsystem, Target.Address, ResolvedAddress);
		}
		else
		{
			TMap<FName, TArray<TSharedRef<FInternetAddr>>>* Families = Lookups.Find(Target.Address);
			if (Families == nullptr)
			{
				// Keep a lookup that found no addresses too. A name that does not resolve fails the lookup for every target.
				ESocketErrors ReturnCode = SE_NO_ERROR;
				Families = &Lookups.Add(Target.Address, ResolveByFamily(SocketSubsystem, Target.Address, ReturnCode));

				// Record whether the host resolves when the return code settles it. Other errors can mean that the host has no usable address.
				if (ReturnCode == SE_NO_ERROR || ReturnCode == SE_TRY_AGAIN || ReturnCode == SE_NO_RECOVERY)
				{
					ResolvedHosts.Add(Target.Address, ReturnCode == SE_NO_ERROR);
				}
			}

			if (TArray<TSharedRef<FInternetAddr>>* Addresses = Families->Find(Target.ProtocolType))
			{
				bResolveOk = true;
				ToAddr = (*Addresses)[0]->Clone();
				Algo::Rotate(*Addresses, 1);
			}
		}

		if (bResolveOk)
		{
			if (ToAddr.IsValid())
			{
				ResolvedAddress = ToAddr->ToString(false);
				ToAddr->SetPort(Target.Port);
				Progress.ToAddr = MoveTemp(ToAddr);
			}
			Progress.Result.ResolvedAddress = ResolvedAddress;

			// Add an entry to table, ready to hold reply result.
			// Use resolved address in the table key - needed for constant-time progress lookup when receiving replies.
			const FProgressKey Key(ResolvedAddress, EchoId);
			ProgressTable.Add(Key, Progress);
		}
		else
		{
			// Skip a target whose host resolves and has no usable address of the target's family.
			const bool* Cached = ResolvedHosts.Find(Target.Address);
			const bool bHostResolves = Cached != nullptr ? *Cached
				: ResolvedHosts.Add(Target.Address, HostResolves(SocketSubsystem, Target.Address));
			if (bHostResolves)
			{
				UE_LOGF(LogPing, Verbose, "InitProgressTable; no usable address for %ls:%d", *Target.Address, Target.Port);
				continue;
			}

			Progress.Result.Status = EIcmpResponseStatus::Unresolvable;

			// Add an entry to table, pre-filled with unresolvable status.
			// Use unresolved address in the table key.
			const FProgressKey Key(Target.Address, EchoId);
			ProgressTable.Add(Key, Progress);
		}
	}

	return true;
}

FSocket* FUdpPingWorker::GetOrCreateSocket(const FName& ProtocolType)
{
	if (!SocketSubsystem)
	{
		return nullptr;
	}

	FSocket** FoundSocket = SocketTable.Find(ProtocolType);
	if (FoundSocket)
	{
		return *FoundSocket;
	}

	FSocket* Socket = CreateDatagramSocket(*SocketSubsystem, ProtocolType, false);
	if (!Socket)
	{
		return nullptr;
	}

	return SocketTable.Add(ProtocolType, Socket);
}

bool FUdpPingWorker::DestroySockets()
{
	if (!SocketSubsystem)
	{
		return false;
	}

	for (auto& Elem : SocketTable)
	{
		FSocket* & Socket = Elem.Value;
		if (Socket)
		{
			SocketSubsystem->DestroySocket(Socket);
			Socket = nullptr;
		}
	}

	return true;
}

bool FUdpPingWorker::SendPings(ISocketSubsystem& SocketSub)
{
	// No usable addresses is not a failure. The lookups succeeded and there is nothing to send.
	if (ProgressTable.IsEmpty())
	{
		return true;
	}

	typedef TMap<FProgressKey, FProgress>::TIterator TProgressIterator;
	TProgressIterator ItSend = ProgressTable.CreateIterator();

	uint8 SendBuf[SendDataSize]{ 0 };

	uint64 RecvTimeCode = 0;
	uint8 RecvBuf[RecvDataSize]{ 0 };
	TSharedRef<FInternetAddr> RecvFromAddr = SocketSub.CreateInternetAddr();

	NumAwaitingReplies = 0;
	NumValidRepliesReceived = 0;

	bool bDone = false;

	uint64 LastSendActivityTimeCycles = FPlatformTime::Cycles64();
	bool bSentLastPing = false;
	int NumSkippedPings = -1;

	while (!bDone && !IsCanceled())
	{
		const bool bMoreToSend = (bool)ItSend;

		// Receiving Stage

		// Iterate over each socket created (sockets are shared based on protocol type)
		for (TPair<FName, FSocket*>& Elem : SocketTable)
		{
			if (IsCanceled())
			{
				break;
			}

			FSocket* SocketPtr = Elem.Value;
			if (!SocketPtr)
			{
				// Skip invalid Socket pointers.
				continue;
			}

			if (WaitForReply(*SocketPtr, ReplyWaitTime(bMoreToSend, *SocketPtr)))
			{
				// Deal with any pending incoming data on the socket.
				// Inner loop deals with possibility that there are multiple incoming replies on socket.
				while (HasReplyData(*SocketPtr, RecvDataSize))
				{
					if (!RecvReplyFrom(*SocketPtr, RecvBuf, RecvDataSize, *RecvFromAddr, RecvTimeCode))
					{
						// Failed to get a complete reply packet from socket this time,
						// so exit this inner loop to allow more pings to be sent out
						// and replies on other sockets to be checked.
						UE_LOGF(LogPing, Verbose, "SendPings; recv failed");

						break;
					}

					UE_LOGF(LogPing, VeryVerbose, "SendPings; recv reply from %ls", *RecvFromAddr->ToString(false));

					FProgress* const Progress = ProcessReply(*RecvFromAddr, RecvBuf, RecvDataSize, RecvTimeCode, ProgressTable);
					if (Progress)
					{
						Progress->SocketPtr = nullptr;

						// Notify result listeners (e.g. so results can be aggregated).
						const FIcmpTarget OriginalSendInfo(Progress->Address, Progress->Port, Progress->ProtocolType);
						GotResultDelegate.ExecuteIfBound(FIcmpEchoManyResult(Progress->Result, OriginalSendInfo));

						++NumValidRepliesReceived;
					}
				} // while (socket has reply data)

				const ESocketErrors LastRecvError = SocketSub.GetLastErrorCode();
				if (LastRecvError != ESocketErrors::SE_NO_ERROR)
				{
					UE_LOGF(LogPing, Verbose, "SendPings; recv error: %u", LastRecvError);
				}
			}
		} // for (socket table)

		// Sending Stage

		if (!IsCanceled())
		{
			// Check if we are waiting on any more replies, and timeout any that have expired.
			NumAwaitingReplies = CheckAwaitReplies();
			bDone = !bMoreToSend && (NumAwaitingReplies == 0);

			if (bMoreToSend)
			{
				// More pings to send out.

				// Check for inactivity.
				const double DeltaSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - LastSendActivityTimeCycles);
				if (DeltaSeconds > MaxInactivityWaitTimeSecs)
				{
					// Waiting too long for availability to send any more pings, so abort the whole send/recv loop.
					// Allows task thread to complete with "canceled" status.
					UE_LOGF(LogPing, Warning, "SendPings; aborting due to inactivity after %.4f seconds",
						DeltaSeconds);

					bCancelOperation = true;
					break;
				}

				const double DeltaMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - LastSendActivityTimeCycles);
				if (bSentLastPing && (DeltaMs < MinPingSendWaitTimeMs && NumSkippedPings >= 0))
				{
					// Skip sending pings for a bit (but continue receiving) to not spam traffic.
					++NumSkippedPings;
					continue;
				}

				if (NumSkippedPings > 0)
				{
					UE_LOGF(LogPing, VeryVerbose, "SendPings: paused sending pings for %d iterations (for %.4f ms, configured wait time is %.4f ms); resuming sends", NumSkippedPings, DeltaMs, MinPingSendWaitTimeMs);
				}

				// Send ping for current target in progress table.
				// Only send a maximum of one ping request per iteration; checking for replies takes priority.
				FProgress& Progress = ItSend->Value;

				const ESendStatus Status = SendPing(SocketSub, SendBuf, SendDataSize, Progress);
				NumSkippedPings = 0;
				bSentLastPing = false;

				if ((ESendStatus::Ok == Status) || (ESendStatus::NoTarget == Status))
				{
					// Don't wait/block here; poll for is-reply-data-available in loop until received or timeout.
					if (ESendStatus::Ok == Status)
					{
						// actually kick in the wait timer if we did anything on the network this time
						bSentLastPing = true;
						LastSendActivityTimeCycles = FPlatformTime::Cycles64();
					}
					
					// Advance to next send target address.
					++ItSend;
				}
				else if (ESendStatus::Busy == Status)
				{
					// Socket wasn't ready to write, so don't advance through the send targets list;
					// attempt to send again on next iteration.

					// Double-check that socket didn't generate a fatal send error, as retrying would be pointless.
					const ESocketErrors LastSendError = SocketSub.GetLastErrorCode();
					const bool bInternalError = (LastSendError != ESocketErrors::SE_NO_ERROR)
						&& (LastSendError != ESocketErrors::SE_EWOULDBLOCK)
						&& (LastSendError != ESocketErrors::SE_EINPROGRESS);

					if (bInternalError)
					{
						UE_LOGF(LogPing, Verbose, "SendPings; (busy) internal socket error: %u", LastSendError);

						// Send failed, mark the failure in the results and advance to next target address.
						Progress.Result.Status = EIcmpResponseStatus::Unresolvable;
						++ItSend;
					}
				}
				else
				{
					// Status is one of: BadTarget, NoSocket, BadBuffer, SocketSendFail, BadSendSize

					UE_LOGF(LogPing, Verbose, "SendPings; send error, status: %u", int(Status));

					// Send failed, mark the failure in the results and advance to next target address.
					Progress.Result.Status = EIcmpResponseStatus::Unresolvable;
					++ItSend;
				} // send status
			} // send
		} // not canceled (send)
	} // while (send/recv loop)

	// Cleanup.
	DestroySockets();
	SocketTable.Empty();
	// if we have any unresolvable results in the progress table, notify everyone of their failure now that we're all done
	for (TPair<FProgressKey, FProgress>& Row : ProgressTable)
	{
		FProgress& Progress = Row.Value;
		FIcmpEchoResult& Result = Progress.Result;

		if (Result.Status != EIcmpResponseStatus::Success && Result.Status != EIcmpResponseStatus::Timeout)
		{
			UE_LOGF(LogPing, Verbose, "SendPings(Done): %ls:%d (id: %d, seq: %d) had non-successful status '%ls' after send loop", *Progress.Address, Progress.Port, Progress.EchoId, Progress.SequenceNum, LexToString(Result.Status));
			Result.Time = Progress.TimeoutDuration;
			Result.ReplyFrom.Empty();
			const FIcmpTarget SendInfo(Progress.Address, Progress.Port, Progress.ProtocolType);
			GotResultDelegate.ExecuteIfBound(FIcmpEchoManyResult(Progress.Result, SendInfo));
		}
	}

	return true;
}

int FUdpPingWorker::CheckAwaitReplies()
{
	int NumAwaitingReply = 0;

	for (TPair<FProgressKey, FProgress>& Row : ProgressTable)
	{
		FProgress& Progress = Row.Value;
		FIcmpEchoResult& Result = Progress.Result;

		bool bShouldNotifyFailure = false;

		// InternalError status means no result yet.
		if ((EIcmpResponseStatus::InternalError == Result.Status) && (Progress.StartTime > 0))
		{
			const double ReplyWaitDuration = FPlatformTime::Seconds() - Progress.StartTime;

			if (ReplyWaitDuration >= Progress.TimeoutDuration)
			{
				UE_LOGF(LogPing, Log, "CheckAwaitReplies: %ls:%d (id: %d, seq: %d) timed out after %.4f seconds", *Progress.Address, Progress.Port, Progress.EchoId, Progress.SequenceNum, Progress.TimeoutDuration);
				bShouldNotifyFailure = true;

				Result.Time = Progress.TimeoutDuration;
				Result.Status = EIcmpResponseStatus::Timeout;
			}
			else
			{
				++NumAwaitingReply;
			}
		}

		if (bShouldNotifyFailure)
		{
			Result.ReplyFrom.Empty();
			Progress.SocketPtr = nullptr;

			// Notify result listeners since we failed
			const FIcmpTarget SendInfo(Progress.Address, Progress.Port, Progress.ProtocolType);
			GotResultDelegate.ExecuteIfBound(FIcmpEchoManyResult(Progress.Result, SendInfo));
		}
	}

	return NumAwaitingReply;
}

FTimespan FUdpPingWorker::ReplyWaitTime(const bool bMoreToSend, const FSocket& Socket) const
{
	if (bMoreToSend)
	{
		return RecvWaitTime;
	}

	// RecvReplyFrom stamps the receive time at the read, so a long wait on one socket would inflate the round-trip times read from the other: only a
	// socket that alone awaits replies waits to their deadline.
	double EarliestDeadline = TNumericLimits<double>::Max();
	bool bOthersAwait = false;
	for (const TPair<FProgressKey, FProgress>& Row : ProgressTable)
	{
		const FProgress& Progress = Row.Value;
		if (Progress.Result.Status == EIcmpResponseStatus::InternalError && Progress.StartTime > 0)
		{
			EarliestDeadline = FMath::Min(EarliestDeadline, Progress.StartTime + Progress.TimeoutDuration);
			bOthersAwait |= Progress.SocketPtr != &Socket;
		}
	}

	if (bOthersAwait || EarliestDeadline == TNumericLimits<double>::Max())
	{
		return RecvWaitTime;
	}
	return FTimespan::FromSeconds(FMath::Max(EarliestDeadline - FPlatformTime::Seconds(), RecvWaitTime.GetTotalSeconds()));
}

bool FUdpPingWorker::WaitForReply(FSocket& Socket, FTimespan WaitTime) const
{
	static const FTimespan MaxSlice = FTimespan::FromMilliseconds(250);
	while (!IsCanceled())
	{
		const FTimespan Slice = FMath::Min<FTimespan>(WaitTime, MaxSlice);
		if (Socket.Wait(ESocketWaitConditions::WaitForRead, Slice))
		{
			return !IsCanceled();
		}
		WaitTime -= Slice;
		if (WaitTime <= FTimespan::Zero())
		{
			return false;
		}
	}
	return false;
}

FUdpPingWorker::ESendStatus FUdpPingWorker::SendPing(ISocketSubsystem& SocketSub,
	uint8* SendBuf, const uint32 BufSize, FProgress& Progress)
{
	if (EIcmpResponseStatus::Unresolvable == Progress.Result.Status)
	{
		return ESendStatus::NoTarget;
	}

	FIcmpEchoResult& Result = Progress.Result;

	if (!Progress.ToAddr.IsValid())
	{
		TSharedRef<FInternetAddr> IpAddr = SocketSub.CreateInternetAddr();

		bool bIsValidAddress = false;
		IpAddr->SetIp(*Result.ResolvedAddress, bIsValidAddress);
		if (!bIsValidAddress)
		{
			UE_LOGF(LogPing, Verbose, "SendPing; unresolvable IP address");
			Result.Status = EIcmpResponseStatus::Unresolvable;

			return ESendStatus::BadTarget;
		}

		IpAddr->SetPort(Progress.Port);

		Progress.ToAddr = TSharedPtr<FInternetAddr>(IpAddr);
	}

	check(Progress.ToAddr.IsValid());
	TSharedPtr<FInternetAddr> ToAddr = Progress.ToAddr;

	if (!Progress.SocketPtr)
	{
		// Get/create a socket appropriate for the remote IP address.
		FSocket* NewSocketPtr = GetOrCreateSocket(ToAddr->GetProtocolType());
		if (!NewSocketPtr)
		{
			UE_LOGF(LogPing, Verbose, "SendPing; failed to get socket for IP address: %ls", *Result.ResolvedAddress);

			return ESendStatus::NoSocket;
		}

		Progress.SocketPtr = NewSocketPtr;
	}

	FSocket *const SocketPtr = Progress.SocketPtr;
	check(SocketPtr);
	if (!SocketPtr->Wait(ESocketWaitConditions::WaitForWrite, SendWaitTime))
	{
		// Socket not writable at this time, try again later.
		return ESendStatus::Busy;
	}

	// Create the packet (in host byte order).
	const uint16 SeqNum = static_cast<uint16>(NextSequenceNum());
	Progress.SequenceNum = SeqNum;
	UDPPing::FUdpPingPacket PingPacket = UDPPing::FUdpPingPacket::Create(Progress.EchoId, SeqNum);

	// Pack and send out the packet.
	return SendPing(*SocketPtr, SendBuf, BufSize, *ToAddr, PingPacket, Progress.StartTime);
}

FUdpPingWorker::ESendStatus FUdpPingWorker::SendPing(FSocket& Socket, uint8* SendBuf, const uint32 BufSize,
	const FInternetAddr& ToAddr, UDPPing::FUdpPingPacket& Packet, double& OutSendTimeSecs)
{
	UE_LOGF(LogPing, VeryVerbose, "SendPing; %ls  id=%u (%#06x)",
		*ToAddr.ToString(true), Packet.Header.Id, Packet.Header.Id);

	check(BufSize >= SendDataSize);
	if (BufSize < SendDataSize)
	{
		return ESendStatus::BadBuffer;
	}

	Packet.HostToNetwork();

	// Pack ping packet into send buffer and compute checksum.
	FMemory::Memset(SendBuf, 0, SendDataSize);
	UDPPing::Pack(SendBuf, SendDataSize, Packet);
	UDPPing::UpdatePacketChecksum(SendBuf, SendDataSize, true);

	// Send ping packet
	int32 BytesSent = 0;
	OutSendTimeSecs = FPlatformTime::Seconds();

	if (!Socket.SendTo(SendBuf, SendDataSize, BytesSent, ToAddr))
	{
		UE_LOGF(LogPing, Verbose, "SendPing: failed to send datagram");
		return ESendStatus::SocketSendFail;
	}

	if (BytesSent != SendDataSize)
	{
		UE_LOGF(LogPing, Verbose, "SendPing: failed, sent %d/%" SIZE_T_FMT " bytes", BytesSent, SendDataSize);
		return ESendStatus::BadSendSize;
	}

	UE_LOGF(LogPing, VeryVerbose, "SendPing; %ls  id=%u (%#06x)  seq=%#06x  chk=%#06x  sendtime=%.4f  ok (%d/%" SIZE_T_FMT " bytes)",
		*ToAddr.ToString(true), NtoHS(Packet.Header.Id), NtoHS(Packet.Header.Id), NtoHS(Packet.Header.Sequence),
		NtoHS(reinterpret_cast<UDPPing::FUdpPingHeader* const>(SendBuf)->Checksum),
		OutSendTimeSecs, BytesSent, SendDataSize);

	return ESendStatus::Ok;
}

bool FUdpPingWorker::HasReplyData(FSocket& Socket, const uint32 MinSize)
{
	uint32 DataSize(0u);
	const bool bHasData = Socket.HasPendingData(DataSize)
		&& (DataSize >= MinSize);
	return bHasData;
}

bool FUdpPingWorker::RecvReplyFrom(FSocket& Socket, uint8* RecvBuf, const uint32 RecvSize,
	FInternetAddr& OutRecvFrom, uint64& OutRecvTimeCode)
{
	FMemory::Memset(RecvBuf, 0, RecvSize);

	int32 BytesRead = 0;
	const bool bRecvOk = Socket.RecvFrom(RecvBuf, RecvSize, BytesRead, OutRecvFrom);

	if (bRecvOk)
	{
		OutRecvTimeCode = FPlatformTime::Cycles64();
	}

	UE_LOGF(LogPing, VeryVerbose, "RecvReplyFrom: recv %d/%d bytes", BytesRead, RecvSize);

	return bRecvOk && (BytesRead == RecvSize);
}

FUdpPingWorker::FProgress* FUdpPingWorker::ProcessReply(const FInternetAddr& FromAddr, uint8* const RecvBuf,
	const uint32 RecvSize, const uint64 RecvTimeCode, TMap<FProgressKey, FProgress>& ProgressTable)
{
	// Unpack reply data from buffer into packet.
	UDPPing::FUdpPingPacket RecvPacket;
	FMemory::Memset(&RecvPacket, 0, sizeof(UDPPing::FUdpPingPacket));
	UDPPing::Unpack(RecvPacket, RecvBuf, RecvSize);

	// Convert to host byte-ordering, except for checksum which is manipulated below.
	RecvPacket.NetworkToHost();

	// Get checksum from packet, converted into host byte order.
	const uint16 RecvChecksum = NtoHS(RecvPacket.Header.Checksum);

	// Calculate checksum for packet data (excluding the checksum data within the packet)
	const uint16 LocalChecksum = UDPPing::CalculatePacketChecksum(RecvBuf, RecvSize);

	if (RecvChecksum != LocalChecksum)
	{
		UE_LOGF(LogPing, Verbose, "ProcessReply; checksum mismatch: recv{%#06x} != local{%#06x}",
			RecvChecksum, LocalChecksum);
		return nullptr;
	}

	// Find corresponding send progress information for this reply.
	const FProgressKey LookupKey(FromAddr.ToString(false), RecvPacket.Header.Id);

	FProgress* const FoundProgress = ProgressTable.Find(LookupKey);
	if (!FoundProgress)
	{
		UE_LOGF(LogPing, Verbose, "ProcessReply; progress info not found for %ls", *LookupKey.Address);
		return nullptr;
	}

	FProgress& Progress = *FoundProgress;
	FIcmpEchoResult& Result = Progress.Result;

	check(LookupKey.Address == Result.ResolvedAddress);
	if (LookupKey.Address != Result.ResolvedAddress)
	{
		// If we get here, the initial progress table setup is wrong, as the resolved address
		// of the remote target is also part of the table element key.
		UE_LOGF(LogPing, Verbose, "ProcessReply; address mismatch  %ls != %ls",
			*LookupKey.Address, *Result.ResolvedAddress);
		return nullptr;
	}

	if (EIcmpResponseStatus::InternalError != Result.Status)
	{
		// Already have a status for this ping-reply pair (e.g. timeout).
		return nullptr;
	}

	// Check that reply data makes sense, and also corresponds to the ID and sequence
	// number of the ping originally sent out.
	if (!RecvPacket.Validate(Progress.EchoId, Progress.SequenceNum))
	{
		UE_LOGF(LogPing, Verbose, "ProcessReply; data mismatch: recv{id=%u  seq=%u} != expect{id=%u  seq=%u}",
			Progress.EchoId, Progress.SequenceNum, RecvPacket.Header.Id, RecvPacket.Header.Sequence);
		return nullptr;
	}

	// Reply checks out, so update the progress result with the remote address,
	// round-trip time, and success/fail/etc. status.

	const double TimeoutSecs = Progress.TimeoutDuration;

	// A game server's reply carries the server's delay; a plain echo carries nothing.
	const double ServerDelaySeconds = RecvPacket.Body.Data[1] == PingReplyLow ? RecvPacket.Body.Data[0] / 1000000.0 : 0.0;
	// A reply whose time code gives no trip time is no reply: the target stays awaiting and times out, so it reports once.
	if (!CalculateTripTime(RecvPacket.Body.TimeCode, RecvTimeCode, ServerDelaySeconds, TimeoutSecs, Result.Time, Result.Status))
	{
		return nullptr;
	}
	Result.ReplyFrom = LookupKey.Address;

	UE_LOGF(LogPing, VeryVerbose, "ProcessReply; ok: %ls:%u (%ls)  id=%u (%#06x)  seq=%#06x  ping=%.4f s  status=%d",
				 *Progress.Address, Progress.Port, *Result.ResolvedAddress, Progress.EchoId, Progress.EchoId,
				 Progress.SequenceNum, Result.Time, int(Result.Status));

	return FoundProgress;
}

bool FUdpPingWorker::CalculateTripTime(const uint64 ReplyTimeCode, const uint64 CurrentTimeCode, const double ServerDelaySeconds, const double TimeoutSecs,
	float& OutTime, EIcmpResponseStatus& OutStatus)
{
	const double DurationSecs = SubtractServerDelay(FPlatformTime::ToSeconds64(CurrentTimeCode - ReplyTimeCode), ServerDelaySeconds);
	const bool bIsValid = (DurationSecs > 0.0) && (DurationSecs < MaxTripTimeSecs);

	if (bIsValid)
	{
		OutTime = static_cast<float>(DurationSecs);
		OutStatus = EIcmpResponseStatus::Success;
	}
	else
	{
		OutTime = -1;
		OutStatus = EIcmpResponseStatus::InternalError;
	}

	UE_LOGF(LogPing, VeryVerbose, "CalculateTripTime; time=%.4f s  server_delay=%.4f s  status=%d", DurationSecs, ServerDelaySeconds, int(OutStatus));

	return bIsValid;
}

void FUdpPingWorker::ResetSequenceNum()
{
	SequenceNum = 0;
}

int FUdpPingWorker::NextSequenceNum()
{
	const int Seq = SequenceNum++;
	return Seq;
}

// ----------------------------------------------------------------------------

FUdpPingWorker::FProgress::FProgress()
	: Port(0)
	, StartTime(0.0)
	, TimeoutDuration(0.0)
	, EchoId(0u)
	, SequenceNum(0u)
	, SocketPtr(nullptr)
{
	Result.Status = EIcmpResponseStatus::InternalError;
}

// ----------------------------------------------------------------------------

FUdpPingWorker::FProgressKey::FProgressKey(const FString& InAddress, int InUniqueId)
	: Address(InAddress)
	, UniqueId(InUniqueId)
{}

bool FUdpPingWorker::FProgressKey::operator ==(const FProgressKey& Rhs) const
{
	return (Address == Rhs.Address) && (UniqueId == Rhs.UniqueId);
}

uint32 FUdpPingWorker::FProgressKey::CalcHash() const
{
	return HashCombine(GetTypeHash(Address), GetTypeHash(UniqueId));
}

// ----------------------------------------------------------------------------

FUdpPingManyAsync::FUdpPingManyAsync(ISocketSubsystem* const InSocketSub, const FIcmpEchoManyResultDelegate& InResultDelegate, const FIcmpEchoManyCompleteDelegate& InCompletionDelegate)
	: FTSTickerObjectBase(0)
	, SocketSub(InSocketSub)
	, ResultDelegate(InResultDelegate)
	, CompletionDelegate(InCompletionDelegate)
	, bReportEachResult(InResultDelegate.IsBound())
	, bThreadCompleted(false)
{}

FUdpPingManyAsync::~FUdpPingManyAsync()
{
	check(IsInGameThread());

	if (FutureResult.IsValid())
	{
		FutureResult.Wait();
	}
}

void FUdpPingManyAsync::Start(const TArray<FIcmpTarget>& Targets, float Timeout, uint32 StackSize, bool bOwnThread)
{
	if (!SocketSub || Targets.IsEmpty())
	{
		// Without a worker the completion reports on the next tick with no results, a failure when there was nothing to send.
		NoRunStatus = Targets.IsEmpty() ? EIcmpEchoManyStatus::Failure : EIcmpEchoManyStatus::Invalid;
		bThreadCompleted = true;
		return;
	}

	bThreadCompleted = false;
	TFunction<FIcmpEchoManyCompleteResult()> WorkerTask = [this, Targets, Timeout]()
	{
		auto Result = RunWorker(Targets, Timeout);
		bThreadCompleted = true;
		return Result;
	};

	FutureResult = bOwnThread ? AsyncThread(WorkerTask, StackSize) : Async(EAsyncExecution::ThreadPool, WorkerTask);
}

bool FUdpPingManyAsync::Tick(float DeltaTime)
{
	QUICK_SCOPE_CYCLE_COUNTER(STAT_UDPPing_Tick);

	DeliverPendingResults();

	if (bThreadCompleted)
	{
		FIcmpEchoManyCompleteResult Result;
		Result.Status = NoRunStatus;
		if (FutureResult.IsValid())
		{
			Result = FutureResult.Get();
		}

		// The worker has stopped, so this is the last of them.
		DeliverPendingResults();
		CompletionDelegate.ExecuteIfBound(Result);

		delete this;
		return false;
	}

	return true;
}

void FUdpPingManyAsync::DeliverPendingResults()
{
	FIcmpEchoManyResult Result;
	while (PendingResults.Dequeue(Result))
	{
		ResultDelegate.ExecuteIfBound(MoveTemp(Result));
	}
}

FIcmpEchoManyCompleteResult FUdpPingManyAsync::RunWorker(const TArray<FIcmpTarget>& Targets, float Timeout)
{
	FIcmpEchoManyCompleteResult EndResult;

	FGotResultDelegate OnGotResult;
	OnGotResult.BindLambda([this, &EndResult](FIcmpEchoManyResult Result)
	{
		// Push result into total.
		EndResult.AllResults.Add(Result);
		if (bReportEachResult)
		{
			PendingResults.Enqueue(MoveTemp(Result));
		}
	});

	FStatusDelegate OnCompleted;
	OnCompleted.BindLambda([&EndResult](EIcmpEchoManyStatus EndStatus)
	{
		// Done, so just need the status of the completed work.
		EndResult.Status = EndStatus;
	});

	FUdpPingWorker PingWorker(SocketSub, Targets, Timeout, OnGotResult, OnCompleted);
	PingWorker.Init();
	PingWorker.Run();

	return EndResult;
}

// ----------------------------------------------------------------------------

namespace UDPPing
{
	void FUdpPingHeader::HostToNetwork()
	{
		Id = HtoNS(Id);
		Sequence = HtoNS(Sequence);
	}

	void FUdpPingHeader::NetworkToHost()
	{
		Id = NtoHS(Id);
		Sequence = NtoHS(Sequence);
	}

	void FUdpPingBody::HostToNetwork()
	{
		TimeCode = HtoNLL(TimeCode);
		Data[0] = HtoNL(Data[0]);
		Data[1] = HtoNL(Data[1]);
	}

	void FUdpPingBody::NetworkToHost()
	{
		TimeCode = NtoHLL(TimeCode);
		Data[0] = NtoHL(Data[0]);
		Data[1] = NtoHL(Data[1]);
	}

	void FUdpPingPacket::HostToNetwork()
	{
		Header.HostToNetwork();
		Body.HostToNetwork();
	}

	void FUdpPingPacket::NetworkToHost()
	{
		Header.NetworkToHost();
		Body.NetworkToHost();
	}

	bool FUdpPingPacket::Validate(uint16 ExpectedId, uint16 ExpectedSequenceNum) const
	{
		// Assumes that the packet is in host byte order.
		// A game server's reply carries the server's delay in place of the first magic word.
		return (Header.Id == ExpectedId) && (Header.Sequence == ExpectedSequenceNum) && (Body.TimeCode != 0u) &&
			((Body.Data[0] == PingDataHigh && Body.Data[1] == PingDataLow) || Body.Data[1] == PingReplyLow);
	}

	FUdpPingPacket FUdpPingPacket::Create(uint16 Id, uint16 SequenceNum)
	{
		// Create the packet (in host byte order).
		FUdpPingPacket Packet;
		FMemory::Memset(&Packet, 0, sizeof(FUdpPingPacket));
		FUdpPingHeader& Header = Packet.Header;
		Header.Id = Id;
		Header.Sequence = SequenceNum;

		Packet.Body.Data[0] = PingDataHigh;
		Packet.Body.Data[1] = PingDataLow;
		Packet.Body.TimeCode = FPlatformTime::Cycles64();

		return Packet;
	}

	bool Pack(uint8* OutBuf, const SIZE_T BufSize, const FUdpPingPacket& InPacket)
	{
		if (!OutBuf || (BufSize < SizePacked))
		{
			return false;
		}

		FUdpPingHeader& OutHeader = *reinterpret_cast<FUdpPingHeader*>(OutBuf);
		OutHeader.Id = InPacket.Header.Id;
		OutHeader.Sequence = InPacket.Header.Sequence;
		OutHeader.Checksum = InPacket.Header.Checksum;

		FUdpPingBody& OutBody = *reinterpret_cast<FUdpPingBody*>(OutBuf + HeaderSize);
		OutBody.TimeCode = InPacket.Body.TimeCode;
		OutBody.Data[0] = InPacket.Body.Data[0];
		OutBody.Data[1] = InPacket.Body.Data[1];

		return true;
	}

	bool Unpack(FUdpPingPacket& OutPacket, uint8* const InBuf, const SIZE_T BufSize)
	{
		if (!InBuf || (BufSize < SizePacked))
		{
			return false;
		}

		FUdpPingHeader& InHeader = *reinterpret_cast<FUdpPingHeader*>(InBuf);
		OutPacket.Header.Id = InHeader.Id;
		OutPacket.Header.Sequence = InHeader.Sequence;
		OutPacket.Header.Checksum = InHeader.Checksum;

		FUdpPingBody& InBody = *reinterpret_cast<FUdpPingBody*>(InBuf + HeaderSize);
		OutPacket.Body.TimeCode = InBody.TimeCode;
		OutPacket.Body.Data[0] = InBody.Data[0];
		OutPacket.Body.Data[1] = InBody.Data[1];

		return true;
	}

	bool UpdatePacketChecksum(uint8* const PingPacketBuf, const SIZE_T BufSize, const bool ToNetworkByteOrder)
	{
		if (BufSize < SizePacked)
		{
			return false;
		}

		FUdpPingHeader& Header = *reinterpret_cast<FUdpPingHeader*>(PingPacketBuf);
		Header.Checksum = 0;
		const uint16 Checksum = static_cast<uint16>(CalculateChecksum(PingPacketBuf, SizePacked));
		Header.Checksum = ToNetworkByteOrder ? HtoNS(Checksum) : Checksum;
		return true;
	}

	uint16 CalculatePacketChecksum(uint8* const PingPacketBuf, const SIZE_T BufSize)
	{
		check(PingPacketBuf);
		check(BufSize > 0);

		FUdpPingHeader& Header = *reinterpret_cast<FUdpPingHeader*>(PingPacketBuf);
		const uint16 OldValue = Header.Checksum;

		Header.Checksum = 0;
		const uint16 ChecksumResult = static_cast<uint16>(CalculateChecksum(PingPacketBuf, SizePacked));
		Header.Checksum = OldValue;

		return ChecksumResult;
	}

} // namespace UDPPing

// ----------------------------------------------------------------------------

namespace
{
	FSocket* CreateDatagramSocket(ISocketSubsystem& SocketSub, const FName& ProtocolType, bool blocking)
	{
		FSocket* const Socket = SocketSub.CreateSocket(NAME_DGram, TEXT("UDPPing"), ProtocolType);
		if (!Socket)
		{
			return nullptr;
		}

		if (!blocking && !Socket->SetNonBlocking(true))
		{
			SocketSub.DestroySocket(Socket);
			return nullptr;
		}

		return Socket;
	}

	uint64 NtoHLL(uint64 Val)
	{
		static const bool bNoConvert = (NtoHL(1) == 1);
		return bNoConvert ? Val : ((static_cast<uint64>(NtoHL(Val)) << 32) + NtoHL(Val >> 32));
	}

	uint64 HtoNLL(uint64 Val)
	{
		static const bool bNoConvert = (HtoNL(1) == 1);
		return bNoConvert ? Val : ((static_cast<uint64>(HtoNL(Val)) << 32) + HtoNL(Val >> 32));
	}

	int32 CalcStackSize()
	{
		int32 StackSize = 0;

#if PING_ALLOWS_CUSTOM_THREAD_SIZE
		static const int32 MinSize = 32 * 1024;
		static const int32 MaxSize = 2 * 1024 * 1024;

		GConfig->GetInt(TEXT("Ping"), TEXT("StackSize"), StackSize, GEngineIni);

		// Sanity clamp
		if (StackSize != 0)
		{
			StackSize = FMath::Clamp(StackSize, MinSize, MaxSize);
		}
#endif // PING_ALLOWS_CUSTOM_THREAD_SIZE

		return StackSize;
	}

	void StartEchoMany(const TArray<FIcmpTarget>& Targets, float Timeout, const FIcmpEchoManyResultDelegate& ResultDelegate,
		const FIcmpEchoManyCompleteDelegate& CompletionDelegate, bool bOwnThread)
	{
		ISocketSubsystem* const SocketSub = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);

		// Deletes itself from its tick once the worker has finished.
		FUdpPingManyAsync* const PingMany = new FUdpPingManyAsync(SocketSub, ResultDelegate, CompletionDelegate);
		PingMany->Start(Targets, Timeout, CalcStackSize(), bOwnThread);
	}
} // namespace (anonymous)

// ----------------------------------------------------------------------------

void FUDPPing::UDPEchoMany(const TArray<FIcmpTarget>& Targets, float Timeout,
	FIcmpEchoManyCompleteCallback CompletionCallback)
{
	FIcmpEchoManyCompleteDelegate CompletionDelegate;
	CompletionDelegate.BindLambda(CompletionCallback);

	UDPEchoMany(Targets, Timeout, CompletionDelegate);
}

void FUDPPing::UDPEchoMany(const TArray<FIcmpTarget>& Targets, float Timeout,
	FIcmpEchoManyCompleteDelegate CompletionDelegate)
{
	UDPEchoMany(Targets, Timeout, FIcmpEchoManyResultDelegate(), CompletionDelegate);
}

bool FUDPPing::IsEchoRequest(const uint8* Data, const int32 NumBytes)
{
	static_assert(static_cast<SIZE_T>(EchoPacketSize) == UDPPing::SizePacked);
	if (Data == nullptr || NumBytes != EchoPacketSize)
	{
		return false;
	}
	// The magic words end the packet, in network byte order; copied out as the body is not aligned after the 6-byte header.
	uint32 Words[2];
	FMemory::Memcpy(Words, Data + EchoPacketSize - sizeof(Words), sizeof(Words));
	return NtoHL(Words[0]) == PingDataHigh && NtoHL(Words[1]) == PingDataLow;
}

bool FUDPPing::MakeEchoReply(const uint8* Request, const int32 NumBytes, const uint32 ServerDelayMicroseconds, uint8 (&OutReply)[EchoPacketSize])
{
	if (!IsEchoRequest(Request, NumBytes))
	{
		return false;
	}
	// Copied out: unaligned.
	UDPPing::FUdpPingBody Body;
	FMemory::Memcpy(&Body, Request + UDPPing::HeaderSize, sizeof(Body));
	Body.Data[0] = HtoNL(ServerDelayMicroseconds);
	Body.Data[1] = HtoNL(PingReplyLow);
	FMemory::Memcpy(OutReply, Request, UDPPing::HeaderSize);
	FMemory::Memcpy(OutReply + UDPPing::HeaderSize, &Body, sizeof(Body));
	return UDPPing::UpdatePacketChecksum(OutReply, EchoPacketSize, true);
}

void FUDPPing::UDPEchoMany(const TArray<FIcmpTarget>& Targets, float Timeout,
	FIcmpEchoManyResultDelegate ResultDelegate, FIcmpEchoManyCompleteDelegate CompletionDelegate)
{
	UE_CLOGF(Targets.IsEmpty(), LogPing, Warning, "UDPEchoMany; no ping targets");
	StartEchoMany(Targets, Timeout, ResultDelegate, CompletionDelegate, /*bOwnThread*/ true);
}


// ----------------------------------------------------------------------------
// UDPEcho (single)
// ----------------------------------------------------------------------------

void FUDPPing::UDPEcho(const FString& TargetAddress, float Timeout, FIcmpEchoResultCallback HandleResult)
{
	// "host:port", "[v6]:port", or an address alone. Text that names no host starts no worker; UDPEcho logs it and reports Unresolvable.
	TArray<FIcmpTarget> Targets;
	const TOptional<UE::Net::FHostPort> Target = UE::Net::ParseHostPort(TargetAddress, 0);
	if (Target.IsSet() && !Target->Host.IsEmpty())
	{
		Targets.Emplace(Target->Host, Target->Port);
	}
	else
	{
		UE_LOGF(LogPing, Log, "UDPEcho; '%ls' names no host", *TargetAddress);
	}
	const EIcmpResponseStatus NoResultStatus = Targets.IsEmpty() ? EIcmpResponseStatus::Unresolvable : EIcmpResponseStatus::InternalError;

	// One worker per call, done once its target has reported. A completion without a result means that the run could not start, lacking a
	// socket subsystem or a target, or that the target has no usable address.
	FIcmpEchoManyCompleteDelegate OnComplete;
	OnComplete.BindLambda([HandleResult = MoveTemp(HandleResult), NoResultStatus](FIcmpEchoManyCompleteResult Complete)
	{
		FIcmpEchoResult Result;
		if (Complete.AllResults.Num() > 0)
		{
			Result = MoveTemp(Complete.AllResults[0].EchoResult);
		}
		else
		{
			Result.Status = (Complete.Status == EIcmpEchoManyStatus::Success) ? EIcmpResponseStatus::Unresolvable : NoResultStatus;
		}
		HandleResult(MoveTemp(Result));
	});
	StartEchoMany(Targets, Timeout, FIcmpEchoManyResultDelegate(), OnComplete, /*bOwnThread*/ false);
}
