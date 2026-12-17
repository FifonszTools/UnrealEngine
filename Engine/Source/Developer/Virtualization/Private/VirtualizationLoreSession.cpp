// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VirtualizationLoreSession.h"

#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Logging/LogMacros.h"
#include "LoreArgs.h"
#include "LoreCoreAPI.h"
#include "LoreEvents.h"
#include "LoreResult.h"
#include "LoreTypes.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Modules/ModuleManager.h"
#include "Virtualization/VirtualizationSystem.h"

#include <atomic>

namespace UE::Virtualization
{

namespace Private
{

namespace
{
// The remote answers an unknown lookup key with 79 and an unknown read with 80; a local store answers 80 for both.
constexpr int32 LoreMutableKeyNotFound = 79;
constexpr int32 LoreAddressNotFound = 80;
// What a store with more work than it can take answers, for an item or for the call.
constexpr int32 LoreSlowDown = 31;

bool IsLoreNotFound(int32 ErrorCode)
{
	return ErrorCode == LoreMutableKeyNotFound || ErrorCode == LoreAddressNotFound;
}

/** Lower case, without the trailing dot of a fully qualified name. */
void NormalizeLoreHostName(FString& Name)
{
	Name.TrimStartAndEndInline();
	Name.ToLowerInline();
	while (Name.EndsWith(TEXT(".")))
	{
		Name.LeftChopInline(1);
	}
}
}

FLoreStorageKey MakeLoreStorageKey(const FIoHash& Id)
{
	const FIoHash::ByteArray& IdBytes = Id.GetBytes();
	FLoreStorageKey Result;
	// Stores overwrite one of bytes 0-2 with the key type; the copy keeps the whole id intact.
	FMemory::Memcpy(Result.Key, IdBytes, 3);
	FMemory::Memcpy(Result.Key + 3, IdBytes, sizeof(IdBytes));
	FMemory::Memcpy(Result.Key + 23, LorePayloadKeyTag, sizeof(LorePayloadKeyTag));
	Result.Key[27] = LorePayloadKeyFormatVersion;
	FMemory::Memcpy(Result.Context, LorePayloadContext, sizeof(LorePayloadContext));
	return Result;
}

bool ForEachLoreBatch(int32 Num, int32 BatchSize, TFunctionRef<bool(int32 Start, int32 Count)> Batch)
{
	int32 Start = 0;
	do
	{
		const int32 Count = FMath::Min(BatchSize, Num - Start);
		if (!Batch(Start, Count))
		{
			return false;
		}
		Start += Count;
	} while (Start < Num);
	return true;
}

bool FLoreItemAssembly::Begin(uint64 InSize)
{
	if (InSize > MaxItemSize)
	{
		Reason = FString::Printf(TEXT("announced item size %llu exceeds the %llu byte limit"), InSize, MaxItemSize);
		bBad = true;
		return false;
	}
	// A repeated header restarts the item: parts recorded before it must not count.
	Data.Reset();
	Size = InSize;
	bBegun = true;
	return true;
}

bool FLoreItemAssembly::AddPart(uint64 Offset, TConstArrayView<uint8> Bytes)
{
	const uint64 Have = StaticCast<uint64>(Data.Num());
	if (!bBegun || bBad || Bytes.IsEmpty() || Offset != Have || StaticCast<uint64>(Bytes.Num()) > Size - Have)
	{
		bBad = true;
		return false;
	}
	Data.Append(Bytes.GetData(), Bytes.Num());
	return true;
}

bool FLoreItemAssembly::IsComplete() const
{
	return bBegun && !bBad && StaticCast<uint64>(Data.Num()) == Size;
}

FSharedBuffer FLoreItemAssembly::MoveToShared()
{
	Data.Shrink();
	return MakeSharedBufferFromArray(MoveTemp(Data));
}

FLoreLookupAnswers::FLoreLookupAnswers(int32 NumItems)
{
	Status.Init(ELoreItemStatus::Error, NumItems);
	Answered.Init(false, NumItems);
}

void FLoreLookupAnswers::OnItemComplete(uint64 ItemId, int32 ErrorCode, bool bValueIsZero)
{
	if (ItemId >= StaticCast<uint64>(Status.Num()))
	{
		return;
	}
	const int32 Index = StaticCast<int32>(ItemId);
	if (Answered[Index])
	{
		return;
	}
	Answered[Index] = true;
	++NumAnswered;
	bAnyItemError |= ErrorCode != 0;
	bAnyItemOverloaded |= ErrorCode == LoreSlowDown;

	ELoreItemStatus& Item = Status[Index];
	if (ErrorCode == 0)
	{
		Item = bValueIsZero ? ELoreItemStatus::NotFound : ELoreItemStatus::Found;
	}
	else if (IsLoreNotFound(ErrorCode))
	{
		Item = ELoreItemStatus::NotFound;
	}
}

bool FLoreLookupAnswers::IsCallFailure(int32 CallStatus) const
{
	return NumAnswered < Status.Num() || (CallStatus != 0 && !bAnyItemError);
}

bool FLoreLookupAnswers::IsOverloaded(int32 CallStatus) const
{
	return bAnyItemOverloaded || CallStatus == LoreSlowDown;
}

FLoreReadAnswers::FLoreReadAnswers(int32 NumItems)
{
	Status.Init(ELoreItemStatus::Error, NumItems);
	Data.Init(FSharedBuffer(), NumItems);
	Assemblies.SetNum(NumItems);
	Answered.Init(false, NumItems);
}

void FLoreReadAnswers::OnHeader(uint64 ItemId, uint64 Size)
{
	// The header announces the size before any data; a part outside it is refused.
	if (ItemId < StaticCast<uint64>(Assemblies.Num()) && !Answered[StaticCast<int32>(ItemId)])
	{
		FLoreItemAssembly& Assembly = Assemblies[StaticCast<int32>(ItemId)];
		if (!Assembly.Begin(Size))
		{
			UE_LOGF(LogVirtualization, Warning, "Lore storage item %llu rejected: %ls", ItemId, *Assembly.Reason);
		}
	}
}

void FLoreReadAnswers::OnData(uint64 ItemId, uint64 Offset, TConstArrayView<uint8> Bytes)
{
	if (ItemId < StaticCast<uint64>(Assemblies.Num()) && !Answered[StaticCast<int32>(ItemId)])
	{
		Assemblies[StaticCast<int32>(ItemId)].AddPart(Offset, Bytes);
	}
}

void FLoreReadAnswers::OnItemComplete(uint64 ItemId, int32 ErrorCode)
{
	if (ItemId >= StaticCast<uint64>(Status.Num()))
	{
		return;
	}
	const int32 Index = StaticCast<int32>(ItemId);
	// The bytes of a found item were handed out with its first completion.
	if (Answered[Index])
	{
		return;
	}
	Answered[Index] = true;
	++NumAnswered;
	bAnyItemError |= ErrorCode != 0;
	bAnyItemOverloaded |= ErrorCode == LoreSlowDown;

	if (IsLoreNotFound(ErrorCode))
	{
		Status[Index] = ELoreItemStatus::NotFound;
	}
	else if (ErrorCode == 0 && Assemblies[Index].IsComplete())
	{
		Status[Index] = ELoreItemStatus::Found;
		Data[Index] = Assemblies[Index].MoveToShared();
	}
}

bool FLoreReadAnswers::IsCallFailure(int32 CallStatus) const
{
	return NumAnswered < Status.Num() || (CallStatus != 0 && !bAnyItemError);
}

bool FLoreReadAnswers::IsOverloaded(int32 CallStatus) const
{
	return bAnyItemOverloaded || CallStatus == LoreSlowDown;
}

FString GetLoreHostOfRemoteUrl(const FString& RemoteUrl)
{
	FString Authority = RemoteUrl.TrimStartAndEnd();
	int32 Pos = Authority.Find(TEXT("://"), ESearchCase::CaseSensitive);
	if (Pos != INDEX_NONE)
	{
		Authority.RightChopInline(Pos + 3);
	}
	for (const TCHAR End : { TEXT('/'), TEXT('?'), TEXT('#') })
	{
		if (Authority.FindChar(End, Pos))
		{
			Authority.LeftInline(Pos);
		}
	}
	// Whatever precedes the last '@' is user info, however much it looks like a host.
	if (Authority.FindLastChar(TEXT('@'), Pos))
	{
		Authority.RightChopInline(Pos + 1);
	}

	FString Host;
	if (Authority.StartsWith(TEXT("[")))
	{
		// An IPv6 literal: the host is what the brackets hold, and only a port may follow them.
		if (!Authority.FindChar(TEXT(']'), Pos))
		{
			return FString();
		}
		const FString AfterBracket = Authority.Mid(Pos + 1);
		if (!AfterBracket.IsEmpty() && !AfterBracket.StartsWith(TEXT(":")))
		{
			return FString();
		}
		Host = Authority.Mid(1, Pos - 1);
	}
	else
	{
		if (Authority.FindChar(TEXT(':'), Pos))
		{
			Authority.LeftInline(Pos);
		}
		Host = Authority;
	}
	NormalizeLoreHostName(Host);
	return Host;
}

bool DoLoreDomainsCoverHost(const FString& Domains, const FString& InHost)
{
	FString Host = InHost;
	NormalizeLoreHostName(Host);
	if (Host.IsEmpty())
	{
		return false;
	}

	TArray<FString> Parts;
	Domains.ParseIntoArray(Parts, TEXT(","));
	for (FString& Part : Parts)
	{
		NormalizeLoreHostName(Part);
		// Lore stores a root domain with a leading dot (".example.test"); a wildcard prefix means the same.
		Part.RemoveFromStart(TEXT("*"));
		Part.RemoveFromStart(TEXT("."));
		if (Part.IsEmpty())
		{
			continue;
		}
		// Whole labels only: "example.test" covers "lore.example.test", not "evilexample.test".
		if (Host == Part || Host.EndsWith(TEXT(".") + Part, ESearchCase::CaseSensitive))
		{
			return true;
		}
	}
	return false;
}

bool IsLoreLoginIdentityForHost(const FString& AuthUrl, const FString& Resource, const FString& AuthorizedDomains, const FString& Host)
{
	// Offline the token store is keyed by auth service URL, so an identity that names none cannot be asked about.
	return !AuthUrl.IsEmpty() && Resource.IsEmpty() && DoLoreDomainsCoverHost(AuthorizedDomains, Host);
}

ELoreLoginState GetLoreLoginState(bool bHasToken, bool bSessionValid)
{
	return !bHasToken ? ELoreLoginState::NotLoggedIn : bSessionValid ? ELoreLoginState::LoggedIn : ELoreLoginState::Expired;
}

FLoreAuthListArgs MakeLoreAuthListArgs()
{
	FLoreAuthListArgs Args;
	Args.SetWithToken(false);
	return Args;
}

} // namespace Private

namespace
{
const TCHAR* const SessionClosedError = TEXT("session closed");
constexpr int32 LoreRepositoryNotFound = 79;

// A caller waiting for a login looks at the shut-down flag every LoginPollSeconds, so it leaves well within this.
constexpr double LoginPollSeconds = 0.1;
constexpr double LoginCallersLeaveSeconds = 5.0;

std::atomic<ILoreService*> ServiceOverride{ nullptr };

/**
 * Records what the COMPLETE event of a call says, which is where Lore reports the call's own status and error.
 * The COMPLETE status is preferred over FLoreResult::StatusCode: the driver overwrites that with the native return
 * value when it is non-zero.
 */
struct FCallOutcome
{
	bool bComplete = false;
	int32 Status = 0;
	FString Message;

	void OnEvent(const FLoreEventView& Event)
	{
		if (Event.GetTag() == LORE_EVENT_COMPLETE)
		{
			bComplete = true;
			Status = Event.AsComplete().GetStatus();
			if (Status != 0)
			{
				Message = Event.AsComplete().GetError().GetMessage().ToString();
			}
		}
	}

	int32 GetStatus(const FLoreResult& Result) const
	{
		return bComplete ? Status : Result.StatusCode;
	}

	FString GetError(const FLoreResult& Result) const
	{
		return !Message.IsEmpty() ? Message : FString::Join(Result.Errors, TEXT("; "));
	}
};

void CloseLoreStore(FLoreStore Store)
{
	FLoreStorageCloseArgs Args;
	Args.SetHandle(Store);
	LoreCore::LoreStorageClose(FLoreGlobalArgs(), Args, FLoreEventCallbackConfig([](FLoreEventView, uint64) {}));
}

class FLoreSession;
}

struct Private::FLoreServiceState
{
	// Held shared by every call into Lore and exclusively by Shutdown: once Shutdown returns no call is in flight and
	// none starts. LoginInteractive holds it only to start the login, which can stay pending for minutes.
	// Lock order: the gate, then the lock of a session.
	FRWLock Gate;
	std::atomic<bool> bShutDown{ false };
	// Whether anything was asked of Lore through this service: a shutdown with nothing to end is not worth a log line.
	std::atomic<bool> bUsed{ false };
	// The open sessions, for Shutdown to close.
	FCriticalSection SessionsLock;
	TArray<TWeakPtr<FLoreSession>> Sessions;
	TFunction<TFuture<FLoreResult>(const FString& RemoteUrl)> LoginCallOverride;
	// Callers inside LoginInteractive; Shutdown waits for it to reach zero.
	std::atomic<int32> LoginCallers{ 0 };
};

namespace
{
/** One open Lore store and the repository whose keys are asked of it. */
class FLoreSession final : public ILoreSession
{
public:
	FLoreSession(TSharedRef<Private::FLoreServiceState> InService, FLoreStore InStore, const FLorePartition& InRepository, bool bInRemote)
		: Service(MoveTemp(InService))
		, Store(InStore)
		, Repository(InRepository)
		, bRemote(bInRemote)
	{
	}

	/** A session dropped without Close still closes its store. Must not run while the caller holds the gate. */
	virtual ~FLoreSession() override
	{
		Close();
	}

	virtual bool DoPayloadsExist(TConstArrayView<FIoHash> Ids, TArray<ELoreItemStatus>& OutStatus, FString& OutError) override
	{
		OutStatus.Init(ELoreItemStatus::Error, Ids.Num());
		const bool bAnswered = Private::ForEachLoreBatch(Ids.Num(), Private::LoreMaxIdsPerCall, [&](int32 Start, int32 Count)
		{
			FString BatchError;
			const bool bBatchAnswered = LookUpBatch(Ids.Mid(Start, Count), MakeArrayView(OutStatus).Mid(Start, Count), BatchError);
			return KeepBatchError(bBatchAnswered, MoveTemp(BatchError), OutError);
		});
		if (!bAnswered)
		{
			OutStatus.Init(ELoreItemStatus::Error, Ids.Num());
		}
		return bAnswered;
	}

	virtual bool PullPayloads(TConstArrayView<FIoHash> Ids, TArray<ELoreItemStatus>& OutStatus, TArray<FSharedBuffer>& OutData,
		FString& OutError) override
	{
		OutStatus.Init(ELoreItemStatus::Error, Ids.Num());
		OutData.Init(FSharedBuffer(), Ids.Num());
		const bool bAnswered = Private::ForEachLoreBatch(Ids.Num(), Private::LoreMaxIdsPerCall, [&](int32 Start, int32 Count)
		{
			FString BatchError;
			const bool bBatchAnswered = ReadBatch(Ids.Mid(Start, Count), MakeArrayView(OutStatus).Mid(Start, Count),
				MakeArrayView(OutData).Mid(Start, Count), BatchError);
			return KeepBatchError(bBatchAnswered, MoveTemp(BatchError), OutError);
		});
		if (!bAnswered)
		{
			OutStatus.Init(ELoreItemStatus::Error, Ids.Num());
			OutData.Init(FSharedBuffer(), Ids.Num());
		}
		return bAnswered;
	}

	virtual void Close() override
	{
		{
			FReadScopeLock GateLock(Service->Gate);
			// Shutdown closed the store already, and Lore may be gone since.
			if (!Service->bShutDown)
			{
				CloseStore();
			}
		}
		FScopeLock SessionsLock(&Service->SessionsLock);
		Service->Sessions.RemoveAll([this](const TWeakPtr<FLoreSession>& Other) { return !Other.IsValid() || Other.HasSameObject(this); });
	}

	/** Waits for the calls on the store, then closes it. The caller holds the gate. */
	void CloseStore()
	{
		FWriteScopeLock StoreLock(Lock);
		if (Store.IsValid())
		{
			CloseLoreStore(Store);
			Store = FLoreStore();
		}
	}

private:
	/** The reason of the batch that failed, or else what Lore first said about a batch that it answered. */
	static bool KeepBatchError(bool bBatchAnswered, FString&& BatchError, FString& OutError)
	{
		if (!bBatchAnswered || OutError.IsEmpty())
		{
			OutError = MoveTemp(BatchError);
		}
		return bBatchAnswered;
	}

	/**
	 * One Lore call for the ids of one batch. The gate is held for this call alone, so Shutdown waits for one batch
	 * at most and the batch after it fails.
	 */
	bool LookUpBatch(TConstArrayView<FIoHash> Ids, TArrayView<ELoreItemStatus> OutStatus, FString& OutError)
	{
		FReadScopeLock GateLock(Service->Gate);
		FReadScopeLock StoreLock(Lock);
		if (!CanCall(OutError))
		{
			return false;
		}
		if (Ids.IsEmpty())
		{
			return true;
		}

		// The lookup is by key alone; the context is not part of it.
		TArray<FLoreStorageMutableLoadItem> Items;
		Items.SetNum(Ids.Num());
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			const Private::FLoreStorageKey Key = Private::MakeLoreStorageKey(Ids[Index]);
			Items[Index].SetId(StaticCast<uint64>(Index)).SetPartition(Repository).SetKey(FLoreHash(MakeConstArrayView(Key.Key)))
				.SetKeyType(LORE_KEY_TYPE_RESOLVE);
		}
		FLoreGlobalArgs Globals;
		Globals.SetRemote(bRemote);
		FLoreStorageMutableLoadArgs Args;
		Args.SetHandle(Store).SetItems(Items);

		Private::FLoreLookupAnswers Answers(Ids.Num());
		FCallOutcome Outcome;
		const FLoreResult Result = LoreCore::LoreStorageMutableLoad(Globals, Args, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
		{
			if (Event.GetTag() == LORE_EVENT_STORAGE_MUTABLE_LOAD_ITEM_COMPLETE)
			{
				const FLoreStorageMutableLoadItemCompleteEventDataView Item = Event.AsStorageMutableLoadItemComplete();
				Answers.OnItemComplete(Item.GetId(), Item.GetError().GetErrorCode(), Item.GetValue().IsZero());
			}
			Outcome.OnEvent(Event);
		}));
		if (IsBatchFailure(Answers, Outcome, Result, OutError))
		{
			return false;
		}
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			OutStatus[Index] = Answers.Status[Index];
		}
		if (Answers.Status.Contains(ELoreItemStatus::Error))
		{
			OutError = Outcome.GetError(Result);
		}
		return true;
	}

	/** As LookUpBatch, for reading. */
	bool ReadBatch(TConstArrayView<FIoHash> Ids, TArrayView<ELoreItemStatus> OutStatus, TArrayView<FSharedBuffer> OutData, FString& OutError)
	{
		FReadScopeLock GateLock(Service->Gate);
		FReadScopeLock StoreLock(Lock);
		if (!CanCall(OutError))
		{
			return false;
		}
		if (Ids.IsEmpty())
		{
			return true;
		}

		TArray<FLoreStorageGetResolvedItem> Items;
		Items.SetNum(Ids.Num());
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			const Private::FLoreStorageKey Key = Private::MakeLoreStorageKey(Ids[Index]);
			Items[Index].SetId(StaticCast<uint64>(Index)).SetPartition(Repository).SetKey(FLoreHash(MakeConstArrayView(Key.Key)))
				.SetContext(FLoreContext(MakeConstArrayView(Key.Context))).SetStreaming(true);
		}
		FLoreGlobalArgs Globals;
		Globals.SetRemote(bRemote);
		FLoreStorageGetResolvedArgs Args;
		Args.SetHandle(Store).SetItems(MoveTemp(Items));

		Private::FLoreReadAnswers Answers(Ids.Num());
		FCallOutcome Outcome;
		const FLoreResult Result = LoreCore::LoreStorageGetResolved(Globals, Args, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
		{
			switch (Event.GetTag())
			{
			case LORE_EVENT_STORAGE_GET_HEADER:
				Answers.OnHeader(Event.AsStorageGetHeader().GetId(), Event.AsStorageGetHeader().GetSizeContent());
				break;
			case LORE_EVENT_STORAGE_GET_DATA:
			{
				const FLoreStorageGetDataEventDataView Part = Event.AsStorageGetData();
				Answers.OnData(Part.GetId(), Part.GetOffset(), Part.GetBytes().GetDataView());
				break;
			}
			case LORE_EVENT_STORAGE_GET_ITEM_COMPLETE:
				Answers.OnItemComplete(Event.AsStorageGetItemComplete().GetId(), Event.AsStorageGetItemComplete().GetError().GetErrorCode());
				break;
			default:
				Outcome.OnEvent(Event);
				break;
			}
		}));
		if (IsBatchFailure(Answers, Outcome, Result, OutError))
		{
			return false;
		}
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			OutStatus[Index] = Answers.Status[Index];
			OutData[Index] = MoveTemp(Answers.Data[Index]);
		}
		if (Answers.Status.Contains(ELoreItemStatus::Error))
		{
			OutError = Outcome.GetError(Result);
		}
		return true;
	}

	/** The caller holds the gate and the store lock. */
	bool CanCall(FString& OutError) const
	{
		if (Service->bShutDown || !Store.IsValid())
		{
			OutError = Service->bShutDown ? LoreShuttingDownError : SessionClosedError;
			return false;
		}
		return true;
	}

	static FString GetCallError(const FCallOutcome& Outcome, const FLoreResult& Result)
	{
		const FString Error = Outcome.GetError(Result);
		return Error.IsEmpty() ? FString(TEXT("The Lore server did not answer")) : Error;
	}

	/** True, with the reason, when the batch failed as a whole or Lore is overloaded: the batches after it are then not asked. */
	template <typename AnswersType>
	static bool IsBatchFailure(const AnswersType& Answers, const FCallOutcome& Outcome, const FLoreResult& Result, FString& OutError)
	{
		const int32 CallStatus = Outcome.GetStatus(Result);
		if (Answers.IsOverloaded(CallStatus))
		{
			OutError = FString::Printf(TEXT("%s: %s"), LoreOverloadedError, *GetCallError(Outcome, Result));
			return true;
		}
		if (Answers.IsCallFailure(CallStatus))
		{
			OutError = GetCallError(Outcome, Result);
			return true;
		}
		return false;
	}

	const TSharedRef<Private::FLoreServiceState> Service;
	// Shared by the calls on the store, exclusive to close it.
	FRWLock Lock;
	FLoreStore Store;
	const FLorePartition Repository;
	// Payloads are published on the remote; the in-memory store itself holds nothing.
	const bool bRemote;
};

/** The caller holds the gate, so that Shutdown finds the session once it gets the gate. */
TSharedRef<FLoreSession> AddSession(const TSharedRef<Private::FLoreServiceState>& State, FLoreStore Store, const FLorePartition& Repository,
	bool bRemote)
{
	TSharedRef<FLoreSession> Session = MakeShared<FLoreSession>(State, Store, Repository, bRemote);
	FScopeLock SessionsLock(&State->SessionsLock);
	State->Sessions.Add(Session);
	return Session;
}
}

FLoreService::FLoreService()
	: State(MakeShared<Private::FLoreServiceState>())
{
}

void FLoreService::Shutdown()
{
	TArray<TSharedPtr<FLoreSession>> Pinned;
	{
		FWriteScopeLock GateLock(State->Gate);
		if (!State->bShutDown && State->bUsed)
		{
			UE_LOGF(LogVirtualization, Verbose, "Shutting down the Lore backend's sessions");
		}
		State->bShutDown = true;
		TArray<TWeakPtr<FLoreSession>> Closing;
		{
			FScopeLock SessionsLock(&State->SessionsLock);
			Closing = MoveTemp(State->Sessions);
			State->Sessions.Reset();
		}
		for (const TWeakPtr<FLoreSession>& Weak : Closing)
		{
			if (TSharedPtr<FLoreSession> Session = Weak.Pin())
			{
				Session->CloseStore();
				Pinned.Add(MoveTemp(Session));
			}
		}
	}
	// Outside the gate: a session whose last reference this is takes the gate in its destructor.
	Pinned.Reset();

	// A caller waiting for a login has seen the flag by its next look; the module must not unload under it.
	const double Deadline = FPlatformTime::Seconds() + LoginCallersLeaveSeconds;
	while (State->LoginCallers.load() > 0 && FPlatformTime::Seconds() < Deadline)
	{
		FPlatformProcess::SleepNoStats(0.005f);
	}
	if (State->LoginCallers.load() > 0)
	{
		UE_LOGF(LogVirtualization, Warning, "A caller is still inside the Lore login %.0f s after the Lore backend began to shut down; continuing.",
			LoginCallersLeaveSeconds);
	}
}

void FLoreService::SetLoginCallForTesting(TFunction<TFuture<FLoreResult>(const FString& RemoteUrl)> Call)
{
	State->LoginCallOverride = MoveTemp(Call);
}

TSharedPtr<ILoreSession> FLoreService::AdoptStoreForTesting(uint64 StoreHandleId, TConstArrayView<uint8> RepositoryId)
{
	FReadScopeLock GateLock(State->Gate);
	if (State->bShutDown)
	{
		return nullptr;
	}
	State->bUsed = true;
	return AddSession(State, FLoreStore(StoreHandleId), FLorePartition(RepositoryId), /*bRemote*/ false);
}

bool FLoreService::IsAvailable(FString& OutReason)
{
	if (State->bShutDown)
	{
		OutReason = LoreShuttingDownError;
		return false;
	}
#if WITH_LORE
	// GetModule rather than IsModuleLoaded: it is the query that may be made off the game thread, where a connect job runs.
	// The backend loads LoreCore in Initialize. Without it Lore is not initialised, so no call may be made.
	if (FModuleManager::Get().GetModule(TEXT("LoreCore")) == nullptr)
	{
		OutReason = TEXT("the LoreCore module is not loaded");
		return false;
	}
	// The Virtualization module shuts this service down before Lore shuts down. Without it nothing would.
	if (FModuleManager::Get().GetModule(TEXT("Virtualization")) == nullptr)
	{
		OutReason = TEXT("the Virtualization module is not loaded");
		return false;
	}
	return true;
#else
	OutReason = TEXT("Lore is not available on this platform");
	return false;
#endif
}

ELoreLoginState FLoreService::GetLoginState(const FString& RemoteUrl)
{
	FReadScopeLock GateLock(State->Gate);
	if (State->bShutDown)
	{
		return ELoreLoginState::Unknown;
	}
	State->bUsed = true;

	// Offline: the login store on disk decides, no server is asked.
	FLoreGlobalArgs Globals;
	Globals.SetOffline(true);
	const FString Host = Private::GetLoreHostOfRemoteUrl(RemoteUrl);

	FString AuthUrl;
	const FLoreAuthListArgs ListArgs = Private::MakeLoreAuthListArgs();
	const FLoreResult Listed = LoreCore::LoreAuthList(Globals, ListArgs, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
	{
		if (Event.GetTag() == LORE_EVENT_AUTH_IDENTITY && AuthUrl.IsEmpty())
		{
			const FLoreAuthIdentityEventDataView Identity = Event.AsAuthIdentity();
			const FString IdentityAuthUrl = Identity.GetAuthUrl().ToString();
			const FString Domains = Identity.GetAuthorizedDomains().ToString();
			if (Private::IsLoreLoginIdentityForHost(IdentityAuthUrl, Identity.GetResource().ToString(), Domains, Host))
			{
				AuthUrl = IdentityAuthUrl;
			}
		}
	}));
	if (!Listed.IsSuccess())
	{
		return ELoreLoginState::Unknown;
	}
	if (AuthUrl.IsEmpty())
	{
		return ELoreLoginState::NotLoggedIn;
	}

	// Neither token flag is set: only whether a token is stored and whether its session is valid is of interest.
	FLoreAuthLocalUserInfoArgs InfoArgs;
	InfoArgs.SetAuthEndpoint(AuthUrl);
	bool bHasToken = false;
	bool bSessionValid = false;
	FCallOutcome Outcome;
	const FLoreResult Info = LoreCore::LoreAuthLocalUserInfo(Globals, InfoArgs, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
	{
		if (Event.GetTag() == LORE_EVENT_AUTH_USER_TOKEN)
		{
			bHasToken = true;
			bSessionValid = Event.AsAuthUserToken().IsSessionValid();
		}
		Outcome.OnEvent(Event);
	}));
	// A failed call says nothing about the login.
	return Outcome.GetStatus(Info) != 0 ? ELoreLoginState::Unknown : Private::GetLoreLoginState(bHasToken, bSessionValid);
}

bool FLoreService::LoginInteractive(const FString& RemoteUrl, FString& OutError)
{
	++State->LoginCallers;
	ON_SCOPE_EXIT { --State->LoginCallers; };

	// Heap-held: lore_shutdown drops a pending async call, so the callback may run after this returns, or never.
	const TSharedRef<FCallOutcome> Outcome = MakeShared<FCallOutcome>();
	TFuture<FLoreResult> Login;
	{
		// Only the start runs under the gate, so the call cannot start once Shutdown has returned and lore_shutdown may run.
		FReadScopeLock GateLock(State->Gate);
		if (State->bShutDown)
		{
			OutError = LoreShuttingDownError;
			return false;
		}
		State->bUsed = true;
		if (State->LoginCallOverride)
		{
			Login = State->LoginCallOverride(RemoteUrl);
		}
		else
		{
			// A browser login that reuses a session the browser still has.
			FLoreAuthLoginInteractiveArgs Args;
			Args.SetRemoteUrl(RemoteUrl).SetReuseSession(true);
			Login = LoreCore::LoreAuthLoginInteractiveAsync(FLoreGlobalArgs(), Args,
				FLoreEventCallbackConfig([Outcome](FLoreEventView Event, uint64) { Outcome->OnEvent(Event); }));
		}
	}

	// The blocking login call aborts the process if lore_shutdown runs while it is pending; waiting here does not.
	while (!Login.WaitFor(FTimespan::FromSeconds(LoginPollSeconds)))
	{
		if (State->bShutDown)
		{
			OutError = LoreShuttingDownError;
			return false;
		}
	}
	// The future is fulfilled after END, so the callback has seen COMPLETE and is done with the outcome.
	const FLoreResult Result = Login.Get();
	if (!Result.IsSuccess())
	{
		OutError = FString::Printf(TEXT("login failed: %s"), *Outcome->GetError(Result));
		return false;
	}
	return true;
}

TSharedPtr<ILoreSession> FLoreService::OpenSession(const FString& RemoteUrl, const FString& RepositoryName, FString& OutError)
{
	if (RemoteUrl.IsEmpty() || RepositoryName.IsEmpty())
	{
		OutError = TEXT("RemoteUrl and RepositoryName are required");
		return nullptr;
	}
	// Held until the session is registered: Shutdown waits for it and then closes the session while Lore is still up.
	FReadScopeLock GateLock(State->Gate);
	if (State->bShutDown)
	{
		OutError = LoreShuttingDownError;
		return nullptr;
	}
	State->bUsed = true;

	FLoreStore Store;
	FCallOutcome OpenOutcome;
	FLoreStorageOpenArgs OpenArgs;
	OpenArgs.SetInMemory(true).SetRemoteUrl(RemoteUrl);
	const FLoreResult Opened = LoreCore::LoreStorageOpen(FLoreGlobalArgs(), OpenArgs, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
	{
		if (Event.GetTag() == LORE_EVENT_STORAGE_OPENED)
		{
			Store = FLoreStore(Event.AsStorageOpened().GetHandleId());
		}
		OpenOutcome.OnEvent(Event);
	}));
	if (!Store.IsValid())
	{
		OutError = FString::Printf(TEXT("could not open a store for %s: %s"), *RemoteUrl, *OpenOutcome.GetError(Opened));
		return nullptr;
	}

	FLorePartition Repository;
	FCallOutcome InfoOutcome;
	FLoreRepositoryInfoArgs InfoArgs;
	InfoArgs.SetRepositoryUrl(RemoteUrl / RepositoryName);
	const FLoreResult Info = LoreCore::LoreRepositoryInfo(FLoreGlobalArgs(), InfoArgs, FLoreEventCallbackConfig([&](FLoreEventView Event, uint64)
	{
		if (Event.GetTag() == LORE_EVENT_REPOSITORY_DATA && Repository.IsZero())
		{
			Repository = Event.AsRepositoryData().GetId();
		}
		InfoOutcome.OnEvent(Event);
	}));
	if (Repository.IsZero())
	{
		CloseLoreStore(Store);
		OutError = InfoOutcome.GetStatus(Info) == LoreRepositoryNotFound
			? FString::Printf(TEXT("repository '%s' not found on %s"), *RepositoryName, *RemoteUrl)
			: FString::Printf(TEXT("could not look up repository '%s': %s"), *RepositoryName, *InfoOutcome.GetError(Info));
		return nullptr;
	}
	return AddSession(State, Store, Repository, /*bRemote*/ true);
}

namespace
{
FLoreService& GetProcessLoreService()
{
	// Never destroyed: a backend that is torn down with the statics of the process still closes its session through it.
	static FLoreService* const Service = new FLoreService();
	return *Service;
}
}

ILoreService& GetLoreService()
{
	ILoreService* const Override = ServiceOverride.load();
	return Override ? *Override : GetProcessLoreService();
}

void SetLoreServiceForTesting(ILoreService* Service)
{
	ServiceOverride.store(Service);
}

void ShutdownLore()
{
	GetProcessLoreService().Shutdown();
}

} // namespace UE::Virtualization
