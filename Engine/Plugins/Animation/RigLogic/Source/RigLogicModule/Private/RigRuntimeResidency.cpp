// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RigRuntimeResidency.h"

#include "ArchiveMemoryStream.h"
#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "DNA.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "HAL/IConsoleManager.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformTime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/BufferReader.h"
#include "SharedRigRuntimeContext.h"
#include "UObject/StrongObjectPtr.h"

static TAutoConsoleVariable<float> CVarResidencyUnloadDelay(
	TEXT("a.RigLogic.ResidencyUnloadDelay"),
	2.0f,
	TEXT("Seconds to keep a deferred RigLogic runtime resident after the last ReleaseResidency before unloading."),
	ECVF_Default);

void FRigRuntimeResidency::SetOwner(UDNA* InOwner)
{
	Owner = InOwner;
}

// --- Demand API ---

FRigResidencyHandle FRigRuntimeResidency::Request(const FRigResidencyRequest& InRequest, TFunction<void(bool bSuccess)> OnReady)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	if (InRequest.IsEmpty())
	{
		return FRigResidencyHandle{};
	}

	FRigResidencyHandle Handle;
	Handle.Issuer = Owner;
	bool bLaunchRestore = false;
	TOptional<bool> ImmediateResult;
	const bool bHasCallback = static_cast<bool>(OnReady);
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		if (bShutdown)
		{
			// OnReady is still the parameter; it is destroyed after the lock, at function exit.
			return FRigResidencyHandle{};
		}

		do
		{
			Handle.Id = NextHandleId++;
		} while (!Handle.IsValid());

		Requests.Add(FRequest{Handle, MoveTemp(OnReady)});
		EvictAfterSeconds = 0.0;

		if (State == ERigResidencyState::Loaded && Context.IsValid())
		{
			ImmediateResult = true;
		}
		else if (State == ERigResidencyState::Loading || bRestoreWorkerActive)
		{
			// Joins the in-flight load; the worker serves or fails this row before it exits.
		}
		else if (CanRestoreFromBulk() && ArmRestore_Locked(Handle.Id))
		{
			bLaunchRestore = true;
		}
		else
		{
			ImmediateResult = false;
		}
	}

	if (bLaunchRestore)
	{
		LaunchArmedRestore(Handle.Id);
	}
	if (ImmediateResult.IsSet() && bHasCallback)
	{
		QueueCompletion(Owner, Handle, ImmediateResult.GetValue());
	}
	return Handle;
}

void FRigRuntimeResidency::Release(FRigResidencyHandle Handle, bool bImmediate)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
	if (!Handle.IsValid() || Handle.Issuer != Owner)
	{
		return;
	}

	bool bEvictNow = false;
	const float Delay = bImmediate ? 0.0f : FMath::Max(0.0f, CVarResidencyUnloadDelay.GetValueOnAnyThread());
	// Destroyed after the lock is released: a capture's destructor may call back into this API.
	TFunction<void(bool)> RetiredCallback;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		const int32 Index = Requests.IndexOfByPredicate([&Handle](const FRequest& Entry) { return Entry.Handle == Handle; });
		if (Index == INDEX_NONE)
		{
			return;
		}
		RetiredCallback = MoveTemp(Requests[Index].OnReady);
		Requests.RemoveAtSwap(Index);

		if (Requests.Num() > 0 || !CanRestoreFromBulk() || State == ERigResidencyState::Loading)
		{
			// Loading: the worker finishes and Publish discards for lack of demand.
			return;
		}

		if (Delay <= 0.0f)
		{
			bEvictNow = true;
		}
		else
		{
			EvictAfterSeconds = FPlatformTime::Seconds() + Delay;

			// The last holder may be gone for good, with nothing left to observe the deadline. Fire and
			// forget: a stale ticker finds rows or no deadline and exits. Re-ticks only if it fires a
			// little before the deadline. The owner's lifetime bounds ours.
			TWeakObjectPtr<UDNA> WeakOwner = Owner;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakOwner](float)
			{
				UDNA* DNA = WeakOwner.Get();
				return DNA != nullptr && DNA->GetResidency().EvictIfDue();
			}), Delay);
		}
	}

	if (bEvictNow)
	{
		EvictRuntime(/*bOnlyIfDue=*/false);
	}
}

bool FRigRuntimeResidency::IsHandleHeld(FRigResidencyHandle Handle) const
{
	if (!Handle.IsValid() || Handle.Issuer != Owner)
	{
		return false;
	}
	UE::TReadScopeLock ScopeLock(Lock);
	return Requests.ContainsByPredicate([&Handle](const FRequest& Entry) { return Entry.Handle == Handle; });
}

ERigResidencyState FRigRuntimeResidency::GetState() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return State;
}

int32 FRigRuntimeResidency::GetRequestCount() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return Requests.Num();
}

TSharedPtr<FSharedRigRuntimeContext> FRigRuntimeResidency::GetContext()
{
	EvictIfDue();

	UE::TReadScopeLock ScopeLock(Lock);
	return Context;
}

bool FRigRuntimeResidency::EvictIfDue()
{
	{
		UE::TReadScopeLock ScopeLock(Lock);
		if (EvictAfterSeconds <= 0.0 || Requests.Num() > 0)
		{
			return false;
		}
		if (FPlatformTime::Seconds() < EvictAfterSeconds)
		{
			return true;
		}
	}
	EvictRuntime(/*bOnlyIfDue=*/true);
	return false;
}

bool FRigRuntimeResidency::IsEvictable() const
{
	return CanRestoreFromBulk();
}

// --- Owner API ---

void FRigRuntimeResidency::SetContext(TSharedPtr<FSharedRigRuntimeContext> InContext)
{
	// Outstanding requests survive a rebuild; the follow-up publish serves them.
	UE::TWriteScopeLock ScopeLock(Lock);
	Context = MoveTemp(InContext);
	State = Context.IsValid() ? ERigResidencyState::Loaded : ERigResidencyState::Unloaded;
	InFlightHandleId = 0;
	EvictAfterSeconds = 0.0;
}

void FRigRuntimeResidency::OnOwnerAcquiredDNA()
{
	UE::TWriteScopeLock ScopeLock(Lock);
	bRestorable = false;
	InFlightHandleId = 0;
	EvictAfterSeconds = 0.0;
}

void FRigRuntimeResidency::SerializeBulks(FArchive& Ar, UObject* InOwner)
{
	MinRuntimeDNA.Serialize(Ar, InOwner);
	RuntimeDump.Serialize(Ar, InOwner);
}

void FRigRuntimeResidency::StageCookPayload(const TArray<uint8>& MinRuntimeDNABytes, const TArray<uint8>& RuntimeDumpBytes, bool bDeferred)
{
	// A previous cook-save in this session may have left SingleUse set; Unlock() would free what we
	// are about to write. Flags for this save are set after the copy.
	MinRuntimeDNA.ClearBulkDataFlags(BULKDATA_SingleUse);
	RuntimeDump.ClearBulkDataFlags(BULKDATA_SingleUse);

	auto Fill = [](FByteBulkData& Bulk, const TArray<uint8>& Bytes)
	{
		Bulk.Lock(LOCK_READ_WRITE);
		void* Memory = Bulk.Realloc(Bytes.Num());
		if (Memory != nullptr && Bytes.Num() > 0)
		{
			FMemory::Memcpy(Memory, Bytes.GetData(), Bytes.Num());
		}
		Bulk.Unlock();
	};
	Fill(MinRuntimeDNA, MinRuntimeDNABytes);
	Fill(RuntimeDump, RuntimeDumpBytes);

	// SingleUse: Unlock() frees the payload at runtime (UnloadBulkData is editor-only).
	// Deferred bulk is non-inline so it reloads from disk on each restore.
	const EBulkDataFlags SetFlags = static_cast<EBulkDataFlags>((bDeferred ? BULKDATA_Force_NOT_InlinePayload : BULKDATA_ForceInlinePayload) | BULKDATA_SingleUse);
	const EBulkDataFlags ClearFlags = bDeferred ? BULKDATA_ForceInlinePayload : BULKDATA_Force_NOT_InlinePayload;
	for (FByteBulkData* Bulk : { &MinRuntimeDNA, &RuntimeDump })
	{
		Bulk->ClearBulkDataFlags(ClearFlags);
		Bulk->SetBulkDataFlags(SetFlags);
	}
}

void FRigRuntimeResidency::ReleaseStagedCookPayload()
{
	MinRuntimeDNA.RemoveBulkData();
	RuntimeDump.RemoveBulkData();
}

bool FRigRuntimeResidency::OnCookedPackageLoaded(bool bDeferred, const FRigLogicConfiguration& InRigLogicConfiguration)
{
	RestoreConfiguration = InRigLogicConfiguration;
	bRestorable = bDeferred && RuntimeDump.GetBulkDataSize() > 0;
	if (bDeferred)
	{
		return true;
	}

	TSharedPtr<FSharedRigRuntimeContext> Loaded = BuildFromBulk();
	SetContext(Loaded);
	return Loaded.IsValid();
}

void FRigRuntimeResidency::BeginShutdown()
{
	// Retired rows are destroyed after the lock is released (see Release). The bulks stay intact
	// for a worker that is still reading them.
	TArray<FRequest> Retired;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		bShutdown = true;
		InFlightHandleId = 0;
		Retired = MoveTemp(Requests);
	}
}

bool FRigRuntimeResidency::HasWorkerFinished() const
{
	// Clearing bRestoreWorkerActive is the worker's last access to this object.
	UE::TReadScopeLock ScopeLock(Lock);
	return !bRestoreWorkerActive;
}

// --- Internals ---

bool FRigRuntimeResidency::CanRestoreFromBulk() const
{
	return bRestorable;
}

TSharedPtr<FSharedRigRuntimeContext> FRigRuntimeResidency::BuildFromBulk()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RigLogicResidency_Restore);
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic/Streaming"));

	// Touches only the two bulks: safe on a worker and under any lock the caller holds.
	// Cooked bulk is BULKDATA_SingleUse, so each Unlock() below frees the payload.
	const int64 MinSize = MinRuntimeDNA.GetBulkDataSize();
	if (MinSize <= 0)
	{
		return nullptr;
	}
	const void* MinLocked = nullptr;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RigLogicResidency_ReadMinDNA);
		MinLocked = MinRuntimeDNA.LockReadOnly();
	}
	if (MinLocked == nullptr)
	{
		// LockReadOnly sets the lock state before returning, even on failure.
		MinRuntimeDNA.Unlock();
		return nullptr;
	}
	TSharedPtr<IDNAReader> ParsedReader;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RigLogicResidency_ParseMinDNA);
		FBufferReader MinReader(MinLocked, MinSize);
		MinReader.SetIsPersistent(true);
		FArchiveMemoryStream MinStream(&MinReader);
		// Already LOD-filtered at cook; applying DNAConfig again would re-clamp.
		ParsedReader = LoadDNAFromStream(&MinStream, FDNAConfig());
	}
	MinRuntimeDNA.Unlock();
	if (!ParsedReader.IsValid())
	{
		return nullptr;
	}

	const int64 DumpSize = RuntimeDump.GetBulkDataSize();
	if (DumpSize <= 0)
	{
		return nullptr;
	}
	const void* Locked = nullptr;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RigLogicResidency_ReadDump);
		Locked = RuntimeDump.LockReadOnly();
	}
	if (Locked == nullptr)
	{
		RuntimeDump.Unlock();
		return nullptr;
	}
	TSharedPtr<FRigLogic> RigLogic;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(RigLogicResidency_RestoreRigLogic);
		FBufferReader Reader(Locked, DumpSize);
		Reader.SetIsPersistent(true);
		RigLogic = FRigLogic::CreateFromArchive(&Reader, RestoreConfiguration);
	}
	RuntimeDump.Unlock();
	if (!RigLogic.IsValid())
	{
		return nullptr;
	}

	return MakeShared<FSharedRigRuntimeContext>(ParsedReader, RigLogic);
}

bool FRigRuntimeResidency::EvictRuntime(bool bOnlyIfDue)
{
	// Decide and act under the same lock: a Request can land between a caller's check and here.
	UE::TWriteScopeLock ScopeLock(Lock);

	// Loading: the worker is still reading the bulks; Publish discards for lack of demand.
	if (Requests.Num() > 0 || State == ERigResidencyState::Loading)
	{
		return false;
	}
	if (!CanRestoreFromBulk())
	{
		EvictAfterSeconds = 0.0;
		return false;
	}
	if (bOnlyIfDue && (EvictAfterSeconds <= 0.0 || FPlatformTime::Seconds() < EvictAfterSeconds))
	{
		return false;
	}

	Context = nullptr;
	State = ERigResidencyState::Unloaded;
	InFlightHandleId = 0;
	EvictAfterSeconds = 0.0;
	return true;
}

bool FRigRuntimeResidency::ArmRestore_Locked(uint32 LoadId, bool bHandoverFromCurrentWorker)
{
	check(bHandoverFromCurrentWorker || !bRestoreWorkerActive);
	if (bShutdown)
	{
		return false;
	}
	bRestoreWorkerActive = true;
	bRestoreFailed = false;
	InFlightHandleId = LoadId;
	State = ERigResidencyState::Loading;
	return true;
}

void FRigRuntimeResidency::LaunchArmedRestore(uint32 LoadId)
{
	// Called with no lock held: Async runs inline on single-threaded platforms and Publish locks.
	// bRestoreWorkerActive is true from arm until the worker's final locked write, and the owner's
	// IsReadyForFinishDestroy gates on it (HasWorkerFinished), so this object outlives the task.
	Async(EAsyncExecution::ThreadPool, [this, LoadId]()
	{
		LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
		TSharedPtr<FSharedRigRuntimeContext> Pending = BuildFromBulk();
		if (PublishRestoredRuntime(LoadId, MoveTemp(Pending)))
		{
			return;
		}

		// Requests that arrived after Publish released the lock joined a load that is over. Serve
		// them with a restart (good build, nobody wanted it then) or tell them it failed; decide and
		// clear the flag in one locked section so no request can fall between.
		uint32 RestartLoadId = 0;
		TArray<FRigResidencyHandle> CompletionHandles;
		const TWeakObjectPtr<UDNA> CompletionOwner = Owner;
		{
			UE::TWriteScopeLock ScopeLock(Lock);
			if (!bRestoreFailed && State == ERigResidencyState::Unloaded && Requests.Num() > 0
				&& InFlightHandleId == 0 && CanRestoreFromBulk()
				&& ArmRestore_Locked(Requests[0].Handle.Id, /*bHandoverFromCurrentWorker=*/true))
			{
				RestartLoadId = InFlightHandleId;
			}
			else
			{
				// Only when the rig is NOT resident: a late joiner on a resident rig already queued its own
				// true from Request, and rows Publish served must not also receive a false.
				if (State == ERigResidencyState::Unloaded)
				{
					for (const FRequest& Entry : Requests)
					{
						if (Entry.OnReady)
						{
							CompletionHandles.Add(Entry.Handle);
						}
					}
				}
				bRestoreWorkerActive = false;
			}
		}

		if (RestartLoadId != 0)
		{
			LaunchArmedRestore(RestartLoadId);
		}
		for (const FRigResidencyHandle& Handle : CompletionHandles)
		{
			QueueCompletion(CompletionOwner, Handle, false);
		}
	});
}

bool FRigRuntimeResidency::PublishRestoredRuntime(uint32 LoadId, TSharedPtr<FSharedRigRuntimeContext> Pending)
{
	bool bSuccess = false;
	bool bLogFailure = false;
	uint32 RestartLoadId = 0;
	TArray<FRigResidencyHandle> CompletionHandles;
	const TWeakObjectPtr<UDNA> CompletionOwner = Owner;
	{
		UE::TWriteScopeLock ScopeLock(Lock);

		if (InFlightHandleId != LoadId)
		{
			// Superseded (shutdown, owner reinit). Drop our result; if demand remains and nothing else
			// can serve it, restart and leave the callbacks for that worker.
			bSuccess = Context.IsValid();
			if (State == ERigResidencyState::Loading)
			{
				State = bSuccess ? ERigResidencyState::Loaded : ERigResidencyState::Unloaded;
			}
			if (!bSuccess && Requests.Num() > 0 && InFlightHandleId == 0 && CanRestoreFromBulk()
				&& ArmRestore_Locked(Requests[0].Handle.Id, /*bHandoverFromCurrentWorker=*/true))
			{
				RestartLoadId = InFlightHandleId;
			}
		}
		else
		{
			InFlightHandleId = 0;
			if (Pending.IsValid() && Requests.Num() > 0)
			{
				Context = Pending;
				State = ERigResidencyState::Loaded;
				bSuccess = true;
			}
			else
			{
				// Rows are kept on failure so holders do not retry every frame.
				State = ERigResidencyState::Unloaded;
				bRestoreFailed = !Pending.IsValid();
				bLogFailure = bRestoreFailed;
			}
		}

		if (RestartLoadId == 0)
		{
			// Callbacks stay on their rows until dispatch, so a Release in between suppresses them.
			for (const FRequest& Entry : Requests)
			{
				if (Entry.OnReady)
				{
					CompletionHandles.Add(Entry.Handle);
				}
			}
		}

		if (bLogFailure)
		{
			UE_LOGF(LogDNA, Error, "Failed to restore deferred RigLogic runtime for %ls; the asset must be recooked.", *GetPathNameSafe(Owner.Get()));
		}
	}

	if (RestartLoadId != 0)
	{
		LaunchArmedRestore(RestartLoadId);
	}
	for (const FRigResidencyHandle& Handle : CompletionHandles)
	{
		QueueCompletion(CompletionOwner, Handle, bSuccess);
	}
	return RestartLoadId != 0;
}

void FRigRuntimeResidency::QueueCompletion(TWeakObjectPtr<UDNA> WeakOwner, FRigResidencyHandle Handle, bool bSuccess)
{
	// Captures only identity: safe to queue from a worker after it has declared itself finished, and
	// safe if the owner dies first (Pin yields null). Never runs caller code on the worker.
	AsyncTask(ENamedThreads::GameThread, [WeakOwner, Handle, bSuccess]()
	{
		const TStrongObjectPtr<UDNA> PinnedOwner = WeakOwner.Pin();
		if (PinnedOwner.IsValid())
		{
			PinnedOwner->GetResidency().DispatchCompletion(Handle, bSuccess);
		}
	});
}

void FRigRuntimeResidency::DispatchCompletion(FRigResidencyHandle Handle, bool bSuccess)
{
	check(IsInGameThread());
	TFunction<void(bool)> Callback;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		if (bShutdown)
		{
			return;
		}
		FRequest* Request = Requests.FindByPredicate([&Handle](const FRequest& Entry) { return Entry.Handle == Handle; });
		if (Request == nullptr || !Request->OnReady)
		{
			// Released before dispatch, or already dispatched.
			return;
		}
		// Dispatch begins here; a later Release cannot retract it.
		Callback = MoveTemp(Request->OnReady);
	}
	Callback(bSuccess);
}
