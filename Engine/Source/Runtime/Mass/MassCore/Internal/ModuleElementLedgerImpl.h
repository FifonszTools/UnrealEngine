// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "Mass/ModuleElementLedger.h"
#include "ModuleLoadParticipants.h"
#include "Misc/NotNull.h"
#include "Misc/TransactionallySafeCriticalSection.h"
#include "Misc/TransactionallySafeRWLock.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include <atomic>

struct FStructTracker;

/**
 * The module-element ledger's non-public shared surface: test-and-diagnostics seams (a scoped swap of the
 * process-global instance, a deterministic injection point inside ProcessScriptPackage, and a callback-duration
 * watchdog - on in development configurations, compiled out of Shipping and Test), and the production sweep body
 * the per-tracker unload participants share.
 */
#ifndef UE_WITH_MASS_TYPE_LEDGER_DEBUG
#define UE_WITH_MASS_TYPE_LEDGER_DEBUG (!(UE_BUILD_SHIPPING || UE_BUILD_TEST))
#endif

namespace UE::Mass
{

/**
 * The ledger implementation behind the UE::Mass::ModuleElementLedger free functions - see the public header for
 * the concept and the contracts. This Internal header exists so tests and engine-internal code can construct
 * Detached instances and drive them directly. Only the free functions may own a Live instance (unenforced
 * convention; a second Live instance would double-drive every unload broadcast).
 */
class FModuleElementLedger
{
public:
	/**
	 * Live is the process-wide instance: subscribed to the CoreUObject registration/removal delegates and retired
	 * at OnPreExit. Detached instances subscribe to nothing - tests drive the delegate entry points directly.
	 * They share only the process-global id and generation counters and never touch the live singleton, its
	 * delegates, or its deferral mirror.
	 */
	enum class EMode : uint8
	{
		Live,
		Detached
	};

	MASSCORE_API explicit FModuleElementLedger(EMode InMode);
	FModuleElementLedger(const FModuleElementLedger&) = delete;
	FModuleElementLedger& operator=(const FModuleElementLedger&) = delete;

	using FUnloadParticipantFunction = FModuleUnloadParticipantFunction;
	/** Returns the ledger, creating it on first use and reviving it if it has been retired. */
	static MASSCORE_API FModuleElementLedger& Get();

	/** Returns the ledger if it exists, null otherwise. Never creates or revives. */
	static MASSCORE_API FModuleElementLedger* TryGet();

	/**
	 * Retires the ledger: unbinds its delegate subscriptions and clears its state, leaving the allocation in
	 * place so references resolved earlier can never dangle. Rejected while a sweep is in progress.
	 */
	static MASSCORE_API void RetireInstance();

	/**
	 * Retires the ledger for good. Hooked to FCoreDelegates::OnPreExit, the one teardown hook that fires in every
	 * host (MassCore is a link-time dependency with no IModuleInterface callback of its own). A revival after
	 * this point ensures.
	 */
	static MASSCORE_API void RetireAtExit();

	MASSCORE_API ~FModuleElementLedger();

	/** Registering while a sweep is in flight is allowed; the participant joins after that sweep completes. */
	MASSCORE_API FModuleUnloadParticipantHandle RegisterUnloadParticipant(FUnloadParticipantFunction&& Callback, FName DebugName);

	/** Contract in the public header, on ModuleElementLedger::RegisterManifestUnloadParticipant. */
	MASSCORE_API FModuleUnloadParticipantHandle RegisterManifestUnloadParticipant(FManifestUnloadParticipantFunction&& Callback
		, FManifestUnloadDeadlineFunction&& DeadlineCallback, FName DebugName);

	/**
	 * Invokes the deadline callback of every manifest participant recorded as holding parked work, then clears the
	 * records. Reached from the pre-garbage-collect subscription and from Retire(), both game-thread paths; public
	 * so detached-instance tests can drive the deadline directly.
	 */
	MASSCORE_API void BroadcastParkedWorkDeadline(EModuleUnloadDeadline Reason);

	/** Contract in the public header, on ModuleElementLedger::NotifyParkedWorkApplied. */
	MASSCORE_API void NotifyParkedWorkApplied(const FModuleUnloadParticipantHandle& Handle);

	/** @return whether the handle's registration belongs to this instance's current generation - see the free function's doc. */
	MASSCORE_API bool IsParticipantRegistrationCurrent(const FModuleUnloadParticipantHandle& Handle) const;

	/** Contract in the public header, on ModuleElementLedger::UnregisterUnloadParticipant. */
	MASSCORE_API void UnregisterUnloadParticipant(FModuleUnloadParticipantHandle& Handle);

	/** Contract in ModuleLoadParticipants.h, on ModuleElementLedger::RegisterLoadParticipant. */
	MASSCORE_API FModuleLoadParticipantHandle RegisterLoadParticipant(FModuleLoadParticipantFunction&& Callback, FName DebugName);

	/** Contract in ModuleLoadParticipants.h, on ModuleElementLedger::UnregisterLoadParticipant. */
	MASSCORE_API void UnregisterLoadParticipant(FModuleLoadParticipantHandle& Handle);

	/** Contract in ModuleLoadParticipants.h, on ModuleElementLedger::IsLoadParticipantRegistrationCurrent. */
	MASSCORE_API bool IsLoadParticipantRegistrationCurrent(const FModuleLoadParticipantHandle& Handle) const;

	/**
	 * The OnBeginFrame handler: unbinds itself, then notifies every load participant.
	 * Game thread only. Public so detached-instance tests can drive the notification without broadcasting the engine-wide delegate.
	 * A no-op when nothing is pending.
	 */
	MASSCORE_API void NotifyLoadParticipants();

	/** @return whether a load notification is pending, i.e. recorded and not yet delivered by NotifyLoadParticipants. */
	MASSCORE_API bool IsLoadNotificationPending() const;

	MASSCORE_API void RegisterTrackedBaseClass(TNotNull<const UClass*> BaseClass);

	MASSCORE_API FCallableProvenanceHandle RegisterCallableProvenance(FName ProvenancePackageName);
	MASSCORE_API void UnregisterCallableProvenance(FCallableProvenanceHandle& Handle);

	MASSCORE_API bool HasSeenPackage(FName PackageName) const;
	MASSCORE_API bool IsPackageMassRelevant(FName PackageName) const;

	/**
	 * Subscribes the delegates (Live mode only) and backfills the already-loaded packages. Runs from the
	 * constructor, on revival of a retired instance, and from the game-thread task an off-game-thread
	 * construction or revival schedules. A detached instance gets no task and must be constructed on the game
	 * thread (testable-ensured). A Live instance must be initialized under GLedgerCS, which guards
	 * bDeferredInitScheduled; detached instances have no such requirement.
	 */
	MASSCORE_API void Initialize();

	/**
	 * The teardown proper: unbinds the delegates (Live mode) and clears all state under the lock, keeping the
	 * allocation. Rejected with an ensure while a sweep is in progress.
	 */
	MASSCORE_API void Retire();

	MASSCORE_API bool IsRetired() const;

	/** Whether Retire() is in flight - see bRetiring. */
	MASSCORE_API bool IsRetiring() const;

	/** Whether the OnPreExit retirement has happened; the re-attempting registration latches stand down on it. */
	static MASSCORE_API bool IsRetiredAtExit();

	/** @return whether a sweep is between publishing itself and finishing its stage loop. */
	MASSCORE_API bool IsSweeping() const;

	/** The delegate entry points; public so a Detached instance can be driven directly. */
	MASSCORE_API void OnCompiledInUObjectsRegistered(FName ModuleName, ECompiledInUObjectsRegisteredStatus Status);
	MASSCORE_API void OnModulePackagesUnloaded(TConstArrayView<UPackage*> Packages);

	/** Instance body of ModuleElementLedger::FlushDeferredSweep; public for the same detached-testing reason. */
	MASSCORE_API void FlushDeferredSweep();

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
	/**
	 * Invoked by ProcessScriptPackage after its unlocked enumeration and before the locked store, i.e. exactly
	 * where a concurrent filter change would invalidate the snapshot. Lets a test trigger the bounded retry
	 * deterministically from the same thread. Must not be reset from inside its own invocation.
	 */
	TFunction<void()> DebugProcessScriptPackagePreStoreHook;

	/**
	 * Invoked by FlushDeferredSweep after it takes the latch and before it resolves the names, i.e. exactly
	 * where a concurrent re-registration must invalidate the pending replay through PackageNamesBeingFlushed.
	 * Same reset rule as the hook above.
	 */
	TFunction<void()> DebugFlushDeferredSweepPreResolveHook;

	/**
	 * Incremented when UnregisterUnloadParticipant found CallbackCS held and had to wait. Tests assert on the
	 * delta to prove the blocks-on-executing-callback contract, since wall-clock heuristics cannot tell blocked
	 * from descheduled. May undercount (probe-to-acquire race), never overcounts a recursive self-unregister.
	 */
	std::atomic<int32> DebugUnregisterContendedCount = 0;
#endif

private:
	/** One-time enumeration of script packages already registered before the ledger was created. */
	void BackfillLoadedPackages();

	/** (Re)builds the enumerated part of the given package's record. Explicit callable registrations are preserved. */
	void ProcessScriptPackage(const UPackage& Package);

	struct FPackageRecord
	{
		/** UMassProcessor subclasses defined by the package. */
		TArray<TWeakObjectPtr<const UClass>> ProcessorClasses;
		/** Subclasses of base classes registered via RegisterTrackedBaseClass, defined by the package. */
		TArray<TWeakObjectPtr<const UClass>> ExtensionClasses;
		/** Structs in the Mass element hierarchy defined by the package. */
		TArray<TWeakObjectPtr<const UScriptStruct>> ElementStructs;
		/**
		 * Structs in the FMassSystem hierarchy (subsystem wrappers) defined by the package. Kept apart from
		 * ElementStructs, which is surfaced as FModuleUnloadContext::AffectedElementStructs and must hold only
		 * Mass element types.
		 */
		TArray<TWeakObjectPtr<const UScriptStruct>> SystemStructs;
		/** Live explicit-provenance callable registrations attributed to the package. */
		TSet<uint64> CallableIds;

		bool IsEmpty() const
		{
			return ProcessorClasses.IsEmpty() && ExtensionClasses.IsEmpty() && ElementStructs.IsEmpty()
				&& SystemStructs.IsEmpty() && CallableIds.IsEmpty();
		}
	};

	struct FParticipant
	{
		uint64 Id = 0;
		FName DebugName;
		/** Exactly one of Callback and ManifestCallback is bound, deciding which protocol serves the participant. */
		FUnloadParticipantFunction Callback;
		FManifestUnloadParticipantFunction ManifestCallback;
		FManifestUnloadDeadlineFunction DeadlineCallback;
		/**
		 * Set when the manifest callback returns Parked, cleared by the deadline broadcast. Game-thread only,
		 * written outside Lock; the deadline broadcast snapshots it under Lock.
		 */
		bool bHasParkedWork = false;
		/** The event the parked work belongs to, for the deadline diagnostics. */
		uint64 ParkedEventSerial = 0;
	};

	const EMode Mode;

	FDelegateHandle OnObjectsRegisteredHandle;
	FDelegateHandle OnPackagesUnloadedHandle;
	FDelegateHandle OnPreExitHandle;
	FDelegateHandle OnPreGarbageCollectHandle;

	/**
	 * Held by the sweep and by NotifyLoadParticipants across every participant callback, and taken by UnregisterUnloadParticipant
	 * and UnregisterLoadParticipant ahead of Lock, so an unregistering thread waits out a callback that may be using its caller.
	 * Recursive, so a callback that unregisters something (including itself) does not deadlock against the walk that invoked it.
	 * One lock for all participants, unload and load alike, so a participant callback must not block waiting on another thread:
	 * that thread could be inside an unregistration for an unrelated participant, waiting on this.
	 */
	FTransactionallySafeCriticalSection CallbackCS;

	/** Guards every member declared below. Not recursive - see the sweep flow in OnModulePackagesUnloaded. */
	mutable FTransactionallySafeRWLock Lock;

	/**
	 * Whether a sweep is between building its context and finishing its stage loop. Guarded by Lock rather than
	 * atomic so that testing it and acting on the result is a single critical section: the sweep walks Participants
	 * with the lock released, which is only safe if no writer can be midway through reallocating it.
	 */
	bool bSweepInProgress = false;

	/**
	 * The sweep body behind OnModulePackagesUnloaded. bIsReplay marks FlushDeferredSweep's re-run of a deferred
	 * event: the staged participants get the full stage sequence again, and the manifest pass is served again
	 * too - a nested broadcast's replay is its only delivery, and application is idempotent by contract.
	 */
	void RunUnloadSweep(TConstArrayView<UPackage*> Packages, bool bIsReplay);

	/** Reached from the pre-garbage-collect delegate: the legacy latch flush, then the parked-work deadline. */
	void OnPreGarbageCollect();

	/** The shared tail of both registration overloads: id assignment, the retired gate, the pending diversion. */
	FModuleUnloadParticipantHandle AddParticipant(FParticipant&& Participant);

	struct FLoadParticipant
	{
		uint64 Id = 0;
		FName DebugName;
		FModuleLoadParticipantFunction Callback;
	};

	/**
	 * Records a late registration or a reload and, on the transition to pending, binds the begin-frame notification.
	 * Records nothing while no load participant exists. Any thread.
	 */
	void QueueLoadNotification();

	/** Binds NotifyLoadParticipants to FCoreDelegates::OnBeginFrame if a notification is still pending. Game thread only. */
	void BindLoadNotificationToBeginFrame();

#if WITH_RELOAD
	void OnReloadComplete(EReloadCompleteReason Reason);
#endif // WITH_RELOAD

	/** Bound only while a load notification is pending. Game-thread-confined, like the delegate it is bound to. */
	FDelegateHandle OnBeginFrameHandle;

#if WITH_RELOAD
	/** Live mode only; touched under GLedgerCS like the other subscription handles. */
	FDelegateHandle OnReloadCompleteHandle;
#endif // WITH_RELOAD

	/** Set by Retire(), cleared when Get() revives the instance. Guarded by Lock. */
	bool bRetired = false;

	/**
	 * Set for Retire()'s whole body, spanning the LedgerRetiring deadline broadcast that runs before GLedgerCS is
	 * taken. Get()'s revival branch refuses while it is set, so a deadline callback reaching a Get()-routed free
	 * function cannot revive the instance mid-retirement. Guarded by Lock.
	 */
	bool bRetiring = false;

	/**
	 * Set while a live off-game-thread construction or revival has its completion task queued, so further
	 * off-thread create-or-revive calls do not queue more. Guarded by GLedgerCS.
	 */
	bool bDeferredInitScheduled = false;

	/**
	 * Stamped into handles at registration; re-drawn from the process-global source by the constructor and by
	 * Retire(), so no two instances and no two retire/revive cycles share a generation. Guarded by Lock; the
	 * re-draw takes GLedgerCS, so Retire() draws ahead of taking Lock to keep the GLedgerCS -> Lock order.
	 */
	uint32 LedgerGeneration = 0;

	/** Source of FModuleUnloadManifest::EventSerial. Guarded by Lock. */
	uint64 NextEventSerial = 1;

	/**
	 * Set when a nested unload broadcast carried this module's own package; the running sweep honours it on exit.
	 * Game-thread-confined rather than Lock-guarded: only game-thread sweeps touch it, and sweeps cannot overlap.
	 */
	bool bDeferredSelfTeardown = false;

	/**
	 * The sweep in flight, or null; lets registration paths recognize a package that is itself being unloaded.
	 * Only valid while bSweepInProgress; the sweep owns the pointee for that whole window.
	 */
	const FModuleUnloadContext* ActiveUnloadContext = nullptr;

	/** Every script package name the ledger has observed registering. Superset of the keys of PackageRecords. */
	TSet<FName> SeenPackages;

	/** Provenance records for packages that define or own Mass-relevant types or callables. */
	TMap<FName, FPackageRecord> PackageRecords;

	/** Base classes beyond UMassProcessor whose subclasses count as Mass-relevant. */
	TArray<TWeakObjectPtr<const UClass>> TrackedBaseClasses;

	/**
	 * Bumped whenever TrackedBaseClasses changes; ProcessScriptPackage enumerates with the lock released and
	 * re-checks this before storing.
	 */
	uint32 TrackedBaseClassesVersion = 0;

	TArray<FParticipant> Participants;

	/**
	 * Participants that registered while a sweep was in flight. Merged into Participants once it completes, which
	 * is also what keeps Participants' storage stable for the duration of a sweep.
	 */
	TArray<FParticipant> PendingParticipants;

	/**
	 * Ids of participants unregistered while a sweep was in flight. The stage loop consults this instead of
	 * removing from Participants, keeping the storage it iterates stable; the sweep compacts once it completes.
	 */
	TSet<uint64> ParticipantsUnregisteredDuringSweep;

	/**
	 * Package names of unload events a SafePoint participant vetoed, accumulated until FlushDeferredSweep replays
	 * them - one unmount can cascade several broadcasts into the same unsafe window. Guarded by Lock.
	 */
	TSet<FName> DeferredSweepPackageNames;

	/**
	 * Atomic rather than Lock-guarded: FlushDeferredSweep runs at every phase boundary and every garbage
	 * collection, answering "nothing deferred" essentially always, and reads this relaxed as its early out.
	 * Writes happen under Lock, keeping the flag consistent with DeferredSweepPackageNames past the fast path.
	 */
	std::atomic<bool> bSweepDeferred = false;

	/**
	 * The names FlushDeferredSweep took out of the latch, held while it resolves and replays them with Lock
	 * released. A re-registration removes its name here the same way it removes a latched one, and the flush
	 * re-checks the set right before the replay - without this, a reload landing inside the flush body would
	 * replay against the rebuilt record. Guarded by Lock.
	 */
	TSet<FName> PackageNamesBeingFlushed;

	/** Notified by NotifyLoadParticipants. Never invoked under Lock: the notification invokes snapshots. Guarded by Lock. */
	TArray<FLoadParticipant> LoadParticipants;

	/** Set by QueueLoadNotification, cleared by NotifyLoadParticipants; the transition to set is what binds the begin frame. Guarded by Lock. */
	bool bLoadNotificationPending = false;

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
	// for the mirror re-derive in ~FScopedLedgerSwap, which needs the restored instance's actual latch
	friend struct FScopedLedgerSwap;
#endif
};

#if UE_WITH_MASS_TYPE_LEDGER_DEBUG
/**
 * Swaps the process-global ledger out for the duration of the scope, so a test can drive the create-or-revive
 * statics (Get, TryGet, RetireInstance) against a disposable instance. Constraints: construct and destroy on the
 * game thread, and no compiled-in registration or unload broadcast may occur while the swap is active (the
 * stashed live instance stays subscribed to the CoreUObject delegates).
 */
struct FScopedLedgerSwap
{
	MASSCORE_API FScopedLedgerSwap();
	MASSCORE_API ~FScopedLedgerSwap();
	FScopedLedgerSwap(const FScopedLedgerSwap&) = delete;
	FScopedLedgerSwap& operator=(const FScopedLedgerSwap&) = delete;

private:
	TUniquePtr<FModuleElementLedger> StashedLedger;
};
#endif // UE_WITH_MASS_TYPE_LEDGER_DEBUG

namespace Private
{
	/**
	 * Dead-marks every type in the given tracker whose defining package the context is unloading, quarantining its
	 * bitset index so a later type at the recycled address cannot inherit it and a reload of the module revives it.
	 * Also permanently retires every available entry whose type no longer resolves, whichever package's unload it
	 * dates from - unavailable with no revival path, reported once per lost entry, with the availability version
	 * bumped.
	 * The one TypeInvalidation-stage sweep body shared by the trackers' unload participants.
	 * @param Tracker - the tracker to sweep.
	 * @param Context - the unload event.
	 * Package names are matched, which stays correct on the conservative path where the precomputed sets are empty.
	 * @param TypeKindForLog - what to call the tracker's types in diagnostics, e.g. TEXT("element").
	 */
	void QuarantineUnloadingTrackerTypes(FStructTracker& Tracker, const FModuleUnloadContext& Context
		, const TCHAR* TypeKindForLog);
} // namespace Private
} // namespace UE::Mass
