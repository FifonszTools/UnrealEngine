// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Logic/Services/Interfaces/ISTSourceControlService.h"
#include "PerforceData.h"
#include "Containers/Ticker.h"
#include "Containers/LockFreeFixedSizeAllocator.h"
#include "HAL/Event.h"

class FProcessWrapper;
class ISourceControlProvider;

DECLARE_DELEGATE_RetVal(bool, FOnIsCancelled);

class FSTP4KeepAlive : public KeepAlive
{
public:
	FSTP4KeepAlive(FOnIsCancelled InIsCancelled)
		: IsCancelled(InIsCancelled)
	{}

	/** Called when the perforce connection wants to know if it should stay connected */
	virtual int IsAlive() override
	{
		if (IsCancelled.IsBound() && IsCancelled.Execute())
		{
			return 0;
		}

		return 1;
	}

	FOnIsCancelled IsCancelled;
};

struct FClientApiWrapper
{
	FClientApiWrapper(TUniquePtr<ClientApi>&& InConnection)
	: bIsReady(true), KeepAlive(FOnIsCancelled::CreateLambda([this] { return OnKeepAliveCheck(); })), Connection(MoveTemp(InConnection))
	{
		Connection->SetBreak(&KeepAlive);
		MarkReleased();
	}

	~FClientApiWrapper();

	/** Stamps the release time used by HasBeenIdleFor. */
	void MarkReleased();

	/** Checks both uptime and the wall clock, as uptime pauses during sleep on some platforms. */
	bool HasBeenIdleFor(double InSeconds) const;

	bool OnKeepAliveCheck()
	{
		if (bWantsCancel)
		{
			bCancelBrokeCommand = true;
			return true;
		}
		return false;
	}

	std::atomic<bool> bCanCancel = true;
	std::atomic<bool> bIsReady = true;
	FSTP4KeepAlive KeepAlive;
	TUniquePtr<ClientApi> Connection;
	std::atomic<bool> bWantsCancel = false;

	/** Set only when the break actually fired, unlike bWantsCancel which a cancel can set after the command finished. */
	std::atomic<bool> bCancelBrokeCommand = false;
	std::atomic<double> LastReleasedUptime = 0.0;
	std::atomic<int64> LastReleasedUtcTicks = 0;

	/** Reserved for game thread commands. Only read and written under FConnectionPool::Mutex. */
	bool bIsDedicated = false;
};

struct FP4Connection
{
public:
	FP4Connection(TSharedRef<FClientApiWrapper> InConnection, bool bInCanCancel);
	~FP4Connection();

	FP4Connection(const FP4Connection&) = delete;
	FP4Connection& operator=(const FP4Connection&) = delete;

	ClientApi& GetConnection() const { return *Connection->Connection; }
	bool WasCancelled() const { return Connection->bCancelBrokeCommand; }

private:
	TSharedRef<FClientApiWrapper> Connection;
};

enum class EConnectionCloseFilter : uint8
{
	ExpiredOrDropped,
	AllIdle
};

class FConnectionPool : public TSharedFromThis<FConnectionPool>
{
public:
	FConnectionPool() = default;
	~FConnectionPool();

	/**
	 * Waits for a connection with a growing poll interval. Gives up after a deadline (shorter on the game thread), when a
	 * cancel is requested for a cancellable command, or straight away once the server has been marked unreachable, logging
	 * why. Returns null in all of these cases. bGameThreadIsWaiting applies the game thread deadline to a worker whose
	 * result the game thread blocks on.
	 */
	TUniquePtr<FP4Connection> AcquireConnection(bool bCanCancel, const TCHAR* InCommandName, bool bGameThreadIsWaiting = false);

	/** Closes unleased connections: only expired or dropped ones, or all of them with AllIdle. */
	void CloseIdleConnections(EConnectionCloseFilter InFilter);

	void CancelCurrentRequests();
	bool HasCancellableRequests() const;

	/** Clears the unreachable state; call when a command got a response from the server. */
	void MarkServerReachable();

	bool OnIdleCheckTick(float DeltaTime);

private:
	TUniquePtr<FP4Connection> TryAcquireConnection(bool bCanCancel, bool bForGameThread);
	void ExtractConnectionsToClose(EConnectionCloseFilter InFilter, TArray<TSharedPtr<FClientApiWrapper>>& OutConnectionsToClose);
	void StartBackgroundConnectionCreate(bool bDedicated);
	TSharedPtr<FClientApiWrapper> CreateConnection();
	void OnConnectionCreateFailed();
	void OnConnectionCreateSucceeded();
	void MarkServerUnreachableIfConnectsFailed(bool bForGameThread, uint32 InConnectSuccessCountAtStart, uint32 InConnectFailureCountAtStart);
	bool ShouldFailFast(bool bForGameThread) const;

	/** True if a connection the caller could get (dedicated for the game thread, general otherwise) is in use. Call under Mutex. */
	bool HasLeasedConnectionFor(bool bForGameThread) const;

	TArray<TSharedPtr<FClientApiWrapper>> P4Connections;
	int32 PendingGeneralCreates = 0;
	std::atomic<bool> bDedicatedCreatePending = false;
	FEventRef DedicatedCreateFinished{EEventMode::ManualReset};
	double NextConnectAttemptTime = 0.0;

	/** Written under Mutex. Lets a waiter tell whether connects succeeded or failed while it waited. */
	std::atomic<uint32> ConnectSuccessCount = 0;
	std::atomic<uint32> ConnectFailureCount = 0;

	/** Start time of each connect currently inside ClientApi::Init. Accessed under Mutex. */
	TArray<double> InProgressConnectStartTimes;

	/** Set when a command timed out because connects kept failing; cleared by the next successful connect. Written under Mutex. */
	std::atomic<bool> bServerUnreachable = false;
	std::atomic<uint32> CancelRequestCount = 0;
	std::atomic<int32> CancellableWaiters = 0;
	mutable FCriticalSection Mutex;
};

class FSubmitToolPerforce final : public ISTSourceControlService
{
public:
	FSubmitToolPerforce();
	~FSubmitToolPerforce();


	virtual void InitializeParameters(const FSubmitToolParameters& InParameters);
	virtual void GetUsers(const FOnUsersGet::FDelegate& Callback) override;
	virtual void GetGroups(const FOnGroupsGet::FDelegate& Callback) override;
	virtual void GetUsersAndGroups(const FOnUsersAndGroupsGet::FDelegate& Callback) override;

	virtual UE::Tasks::TTask<bool> DownloadFiles(TArray<FString>&& FilePaths, TSharedPtr<TMap<FString, FSharedBuffer>> OutFileBuffers, bool bSilentErrors = false) override;

	virtual const TArray<TSharedPtr<FUserData>>& GetRecentUsers() const override;
	virtual void AddRecentUser(TSharedPtr<FUserData>& User) override;
	virtual const TArray<TSharedPtr<FString>>& GetRecentGroups() const override;
	virtual void AddRecentGroup(TSharedPtr<FString>& Group) override;

	virtual TSharedPtr<FUserData> GetUserDataFromCache(const FString& Username) const override;

	virtual const TArray<FSCCStream*>& GetClientStreams() const override;
	virtual const FSCCStream* GetSCCStream(const FString& InStreamName) override;
	virtual const FString GetRootStreamName() override;
	virtual const FString GetCurrentStreamName() override;
	// The Stream field of the initial 'p4 stream -o', which this starts early when nothing has yet.
	virtual UE::Tasks::TTask<FString> GetStartupStreamKey() override;
	virtual int32 GetDepotStreamDepth(const FString& InDepotName) override;
	virtual FAuthTicket GetAuthTicket() override;
	virtual void RequestCancel() override;
	virtual bool CanCancel() const override;
	virtual bool IsBusy() const override;
			
protected:
	virtual bool RunCommandInternal(FSCCommand& Command) override;

private:
	/** OutConnectionDropped is set when the connection dropped and the user did not cancel. */
	bool RunP4Command(FSCCommand& Command, EP4ClientUserFlags CmdFlags = DefaultFlags, bool bGameThreadIsWaiting = false, bool* OutConnectionDropped = nullptr);

	void ParseStreamCommand(const FSCCommand& InCompletedCommand, const FString& InRequestedStream = FString(), bool bParseHierarchy = true);
	void WaitForInitialStreamTask();
	void StartInitialStreamQuery();
	void CacheAuthTicket(ClientApi& InClient);

	TArray<FString> GroupsToExclude;
	TMap<FString, TSharedPtr<FUserData>> CachedUsers;
	TArray<TSharedPtr<FUserData>> CachedUsersArray;
	TArray<TSharedPtr<FString>> CachedGroupsArray;
	UE::Tasks::TTask<TSharedRef<FSCCommand>> InitialStreamTask;
	// InitialStreamTask is reset once parsed, so it cannot tell whether the query ran.
	bool bInitialStreamQueryStarted = false;
	bool bUserTaskIsRunning = false;
	std::atomic<bool> bGroupTaskIsRunning = false;
	bool bIsUnicodeServer = false;
	bool bUsersReady = false;
	bool bGroupsReady = false;
	FOnUsersGet OnUsersGetCallbacks;
	FOnGroupsGet OnGroupsGetCallbacks;
	FOnUsersAndGroupsGet OnUsersAndGroupsGetCallbacks;
	std::atomic<uint64> ActiveCommands = 0;
	
	FTSTicker::FDelegateHandle TickHandle;

	void LoadRecentUsers();
	void SaveRecentUsers();
	const FString GetRecentUsersFilepath() const;
	TArray<TSharedPtr<FUserData>> RecentUsers;
	void LoadRecentGroups();
	void SaveRecentGroups();
	const FString GetRecentGroupsFilepath() const;
	TArray<TSharedPtr<FString>> RecentGroups;

	TMap<FString, TUniquePtr<FSCCStream>> Streams;
	TMap<FString, int32> DepotStreamDepths;

	TArray<FSCCStream*> StreamHierarchy;

	FAuthTicket P4Ticket;
	mutable FCriticalSection TicketMutex;

	TSharedRef<FConnectionPool> Connections = MakeShared<FConnectionPool>();

	static constexpr EP4ClientUserFlags DefaultFlags = EP4ClientUserFlags::UseClient | EP4ClientUserFlags::UseUser | EP4ClientUserFlags::UseZTag;
};
