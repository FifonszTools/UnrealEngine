// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubmitToolPerforce.h"
#include "Logic/ProcessWrapper.h"
#include "SubmitToolCoreUtils.h"
#include "Configuration/Configuration.h"
#include "Logging/SubmitToolLog.h"
#include "Logic/CredentialsService.h"
#include "Algo/Count.h"
#include "Async/Async.h"
#include "Async/Fundamental/Oversubscription.h"
#include "Async/UniqueLock.h"

#include "CommandLine/CmdLineParameters.h"
#include "Misc/Base64.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/Timespan.h"
#include "HAL/FileManager.h"

constexpr size_t MaxRecentUsers = 12;
constexpr size_t RecentUsersDatVersion = 1;
constexpr size_t MaxRecentGroups = 12;
constexpr size_t RecentGroupsDatVersion = 1;
constexpr int32 MaxGeneralConnections = 2;
constexpr double IdleConnectionTimeoutSeconds = 180.0;
constexpr float IdleConnectionCheckIntervalSeconds = 10.f;
constexpr double ConnectFailureBackoffSeconds = 2.5;
constexpr double HangingConnectSeconds = 5.0;
constexpr double GameThreadConnectionDeadlineSeconds = 10.0;
constexpr double WorkerConnectionDeadlineSeconds = 30.0;
constexpr double FirstConnectionPollSeconds = 0.2;
constexpr double MaxConnectionPollSeconds = 2.0;
constexpr double ConnectionPollGrowthFactor = 1.5;


FClientApiWrapper::~FClientApiWrapper()
{
	// Matches ExtractConnectionsToClose's test so both agree on what counts as dropped.
	const bool bWasDropped = Connection->Dropped() == 1;

	Error P4Error;
	Connection->Final(&P4Error);

	if(bWasDropped)
	{
		UE_LOGF(LogSubmitToolP4Debug, Log, "Closed a p4 connection that had already dropped.");
	}
	else if(P4Error.Test())
	{
		StrBuf ErrorMsg;
		P4Error.Fmt(&ErrorMsg);
		if(bWantsCancel)
		{
			// Closing sets the break so Final does not wait on the server; the resulting "interrupted" error is expected.
			UE_LOGF(LogSubmitToolP4Debug, Verbose, "Closed p4 connection: %s", ErrorMsg.Text());
		}
		else
		{
			UE_LOGF(LogSubmitToolP4, Error, "P4ERROR: Invalid connection to server.");
			UE_LOGF(LogSubmitToolP4, Error, "%s", ErrorMsg.Text());
		}
	}
}

void FClientApiWrapper::MarkReleased()
{
	LastReleasedUptime = FPlatformTime::Seconds();
	LastReleasedUtcTicks = FDateTime::UtcNow().GetTicks();
}

bool FClientApiWrapper::HasBeenIdleFor(double InSeconds) const
{
	const double UptimeIdleSeconds = FPlatformTime::Seconds() - LastReleasedUptime;
	const double WallClockIdleSeconds = FTimespan(FDateTime::UtcNow().GetTicks() - LastReleasedUtcTicks).GetTotalSeconds();
	return UptimeIdleSeconds > InSeconds || WallClockIdleSeconds > InSeconds;
}

FP4Connection::FP4Connection(TSharedRef<FClientApiWrapper> InConnection, bool bInCanCancel)
	: Connection(MoveTemp(InConnection))
{
	// Reset at lease rather than release because leasing holds FConnectionPool::Mutex, as does CancelCurrentRequests.
	Connection->bWantsCancel = false;
	Connection->bCancelBrokeCommand = false;
	Connection->bCanCancel = bInCanCancel;
	Connection->bIsReady = false;
}

FP4Connection::~FP4Connection()
{
	Connection->MarkReleased();
	Connection->bIsReady = true;
}

FConnectionPool::~FConnectionPool()
{
	FScopeLock Lock(&Mutex);

	for(TSharedPtr<FClientApiWrapper>& ConWrapper : P4Connections)
	{
		ConWrapper->bWantsCancel = true;
	}

	P4Connections.Reset();
}

TUniquePtr<FP4Connection> FConnectionPool::AcquireConnection(bool bCanCancel, const TCHAR* InCommandName, bool bGameThreadIsWaiting)
{
	const bool bForGameThread = IsInGameThread();
	const double DeadlineSeconds = bForGameThread || bGameThreadIsWaiting ? GameThreadConnectionDeadlineSeconds : WorkerConnectionDeadlineSeconds;
	const double StartTime = FPlatformTime::Seconds();
	const uint32 CancelRequestCountAtStart = CancelRequestCount;
	const uint32 ConnectSuccessCountAtStart = ConnectSuccessCount;
	const uint32 ConnectFailureCountAtStart = ConnectFailureCount;
	double PollSeconds = FirstConnectionPollSeconds;

	if (bCanCancel)
	{
		++CancellableWaiters;
	}
	ON_SCOPE_EXIT
	{
		if (bCanCancel)
		{
			--CancellableWaiters;
		}
	};

	TUniquePtr<FP4Connection> Connection = TryAcquireConnection(bCanCancel, bForGameThread);
	while (!Connection.IsValid())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(WaitForConnection);
		const double ElapsedSeconds = FPlatformTime::Seconds() - StartTime;
		if (bCanCancel && CancelRequestCount != CancelRequestCountAtStart)
		{
			UE_LOGF(LogSubmitToolP4, Log, "p4 %ls cancelled after waiting %.1fs for a connection.", InCommandName, ElapsedSeconds);
			return nullptr;
		}

		if (ShouldFailFast(bForGameThread))
		{
			UE_LOGF(LogSubmitToolP4, Error, "p4 %ls was not run: the p4 server is unreachable.", InCommandName);
			return nullptr;
		}

		if (ElapsedSeconds >= DeadlineSeconds)
		{
			MarkServerUnreachableIfConnectsFailed(bForGameThread, ConnectSuccessCountAtStart, ConnectFailureCountAtStart);
			UE_LOGF(LogSubmitToolP4, Error, "p4 %ls was not run: no p4 connection became available after %.1fs.", InCommandName, ElapsedSeconds);
			return nullptr;
		}

		const double WaitSeconds = FMath::Min(PollSeconds, DeadlineSeconds - ElapsedSeconds);
		if (bForGameThread && bDedicatedCreatePending)
		{
			// Wakes as soon as the create finishes instead of at the next poll.
			DedicatedCreateFinished->Wait(static_cast<uint32>(WaitSeconds * 1000.0));
		}
		else
		{
			// Sleeping waiters can occupy every worker; this frees one for the dedicated create the game thread is waiting for.
			LowLevelTasks::FOversubscriptionScope Oversubscription(bDedicatedCreatePending);
			FPlatformProcess::Sleep(static_cast<float>(WaitSeconds));
		}

		PollSeconds = FMath::Min(PollSeconds * ConnectionPollGrowthFactor, MaxConnectionPollSeconds);
		Connection = TryAcquireConnection(bCanCancel, bForGameThread);
	}

	// A cancel during the last wait or during an unlocked create would otherwise be missed, as it never reaches this lease.
	if (bCanCancel && CancelRequestCount != CancelRequestCountAtStart)
	{
		UE_LOGF(LogSubmitToolP4, Log, "p4 %ls cancelled while waiting for a connection.", InCommandName);
		return nullptr;
	}

	return Connection;
}

TUniquePtr<FP4Connection> FConnectionPool::TryAcquireConnection(bool bCanCancel, bool bForGameThread)
{
	// Declared before the lock so the connections are closed after it is released.
	TArray<TSharedPtr<FClientApiWrapper>> ConnectionsToClose;
	UE::TDynamicUniqueLock Lock(Mutex);

	ExtractConnectionsToClose(EConnectionCloseFilter::ExpiredOrDropped, ConnectionsToClose);

	if (bForGameThread)
	{
		if (TSharedPtr<FClientApiWrapper>* Dedicated = P4Connections.FindByPredicate([](const TSharedPtr<FClientApiWrapper>& InConnection) { return InConnection->bIsDedicated && InConnection->bIsReady; }))
		{
			return MakeUnique<FP4Connection>(Dedicated->ToSharedRef(), bCanCancel);
		}
	}

	if (TSharedPtr<FClientApiWrapper>* General = P4Connections.FindByPredicate([](const TSharedPtr<FClientApiWrapper>& InConnection) { return !InConnection->bIsDedicated && InConnection->bIsReady; }))
	{
		return MakeUnique<FP4Connection>(General->ToSharedRef(), bCanCancel);
	}

	if (FPlatformTime::Seconds() < NextConnectAttemptTime)
	{
		return nullptr;
	}

	if (bForGameThread)
	{
		// Init can block for the OS connect timeout, so the game thread never connects itself.
		const bool bHasDedicated = P4Connections.ContainsByPredicate([](const TSharedPtr<FClientApiWrapper>& InConnection) { return InConnection->bIsDedicated; });
		if (!bHasDedicated && !bDedicatedCreatePending)
		{
			StartBackgroundConnectionCreate(true);
		}
		return nullptr;
	}

	const int32 NumGeneralConnections = static_cast<int32>(Algo::CountIf(P4Connections, [](const TSharedPtr<FClientApiWrapper>& InConnection) { return !InConnection->bIsDedicated; }));
	if (NumGeneralConnections + PendingGeneralCreates >= MaxGeneralConnections)
	{
		return nullptr;
	}

	if (bServerUnreachable)
	{
		// The caller fails fast in this state, so it must not block in Init; the next command can use the result.
		StartBackgroundConnectionCreate(false);
		return nullptr;
	}

	UE_LOGF(LogSubmitToolP4Debug, Log, "Creating new p4 connection %d/%d.", NumGeneralConnections + PendingGeneralCreates + 1, MaxGeneralConnections);
	++PendingGeneralCreates;
	TSharedPtr<FClientApiWrapper> NewConnection;
	Lock.Unlock();
	{
		LowLevelTasks::FOversubscriptionScope Oversubscription;
		NewConnection = CreateConnection();
	}
	Lock.Lock();
	--PendingGeneralCreates;

	if (!NewConnection.IsValid())
	{
		OnConnectionCreateFailed();
		return nullptr;
	}

	OnConnectionCreateSucceeded();
	P4Connections.Add(NewConnection);
	return MakeUnique<FP4Connection>(NewConnection.ToSharedRef(), bCanCancel);
}

void FConnectionPool::StartBackgroundConnectionCreate(bool bDedicated)
{
	if (bDedicated)
	{
		DedicatedCreateFinished->Reset();
		bDedicatedCreatePending = true;
	}
	else
	{
		++PendingGeneralCreates;
	}

	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self = AsShared(), bDedicated]
	{
		TSharedPtr<FClientApiWrapper> NewConnection = Self->CreateConnection();

		FScopeLock Lock(&Self->Mutex);
		if (bDedicated)
		{
			Self->bDedicatedCreatePending = false;
		}
		else
		{
			--Self->PendingGeneralCreates;
		}

		ON_SCOPE_EXIT
		{
			if (bDedicated)
			{
				Self->DedicatedCreateFinished->Trigger();
			}
		};

		if (!NewConnection.IsValid())
		{
			Self->OnConnectionCreateFailed();
			return;
		}

		UE_LOGF(LogSubmitToolP4Debug, Log, "Created %ls p4 connection in the background.", bDedicated ? TEXT("dedicated game thread") : TEXT("general"));
		Self->OnConnectionCreateSucceeded();
		NewConnection->bIsDedicated = bDedicated;
		NewConnection->MarkReleased();
		Self->P4Connections.Add(MoveTemp(NewConnection));
	}, LowLevelTasks::ETaskPriority::High, UE::Tasks::EExtendedTaskPriority::None, UE::Tasks::ETaskFlags::DoNotRunInsideBusyWait);
}

void FConnectionPool::OnConnectionCreateFailed()
{
	++ConnectFailureCount;
	NextConnectAttemptTime = FMath::Max(NextConnectAttemptTime, FPlatformTime::Seconds() + ConnectFailureBackoffSeconds);
}

void FConnectionPool::OnConnectionCreateSucceeded()
{
	++ConnectSuccessCount;
	MarkServerReachable();
}

void FConnectionPool::MarkServerReachable()
{
	if (!bServerUnreachable)
	{
		return;
	}

	FScopeLock Lock(&Mutex);
	if (bServerUnreachable)
	{
		bServerUnreachable = false;
		UE_LOGF(LogSubmitToolP4, Display, "The p4 server is reachable again; p4 commands will run normally.");
	}
}

bool FConnectionPool::HasLeasedConnectionFor(bool bForGameThread) const
{
	return P4Connections.ContainsByPredicate([bForGameThread](const TSharedPtr<FClientApiWrapper>& InConnection)
	{
		return InConnection->bIsDedicated == bForGameThread && !InConnection->bIsReady;
	});
}

bool FConnectionPool::ShouldFailFast(bool bForGameThread) const
{
	if (!bServerUnreachable)
	{
		return false;
	}

	// A caller with one of its connections in use is waiting on a busy pool, not on the unreachable server.
	FScopeLock Lock(&Mutex);
	return !HasLeasedConnectionFor(bForGameThread);
}

void FConnectionPool::MarkServerUnreachableIfConnectsFailed(bool bForGameThread, uint32 InConnectSuccessCountAtStart, uint32 InConnectFailureCountAtStart)
{
	FScopeLock Lock(&Mutex);

	if (HasLeasedConnectionFor(bForGameThread))
	{
		return;
	}

	// A queued connect is not evidence; a failed connect or one stuck in Init is.
	const bool bNoConnectSucceeded = ConnectSuccessCount == InConnectSuccessCountAtStart;
	const double Now = FPlatformTime::Seconds();
	const bool bConnectHanging = InProgressConnectStartTimes.ContainsByPredicate([Now](double InStartTime) { return Now - InStartTime > HangingConnectSeconds; });
	const bool bConnectFailedOrHanging = ConnectFailureCount != InConnectFailureCountAtStart || bConnectHanging;
	if (bNoConnectSucceeded && bConnectFailedOrHanging && !bServerUnreachable)
	{
		bServerUnreachable = true;
		UE_LOGF(LogSubmitToolP4, Error, "The p4 server is unreachable; p4 commands will fail immediately until a connection succeeds.");
	}
}

void FConnectionPool::ExtractConnectionsToClose(EConnectionCloseFilter InFilter, TArray<TSharedPtr<FClientApiWrapper>>& OutConnectionsToClose)
{
	for (TArray<TSharedPtr<FClientApiWrapper>>::TIterator It = P4Connections.CreateIterator(); It; ++It)
	{
		FClientApiWrapper& ConWrapper = **It;
		if (!ConWrapper.bIsReady)
		{
			continue;
		}

		if (InFilter == EConnectionCloseFilter::AllIdle || ConWrapper.Connection->Dropped() == 1 || ConWrapper.HasBeenIdleFor(IdleConnectionTimeoutSeconds))
		{
			ConWrapper.bWantsCancel = true;
			OutConnectionsToClose.Add(MoveTemp(*It));
			It.RemoveCurrent();
		}
	}

	if (!OutConnectionsToClose.IsEmpty())
	{
		UE_LOGF(LogSubmitToolP4Debug, Log, "Closing %d idle p4 connection(s), %d remaining.", OutConnectionsToClose.Num(), P4Connections.Num());
	}
}

void FConnectionPool::CloseIdleConnections(EConnectionCloseFilter InFilter)
{
	TArray<TSharedPtr<FClientApiWrapper>> ConnectionsToClose;
	FScopeLock Lock(&Mutex);
	ExtractConnectionsToClose(InFilter, ConnectionsToClose);
}

bool FConnectionPool::OnIdleCheckTick(float DeltaTime)
{
	CloseIdleConnections(EConnectionCloseFilter::ExpiredOrDropped);
	return true;
}

void FConnectionPool::CancelCurrentRequests()
{
	FScopeLock Lock(&Mutex);
	++CancelRequestCount;
	for (int32 I = 0; I < P4Connections.Num(); ++I)
	{
		const TSharedPtr<FClientApiWrapper>& Connection = P4Connections[I];
		if (!Connection->bIsReady && Connection->bCanCancel)
		{
			UE_LOGF(LogSubmitToolP4Debug, Log, "Cancelling connection #%d.", I);
			Connection->bWantsCancel = true;
		}
	}
}

bool FConnectionPool::HasCancellableRequests() const
{
	if (CancellableWaiters > 0)
	{
		return true;
	}

	FScopeLock Lock(&Mutex);
	for (const TSharedPtr<FClientApiWrapper>& Connection : P4Connections)
	{
		if (!Connection->bIsReady && Connection->bCanCancel)
		{
			return true;
		}
	}

	return false;
}

TSharedPtr<FClientApiWrapper> FConnectionPool::CreateConnection()
{
	TUniquePtr<ClientApi> P4Client = MakeUnique<ClientApi>();
	FString Port;
	FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4Server, Port);
	P4Client->SetPort(TCHAR_TO_ANSI(*Port));
	P4Client->SetProg("SubmitTool");

	Error P4Error;
	const double ConnectStartTime = FPlatformTime::Seconds();
	{
		FScopeLock Lock(&Mutex);
		InProgressConnectStartTimes.Add(ConnectStartTime);
	}
	P4Client->Init(&P4Error);
	{
		FScopeLock Lock(&Mutex);
		InProgressConnectStartTimes.RemoveSingle(ConnectStartTime);
	}
	if(P4Error.Test())
	{
		StrBuf ErrorMsg;
		P4Error.Fmt(&ErrorMsg);
		if (bServerUnreachable)
		{
			// Already reported once when the server was marked unreachable.
			UE_LOGF(LogSubmitToolP4Debug, Log, "P4ERROR: Invalid connection to server: %s", ErrorMsg.Text());
		}
		else
		{
			UE_LOGF(LogSubmitToolP4, Error, "P4ERROR: Invalid connection to server.");
			UE_LOGF(LogSubmitToolP4, Error, "%s", ErrorMsg.Text());
		}
		return nullptr;
	}

	return MakeShared<FClientApiWrapper>(MoveTemp(P4Client));
}

FSubmitToolPerforce::FSubmitToolPerforce()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::FSubmitToolPerforce);
}

FSubmitToolPerforce::~FSubmitToolPerforce()
{
	OnUsersGetCallbacks.Clear();
	OnGroupsGetCallbacks.Clear();

	FTSTicker::RemoveTicker(TickHandle);
}

void FSubmitToolPerforce::InitializeParameters(const FSubmitToolParameters& InParameters)
{
	GroupsToExclude = InParameters.GeneralParameters.GroupsToExclude;

	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(Connections, &FConnectionPool::OnIdleCheckTick), IdleConnectionCheckIntervalSeconds);

	StartInitialStreamQuery();
}

void FSubmitToolPerforce::StartInitialStreamQuery()
{
	if (bInitialStreamQueryStarted)
	{
		return;
	}
	bInitialStreamQueryStarted = true;

	// Not the constructor: AsShared() is only available once MakeShared has returned, and this command needs the
	// keep-alive the others get.
	TSharedRef<FSCCommand> StreamCommand = MakeShared<FSCCommand>(TEXT("stream"), TArray<FString>{ TEXT("-o") });
	InitialStreamTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning(), StreamCommand]
	{
		// WaitForInitialStreamTask blocks the game thread on this result, so it gets the game thread deadline.
		StreamCommand->bSuccess = RunP4Command(*StreamCommand, DefaultFlags, true);
		return StreamCommand;
	});
}

void FSubmitToolPerforce::ParseStreamCommand(const FSCCommand& InCompletedCommand, const FString& InRequestedStream, bool bParseHierarchy)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::ParseStreamCommand);
	if (InCompletedCommand.bSuccess && InCompletedCommand.Values.Num() > 0 && InCompletedCommand.Values[0].Contains(TEXT("Stream")))
	{
		TUniquePtr<FSCCStream> Stream = MakeUnique<FSCCStream>(InCompletedCommand.Values[0][TEXT("Stream")], InCompletedCommand.Values[0][TEXT("Parent")], InCompletedCommand.Values[0][TEXT("Type")]);

		const FString Base = TEXT("Paths");
		size_t i = 1;
		FString PathsKey = FString::Printf(TEXT("%s%zu"), *Base, i);
		while (InCompletedCommand.Values[0].Contains(PathsKey))
		{
			FString Value = InCompletedCommand.Values[0][PathsKey];
			if (Value.StartsWith(TEXT("import")))
			{
				int32 Idx = Value.Find(TEXT("//"));
				if (Idx != INDEX_NONE)
				{
					Value = Value.RightChop(Value.Find(TEXT("//")));
				}

				while (!Value.EndsWith(TEXT("/")))
				{
					Value.RemoveAt(Value.Len() - 1);
				}

				Stream->AdditionalImportPaths.Add(Value);
			}

			++i;
			PathsKey = FString::Printf(TEXT("%s%zu"), *Base, i);
		}

		const FString Parent = Stream->Parent;

		if (!Streams.Contains(Stream->Name))
		{
			if (bParseHierarchy && !StreamHierarchy.ContainsByPredicate([&Stream](const FSCCStream* InStream) { return InStream->Name.Equals(Stream->Name, ESearchCase::IgnoreCase); }))
			{
				StreamHierarchy.Insert(Stream.Get(), 0);
			}

			Streams.Add(Stream->Name, MoveTemp(Stream));
		}

		if (bParseHierarchy && !Parent.IsEmpty() && !Parent.Equals(TEXT("none")))
		{
			ParseStreamCommand(RunSyncCommand(TEXT("stream"), { TEXT("-o"), Parent }), Parent, bParseHierarchy);
		}
	}
	else if (!InCompletedCommand.bSuccess && (InCompletedCommand.bDroppedConnection || !InCompletedCommand.Results.HasErrors()))
	{
		// No connection in time or a dropped one is not the server's answer: nothing is recorded, so the next lookup asks again.
		UE_LOGF(LogSubmitToolP4Debug, Log, "The stream query for '%ls' got no answer from the server.", InRequestedStream.IsEmpty() ? TEXT("the current client") : *InRequestedStream);
	}
	else
	{
		TUniquePtr<FSCCStream> Stream = MakeUnique<FSCCStream>(TEXT("Invalid"), FString(), TEXT("Invalid"));

		if (!InRequestedStream.IsEmpty())
		{
			if (!Streams.Contains(InRequestedStream))
			{
				Streams.Add(InRequestedStream, MoveTemp(Stream));
			}
		}
		else if (!Streams.Contains(TEXT("Invalid")))
		{
			StreamHierarchy.Add(Stream.Get());
			Streams.Add(TEXT("Invalid"), MoveTemp(Stream));
		}
	}
}


void FSubmitToolPerforce::GetUsers(const FOnUsersGet::FDelegate& Callback)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetUsers);

	if (CachedUsersArray.Num())
	{
		Callback.ExecuteIfBound(CachedUsersArray);
		return;
	}

	OnUsersGetCallbacks.Add(Callback);

	if (!bUserTaskIsRunning)
	{
		bUserTaskIsRunning = true;
		RunCommand(TEXT("users"), {}, FOnSCCCommandComplete::CreateLambda(
			[this](const FSCCommand& Cmd)
			{
				for (const TMap<FString, FString>& Record : Cmd.Values)
				{
					if (Record.Contains("User"))
					{
						TSharedPtr<FUserData> User = MakeShared<FUserData>(Record[TEXT("User")], Record[TEXT("FullName")], Record[TEXT("Email")]);
						CachedUsersArray.Add(User);
						CachedUsers.Add(User->Username, User);
					}
				}

				LoadRecentUsers();

				OnUsersGetCallbacks.Broadcast(CachedUsersArray);
				OnUsersGetCallbacks.Clear();
				bUserTaskIsRunning = false;
			}
		));
	}
}

void FSubmitToolPerforce::LoadRecentUsers()
{
	const TUniquePtr<FAES::FAESKey>& Key = FCredentialsService::GetEncryptionKey();

	if(!Key.IsValid())
	{
		return;
	}

	FString RecentUsersString;

	const FString FilePath = GetRecentUsersFilepath();
	if(IFileManager::Get().FileExists(*FilePath))
	{
		FArchive* File = IFileManager::Get().CreateFileReader(*FilePath);

		if(File != nullptr)
		{
			int32 Version;
			*File << Version;

			// Check Versions here
			if(Version != RecentUsersDatVersion)
			{
				UE_LOGF(LogSubmitToolDebug, Warning, "Unexpected Recent Users Version, aborting issues loading.");
				File->Close();
				delete File;
				File = nullptr;
				return;
			}

			int32 PaddedLength;
			int32 LengthWithoutPadding;

			*File << PaddedLength;
			*File << LengthWithoutPadding;

			TArray<uint8> DeserializedBytes;
			DeserializedBytes.SetNum(PaddedLength);
			File->Serialize(DeserializedBytes.GetData(), PaddedLength);

			FAES::DecryptData(DeserializedBytes.GetData(), DeserializedBytes.Num(), *Key);

			RecentUsersString = BytesToString(DeserializedBytes.GetData(), LengthWithoutPadding);

			File->Close();
			delete File;
			File = nullptr;
		}
		else
		{
			UE_LOGF(LogSubmitTool, Warning, "Could not read file '%ls'.", *FilePath);
		}
	}
	else
	{
		UE_LOGF(LogSubmitToolDebug, Log, "File %ls does not exists, no recent users were loaded", *FilePath);
	}

	TArray<FString> Usernames;
	RecentUsersString.ParseIntoArray(Usernames, TEXT(";"));

	RecentUsers.Empty();
	for(FString& Username : Usernames)
	{
		if(const TSharedPtr<FUserData>* User = CachedUsers.Find(Username))
		{
			RecentUsers.Add(*User);
		}
	}
}

TSharedPtr<FUserData> FSubmitToolPerforce::GetUserDataFromCache(const FString& Username) const
{
	if(CachedUsers.Contains(Username))
	{
		return CachedUsers[Username];
	}
	return nullptr;
}

void FSubmitToolPerforce::SaveRecentUsers()
{
	const FString RecentUsersString = FString::JoinBy(RecentUsers, TEXT(";"), [](const TSharedPtr<FUserData>& User) { return User->Username; });
	const TUniquePtr<FAES::FAESKey>& Key = FCredentialsService::GetEncryptionKey();

	const FString FilePath = GetRecentUsersFilepath();
	FArchive* File = IFileManager::Get().CreateFileWriter(*FilePath, EFileWrite::FILEWRITE_EvenIfReadOnly);

	if(File == nullptr)
	{
		UE_LOGF(LogSubmitTool, Warning, "Could not create file '%ls'.", *FilePath);
		return;
	}

	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(RecentUsersString.Len());
	StringToBytes(RecentUsersString, Bytes.GetData(), RecentUsersString.Len());

	int32 ActualLength = Bytes.Num();

	int32 NumBytesEncrypted = Align(Bytes.Num(), FAES::AESBlockSize);
	Bytes.SetNum(NumBytesEncrypted);
	FAES::EncryptData(Bytes.GetData(), Bytes.Num(), *Key);

	int32 Version = RecentUsersDatVersion;
	*File << Version;

	*File << NumBytesEncrypted;
	*File << ActualLength;

	File->Serialize(Bytes.GetData(), Bytes.Num());

	File->Close();
	delete File;
	File = nullptr;
}

const TArray<TSharedPtr<FUserData>>& FSubmitToolPerforce::GetRecentUsers() const
{
	return RecentUsers;
}

void FSubmitToolPerforce::AddRecentUser(TSharedPtr<FUserData>& User)
{
	if(RecentUsers.Contains(User))
	{
		// Remove so we can push the user to the top
		RecentUsers.Remove(User);
	}

	if(RecentUsers.Num() >= MaxRecentUsers)
	{
		RecentUsers.RemoveAt(MaxRecentUsers - 1);
	}

	RecentUsers.EmplaceAt(0, User);
	SaveRecentUsers();
}

const FString FSubmitToolPerforce::GetRecentUsersFilepath() const
{
	return FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), TEXT("SubmitTool"), TEXT("recent_users.dat"));
}

void FSubmitToolPerforce::GetGroups(const FOnGroupsGet::FDelegate& Callback)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetGroups);

	if (!CachedGroupsArray.IsEmpty())
	{
		Callback.ExecuteIfBound(CachedGroupsArray);
		return;
	}

	OnGroupsGetCallbacks.Add(Callback);

	if(!bGroupTaskIsRunning)
	{
		bGroupTaskIsRunning = true;
		UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[this, Self = KeepAliveWhileRunning()] {
				++ActiveCommands;
				ON_SCOPE_EXIT { --ActiveCommands; };

				TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetGroups);
				TUniquePtr<FP4Connection> Connection = Connections->AcquireConnection(true, TEXT("groups"));
				if(!Connection.IsValid())
				{
					bGroupTaskIsRunning = false;
					UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning()]() mutable
					{
						LoadRecentGroups();
						bGroupTaskIsRunning = false;
						OnGroupsGetCallbacks.Broadcast(CachedGroupsArray);
						OnGroupsGetCallbacks.Clear();
					}, LowLevelTasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);
					return false;
				}

				ClientApi& P4Client = Connection->GetConnection();

				FString UserName;
				FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4User, UserName);
				P4Client.SetUser(TCHAR_TO_ANSI(*UserName));

				FString Client;
				FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4Client, Client);
				P4Client.SetClient(TCHAR_TO_ANSI(*Client));

				P4Client.SetProtocol("tag", "");


				class FGroupsClientUser : public FSTClientUser
				{
					public:
					FGroupsClientUser(FSCCommand& InCommand, EP4ClientUserFlags InFlags, TArray<TSharedPtr<FString>>& OutGroupsArray, const TArray<FString>& InGroupsToExclude)
					: FSTClientUser(InCommand, InFlags), GroupsArray(OutGroupsArray), ExcludedGroups(InGroupsToExclude)
					{}

					virtual void OutputStat(StrDict* VarList) override
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(FGroupsClientUser::OutputStat);
						StrRef Var, Value;

						FString Group;
						int32 FoundKeys = 0;
						bool bIsSubGroup = false;
						// Iterate over each variable and add to records
						for (int32 Index = 0; FoundKeys < 2 && VarList->GetVar(Index, Var, Value); Index++)
						{
							if (Var == "isSubGroup")
							{
								bIsSubGroup = Value != "0";
								++FoundKeys;
							}
							else if (Var == "group")
							{
								Group = TO_TCHAR(Value.Text(), IsUnicodeServer());
								++FoundKeys;
							}
						}

						if (bIsSubGroup || Group.IsEmpty())
						{
							return;
						}

						if (GroupsArray.ContainsByPredicate([&Group](const TSharedPtr<FString>& InStr) { return InStr->Equals(Group, ESearchCase::IgnoreCase); }))
						{
							return;
						}

						for (const FString& Filter : ExcludedGroups)
						{
							if (Group.StartsWith(Filter))
							{
								return;
							}
						}

						GroupsArray.Add(MakeShared<FString>(Group));
					}

					TArray<TSharedPtr<FString>>& GroupsArray;
					const TArray<FString> ExcludedGroups;
				};

				TArray<TSharedPtr<FString>> GroupsResults;

				FSCCommand Command;
				FGroupsClientUser P4User(Command, bIsUnicodeServer ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None, GroupsResults, GroupsToExclude);

				{
					TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::RunP4Command_groups);
					UE_LOGF(LogSubmitToolP4Debug, Log, "Running command: p4 -p %ls -u %ls -c %ls -ztag groups", TO_TCHAR(P4Client.GetPort().Text(), bIsUnicodeServer), *UserName, *Client);
					P4Client.Run("groups", &P4User);
				}

				const bool bDropped = P4Client.Dropped() != 0;
				const bool bWasCancelled = Connection->WasCancelled();
				Connection.Reset();
				if (!bDropped)
				{
					Connections->MarkServerReachable();
				}
				else if (!bWasCancelled)
				{
					Connections->CloseIdleConnections(EConnectionCloseFilter::AllIdle);
				}

				for(const FText& Msg : Command.Results.InfoMessages)
				{
					UE_LOGF(LogSubmitToolP4Debug, Verbose, "p4 groups: %ls", *Msg.ToString());
				}

				if(Command.Results.HasErrors())
				{
					for(const FText& Error : Command.Results.ErrorMessages)
					{
						UE_LOGF(LogSubmitToolP4, Error, "p4 groups: %ls", *Error.ToString());
					}
				}

				UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning(), GroupsResults = MoveTemp(GroupsResults)]() mutable
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetGroups_Broadcast);
					CachedGroupsArray = MoveTemp(GroupsResults);
					LoadRecentGroups();
					bGroupTaskIsRunning = false;
					OnGroupsGetCallbacks.Broadcast(CachedGroupsArray);
					OnGroupsGetCallbacks.Clear();
				}, LowLevelTasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);

				return !Command.Results.HasErrors();
			});
	}
}

void FSubmitToolPerforce::LoadRecentGroups()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::LoadRecentGroups);
	const TUniquePtr<FAES::FAESKey>& Key = FCredentialsService::GetEncryptionKey();

	if(!Key.IsValid())
	{
		return;
	}

	FString RecentGroupsString;

	const FString FilePath = GetRecentGroupsFilepath();
	if(IFileManager::Get().FileExists(*FilePath))
	{
		FArchive* File = IFileManager::Get().CreateFileReader(*FilePath);

		if(File != nullptr)
		{
			int32 Version;
			*File << Version;

			// Check Versions here
			if(Version != RecentGroupsDatVersion)
			{
				UE_LOGF(LogSubmitToolDebug, Warning, "Unexpected Recent Groups Version, aborting issues loading.");
				File->Close();
				delete File;
				File = nullptr;
				return;
			}

			int32 PaddedLength;
			int32 LengthWithoutPadding;

			*File << PaddedLength;
			*File << LengthWithoutPadding;

			TArray<uint8> DeserializedBytes;
			DeserializedBytes.SetNum(PaddedLength);
			File->Serialize(DeserializedBytes.GetData(), PaddedLength);

			FAES::DecryptData(DeserializedBytes.GetData(), DeserializedBytes.Num(), *Key);

			RecentGroupsString = BytesToString(DeserializedBytes.GetData(), LengthWithoutPadding);

			File->Close();
			delete File;
			File = nullptr;
		}
		else
		{
			UE_LOGF(LogSubmitTool, Warning, "Could not read file '%ls'.", *FilePath);
		}
	}
	else
	{
		UE_LOGF(LogSubmitToolDebug, Log, "File %ls does not exists, no recent groups were loaded", *FilePath);
	}

	TArray<FString> GroupNames;
	RecentGroupsString.ParseIntoArray(GroupNames, TEXT(";"));

	RecentGroups.Empty();
	for(FString& Name : GroupNames)
	{
		if(const TSharedPtr<FString>* Group = CachedGroupsArray.FindByPredicate([&Name](TSharedPtr<FString>& InStr) { return InStr->Equals(Name, ESearchCase::IgnoreCase); }))
		{
			RecentGroups.Add(*Group);
		}
	}
}

void FSubmitToolPerforce::SaveRecentGroups()
{
	const FString RecentGroupsString = FString::JoinBy(RecentGroups, TEXT(";"), [](const TSharedPtr<FString>& Group) { return *Group; });
	const TUniquePtr<FAES::FAESKey>& Key = FCredentialsService::GetEncryptionKey();

	const FString FilePath = GetRecentGroupsFilepath();
	FArchive* File = IFileManager::Get().CreateFileWriter(*FilePath, EFileWrite::FILEWRITE_EvenIfReadOnly);

	if(File == nullptr)
	{
		UE_LOGF(LogSubmitTool, Warning, "Could not create file '%ls'.", *FilePath);
		return;
	}

	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(RecentGroupsString.Len());
	StringToBytes(RecentGroupsString, Bytes.GetData(), RecentGroupsString.Len());

	int32 ActualLength = Bytes.Num();

	int32 NumBytesEncrypted = Align(Bytes.Num(), FAES::AESBlockSize);
	Bytes.SetNum(NumBytesEncrypted);
	FAES::EncryptData(Bytes.GetData(), Bytes.Num(), *Key);

	int32 Version = RecentGroupsDatVersion;
	*File << Version;

	*File << NumBytesEncrypted;
	*File << ActualLength;

	File->Serialize(Bytes.GetData(), Bytes.Num());

	File->Close();
	delete File;
	File = nullptr;
}

const TArray<TSharedPtr<FString>>& FSubmitToolPerforce::GetRecentGroups() const
{
	return RecentGroups;
}

void FSubmitToolPerforce::AddRecentGroup(TSharedPtr<FString>& Group)
{
	if(RecentGroups.Contains(Group))
	{
		// Remove so we can push the user to the top
		RecentGroups.Remove(Group);
	}

	if(RecentGroups.Num() >= MaxRecentGroups)
	{
		RecentGroups.RemoveAt(MaxRecentGroups - 1);
	}

	RecentGroups.EmplaceAt(0, Group);
	SaveRecentGroups();
}

const FString FSubmitToolPerforce::GetRecentGroupsFilepath() const
{
	return FPaths::Combine(FSubmitToolCoreUtils::GetLocalAppDataPath(), TEXT("SubmitTool"), TEXT("recent_groups.dat"));
}

UE::Tasks::TTask<bool> FSubmitToolPerforce::DownloadFiles(TArray<FString>&& FilePaths, TSharedPtr<TMap<FString, FSharedBuffer>> OutFileBuffers, bool bSilentErrors)
{
	FilePaths.Insert(TEXT("-q"), 0);
	TSharedRef<FSCCommand> Command = MakeShared<FSCCommand>(TEXT("print"), MoveTemp(FilePaths));
	Command->Config.bCollectData = true;
	Command->Config.bSilentErrors = bSilentErrors;
	Command->Config.bCanCancel = false;
	return UE::Tasks::Launch(UE_SOURCE_LOCATION, [this, Self = KeepAliveWhileRunning(), Command, OutFileBuffers]
	{
		if (RunCommandInternal(*Command) || Command->Data.Num() != 0)
		{
			if (OutFileBuffers != nullptr)
			{
				*OutFileBuffers = MoveTemp(Command->Data);
			}
			return true;
		}
		return false;
	});
}

void FSubmitToolPerforce::GetUsersAndGroups(const FOnUsersAndGroupsGet::FDelegate& Callback)
{
	OnUsersAndGroupsGetCallbacks.Add(Callback);

	auto OnUsersAndGroupsReady = [this]() {
		if(bUsersReady && bGroupsReady)
		{
			OnUsersAndGroupsGetCallbacks.Broadcast(CachedUsersArray, CachedGroupsArray);
			OnUsersAndGroupsGetCallbacks.Clear();

		}
	};

	GetUsers(FOnUsersGet::FDelegate::CreateLambda([OnUsersAndGroupsReady, this](TArray<TSharedPtr<FUserData>>&) { bUsersReady = true; OnUsersAndGroupsReady(); }));
	GetGroups(FOnGroupsGet::FDelegate::CreateLambda([OnUsersAndGroupsReady, this](TArray<TSharedPtr<FString>>&) { bGroupsReady = true; OnUsersAndGroupsReady(); }));
}

bool FSubmitToolPerforce::RunCommandInternal(FSCCommand& Command)
{
	EP4ClientUserFlags Flags = DefaultFlags;
	if (Command.Config.bSilentErrors)
	{
		Flags |= EP4ClientUserFlags::SilentErrors;
	}

	if (Command.Config.bCollectData)
	{
		Flags |= EP4ClientUserFlags::CollectData;
	}

	bool bConnectionDropped = false;
	const bool bSuccess = RunP4Command(Command, Flags, false, &bConnectionDropped);

	// Unrequested drops are usually a stale pooled connection after a network change. Only read-only commands are retried,
	// a write may have been applied by the server before the connection dropped.
	static const TSet<FString> ReadOnlyCommands = { TEXT("describe"), TEXT("opened"), TEXT("where"), TEXT("fstat"), TEXT("print"), TEXT("diff"), TEXT("users") };
	if (!bConnectionDropped || !ReadOnlyCommands.Contains(Command.Command))
	{
		return bSuccess;
	}

	UE_LOGF(LogSubmitToolP4Debug, Log, "Retrying p4 %ls after a dropped connection", *Command.Command);
	Command.Values.Reset();
	Command.Results = FSCResultInfo();
	Command.Data.Reset();
	Command.bDroppedConnection = false;
	return RunP4Command(Command, Flags);
}

const TArray<FSCCStream*>& FSubmitToolPerforce::GetClientStreams() const
{
	return StreamHierarchy;
}

const FSCCStream* FSubmitToolPerforce::GetSCCStream(const FString& InStreamName)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetSCCStream);
	for (int32 I = 0; I < 2; ++I)
	{
		if (TUniquePtr<FSCCStream>* Stream = Streams.Find(InStreamName))
		{
			return Stream->Get();
		}
		if (I == 0)
		{
			ParseStreamCommand(RunSyncCommand(TEXT("stream"), { TEXT("-o"), InStreamName }), InStreamName, false);
		}
	}
	return nullptr;
}

void FSubmitToolPerforce::WaitForInitialStreamTask()
{
	if (InitialStreamTask.IsValid())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::WaitForInitialStreamTask);
		ParseStreamCommand(*InitialStreamTask.GetResult());
		InitialStreamTask = {};
	}
}

const FString FSubmitToolPerforce::GetRootStreamName()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetRootStreamName);
	WaitForInitialStreamTask();
	for (int32 I = 0; I < 2; ++I)
	{
		if (StreamHierarchy.Num() > 0)
		{
			return StreamHierarchy[0]->Name;
		}
		if (I == 0)
		{
			ParseStreamCommand(RunSyncCommand(TEXT("stream"), { TEXT("-o") }));
		}
	}
	return FString();
}

UE::Tasks::TTask<FString> FSubmitToolPerforce::GetStartupStreamKey()
{
	StartInitialStreamQuery();
	if (!InitialStreamTask.IsValid())
	{
		return UE::Tasks::MakeCompletedTask<FString>();
	}
	// Reads the result without parsing it: StreamHierarchy belongs to the thread that calls GetCurrentStreamName.
	return UE::Tasks::Launch(UE_SOURCE_LOCATION, [Query = InitialStreamTask]() mutable
	{
		const FSCCommand& Command = *Query.GetResult();
		const FString* Stream = (Command.bSuccess && Command.Values.Num() > 0) ? Command.Values[0].Find(TEXT("Stream")) : nullptr;
		return Stream != nullptr ? *Stream : FString();
	}, UE::Tasks::Prerequisites(InitialStreamTask));
}

const FString FSubmitToolPerforce::GetCurrentStreamName()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetCurrentStreamName);
	WaitForInitialStreamTask();
	for (int32 I = 0; I < 2; ++I)
	{
		if (StreamHierarchy.Num() > 0)
		{
			return StreamHierarchy.Last()->Name;
		}
		if (I == 0)
		{
			ParseStreamCommand(RunSyncCommand(TEXT("stream"), { TEXT("-o") }));
		}
	}
	return FString();
}

int32 FSubmitToolPerforce::GetDepotStreamDepth(const FString& InDepotName)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FSubmitToolPerforce::GetDepotStreamDepth);
	for (int32 I = 0; I < 2; ++I)
	{
		if (int32* StreamDepth = DepotStreamDepths.Find(InDepotName))
		{
			return *StreamDepth;
		}
		if (I == 0)
		{
			FSCCommand Cmd = RunSyncCommand(TEXT("depot"), { TEXT("-o"), InDepotName });

			if (Cmd.bSuccess && Cmd.Values.Num() > 0)
			{
				if (const FString* StreamDepth = Cmd.Values[0].Find(TEXT("StreamDepth")))
				{
					int32 Depth = 0;
					for (int32 j = 2; j < StreamDepth->Len(); ++j)
					{
						if ((*StreamDepth)[j] == TCHAR('/'))
						{
							Depth++;
						}
					}

					DepotStreamDepths.Add(InDepotName, Depth);
				}
			}
		}
	}
	return 0;
}

FAuthTicket FSubmitToolPerforce::GetAuthTicket()
{
	// Captured by RunP4Command on its task thread, so this never acquires a connection.
	FScopeLock Lock(&TicketMutex);
	if(!P4Ticket.IsValid())
	{
		UE_LOGF(LogSubmitToolP4, Warning, "Auth ticket requested before any p4 command has populated it.");
	}

	return P4Ticket;
}

void FSubmitToolPerforce::CacheAuthTicket(ClientApi& InClient)
{
	const StrPtr& Username = InClient.GetUser();
	const StrPtr& Ticket = InClient.GetPassword();
	FAuthTicket Captured(TO_TCHAR(Username.Text(), bIsUnicodeServer), TO_TCHAR(Ticket.Text(), bIsUnicodeServer));

	// Refreshed rather than latched, so a ticket that changes mid session is picked up.
	if(!Captured.IsValid())
	{
		return;
	}

	FScopeLock Lock(&TicketMutex);
	P4Ticket = MoveTemp(Captured);
}

void FSubmitToolPerforce::RequestCancel()
{
	Connections->CancelCurrentRequests();
}

bool FSubmitToolPerforce::CanCancel() const
{
	return Connections->HasCancellableRequests();
}

bool FSubmitToolPerforce::IsBusy() const
{
	return ActiveCommands != 0;
}

bool FSubmitToolPerforce::RunP4Command(FSCCommand& Command, EP4ClientUserFlags CmdFlags, bool bGameThreadIsWaiting, bool* OutConnectionDropped)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*FString::Printf(TEXT("FSubmitToolPerforce::RunP4Command_%s"), *Command.Command));

	CmdFlags |= bIsUnicodeServer ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;

	// Counted before acquiring so commands queued for a connection also report busy.
	++ActiveCommands;
	ON_SCOPE_EXIT { --ActiveCommands; };

	TUniquePtr<FP4Connection> Connection = Connections->AcquireConnection(Command.Config.bCanCancel, *Command.Command, bGameThreadIsWaiting);
	if(!Connection.IsValid())
	{
		return false;
	}

	ClientApi& P4Client = Connection->GetConnection();
	TStringBuilder<128> ShortCommand;
	TStringBuilder<512> FullCommand;
	ShortCommand.Append(TEXT("p4 "));
	FullCommand.Append(TEXT("p4 -p "));
	FullCommand.Append(TO_TCHAR(P4Client.GetPort().Text(), bIsUnicodeServer));

	if(EnumHasAnyFlags(CmdFlags, EP4ClientUserFlags::UseUser))
	{
		FString UserName;
		FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4User, UserName);
		P4Client.SetUser(TCHAR_TO_ANSI(*UserName));

		FullCommand.Append(TEXT(" -u ") + UserName);
	}

	if(EnumHasAnyFlags(CmdFlags, EP4ClientUserFlags::UseClient))
	{
		FString Client;
		FCmdLineParameters::Get().GetValue(FSubmitToolCmdLine::P4Client, Client);
		P4Client.SetClient(TCHAR_TO_ANSI(*Client));

		FullCommand.Append(TEXT(" -c ") + Client);
	}

	if(EnumHasAnyFlags(CmdFlags, EP4ClientUserFlags::UseZTag))
	{
		P4Client.SetProtocol("tag", "");
		FullCommand.Append(TEXT(" -ztag "));
	}

	ShortCommand.Append(Command.Command);
	FullCommand.Append(Command.Command);

	int32 ArgC = Command.Args.Num();
	UTF8CHAR** ArgV = new UTF8CHAR * [ArgC];
	for(int32 Index = 0; Index < ArgC; Index++)
	{
		if(bIsUnicodeServer)
		{
			FTCHARToUTF8 UTF8String(*Command.Args[Index]);
			ArgV[Index] = new UTF8CHAR[UTF8String.Length() + 1];
			FMemory::Memcpy(ArgV[Index], UTF8String.Get(), UTF8String.Length() + 1);
		}
		else
		{
			ArgV[Index] = new UTF8CHAR[Command.Args[Index].Len() + 1];
			FMemory::Memcpy(ArgV[Index], TCHAR_TO_ANSI(*Command.Args[Index]), Command.Args[Index].Len() + 1);
		}

		ShortCommand.Append(TEXT(" "));
		ShortCommand.Append(Command.Args[Index]);
		FullCommand.Append(TEXT(" "));
		FullCommand.Append(Command.Args[Index]);
	}

	P4Client.SetArgv(ArgC, (char**)ArgV);
	FSTClientUser P4User(Command, CmdFlags);

	UE_LOGF(LogSubmitToolP4Debug, Log, "Running command: %ls", *FullCommand);
	P4Client.Run(FROM_TCHAR(*Command.Command, bIsUnicodeServer), &P4User);

	if (P4Client.Dropped())
	{
		UE_LOGF(LogSubmitToolP4Debug, Log, "P4 connection dropped: %ls", *Command.Command);
		Command.bDroppedConnection = true;
	}

	if (!Command.bDroppedConnection)
	{
		CacheAuthTicket(P4Client);
	}

	const bool bWasCancelled = Connection->WasCancelled();
	Connection.Reset();
	if (!Command.bDroppedConnection)
	{
		Connections->MarkServerReachable();
	}
	else if (!bWasCancelled)
	{
		// A drop nobody requested usually means the network or server changed, so the other idle connections are likely dead too.
		Connections->CloseIdleConnections(EConnectionCloseFilter::AllIdle);
		if (OutConnectionDropped != nullptr)
		{
			*OutConnectionDropped = true;
		}
	}

	for(const FText& Msg : Command.Results.InfoMessages)
	{
		UE_LOGF(LogSubmitToolP4Debug, Log, "%ls: %ls", *FullCommand, *Msg.ToString());
	}

	if(Command.Results.HasErrors())
	{
		for(const FText& Error : Command.Results.ErrorMessages)
		{
			if (EnumHasAnyFlags(CmdFlags, EP4ClientUserFlags::SilentErrors))
			{
				UE_LOGF(LogSubmitToolP4Debug, Error, "%ls: %ls", *FullCommand, *Error.ToString());
			}
			else
			{
				UE_LOGF(LogSubmitToolP4Debug, Error, "%ls: %ls", *FullCommand, *Error.ToString());
				UE_LOGF(LogSubmitToolP4, Error, "%ls: %ls", *ShortCommand, *Error.ToString());
			}
		}
	}

	Command.Data = P4User.ReleaseData();

	// Free arguments
	for(int32 Index = 0; Index < ArgC; Index++)
	{
		delete[] ArgV[Index];
	}
	delete[] ArgV;

	return !Command.Results.HasErrors() && !Command.bDroppedConnection;
}
