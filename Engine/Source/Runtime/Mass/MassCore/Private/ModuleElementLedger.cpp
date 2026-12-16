// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/ModuleElementLedger.h"
#include "ModuleElementLedgerImpl.h"
#include "Async/Async.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Delegates/IDelegateInstance.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/Processor.h"
#include "Mass/TestableEnsures.h"
#include "MassCoreModuleState.h"
#include "MassLogging.h"
#include "MassSystem.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/TransactionallySafeCriticalSection.h"
#include "Misc/TransactionallySafeRWLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StructUtils/StructTypeBitSet.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "UObject/UObjectIterator.h"

namespace UE::Mass
{

bool FModuleUnloadContext::IsAffected(const UClass* Class) const
{
	return Class && (AffectedProcessorClasses.Contains(Class) || AffectedExtensionClasses.Contains(Class)
		|| IsUnloading(Class->GetPackage()->GetFName()));
}

bool FModuleUnloadContext::IsAffected(const UScriptStruct* Struct) const
{
	return Struct && (AffectedElementStructs.Contains(Struct) || AffectedSystemStructs.Contains(Struct)
		|| IsUnloading(Struct->GetPackage()->GetFName()));
}

bool FModuleUnloadManifest::IsAffected(const UClass* Class) const
{
	return Class && (DeadProcessorClasses.Contains(TObjectKey<const UClass>(Class))
		|| DeadExtensionClasses.Contains(TObjectKey<const UClass>(Class))
		|| UnloadedPackageNames.Contains(Class->GetPackage()->GetFName()));
}

bool FModuleUnloadManifest::IsAffected(const UScriptStruct* Struct) const
{
	return Struct && (DeadElementStructs.Contains(TObjectKey<const UScriptStruct>(Struct))
		|| DeadSystemStructs.Contains(TObjectKey<const UScriptStruct>(Struct))
		|| UnloadedPackageNames.Contains(Struct->GetPackage()->GetFName()));
}

void FModuleUnloadManifest::Merge(const FModuleUnloadManifest& InOther)
{
	UnloadedPackageNames.Append(InOther.UnloadedPackageNames);
	DeadElementStructs.Append(InOther.DeadElementStructs);
	DeadSystemStructs.Append(InOther.DeadSystemStructs);
	DeadProcessorClasses.Append(InOther.DeadProcessorClasses);
	DeadExtensionClasses.Append(InOther.DeadExtensionClasses);
	bAffectedSetsComplete &= InOther.bAffectedSetsComplete;
	EventSerial = FMath::Max(EventSerial, InOther.EventSerial);
}

namespace Private
{
	/**
	 * Guards the singleton and the id counters; none of these paths is hot. Does not make the ledger reachable
	 * from a closed AutoRTFM transaction: Get() enumerates the object hash and subscribes to multicast delegates.
	 */
	FTransactionallySafeCriticalSection GLedgerCS;

	/**
	 * Guarded by GLedgerCS. Never freed before static destruction: teardown retires the instance in place (see
	 * Retire), so references handed out earlier cannot dangle. Retirement at OnPreExit is the real teardown;
	 * everything after it is best-effort cleanup of an already-quiescent husk.
	 */
	TUniquePtr<FModuleElementLedger> GLedger;

	/** Guarded by GLedgerCS. Latches at process exit only, so a module reload is free to revive the ledger. */
	bool bLedgerRetiredAtExit = false;

	/**
	 * Mirror of the LIVE instance's deferral latch: FlushDeferredSweep's fast path reads it without resolving
	 * the instance. Detached instances leave it alone; written under the live instance's Lock.
	 */
	std::atomic<bool> GAnySweepDeferred = false;

	// process-lifetime counters, guarded by GLedgerCS; never reused across instances or retire/revive cycles, so
	// a stale handle cannot alias a later registration
	uint64 GNextParticipantId = 1;
	uint64 GNextCallableId = 1;

	uint64 MakeParticipantId()
	{
		UE::TScopeLock ScopeLock(GLedgerCS);
		return GNextParticipantId++;
	}

	uint64 MakeCallableId()
	{
		UE::TScopeLock ScopeLock(GLedgerCS);
		return GNextCallableId++;
	}

	/**
	 * Same identity rule as the ids above, for generations: no two instances and no two retire/revive cycles ever
	 * share one, so a handle stamped by any other instance answers stale everywhere.
	 */
	uint32 GNextLedgerGeneration = 1;

	uint32 MakeLedgerGeneration()
	{
		UE::TScopeLock ScopeLock(GLedgerCS);
		return GNextLedgerGeneration++;
	}
} // namespace Private

//----------------------------------------------------------------------//
// FModuleElementLedger - lifecycle
//----------------------------------------------------------------------//
FModuleElementLedger& FModuleElementLedger::Get()
{
	UE::TScopeLock ScopeLock(Private::GLedgerCS);

	const bool bNeedsCreation = (Private::GLedger.IsValid() == false);
	// a retired-at-exit instance is returned as the husk it is; its bRetired gate rejects registrations
	if (bNeedsCreation == false && Private::bLedgerRetiredAtExit)
	{
		testableEnsureMsgf(false, "The module-element ledger is being requested after process teardown started.");
		return *Private::GLedger;
	}
	if (bNeedsCreation || Private::GLedger->IsRetired())
	{
		// a retirement in flight must not be revived out from under itself: Retire()'s deadline broadcast runs
		// with GLedgerCS released, so a deadline callback can land here with bRetired already set
		if (!bNeedsCreation && Private::GLedger->IsRetiring())
		{
			testableEnsureMsgf(false, "The module-element ledger is being requested while it is retiring; the revival is refused.");
			return *Private::GLedger;
		}

		// revived this late, only static destruction cleans it up; revive anyway, with the ensure as the record
		testableEnsureMsgf(Private::bLedgerRetiredAtExit == false
			, "The module-element ledger is being requested after process teardown started.");

		if (bNeedsCreation)
		{
			// no eager creation hook on purpose: FDelayedAutoRegisterHelper fires under the loader lock before
			// this module's own UObjects are registered, and UMassProcessor::StaticClass() there fails the DLL load
			Private::GLedger = TUniquePtr<FModuleElementLedger>(new FModuleElementLedger(FModuleElementLedger::EMode::Live));
		}
		else
		{
			// a MassCore reload: subscriptions and backfill rebuilt without ever having freed the instance
			Private::GLedger->Initialize();
		}
	}
	else if (Private::GLedger->Mode == EMode::Live && Private::GLedger->OnObjectsRegisteredHandle.IsValid() == false)
	{
		// completes a construction or revival that happened off the game thread (the handle is only ever touched
		// under GLedgerCS, held here); Initialize defers again if this call is off it too
		Private::GLedger->Initialize();
	}
	return *Private::GLedger;
}

FModuleElementLedger* FModuleElementLedger::TryGet()
{
	// a mutex for a pointer read is deliberate: every caller is a cold teardown or query path, and the lock orders
	// the read against creation and retirement without a separate atomic
	UE::TScopeLock ScopeLock(Private::GLedgerCS);
	return Private::GLedger.Get();
}

void FModuleElementLedger::RetireInstance()
{
	// Resolve-then-release rather than holding GLedgerCS across the call: Retire()'s deadline broadcast takes
	// CallbackCS, which the file's order puts ahead of GLedgerCS. The instance is never freed, so the released
	// pointer cannot dangle.
	if (FModuleElementLedger* Ledger = TryGet())
	{
		Ledger->Retire();
	}
}

void FModuleElementLedger::RetireAtExit()
{
	{
		UE::TScopeLock ScopeLock(Private::GLedgerCS);
		Private::bLedgerRetiredAtExit = true;
	}
	RetireInstance();
}

bool FModuleElementLedger::IsRetiredAtExit()
{
	UE::TScopeLock ScopeLock(Private::GLedgerCS);
	return Private::bLedgerRetiredAtExit;
}

FModuleElementLedger::FModuleElementLedger(const EMode InMode)
	: Mode(InMode)
	, LedgerGeneration(Private::MakeLedgerGeneration())
{
	Initialize();
}

void FModuleElementLedger::Initialize()
{
	{
		// Cleared first, on any thread: an off-game-thread construction must still accept registrations - they
		// only sit undriven until the deferred subscription below lands on a later game-thread call.
		UE::TWriteScopeLock ScopeLock(Lock);
		bRetired = false;
	}

	// The subscriptions mutate multicast delegates with no synchronization of their own, and the backfill holds
	// raw unrooted package pointers across a lock release - both game-thread-only. Off it they stay pending;
	// completion comes from the task scheduled below or from any earlier game-thread create-or-revive call
	// (Get() keys on OnObjectsRegisteredHandle).
	if (!IsInGameThread())
	{
		if (Mode == EMode::Live)
		{
			// Scheduled once per pending deferral, not once per off-thread call: every off-thread create-or-revive
			// while the game thread has not landed re-enters here, and each would otherwise queue another task and
			// another log line. Guarded by GLedgerCS, which every live-instance route into Initialize() holds.
			if (bDeferredInitScheduled == false)
			{
				bDeferredInitScheduled = true;
				UE_LOGF(LogMass, Log, "%s: initialization requested off the game thread; deferring delegate subscription"
					" and backfill to a game-thread task.", __FUNCTION__);
				AsyncTask(ENamedThreads::GameThread, [Self = this]()
				{
					UE::TScopeLock ScopeLock(Private::GLedgerCS);
					// Pointer identity only, no dereference on mismatch - Self may have been freed if it was a
					// swap-created instance. A mismatch (debug ledger swap in effect) leaves the flag set; the
					// clear at the top of Initialize()'s game-thread path unsticks it whenever any route
					// completes the initialization.
					if (Private::GLedger.Get() == Self)
					{
						Self->bDeferredInitScheduled = false;
						if (Self->IsRetired() == false && Self->OnObjectsRegisteredHandle.IsValid() == false)
						{
							Self->Initialize();
						}
					}
				});
			}
		}
		else
		{
			// no completion task for a detached instance: its lifetime is the owning test's, which nothing
			// scheduled for later may assume
			testableEnsureMsgf(false, "A detached module-element ledger was initialized off the game thread;"
				" its backfill is skipped and nothing reschedules it. Construct and drive detached instances on the game thread.");
		}
		return;
	}

	if (Mode == EMode::Live)
	{
		// completion by any game-thread route consumes the scheduled-once latch - the task may have landed while a
		// debug ledger swap had this instance stashed and skipped it
		bDeferredInitScheduled = false;
	}

	if (Mode == EMode::Live && OnObjectsRegisteredHandle.IsValid() == false)
	{
		// Subscribing before enumerating what is already loaded closes the boot-order window: a module whose
		// registration is still in flight while the backfill runs gets caught by its terminal broadcast instead
		// of falling through the crack. Package records are rebuilt idempotently, so processing a package both
		// ways is harmless.
		OnObjectsRegisteredHandle = FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.AddRaw(this
			, &FModuleElementLedger::OnCompiledInUObjectsRegistered);
		OnPackagesUnloadedHandle = FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.AddRaw(this, &FModuleElementLedger::OnModulePackagesUnloaded);

		// The ledger cannot rely on any module's shutdown hook: MassCore is only ever pulled in as a link-time
		// dependency and never gets an IModuleInterface callback of its own. OnPreExit is broadcast both by the
		// engine loop and by the Engine-free hosts that wire up module unloading.
		OnPreExitHandle = FCoreDelegates::OnPreExit.AddStatic(&FModuleElementLedger::RetireAtExit);

		// the backstop for a deferred event no boundary flushed, and the parked-work deadline: manifest
		// participants holding GC-visible references must apply before the collection
		OnPreGarbageCollectHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddRaw(this, &FModuleElementLedger::OnPreGarbageCollect);

#if WITH_RELOAD
		OnReloadCompleteHandle = FCoreUObjectDelegates::ReloadCompleteDelegate.AddRaw(this, &FModuleElementLedger::OnReloadComplete);
#endif // WITH_RELOAD
	}

	// The backfill is as much a part of revival as of construction: while retired the ledger was unsubscribed from
	// the registration delegate, so anything that registered in that window can only be recovered by enumerating.
	BackfillLoadedPackages();

	// load participants accepted while an off-game-thread initialization was pending were never notified of what the backfill records
	QueueLoadNotification();

	// types registered while this ledger was not subscribed were never reported to the entity managers' element type sweep
	Private::MarkElementTypeSweepPending();
}

void FModuleElementLedger::Retire()
{
	// Retiring from inside a sweep would clear the state the stage loop is consuming and destroy the TFunction it
	// is executing. The ledger's own self-teardown runs after the stage loop has finished and the flag has been
	// cleared, so it passes.
	if (!testableEnsureMsgf(IsSweeping() == false
		, "The module-element ledger cannot be retired from inside an unload sweep."))
	{
		return;
	}
	// same requirement as the sweeps, for the same reason: the delegate unbinds below touch multicast delegates
	// with no synchronization of their own
	if (!testableEnsureMsgf(IsInGameThread(), "The module-element ledger has to be retired on the game thread. Skipping the retirement."))
	{
		return;
	}

	{
		// Ahead of the deadline broadcast: a registration made from inside a deadline callback would land only to
		// be wiped moments later by this same retirement, so let AddParticipant's retired gate reject it instead.
		// bRetiring is what keeps that gate reachable - Get()'s revival branch would otherwise see bRetired and
		// clear it through Initialize() before the gate is consulted.
		UE::TWriteScopeLock ScopeLock(Lock);
		bRetired = true;
		bRetiring = true;
	}

	// Before GLedgerCS and before the registrations are cleared: the deadline callbacks run under CallbackCS and
	// may re-enter the ledger's create-or-revive paths, which take GLedgerCS - and CallbackCS -> GLedgerCS is the
	// file's order, so the broadcast must not run under it.
	BroadcastParkedWorkDeadline(EModuleUnloadDeadline::LedgerRetiring);

	// Every touch of the live instance's delegate handles happens under GLedgerCS, and this is the one writer
	// that can otherwise arrive without it (the self-unload path calls the member from the sweep's scope exit).
	// MakeLedgerGeneration takes GLedgerCS too, and the lock order puts it ahead of Lock, so the draw below must
	// happen before Lock is taken.
	UE::TScopeLock LedgerScopeLock(Private::GLedgerCS);

	if (Mode == EMode::Live)
	{
		// Unbind first, on the game thread - removing a binding from inside its own broadcast is supported. The
		// handles are reset so a later revival subscribes fresh and the destructor's removals no-op.
		FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Remove(OnObjectsRegisteredHandle);
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Remove(OnPackagesUnloadedHandle);
		FCoreDelegates::OnPreExit.Remove(OnPreExitHandle);
		FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(OnPreGarbageCollectHandle);
		OnObjectsRegisteredHandle.Reset();
		OnPackagesUnloadedHandle.Reset();
		OnPreExitHandle.Reset();
		OnPreGarbageCollectHandle.Reset();
#if WITH_RELOAD
		FCoreUObjectDelegates::ReloadCompleteDelegate.Remove(OnReloadCompleteHandle);
		OnReloadCompleteHandle.Reset();
#endif // WITH_RELOAD
	}

	// the load participants are cleared below, so a pending notification has nobody left to reach
	if (OnBeginFrameHandle.IsValid())
	{
		FCoreDelegates::OnBeginFrame.Remove(OnBeginFrameHandle);
		OnBeginFrameHandle.Reset();
	}

	// drawn while only GLedgerCS is held: taking it under Lock would reverse the stated GLedgerCS -> Lock order
	const uint32 NewLedgerGeneration = Private::MakeLedgerGeneration();

	UE::TWriteScopeLock ScopeLock(Lock);

	// The participant list must be cleared here, while every module is still mapped: the entries hold TFunctions
	// whose code and captures live in the dying modules. A handle that survives the retirement keeps looking
	// valid; the generation re-draw below makes IsParticipantRegistrationCurrent report it stale, and holders
	// that consult it re-register. The log below is the trace of what was still registered.
	for (const FParticipant& Participant : Participants)
	{
		UE_LOGF(LogMass, Verbose, "%s: participant %ls was still registered at ledger retirement."
			, __FUNCTION__, *Participant.DebugName.ToString());
	}

	SeenPackages.Empty();
	// Tracked base classes and callable provenances survive the retirement: both come from one-shot startup calls
	// other modules will not repeat. Stale weak base-class entries die in the post-sweep prune; enumerated record
	// contents are rebuilt by the revival's backfill, so records are kept only for their callables.
	for (TMap<FName, FPackageRecord>::TIterator It = PackageRecords.CreateIterator(); It; ++It)
	{
		if (It->Value.CallableIds.IsEmpty())
		{
			It.RemoveCurrent();
		}
		else
		{
			It->Value.ProcessorClasses.Reset();
			It->Value.ExtensionClasses.Reset();
			It->Value.ElementStructs.Reset();
			It->Value.SystemStructs.Reset();
		}
	}
	Participants.Empty();
	PendingParticipants.Empty();
	ParticipantsUnregisteredDuringSweep.Empty();
	for (const FLoadParticipant& Participant : LoadParticipants)
	{
		UE_LOGF(LogMass, Verbose, "%s: load participant %ls was still registered at ledger retirement."
			, __FUNCTION__, *Participant.DebugName.ToString());
	}
	LoadParticipants.Empty();
	bLoadNotificationPending = false;
	// A deferred event wiped here is lost for good - retirement means this code is about to be unmapped, so a
	// replay is off the table. Reachable only when the ledger's own module unloads with another event still
	// latched, at which point every dependent module's participants are already gone with their modules; the
	// warning is for the residual case of a participant hosted outside the Mass dependency chain.
	if (bSweepDeferred)
	{
		for (const FName PackageName : DeferredSweepPackageNames)
		{
			UE_LOGF(LogMass, Warning, "%s: retiring with the deferred unload of package %ls still latched; its sweep is lost."
				, __FUNCTION__, *PackageName.ToString());
		}
	}
	DeferredSweepPackageNames.Empty();
	PackageNamesBeingFlushed.Empty();
	bSweepDeferred = false;
	if (Mode == EMode::Live)
	{
		Private::GAnySweepDeferred = false;
	}
	// registrations are gone; handles stamped with earlier generations stop passing the currency check, which is
	// what lets statically held holders re-register after a revival
	LedgerGeneration = NewLedgerGeneration;
#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
	// same hazard as the participants above: a TFunction whose code and captures may live in a dying module
	DebugProcessScriptPackagePreStoreHook = nullptr;
#endif
	// game-thread-confined like every access to it; cleared inside this locked section only because it rides along
	bDeferredSelfTeardown = false;
	bRetired = true;
	bRetiring = false;
}

bool FModuleElementLedger::IsSweeping() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return bSweepInProgress;
}

bool FModuleElementLedger::IsRetired() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return bRetired;
}

bool FModuleElementLedger::IsRetiring() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return bRetiring;
}

FModuleElementLedger::~FModuleElementLedger()
{
	// For the Live instance this is only reachable through static destruction - teardown proper is Retire(),
	// which resets these handles so the removals below no-op after it. On a never-retired instance they are the
	// last chance to unbind, though the delegate statics' destruction order is unspecified at that point.
	if (Mode == EMode::Live)
	{
		FCoreUObjectDelegates::CompiledInUObjectsRegisteredDelegate.Remove(OnObjectsRegisteredHandle);
		FCoreUObjectDelegates::CompiledInUObjectsRemovedDelegate.Remove(OnPackagesUnloadedHandle);
		FCoreDelegates::OnPreExit.Remove(OnPreExitHandle);
		FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(OnPreGarbageCollectHandle);
#if WITH_RELOAD
		FCoreUObjectDelegates::ReloadCompleteDelegate.Remove(OnReloadCompleteHandle);
#endif // WITH_RELOAD
	}
	// either mode: a detached instance binds the begin frame too, and its owning test may destroy it with a notification pending
	FCoreDelegates::OnBeginFrame.Remove(OnBeginFrameHandle);
}

//----------------------------------------------------------------------//
// FModuleElementLedger - provenance tracking
//----------------------------------------------------------------------//
void FModuleElementLedger::BackfillLoadedPackages()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FModuleElementLedger::BackfillLoadedPackages);

	// The collected raw package pointers are unrooted across the iterator's lock release, so only the game thread
	// may run the enumeration - guaranteed by the sole caller, Initialize().

	// Only script packages are of interest, here and everywhere else the ledger filters: asset packages never
	// ride the compiled-in registration and removal delegates.
	// The iterator holds the global object array's lock for its whole lifetime, so the collection is a separate
	// pass - nesting our lock or the UObject hash lock underneath it would stall worker-thread UObject creation
	// and invert the lock order ProcessScriptPackage keeps.
	TArray<const UPackage*> ScriptPackages;
	{
		for (FThreadSafeObjectIterator It(UPackage::StaticClass()); It; ++It)
		{
			const UPackage* Package = Cast<UPackage>(*It);
			if (Package && FPackageName::IsScriptPackage(Package->GetName()))
			{
				ScriptPackages.Add(Package);
			}
		}
	}

	{
		UE::TWriteScopeLock ScopeLock(Lock);
		for (const UPackage* Package : ScriptPackages)
		{
			SeenPackages.Add(Package->GetFName());
		}
	}

	for (const UPackage* Package : ScriptPackages)
	{
		ProcessScriptPackage(*Package);
	}
}

void FModuleElementLedger::OnCompiledInUObjectsRegistered(const FName ModuleName, const ECompiledInUObjectsRegisteredStatus Status)
{
	// PostCDO and SkippedCDO are both terminal: either way all the module's types are registered and enumerable
	// (SkippedCDO is broadcast instead of PostCDO when preemptive CDO creation is disabled).
	if (Status != ECompiledInUObjectsRegisteredStatus::PostCDO && Status != ECompiledInUObjectsRegisteredStatus::SkippedCDO)
	{
		return;
	}

	Private::MarkElementTypeSweepPending();

	// ahead of the name gate: delayed compiled-in types (RegisterDelayedCompiledInTypes) register under no module name
	QueueLoadNotification();

	if (ModuleName.IsNone())
	{
		return;
	}

	// No thread gate of this handler's own; two mechanisms carry it instead. The record building is lock-guarded
	// (ProcessScriptPackage snapshots under Lock and releases it across its enumeration to keep the UObjectHash ->
	// Lock order), and the one unsynchronized thing reached from here - the wrapper resolution at the end - gates
	// itself on the game thread and defers, leaving its entries pending for the next resolution point.
	const FName PackageName = FPackageName::GetModuleScriptPackageName(ModuleName);
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		SeenPackages.Add(PackageName);
		// A re-registration under a latched name - or one FlushDeferredSweep is resolving right now - means the
		// module reloaded before the deferred sweep replayed. The record is rebuilt from the new image below, so
		// a replay would scrub the reloaded module's live registrations; the previous image's sweep is lost, same
		// as a latch that outlived its package.
		const bool bInvalidatedLatched = DeferredSweepPackageNames.Remove(PackageName) > 0;
		const bool bInvalidatedInFlight = PackageNamesBeingFlushed.Remove(PackageName) > 0;
		if (bInvalidatedLatched || bInvalidatedInFlight)
		{
			UE_LOGF(LogMass, Warning, "%s: package %ls re-registered while its unload sweep was still deferred; the previous image's sweep is lost."
				, __FUNCTION__, *PackageName.ToString());
			if (bInvalidatedLatched && DeferredSweepPackageNames.IsEmpty())
			{
				bSweepDeferred = false;
				if (Mode == EMode::Live)
				{
					Private::GAnySweepDeferred = false;
				}
			}
		}
	}

	// the registration broadcast fires for every module regardless of whether it defines any UObjects,
	// so a missing script package is a valid outcome - the package stays "seen" with no record.
	if (const UPackage* Package = FindPackage(nullptr, *PackageName.ToString()))
	{
		ProcessScriptPackage(*Package);
	}

	// The terminal registration broadcast is the earliest point a just-loaded module's StaticClass/StaticStruct
	// thunks are safe to call, and ProcessNewlyLoadedUObjects drains ALL pending compiled-in registrations before
	// broadcasting - every pending subsystem-wrapper registration is resolvable here, not only the named
	// module's. Live instance only: the resolution mutates process-global state.
	if (Mode == EMode::Live)
	{
		ResolvePendingStaticSubsystemWrappers();
	}
}

void FModuleElementLedger::ProcessScriptPackage(const UPackage& Package)
{
	// The enumeration below takes CoreUObject's own locks, so the filter is snapshotted and our lock released for
	// the duration (Lock -> UObjectHash here would invert the registration-delegate path's UObjectHash -> Lock).
	// The snapshot is re-validated before the result is stored, so a concurrent RegisterTrackedBaseClass forces
	// re-enumeration instead of being overwritten.
	const FName PackageName = Package.GetFName();

	// Retried if the filter changed underneath the enumeration. RegisterTrackedBaseClass is callable from any thread
	// and the post-sweep prune bumps the version too, so there is no argument that a retry cannot recur - bound it
	// and take the stale snapshot rather than spin.
	constexpr int32 MaxAttempts = 4;
	for (int32 Attempt = 0; Attempt < MaxAttempts; ++Attempt)
	{
		TArray<TWeakObjectPtr<const UClass>> BaseClassesSnapshot;
		uint32 SnapshotVersion = 0;
		{
			UE::TReadScopeLock ScopeLock(Lock);
			BaseClassesSnapshot = TrackedBaseClasses;
			SnapshotVersion = TrackedBaseClassesVersion;
		}

		TArray<TWeakObjectPtr<const UClass>> ProcessorClasses;
		TArray<TWeakObjectPtr<const UClass>> ExtensionClasses;
		TArray<TWeakObjectPtr<const UScriptStruct>> ElementStructs;
		TArray<TWeakObjectPtr<const UScriptStruct>> SystemStructs;

		// resolved once per package rather than per enumerated object - each of these is a function-local-static guard load
		const UClass* const ProcessorBaseClass = UMassProcessor::StaticClass();
		const UScriptStruct* const ElementBaseStruct = FMassElement::StaticStruct();
		const UScriptStruct* const SystemBaseStruct = FMassSystem::StaticStruct();

		ForEachObjectWithPackage(&Package, [&BaseClassesSnapshot, &ProcessorClasses, &ExtensionClasses, &ElementStructs
			, &SystemStructs, ProcessorBaseClass, ElementBaseStruct, SystemBaseStruct](UObject* Object)
		{
			if (const UClass* Class = Cast<UClass>(Object))
			{
				if (Class->IsChildOf(ProcessorBaseClass))
				{
					ProcessorClasses.Add(Class);
				}
				else
				{
					for (const TWeakObjectPtr<const UClass>& WeakBaseClass : BaseClassesSnapshot)
					{
						const UClass* BaseClass = WeakBaseClass.Get();
						if (BaseClass && Class->IsChildOf(BaseClass))
						{
							ExtensionClasses.Add(Class);
							break;
						}
					}
				}
			}
			else if (const UScriptStruct* Struct = Cast<UScriptStruct>(Object))
			{
				if (Struct->IsChildOf(ElementBaseStruct))
				{
					ElementStructs.Add(Struct);
				}
				// FMassSystem is a USTRUCT root of its own, disjoint from FMassElement. Without this branch a
				// package whose only Mass content is a subsystem wrapper classifies as Mass-free and its unload
				// is skipped by the relevance early-out.
				else if (Struct->IsChildOf(SystemBaseStruct))
				{
					SystemStructs.Add(Struct);
				}
			}
			return true;
		}, EGetObjectsFlags::None);

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
		// the deterministic trigger for the retry below: a test-installed filter change lands exactly in the
		// window between the snapshot's enumeration and its validation
		if (DebugProcessScriptPackagePreStoreHook)
		{
			DebugProcessScriptPackagePreStoreHook();
		}
#endif

		UE::TWriteScopeLock ScopeLock(Lock);
		if (SnapshotVersion != TrackedBaseClassesVersion && Attempt + 1 < MaxAttempts)
		{
			continue;
		}
		if (SnapshotVersion != TrackedBaseClassesVersion)
		{
			UE_LOGF(LogMass, Verbose, "%s: tracked-class filter kept changing while enumerating %ls; storing the last snapshot."
				, __FUNCTION__, *PackageName.ToString());
		}

		// ExtensionClasses is merged rather than assigned: RegisterTrackedBaseClass backfills entries
		// concurrently, and the bounded retry's final attempt deliberately stores a stale snapshot. The other
		// arrays only ever come from this enumeration, so assignment is exact for them.
		if (ProcessorClasses.Num() || ExtensionClasses.Num() || ElementStructs.Num() || SystemStructs.Num())
		{
			// rebuild the enumerated view; explicit callable registrations are owned by their registrants and preserved
			FPackageRecord& Record = PackageRecords.FindOrAdd(PackageName);
			for (const TWeakObjectPtr<const UClass>& ExistingExtensionClass : Record.ExtensionClasses)
			{
				ExtensionClasses.AddUnique(ExistingExtensionClass);
			}
			Record.ProcessorClasses = MoveTemp(ProcessorClasses);
			Record.ExtensionClasses = MoveTemp(ExtensionClasses);
			Record.ElementStructs = MoveTemp(ElementStructs);
			Record.SystemStructs = MoveTemp(SystemStructs);
		}
		else if (FPackageRecord* ExistingRecord = PackageRecords.Find(PackageName))
		{
			ExistingRecord->ProcessorClasses.Reset();
			ExistingRecord->ElementStructs.Reset();
			ExistingRecord->SystemStructs.Reset();
			// deliberately not ExtensionClasses - see the merge above
		}
		return;
	}
}

void FModuleElementLedger::RegisterTrackedBaseClass(TNotNull<const UClass*> BaseClass)
{
	// attribute the already-loaded portion of the hierarchy (including the base class itself) to its packages;
	// classes from modules loaded later are picked up via the compiled-in registration delegate. Gathered before
	// the lock is taken so the hierarchy walk does not run under it.
	TArray<UClass*> Classes;
	GetDerivedClasses(BaseClass, Classes, /*bRecursive=*/true);
	const UClass* BaseClassPtr = BaseClass;
	Classes.Add(const_cast<UClass*>(BaseClassPtr));

	UE::TWriteScopeLock ScopeLock(Lock);

	// same contract as participant registration: writes into a retired ledger resurrect state nothing will drive
	// or clear, so they are rejected rather than accepted into the void
	if (!testableEnsureMsgf(bRetired == false
		, "Attempting to register tracked base class %ls with a retired ledger. Rejected."
		, *BaseClass->GetName()))
	{
		return;
	}

	const TWeakObjectPtr<const UClass> WeakBaseClass(BaseClass);
	if (TrackedBaseClasses.Contains(WeakBaseClass))
	{
		return;
	}
	// registering the filter and backfilling it happen in one critical section, so a concurrent caller either sees
	// no registration at all or sees one that is already in effect
	TrackedBaseClasses.Add(WeakBaseClass);
	++TrackedBaseClassesVersion;

	for (const UClass* Class : Classes)
	{
		// GetPackage walks to the outermost object and cannot return null, so only the script-package test is needed:
		// non-script packages (Blueprint classes living in asset packages) never ride the compiled-in
		// registration/removal delegates, so they are of no interest to the ledger
		const UPackage* Package = Class->GetPackage();
		if (FPackageName::IsScriptPackage(Package->GetName()) == false)
		{
			continue;
		}

		const FName PackageName = Package->GetFName();
		// Deliberately not added to SeenPackages: "defines a subclass of a tracked base" is not the same fact as
		// "the ledger observed this package registering", and conflating them would disarm the provenance-hole
		// ensure and the conservative full sweep for exactly the packages most likely to have a hole. A package
		// that got this far did register, so it is already in the set.

		// A record created for a package the in-flight sweep is unloading would be resurrected as a permanently
		// non-empty set of dead weak pointers, since the sweep drops records when it finishes. Packages the sweep
		// is not touching are recorded normally - skipping those would lose the backfill for good, because a repeat
		// RegisterTrackedBaseClass for an already-tracked class returns early.
		if (bSweepInProgress && ensure(ActiveUnloadContext) && ActiveUnloadContext->IsUnloading(PackageName))
		{
			continue;
		}
		PackageRecords.FindOrAdd(PackageName).ExtensionClasses.AddUnique(Class);
	}
}

FCallableProvenanceHandle FModuleElementLedger::RegisterCallableProvenance(const FName ProvenancePackageName)
{
	FCallableProvenanceHandle Handle;

	if (!testableEnsureMsgf(ProvenancePackageName.IsNone() == false
		, "Raw-callable registration requires valid provenance: the script package name of the module owning the callable's code."))
	{
		return Handle;
	}

	Handle.Id = Private::MakeCallableId();
	Handle.PackageName = ProvenancePackageName;

	UE::TWriteScopeLock ScopeLock(Lock);

	// same contract as participant registration: writes into a retired ledger resurrect state nothing will drive
	// or clear, so they are rejected rather than accepted into the void
	if (!testableEnsureMsgf(bRetired == false
		, "Attempting to register callable provenance for %ls with a retired ledger. Rejected."
		, *ProvenancePackageName.ToString()))
	{
		Handle.Reset();
		return Handle;
	}

	// same hazard RegisterTrackedBaseClass guards against: a record inserted for a package the in-flight sweep is
	// unloading gets deleted by the sweep tail, stranding a valid-looking handle whose unregister silently no-ops
	if (bSweepInProgress && ensure(ActiveUnloadContext) && ActiveUnloadContext->IsUnloading(ProvenancePackageName))
	{
		UE_LOGF(LogMass, Log, "%s: rejecting callable provenance for %ls - the package is being unloaded by the sweep in flight."
			, __FUNCTION__, *ProvenancePackageName.ToString());
		Handle.Reset();
		return Handle;
	}

	PackageRecords.FindOrAdd(ProvenancePackageName).CallableIds.Add(Handle.Id);
	return Handle;
}

void FModuleElementLedger::UnregisterCallableProvenance(FCallableProvenanceHandle& Handle)
{
	if (Handle.IsValid() == false)
	{
		return;
	}

	{
		UE::TWriteScopeLock ScopeLock(Lock);
		// the record can be legitimately gone if the provenance package has already been unloaded and swept
		if (FPackageRecord* Record = PackageRecords.Find(Handle.PackageName))
		{
			Record->CallableIds.Remove(Handle.Id);
		}
	}
	Handle.Reset();
}

bool FModuleElementLedger::HasSeenPackage(const FName PackageName) const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return SeenPackages.Contains(PackageName);
}

bool FModuleElementLedger::IsPackageMassRelevant(const FName PackageName) const
{
	UE::TReadScopeLock ScopeLock(Lock);
	const FPackageRecord* Record = PackageRecords.Find(PackageName);
	return Record && Record->IsEmpty() == false;
}

//----------------------------------------------------------------------//
// FModuleElementLedger - participants
//----------------------------------------------------------------------//
FModuleUnloadParticipantHandle FModuleElementLedger::RegisterUnloadParticipant(FUnloadParticipantFunction&& Callback, const FName DebugName)
{
	FModuleUnloadParticipantHandle Handle;

	if (!testableEnsureMsgf(static_cast<bool>(Callback)
		, "Attempting to register unload participant %ls with an unbound callback.", *DebugName.ToString()))
	{
		return Handle;
	}

	FParticipant Participant;
	Participant.DebugName = DebugName;
	Participant.Callback = MoveTemp(Callback);
	return AddParticipant(MoveTemp(Participant));
}

FModuleUnloadParticipantHandle FModuleElementLedger::RegisterManifestUnloadParticipant(FManifestUnloadParticipantFunction&& Callback
	, FManifestUnloadDeadlineFunction&& DeadlineCallback, const FName DebugName)
{
	FModuleUnloadParticipantHandle Handle;

	if (!testableEnsureMsgf(static_cast<bool>(Callback) && static_cast<bool>(DeadlineCallback)
		, "Attempting to register manifest unload participant %ls with an unbound callback"
		" (the deadline callback is required - parked work with no deadline would be silently droppable).", *DebugName.ToString()))
	{
		return Handle;
	}

	FParticipant Participant;
	Participant.DebugName = DebugName;
	Participant.ManifestCallback = MoveTemp(Callback);
	Participant.DeadlineCallback = MoveTemp(DeadlineCallback);
	return AddParticipant(MoveTemp(Participant));
}

FModuleUnloadParticipantHandle FModuleElementLedger::AddParticipant(FParticipant&& Participant)
{
	FModuleUnloadParticipantHandle Handle;
	// Assigned ahead of Lock: MakeParticipantId takes GLedgerCS, and GLedgerCS -> Lock is the established order.
	// A rejection below wastes the id, which is harmless.
	Handle.Id = Private::MakeParticipantId();
	Participant.Id = Handle.Id;

	UE::TWriteScopeLock ScopeLock(Lock);

	// A registration into a retired ledger would never be driven - nothing is subscribed to broadcast into it.
	// Reachable only by racing the retirement: Get() revived the instance, released GLedgerCS, and the ledger
	// retired again before this call took Lock. Rejecting is benign - a retiring ledger leaves with its module.
	if (!testableEnsureMsgf(bRetired == false
		, "Attempting to register %ls unload participant %ls with a retired ledger. Registration rejected."
		, Participant.ManifestCallback ? TEXT("manifest") : TEXT("staged"), *Participant.DebugName.ToString()))
	{
		Handle.Reset();
		return Handle;
	}

	// A sweep walks Participants with the lock released, so it must not be reallocated underneath it. Testing the
	// flag and appending happen in the same critical section as the sweep's own transition into that walk, so a
	// registration either completes before the sweep starts or lands in PendingParticipants.
	TArray<FParticipant>& Target = bSweepInProgress ? PendingParticipants : Participants;
	Target.Add(MoveTemp(Participant));
	Handle.Generation = LedgerGeneration;
	return Handle;
}

bool FModuleElementLedger::IsParticipantRegistrationCurrent(const FModuleUnloadParticipantHandle& Handle) const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return Handle.IsValid() && Handle.Generation == LedgerGeneration;
}

void FModuleElementLedger::UnregisterUnloadParticipant(FModuleUnloadParticipantHandle& Handle)
{
	if (Handle.IsValid() == false)
	{
		return;
	}

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
	// A probe, not the real acquisition: counts the contended case so tests get deterministic evidence that an
	// unregistration blocked on an executing callback. Racy by nature, which only undercounts; recursion (a
	// callback unregistering from inside the sweep) succeeds the probe and counts nothing.
	if (CallbackCS.TryLock())
	{
		CallbackCS.Unlock();
	}
	else
	{
		++DebugUnregisterContendedCount;
	}
#endif
	// Waits out a callback the sweep may be executing right now - the caller is typically destroying itself and the
	// callback holds a raw pointer to it. Recursive, so a callback unregistering from inside the sweep passes
	// straight through. Always taken ahead of Lock; the sweep holds it while a callback may take Lock.
	UE::TScopeLock CallbackScopeLock(CallbackCS);

	{
		UE::TWriteScopeLock ScopeLock(Lock);
		const auto MatchesHandle = [Id = Handle.Id](const FParticipant& Participant)
		{
			return Participant.Id == Id;
		};

		// the deadline can no longer reach this participant, so the loss gets its trace here; applying instead is
		// not an option - the caller is typically mid-teardown, which is the least safe moment to run its scrub
		if (const FParticipant* Found = Participants.FindByPredicate(MatchesHandle); Found && Found->bHasParkedWork)
		{
			UE_LOGF(LogMass, Warning, "%s: participant %ls is unregistering with parked work from event %llu still pending; that work is lost."
				, __FUNCTION__, *Found->DebugName.ToString(), Found->ParkedEventSerial);
		}

		if (bSweepInProgress)
		{
			// removing from Participants would invalidate the storage the stage loop is walking, so record the id
			// instead and let the sweep compact once it is done
			if (Participants.ContainsByPredicate(MatchesHandle))
			{
				ParticipantsUnregisteredDuringSweep.Add(Handle.Id);
			}
			else
			{
				PendingParticipants.RemoveAll(MatchesHandle);
			}
		}
		else
		{
			Participants.RemoveAll(MatchesHandle);
		}
	}
	Handle.Reset();
}

//----------------------------------------------------------------------//
// FModuleElementLedger - load participants
//----------------------------------------------------------------------//
FModuleLoadParticipantHandle FModuleElementLedger::RegisterLoadParticipant(FModuleLoadParticipantFunction&& Callback, const FName DebugName)
{
	FModuleLoadParticipantHandle Handle;

	if (!testableEnsureMsgf(static_cast<bool>(Callback)
		, "Attempting to register load participant %ls with an unbound callback.", *DebugName.ToString()))
	{
		return Handle;
	}

	// ahead of Lock for the GLedgerCS -> Lock order, as in AddParticipant
	Handle.Id = Private::MakeParticipantId();

	UE::TWriteScopeLock ScopeLock(Lock);
	if (!testableEnsureMsgf(bRetired == false
		, "Attempting to register load participant %ls with a retired ledger. Registration rejected.", *DebugName.ToString()))
	{
		Handle.Reset();
		return Handle;
	}

	// a notification in flight walks a snapshot, so appending here is safe and the newcomer is first reached by the next one
	LoadParticipants.Add(FLoadParticipant{ Handle.Id, DebugName, MoveTemp(Callback) });
	Handle.Generation = LedgerGeneration;
	return Handle;
}

void FModuleElementLedger::UnregisterLoadParticipant(FModuleLoadParticipantHandle& Handle)
{
	if (Handle.IsValid() == false)
	{
		return;
	}

	// same reason and order as UnregisterUnloadParticipant: waits out a notification executing the caller's callback
	UE::TScopeLock CallbackScopeLock(CallbackCS);
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		LoadParticipants.RemoveAll([Id = Handle.Id](const FLoadParticipant& Participant)
			{
				return Participant.Id == Id;
			});
	}
	Handle.Reset();
}

bool FModuleElementLedger::IsLoadParticipantRegistrationCurrent(const FModuleLoadParticipantHandle& Handle) const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return Handle.IsValid() && Handle.Generation == LedgerGeneration;
}

bool FModuleElementLedger::IsLoadNotificationPending() const
{
	UE::TReadScopeLock ScopeLock(Lock);
	return bLoadNotificationPending;
}

void FModuleElementLedger::QueueLoadNotification()
{
	bool bBecamePending = false;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		if (bRetired || LoadParticipants.IsEmpty())
		{
			return;
		}
		bBecamePending = (bLoadNotificationPending == false);
		bLoadNotificationPending = true;
	}

	if (bBecamePending == false)
	{
		return;
	}

	if (IsInGameThread())
	{
		BindLoadNotificationToBeginFrame();
	}
	else if (Mode == EMode::Live)
	{
		// the multicast delegate has no synchronization of its own; the identity check is the same as Initialize's deferred task
		AsyncTask(ENamedThreads::GameThread, [Self = this]()
		{
			UE::TScopeLock ScopeLock(Private::GLedgerCS);
			if (Private::GLedger.Get() == Self)
			{
				Self->BindLoadNotificationToBeginFrame();
			}
		});
	}
	else
	{
		testableEnsureMsgf(false, "A detached module-element ledger recorded a late registration off the game thread;"
			" its notification stays pending until NotifyLoadParticipants is called directly.");
	}
}

void FModuleElementLedger::BindLoadNotificationToBeginFrame()
{
	check(IsInGameThread());
	// a direct NotifyLoadParticipants call can consume the record before a deferred bind lands
	if (OnBeginFrameHandle.IsValid() == false && IsLoadNotificationPending())
	{
		OnBeginFrameHandle = FCoreDelegates::OnBeginFrame.AddRaw(this, &FModuleElementLedger::NotifyLoadParticipants);
	}
}

void FModuleElementLedger::NotifyLoadParticipants()
{
	if (!testableEnsureMsgf(IsInGameThread(), "Load participants have to be notified on the game thread. Keeping the notification pending."))
	{
		return;
	}

	// removing a binding from inside its own broadcast is supported; a participant queueing another notification binds afresh for the next frame
	if (OnBeginFrameHandle.IsValid())
	{
		FCoreDelegates::OnBeginFrame.Remove(OnBeginFrameHandle);
		OnBeginFrameHandle.Reset();
	}

	// held across the callbacks so an unregistering owner cannot destroy itself under its running callback; the copies die inside this scope too
	UE::TScopeLock CallbackScopeLock(CallbackCS);

	TArray<FLoadParticipant> Snapshot;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		if (bLoadNotificationPending == false)
		{
			return;
		}
		bLoadNotificationPending = false;
		Snapshot = LoadParticipants;
	}

	for (const FLoadParticipant& Participant : Snapshot)
	{
		{
			// a callback earlier in this walk may have unregistered a later participant
			UE::TReadScopeLock ScopeLock(Lock);
			const bool bStillRegistered = LoadParticipants.ContainsByPredicate([Id = Participant.Id](const FLoadParticipant& Registered)
				{
					return Registered.Id == Id;
				});
			if (bStillRegistered == false)
			{
				continue;
			}
		}
		Participant.Callback();
	}
}

#if WITH_RELOAD
void FModuleElementLedger::OnReloadComplete(const EReloadCompleteReason /*Reason*/)
{
	// reinstancing flags the replaced classes CLASS_NewerVersionExists only now, so the participants get another look next frame
	QueueLoadNotification();
}
#endif // WITH_RELOAD

//----------------------------------------------------------------------//
// FModuleElementLedger - unload flow
//----------------------------------------------------------------------//
void FModuleElementLedger::FlushDeferredSweep()
{
	// The nothing-deferred early-out, which is this function's outcome at essentially every phase boundary it is
	// called from, deliberately precedes both the lock and the thread gate: an off-game-thread phase driver must
	// not pay an ensure per phase for a latch that is empty anyway.
	if (bSweepDeferred.load(std::memory_order_relaxed) == false)
	{
		return;
	}

	// The replay runs the same game-thread-only sweep; consuming the latch off-thread would lose the event when
	// the sweep body then refuses to run.
	if (!testableEnsureMsgf(IsInGameThread(), "FlushDeferredSweep has to run on the game thread. Keeping the sweep deferred."))
	{
		return;
	}

	TSet<FName> PackageNames;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		if (bSweepDeferred == false)
		{
			return;
		}
		if (bSweepInProgress)
		{
			// a flush reached from inside a sweep callback would replay into the re-entrancy guard and lose the
			// event; leave it latched for the boundary that follows the running sweep
			return;
		}
		// taken by value and cleared up front: the replay can be vetoed again, re-latching whatever stays deferred
		PackageNames = MoveTemp(DeferredSweepPackageNames);
		DeferredSweepPackageNames.Reset();
		PackageNamesBeingFlushed = PackageNames;
		bSweepDeferred = false;
		if (Mode == EMode::Live)
		{
			Private::GAnySweepDeferred = false;
		}
	}

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
	if (DebugFlushDeferredSweepPreResolveHook)
	{
		DebugFlushDeferredSweepPreResolveHook();
	}
#endif

	// The latched names resolve back to their packages until a garbage collection destroys them; the pre-GC flush
	// catches an event no boundary flushed. A name that no longer resolves means every flush point missed and
	// there is nothing left to sweep for it.
	TArray<UPackage*> Packages;
	TArray<FName> UnresolvedPackageNames;
	Packages.Reserve(PackageNames.Num());
	for (const FName PackageName : PackageNames)
	{
		if (UPackage* Package = FindPackage(nullptr, *PackageName.ToString()))
		{
			Packages.Add(Package);
		}
		else
		{
			UE_LOGF(LogMass, Warning, "%s: the deferred unload of package %ls was flushed after the package was destroyed; its sweep is lost."
				, __FUNCTION__, *PackageName.ToString());
			UnresolvedPackageNames.Add(PackageName);
		}
	}

	// A lost sweep must not also leak its bookkeeping: without the removal the destroyed package's record lives
	// forever as dead weak pointers that keep IsPackageMassRelevant answering true, and a tracked base class it
	// defined stays a permanent dead filter entry every later package enumeration pays for.
	if (UnresolvedPackageNames.Num() > 0)
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		for (const FName PackageName : UnresolvedPackageNames)
		{
			PackageRecords.Remove(PackageName);
		}
		const int32 NumRemovedBaseClasses = TrackedBaseClasses.RemoveAll([](const TWeakObjectPtr<const UClass>& WeakBaseClass)
		{
			return WeakBaseClass.Get() == nullptr;
		});
		if (NumRemovedBaseClasses > 0)
		{
			++TrackedBaseClassesVersion;
		}
	}

	{
		// a re-registration since the latch was taken invalidated its package through PackageNamesBeingFlushed;
		// replaying it would sweep the rebuilt record's live types
		UE::TWriteScopeLock ScopeLock(Lock);
		Packages.RemoveAll([this](const UPackage* Package)
		{
			return PackageNamesBeingFlushed.Contains(Package->GetFName()) == false;
		});
		PackageNamesBeingFlushed.Reset();
	}

	if (Packages.Num() > 0)
	{
		RunUnloadSweep(Packages, /*bIsReplay*/true);
	}
}

void FModuleElementLedger::OnModulePackagesUnloaded(TConstArrayView<UPackage*> Packages)
{
	RunUnloadSweep(Packages, /*bIsReplay*/false);
}

void FModuleElementLedger::RunUnloadSweep(TConstArrayView<UPackage*> Packages, const bool bIsReplay)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FModuleElementLedger::OnModulePackagesUnloaded);

	// Everything below runs synchronously while the dying types are still fully valid, on the thread the unload
	// was broadcast on - which has to be the game thread, since the participants' sweep bodies mutate
	// registration state with no synchronization of its own.
	// Assumed invariant: module unload never runs inside an open AutoRTFM transaction. The sweep is not
	// transactionally safe; if that assumption ever breaks, this safe point must assert
	// !AutoRTFM::IsTransactional().
	if (!testableEnsureMsgf(IsInGameThread(), "Module-unload sweeps have to run on the game thread. Skipping the sweep."))
	{
		// The participants cannot run, but the ledger's own bookkeeping is any-thread-safe and the packages die
		// when this broadcast returns - drop their records rather than keep dead weak pointers. Tracked base
		// classes need a name-keyed prune: their classes are still alive at bail time, invisible to the
		// null-prune the other exits use.
		TSet<FName> UnloadingPackageNames;
		for (const UPackage* Package : Packages)
		{
			if (Package)
			{
				UnloadingPackageNames.Add(Package->GetFName());
			}
		}

		UE::TWriteScopeLock ScopeLock(Lock);
		for (const FName PackageName : UnloadingPackageNames)
		{
			PackageRecords.Remove(PackageName);
		}
		const int32 NumRemovedBaseClasses = TrackedBaseClasses.RemoveAll([&UnloadingPackageNames](const TWeakObjectPtr<const UClass>& WeakBaseClass)
		{
			const UClass* BaseClass = WeakBaseClass.Get();
			return BaseClass == nullptr || UnloadingPackageNames.Contains(BaseClass->GetPackage()->GetFName());
		});
		if (NumRemovedBaseClasses > 0)
		{
			++TrackedBaseClassesVersion;
		}
		return;
	}

	// Derived from the raw argument rather than the context: the ledger tears itself down on every path out of
	// this function, the skip paths included. Below the game-thread gate because unsubscribing touches the same
	// non-thread-safe delegates the sweep does.
	bool bSelfUnloading = false;
	// Only the invocation that actually publishes the sweep may honour a teardown deferred by a nested broadcast.
	// bDeferredSelfTeardown is read below without Lock, which is safe for the same reason the stage loop is: sweeps
	// cannot overlap and only run on the game thread, so the nested broadcast that set it ran on this thread.
	bool bOwnsSweep = false;
	{
		const FName SelfPackageName = FPackageName::GetModuleScriptPackageName(FName(TEXT(UE_MODULE_NAME)));
		for (const UPackage* Package : Packages)
		{
			bSelfUnloading |= (Package && Package->GetFName() == SelfPackageName);
		}
	}
	// The ledger's own module going away means this code is about to be unmapped and nothing else is positioned to
	// unsubscribe it. Runs once the sweep is fully done, with no lock held; retirement keeps the allocation, so
	// references held elsewhere stay valid even here.
	ON_SCOPE_EXIT
	{
		if (bSelfUnloading || (bOwnsSweep && bDeferredSelfTeardown))
		{
			// the member call, not the static: the static resolves the process-wide instance, and this sweep may be
			// running on a detached one. The sweep is fully done here, so the static's mid-sweep refusal is moot.
			UE_LOGF(LogMass, Log, "%s: MassCore is being unloaded; retiring the module-element ledger.", __FUNCTION__);
			Retire();
		}
	};

	FModuleUnloadContext Context;
	Context.Packages = Packages;
	// allocated on demand below: the classification early-outs (nested deferral, Mass-free skip) serve no one
	TSharedPtr<FModuleUnloadManifest> Manifest;

	{
		// One write-locked section for the whole decision: classify, build the context, and publish the sweep. A
		// read lock would not do - bSweepInProgress is what stops concurrent registration from reallocating
		// Participants, and setting it outside the lock would leave a writer midway through doing exactly that.
		UE::TWriteScopeLock ScopeLock(Lock);

		if (!testableEnsureMsgf(bSweepInProgress == false, "Re-entrant module-unload broadcast detected. Deferring the nested event."))
		{
			// The nested event cannot run now (the stage loop is mid-flight on the outer one) and must not be
			// dropped (its packages' types die when the broadcast returns); latch it into the deferral like a
			// SafePoint veto does, with the pre-GC flush as the backstop.
			for (const UPackage* Package : Packages)
			{
				if (Package)
				{
					DeferredSweepPackageNames.Add(Package->GetFName());
				}
			}
			bSweepDeferred = true;
			if (Mode == EMode::Live)
			{
				Private::GAnySweepDeferred = true;
			}
			// Retiring the ledger here would clear the state under the sweep that is still running, but discarding
			// the signal would leave it bound to CoreUObject after its code is unmapped. Hand it to the outer sweep.
			bDeferredSelfTeardown |= bSelfUnloading;
			bSelfUnloading = false;
			return;
		}

		// Decide between skipping and sweeping. Skip only when every unloaded package is known to the ledger and
		// none of them is Mass-relevant. An unknown package means its registration was missed (a provenance hole
		// to fix); in that case run the full sweep so participants can still match against the raw package list.
		FString UnseenPackageNames;
		bool bAnyRelevant = false;
		for (const UPackage* Package : Packages)
		{
			if (Package == nullptr)
			{
				continue;
			}

			const FName PackageName = Package->GetFName();
			if (SeenPackages.Contains(PackageName) == false)
			{
				if (UnseenPackageNames.IsEmpty() == false)
				{
					UnseenPackageNames += TEXT(", ");
				}
				UnseenPackageNames += PackageName.ToString();
			}
			else
			{
				const FPackageRecord* Record = PackageRecords.Find(PackageName);
				bAnyRelevant |= (Record && Record->IsEmpty() == false);
			}
		}

		const bool bAnyUnseen = UnseenPackageNames.IsEmpty() == false;
		testableEnsureMsgf(bAnyUnseen == false
			, "Module unload broadcast contains packages the ledger never observed registering (%ls). "
			  "Falling back to a full sweep against the raw package list.", *UnseenPackageNames);

		if (bAnyUnseen == false && bAnyRelevant == false)
		{
			// The skip must still drop the bookkeeping the completed-sweep tail would have dropped: the packages
			// are going away regardless, and an empty-but-present record kept here would report the package as
			// seen-with-record forever, backed by nothing.
			for (const UPackage* Package : Packages)
			{
				if (Package)
				{
					PackageRecords.Remove(Package->GetFName());
				}
			}
			return;
		}

		Manifest = MakeShared<FModuleUnloadManifest>();
		bool bAnyRecordEntryLost = false;
		for (const UPackage* Package : Packages)
		{
			if (Package == nullptr)
			{
				continue;
			}
			Context.UnloadedPackageNames.Add(Package->GetFName());
			Manifest->UnloadedPackageNames.Add(Package->GetFName());

			const FPackageRecord* Record = PackageRecords.Find(Package->GetFName());
			if (Record == nullptr)
			{
				continue;
			}

			for (const TWeakObjectPtr<const UClass>& WeakClass : Record->ProcessorClasses)
			{
				if (const UClass* Class = WeakClass.Get())
				{
					Context.AffectedProcessorClasses.Add(Class);
					Manifest->DeadProcessorClasses.Add(TObjectKey<const UClass>(Class));
				}
				else
				{
					bAnyRecordEntryLost = true;
				}
			}
			for (const TWeakObjectPtr<const UScriptStruct>& WeakStruct : Record->ElementStructs)
			{
				if (const UScriptStruct* Struct = WeakStruct.Get())
				{
					Context.AffectedElementStructs.Add(Struct);
					Manifest->DeadElementStructs.Add(TObjectKey<const UScriptStruct>(Struct));
				}
				else
				{
					bAnyRecordEntryLost = true;
				}
			}
			for (const TWeakObjectPtr<const UScriptStruct>& WeakStruct : Record->SystemStructs)
			{
				if (const UScriptStruct* Struct = WeakStruct.Get())
				{
					Context.AffectedSystemStructs.Add(Struct);
					Manifest->DeadSystemStructs.Add(TObjectKey<const UScriptStruct>(Struct));
				}
				else
				{
					bAnyRecordEntryLost = true;
				}
			}
			for (const TWeakObjectPtr<const UClass>& WeakClass : Record->ExtensionClasses)
			{
				if (const UClass* Class = WeakClass.Get())
				{
					Context.AffectedExtensionClasses.Add(Class);
					Manifest->DeadExtensionClasses.Add(TObjectKey<const UClass>(Class));
				}
				else
				{
					bAnyRecordEntryLost = true;
				}
			}
		}
		// Contract on FModuleUnloadContext::bAffectedSetsComplete. bAnyUnseen is the seen test - a seen package
		// WITHOUT a record registered no Mass types (ProcessScriptPackage stores a record for any package with
		// Mass content), so it contributes nothing the sets could miss; bAnyRecordEntryLost is the resolution test.
		Context.bAffectedSetsComplete = (bAnyUnseen == false) && (bAnyRecordEntryLost == false);
		Manifest->bAffectedSetsComplete = Context.bAffectedSetsComplete;
		Manifest->EventSerial = NextEventSerial++;
		Context.Manifest = Manifest;

		bSweepInProgress = true;
		ActiveUnloadContext = &Context;
		bDeferredSelfTeardown = false;
		bOwnsSweep = true;
	}

	// The manifest pass: served after the context is published and before the stage loop, so no SafePoint veto
	// can starve it, and served on deferred replays too - a nested broadcast latches into the deferral before
	// this pass ever runs, making the replay its only delivery. Re-serving a SafePoint-deferred event is harmless
	// by the idempotence contract. Array stability and the unregistration skip follow the stage loop's argument
	// below; the parked-flag writes are game-thread-confined like the sweep itself.
	{
		const TSharedRef<const FModuleUnloadManifest> ManifestRef = Manifest.ToSharedRef();
		for (int32 ParticipantIndex = 0; ParticipantIndex < Participants.Num(); ++ParticipantIndex)
		{
			FParticipant& Participant = Participants[ParticipantIndex];
			// hoisted above CallbackCS: the protocol binding is immutable after registration and the array is
			// stable while bSweepInProgress
			if (!Participant.ManifestCallback)
			{
				continue;
			}

			UE::TScopeLock CallbackScopeLock(CallbackCS);
			{
				UE::TReadScopeLock ScopeLock(Lock);
				if (ParticipantsUnregisteredDuringSweep.Contains(Participant.Id))
				{
					continue;
				}
			}
			if (Participant.ManifestCallback(Context, ManifestRef) == EModuleUnloadDisposition::Parked)
			{
				Participant.bHasParkedWork = true;
				Participant.ParkedEventSerial = Manifest->EventSerial;
			}
		}
	}

	// Global barrier semantics: every participant runs stage N before any participant runs stage N+1. Within a
	// stage the order is unspecified by contract. Lock is deliberately not held across a callback, since a
	// participant is free to register or unregister from inside one; Participants is therefore indexed rather than
	// ranged over, and mid-sweep additions and removals are parked until the stage loop finishes.
	// Num() and the element reference below are read without Lock. What makes that safe is bSweepInProgress, set in
	// the same critical section that published this sweep: while it is set, every concurrent registration is diverted
	// to PendingParticipants and every unregistration only records an id, so this array cannot be reallocated.
	for (uint8 StageIndex = 0; StageIndex < static_cast<uint8>(EModuleUnloadStage::MAX); ++StageIndex)
	{
		const EModuleUnloadStage Stage = static_cast<EModuleUnloadStage>(StageIndex);
		// backs RequestSweepDeferral's wrong-stage ensure; game-thread-confined like the rest of the context
		Context.CurrentStage = Stage;
		for (int32 ParticipantIndex = 0; ParticipantIndex < Participants.Num(); ++ParticipantIndex)
		{
			const FParticipant& Participant = Participants[ParticipantIndex];
			if (!Participant.Callback)
			{
				// manifest participants were served before the stage loop
				continue;
			}

			// held across the callback so a concurrent unregistration blocks until it returns
			UE::TScopeLock CallbackScopeLock(CallbackCS);
			{
				UE::TReadScopeLock ScopeLock(Lock);
				if (ParticipantsUnregisteredDuringSweep.Contains(Participant.Id))
				{
					continue;
				}
			}
#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
			// A watchdog for the "a participant callback must not block waiting on another thread" contract. It can
			// only see duration, not blocking, so it is a heuristic - but a callback holding CallbackCS this long is
			// stalling every concurrent unregistration whether it is blocking or merely slow.
			const double DebugCallbackStartSeconds = FPlatformTime::Seconds();
#endif
			Participant.Callback(Stage, Context);
#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
			const double DebugCallbackDurationSeconds = FPlatformTime::Seconds() - DebugCallbackStartSeconds;
			if (DebugCallbackDurationSeconds > 0.05)
			{
				UE_LOGF(LogMass, Warning, "%s: participant %ls took %.0f ms in stage %d, over the 50 ms budget;"
					" callbacks hold the unregistration lock and must not block or stall."
					, __FUNCTION__, *Participant.DebugName.ToString(), DebugCallbackDurationSeconds * 1000.0, StageIndex);
			}
#endif
		}

		// A SafePoint veto defers the WHOLE event: no participant runs any further stage now, and the replay
		// re-runs every stage in order for every participant - per-participant deferral would break the stage
		// barrier.
		if (Stage == EModuleUnloadStage::SafePoint && Context.bSweepDeferralRequested)
		{
			UE::TWriteScopeLock DeferralScopeLock(Lock);

			for (const FName PackageName : Context.UnloadedPackageNames)
			{
				DeferredSweepPackageNames.Add(PackageName);
			}
			bSweepDeferred = true;
			if (Mode == EMode::Live)
			{
				Private::GAnySweepDeferred = true;
			}

			// Unwind the publication the way the completed-sweep tail does, but leave every destructive part of
			// that tail - the record drop, the tracked-base-class prune - to the replay, which re-derives the
			// whole event from the latched names.
			bSweepInProgress = false;
			ActiveUnloadContext = nullptr;
			if (ParticipantsUnregisteredDuringSweep.Num() > 0)
			{
				Participants.RemoveAll([this](const FParticipant& Participant)
				{
					const bool bRemove = ParticipantsUnregisteredDuringSweep.Contains(Participant.Id);
					if (bRemove && Participant.bHasParkedWork)
					{
						// parked during this very sweep, then unregistered before any deadline could reach it
						UE_LOGF(LogMass, Warning, "%s: participant %ls was unregistered during the sweep with parked work from event %llu; that work is lost."
							, __FUNCTION__, *Participant.DebugName.ToString(), Participant.ParkedEventSerial);
					}
					return bRemove;
				});
				ParticipantsUnregisteredDuringSweep.Reset();
			}
			Participants.Append(MoveTemp(PendingParticipants));

			UE_LOGF(LogMass, Log, "%s: a SafePoint participant deferred the unload sweep.", __FUNCTION__);
			// The scope-exit self-teardown still runs on this return, and rightly wins over the deferral: a ledger
			// retiring because MassCore itself is unloading cannot replay into code about to be unmapped, and by
			// then every dependent module's participants are already gone.
			return;
		}
	}

	{
		UE::TWriteScopeLock ScopeLock(Lock);

		bSweepInProgress = false;
		ActiveUnloadContext = nullptr;

		if (ParticipantsUnregisteredDuringSweep.Num() > 0)
		{
			Participants.RemoveAll([this](const FParticipant& Participant)
			{
				const bool bRemove = ParticipantsUnregisteredDuringSweep.Contains(Participant.Id);
				if (bRemove && Participant.bHasParkedWork)
				{
					// parked during this very sweep, then unregistered before any deadline could reach it
					UE_LOGF(LogMass, Warning, "%s: participant %ls was unregistered during the sweep with parked work from event %llu; that work is lost."
						, __FUNCTION__, *Participant.DebugName.ToString(), Participant.ParkedEventSerial);
				}
				return bRemove;
			});
			ParticipantsUnregisteredDuringSweep.Reset();
		}
		Participants.Append(MoveTemp(PendingParticipants));

		// Drop the records for the packages that are going away, so a later reload starts from a clean one. Names
		// already in the seen set stay there; a package that was never seen stays unseen, so a repeat broadcast for
		// it trips the provenance-hole diagnostic again.
		for (const UPackage* Package : Packages)
		{
			if (Package)
			{
				PackageRecords.Remove(Package->GetFName());
			}
		}

		// A tracked base class defined by an unloading package would otherwise linger as a dead weak pointer that
		// every later package enumeration pays for, and accumulate one entry per unload/reload cycle.
		const int32 NumRemovedBaseClasses = TrackedBaseClasses.RemoveAll([&Context](const TWeakObjectPtr<const UClass>& WeakBaseClass)
		{
			const UClass* BaseClass = WeakBaseClass.Get();
			return BaseClass == nullptr || Context.IsUnloading(BaseClass->GetPackage()->GetFName());
		});
		if (NumRemovedBaseClasses > 0)
		{
			++TrackedBaseClassesVersion;
		}
	}
}

void FModuleElementLedger::BroadcastParkedWorkDeadline(const EModuleUnloadDeadline Reason)
{
	// same requirement as the sweeps: the deadline callbacks apply parked registration scrubs, which mutate
	// game-thread-owned state, and the parked flags themselves are written by the manifest pass without Lock
	if (!testableEnsureMsgf(IsInGameThread(), "The parked-work deadline has to be broadcast on the game thread. Skipping it."))
	{
		return;
	}

	// Correctness, not telemetry: parked work holding GC-visible references has a hard deadline at the next
	// collection, and work parked at retirement dies with the registrations. Snapshotted because no sweep is
	// publishing array stability here - a concurrent registration could reallocate Participants under a range-for.
	struct FDeadlineEntry
	{
		uint64 Id = 0;
		FName DebugName;
		uint64 ParkedEventSerial = 0;
		FManifestUnloadDeadlineFunction Callback;
	};
	TArray<FDeadlineEntry> ParkedEntries;
	{
		UE::TWriteScopeLock ScopeLock(Lock);
		for (FParticipant& Participant : Participants)
		{
			// a participant unregistered mid-sweep stays stored until the sweep tail compacts; its unregistration
			// already declared the parked work lost, so the deadline must not deliver it
			if (Participant.bHasParkedWork && ParticipantsUnregisteredDuringSweep.Contains(Participant.Id) == false)
			{
				ParkedEntries.Add(FDeadlineEntry{ Participant.Id, Participant.DebugName, Participant.ParkedEventSerial, Participant.DeadlineCallback });
				Participant.bHasParkedWork = false;
			}
		}
	}

	for (const FDeadlineEntry& Entry : ParkedEntries)
	{
		// Held across the callback like the sweep does, so a concurrent unregistration blocks until it returns.
		// Storage in Participants or PendingParticipants proves liveness only outside a sweep - mid-sweep an
		// unregistered entry stays stored until the tail compacts, so the re-check also tests
		// ParticipantsUnregisteredDuringSweep.
		UE::TScopeLock CallbackScopeLock(CallbackCS);
		{
			UE::TReadScopeLock ScopeLock(Lock);
			const auto MatchesId = [Id = Entry.Id](const FParticipant& Participant)
			{
				return Participant.Id == Id;
			};
			if ((Participants.ContainsByPredicate(MatchesId) == false && PendingParticipants.ContainsByPredicate(MatchesId) == false)
				|| ParticipantsUnregisteredDuringSweep.Contains(Entry.Id))
			{
				// legitimately gone (unregistered between snapshot and delivery) or wiped by a nested retirement
				// from an earlier entry's callback - either way the parked work is not applied through this
				// delivery, so leave a trace rather than nothing
				UE_LOGF(LogMass, Log, "%s: participant %ls left before its parked-work deadline (%ls) for event %llu could be delivered."
					, __FUNCTION__, *Entry.DebugName.ToString()
					, Reason == EModuleUnloadDeadline::PreGarbageCollect ? TEXT("PreGarbageCollect") : TEXT("LedgerRetiring")
					, Entry.ParkedEventSerial);
				continue;
			}
		}
		UE_LOGF(LogMass, Log, "%s: participant %ls hit the parked-work deadline (%ls) for event %llu."
			, __FUNCTION__, *Entry.DebugName.ToString()
			, Reason == EModuleUnloadDeadline::PreGarbageCollect ? TEXT("PreGarbageCollect") : TEXT("LedgerRetiring")
			, Entry.ParkedEventSerial);
		Entry.Callback(Reason);
	}
}

void FModuleElementLedger::OnPreGarbageCollect()
{
	FlushDeferredSweep();
	BroadcastParkedWorkDeadline(EModuleUnloadDeadline::PreGarbageCollect);
}

void FModuleElementLedger::NotifyParkedWorkApplied(const FModuleUnloadParticipantHandle& Handle)
{
	if (Handle.IsValid() == false)
	{
		return;
	}
	if (!testableEnsureMsgf(IsInGameThread(), "NotifyParkedWorkApplied has to run on the game thread - the parked flags"
		" are game-thread-confined and the manifest pass writes them without Lock. Leaving the work parked for the deadline."))
	{
		return;
	}
	UE::TWriteScopeLock ScopeLock(Lock);
	for (FParticipant& Participant : Participants)
	{
		if (Participant.Id == Handle.Id)
		{
			Participant.bHasParkedWork = false;
			return;
		}
	}
}

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
FScopedLedgerSwap::FScopedLedgerSwap()
{
	UE::TScopeLock ScopeLock(Private::GLedgerCS);
	StashedLedger = MoveTemp(Private::GLedger);
	// The deferral mirror travels with the instance: cleared here so a swap-created Live instance plays against
	// its own mirror, re-derived at restore from the stashed instance's actual latch (its pre-GC subscription
	// stays bound, so a collection during the swap can drain it).
	Private::GAnySweepDeferred = false;
}

FScopedLedgerSwap::~FScopedLedgerSwap()
{
	UE::TScopeLock ScopeLock(Private::GLedgerCS);
	// destroying a swap-created Live instance is safe here: its destructor unbinds the delegates it subscribed,
	// and no reference to it can outlive the scope that owned the swap
	Private::GLedger.Reset();
	Private::GLedger = MoveTemp(StashedLedger);
	Private::GAnySweepDeferred = Private::GLedger.IsValid() && Private::GLedger->bSweepDeferred.load(std::memory_order_relaxed);
	// a load-notification bind task that landed during the swap skipped the stashed instance, which stays pending until bound
	if (Private::GLedger.IsValid() && IsInGameThread())
	{
		Private::GLedger->BindLoadNotificationToBeginFrame();
	}
}
#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

//----------------------------------------------------------------------//
// UE::Mass::ModuleElementLedger - the public surface
//----------------------------------------------------------------------//
namespace ModuleElementLedger
{

FModuleUnloadParticipantHandle RegisterUnloadParticipant(FModuleUnloadParticipantFunction&& Callback, const FName DebugName)
{
	// Lock order across the whole file is the total order CallbackCS -> GLedgerCS -> UObject hash locks -> Lock.
	// The hash locks enter through Get(): the backfill's package enumeration takes them under GLedgerCS and
	// releases them before Lock is acquired. Get() resolves the instance under GLedgerCS and releases it before
	// the instance call takes CallbackCS or Lock; a sweep callback calling back into this API takes GLedgerCS
	// under CallbackCS, which the order permits. Releasing GLedgerCS before the instance call is safe because the
	// instance is never freed.
	return FModuleElementLedger::Get().RegisterUnloadParticipant(MoveTemp(Callback), DebugName);
}

void UnregisterUnloadParticipant(FModuleUnloadParticipantHandle& Handle)
{
	if (FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		Ledger->UnregisterUnloadParticipant(Handle);
	}
	// covers the no-ledger path; a handle left looking valid would make a later registration skip itself
	Handle.Reset();
}

FModuleUnloadParticipantHandle RegisterManifestUnloadParticipant(FManifestUnloadParticipantFunction&& Callback
	, FManifestUnloadDeadlineFunction&& DeadlineCallback, const FName DebugName)
{
	// same route and lock-order argument as RegisterUnloadParticipant above
	return FModuleElementLedger::Get().RegisterManifestUnloadParticipant(MoveTemp(Callback), MoveTemp(DeadlineCallback), DebugName);
}

void NotifyParkedWorkApplied(const FModuleUnloadParticipantHandle& Handle)
{
	if (FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		Ledger->NotifyParkedWorkApplied(Handle);
	}
}

bool IsParticipantRegistrationCurrent(const FModuleUnloadParticipantHandle& Handle)
{
	if (const FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		return Ledger->IsParticipantRegistrationCurrent(Handle);
	}
	// no ledger means no registrations at all; reporting stale lets the holder's re-registration path recreate it
	return false;
}

FModuleLoadParticipantHandle RegisterLoadParticipant(FModuleLoadParticipantFunction&& Callback, const FName DebugName)
{
	// same route and lock-order argument as RegisterUnloadParticipant above
	return FModuleElementLedger::Get().RegisterLoadParticipant(MoveTemp(Callback), DebugName);
}

void UnregisterLoadParticipant(FModuleLoadParticipantHandle& Handle)
{
	if (FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		Ledger->UnregisterLoadParticipant(Handle);
	}
	Handle.Reset();
}

bool IsLoadParticipantRegistrationCurrent(const FModuleLoadParticipantHandle& Handle)
{
	const FModuleElementLedger* Ledger = FModuleElementLedger::TryGet();
	return Ledger && Ledger->IsLoadParticipantRegistrationCurrent(Handle);
}

bool IsRetiredAtExit()
{
	return FModuleElementLedger::IsRetiredAtExit();
}

void RegisterTrackedBaseClass(TNotNull<const UClass*> BaseClass)
{
	FModuleElementLedger::Get().RegisterTrackedBaseClass(BaseClass);
}

FCallableProvenanceHandle RegisterCallableProvenance(const FName ProvenancePackageName)
{
	return FModuleElementLedger::Get().RegisterCallableProvenance(ProvenancePackageName);
}

void UnregisterCallableProvenance(FCallableProvenanceHandle& Handle)
{
	if (FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		Ledger->UnregisterCallableProvenance(Handle);
	}
	Handle.Reset();
}

bool HasSeenPackage(const FName PackageName)
{
	// deliberately passive: a query is not a reason to create or revive the ledger, and an absent or retired
	// ledger has seen nothing
	const FModuleElementLedger* Ledger = FModuleElementLedger::TryGet();
	return Ledger && Ledger->HasSeenPackage(PackageName);
}

bool IsPackageMassRelevant(const FName PackageName)
{
	const FModuleElementLedger* Ledger = FModuleElementLedger::TryGet();
	return Ledger && Ledger->IsPackageMassRelevant(PackageName);
}

void FlushDeferredSweep()
{
	// answers the ubiquitous nothing-deferred case without resolving the instance, since even TryGet's mutexed
	// pointer read is too much to pay per phase boundary and per garbage collection
	if (Private::GAnySweepDeferred.load(std::memory_order_relaxed) == false)
	{
		return;
	}
	// passive like the queries: no deferred sweep can exist in an absent or retired ledger
	if (FModuleElementLedger* Ledger = FModuleElementLedger::TryGet())
	{
		Ledger->FlushDeferredSweep();
	}
}

} // namespace ModuleElementLedger

FLatchedUnloadParticipant::~FLatchedUnloadParticipant()
{
	Unregister();
}

void FLatchedUnloadParticipant::Register(FModuleUnloadParticipantFunction&& Callback, const FName DebugName)
{
	UE::TScopeLock ScopeLock(LatchCS);
	// generation-checked, not just IsValid: a handle stranded by a ledger retire/revive cycle stops passing the
	// currency check, and the re-registration below is what brings the participant back after a revival
	if (ModuleElementLedger::IsParticipantRegistrationCurrent(Handle))
	{
		return;
	}
	if (FModuleElementLedger::IsRetiredAtExit())
	{
		return;
	}
	Handle = ModuleElementLedger::RegisterUnloadParticipant(MoveTemp(Callback), DebugName);
}

void FLatchedUnloadParticipant::Unregister()
{
	UE::TScopeLock ScopeLock(LatchCS);
	ModuleElementLedger::UnregisterUnloadParticipant(Handle);
}

namespace Private
{

void QuarantineUnloadingTrackerTypes(FStructTracker& Tracker, const FModuleUnloadContext& Context, const TCHAR* TypeKindForLog)
{
	// Runtime-minted types live in the transient package, which never appears in an unload event, so they need no exclusion.
	// Names are collected in the predicate and logged after, keeping log I/O outside the tracker's write lock.
	// The predicate only sees available entries, so no line restates an earlier event's quarantine.
	TArray<FString, TInlineAllocator<8>> DeadMarkedNames;
	const bool bLogDeadMarks = UE_LOG_ACTIVE(LogMass, Log);
	const FStructTracker::FDeadMarkSweepCounts Counts = Tracker.MarkStructTypesDeadIf(
		[&Context, &DeadMarkedNames, bLogDeadMarks](const UStruct& Type)
		{
			if (!Context.IsUnloading(Type.GetPackage()->GetFName()))
			{
				return false;
			}
			if (bLogDeadMarks)
			{
				DeadMarkedNames.Add(Type.GetPathName());
			}
			return true;
		});
	UE_SUPPRESS(LogMass, Log,
		for (const FString& DeadMarkedName : DeadMarkedNames)
		{
			UE_LOGF(LogMass, Log, "ModuleUnload: dead-marked %ls type %ls", TypeKindForLog, *DeadMarkedName);
		});
	UE_SUPPRESS(LogMass, Warning,
		if (Counts.NumLostEntriesRetired > 0)
		{
			// Retirement makes these entries unavailable, so the report fires once per lost entry for the process, not
			// once per unload event.
			// The loss cannot be attributed to a package: the type is gone and recorded no path.
			UE_LOGF(LogMass, Warning, "ModuleUnload: retired %d %ls-tracker index(es) whose types were destroyed with "
				"nothing announcing it; the indices are unavailable from here on and do not revive."
				, Counts.NumLostEntriesRetired, TypeKindForLog);
		});
}

} // namespace Private

} // namespace UE::Mass
