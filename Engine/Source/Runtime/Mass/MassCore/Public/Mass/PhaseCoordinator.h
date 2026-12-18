// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "UObject/GCObject.h"
#include "UObject/StrongObjectPtr.h"
#include "Containers/MpscQueue.h"
#include "Misc/NotNull.h"
#include "Templates/SubclassOf.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/Processor.h"
#include "Mass/ProcessorDependencySolver.h"
#include "Mass/ProcessingQueue.h"
#include "Mass/EntityTrace.h"
#include "Mass/ModuleUnloadTypes.h"
#include "Mass/ObserverManager.h"

#define UE_API MASSCORE_API

class UMassProcessor;
class UMassCompositeProcessor;
struct FMassEntityManager;
struct FMassArchetypeHandle;

namespace UE::Mass
{

DECLARE_MULTICAST_DELEGATE_OneParam(FOnPhaseEvent, const float /*DeltaSeconds*/);

/** Direction of a phase-ordering edge (see FPhaseCoordinator::AddPhaseOrdering). */
enum class EPhaseOrdering : uint8
{
	/**
	 * The subject executes immediately before the anchor's own graph runs, within the anchor's execution -
	 * unless running it would re-enter a phase still unwinding its boundary, which moves it to a follow-up
	 * task after the anchor.
	 */
	Before,
	/**
	 * The subject executes at the anchor's boundary, after the anchor's graph and command flush, ahead of the
	 * anchor's completion event - unless running it would re-enter a phase still unwinding its boundary, which
	 * moves it to a follow-up task past that event.
	 */
	After
};

/**
 * Opaque identifier of a phase registered with an FPhaseCoordinator. Handles are only meaningful for the
 * coordinator that issued them - each carries its issuer's serial, and coordinator entry points reject
 * handles issued by a different coordinator instance.
 */
struct FPhaseHandle
{
	FPhaseHandle() = default;

	/**
	 * True for any handle a coordinator ever issued; only distinguishes issued handles from default-constructed
	 * ones. Whether the handle is still current for its issuer (matching owner serial, index in range) is the
	 * issuing coordinator's judgment - its entry points perform that validation.
	 */
	bool IsValid() const
	{
		return Index != INDEX_NONE;
	}
	int32 GetIndex() const
	{
		return Index;
	}

	bool operator==(const FPhaseHandle& Other) const
	{
		return Index == Other.Index && OwnerSerial == Other.OwnerSerial;
	}
	bool operator!=(const FPhaseHandle& Other) const
	{
		return !(*this == Other);
	}

private:
	friend struct FPhaseCoordinator;
	FPhaseHandle(const int32 InIndex, const uint32 InOwnerSerial)
		: Index(InIndex), OwnerSerial(InOwnerSerial)
	{
	}

	int32 Index = INDEX_NONE;
	uint32 OwnerSerial = 0;
};

/**
 * Registration-time description of a processing phase: a named, independently triggerable unit of processor
 * execution. When a phase runs is its driver's business - the world driver (FMassProcessingPhaseManager in
 * MassEntity) binds the canonical phases to level-tick functions, while custom phases can be driven by
 * arbitrary code calling FPhaseCoordinator::ExecutePhase.
 */
struct FPhaseDescriptor
{
	FName Name;

	/** Class of the composite processor hosting the phase's processor graph; null falls back to UMassCompositeProcessor. */
	TSubclassOf<UMassCompositeProcessor> GroupClass;

	/**
	 * The well-known phase this descriptor represents, when it does. MAX for custom phases. Stamped on the
	 * phase's composite processor (processor bookkeeping and debug output key on it); carries no scheduling
	 * meaning to the coordinator itself.
	 */
	EMassProcessingPhase WellKnownPhase = EMassProcessingPhase::MAX;

	/**
	 * Seed processors (typically CDOs) the phase's graph gets built from. The caller keeps these reachable
	 * until Initialize/RegisterPhase returns; the coordinator references them from registration on.
	 */
	TArray<UMassProcessor*> SeedProcessors;

	/**
	 * Whether the phase's processor graph may get dispatched through the parallel path. Phases registered
	 * with `false` always run single-threaded; phases registered with `true` follow the global
	 * `mass.FullyParallel` console variable.
	 */
	bool bRunInParallelMode = true;

	/**
	 * Cycle markers: pending pause toggles latch at cycle boundaries so that a whole cycle either runs or gets
	 * skipped consistently (resume applies at the cycle-start phase's start, pause at the cycle-end phase's
	 * end). At most one phase per coordinator may carry each marker, and the markers only work as a pair - a
	 * phase set declaring just one of them (or none) latches pending toggles at the start of the next executed
	 * phase instead.
	 */
	bool bIsCycleStart = false;
	bool bIsCycleEnd = false;

	/**
	 * Declares that this phase's consumers rely on its own boundary semantics - the command flush and the
	 * buffered-observer replay at its end.
	 * Carries no meaning to standalone execution.
	 * It exists so RegisterPhaseGroup can reject the phase: inside a group both happen once, at the group boundary.
	 * Fixed at registration (no setter), and inert on base phases, which cannot join groups regardless.
	 */
	bool bBoundaryFlushIsContractual = false;
};

/**
 * Builds a phase's processor graph: merges the seed processors, surviving pruned processors, and the phase's
 * dynamic processors into the composite, resolves dependencies, and configures the execution graph.
 */
struct FPhaseProcessorConfigurationHelper
{
	FPhaseProcessorConfigurationHelper(UMassCompositeProcessor& InOutPhaseProcessor
			, TConstArrayView<TObjectPtr<UMassProcessor>> InSeedProcessors, UObject& InProcessorOuter)
		: PhaseProcessor(InOutPhaseProcessor), SeedProcessors(InSeedProcessors), ProcessorOuter(InProcessorOuter)
	{
	}

	/**
	 * @param DynamicProcessors processors to slot into this phase's graph - already filtered to this phase
	 * @param InOutRemovedDynamicProcessors processors unregistered since the previous graph build. Entries this
	 *	build consumes (removed from the merged pipeline, or already stale) get dropped from the array; entries
	 *	not present in this phase's pipeline stay, for another phase's build to consume.
	 * @param InExecutionFlags provide EProcessorExecutionFlags::None to let underlying code decide
	 * @param InOutOptionalResult the previous build's solver result: its pruned-processor instances get merged
	 *	back into the candidate set, then it is reset and repopulated with this build's result. Not optional here,
	 *	despite the name.
	 */
	UE_API void Configure(TArrayView<UMassProcessor* const> DynamicProcessors
		, TArray<TWeakObjectPtr<UMassProcessor>>& InOutRemovedDynamicProcessors
		, EProcessorExecutionFlags InExecutionFlags, const TSharedRef<FMassEntityManager>& EntityManager
		, FMassProcessorDependencySolver::FResult& InOutOptionalResult);

	UMassCompositeProcessor& PhaseProcessor;
	TConstArrayView<TObjectPtr<UMassProcessor>> SeedProcessors;
	UObject& ProcessorOuter;
	bool bInitializeCreatedProcessors = true;
	bool bIsGameRuntime = true;
};

/**
 * Hosts a set of registered processing phases: their processor graphs, per-phase processing queues,
 * start/end events, dynamic-processor membership, and pause semantics. The coordinator owns everything
 * about WHAT a phase executes; WHEN a phase executes belongs to its driver - the coordinator's only
 * execution entry is ExecutePhase, deliberately free of any ticking or world concepts.
 */
struct FPhaseCoordinator : public FGCObject
{
public:
	UE_API FPhaseCoordinator();
	UE_API virtual ~FPhaseCoordinator() override;
	FPhaseCoordinator(const FPhaseCoordinator&) = delete;
	FPhaseCoordinator& operator=(const FPhaseCoordinator&) = delete;
	FPhaseCoordinator(FPhaseCoordinator&&) = delete;
	FPhaseCoordinator& operator=(FPhaseCoordinator&&) = delete;

	/**
	 * Registers all given phases (in order - handles are issued sequentially from 0).
	 * Registration creates the phase slots, which makes handles, FindPhaseByName, and the OnPhaseStart/OnPhaseEnd delegates usable before Initialize.
	 * Once any phase carries live state (a created processor graph host, bound phase-event delegates,
	 * or registered/pending dynamic processors) - in practice any time past Initialize - a same-count call is the only supported follow-up:
	 * the existing slots are updated in place, preserving registered delegates (and leaving phases appended with RegisterPhase untouched).
	 * Seed additions AppendPhaseSeedProcessors queued for the existing base phases and not yet applied are dropped when the call is accepted;
	 * they do not count as live state below.
	 * Changing the number of phases then is rejected whole: it asserts,
	 * and with DO_CHECK off the call returns with the previous registration untouched.
	 * Game thread only, between phase executions only (ensured).
	 */
	UE_API void RegisterPhases(TConstArrayView<FPhaseDescriptor> Phases);

	/**
	 * Appends a single phase to an initialized coordinator's phase set and creates its processor graph host.
	 * Unlike a shape-changing RegisterPhases call this leaves the already-registered phases untouched - previously issued handles, bound delegates,
	 * and dynamic-processor bookkeeping all stay valid.
	 * Game thread only;
	 * callable while a phase executes or a boundary drain runs (phase-event delegates included) -
	 * the executing phase is unaffected, and the appended phase can be requested from the appending callback
	 * (ExecutePhaseDeferred directly; an ExecutePhase gets gate-deferred to that phase's boundary).
	 * The descriptor requires a unique, non-none name, may not carry cycle markers, and may not claim a well-known phase identity.
	 * Appended phases obey IsPaused, but pending pause toggles latch only at the base set's cycle points when a cycle is declared -
	 * an appended phase executed between Pause() and the cycle end still runs.
	 * With no cycle declared, every executed phase latches, appended ones included.
	 * A later Initialize reconfigures the base phase set only; appended phases and their registrations (handles, delegates, dynamic processors)
	 * survive it, though their graphs rebuild against the new configuration on their next execution.
	 * @param Descriptor the phase's registration-time description (see FPhaseDescriptor);
	 *	seed processors may be empty.
	 * @return handle of the newly appended phase; an invalid handle if the descriptor got rejected.
	 */
	UE_API FPhaseHandle RegisterPhase(const FPhaseDescriptor& Descriptor);

	/**
	 * Removes a phase appended with RegisterPhase, tombstoning its slot: handles to the phase fail validation from this call on,
	 * its name becomes available for re-registration, its bound delegates and dynamic processors are dropped,
	 * and deferred requests naming it - pending or later - discard quietly at execution time with their completion signals resolved.
	 * Ordering edges splice through the removed phase: phases attached to it take its position in every edge list naming it,
	 * keeping their execution slot (A->B->C collapses to A->C) - a mixed-direction attachment inherits the removed phase's direction,
	 * and a dependent already present in a target list keeps its single entry (a formerly double-executing subject drops to once per anchor execution).
	 * With no list naming the removed phase, its dependents stay registered but stop auto-executing.
	 * The slot is never reused within the current registration - later appends take fresh indices -
	 * which is what lets removal invalidate the phase's handles without disturbing anyone else's;
	 * a shape-changing RegisterPhases reclaims the indices and regenerates the coordinator serial, so old handles still fail.
	 * Base phases (registered through RegisterPhases) are not removable.
	 * Game thread only, between phase executions only (ensured).
	 * Callable after Deinitialize too, unlike RegisterPhase -
	 * tombstoning needs no live owner.
	 * @param Phase handle of the appended phase to remove.
	 * @return true when the phase got removed; false when the handle was invalid or named a base phase,
	 *	or the call arrived off the game thread or while a phase executed or a boundary drained.
	 */
	UE_API bool RemovePhase(FPhaseHandle Phase);

	/**
	 * Replaces an appended phase's seed processors wholesale (see FPhaseDescriptor::SeedProcessors for the seeds' contract).
	 * A standalone phase's host is recreated and its graph rebuilds from the new set on its next execution;
	 * a group slot's shared host instead has the old seeds' runtime copies evicted.
	 * Either way, per-instance state of the previous runtime copies does not survive the replacement.
	 * Dynamic processors are unaffected: they re-slot into the rebuilt graph.
	 * Seed additions AppendPhaseSeedProcessors queued for the phase and not yet applied are dropped.
	 * Null seeds are dropped (diagnosed, like RegisterPhase).
	 * On a grouped member (or a group slot's own seeds) the replacement is held to the group's cross-participant
	 * seed-class rule - a colliding replacement is rejected whole - and lands in the group's graph through
	 * targeted eviction of the old seeds' runtime copies, so sibling members' instances and their state survive.
	 * Base phases are not accepted - their seeds belong to Initialize.
	 * Game thread only, between phase executions only (ensured), initialized coordinator only.
	 * @param Phase handle of the appended phase whose seeds to replace.
	 * @param SeedProcessors the replacement seed set; may be empty.
	 * @return true when the seeds were replaced; false on an invalid handle, a base phase, an uninitialized
	 *	coordinator, or a call off the game thread or while a phase executed or a boundary drained.
	 */
	UE_API bool SetPhaseSeedProcessors(FPhaseHandle Phase, TConstArrayView<UMassProcessor*> SeedProcessors);

	/**
	 * Queues the given processors for addition to the phase's seed processors.
	 * Applied with the dynamic-processor operations at the start of the next executed phase.
	 * Unlike SetPhaseSeedProcessors this keeps the phase's host and its processor instances, state included:
	 * the next graph rebuild adds one runtime copy per new seed class, filtered by execution flags like every seed.
	 * A seed whose exact class the phase already seeds is skipped at apply time.
	 * On a grouped member or a group slot, a class another participant already seeds is rejected (ensure), per the group's seed-class rule.
	 * Base phases are accepted.
	 * A replacement of the phase's seeds (Initialize or RegisterPhases for a base phase, SetPhaseSeedProcessors for an appended one)
	 * drops the additions still queued for it.
	 * Game thread only.
	 * @param Phase handle of the phase to extend.
	 * @param SeedProcessors the processors to add, typically CDOs; null entries are skipped.
	 */
	UE_API void AppendPhaseSeedProcessors(FPhaseHandle Phase, TConstArrayView<UMassProcessor*> SeedProcessors);

	/** True between Initialize and Deinitialize. */
	bool IsInitialized() const
	{
		return bIsInitialized;
	}

	/**
	 * Attaches the subject phase to the anchor with a persistent ordering edge:
	 * every execution of the anchor - driver-driven, deferred, or chained - also executes the subject,
	 * before the anchor's graph (Before) or at the anchor's boundary after its command flush (After),
	 * run to completion with the subject's own command flush and the anchor's delta time.
	 * A Before subject's commands are therefore visible to the anchor, and the anchor's to an After subject -
	 * except for a member rerouted to a follow-up task (below), which runs after the anchor and out of list order.
	 * IMPORTANT: an attached subject occupies the game thread for its whole execution, like a drained deferred request -
	 * with mass.UseProcessingQueue on its graph goes wide on worker threads while the game thread waits (non-pumping);
	 * with it off the whole phase runs single-threaded on the game thread.
	 * Edges compose transitively (an attached subject's own edges fire as part of executing it)
	 * and a subject may attach to several anchors, executing once per anchor execution.
	 * Attachment does not stop the subject from also being driven directly.
	 * Edges that would make a phase trigger itself through the ordering graph, directly or transitively, are rejected,
	 * as are duplicates;
	 * ad-hoc ExecutePhaseDeferred chains sit outside that guarantee.
	 * Every false return is a diagnosed programming error (ensure), not a queryable predicate.
	 * The subject must be an appended phase -
	 * a base phase is already driven by its tick function, and an edge would execute it twice per frame.
	 * The anchor may be any phase, base phases included.
	 * Game thread only;
	 * callable mid-phase - the anchor's before-set is read at its next execution and its after-set at its next boundary,
	 * so an edge added during the anchor's own execution can fire at that very boundary.
	 * A member whose execution would re-run a phase still unwinding its boundary executes from a follow-up game-thread task
	 * once that boundary unwinds, like a deferred request naming that phase would.
	 * @param Subject handle of the appended phase to execute alongside the anchor.
	 * @param Ordering whether the subject runs before the anchor's graph or after the anchor's boundary.
	 * @param Anchor handle of the phase whose executions trigger the subject.
	 * @return true when the edge was added; false when a handle was invalid, the subject was a base phase or
	 *	the anchor itself, the edge already existed, or it would create a cycle.
	 */
	UE_API bool AddPhaseOrdering(FPhaseHandle Subject, EPhaseOrdering Ordering, FPhaseHandle Anchor);

	/**
	 * Forms a concurrency group from appended phases:
	 * the members' processor graphs merge into one shared queue built and executed through the group's own phase slot,
	 * so member processors overlap through the existing per-chunk contention machinery instead of executing phase-by-phase.
	 * Per-chunk overlap requires both mass.UseProcessingQueue and mass.FullyParallel;
	 * with only the former off, driver-called executions still overlap through the queue-less parallel dispatch,
	 * and with mass.FullyParallel off the group runs single-threaded.
	 * Members keep their handles, names, delegates and dynamic-processor registrations,
	 * with events broadcast in member order at group start and boundary under a standalone phase's full event guarantees.
	 * Members give up standalone execution (direct calls rejected, deferred requests quietly discarded),
	 * per-member boundary flushes and observer replays (both happen once, at the group boundary),
	 * per-member trace regions, and phase-level ordering - order against the group's handle instead;
	 * processor-level name ordering still resolves over the merged graph and so can span members.
	 * Formation rejects with a diagnosed ensure: base phases, groups, double membership, single-threaded, custom-host,
	 * edge-carrying or bBoundaryFlushIsContractual members,
	 * and exact seed-processor classes repeating across members (the merged build would silently drop all but one instance);
	 * dynamic processors are not held to the class rule - a cross-member collision reproduces single-phase behavior.
	 * Seed classes sharing exact ExecuteInGroup names across members are warned;
	 * the other name-ordering spans (ExecuteBefore/After, dotted sub-group ancestors, dynamic processors) are not scanned.
	 * Game thread only, between phase executions only (ensured), initialized coordinator only.
	 * @param Members handles of the appended phases to group; at least one, no duplicates.
	 * @param GroupName unique, non-none name for the group's phase slot.
	 * @return handle of the group's phase slot - a regular phase handle, invalid if any rule rejected the formation.
	 */
	UE_API FPhaseHandle RegisterPhaseGroup(TConstArrayView<FPhaseHandle> Members, FName GroupName);

	/**
	 * Dissolves the group and tombstones its slot (RemovePhase semantics: handles to it fail from this call
	 * on, its name frees, its edges splice).
	 * Members return to standalone execution with their graphs marked for rebuild.
	 * Game thread only, between phase executions only (ensured).
	 * @return true when the group got dissolved; false on an invalid or non-group handle, or a call in a
	 *	rejected window.
	 */
	UE_API bool UnregisterPhaseGroup(FPhaseHandle Group);

	/**
	 * Adds a phase to an existing group, under RegisterPhaseGroup's member rules and its cross-participant
	 * seed-class rule.
	 * The group's graph rebuilds with the new member's processors at its next execution.
	 * Game thread only, between phase executions only (ensured).
	 * @param Group handle of a live group.
	 * @param Phase handle of the appended phase to add; every RegisterPhaseGroup member rule applies.
	 * @return true when the phase joined; every false is a diagnosed rejection (invalid or non-group handle,
	 *	a member-rule violation, a seed-class collision, or a call in a rejected window).
	 */
	UE_API bool AddPhaseToGroup(FPhaseHandle Group, FPhaseHandle Phase);

	/**
	 * Removes a member from its group: the phase returns to standalone execution with a fresh host and graph,
	 * and its processors get evicted from the group's host.
	 * A group may end up empty (it executes nothing).
	 * Game thread only, between phase executions only (ensured), initialized coordinator only.
	 * @param Group handle of a live group.
	 * @param Phase handle of one of its members.
	 * @return true when the phase left; every false is a diagnosed rejection (invalid handles, the phase not
	 *	being a member of that group, an uninitialized coordinator, or a call in a rejected window).
	 */
	UE_API bool RemovePhaseFromGroup(FPhaseHandle Group, FPhaseHandle Phase);

	/** Whether the handle names a live group slot created by RegisterPhaseGroup. */
	UE_API bool IsGroupHandle(FPhaseHandle Handle) const;

	/**
	 * The other direction of the relation, for callers holding a handle some other system may have grouped:
	 * ExecutePhase and AddPhaseOrdering on a member are diagnosed rejections, and this is the non-ensuring way
	 * to ask first.
	 * @param Phase any handle; invalid or non-member handles yield an invalid result.
	 * @return handle of the group the phase belongs to; invalid handle when it belongs to none.
	 */
	UE_API FPhaseHandle GetOwningGroup(FPhaseHandle Phase) const;

	/**
	 * Removes an edge previously added with AddPhaseOrdering.
	 * Game thread only;
	 * callable mid-phase - the removal takes effect from the anchor's next execution.
	 * @param Subject handle of the attached phase.
	 * @param Ordering the direction the edge was added with.
	 * @param Anchor handle of the phase the subject was attached to.
	 * @return true when the edge was removed; false when a handle was invalid or no such edge existed.
	 */
	UE_API bool RemovePhaseOrdering(FPhaseHandle Subject, EPhaseOrdering Ordering, FPhaseHandle Anchor);

	/**
	 * Registers the given phases (see RegisterPhases) and creates their processor graph hosts.
	 * Calling it again overrides the previous configuration,
	 * preserving delegates registered with already-known phases;
	 * a same-shape reconfigure is supported even while running (game thread only) -
	 * changing the number of phases is not supported once any phase has live state (see RegisterPhases).
	 * Only the base phase set is subject to reconfiguration -
	 * phases appended with RegisterPhase keep their registrations (their processor graph hosts get recreated when a Deinitialize dropped them,
	 * and their graphs rebuild against the new configuration on their next execution).
	 */
	UE_API void Initialize(UObject& InOwner, TConstArrayView<FPhaseDescriptor> Phases, EProcessorExecutionFlags InExecutionFlags);

	/**
	 * Tears the phases down, disarming execution and unbinding the entity manager (see ClearEntityManager).
	 * Needs to be called before destruction, ideally before the owner's BeginDestroy (an FGCObject limitation).
	 */
	UE_API void Deinitialize();

	/** @return handle of the phase registered under the given name; invalid handle if not found. O(NumPhases). */
	UE_API FPhaseHandle FindPhaseByName(FName Name) const;

	/**
	 * Whether the handle is current for this coordinator: issued by it (matching serial), in range, and its phase not removed.
	 * What every handle-taking entry point checks, except ExecutePhaseDeferred, which defers validation to execution time.
	 * Exposed for callers holding handles across RemovePhase or a phase-set reshape.
	 */
	bool IsValidHandle(const FPhaseHandle Phase) const
	{
		return Phases.IsValidIndex(Phase.Index) && Phase.OwnerSerial == CoordinatorSerial
			&& Phases[Phase.Index]->bIsTombstoned == false;
	}

	/** Number of phase slots, tombstoned (removed) slots included - slot indices are never reused within the current registration. */
	int32 GetNumPhases() const
	{
		return Phases.Num();
	}

	FPhaseHandle GetPhaseHandle(const int32 PhaseIndex) const
	{
		return Phases.IsValidIndex(PhaseIndex) && Phases[PhaseIndex]->bIsTombstoned == false
			? FPhaseHandle(PhaseIndex, CoordinatorSerial) : FPhaseHandle();
	}

	/**
	 * Canonical-phase convenience overload. Only meaningful for phase sets registered index-aligned with
	 * EMassProcessingPhase - which is how the world driver preregisters the canonical phases.
	 */
	FPhaseHandle GetPhaseHandle(const EMassProcessingPhase Phase) const
	{
		return GetPhaseHandle(static_cast<int32>(Phase));
	}

	/**
	 * Binds the entity manager the phases execute against and arms execution. The tick-less equivalent of
	 * the world driver's Start: after this call ExecutePhase performs actual work. Rebinding unbinds the
	 * previous entity manager first; passing null is equivalent to ClearEntityManager.
	 */
	UE_API void SetEntityManager(const TSharedPtr<FMassEntityManager>& InEntityManager);

	/** Unbinds the entity manager and disarms execution. */
	UE_API void ClearEntityManager();

	bool IsRunning() const
	{
		return EntityManager.IsValid();
	}

	const TSharedPtr<FMassEntityManager>& GetEntityManager() const
	{
		return EntityManager;
	}

	UE_API FMassEntityManager& GetEntityManagerRef() const;

	/**
	 * The execution entry: rebuilds the phase's processor graph when needed, broadcasts OnPhaseStart, runs the graph (through the processing queue,
	 * the parallel executor, or single-threaded, per configuration),
	 * and broadcasts OnPhaseEnd once the work completes (asynchronously in the parallel modes,
	 * with the phase's tail chained into InCompletionEvent via DontCompleteUntil).
	 * Does nothing until an entity manager is bound (see SetEntityManager).
	 * Game thread only.
	 * Phases execute one at a time - a call arriving while a phase is still executing (from this call until its OnPhaseEnd returns,
	 * which in the parallel modes is long after the starting call returned) gets deferred to that phase's boundary as ExecutePhaseDeferred would,
	 * after handle validation.
	 * A deferred call runs at the boundary with the boundary phase's delta time, run to completion rather than dispatched (see ExecutePhaseDeferred).
	 * Executing a phase also executes the phases attached to it (see AddPhaseOrdering): the before-set ahead of its graph,
	 * the after-set at its boundary - except members AddPhaseOrdering's reroute moves to a follow-up task.
	 * @param InCompletionEvent required to be valid and still open for prerequisites: a deferred call chains a signal into it via DontCompleteUntil
	 *	unconditionally (the parallel paths chain the phase's async tail the same way), even when the phase's graph is empty.
	 * @param CurrentThread the named thread this call is made on -
	 *	passed through to task scheduling, so it must be accurate.
	 */
	UE_API void ExecutePhase(FPhaseHandle Phase, float DeltaTime, const FGraphEventRef& InCompletionEvent
		, ENamedThreads::Type CurrentThread);

	/**
	 * Requests the given phase to execute at the next phase boundary: once the currently executing (or next executed) phase fully completes,
	 * including its command flush, the request runs on the game thread (asserted) to completion (its own command flush included) before the
	 * boundary returns.
	 * A request whose execution would run the boundary phase again - naming it, or naming a phase whose ordering chain reaches it -
	 * executes from a follow-up game-thread task right after that phase's completion path unwinds (see FollowUpThread).
	 * Requests made while a drained or followed-up request executes wait for the next driver-reached boundary,
	 * which bounds chains within a frame: one execution per pending request per boundary.
	 * IMPORTANT: a drained request occupies the game thread for its whole execution - with mass.UseProcessingQueue on, the phase's graph goes wide
	 * on worker threads while the game thread waits (non-pumping); with it off, the whole phase runs single-threaded on the game thread.
	 * Drained executions use the boundary phase's delta time -
	 * a phase whose processors rely on foreign game-thread tasks getting serviced mid-execution needs to be driven with ExecutePhase instead.
	 * This is the sanctioned way of chaining phases ("run B after A"): request B while A executes, e.g. from A's OnPhaseEnd.
	 * Callable from any thread;
	 * the caller guarantees the coordinator outlives the call.
	 * The handle is validated when the request executes.
	 * Requests only execute at phase boundaries: a coordinator that stops executing phases holds pending fire-and-forget requests until execution
	 * resumes, while unbinding the entity manager and Deinitialize discard them.
	 * @param Phase handle of the phase to execute;
	 *	validated when the request executes, and a stale handle discards the request.
	 * @param FollowUpThread the game-thread queue the request's execution (a same-phase follow-up task in particular) should target.
	 *	Defaults to the queue the driver runs phases on.
	 *	Pass a game-thread queue explicitly to override; anything else means the driver's queue.
	 */
	UE_API void ExecutePhaseDeferred(FPhaseHandle Phase, ENamedThreads::Type FollowUpThread = ENamedThreads::AnyThread);

	/**
	 * Both accessors require Phase to be a valid handle: in builds with check macros compiled out, an invalid handle
	 * returns a shared fallback event that is never broadcast, so delegates bound through it are silently inert.
	 */
	UE_API FOnPhaseEvent& GetOnPhaseStart(FPhaseHandle Phase);
	UE_API FOnPhaseEvent& GetOnPhaseEnd(FPhaseHandle Phase);

	/**
	 * Controls whether the processing-queue path blocks the calling (game) thread to completion during each phase,
	 * with non-pumping waits, so foreign game-thread tasks cannot be serviced mid-phase. Only has an effect while
	 * mass.UseProcessingQueue is true. Defaults to off, which is what game and PIE worlds run with.
	 */
	void SetBlockMainThreadDuringProcessing(const bool bInBlock)
	{
		bBlockMainThreadDuringProcessing = bInBlock;
	}
	bool ShouldBlockMainThreadDuringProcessing() const
	{
		return bBlockMainThreadDuringProcessing;
	}

	/**
	 * Determine if this coordinator is currently paused. While paused, phases still transition (events fire,
	 * dynamic-processor operations get applied) but processor graphs do not execute.
	 */
	bool IsPaused() const
	{
		return bIsPaused;
	}

	/**
	 * Whether a phase is executing, a boundary drain is running, or an attached chain is executing - the
	 * window the mutating entry points (RemovePhase, SetPhaseSeedProcessors, Initialize) ensure against.
	 * Meaningful on the game thread only, like the state it reads.
	 */
	bool IsBusy() const
	{
		return CurrentPhaseIndex != INDEX_NONE || bIsDrainingDeferredPhaseRequests || bIsExecutingAttachedPhases;
	}

	/**
	 * Requests a pause. The toggle latches at the cycle-end phase's end when a cycle is declared (letting the
	 * current cycle complete), at the start of the next executed phase otherwise - never mid-phase and never
	 * from this call itself, so IsPaused stays consistent for the whole of any given phase execution.
	 * Note that with a cycle declared the latch only applies when the marked phases actually execute - a
	 * driver that stops executing the cycle-marked phases (while still driving others) never applies pending
	 * toggles; such drivers should register their phase set without cycle markers instead.
	 */
	UE_API void Pause();

	/** Requests an unpause; latches at the cycle-start phase's start, or the next executed phase without a declared cycle. */
	UE_API void Resume();

	/**
	 * Queues the given processor for insertion into the given phase's graph. Pending operations are applied
	 * (including processor initialization) at the start of the next executed phase, whichever phase that is;
	 * the target phase's graph picks the insertion up when that phase next executes. The processor needs to
	 * be fully formed. The target phase is fixed at registration - changing the processor's configured
	 * ProcessingPhase afterwards has no effect on its phase membership.
	 * A processor whose execution flags exclude this world's execution mode is skipped at apply time (logged),
	 * the same per-world filter seed processors get at graph build.
	 * The verdict is taken once: a skipped processor whose flags later widen has to be registered again, RefreshDynamicProcessorScheduling does not revisit it.
	 * A later unregister of a skipped processor is a quiet no-op.
	 */
	UE_API void RegisterDynamicProcessor(UMassProcessor& Processor, FPhaseHandle Phase);
	/** Queues removal of a previously registered dynamic processor from the given phase's graph. */
	UE_API void UnregisterDynamicProcessor(UMassProcessor& Processor, FPhaseHandle Phase);
	/**
	 * Queues a rebuild of the graph of the phase the processor is registered with, applied when that phase next
	 * executes, to pick up scheduling changes such as its game thread requirement or execution order. The processor
	 * stays in the phase and is not re-initialized.
	 */
	UE_API void RefreshDynamicProcessorScheduling(UMassProcessor& Processor, FPhaseHandle Phase);

	struct FPhaseGraphBuildState
	{
		FMassProcessorDependencySolver::FResult LastResult;
		/**
		 * Last mass.IncrementalGraphInvalidation change serial this phase has acted on.
		 * A mismatch forces a full re-solve before LastResult is trusted again,
		 * since the incremental check can advance LastResult.ArchetypeDataVersion without rebuilding.
		 */
		uint32 GraphInvalidationModeSerial = 0;
		bool bNewArchetypes = true;
		bool bProcessorsNeedRebuild = true;
		bool bInitialized = false;

		/** Restores the freshly-constructed state, which means a full graph rebuild is due at the next execution. */
		UE_API void Reset();
	};

	UE_API const UMassCompositeProcessor* GetPhaseProcessor(FPhaseHandle Phase) const;

#if WITH_MASSENTITY_DEBUG
	UE_API TConstArrayView<TUniquePtr<FPhaseGraphBuildState>> DebugGetGraphBuildStates() const;

	UE_DEPRECATED(5.9, "The build states moved behind TUniquePtr and no contiguous view of them exists - use DebugGetGraphBuildStates. This function returns an empty view.")
	UE_API TConstArrayView<FPhaseGraphBuildState> DebugGetProcessingGraphBuildStates() const;

	/**
	 * Number of deferred requests quietly discarded for naming a removed or grouped phase, monotonic for the coordinator's
	 * lifetime - a deterministic observation point, since the discard is otherwise visible only at Verbose log level.
	 */
	int32 DebugGetNumQuietRequestDiscards() const
	{
		return DebugNumQuietRequestDiscards;
	}

	/** Test route to the deadline-shaped apply: what the ledger's parked-work deadline callback runs after its ensure. */
	void DebugApplyParkedUnloadSweep()
	{
		ApplyParkedUnloadSweep();
	}

	/** Test visibility for the unload sweep's dynamic-processor prune. */
	TConstArrayView<TObjectPtr<UMassProcessor>> DebugGetDynamicProcessors() const
	{
		return DynamicProcessors;
	}

	/** Test visibility for group membership: the group's member slot indices, empty for anything but a live group slot. */
	UE_API TConstArrayView<int32> DebugGetGroupMemberIndices(FPhaseHandle Group) const;
#endif // WITH_MASSENTITY_DEBUG

protected:
	// FGCObject interface
	UE_API virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	UE_API virtual FString GetReferencerName() const override;
	// End of FGCObject interface

	/** Per-phase execution and configuration state. Heap-held (see Phases) - async completion paths capture its address. */
	struct FPhaseState
	{
		explicit FPhaseState(const FPhaseDescriptor& InDescriptor);

		/** Registration-time configuration; SeedProcessors is mutable state (module unloads prune it). */
		FName Name;
		TArray<TObjectPtr<UMassProcessor>> SeedProcessors;
		/** Retained to recreate the processor host after a Deinitialize; GC-collected, and module unloads scrub it. */
		TSubclassOf<UMassCompositeProcessor> GroupClass;
		EMassProcessingPhase WellKnownPhase = EMassProcessingPhase::MAX;
		bool bIsCycleStart = false;
		bool bIsCycleEnd = false;

		/** Composite processor hosting the phase's graph. GC-referenced via AddReferencedObjects. */
		TObjectPtr<UMassCompositeProcessor> PhaseProcessor = nullptr;

		FProcessingQueue ProcessingQueue;
		FOnPhaseEvent OnPhaseStart;
		FOnPhaseEvent OnPhaseEnd;

		TSharedPtr<FMassObserverManager::FObserverLock> ObserversLockPtr;

		/** Registration-time intent (see FPhaseDescriptor::bRunInParallelMode). */
		bool bAllowParallelMode = true;
		/** Effective mode for the current execution: bAllowParallelMode combined with the global CVar at phase start. */
		bool bRunInParallelMode = true;

		/**
		 * RemovePhase's slot reset: everything the slot roots or broadcasts goes, the name frees, and the slot marks itself dead.
		 * The slot itself stays (indices are never reused); the ordering edges and the parallel GraphBuildStates entry are the caller's to clear.
		 */
		UE_API void Tombstone();

		/** Set by Tombstone; the slot stays (indices are never reused) but fails handle validation and by-name lookup. */
		bool bIsTombstoned = false;

		/** Whether this slot is a concurrency group created by RegisterPhaseGroup rather than an ordinary phase. */
		bool bIsGroup = false;

		/** See FPhaseDescriptor::bBoundaryFlushIsContractual; read only by the group-membership validation. */
		bool bBoundaryFlushIsContractual = false;

		/** Group slots only: member slot indices, in registration order - the member event broadcast order. Never name a tombstoned slot. */
		TArray<int32, TInlineAllocator<4>> GroupMemberIndices;

		/** Member slots only: index of the owning group slot; INDEX_NONE when not grouped. */
		int32 OwningGroupIndex = INDEX_NONE;

		/**
		 * Slot indices of the phases attached to this one with AddPhaseOrdering, per direction, in attachment order.
		 * Never name a tombstoned slot -
		 * RemovePhase splices its edges away.
		 * Executions snapshot these before iterating, so mid-chain edge mutation takes effect from the next execution.
		 */
		TArray<int32, TInlineAllocator<4>> BeforePhases;
		TArray<int32, TInlineAllocator<4>> AfterPhases;
	};

	struct FDeferredPhaseRequest
	{
		FDeferredPhaseRequest() = default;
		FDeferredPhaseRequest(const FPhaseHandle InPhase, const FGraphEventRef& InCompletionSignal
				, const ENamedThreads::Type InRequestingThread)
			: Phase(InPhase), CompletionSignal(InCompletionSignal), RequestingThread(InRequestingThread)
		{
		}

		FPhaseHandle Phase;

		/**
		 * Chained into the completion event of the ExecutePhase call that got deferred, so that caller still waits for the phase's work;
		 * null for ExecutePhaseDeferred requests.
		 * Every path that stops carrying the request must resolve it (see ExecuteDeferredRequest and DropDeferredPhaseRequests).
		 */
		FGraphEventRef CompletionSignal;

		/**
		 * The queue the request's execution (a follow-up task in particular) should target,
		 * so a driver pumping only its own queue can resolve the requests it caused.
		 * For a gate-deferred ExecutePhase call this is the requesting call's queue; for ExecutePhaseDeferred it is the caller's choice.
		 * Only guaranteed to be a game-thread queue after the drain resolved it: any non-game-thread value (this default included) means "the queue
		 * the driver runs phases on", resolved at drain time on the game thread.
		 */
		ENamedThreads::Type RequestingThread = ENamedThreads::AnyThread;
	};

	/**
	 * ExecutePhase's body.
	 * With bForceInlineExecution the phase runs to completion within the call: the processing-queue path blocks the calling thread,
	 * and the queue-less parallel path falls back to the single-threaded one (TriggerParallelTasks has no run-to-completion mode).
	 * Used by the deferred-request drain, where the phase's whole lifecycle needs to wrap up before the next request proceeds.
	 */
	UE_API void ExecutePhaseInternal(FPhaseHandle Phase, float DeltaTime, const FGraphEventRef& InCompletionEvent
		, ENamedThreads::Type CurrentThread, bool bForceInlineExecution);

	/** Creates the composite processor hosting the given phase's graph, from the phase's registration-time configuration. */
	UE_API void CreatePhaseProcessorHost(FPhaseState& PhaseState, UObject& InOwner);

	/** RegisterPhase's validation: one diagnosed (ensure) rule per block. False means the append is rejected. */
	bool ValidateAppendDescriptor(const FPhaseDescriptor& Descriptor) const;

	/** SetPhaseSeedProcessors' validation: one diagnosed (ensure) rule per block. False means the replacement is rejected. */
	bool ValidateSeedReplacement(FPhaseHandle Phase) const;

	/** Drops the queued AppendPhaseSeedProcessors additions targeting the given phase indices; other queued operations keep their order. */
	void DiscardPendingSeedProcessorAppends(TConstArrayView<int32> DiscardedPhaseIndices);

	/**
	 * Whether the pending queue holds an operation other than a seed addition targeting one of the given phase indices.
	 * Not a pure read: TMpscQueue offers no iteration, so the queue is dequeued and rebuilt in its order, which is why this is non-const.
	 * Game thread only; relies on every producer enqueueing on the game thread.
	 */
	bool HasPendingOperationsBesideSeedAppends(TConstArrayView<int32> SeedAppendPhaseIndices);

	/**
	 * Executes the deferred phase requests pending at a phase boundary.
	 * Requests naming the boundary phase itself cannot run inside that phase's completion path -
	 * they move to follow-up tasks on their requesting game-thread queue,
	 * executed under the drain guard once this completion path has unwound (see ExecutePhaseDeferred).
	 * @note every request leaving the queue here has its completion signal chained to the execution it got handed to and dispatched -
	 *	a request is never abandoned with an open signal.
	 */
	UE_API void DrainDeferredPhaseRequests(float DeltaTime, int32 BoundaryPhaseIndex);

	/**
	 * Executes a single deferred request to completion (forced-inline) and resolves its completion signal: the signal completes when the execution's
	 * own completion event does, which covers the execution getting re-deferred by the one-at-a-time gate.
	 * On a disarmed coordinator, or for a stale handle, the execution no-ops and the signal completes immediately.
	 */
	UE_API void ExecuteDeferredRequest(FDeferredPhaseRequest& Request, float DeltaTime);

	/** Discards every pending deferred phase request, dispatching their completion signals so nothing waits on them forever. */
	UE_API void DropDeferredPhaseRequests();

	/**
	 * Schedules the request to execute from a game-thread task under the drain guard, once the current completion path unwinds -
	 * the route for executions that would re-run a phase whose boundary is still on the stack.
	 * A task outliving the coordinator resolves the request's signal without executing.
	 */
	UE_API void DispatchFollowUpRequest(FDeferredPhaseRequest&& Request, float DeltaTime);

	/**
	 * Executes the given attached phases in order, each run to completion (forced-inline) with its own command flush -
	 * except a member whose execution would re-run a phase still unwinding its boundary,
	 * which gets dispatched to a follow-up task instead and so runs after this call, out of list order.
	 * Takes the slot indices by value on purpose: the sets live in FPhaseState and an executing member may mutate them
	 * (AddPhaseOrdering is legal mid-phase), so iteration runs over a snapshot.
	 */
	UE_API void ExecuteAttachedPhases(TArray<int32, TInlineAllocator<4>> SubjectIndices, float DeltaTime);

	/**
	 * True when executing the subject phase would run the anchor: identical indices, or a path from subject to anchor through the ordering edges.
	 * The cycle AddPhaseOrdering rejects, and the nesting the boundary drain routes to a follow-up task instead of executing in place.
	 */
	UE_API bool WouldOrderingCycle(int32 SubjectIndex, int32 AnchorIndex) const;

	UE_API void OnPhaseStartInternal(FPhaseState& Phase, int32 PhaseIndex);
	UE_API void OnPhaseEndInternal(FPhaseState& Phase, int32 PhaseIndex, float DeltaTime);

	/** The phase's own OnPhaseEnd, then - for a group - the members' OnPhaseEnd in member order. The single end-event broadcast point. */
	UE_API void BroadcastOnPhaseEnd(FPhaseState& Phase, float DeltaTime);

	/** RegisterPhaseGroup's and AddPhaseToGroup's per-member validation: one diagnosed (ensure) rule per block. False rejects the member. */
	UE_API bool ValidateGroupMember(FPhaseHandle Member) const;

	/** True for a handle whose slot is a member of a live group - the executions such a phase gave up. */
	bool IsGroupedMemberHandle(const FPhaseHandle Phase) const
	{
		return IsValidHandle(Phase) && Phases[Phase.Index]->OwningGroupIndex != INDEX_NONE;
	}

	/**
	 * Removes the member from its owning group's list, clears its registration, evicts its processors from the
	 * group's live host, and gives the member a fresh host and build state (its own host kept every child it
	 * had when it joined, unregistrations and refreshes included).
	 * A caller about to tombstone the member passes bRecreateMemberHost = false - the tombstone drops the host
	 * outright - and a dissolving group passes bEvictFromGroupHost = false, since its own host is about to go
	 * the same way.
	 */
	UE_API void LeaveGroupInternal(int32 MemberIndex, bool bRecreateMemberHost = true, bool bEvictFromGroupHost = true);

	/**
	 * The predicate-driven core of the group-host evictions: removes matching children (and their queue rooting) and pruned copies,
	 * and dirties the graph.
	 */
	UE_API void EvictFromGroupHost(int32 GroupIndex, TFunctionRef<bool(const UMassProcessor*)> IsEvictable);

	/**
	 * Removes a departing member's processors from the group's live host: its seed classes' runtime copies plus
	 * its registered dynamic instances by identity (the group's build stops gathering those once the membership
	 * clears, so surviving copies would run in both graphs).
	 * Runs while the membership arrays still describe the member.
	 */
	UE_API void EvictMemberFromGroupHost(int32 GroupIndex, int32 MemberIndex);

	/**
	 * The cross-participant seed-class rule shared by AddPhaseToGroup and SetPhaseSeedProcessors: no candidate
	 * seed class may already seed the group slot or any member (except the participant at IgnoredIndex - the one
	 * being replaced).
	 * One diagnosed (ensure) rejection per collision.
	 * False rejects the whole operation.
	 */
	UE_API bool ValidateSeedClassesAgainstGroup(int32 GroupIndex, TConstArrayView<UMassProcessor*> CandidateSeeds
		, int32 IgnoredIndex, const ANSICHAR* CallerName) const;

	/**
	 * Removes the runtime copies of the given seed classes from the group's live host and its cached pruned set,
	 * and marks the group's graph for rebuild.
	 * The targeted counterpart of RecreateHostAndResetBuild for hosts shared with sibling members, whose
	 * instances (and cached query state) survive.
	 * Registered dynamic instances of the same classes are left alone.
	 * Quiet-window only, enforced by the callers' busy gates.
	 */
	UE_API void EvictSeedClassesFromGroupHost(int32 GroupIndex, TConstArrayView<const UClass*> SeedClasses);

	/** The one-shot suspicious-member-count warning, run by formation and by AddPhaseToGroup. */
	UE_API void WarnOnSuspiciousGroupSize(const FPhaseState& GroupState, const ANSICHAR* CallerName);

	/**
	 * Swaps the slot's processor host for a fresh one and resets its build state - the eviction route for
	 * processors a reuse-based rebuild would retain (UMassCompositeProcessor::UpdateProcessorsCollection reuses
	 * existing children).
	 * Clears the slot's processing queue too: its cached raw pointers are rooted only by the host being dropped.
	 * With no initialized coordinator or a dead owner the host goes null instead - the defined degraded state a
	 * later Initialize recreates from.
	 */
	UE_API void RecreateHostAndResetBuild(int32 PhaseIndex);
	UE_API void OnParallelExecutionDone(FPhaseState& Phase, int32 PhaseIndex, float DeltaTime);
	UE_API void RebuildPhaseGraphIfNeeded(FPhaseState& Phase, int32 PhaseIndex);
	UE_API void ApplyPendingPauseToggle(bool bAtCycleStart, bool bAtCycleEnd);

	UE_API void RegisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor, int32 PhaseIndex);
	UE_API void UnregisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor, int32 PhaseIndex);
	UE_API void RefreshDynamicProcessorSchedulingInternal(TNotNull<UMassProcessor*> Processor, int32 PhaseIndex);
	UE_API void AppendPhaseSeedProcessorInternal(TNotNull<UMassProcessor*> SeedProcessor, int32 PhaseIndex);
	UE_API void DrainPendingDynamicProcessorOperations();

	/** Single choke point for dirtying a phase's graph build state from dynamic-processor bookkeeping indices. */
	UE_API void MarkPhaseGraphDirty(int32 PhaseIndex);

	UE_API void OnNewArchetype(const FMassArchetypeHandle& NewArchetype);

	/**
	 * The unload sweep: prunes every processor array of the manifest's dead classes and dirties the affected
	 * phases' graphs. Quiescent, it removes; mid-phase (reachable only from the parked-work deadline) it clears
	 * ChildPipeline slots in place and leaves the next rebuild to compact, which keeps a single-thread Execute
	 * walk over the pipeline itself intact. Two mid-phase legs stay unmitigated: a parallel phase's dispatched
	 * tasks and processing queue hold raw pointers, and a phase whose GroupClass is dying has the host that walk
	 * runs on replaced out from under it.
	 * @param Manifest identifies the dead classes; its keys outlive the objects, which is what lets this run parked.
	 */
	UE_API void OnModulePackagesUnloaded(const FModuleUnloadManifest& Manifest);

	/**
	 * ApplyParkedUnloadSweep, only at a quiet point (no phase in flight) and only on the game thread;
	 * otherwise the park waits for the ledger deadline.
	 */
	UE_API void TryApplyParkedUnloadSweep();

	/** Applies and clears the parked unload manifest, if any, and tells the ledger. */
	UE_API void ApplyParkedUnloadSweep();

	/** True for a handle that was valid until RemovePhase tombstoned its slot - the quiet-discard case, not a caller bug. */
	bool IsTombstonedHandle(const FPhaseHandle Phase) const
	{
		return Phases.IsValidIndex(Phase.Index) && Phase.OwnerSerial == CoordinatorSerial
			&& Phases[Phase.Index]->bIsTombstoned;
	}

protected:
	/** TUniquePtr elements so FPhaseState addresses stay stable - async completion lambdas capture them. */
	TArray<TUniquePtr<FPhaseState>> Phases;

	/**
	 * Index-aligned with Phases;
	 * (re)sized by RegisterPhases together with Phases and grown by RegisterPhase.
	 * TUniquePtr elements so FPhaseGraphBuildState addresses stay stable across growth -
	 * RegisterPhase may append (reallocating this array) while a phase executes,
	 * with the rebuild's reference to the executing phase's own build state live across the append site.
	 */
	TArray<TUniquePtr<FPhaseGraphBuildState>> GraphBuildStates;

	/**
	 * Number of phases registered through RegisterPhases - the "base" set Initialize (re)configures.
	 * Phases at indices past it were appended with RegisterPhase and are exempt from base-set reconfiguration.
	 */
	int32 NumBasePhases = 0;

	enum class EDynamicProcessorOperationType : uint8
	{
		Add,
		Remove,
		Refresh,
		AppendSeed
	};
	struct FDynamicProcessorOperation
	{
		FDynamicProcessorOperation() = default;
		FDynamicProcessorOperation(UMassProcessor& InProcessor, const int32 InPhaseIndex, const EDynamicProcessorOperationType InType)
			: Processor(&InProcessor), PhaseIndex(InPhaseIndex), Type(InType)
		{
		}

		/** TStrongObjectPtr so GC cannot collect the processor instance while its operation waits in the queue. */
		TStrongObjectPtr<UMassProcessor> Processor;
		int32 PhaseIndex = INDEX_NONE;
		EDynamicProcessorOperationType Type = EDynamicProcessorOperationType::Add;
	};
	/**
	 * All pending dynamic-processor operations, in submission order. Deliberately a single queue rather than
	 * one per phase: an add and a subsequent remove of the same processor always get applied in that order,
	 * even when the two operations target different phases.
	 */
	TMpscQueue<FDynamicProcessorOperation> PendingDynamicProcessors;

	/** All dynamic processors across phases, with index-aligned target phase indices (kept as two arrays for GC's AddStableReferenceArray). */
	TArray<TObjectPtr<UMassProcessor>> DynamicProcessors;
	TArray<int32> DynamicProcessorPhaseIndices;
	TArray<TWeakObjectPtr<UMassProcessor>> RemovedDynamicProcessors;

	/**
	 * Phases requested through ExecutePhaseDeferred, or through an ExecutePhase call that arrived while another phase was executing,
	 * waiting for the next phase boundary.
	 * A queue, not a set: requesting the same phase twice before a boundary executes it twice.
	 * Boundary re-queues aside (see DrainDeferredPhaseRequests), requests execute in submission order.
	 */
	TMpscQueue<FDeferredPhaseRequest> DeferredPhaseRequests;

	TSharedPtr<FMassEntityManager> EntityManager;

	/**
	 * Index of the currently executing phase; INDEX_NONE otherwise.
	 * A phase counts as executing from OnPhaseStartInternal until its command flush completes in OnPhaseEndInternal -
	 * ExecutePhase defers rather than running while it is set, which enforces the one-at-a-time contract,
	 * including against calls made from command lambdas and observers running inside the boundary's flush.
	 * The deferred-request drain runs after it clears and toggles it per drained execution;
	 * between those executions bIsDrainingDeferredPhaseRequests marks the boundary as still busy.
	 * Game-thread writes only: phase start runs there by contract,
	 * and the only route to the completion path off the game thread is a driver handing ExecutePhase a CurrentThread that is not the game thread,
	 * which only DO_CHECK builds catch (OnPhaseEndInternal asserts).
	 */
	int32 CurrentPhaseIndex = INDEX_NONE;

	/**
	 * The game-thread queue phases get driven on,
	 * learned from external ExecutePhase calls that proceed to execute a phase and only when their CurrentThread is one of the game thread's queues -
	 * deferred calls and the coordinator's own forced-inline executions don't stamp it, so a mid-phase request cannot masquerade as the driver,
	 * and the filter keeps this a game-thread queue at all times, safe for the drain to hand to a request verbatim.
	 * Drain-time resolution targets it for any request whose queue is not a game-thread one (see FDeferredPhaseRequest::RequestingThread).
	 * Same off-game-thread caveat as CurrentPhaseIndex above.
	 */
	ENamedThreads::Type DriverQueue = ENamedThreads::GameThread;

	/** Whether the first phase deferral has been reported; the rest log at Verbose (see ExecutePhaseInternal). */
	bool bHasLoggedPhaseDeferral = false;

	/** Whether executing a phase with no processor graph host has been reported (see ExecutePhaseInternal's bail). */
	bool bHasLoggedNullHostExecution = false;

	/** Whether the parallel-to-single-threaded downgrade of a forced-inline, queue-less execution has been reported. */
	bool bHasLoggedInlineDowngrade = false;

	/** Whether the suspicious-phase-count warning has been reported (see RegisterPhase). */
	bool bHasLoggedPhaseCountWarning = false;

	/** Whether the suspicious-edge-count warning has been reported (see AddPhaseOrdering). */
	bool bHasLoggedEdgeCountWarning = false;

	/** Whether the suspicious-group-size warning has been reported (see RegisterPhaseGroup). */
	bool bHasLoggedGroupSizeWarning = false;

#if WITH_MASSENTITY_DEBUG
	/** See DebugGetNumQuietRequestDiscards. */
	int32 DebugNumQuietRequestDiscards = 0;
#endif // WITH_MASSENTITY_DEBUG

	/** Guards against recursive drains - requests made while a drained request executes wait for the next boundary. */
	bool bIsDrainingDeferredPhaseRequests = false;

	/**
	 * The boundary phase index while DrainDeferredPhaseRequests' synchronous loop runs; INDEX_NONE otherwise.
	 * ExecuteAttachedPhases re-checks reachability against it at set-read time, since an edge added while the
	 * boundary unwinds post-dates the drain's own check (see AddPhaseOrdering).
	 */
	int32 DrainBoundaryPhaseIndex = INDEX_NONE;

	/**
	 * True while ExecuteAttachedPhases runs an anchor's chain: the anchor's execution is in flight with
	 * CurrentPhaseIndex clear, so every busy predicate has to test this too - chain members' boundaries must
	 * not drain ad-hoc requests (nothing may run between a before-member and its anchor's graph), and the
	 * mutators must reject as they would mid-phase.
	 */
	bool bIsExecutingAttachedPhases = false;

	/**
	 * Lifetime sentinel captured (weakly) by the follow-up game-thread tasks the drain schedules for same-phase requests.
	 * Reset on teardown, so a task outliving the coordinator can tell, skip the execution, and still resolve the completion signals it carries.
	 * Recreated by Initialize.
	 */
	TSharedPtr<uint8> ScheduledTaskLifetime;

	TWeakObjectPtr<UObject> Owner;

	/**
	 * Uniquely identifies this coordinator's current phase registration; stamped on issued FPhaseHandles
	 * (see IsValidHandle). Regenerated whenever RegisterPhases changes the phase set's shape, invalidating
	 * all previously issued handles.
	 */
	uint32 CoordinatorSerial;

	FDelegateHandle OnNewArchetypeHandle;
	/** The staged registration, which only vetoes: it defers the other participants' stages while a phase is in flight. */
	FModuleUnloadParticipantHandle UnloadParticipantHandle;
	/** The manifest registration, which carries this coordinator's own sweep and parks it while a phase is in flight. */
	FModuleUnloadParticipantHandle ManifestUnloadParticipantHandle;

	/**
	 * Unload manifest(s) parked while a phase was in flight, unioned if several land before the boundary.
	 * Applied at OnPhaseEndInternal's quiet point, at Deinitialize, or at the ledger's parked-work deadline.
	 * Game-thread only; OnPhaseEndInternal's game-thread contract is a checkf, so the quiet point carries its own thread gate
	 * for where DO_CHECK is off.
	 */
	TUniquePtr<FModuleUnloadManifest> ParkedUnloadManifest;

	EProcessorExecutionFlags ProcessorExecutionFlags = EProcessorExecutionFlags::None;
	bool bIsAllowedToExecute = false;

	/** True between Initialize and Deinitialize - the window in which phases have processor hosts to run or append against. */
	bool bIsInitialized = false;

	bool bBlockMainThreadDuringProcessing = false;

	bool bIsPaused = false;
	bool bIsPauseTogglePending = false;
	bool bAnyCycleMarkers = false;
#if UE_MASS_TRACE_ENABLED
	bool bCurrentPhaseTraced = false;
#endif // UE_MASS_TRACE_ENABLED
};

} // namespace UE::Mass

#undef UE_API
