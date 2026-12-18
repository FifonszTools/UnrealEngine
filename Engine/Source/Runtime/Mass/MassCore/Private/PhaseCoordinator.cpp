// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/PhaseCoordinator.h"
#include "Mass/Debugger.h"
#include "Mass/EntityUtils.h"
#include "Mass/DebugLogging.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "Mass/Executor.h"
#include "Mass/CommandBuffer.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/ProcessingContext.h"
#include "Mass/TestableEnsures.h"
#include "MassLogging.h"
#include "Misc/StringOutputDevice.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Templates/UnrealTemplate.h"
#include "Async/TaskGraphInterfaces.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Package.h"

#include <atomic>

DECLARE_CYCLE_STAT(TEXT("Mass Phase Execute"), STAT_Mass_PhaseExecute, STATGROUP_Mass);
DECLARE_CYCLE_STAT(TEXT("Mass Phase Configure Pipeline Creation"), STAT_Mass_PhaseConfigurePipelineCreation, STATGROUP_Mass);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Mass Phase Deferrals"), STAT_Mass_PhaseDeferrals, STATGROUP_Mass);

namespace UE::Mass::Tweakables
{
	bool bFullyParallel = MASS_DO_PARALLEL;
	bool bUseProcessingQueue = true;
	bool bIncrementalGraphInvalidation = true;

	// Bumped on every mass.IncrementalGraphInvalidation change.
	// RebuildPhaseGraphIfNeeded forces one full re-solve per phase the first time it sees an unconsumed value.
	// Written by the CVar sink and read by phase coordination, both game-thread only.
	uint32 GraphInvalidationModeSerial = 0;

	namespace
	{
	FAutoConsoleVariableRef CVars[] = {
		{TEXT("mass.FullyParallel"), bFullyParallel, TEXT("Enables mass processing distribution to all available thread (via the task graph)")},
		{TEXT("mass.UseProcessingQueue"), bUseProcessingQueue, TEXT("Enable MassProcessingQueue for executing processing phases.")},
		{TEXT("mass.IncrementalGraphInvalidation"), bIncrementalGraphInvalidation,
			TEXT("When enabled, new archetypes trigger processing graph rebuilds only when they can affect the graph's shape ")
			TEXT("(a pruned processor getting revived, or an archetype overlap appearing between processors with conflicting ")
			TEXT("element access). When disabled, any new archetype invalidates the graphs. Changing this at runtime forces ")
			TEXT("one full dependency re-solve per phase, so switching it off repairs a graph the incremental check kept."),
			FConsoleVariableDelegate::CreateLambda([](IConsoleVariable*)
				{
					check(IsInGameThread());
					++GraphInvalidationModeSerial;
				})},
	};
	} // anonymous namespace
} // namespace UE::Mass::Tweakables

namespace UE::Mass
{

//----------------------------------------------------------------------//
// FPhaseProcessorConfigurationHelper
//----------------------------------------------------------------------//
void FPhaseProcessorConfigurationHelper::Configure(TArrayView<UMassProcessor* const> DynamicProcessors
	, TArray<TWeakObjectPtr<UMassProcessor>>& InOutRemovedDynamicProcessors
	, EProcessorExecutionFlags InExecutionFlags, const TSharedRef<FMassEntityManager>& EntityManager
	, FMassProcessorDependencySolver::FResult& InOutOptionalResult)
{
	// skip slots ClearChildProcessorSlot cleared in place: the discard report below dereferences every leftover
	TArray<UMassProcessor*> LiveChildren;
	LiveChildren.Reserve(PhaseProcessor.GetChildProcessorsView().Num());
	for (UMassProcessor* Child : PhaseProcessor.GetChildProcessorsView())
	{
		if (Child)
		{
			LiveChildren.Add(Child);
		}
	}
	FMassRuntimePipeline TmpPipeline(LiveChildren, InExecutionFlags);
	{
		SCOPE_CYCLE_COUNTER(STAT_Mass_PhaseConfigurePipelineCreation);

		// reusing the processor instances pruned during previous graph builds - keeping the instances alive
		// lets their queries retain cached archetype data, so the queries only need to process archetypes
		// added since the last time the given query updated. Note this also means a processor instance survives
		// prune/revive cycles with its state intact rather than getting recreated from its CDO - consistent
		// with UpdateProcessorsCollection reusing the active processor instances. ResolveDependencies call
		// below will repopulate InOutOptionalResult with this build's results, including the new pruned
		// processors list.
		TmpPipeline.AppendProcessors(InOutOptionalResult.PrunedProcessors);
		InOutOptionalResult.Reset();

		if (TmpPipeline.Num())
		{
			// some previously added dynamic processors were either in the active processor group,
			// or were among the pruned processors. At this point we have both groups in TmpPipeline now
			// so we need to check if any of these processors have been removed since las processing
			// graph recreation
			for (int32 Index = InOutRemovedDynamicProcessors.Num() - 1; Index >= 0; --Index)
			{
				if (const UMassProcessor* RemovedProcessor = InOutRemovedDynamicProcessors[Index].Get())
				{
					if (TmpPipeline.RemoveProcessor(*RemovedProcessor) == false)
					{
						continue;
					}
				}
				InOutRemovedDynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
		}

		for (UMassProcessor* Processor : DynamicProcessors)
		{
			checkf(Processor != nullptr, TEXT("Dynamic processor provided to MASS is null."));
			TmpPipeline.AppendUniqueProcessor(*Processor);
		}

		UObject* Owner = EntityManager->GetOwner();
		check(Owner);
		// @todo consider doing this only during initial config.
		TmpPipeline.AppendUniqueRuntimeProcessorCopies(SeedProcessors, *Owner, EntityManager);
	}

	TArray<FMassProcessorOrderInfo> SortedProcessors;
	FMassProcessorDependencySolver Solver(TmpPipeline.GetMutableProcessors(), bIsGameRuntime);

	Solver.ResolveDependencies(SortedProcessors, EntityManager, &InOutOptionalResult);

	PhaseProcessor.UpdateProcessorsCollection(SortedProcessors, InExecutionFlags);

#if WITH_MASSENTITY_DEBUG
	for (const FMassProcessorOrderInfo& ProcessorOrderInfo : SortedProcessors)
	{
		TmpPipeline.RemoveProcessor(*ProcessorOrderInfo.Processor);
	}

	if (TmpPipeline.Num())
	{
		UE_MASS_DEBUG_LOGF(&PhaseProcessor, LogMass, Verbose, "Discarding processors due to not having anything to do (no relevant Archetypes):");
		for (UMassProcessor* Processor : TmpPipeline.GetProcessors())
		{
			UE_MASS_DEBUG_LOGF(&PhaseProcessor, LogMass, Verbose, "\t%ls", *Processor->GetProcessorName());
		}
	}
#endif // WITH_MASSENTITY_DEBUG

	if (Solver.IsSolvingForSingleThread() == false)
	{
		PhaseProcessor.BuildFlatProcessingGraph(SortedProcessors);
	}

	if (bInitializeCreatedProcessors)
	{
		PhaseProcessor.InitializeInternal(ProcessorOuter, EntityManager);
	}
}

//----------------------------------------------------------------------//
// FPhaseCoordinator::FPhaseGraphBuildState
//----------------------------------------------------------------------//
void FPhaseCoordinator::FPhaseGraphBuildState::Reset()
{
	LastResult.Reset();
	bNewArchetypes = true;
	bProcessorsNeedRebuild = true;
	bInitialized = false;
}

//----------------------------------------------------------------------//
// FPhaseCoordinator::FPhaseState
//----------------------------------------------------------------------//
FPhaseCoordinator::FPhaseState::FPhaseState(const FPhaseDescriptor& InDescriptor)
	: Name(InDescriptor.Name)
	, SeedProcessors(InDescriptor.SeedProcessors)
	, GroupClass(InDescriptor.GroupClass)
	, WellKnownPhase(InDescriptor.WellKnownPhase)
	, bIsCycleStart(InDescriptor.bIsCycleStart)
	, bIsCycleEnd(InDescriptor.bIsCycleEnd)
	, bAllowParallelMode(InDescriptor.bRunInParallelMode)
	, bRunInParallelMode(InDescriptor.bRunInParallelMode)
	, bBoundaryFlushIsContractual(InDescriptor.bBoundaryFlushIsContractual)
{
}

//----------------------------------------------------------------------//
// FPhaseCoordinator
//----------------------------------------------------------------------//
namespace Private
{
	uint32 MakeCoordinatorSerial()
	{
		static std::atomic<uint32> NextCoordinatorSerial{ 1 };
		return NextCoordinatorSerial.fetch_add(1, std::memory_order_relaxed);
	}

	/**
	 * Rebuilds Queue from the elements ShouldKeep accepts, keeping their queued order.
	 * TMpscQueue offers no iteration, so every element is dequeued and the kept ones re-enqueued;
	 * the caller guarantees that no producer enqueues in between.
	 */
	template<typename ElementType, typename FPredicate>
	void RetainQueuedIf(TMpscQueue<ElementType>& Queue, FPredicate&& ShouldKeep)
	{
		TArray<ElementType> KeptElements;
		ElementType Element;
		while (Queue.Dequeue(Element))
		{
			if (ShouldKeep(static_cast<const ElementType&>(Element)))
			{
				KeptElements.Add(MoveTemp(Element));
			}
		}
		for (ElementType& KeptElement : KeptElements)
		{
			Queue.Enqueue(MoveTemp(KeptElement));
		}
	}
} // namespace Private

FPhaseCoordinator::FPhaseCoordinator()
	: CoordinatorSerial(Private::MakeCoordinatorSerial())
{
	// Registered for the coordinator's whole lifetime rather than Initialize-to-Deinitialize: the FGCObject registration is lifetime-long too,
	// and phase state that roots objects from unloadable modules (seed processors, group classes) survives a Deinitialize -
	// the scrub has to keep pace with the roots.

	// Staged registration exists only for the veto: only the coordinator knows a phase is in flight, and
	// TypeInvalidation must not dead-mark indices an executing phase may still resolve.
	// The coordinator's own sweep is the manifest participant below, which parks locally.
	auto VetoStagedUnloadDuringPhase = [this](const EModuleUnloadStage Stage, const FModuleUnloadContext& Context)
	{
		// one read for both the veto and the log: where DO_CHECK is off, a phase end that broke OnPhaseEndInternal's
		// game-thread check can clear the member in between
		const int32 ExecutingPhaseIndex = CurrentPhaseIndex;
		if (Stage == EModuleUnloadStage::SafePoint && ExecutingPhaseIndex != INDEX_NONE)
		{
			Context.RequestSweepDeferral();

			UE_LOGF(LogMass, Log, "FPhaseCoordinator: module unload arrived during phase %ls;"
				" deferring the staged unload event to the phase boundary."
				, Phases.IsValidIndex(ExecutingPhaseIndex) ? *Phases[ExecutingPhaseIndex]->Name.ToString() : TEXT("<ended>"));
		}
	};

	UnloadParticipantHandle = ModuleElementLedger::RegisterUnloadParticipant(MoveTemp(VetoStagedUnloadDuringPhase)
		, TEXT("MassPhaseCoordinator"));

	auto ParkOrApplyUnloadManifest = [this](const FModuleUnloadContext&, const TSharedRef<const FModuleUnloadManifest>& Manifest)
	{
		// No eager half: every reader of the swept arrays either holds them already (the in-flight
		// Execute walk, the dispatched flat graph) or reads them only at phase start, after the quiet
		// point - there is no selection state to scrub ahead of the prune.
		if (CurrentPhaseIndex == INDEX_NONE)
		{
			// a re-served event (the boundary replay's manifest pass) can land here with an earlier
			// event still parked; fold it in so the ledger's parked-work bookkeeping is settled too
			if (ParkedUnloadManifest)
			{
				ParkedUnloadManifest->Merge(*Manifest);
				ApplyParkedUnloadSweep();
			}
			else
			{
				OnModulePackagesUnloaded(*Manifest);
			}
			return EModuleUnloadDisposition::Applied;
		}

		// park: a second event can land before the boundary, so merge rather than replace
		if (ParkedUnloadManifest)
		{
			ParkedUnloadManifest->Merge(*Manifest);
		}
		else
		{
			ParkedUnloadManifest = MakeUnique<FModuleUnloadManifest>(*Manifest);
		}
		// index copied for the log: where DO_CHECK is off, a phase end that broke OnPhaseEndInternal's
		// game-thread check can clear the member between the park decision above and this read
		const int32 ParkedPhaseIndex = CurrentPhaseIndex;
		UE_LOGF(LogMass, Log, "FPhaseCoordinator: module unload arrived during phase %ls;"
			" the processor prune is parked for the next quiet point (the phase boundary, or the pre-GC"
			" deadline for an off-game-thread boundary)."
			, Phases.IsValidIndex(ParkedPhaseIndex) ? *Phases[ParkedPhaseIndex]->Name.ToString() : TEXT("<ended>"));
		return EModuleUnloadDisposition::Parked;
	};

	// Hard bound: this sweep drops the references keeping the swept processors alive, so a parked prune must not cross the collection.
	// Mid-phase, the apply still runs, with the child slots cleared in place so a single-thread Execute walk over the pipeline survives.
	// Two legs it does not cover: a parallel phase's tasks and processing queue captured raw processor pointers at dispatch, and a phase whose
	// GroupClass is dying has its host replaced under the walk (see OnModulePackagesUnloaded).
	auto ApplyUnloadSweepAtDeadline = [this](const EModuleUnloadDeadline)
	{
		testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE
			, "Module-unload deadline reached while a phase is executing; applying the parked coordinator sweep regardless.");
		ApplyParkedUnloadSweep();
	};

	ManifestUnloadParticipantHandle = ModuleElementLedger::RegisterManifestUnloadParticipant(MoveTemp(ParkOrApplyUnloadManifest)
		, MoveTemp(ApplyUnloadSweepAtDeadline)
		, TEXT("MassPhaseCoordinatorSweep"));
}

FPhaseCoordinator::~FPhaseCoordinator()
{
	// Mirrors Deinitialize's cleanup: the entity manager's new-archetype event and the ledger registrations
	// capture a raw `this`, so a coordinator destroyed without a Deinitialize call tears both down here.
	// Deliberately no FlushDeferredSweep: the flush replays every participant's every stage, entity purges
	// included, and a destructor is no place for that - an event this coordinator vetoed and never flushed stays
	// latched for the ledger's pre-GC flush.
	// Invalidating the task lifetime first lets already-scheduled follow-up tasks tell the coordinator is gone.
	ScheduledTaskLifetime.Reset();
	ClearEntityManager();
	DropDeferredPhaseRequests();

	ModuleElementLedger::UnregisterUnloadParticipant(UnloadParticipantHandle);
	ModuleElementLedger::UnregisterUnloadParticipant(ManifestUnloadParticipantHandle);
}

void FPhaseCoordinator::RegisterPhases(TConstArrayView<FPhaseDescriptor> InPhases)
{
	// the same-shape branch below updates FPhaseState slots in place (name, seed processors, cycle markers),
	// state an in-flight phase execution reads - including the phase name the trace region is keyed on
	check(IsInGameThread());
	ensureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
		, TEXT("%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, chain execution in progress: %hs")
		, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no");

	// the base set's new seeds supersede the additions queued for it before; appended phases keep theirs.
	// Dropped only once the call is accepted, so a rejected reshape leaves the queue untouched.
	TArray<int32, TInlineAllocator<16>> BasePhaseIndices;
	for (int32 PhaseIndex = 0; PhaseIndex < NumBasePhases; ++PhaseIndex)
	{
		BasePhaseIndices.Add(PhaseIndex);
	}

	// the shape comparison is against the base set only -
	// phases appended with RegisterPhase live past the base indices and are not subject to base-set reconfiguration
	if (NumBasePhases != InPhases.Num())
	{
		// changing the phase set's shape is only supported while no phase carries live state - registered
		// delegates, issued handles, and dynamic-processor bookkeeping are index-bound and would silently
		// dangle otherwise, and in-flight completion lambdas capture FPhaseState addresses that Reset would free
		const bool bAnyLiveState = Phases.ContainsByPredicate(
			[](const TUniquePtr<FPhaseState>& PhaseState)
			{
				return PhaseState->PhaseProcessor != nullptr
					|| PhaseState->OnPhaseStart.IsBound() || PhaseState->OnPhaseEnd.IsBound();
			})
			|| DynamicProcessors.IsEmpty() == false
			|| HasPendingOperationsBesideSeedAppends(BasePhaseIndices);
		checkf(bAnyLiveState == false
			, TEXT("%hs: changing the number of registered phases (%d -> %d) is not supported ")
			TEXT("once any phase has a processor graph, bound delegates, or dynamic processors")
			, __FUNCTION__, NumBasePhases, InPhases.Num());
		// with DO_CHECK off this still must not proceed -
		// resetting the array would drop live phases and silently dangle every issued handle
		if (bAnyLiveState)
		{
			return;
		}
		DiscardPendingSeedProcessorAppends(BasePhaseIndices);

		// the new phase set invalidates all previously issued handles - their indices could silently land in the new range,
		// addressing a different phase.
		// Appended phases get dropped along with the base set: live ones (they always carry a processor graph host) are excluded by the check above,
		// so the only ones reaching this point went through Deinitialize, where dropping them with the rest is correct.
		CoordinatorSerial = Private::MakeCoordinatorSerial();

		// pending requests carry handles this call is about to invalidate, so they can never execute -
		// drop them here rather than letting the next drain report each one as a stale-handle failure
		DropDeferredPhaseRequests();

		Phases.Reset(InPhases.Num());
		GraphBuildStates.Reset(InPhases.Num());

		for (const FPhaseDescriptor& Descriptor : InPhases)
		{
			Phases.Add(MakeUnique<FPhaseState>(Descriptor));
			GraphBuildStates.Add(MakeUnique<FPhaseGraphBuildState>());
		}
		NumBasePhases = InPhases.Num();
	}
	else
	{
		DiscardPendingSeedProcessorAppends(BasePhaseIndices);

		// same shape: update the existing base slots in place, preserving registered OnPhaseStart/OnPhaseEnd delegates
		// and the pending dynamic-processor operations other than the base phases' seed additions, and leaving any appended phases untouched
		for (int32 PhaseIndex = 0; PhaseIndex < InPhases.Num(); ++PhaseIndex)
		{
			const FPhaseDescriptor& Descriptor = InPhases[PhaseIndex];
			FPhaseState& PhaseState = *Phases[PhaseIndex];
			PhaseState.Name = Descriptor.Name;
			PhaseState.SeedProcessors = Descriptor.SeedProcessors;
			PhaseState.GroupClass = Descriptor.GroupClass;
			PhaseState.WellKnownPhase = Descriptor.WellKnownPhase;
			PhaseState.bIsCycleStart = Descriptor.bIsCycleStart;
			PhaseState.bIsCycleEnd = Descriptor.bIsCycleEnd;
			PhaseState.bAllowParallelMode = Descriptor.bRunInParallelMode;
			PhaseState.bRunInParallelMode = Descriptor.bRunInParallelMode;
			PhaseState.bBoundaryFlushIsContractual = Descriptor.bBoundaryFlushIsContractual;
			GraphBuildStates[PhaseIndex]->Reset();
		}
	}

#if DO_ENSURE
	// diagnostic only - the batch's index-sequential handle promise leaves no room for rejecting individual entries.
	// Duplicate or none names break by-name lookups and collide on the processor host object names.
	for (int32 PhaseIndex = 0; PhaseIndex < Phases.Num(); ++PhaseIndex)
	{
		// tombstoned slots carry NAME_None by design - they are not registrations anymore
		if (Phases[PhaseIndex]->bIsTombstoned)
		{
			continue;
		}
		ensureMsgf(Phases[PhaseIndex]->Name.IsNone() == false, TEXT("%hs: phase %d registered without a name"), __FUNCTION__, PhaseIndex);
		for (int32 OtherIndex = PhaseIndex + 1; OtherIndex < Phases.Num(); ++OtherIndex)
		{
			ensureMsgf(Phases[PhaseIndex]->Name != Phases[OtherIndex]->Name || Phases[PhaseIndex]->Name.IsNone()
				|| Phases[OtherIndex]->bIsTombstoned
				, TEXT("%hs: phases %d and %d both registered under the name %s")
				, __FUNCTION__, PhaseIndex, OtherIndex, *Phases[PhaseIndex]->Name.ToString());
		}
	}
#endif // DO_ENSURE

	// null seed processors are not tolerated downstream (reference collection verify-fails on them).
	// Only the base slots need the scrub here - appended slots got theirs when RegisterPhase created them.
	for (int32 PhaseIndex = 0; PhaseIndex < InPhases.Num(); ++PhaseIndex)
	{
		const int32 NumNullSeeds = Phases[PhaseIndex]->SeedProcessors.RemoveAllSwap(
			[](const TObjectPtr<UMassProcessor>& Processor)
			{
				return !Processor;
			});
		ensureMsgf(NumNullSeeds == 0, TEXT("%hs: ignoring %d null entries among %s's seed processors")
			, __FUNCTION__, NumNullSeeds, *Phases[PhaseIndex]->Name.ToString());
	}

	int32 CycleStartCount = 0;
	int32 CycleEndCount = 0;
	for (const FPhaseDescriptor& Descriptor : InPhases)
	{
		CycleStartCount += Descriptor.bIsCycleStart ? 1 : 0;
		CycleEndCount += Descriptor.bIsCycleEnd ? 1 : 0;
	}
	ensureMsgf(CycleStartCount <= 1 && CycleEndCount <= 1 && (CycleStartCount > 0) == (CycleEndCount > 0)
		, TEXT("Cycle markers only work as a pair, with at most one phase carrying each (got %d starts / %d ends)")
		, CycleStartCount, CycleEndCount);
	// a lopsided marker set would wedge one of the pause-toggle directions (nothing to latch it), so only a
	// complete pair disables the every-phase-boundary fallback
	bAnyCycleMarkers = (CycleStartCount > 0) && (CycleEndCount > 0);
}

void FPhaseCoordinator::Initialize(UObject& InOwner, TConstArrayView<FPhaseDescriptor> InPhases
	, const EProcessorExecutionFlags InExecutionFlags)
{
	// note: a same-shape Initialize while running is a supported, game-thread-only operation (editor settings
	// changes reconfigure live phase managers this way); RegisterPhases guards the phase-count-changing case.
	// It is only supported BETWEEN phase executions though - the loop below replaces the phase processors, and
	// an async tail still executing the old composite would lose its only GC root.
	check(IsInGameThread());
	ensureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
		, TEXT("%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, chain execution in progress: %hs")
		, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no");

	Owner = &InOwner;
	ProcessorExecutionFlags = UE::Mass::Utils::DetermineProcessorExecutionFlagsForOwner(&InOwner, InExecutionFlags);

	RegisterPhases(InPhases);

	// a rejected shape change leaves the previously registered set in place (see RegisterPhases' live-state guard),
	// so the host-creation loop covers the base set that actually stands - NumBasePhases -
	// rather than the request: a larger rejected request must not run into the appended tail,
	// and a smaller one must not leave standing base phases hostless
	for (int32 PhaseIndex = 0; PhaseIndex < NumBasePhases; ++PhaseIndex)
	{
		CreatePhaseProcessorHost(*Phases[PhaseIndex], InOwner);
	}

	// phases appended with RegisterPhase are not part of the (re)configured base set -
	// they keep their live processor graph hosts (fresh ones only when a Deinitialize dropped them),
	// but their graphs still need a rebuild: the reconfigure may have changed ProcessorExecutionFlags, which bakes into the graphs.
	// NumBasePhases rather than InPhases.Num() on purpose: the two diverge when RegisterPhases rejected a shape change,
	// and the appended tail starts at the count that actually stands.
	for (int32 PhaseIndex = NumBasePhases; PhaseIndex < Phases.Num(); ++PhaseIndex)
	{
		// tombstoned slots stay dead - recreating their host here would resurrect a removed phase
		if (Phases[PhaseIndex]->bIsTombstoned)
		{
			continue;
		}
		if (Phases[PhaseIndex]->PhaseProcessor == nullptr)
		{
			CreatePhaseProcessorHost(*Phases[PhaseIndex], InOwner);
		}
		GraphBuildStates[PhaseIndex]->Reset();
	}

	bIsInitialized = true;
	bHasLoggedPhaseDeferral = false;
	bHasLoggedInlineDowngrade = false;
	bHasLoggedNullHostExecution = false;
	bHasLoggedPhaseCountWarning = false;
	bHasLoggedEdgeCountWarning = false;
	bHasLoggedGroupSizeWarning = false;
	DriverQueue = ENamedThreads::GameThread;
	if (ScheduledTaskLifetime.IsValid() == false)
	{
		ScheduledTaskLifetime = MakeShared<uint8>();
	}

	UE_LOGF(LogMass, Log, "FPhaseCoordinator::Initialize complete. bUseProcessingQueue=%ls"
		, UE::Mass::Tweakables::bUseProcessingQueue ? TEXT("true") : TEXT("false"));
}

void FPhaseCoordinator::CreatePhaseProcessorHost(FPhaseState& PhaseState, UObject& InOwner)
{
	UClass* GroupClass = PhaseState.GroupClass.Get();
	UMassCompositeProcessor* PhaseProcessor = NewObject<UMassCompositeProcessor>(&InOwner
		, GroupClass ? GroupClass : UMassCompositeProcessor::StaticClass()
		, *FString::Printf(TEXT("ProcessingPhase_%s"), *PhaseState.Name.ToString()));
	check(PhaseProcessor);
	PhaseState.PhaseProcessor = PhaseProcessor;

	UE_MASS_DEBUG_REDIRECT(PhaseProcessor, &InOwner);
	// stamped unconditionally: a custom phase's host carries the explicit MAX rather than inheriting UMassProcessor's class default,
	// so GetProcessingPhase consumers and debug output can tell it is not one of the well-known phases
	PhaseProcessor->SetProcessingPhase(PhaseState.WellKnownPhase);
	PhaseProcessor->SetGroupName(FName(FString::Printf(TEXT("%s Group"), *PhaseState.Name.ToString())));

#if WITH_MASSENTITY_DEBUG
	FStringOutputDevice Ar;
	PhaseProcessor->DebugOutputDescription(Ar);
	UE_MASS_DEBUG_LOGF(&InOwner, LogMass, Verbose, "Setting new group processor for phase %ls:\n%ls", *PhaseState.Name.ToString(), *Ar);
#endif // WITH_MASSENTITY_DEBUG
}

inline bool FPhaseCoordinator::ValidateAppendDescriptor(const FPhaseDescriptor& Descriptor) const
{
	// an ensure rather than a check for the thread contract: with the mid-phase window open, phase-event
	// delegates are legal append sites, and a driver running the completion path off the game thread must
	// get a diagnosed rejection while DO_ENSURE is on rather than growing the phase arrays off-thread
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(bIsInitialized && Owner.IsValid()
			, "%hs requires an initialized coordinator (with a live owner) - Initialize creates the state "
			"the appended phase's host needs, Deinitialize tears it down", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(Descriptor.Name.IsNone() == false
			, "%hs requires a valid phase name - by-name lookups, trace regions, and the processor host's object name key on it", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(FindPhaseByName(Descriptor.Name).IsValid() == false
			, "%hs: a phase named %ls is already registered", __FUNCTION__, *Descriptor.Name.ToString()))
	{
		return false;
	}
	if (!testableEnsureMsgf(Descriptor.bIsCycleStart == false && Descriptor.bIsCycleEnd == false
			, "%hs: appended phases cannot carry cycle markers - pause cycles belong to the base phase set", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(Descriptor.WellKnownPhase == EMassProcessingPhase::MAX
			, "%hs: appended phases cannot claim a well-known phase identity - the canonical phases already carry those", __FUNCTION__))
	{
		return false;
	}
	return true;
}

FPhaseHandle FPhaseCoordinator::RegisterPhase(const FPhaseDescriptor& Descriptor)
{
	// callable mid-phase and mid-drain: Phases and GraphBuildStates hold their elements behind stable pointers,
	// so state captured by the executing phase (async tails, the rebuild's build-state reference) survives the
	// growth, and the appended slot never enters the executing phase's own iteration or the current boundary's
	// request snapshot
	if (ValidateAppendDescriptor(Descriptor) == false)
	{
		return FPhaseHandle();
	}

	const int32 PhaseIndex = Phases.Num();
	FPhaseState& PhaseState = *Phases.Add_GetRef(MakeUnique<FPhaseState>(Descriptor));
	GraphBuildStates.Add(MakeUnique<FPhaseGraphBuildState>());

	// appends are meant for a handful of bespoke phases - a set this large points at something appending repeatedly
	constexpr int32 PhaseCountWarningThreshold = 64;
	if (Phases.Num() > PhaseCountWarningThreshold && bHasLoggedPhaseCountWarning == false)
	{
		bHasLoggedPhaseCountWarning = true;
		UE_LOGF(LogMass, Warning, "%hs: %d phases registered and counting. Logged once.", __FUNCTION__, Phases.Num());
	}

	// null seed processors are not tolerated downstream (reference collection verify-fails on them)
	const int32 NumNullSeeds = PhaseState.SeedProcessors.RemoveAllSwap([](const TObjectPtr<UMassProcessor>& Processor)
		{
			return !Processor;
		});
	ensureMsgf(NumNullSeeds == 0, TEXT("%hs: ignoring %d null entries among %s's seed processors")
		, __FUNCTION__, NumNullSeeds, *Descriptor.Name.ToString());

	CreatePhaseProcessorHost(PhaseState, *Owner.Get());

	return FPhaseHandle(PhaseIndex, CoordinatorSerial);
}

bool FPhaseCoordinator::RemovePhase(const FPhaseHandle Phase)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
			, "%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, chain execution in progress: %hs"
			, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no")
		|| !testableEnsureMsgf(IsValidHandle(Phase)
			, "%hs called with an invalid phase handle", __FUNCTION__)
		|| !testableEnsureMsgf(Phase.GetIndex() >= NumBasePhases
			, "%hs: base phases are not removable - only phases appended with RegisterPhase are", __FUNCTION__))
	{
		return false;
	}

	const int32 PhaseIndex = Phase.GetIndex();
	FPhaseState& PhaseState = *Phases[PhaseIndex];
	UE_LOGF(LogMass, Verbose, "%hs: removing phase %ls (slot %d)", __FUNCTION__, *PhaseState.Name.ToString(), PhaseIndex);

	// group registrations dissolve ahead of the tombstone: a removed member leaves its group, and a removed
	// group releases its members back to standalone execution
	if (PhaseState.OwningGroupIndex != INDEX_NONE)
	{
		// the tombstone below drops the member's own host, so its recreation is skipped
		LeaveGroupInternal(PhaseIndex, /*bRecreateMemberHost=*/false);
	}
	// iterated over a copy so termination does not hinge on the callee shrinking the live list
	for (const int32 MemberIndex : TArray<int32, TInlineAllocator<4>>(PhaseState.GroupMemberIndices))
	{
		LeaveGroupInternal(MemberIndex, /*bRecreateMemberHost=*/true, /*bEvictFromGroupHost=*/false);
	}

	// the phase's dynamic processors go with it - both the applied ones and the ones still queued.
	// The pending-op filter also keys on processor identity: the caller-supplied phase index of a queued
	// operation may diverge from the registered one (the apply paths re-derive it), and an op for a
	// just-stripped processor surviving on a divergent index would fail its checkf at the next phase start.
	TArray<const UMassProcessor*> StrippedProcessors;
	for (int32 Index = DynamicProcessors.Num() - 1; Index >= 0; --Index)
	{
		if (DynamicProcessorPhaseIndices[Index] == PhaseIndex)
		{
			StrippedProcessors.Add(DynamicProcessors[Index]);
			DynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			DynamicProcessorPhaseIndices.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
	Private::RetainQueuedIf(PendingDynamicProcessors, [PhaseIndex, &StrippedProcessors](const FDynamicProcessorOperation& Operation)
		{
			// a seed addition is no dynamic registration and its index is never re-derived, so only its target phase drops it
			const bool bKeyedByIdentity = Operation.Type != EDynamicProcessorOperationType::AppendSeed;
			return Operation.PhaseIndex != PhaseIndex
				&& (bKeyedByIdentity == false || StrippedProcessors.Contains(Operation.Processor.Get()) == false);
		});

	// deferred requests naming this phase - pending or enqueued later - discard quietly at execution time
	// with their signals resolved (see ExecuteDeferredRequest); discarding them here would re-order the
	// survivors against concurrent producers

	// splice ordering edges through the removed phase: its dependents (either direction) take its place in
	// every edge list that names it, so A->B->C collapses to A->C. With no list naming it, dependents stay
	// registered but stop auto-executing. Contracting an acyclic node cannot create a cycle.
	{
		TArray<int32, TInlineAllocator<4>> Dependents = PhaseState.BeforePhases;
		for (const int32 Dependent : PhaseState.AfterPhases)
		{
			Dependents.AddUnique(Dependent);
		}
		for (const TUniquePtr<FPhaseState>& OtherState : Phases)
		{
			for (TArray<int32, TInlineAllocator<4>>* EdgeList : { &OtherState->BeforePhases, &OtherState->AfterPhases })
			{
				const int32 EdgeIndex = EdgeList->IndexOfByKey(PhaseIndex);
				if (EdgeIndex != INDEX_NONE)
				{
					// dependents take the removed phase's position - the list order is the execution order.
					// A dependent already in the list keeps its single entry (duplicates are never valid edges).
					EdgeList->RemoveAt(EdgeIndex);
					int32 InsertAt = EdgeIndex;
					for (const int32 Dependent : Dependents)
					{
						if (EdgeList->Contains(Dependent) == false)
						{
							EdgeList->Insert(Dependent, InsertAt++);
						}
					}
				}
			}
		}
		PhaseState.BeforePhases.Reset();
		PhaseState.AfterPhases.Reset();
	}

	PhaseState.Tombstone();
	GraphBuildStates[PhaseIndex]->Reset();

	return true;
}

bool FPhaseCoordinator::ValidateGroupMember(const FPhaseHandle Member) const
{
	if (!testableEnsureMsgf(IsValidHandle(Member)
			, "%hs called with an invalid phase handle", __FUNCTION__))
	{
		return false;
	}
	const FPhaseState& MemberState = *Phases[Member.GetIndex()];
	if (!testableEnsureMsgf(Member.GetIndex() >= NumBasePhases
			, "%hs: base phases cannot join groups - their tick functions own their boundary semantics", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(MemberState.bIsGroup == false
			, "%hs: %ls is a group - groups cannot nest", __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	if (!testableEnsureMsgf(MemberState.OwningGroupIndex == INDEX_NONE
			, "%hs: %ls already belongs to a group - a phase belongs to at most one", __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	if (!testableEnsureMsgf(MemberState.bAllowParallelMode
			, "%hs: %ls is registered single-threaded - it would serialize the whole group's queue. Keep it standalone "
			"and order it against the group instead", __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	if (!testableEnsureMsgf(MemberState.bBoundaryFlushIsContractual == false
			, "%hs: %ls declares its boundary flush contractual - inside a group commands flush once, at the group "
			"boundary", __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	if (!testableEnsureMsgf(MemberState.GroupClass.Get() == nullptr
			, "%hs: %ls registered a custom host class - the group's plain host would silently replace it while grouped"
			, __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	bool bHasEdges = MemberState.BeforePhases.Num() > 0 || MemberState.AfterPhases.Num() > 0;
	for (int32 PhaseIndex = 0; PhaseIndex < Phases.Num() && bHasEdges == false; ++PhaseIndex)
	{
		bHasEdges = Phases[PhaseIndex]->BeforePhases.Contains(Member.GetIndex())
			|| Phases[PhaseIndex]->AfterPhases.Contains(Member.GetIndex());
	}
	if (!testableEnsureMsgf(bHasEdges == false
			, "%hs: %ls carries ordering edges - remove them first; grouped phases can be neither subjects nor anchors"
			, __FUNCTION__, *MemberState.Name.ToString()))
	{
		return false;
	}
	return true;
}

FPhaseHandle FPhaseCoordinator::RegisterPhaseGroup(TConstArrayView<FPhaseHandle> Members, const FName GroupName)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
			, "%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, "
			"chain execution in progress: %hs"
			, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no")
		|| !testableEnsureMsgf(bIsInitialized && Owner.IsValid()
			, "%hs requires an initialized coordinator (with a live owner) - the group's slot needs a processor host", __FUNCTION__)
		|| !testableEnsureMsgf(Members.Num() > 0
			, "%hs requires at least one member - a group may become empty later through RemovePhaseFromGroup, "
			"but cannot be created empty", __FUNCTION__))
	{
		return FPhaseHandle();
	}

	TMap<const UClass*, int32> SeedClassToMember;
	TMap<FName, int32> ExecutionGroupNameToMember;
	TArray<FName, TInlineAllocator<2>> SpanningExecutionGroupNames;
	for (int32 MemberOrdinal = 0; MemberOrdinal < Members.Num(); ++MemberOrdinal)
	{
		const FPhaseHandle Member = Members[MemberOrdinal];
		if (ValidateGroupMember(Member) == false
			|| !testableEnsureMsgf(Members.Slice(0, MemberOrdinal).Contains(Member) == false
				, "%hs: duplicate member handle at position %d", __FUNCTION__, MemberOrdinal))
		{
			return FPhaseHandle();
		}

		for (const TObjectPtr<UMassProcessor>& Seed : Phases[Member.GetIndex()]->SeedProcessors)
		{
			// the merged graph build deduplicates runtime copies by exact class regardless of ShouldAllowMultipleInstances
			const int32* OwnerOrdinal = SeedClassToMember.Find(Seed->GetClass());
			const bool bSeedClassUnclaimed = (OwnerOrdinal == nullptr || *OwnerOrdinal == MemberOrdinal);
			if (!testableEnsureMsgf(bSeedClassUnclaimed
					, "%hs: seed processor class %ls appears in two members - the group's merged graph would drop "
					"all but one instance", __FUNCTION__, *Seed->GetClass()->GetName()))
			{
				return FPhaseHandle();
			}
			SeedClassToMember.Add(Seed->GetClass(), MemberOrdinal);

			const FName ExecutionGroupName = Seed->GetExecutionOrder().ExecuteInGroup;
			if (ExecutionGroupName.IsNone() == false)
			{
				const int32* NameOwnerOrdinal = ExecutionGroupNameToMember.Find(ExecutionGroupName);
				if (NameOwnerOrdinal && *NameOwnerOrdinal != MemberOrdinal)
				{
					// logged only once the formation succeeds - a rejected one has no group to warn about
					SpanningExecutionGroupNames.AddUnique(ExecutionGroupName);
				}
				ExecutionGroupNameToMember.Add(ExecutionGroupName, MemberOrdinal);
			}
		}
	}

	FPhaseDescriptor GroupDescriptor;
	GroupDescriptor.Name = GroupName;
	const FPhaseHandle GroupHandle = RegisterPhase(GroupDescriptor);
	if (GroupHandle.IsValid() == false)
	{
		return FPhaseHandle();
	}

	FPhaseState& GroupState = *Phases[GroupHandle.GetIndex()];
	GroupState.bIsGroup = true;
	for (const FPhaseHandle Member : Members)
	{
		GroupState.GroupMemberIndices.Add(Member.GetIndex());
		Phases[Member.GetIndex()]->OwningGroupIndex = GroupHandle.GetIndex();
	}

	for (const FName SpanningName : SpanningExecutionGroupNames)
	{
		UE_LOGF(LogMass, Warning, "%hs: ExecuteInGroup name %ls spans members of group %ls - name-based "
			"ordering resolves over the merged graph, so edges against it will span members."
			, __FUNCTION__, *SpanningName.ToString(), *GroupName.ToString());
	}

	WarnOnSuspiciousGroupSize(GroupState, __FUNCTION__);

	UE_LOGF(LogMass, Log, "%hs: group %ls formed with %d members", __FUNCTION__, *GroupName.ToString(), Members.Num());
	return GroupHandle;
}

void FPhaseCoordinator::WarnOnSuspiciousGroupSize(const FPhaseState& GroupState, const ANSICHAR* CallerName)
{
	// merged graph builds cost quadratically in the merged processor count, and any member's dirt re-solves the
	// whole graph - a set this large points at grouping used as a default rather than a targeted overlap
	constexpr int32 MemberCountWarningThreshold = 16;
	if (GroupState.GroupMemberIndices.Num() > MemberCountWarningThreshold && bHasLoggedGroupSizeWarning == false)
	{
		bHasLoggedGroupSizeWarning = true;
		UE_LOGF(LogMass, Warning, "%hs: group %ls holds %d members. Logged once.", CallerName
			, *GroupState.Name.ToString(), GroupState.GroupMemberIndices.Num());
	}
}

void FPhaseCoordinator::LeaveGroupInternal(const int32 MemberIndex, const bool bRecreateMemberHost, const bool bEvictFromGroupHost)
{
	FPhaseState& MemberState = *Phases[MemberIndex];
	const int32 GroupIndex = MemberState.OwningGroupIndex;
	check(GroupIndex != INDEX_NONE);
	// the member's processors leave the group's live host here, while the membership arrays still describe them;
	// a dissolving group skips this - its host is about to be tombstoned wholesale
	if (bEvictFromGroupHost)
	{
		EvictMemberFromGroupHost(GroupIndex, MemberIndex);
	}
	const int32 NumRemoved = Phases[GroupIndex]->GroupMemberIndices.Remove(MemberIndex);
	checkf(Phases[GroupIndex]->bIsGroup && NumRemoved == 1
		, TEXT("Group/member reciprocity broken: slot %d is not a group, or does not list member %d exactly once."), GroupIndex, MemberIndex);
	MemberState.OwningGroupIndex = INDEX_NONE;
	// the member's standalone graph went stale while the group absorbed its dirty signals - and its host kept
	// the children it had when it joined, unregistrations and refreshes included, so it needs the fresh-host
	// route, not just a build-state reset.
	// A caller about to tombstone the member skips the host
	if (bRecreateMemberHost)
	{
		RecreateHostAndResetBuild(MemberIndex);
	}
	else
	{
		GraphBuildStates[MemberIndex]->Reset();
	}
}

void FPhaseCoordinator::RecreateHostAndResetBuild(const int32 PhaseIndex)
{
	FPhaseState& PhaseState = *Phases[PhaseIndex];
	GraphBuildStates[PhaseIndex]->Reset();
	// the queue's cached processors are raw pointers rooted only by the host being dropped
	PhaseState.ProcessingQueue.SetProcessors(TConstArrayView<UMassProcessor*>());
	if (bIsInitialized && Owner.IsValid())
	{
		CreatePhaseProcessorHost(PhaseState, *Owner.Get());
	}
	else
	{
		// no live owner to recreate against; a null host is the defined degraded state, and Initialize
		// recreates hosts only when they are null
		PhaseState.PhaseProcessor = nullptr;
	}
}

bool FPhaseCoordinator::UnregisterPhaseGroup(const FPhaseHandle Group)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(IsGroupHandle(Group)
			, "%hs called with a handle that names no live group", __FUNCTION__))
	{
		return false;
	}
	// the busy-window validation is RemovePhase's
	return RemovePhase(Group);
}

bool FPhaseCoordinator::AddPhaseToGroup(const FPhaseHandle Group, const FPhaseHandle Phase)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
			, "%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, "
			"chain execution in progress: %hs"
			, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no")
		|| !testableEnsureMsgf(IsGroupHandle(Group)
			, "%hs called with a handle that names no live group", __FUNCTION__)
		|| ValidateGroupMember(Phase) == false)
	{
		return false;
	}

	FPhaseState& GroupState = *Phases[Group.GetIndex()];
	FPhaseState& NewMemberState = *Phases[Phase.GetIndex()];
	{
		TArray<UMassProcessor*, TInlineAllocator<4>> CandidateSeeds(NewMemberState.SeedProcessors);
		if (ValidateSeedClassesAgainstGroup(Group.GetIndex(), CandidateSeeds, /*IgnoredIndex=*/INDEX_NONE, __FUNCTION__) == false)
		{
			return false;
		}
	}

	// the same cross-member ExecuteInGroup diagnostic RegisterPhaseGroup gives a formation, deduplicated per name
	TArray<FName, TInlineAllocator<2>> WarnedNames;
	for (const TObjectPtr<UMassProcessor>& Seed : NewMemberState.SeedProcessors)
	{
		const FName ExecutionGroupName = Seed->GetExecutionOrder().ExecuteInGroup;
		if (ExecutionGroupName.IsNone() || WarnedNames.Contains(ExecutionGroupName))
		{
			continue;
		}
		bool bSpansParticipants = GroupState.SeedProcessors.ContainsByPredicate(
			[ExecutionGroupName](const TObjectPtr<UMassProcessor>& OtherSeed)
			{
				return OtherSeed->GetExecutionOrder().ExecuteInGroup == ExecutionGroupName;
			});
		for (int32 MemberOrdinal = 0; bSpansParticipants == false && MemberOrdinal < GroupState.GroupMemberIndices.Num(); ++MemberOrdinal)
		{
			bSpansParticipants = Phases[GroupState.GroupMemberIndices[MemberOrdinal]]->SeedProcessors.ContainsByPredicate(
				[ExecutionGroupName](const TObjectPtr<UMassProcessor>& OtherSeed)
				{
					return OtherSeed->GetExecutionOrder().ExecuteInGroup == ExecutionGroupName;
				});
		}
		if (bSpansParticipants)
		{
			WarnedNames.Add(ExecutionGroupName);
			UE_LOGF(LogMass, Warning, "%hs: ExecuteInGroup name %ls spans members of group %ls - name-based "
				"ordering resolves over the merged graph, so edges against it will span members."
				, __FUNCTION__, *ExecutionGroupName.ToString(), *GroupState.Name.ToString());
		}
	}

	GroupState.GroupMemberIndices.Add(Phase.GetIndex());
	NewMemberState.OwningGroupIndex = Group.GetIndex();
	GraphBuildStates[Group.GetIndex()]->bProcessorsNeedRebuild = true;
	WarnOnSuspiciousGroupSize(GroupState, __FUNCTION__);
	return true;
}

bool FPhaseCoordinator::RemovePhaseFromGroup(const FPhaseHandle Group, const FPhaseHandle Phase)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
			, "%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, "
			"chain execution in progress: %hs"
			, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no")
		|| !testableEnsureMsgf(bIsInitialized && Owner.IsValid()
			, "%hs requires an initialized coordinator (with a live owner) - the removal recreates the member's processor host"
			, __FUNCTION__)
		|| !testableEnsureMsgf(IsGroupHandle(Group)
			, "%hs called with a handle that names no live group", __FUNCTION__)
		|| !testableEnsureMsgf(IsValidHandle(Phase) && Phases[Phase.GetIndex()]->OwningGroupIndex == Group.GetIndex()
			, "%hs: the phase is not a member of the given group", __FUNCTION__))
	{
		return false;
	}

	LeaveGroupInternal(Phase.GetIndex());
	return true;
}

bool FPhaseCoordinator::IsGroupHandle(const FPhaseHandle Handle) const
{
	return IsValidHandle(Handle) && Phases[Handle.GetIndex()]->bIsGroup;
}

FPhaseHandle FPhaseCoordinator::GetOwningGroup(const FPhaseHandle Phase) const
{
	return IsGroupedMemberHandle(Phase)
		? FPhaseHandle(Phases[Phase.GetIndex()]->OwningGroupIndex, CoordinatorSerial)
		: FPhaseHandle();
}

inline bool FPhaseCoordinator::ValidateSeedReplacement(const FPhaseHandle Phase) const
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
			, "%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, chain execution in progress: %hs"
			, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no"))
	{
		return false;
	}
	if (!testableEnsureMsgf(bIsInitialized && Owner.IsValid()
			, "%hs requires an initialized coordinator (with a live owner) - the replacement recreates the phase's processor host", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(IsValidHandle(Phase)
			, "%hs called with an invalid phase handle", __FUNCTION__))
	{
		return false;
	}
	if (!testableEnsureMsgf(Phase.GetIndex() >= NumBasePhases
			, "%hs: base phases get their seeds from Initialize - only phases appended with RegisterPhase are accepted", __FUNCTION__))
	{
		return false;
	}
	return true;
}

bool FPhaseCoordinator::SetPhaseSeedProcessors(const FPhaseHandle Phase, TConstArrayView<UMassProcessor*> SeedProcessors)
{
	if (ValidateSeedReplacement(Phase) == false)
	{
		return false;
	}

	const int32 PhaseIndex = Phase.GetIndex();
	FPhaseState& PhaseState = *Phases[PhaseIndex];

	// grouped participants - members and the group slot itself, whose own seeds merge into the graph too - are
	// held to the formation-time collision rule (same rejection as RegisterPhaseGroup)
	const int32 CollisionGroupIndex = PhaseState.bIsGroup ? PhaseIndex : PhaseState.OwningGroupIndex;
	if (CollisionGroupIndex != INDEX_NONE
		&& ValidateSeedClassesAgainstGroup(CollisionGroupIndex, SeedProcessors, /*IgnoredIndex=*/PhaseIndex, __FUNCTION__) == false)
	{
		return false;
	}

	// every old seed's runtime copy in a shared group host needs targeted eviction - the reuse-based rebuild
	// would re-adopt it (a surviving class's copy still carries the old instance's configuration), while the
	// fresh-host route would destroy sibling members' instances.
	// The rebuild re-creates copies from the new seeds.
	TArray<const UClass*, TInlineAllocator<4>> ReplacedSeedClasses;
	if (CollisionGroupIndex != INDEX_NONE)
	{
		for (const TObjectPtr<UMassProcessor>& OldSeed : PhaseState.SeedProcessors)
		{
			ReplacedSeedClasses.AddUnique(OldSeed->GetClass());
		}
	}

	// the replacement supersedes the additions queued before it
	DiscardPendingSeedProcessorAppends(MakeArrayView(&PhaseIndex, 1));

	PhaseState.SeedProcessors.Reset(SeedProcessors.Num());
	int32 NumNullSeeds = 0;
	for (UMassProcessor* SeedProcessor : SeedProcessors)
	{
		// null seed processors are not tolerated downstream (reference collection verify-fails on them)
		if (SeedProcessor)
		{
			PhaseState.SeedProcessors.Add(SeedProcessor);
		}
		else
		{
			++NumNullSeeds;
		}
	}
	ensureMsgf(NumNullSeeds == 0, TEXT("%hs: ignoring %d null entries among %s's replacement seed processors")
		, __FUNCTION__, NumNullSeeds, *PhaseState.Name.ToString());

	if (PhaseState.bIsGroup)
	{
		// the slot's host also carries the members' processors, so removals land through targeted eviction
		// rather than the fresh-host route
		EvictSeedClassesFromGroupHost(PhaseIndex, ReplacedSeedClasses);
	}
	else
	{
		// mirrors a base phase's Initialize-time reconfigure (fresh host, reset build state);
		// graph rebuilds start from the host's existing children, so seed removal only lands through a fresh host
		RecreateHostAndResetBuild(PhaseIndex);

		// the graph these seeds execute through is the owning group's; its host is shared with the sibling
		// members, so only the dropped classes get evicted, and the dirty flag carries the additions
		if (PhaseState.OwningGroupIndex != INDEX_NONE)
		{
			EvictSeedClassesFromGroupHost(PhaseState.OwningGroupIndex, ReplacedSeedClasses);
		}
	}

	return true;
}

bool FPhaseCoordinator::ValidateSeedClassesAgainstGroup(const int32 GroupIndex, TConstArrayView<UMassProcessor*> CandidateSeeds
	, const int32 IgnoredIndex, const ANSICHAR* CallerName) const
{
	TArray<int32, TInlineAllocator<8>> ParticipantIndices;
	if (GroupIndex != IgnoredIndex)
	{
		// the group slot's own seeds merge into the graph like any member's
		ParticipantIndices.Add(GroupIndex);
	}
	for (const int32 MemberIndex : Phases[GroupIndex]->GroupMemberIndices)
	{
		if (MemberIndex != IgnoredIndex)
		{
			ParticipantIndices.Add(MemberIndex);
		}
	}

	for (const UMassProcessor* Candidate : CandidateSeeds)
	{
		if (Candidate == nullptr)
		{
			continue;
		}
		for (const int32 ParticipantIndex : ParticipantIndices)
		{
			const bool bClassCollides = Phases[ParticipantIndex]->SeedProcessors.ContainsByPredicate(
				[CandidateClass = Candidate->GetClass()](const TObjectPtr<UMassProcessor>& OtherSeed)
				{
					return OtherSeed->GetClass() == CandidateClass;
				});
			if (!testableEnsureMsgf(bClassCollides == false
					, "%hs: seed processor class %ls already seeds %ls - the group's merged graph would drop "
					"all but one instance", CallerName, *Candidate->GetClass()->GetName(), *Phases[ParticipantIndex]->Name.ToString()))
			{
				return false;
			}
		}
	}
	return true;
}

void FPhaseCoordinator::EvictFromGroupHost(const int32 GroupIndex, TFunctionRef<bool(const UMassProcessor*)> IsEvictable)
{
	FPhaseGraphBuildState& GroupBuildState = *GraphBuildStates[GroupIndex];
	GroupBuildState.bProcessorsNeedRebuild = true;

	UMassCompositeProcessor* GroupHost = Phases[GroupIndex]->PhaseProcessor;
	if (GroupHost == nullptr)
	{
		return;
	}

	TArray<const UMassProcessor*, TInlineAllocator<4>> ChildrenToRemove;
	for (UMassProcessor* Child : GroupHost->GetChildProcessorsView())
	{
		if (Child && IsEvictable(Child))
		{
			ChildrenToRemove.Add(Child);
		}
	}
	if (ChildrenToRemove.Num() > 0)
	{
		for (const UMassProcessor* Child : ChildrenToRemove)
		{
			GroupHost->RemoveChildProcessor(Child);
		}
		// the queue's cached raw pointers lose their rooting host slots with the removal
		Phases[GroupIndex]->ProcessingQueue.SetProcessors(TConstArrayView<UMassProcessor*>());
	}

	// pruned copies would get merged back into the candidate set at the next build
	GroupBuildState.LastResult.PrunedProcessors.RemoveAllSwap(
		[&IsEvictable](const TObjectPtr<UMassProcessor>& Processor)
		{
			return Processor && IsEvictable(Processor);
		});
}

void FPhaseCoordinator::EvictSeedClassesFromGroupHost(const int32 GroupIndex, TConstArrayView<const UClass*> SeedClasses)
{
	if (SeedClasses.IsEmpty())
	{
		GraphBuildStates[GroupIndex]->bProcessorsNeedRebuild = true;
		return;
	}
	// registered dynamic instances may legally share a class with a seed - only the seeds' runtime copies go
	EvictFromGroupHost(GroupIndex, [this, &SeedClasses](const UMassProcessor* Processor)
		{
			return SeedClasses.Contains(Processor->GetClass()) && DynamicProcessors.Contains(Processor) == false;
		});
}

void FPhaseCoordinator::EvictMemberFromGroupHost(const int32 GroupIndex, const int32 MemberIndex)
{
	TArray<const UClass*, TInlineAllocator<4>> SeedClasses;
	for (const TObjectPtr<UMassProcessor>& Seed : Phases[MemberIndex]->SeedProcessors)
	{
		SeedClasses.AddUnique(Seed->GetClass());
	}
	// the member's dynamics leave by identity: once its OwningGroupIndex clears, the group's build no longer
	// gathers them, so copies surviving in the host would run in the group's graph and the member's both
	TArray<const UMassProcessor*, TInlineAllocator<4>> DynamicInstances;
	for (int32 Index = 0; Index < DynamicProcessors.Num(); ++Index)
	{
		if (DynamicProcessorPhaseIndices[Index] == MemberIndex)
		{
			DynamicInstances.Add(DynamicProcessors[Index]);
		}
	}
	EvictFromGroupHost(GroupIndex, [this, &SeedClasses, &DynamicInstances](const UMassProcessor* Processor)
		{
			return DynamicInstances.Contains(Processor)
				|| (SeedClasses.Contains(Processor->GetClass()) && DynamicProcessors.Contains(Processor) == false);
		});
}

void FPhaseCoordinator::FPhaseState::Tombstone()
{
	OnPhaseStart.Clear();
	OnPhaseEnd.Clear();
	SeedProcessors.Reset();
	GroupClass = nullptr;
	PhaseProcessor = nullptr;
	// the processing queue's cached processors are raw pointers rooted only by the host - clear them with it
	ProcessingQueue.SetProcessors(TConstArrayView<UMassProcessor*>());
	Name = NAME_None;
	// group registrations are the caller's to dissolve before tombstoning (see RemovePhase); cleared here so a
	// dead slot can never present as a group or a member
	GroupMemberIndices.Reset();
	OwningGroupIndex = INDEX_NONE;
	bIsGroup = false;
	bIsTombstoned = true;
}

bool FPhaseCoordinator::WouldOrderingCycle(const int32 SubjectIndex, const int32 AnchorIndex) const
{
	// executing the subject triggers everything in its edge lists, transitively - a path back to the anchor
	// means the new edge would make the anchor trigger itself.
	// The early-outs and inline allocators keep the common cases (an edge-less phase, a small graph) off the
	// heap - the boundary drain runs this once per drained request.
	if (SubjectIndex == AnchorIndex)
	{
		return true;
	}
	if (Phases[SubjectIndex]->BeforePhases.IsEmpty() && Phases[SubjectIndex]->AfterPhases.IsEmpty())
	{
		return false;
	}
	TArray<int32, TInlineAllocator<16>> Pending;
	TArray<bool, TInlineAllocator<64>> Visited;
	Visited.SetNumZeroed(Phases.Num());
	Pending.Add(SubjectIndex);
	while (Pending.Num() > 0)
	{
		const int32 Index = Pending.Pop(EAllowShrinking::No);
		if (Index == AnchorIndex)
		{
			return true;
		}
		if (Visited[Index])
		{
			continue;
		}
		Visited[Index] = true;
		Pending.Append(Phases[Index]->BeforePhases);
		Pending.Append(Phases[Index]->AfterPhases);
	}
	return false;
}

bool FPhaseCoordinator::AddPhaseOrdering(const FPhaseHandle Subject, const EPhaseOrdering Ordering, const FPhaseHandle Anchor)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(IsValidHandle(Subject) && IsValidHandle(Anchor)
			, "%hs called with an invalid phase handle", __FUNCTION__)
		|| !testableEnsureMsgf(Subject.GetIndex() >= NumBasePhases
			, "%hs: base phases cannot be ordering subjects - their tick functions already drive them, an edge would run them twice", __FUNCTION__)
		|| !testableEnsureMsgf(Subject != Anchor
			, "%hs: a phase cannot be ordered against itself", __FUNCTION__)
		|| !testableEnsureMsgf(IsGroupedMemberHandle(Subject) == false && IsGroupedMemberHandle(Anchor) == false
			, "%hs: grouped phases carry no ordering edges - a member neither executes standalone (subject) nor reaches "
			"a boundary of its own (anchor). Order against the group's handle instead", __FUNCTION__))
	{
		return false;
	}

	TArray<int32, TInlineAllocator<4>>& EdgeList = Ordering == EPhaseOrdering::Before
		? Phases[Anchor.GetIndex()]->BeforePhases
		: Phases[Anchor.GetIndex()]->AfterPhases;
	if (!testableEnsureMsgf(EdgeList.Contains(Subject.GetIndex()) == false
			, "%hs: the edge already exists", __FUNCTION__)
		|| !testableEnsureMsgf(WouldOrderingCycle(Subject.GetIndex(), Anchor.GetIndex()) == false
			, "%hs: rejected - the edge would make phase %ls trigger itself, directly or transitively"
			, __FUNCTION__, *Phases[Anchor.GetIndex()]->Name.ToString()))
	{
		return false;
	}

	EdgeList.Add(Subject.GetIndex());

	// edges are meant to wire a handful of bespoke phases - a count this large points at something adding per frame
	constexpr int32 EdgeCountWarningThreshold = 64;
	if (bHasLoggedEdgeCountWarning == false)
	{
		int32 TotalEdges = 0;
		for (const TUniquePtr<FPhaseState>& PhaseState : Phases)
		{
			TotalEdges += PhaseState->BeforePhases.Num() + PhaseState->AfterPhases.Num();
		}
		if (TotalEdges > EdgeCountWarningThreshold)
		{
			bHasLoggedEdgeCountWarning = true;
			UE_LOGF(LogMass, Warning, "%hs: %d ordering edges registered and counting. Logged once.", __FUNCTION__, TotalEdges);
		}
	}
	return true;
}

bool FPhaseCoordinator::RemovePhaseOrdering(const FPhaseHandle Subject, const EPhaseOrdering Ordering, const FPhaseHandle Anchor)
{
	if (!testableEnsureMsgf(IsInGameThread()
			, "%hs is a game-thread operation - the coordinator's phase set is game-thread state", __FUNCTION__)
		|| !testableEnsureMsgf(IsValidHandle(Subject) && IsValidHandle(Anchor)
			, "%hs called with an invalid phase handle", __FUNCTION__))
	{
		return false;
	}

	TArray<int32, TInlineAllocator<4>>& EdgeList = Ordering == EPhaseOrdering::Before
		? Phases[Anchor.GetIndex()]->BeforePhases
		: Phases[Anchor.GetIndex()]->AfterPhases;
	const int32 EdgeIndex = EdgeList.IndexOfByKey(Subject.GetIndex());
	if (!testableEnsureMsgf(EdgeIndex != INDEX_NONE, "%hs: no such edge", __FUNCTION__))
	{
		return false;
	}
	// RemoveAt, not RemoveAtSwap - the list order is the execution order
	EdgeList.RemoveAt(EdgeIndex);
	return true;
}

void FPhaseCoordinator::ExecuteAttachedPhases(TArray<int32, TInlineAllocator<4>> SubjectIndices, const float DeltaTime)
{
	// the guard keeps chain members' boundaries from draining ad-hoc requests (nothing may run between a
	// before-member and its anchor's graph) and makes the mutators reject as they would mid-phase
	TGuardValue<bool> ChainGuard(bIsExecutingAttachedPhases, true);
	for (const int32 SubjectIndex : SubjectIndices)
	{
		// edge lists never name tombstones (RemovePhase splices them away); a hit here means that broke
		if (!ensureMsgf(Phases.IsValidIndex(SubjectIndex) && Phases[SubjectIndex]->bIsTombstoned == false
			, TEXT("%hs: skipping an ordering edge naming a removed phase (slot %d)"), __FUNCTION__, SubjectIndex))
		{
			continue;
		}
		// the drain's reachability routing is a time-of-check test; an edge added while the boundary phase
		// unwinds (AddPhaseOrdering is legal mid-phase) can re-open the nesting between that check and this
		// read, so the check repeats here and such a member executes from a follow-up task instead
		if (DrainBoundaryPhaseIndex != INDEX_NONE && WouldOrderingCycle(SubjectIndex, DrainBoundaryPhaseIndex))
		{
			DispatchFollowUpRequest(FDeferredPhaseRequest(FPhaseHandle(SubjectIndex, CoordinatorSerial), nullptr, DriverQueue), DeltaTime);
			continue;
		}
		const FGraphEventRef CompletionEvent = FGraphEvent::CreateGraphEvent();
		ExecutePhaseInternal(FPhaseHandle(SubjectIndex, CoordinatorSerial), DeltaTime, CompletionEvent
			, DriverQueue, /*bForceInlineExecution=*/true);
		CompletionEvent->DispatchSubsequents();
	}
}

void FPhaseCoordinator::Deinitialize()
{
	// deinitializing mid-phase would clear state in-flight completion lambdas still use - and it is what the
	// shape-change guard in RegisterPhases relies on to equate "live state" with "potentially in flight"
	check(IsInGameThread());
	ensureMsgf(CurrentPhaseIndex == INDEX_NONE && bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false
		, TEXT("%hs called while the coordinator is busy - executing phase index: %d, boundary drain in progress: %hs, chain execution in progress: %hs")
		, __FUNCTION__, CurrentPhaseIndex, bIsDrainingDeferredPhaseRequests ? "yes" : "no", bIsExecutingAttachedPhases ? "yes" : "no");
	// Reset ahead of the flush below: the replay re-checks this coordinator's SafePoint veto, and the deferral
	// latch is process-wide - the flush must see a quiescent coordinator rather than carry the veto across the
	// teardown.
	CurrentPhaseIndex = INDEX_NONE;
#if UE_MASS_TRACE_ENABLED
	bCurrentPhaseTraced = false;
#endif // UE_MASS_TRACE_ENABLED

	// Before anything is torn down: the coordinator's own parked prune applies now that the index is cleared, and
	// an unload event deferred at SafePoint has to replay while the arrays below still hold the GC-visible
	// references its sweep exists to drop.
	TryApplyParkedUnloadSweep();
	ModuleElementLedger::FlushDeferredSweep();

	if (ParkedUnloadManifest)
	{
		// only reachable where the IsInGameThread check above is compiled out: TryApplyParkedUnloadSweep skips an off-game-thread Deinitialize
		UE_LOGF(LogMass, Warning, "FPhaseCoordinator::Deinitialize: forfeiting a parked unload manifest (event serial %llu);"
			" the processor arrays are being emptied wholesale.", ParkedUnloadManifest->EventSerial);
		ParkedUnloadManifest.Reset();
	}

	// disarm execution and unbind from the entity manager first - the phase processors are going away, so a
	// late ExecutePhase call must turn into a no-op rather than reach a null processor
	ClearEntityManager();

	for (const TUniquePtr<FPhaseState>& PhaseState : Phases)
	{
		PhaseState->PhaseProcessor = nullptr;
	}

	for (const TUniquePtr<FPhaseGraphBuildState>& GraphBuildState : GraphBuildStates)
	{
		GraphBuildState->Reset();
	}

	DynamicProcessors.Reset();
	DynamicProcessorPhaseIndices.Reset();
	RemovedDynamicProcessors.Reset();

	// manually deque the pending operations, since there's no guarantee that this
	// FPhaseCoordinator instance is getting destroyed right after this call
	FDynamicProcessorOperation DummyElement;
	while (PendingDynamicProcessors.Dequeue(DummyElement))
	{
		// empty on purpose
	}

	// same treatment for deferred phase requests - the handles they carry are dead once the phases are down.
	// The task lifetime goes with them, so a follow-up task already scheduled resolves its signals without touching the torn-down phase set;
	// Initialize creates a fresh lifetime.
	DropDeferredPhaseRequests();
	ScheduledTaskLifetime.Reset();
	bIsInitialized = false;

	// the ledger registrations deliberately stay (see the constructor) - this object still roots seed processors and group classes,
	// which an unload after this call has to be able to scrub
}

FPhaseHandle FPhaseCoordinator::FindPhaseByName(const FName Name) const
{
	for (int32 PhaseIndex = 0; PhaseIndex < Phases.Num(); ++PhaseIndex)
	{
		// tombstoned slots carry NAME_None, but skip them explicitly so a NAME_None query cannot match one either
		if (Phases[PhaseIndex]->Name == Name && Phases[PhaseIndex]->bIsTombstoned == false)
		{
			return FPhaseHandle(PhaseIndex, CoordinatorSerial);
		}
	}
	return FPhaseHandle();
}

void FPhaseCoordinator::SetEntityManager(const TSharedPtr<FMassEntityManager>& InEntityManager)
{
	if (EntityManager && EntityManager != InEntityManager)
	{
		// pending deferred requests belong to the execution the outgoing entity manager was driving.
		// Left queued, a disarmed coordinator reaches no boundary to drain them at,
		// so a signal-carrying request would hold its caller's completion event open forever - discard them, resolving the signals.
		DropDeferredPhaseRequests();
	}

	if (EntityManager)
	{
		EntityManager->GetOnNewArchetypeEvent().Remove(OnNewArchetypeHandle);
		OnNewArchetypeHandle.Reset();
	}

	EntityManager = InEntityManager;

	if (EntityManager)
	{
		OnNewArchetypeHandle = EntityManager->GetOnNewArchetypeEvent().AddRaw(this, &FPhaseCoordinator::OnNewArchetype);
	}
	bIsAllowedToExecute = EntityManager.IsValid();
}

void FPhaseCoordinator::ClearEntityManager()
{
	SetEntityManager(nullptr);
}

FMassEntityManager& FPhaseCoordinator::GetEntityManagerRef() const
{
	check(EntityManager);
	return *EntityManager.Get();
}

namespace Private
{
	/**
	 * Returned to invalid-handle delegate queries when DO_CHECK is off.
	 * A single process-wide sink shared by all coordinators;
	 * no coordinator ever broadcasts it.
	 */
	FOnPhaseEvent& GetInvalidHandleFallbackEvent()
	{
		static FOnPhaseEvent FallbackEvent;
		return FallbackEvent;
	}
} // namespace Private

FOnPhaseEvent& FPhaseCoordinator::GetOnPhaseStart(const FPhaseHandle Phase)
{
	checkf(IsValidHandle(Phase), TEXT("%hs called with an invalid phase handle"), __FUNCTION__);
	return IsValidHandle(Phase) ? Phases[Phase.GetIndex()]->OnPhaseStart : Private::GetInvalidHandleFallbackEvent();
}

FOnPhaseEvent& FPhaseCoordinator::GetOnPhaseEnd(const FPhaseHandle Phase)
{
	checkf(IsValidHandle(Phase), TEXT("%hs called with an invalid phase handle"), __FUNCTION__);
	return IsValidHandle(Phase) ? Phases[Phase.GetIndex()]->OnPhaseEnd : Private::GetInvalidHandleFallbackEvent();
}

const UMassCompositeProcessor* FPhaseCoordinator::GetPhaseProcessor(const FPhaseHandle Phase) const
{
	return IsValidHandle(Phase) ? Phases[Phase.GetIndex()]->PhaseProcessor.Get() : nullptr;
}

void FPhaseCoordinator::ExecutePhase(const FPhaseHandle Phase, const float DeltaTime, const FGraphEventRef& InCompletionEvent
	, const ENamedThreads::Type CurrentThread)
{
	ExecutePhaseInternal(Phase, DeltaTime, InCompletionEvent, CurrentThread, /*bForceInlineExecution=*/false);
}

void FPhaseCoordinator::ExecutePhaseInternal(const FPhaseHandle Phase, const float DeltaTime, const FGraphEventRef& InCompletionEvent
	, const ENamedThreads::Type CurrentThread, const bool bForceInlineExecution)
{
	// contract checks sit above the disarmed early-return on purpose - a driver violating them should find out
	// deterministically, not only once the coordinator gets armed
	checkf(IsInGameThread()
		, TEXT("%hs is a game-thread operation - the phase's game-thread-required processors run inline on the calling thread"), __FUNCTION__);
	checkf(IsValidHandle(Phase), TEXT("%hs called with an invalid phase handle"), __FUNCTION__);
	checkf(InCompletionEvent.IsValid()
		, TEXT("%hs requires a valid completion event - the parallel paths chain the phase's async tail into it"), __FUNCTION__);

	// with DO_CHECK off the contract violations above still need a defined outcome - bail
	// rather than index the phase array with an invalid handle
	if (IsValidHandle(Phase) == false || InCompletionEvent.IsValid() == false)
	{
		return;
	}

	// ahead of the deferral gate on purpose - a member request must not enqueue and bounce off this again at
	// the boundary.
	// Deferred requests discard quietly before reaching here, so a rejection landing here is a direct driver call
	if (!testableEnsureMsgf(IsGroupedMemberHandle(Phase) == false
		, "%hs: %ls belongs to a group and executes only through it - execute the group's handle, or remove the "
		"phase from the group first", __FUNCTION__, *Phases[Phase.GetIndex()]->Name.ToString()))
	{
		return;
	}

	if (bIsAllowedToExecute == false)
	{
		return;
	}

	// the one-at-a-time gate.
	// A second phase now would put two processing scopes on one entity manager,
	// and waiting the executing phase out is not an option: the task graph forbids recursive named-thread pumping,
	// so a wait issued from inside a tick function stalls on a game-thread-pinned completion task.
	// Defer to the executing phase's boundary instead; the request keeps this call's completion event open through a signal of its own.
	// An in-progress deferred-request drain counts as a busy boundary too - only the drain's own forced-inline executions may run inside it.
	if (CurrentPhaseIndex != INDEX_NONE || ((bIsDrainingDeferredPhaseRequests || bIsExecutingAttachedPhases) && bForceInlineExecution == false))
	{
		INC_DWORD_STAT(STAT_Mass_PhaseDeferrals);

		// one read for the description: where DO_CHECK is off, a phase end that broke OnPhaseEndInternal's game-thread
		// check can clear the member between the gate above and this
		const int32 ExecutingPhaseIndex = CurrentPhaseIndex;
		const FString ExecutingDescription = Phases.IsValidIndex(ExecutingPhaseIndex)
			? Phases[ExecutingPhaseIndex]->Name.ToString()
			: TEXT("the deferred-request drain");
		if (bHasLoggedPhaseDeferral == false)
		{
			// a driver reaching here is executing phases in an order it does not control; the accumulator stat counts the occurrences
			bHasLoggedPhaseDeferral = true;
			UE_LOGF(LogMass, Warning, "Phase %ls requested while %ls is still executing - deferring it to the executing phase's boundary. "
				"Further occurrences log at Verbose; 'Mass Phase Deferrals' (STATGROUP_Mass) counts them."
				, *Phases[Phase.GetIndex()]->Name.ToString(), *ExecutingDescription);
		}
		else
		{
			UE_LOGF(LogMass, Verbose, "Phase %ls requested while %ls is still executing - deferring it to the executing phase's boundary."
				, *Phases[Phase.GetIndex()]->Name.ToString(), *ExecutingDescription);
		}

		const FGraphEventRef CompletionSignal = FGraphEvent::CreateGraphEvent();
		InCompletionEvent->DontCompleteUntil(CompletionSignal);
		// the requesting queue rides along verbatim so a same-phase follow-up task can land where the caller pumps;
		// a value that is not a game-thread queue resolves to the driver's queue at drain time
		DeferredPhaseRequests.Enqueue(Phase, CompletionSignal, CurrentThread);
		return;
	}

	// remember the queue the driver runs phases on - deferred requests that named no queue resolve to it.
	// Below the deferral gate: only calls that actually execute a phase teach the coordinator,
	// so a deferred call made mid-phase from delegate code cannot overwrite the queue the real driver uses,
	// and forced-inline executions are the coordinator's own, not the driver's.
	if (bForceInlineExecution == false && ENamedThreads::GetThreadIndex(CurrentThread) == ENamedThreads::GameThread)
	{
		DriverQueue = CurrentThread;
	}

	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(Mass);
	SCOPE_CYCLE_COUNTER(STAT_Mass_PhaseExecute);
	SCOPE_CYCLE_COUNTER(STAT_Mass_Total);

	const int32 PhaseIndex = Phase.GetIndex();
	FPhaseState& PhaseState = *Phases[PhaseIndex];

	// pending pause toggles latch before the before-set so the inline chain - attached members and the anchor -
	// runs under one pause state: at a declared cycle's start phase, or at any phase boundary without a cycle.
	// Chain members skip the latch (bIsExecutingAttachedPhases), or a marker-less set would re-latch at every
	// member's own execution, splitting the chain across the toggle. A member rerouted to a follow-up task
	// executes outside the anchor's window and latches like the drained request it mechanically is.
	if ((PhaseState.bIsCycleStart || bAnyCycleMarkers == false) && bIsExecutingAttachedPhases == false)
	{
		ApplyPendingPauseToggle(/*bAtCycleStart=*/true, /*bAtCycleEnd=*/bAnyCycleMarkers == false);
	}

	// the phase's before-set runs next, each member to completion with its own command flush, so member
	// commands are visible to this phase - members rerouted to a follow-up task excepted
	// (see ExecuteAttachedPhases). Runs while nothing executes (the gate is above), so members
	// execute as ordinary phases - their own edges and boundaries included.
	if (PhaseState.BeforePhases.Num() > 0)
	{
		ExecuteAttachedPhases(PhaseState.BeforePhases, DeltaTime);
	}

	TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*FString::Printf(TEXT("FPhaseCoordinator::ExecutePhase %s"), *PhaseState.Name.ToString()));

	OnPhaseStartInternal(PhaseState, PhaseIndex);
	{
		LLM_SCOPE_BYNAME(TEXT("Mass/PhaseStartDelegate"));
		PhaseState.OnPhaseStart.Broadcast(DeltaTime);
		// a group's members broadcast their own start events here, in member order, under the same guarantees a
		// standalone start has - game thread, nothing in flight yet.
		// Direct iteration is safe: every membership mutator rejects while a phase executes, CurrentPhaseIndex
		// is already set
		if (PhaseState.bIsGroup)
		{
			for (const int32 MemberIndex : PhaseState.GroupMemberIndices)
			{
				Phases[MemberIndex]->OnPhaseStart.Broadcast(DeltaTime);
			}
		}
	}

	// a null host is a torn or degraded phase (a module unload under a stale owner is the known producer;
	// the rebuild in OnPhaseStartInternal guards its own dereference).
	// Close the already-started phase and bail; logged once,
	// since with DO_CHECK off this is otherwise a phase that broadcasts its events forever while running nothing.
	checkf(PhaseState.PhaseProcessor, TEXT("%hs: phase %s has no processor graph host"), __FUNCTION__, *PhaseState.Name.ToString());
	if (PhaseState.PhaseProcessor == nullptr)
	{
		if (bHasLoggedNullHostExecution == false)
		{
			bHasLoggedNullHostExecution = true;
			UE_LOGF(LogMass, Error, "Phase %ls executed with no processor graph host - broadcasting its events and running nothing. "
				"Further occurrences, on any phase, log at Verbose."
				, *PhaseState.Name.ToString());
		}
		else
		{
			UE_LOGF(LogMass, Verbose, "Phase %ls executed with no processor graph host - broadcasting its events and running nothing."
				, *PhaseState.Name.ToString());
		}
		// null on this path today, but the degraded path is the wrong place to rely on that
		PhaseState.ObserversLockPtr = nullptr;
		BroadcastOnPhaseEnd(PhaseState, DeltaTime);
		OnPhaseEndInternal(PhaseState, PhaseIndex, DeltaTime);
		return;
	}

	FMassEntityManager& EntityManagerRef = GetEntityManagerRef();

	if (PhaseState.bRunInParallelMode && UE::Mass::Tweakables::bUseProcessingQueue && IsPaused() == false)
	{
		PhaseState.ObserversLockPtr = EntityManagerRef.GetOrMakeObserversLock().ToSharedPtr();
		bool bWorkRequested = false;
		if (PhaseState.PhaseProcessor->IsEmpty() == false)
		{
			FMassProcessingContext Context(EntityManagerRef, DeltaTime);
			auto OnProcessingDone = [this, &PhaseState, PhaseIndex, DeltaTime]()
				{
					OnParallelExecutionDone(PhaseState, PhaseIndex, DeltaTime);
				};
			auto OnPreCommandFlush = [&PhaseState]()
				{
					PhaseState.ObserversLockPtr = nullptr;
				};
			const FGraphEventRef CleanupEvent = PhaseState.ProcessingQueue.Execute_GetEventRef(MoveTemp(Context)
				, CurrentThread, bBlockMainThreadDuringProcessing || bForceInlineExecution ? EBlockMainThread::Yes : EBlockMainThread::No
				, OnProcessingDone, OnPreCommandFlush);
			if (CleanupEvent.IsValid())
			{
				InCompletionEvent->DontCompleteUntil(CleanupEvent);
				bWorkRequested = true;
			}
		}
		if (bWorkRequested == false)
		{
			PhaseState.ObserversLockPtr = nullptr;
			OnParallelExecutionDone(PhaseState, PhaseIndex, DeltaTime);
		}
	}
	// forced-inline executions skip this path when the processing queue is off - TriggerParallelTasks has no run-to-completion mode,
	// so they fall through to the synchronous single-threaded branch instead
	else if (PhaseState.bRunInParallelMode && bForceInlineExecution == false && IsPaused() == false)
	{
		bool bWorkRequested = false;
		if (PhaseState.PhaseProcessor->IsEmpty() == false)
		{
			PhaseState.ObserversLockPtr = EntityManagerRef.GetOrMakeObserversLock().ToSharedPtr();
			FMassProcessingContext Context(EntityManagerRef, DeltaTime);

			auto OnProcessingDone = [this, &PhaseState, PhaseIndex, DeltaTime]()
				{
					OnParallelExecutionDone(PhaseState, PhaseIndex, DeltaTime);
				};

			auto OnPreCommandFlush = [&PhaseState]()
				{
					PhaseState.ObserversLockPtr = nullptr;
				};

			const FGraphEventRef PipelineCompletionEvent = UE::Mass::Executor::TriggerParallelTasks(*PhaseState.PhaseProcessor, MoveTemp(Context),
				OnProcessingDone, CurrentThread, OnPreCommandFlush);
			if (PipelineCompletionEvent.IsValid())
			{
				InCompletionEvent->DontCompleteUntil(PipelineCompletionEvent);
				bWorkRequested = true;
			}
		}
		if (bWorkRequested == false)
		{
			PhaseState.ObserversLockPtr = nullptr;
			OnParallelExecutionDone(PhaseState, PhaseIndex, DeltaTime);
		}
	}
	else
	{
		if (IsPaused() == false)
		{
			// a forced-inline execution of a parallel-registered phase lands here when the processing queue is off (see ExecutePhaseInternal's header
			// comment)
			if (bForceInlineExecution && PhaseState.bRunInParallelMode && bHasLoggedInlineDowngrade == false)
			{
				bHasLoggedInlineDowngrade = true;
				UE_LOGF(LogMass, Log, "Phase %ls is registered for parallel execution but ran single-threaded: run-to-completion "
					"executions have no parallel mode while mass.UseProcessingQueue is off. Logged once."
					, *PhaseState.Name.ToString());
			}

			PhaseState.ObserversLockPtr = EntityManagerRef.GetOrMakeObserversLock().ToSharedPtr();
			// note that it's important to create the processing context in this scope
			// so that it wraps up its destruction before we call OnPhaseEnd, which in turn will cause
			// the main EntityManager's command buffer to flush
			FMassProcessingContext Context(EntityManagerRef, DeltaTime);
			UE::Mass::Executor::Run(*PhaseState.PhaseProcessor, Context);

			// release the observer lock before the FMassProcessingContext is destroyed and commands are flushed
			PhaseState.ObserversLockPtr = nullptr;
		}

		BroadcastOnPhaseEnd(PhaseState, DeltaTime);
		OnPhaseEndInternal(PhaseState, PhaseIndex, DeltaTime);
	}
}

void FPhaseCoordinator::BroadcastOnPhaseEnd(FPhaseState& Phase, const float DeltaTime)
{
	LLM_SCOPE_BYNAME(TEXT("Mass/PhaseEndDelegate"));
	Phase.OnPhaseEnd.Broadcast(DeltaTime);
	// member end events carry a standalone end's guarantees - game thread, work done.
	// Direct iteration is safe: every membership mutator rejects while a phase executes, and CurrentPhaseIndex
	// is still set here
	if (Phase.bIsGroup)
	{
		for (const int32 MemberIndex : Phase.GroupMemberIndices)
		{
			Phases[MemberIndex]->OnPhaseEnd.Broadcast(DeltaTime);
		}
	}
}

void FPhaseCoordinator::OnParallelExecutionDone(FPhaseState& Phase, const int32 PhaseIndex, const float DeltaTime)
{
	Phase.ObserversLockPtr = nullptr;
	BroadcastOnPhaseEnd(Phase, DeltaTime);
	OnPhaseEndInternal(Phase, PhaseIndex, DeltaTime);
}

void FPhaseCoordinator::ApplyPendingPauseToggle(const bool bAtCycleStart, const bool bAtCycleEnd)
{
	if (bIsPauseTogglePending == false)
	{
		return;
	}

	if (bIsPaused && bAtCycleStart)
	{
		bIsPaused = false;
		bIsPauseTogglePending = false;
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "Phase Processing is now Resumed");
	}
	else if (bIsPaused == false && bAtCycleEnd)
	{
		bIsPaused = true;
		bIsPauseTogglePending = false;
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "Phase Processing is now Paused");
	}
}

void FPhaseCoordinator::OnPhaseStartInternal(FPhaseState& Phase, const int32 PhaseIndex)
{
	ensure(CurrentPhaseIndex == INDEX_NONE);
	CurrentPhaseIndex = PhaseIndex;

	// the cycle-start pause latch lives in ExecutePhaseInternal, ahead of the before-set, so the inline chain
	// runs under one pause state (rerouted members latch on their own - see ExecuteAttachedPhases)

	// switch between parallel and single-thread versions only after a given batch of processing has been wrapped
	// up; the global CVar can only downgrade a phase registered as parallel, never override a single-threaded one
	Phase.bRunInParallelMode = Phase.bAllowParallelMode && UE::Mass::Tweakables::bFullyParallel;

	if (PendingDynamicProcessors.IsEmpty() == false)
	{
		DrainPendingDynamicProcessorOperations();
	}

	// trace by the phase's registered name - phase indices are not EMassProcessingPhase values once
	// custom phases enter the picture
#if UE_MASS_TRACE_ENABLED
	// Latch trace state for this phase so begin/end stay paired if mass.TraceEditorWorlds flips or MassChannel turns on mid-phase.
	bCurrentPhaseTraced = FMassTrace::ShouldTraceManager(GetEntityManagerRef());
	if (bCurrentPhaseTraced)
	{
		UE_TRACE_MASS_PHASE_BEGIN_NAMED(Phase.Name)
	}
#endif // UE_MASS_TRACE_ENABLED

	RebuildPhaseGraphIfNeeded(Phase, PhaseIndex);
}

void FPhaseCoordinator::RebuildPhaseGraphIfNeeded(FPhaseState& Phase, const int32 PhaseIndex)
{
	// heap-held, so this reference survives a RegisterPhase append made from inside Configure below
	FPhaseGraphBuildState& GraphBuildState = *GraphBuildStates[PhaseIndex];

	// consumed before the early-out: a mode change has to reach phases that have nothing else pending
	const uint32 CurrentInvalidationModeSerial = UE::Mass::Tweakables::GraphInvalidationModeSerial;
	if (GraphBuildState.GraphInvalidationModeSerial != CurrentInvalidationModeSerial)
	{
		GraphBuildState.GraphInvalidationModeSerial = CurrentInvalidationModeSerial;
		GraphBuildState.bProcessorsNeedRebuild = true;
	}

	if (Owner.IsValid() == false
		|| (GraphBuildState.bNewArchetypes == false && GraphBuildState.bProcessorsNeedRebuild == false))
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE_STR("Mass Rebuild Phase Graph");

	UMassCompositeProcessor* PhaseProcessor = Phase.PhaseProcessor;
	// a phase can lose its host (a module unload under a stale owner nulls it)
	checkf(PhaseProcessor, TEXT("%hs: phase %s has no processor graph host"), __FUNCTION__, *Phase.Name.ToString());
	if (PhaseProcessor == nullptr)
	{
		return;
	}
	// phase callbacks only run while an entity manager is bound, which bounds its lifetime here - and
	// every rebuild path below dereferences it unconditionally (Configure via ToSharedRef), as does phase
	// execution itself. Enforcing the invariant up front keeps the CVar paths below behaviorally identical.
	check(EntityManager.IsValid());

	bool bResultUpToDate = false;
	if (GraphBuildState.bInitialized && GraphBuildState.bProcessorsNeedRebuild == false)
	{
		if (UE::Mass::Tweakables::bIncrementalGraphInvalidation)
		{
			// a dedicated scope so that captures can tell a check that concluded "still valid" from an actual
			// re-solve (both otherwise land under this function's outer scope)
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("Mass IncrementalGraphCheck");
			bResultUpToDate = FMassProcessorDependencySolver::IsResultUpToDateIncremental(GraphBuildState.LastResult
				, PhaseProcessor->GetChildProcessorsView(), EntityManager.ToSharedRef());
		}
		else
		{
			bResultUpToDate = FMassProcessorDependencySolver::IsResultUpToDate(GraphBuildState.LastResult, EntityManager);
		}
	}

	if (bResultUpToDate == false)
	{
		// only this phase's dynamic processors take part in its graph - and for a group, its members' too
		// (a grouped member's standalone graph never builds, so its registrations live here or nowhere)
		TArray<UMassProcessor*> PhaseDynamicProcessors;
		for (int32 Index = 0; Index < DynamicProcessors.Num(); ++Index)
		{
			const int32 OwnerIndex = DynamicProcessorPhaseIndices[Index];
			if (OwnerIndex == PhaseIndex || (Phase.bIsGroup && Phases[OwnerIndex]->OwningGroupIndex == PhaseIndex))
			{
				PhaseDynamicProcessors.Add(DynamicProcessors[Index]);
			}
		}

		// a group's seed set is the union of its members' (plus its own, which SetPhaseSeedProcessors can
		// target); gathered per build rather than copied at formation, so member seed replacement keeps working
		TArray<TObjectPtr<UMassProcessor>> MergedSeeds;
		if (Phase.bIsGroup)
		{
			for (const int32 MemberIndex : Phase.GroupMemberIndices)
			{
				MergedSeeds.Append(Phases[MemberIndex]->SeedProcessors);
			}
			MergedSeeds.Append(Phase.SeedProcessors);
		}

		const TConstArrayView<TObjectPtr<UMassProcessor>> GraphSeeds = Phase.bIsGroup
			? TConstArrayView<TObjectPtr<UMassProcessor>>(MergedSeeds)
			: TConstArrayView<TObjectPtr<UMassProcessor>>(Phase.SeedProcessors);
		FPhaseProcessorConfigurationHelper Configurator(*PhaseProcessor, GraphSeeds, *Owner.Get());
		Configurator.Configure(PhaseDynamicProcessors, RemovedDynamicProcessors, ProcessorExecutionFlags
			, EntityManager.ToSharedRef(), GraphBuildState.LastResult);

		GraphBuildState.bInitialized = true;

		if (UE::Mass::Tweakables::bUseProcessingQueue)
		{
			TConstArrayView<UMassProcessor*> Processors = PhaseProcessor->GetChildProcessorsView();
			Phase.ProcessingQueue.SetProcessors(Processors);
		}

#if WITH_MASSENTITY_DEBUG
		UObject* OwnerPtr = Owner.Get();
		// print it all out to vislog
		UE_MASS_DEBUG_LOGF(OwnerPtr, LogMass, Verbose, "Phases initialization done. Current composition:");

		FStringOutputDevice OutDescription;
		PhaseProcessor->DebugOutputDescription(OutDescription);
		UE_MASS_DEBUG_LOGF(OwnerPtr, LogMass, Verbose, "--- %ls", *OutDescription);
		OutDescription.Reset();
#endif // WITH_MASSENTITY_DEBUG
	}

	GraphBuildState.bProcessorsNeedRebuild = false;
	GraphBuildState.bNewArchetypes = false;
}

void FPhaseCoordinator::OnPhaseEndInternal(FPhaseState& Phase, const int32 PhaseIndex, const float DeltaTime)
{
	// the parallel paths route this through a completion task scheduled on ExecutePhase's CurrentThread,
	// so a driver passing anything but the game thread lands here off it - and CurrentPhaseIndex, which gates every subsequent ExecutePhase,
	// is a plain int32 written here
	checkf(IsInGameThread()
		, TEXT("%hs runs on the phase completion path, which has to stay on the game thread - check the thread ExecutePhase was given")
		, __FUNCTION__);
	ensure(CurrentPhaseIndex == PhaseIndex);
#if UE_MASS_TRACE_ENABLED
	if (bCurrentPhaseTraced)
	{
		bCurrentPhaseTraced = false;
		UE_TRACE_MASS_PHASE_END_NAMED(Phase.Name)
	}
#endif // UE_MASS_TRACE_ENABLED

	if (GetEntityManagerRef().Defer().HasPendingCommands())
	{
		GetEntityManagerRef().FlushCommands();
	}

	// CurrentPhaseIndex stays set across the flush above on purpose: command lambdas and observer processors run arbitrary game code,
	// and an ExecutePhase call from any of it has to defer like every other mid-phase call rather than start a nested phase inside the flush
	CurrentPhaseIndex = INDEX_NONE;
#if UE_MASS_TRACE_ENABLED
	bCurrentPhaseTraced = false;
#endif // UE_MASS_TRACE_ENABLED

	// the phase's after-set runs at every one of its boundaries, drained and chained executions included
	// (members the reroute moves to follow-up tasks run later) - unlike the ad-hoc request drain below,
	// the chain is part of executing this phase, not a queue
	if (Phase.AfterPhases.Num() > 0)
	{
		ExecuteAttachedPhases(Phase.AfterPhases, DeltaTime);
	}

	// the cycle-end pause latch sits past the after-set so the inline chain - anchor and attached members -
	// ran under one pause state; the ad-hoc drain below and any rerouted members observe the new state,
	// as drained requests always have
	if (Phase.bIsCycleEnd)
	{
		ApplyPendingPauseToggle(/*bAtCycleStart=*/false, /*bAtCycleEnd=*/true);
	}

	// deferred phase requests run at phase boundaries, once the finished phase's commands are flushed -
	// so a drained phase observes everything the finished phase deferred.
	// Guarded against recursion: boundaries reached by the drained executions themselves don't drain (their requests wait for the next boundary).
	if (bIsDrainingDeferredPhaseRequests == false && bIsExecutingAttachedPhases == false && DeferredPhaseRequests.IsEmpty() == false)
	{
		DrainDeferredPhaseRequests(DeltaTime, PhaseIndex);
	}

	TryApplyParkedUnloadSweep();

	// Replays an event this coordinator vetoed mid-phase, after CurrentPhaseIndex is cleared so the SafePoint re-check sees a quiescent
	// coordinator, and inside the tick that owns the phase, which keeps it ahead of the frame's GC.
	// After the command flush above, not before: commands queued during the phase can still touch the dying element types, and running
	// them into already-swept observer and type state would order the frame backwards.
	// A driver ending phases off the game thread leaves the event latched for the ledger's pre-GC flush.
	ModuleElementLedger::FlushDeferredSweep();
}

void FPhaseCoordinator::ExecutePhaseDeferred(const FPhaseHandle Phase, const ENamedThreads::Type FollowUpThread)
{
	// deliberately no handle validation here - this is callable from any thread, while the phase set is only safe to inspect on the game thread;
	// execution validates the handle right before running it,
	// and a non-game-thread queue value (the AnyThread default in particular) resolves to the driver's queue at drain time,
	// where reading that state is safe.
	// No completion signal: nothing waits on such a request.
	DeferredPhaseRequests.Enqueue(Phase, nullptr, FollowUpThread);
}

void FPhaseCoordinator::DrainDeferredPhaseRequests(const float DeltaTime, const int32 BoundaryPhaseIndex)
{
	check(IsInGameThread());
	TGuardValue<bool> DrainGuard(bIsDrainingDeferredPhaseRequests, true);
	// visible to ExecuteAttachedPhases: an edge added while this boundary unwinds can put the boundary phase
	// back into a set read later in the same drain, and only a check at read time catches that
	TGuardValue<int32> BoundaryGuard(DrainBoundaryPhaseIndex, BoundaryPhaseIndex);

	// snapshot the queue up front: requests made while the drained requests execute (including a phase re-requesting itself) wait for the next
	// boundary, bounding the work a single boundary can accrue
	TArray<FDeferredPhaseRequest, TInlineAllocator<4>> PendingRequests;
	FDeferredPhaseRequest DequeuedRequest;
	while (DeferredPhaseRequests.Dequeue(DequeuedRequest))
	{
		PendingRequests.Add(MoveTemp(DequeuedRequest));
	}

	for (FDeferredPhaseRequest& Request : PendingRequests)
	{
		// requests that named no queue (or a non-game-thread one) resolve to the driver's queue,
		// here on the game thread where that state is safe to read
		if (ENamedThreads::GetThreadIndex(Request.RequestingThread) != ENamedThreads::GameThread)
		{
			Request.RequestingThread = DriverQueue;
		}

		// a request whose execution would run the boundary phase again - naming it directly, or naming a phase
		// whose ordering chain reaches it - cannot execute here: this drain runs from within the boundary
		// phase's own completion path, and the phase executing again before that path has fully unwound would
		// nest its processing queue inside its own run. Such a request executes from a follow-up task on the
		// requesting game-thread queue instead, once this completion path has unwound.
		// The follow-up resolves this request's signal (through its execution's own event, so a re-deferred execution keeps it open -
		// see ExecuteDeferredRequest);
		// a request chained from within a followed-up execution waits for the next driver-reached boundary like any other (see ExecutePhaseDeferred's
		// bound),
		// and a self-chaining fire-and-forget request actually executes even when this phase's boundaries are the only ones the driver ever reaches.
		// WouldOrderingCycle covers the direct case too: its walk starts at the request's own phase.
		if (IsValidHandle(Request.Phase) && WouldOrderingCycle(Request.Phase.GetIndex(), BoundaryPhaseIndex))
		{
			DispatchFollowUpRequest(MoveTemp(Request), DeltaTime);
			continue;
		}

		ExecuteDeferredRequest(Request, DeltaTime);
	}
}

void FPhaseCoordinator::DispatchFollowUpRequest(FDeferredPhaseRequest&& Request, const float DeltaTime)
{
	// the weak lifetime lets a task that outlives the coordinator (or a Deinitialize) skip the execution while still resolving the signal it
	// carries - an unresolved signal wedges its waiter forever
	const ENamedThreads::Type FollowUpThread = Request.RequestingThread;
	FFunctionGraphTask::CreateAndDispatchWhenReady(
		[this, WeakLifetime = TWeakPtr<uint8>(ScheduledTaskLifetime), FollowUpRequest = MoveTemp(Request), DeltaTime]() mutable
		{
			if (WeakLifetime.IsValid())
			{
				// executing under the drain guard keeps this execution's own boundary from draining: requests made during it wait for the
				// next boundary the driver itself reaches,
				// which is what bounds same-phase chains to one follow-up execution per driver boundary
				TGuardValue<bool> FollowUpGuard(bIsDrainingDeferredPhaseRequests, true);
				ExecuteDeferredRequest(FollowUpRequest, DeltaTime);
			}
			else if (FollowUpRequest.CompletionSignal.IsValid())
			{
				FollowUpRequest.CompletionSignal->DispatchSubsequents();
			}
		}, TStatId(), nullptr, FollowUpThread);
}

void FPhaseCoordinator::ExecuteDeferredRequest(FDeferredPhaseRequest& Request, const float DeltaTime)
{
	check(IsInGameThread());

	// requests can outlive the registration their handle came from (a follow-up task even lives outside the queue the teardown paths drop),
	// so validate right before executing.
	// A request naming a phase RemovePhase tombstoned meanwhile is a legal race, not a caller bug -
	// quiet discard, unlike the ensure below for handles that were never valid.
	const bool bTombstoned = IsTombstonedHandle(Request.Phase);
	if (bTombstoned || IsGroupedMemberHandle(Request.Phase))
	{
		// a request naming a phase that got removed or grouped meanwhile is a legal race, not a caller bug
		UE_LOGF(LogMass, Verbose, "%hs: discarding a deferred request naming a %hs phase (slot %d)", __FUNCTION__
			, bTombstoned ? "removed" : "grouped", Request.Phase.GetIndex());
#if WITH_MASSENTITY_DEBUG
		++DebugNumQuietRequestDiscards;
#endif // WITH_MASSENTITY_DEBUG
		if (Request.CompletionSignal.IsValid())
		{
			Request.CompletionSignal->DispatchSubsequents();
		}
		return;
	}
	if (ensureMsgf(IsValidHandle(Request.Phase)
		, TEXT("%hs: dropping an invalid or stale deferred phase request"), __FUNCTION__) == false)
	{
		if (Request.CompletionSignal.IsValid())
		{
			Request.CompletionSignal->DispatchSubsequents();
		}
		return;
	}

	// forced-inline execution: the phase's whole lifecycle, including its command flush, wraps up within the call,
	// so consecutive requests observe each other's results.
	// A disarmed coordinator makes the call a no-op, which drops the request.
	const FGraphEventRef CompletionEvent = FGraphEvent::CreateGraphEvent();
	ExecutePhaseInternal(Request.Phase, DeltaTime, CompletionEvent, Request.RequestingThread, /*bForceInlineExecution=*/true);

	// the signal resolves with the execution's own event rather than unconditionally: if the call above got re-deferred (another phase started
	// meanwhile), the signal keeps its waiter open until the eventual execution completes - the caller was promised the event covers the phase's work
	if (Request.CompletionSignal.IsValid())
	{
		Request.CompletionSignal->DontCompleteUntil(CompletionEvent);
		Request.CompletionSignal->DispatchSubsequents();
	}
	CompletionEvent->DispatchSubsequents();
}

void FPhaseCoordinator::DropDeferredPhaseRequests()
{
	// dropping without dispatching would leave the completion events of the deferred ExecutePhase calls permanently incomplete,
	// and a tick group waiting on one of those never finishes
	FDeferredPhaseRequest DroppedRequest;
	while (DeferredPhaseRequests.Dequeue(DroppedRequest))
	{
		if (DroppedRequest.CompletionSignal.IsValid())
		{
			DroppedRequest.CompletionSignal->DispatchSubsequents();
		}
	}
}

void FPhaseCoordinator::Pause()
{
	check(IsInGameThread());
	if (bIsPaused == false)
	{
		bIsPauseTogglePending = true;
	}
	else
	{
		bIsPauseTogglePending = false;
	}
}

void FPhaseCoordinator::Resume()
{
	check(IsInGameThread());
	if (bIsPaused)
	{
		bIsPauseTogglePending = true;
	}
	else
	{
		bIsPauseTogglePending = false;
	}
}

void FPhaseCoordinator::AddReferencedObjects(FReferenceCollector& Collector)
{
	// When adding new members holding object lifetimes, make sure to also keep OnModulePackagesUnloaded in sync!

	auto NullProcessorRemover = [](const TObjectPtr<UMassProcessor>& Processor)
	{
		return !Processor;
	};

	for (const TUniquePtr<FPhaseState>& PhaseState : Phases)
	{
		if (PhaseState->PhaseProcessor)
		{
			Collector.AddReferencedObject(PhaseState->PhaseProcessor);
		}
		// GroupClass outlives the host it configures (host recreation after a Deinitialize reads it), so it needs its own reference -
		// a Blueprint-generated class has no other root once the host is gone
		if (PhaseState->GroupClass.GetGCPtr())
		{
			Collector.AddReferencedObject(PhaseState->GroupClass.GetGCPtr());
		}
		verify(PhaseState->SeedProcessors.RemoveAllSwap(NullProcessorRemover) == 0);
		Collector.AddStableReferenceArray(&PhaseState->SeedProcessors);
	}

	// the null scrub needs to run in all configurations - a null slipping through to AddStableReferenceArray
	// is not acceptable in any build flavor. Scrubbed in lockstep with the phase-index array to keep them aligned.
	for (int32 Index = DynamicProcessors.Num() - 1; Index >= 0; --Index)
	{
		if (!ensureMsgf(DynamicProcessors[Index], TEXT("Null dynamic processor found during reference collection")))
		{
			DynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			DynamicProcessorPhaseIndices.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
	Collector.AddStableReferenceArray(&DynamicProcessors);

	// we also need to store our pruned processors
	for (const TUniquePtr<FPhaseGraphBuildState>& GraphBuildState : GraphBuildStates)
	{
		verify(GraphBuildState->LastResult.PrunedProcessors.RemoveAllSwap(NullProcessorRemover) == 0);
		Collector.AddReferencedObjects(GraphBuildState->LastResult.PrunedProcessors);
	}
}

FString FPhaseCoordinator::GetReferencerName() const
{
	return FString::Printf(TEXT("FPhaseCoordinator(%s)"), *GetNameSafe(Owner.Get()));
}

void FPhaseCoordinator::RegisterDynamicProcessor(UMassProcessor& Processor, const FPhaseHandle Phase)
{
	// TODO: registration used to be threadable and should be made that way again.
	check(IsInGameThread());

	if (ensureMsgf(IsValidHandle(Phase)
		, TEXT("%hs called with an invalid phase handle for processor %s"), __FUNCTION__, *Processor.GetName()))
	{
		PendingDynamicProcessors.Enqueue(Processor, Phase.GetIndex(), EDynamicProcessorOperationType::Add);
	}
}

void FPhaseCoordinator::RegisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor, const int32 PhaseIndex)
{
	// TODO: registration used to be threadable and should be made that way again.
	check(IsInGameThread());

	// RemovePhase filters the pending queue, so a queued add reaching a tombstone means that filter broke -
	// applying it would root the processor under a dead index forever
	if (!ensureMsgf(Phases.IsValidIndex(PhaseIndex) && Phases[PhaseIndex]->bIsTombstoned == false
		, TEXT("%hs: dropping a dynamic-processor registration targeting a removed phase (slot %d)"), __FUNCTION__, PhaseIndex))
	{
		return;
	}

	UObject* const EntityManagerOwner = EntityManager->GetOwner();
	check(EntityManagerOwner);

	// the graph build's own flag gate (UMassCompositeProcessor::UpdateProcessorsCollection) keeps such a processor from running regardless;
	// filtering at registration also spares it initialization, the coordinator's GC reference, and dependency solving
	if (Processor->ShouldExecute(EntityManagerOwner, ProcessorExecutionFlags) == false)
	{
		UE_LOGF(LogMass, Log, "%hs: skipping %ls - its execution flags exclude this world's execution mode"
			, __FUNCTION__, *Processor->GetName());
		return;
	}

	if (Processor->IsInitialized() == false)
	{
		Processor->CallInitialize(EntityManagerOwner, EntityManager.ToSharedRef());
	}
	DynamicProcessors.Add(Processor);
	DynamicProcessorPhaseIndices.Add(PhaseIndex);
	Processor->MarkAsDynamic();
	MarkPhaseGraphDirty(PhaseIndex);
}

void FPhaseCoordinator::UnregisterDynamicProcessor(UMassProcessor& Processor, const FPhaseHandle Phase)
{
	// TODO: unregistration used to be threadable and should be made that way again.
	check(IsInGameThread());

	if (ensureMsgf(IsValidHandle(Phase)
		, TEXT("%hs called with an invalid phase handle for processor %s"), __FUNCTION__, *Processor.GetName()))
	{
		PendingDynamicProcessors.Enqueue(Processor, Phase.GetIndex(), EDynamicProcessorOperationType::Remove);
	}
}

void FPhaseCoordinator::UnregisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor, const int32 PhaseIndex)
{
	// TODO: unregistration used to be threadable and should be made that way again.
	check(IsInGameThread());

	int32 Index = INDEX_NONE;
	if (DynamicProcessors.Find(Processor, Index))
	{
		// dirty the phase the processor was actually registered with - the caller-supplied index may diverge
		// from it (e.g. the processor's configured phase changed after registration)
		const int32 RegisteredPhaseIndex = DynamicProcessorPhaseIndices[Index];
		DynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		DynamicProcessorPhaseIndices.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		MarkPhaseGraphDirty(RegisteredPhaseIndex);

		// it's possible that the given dynamic processor is a part of processing graph at the moment
		// we need to store the information about its removal and use it when rebuilding the graph next time around.
		RemovedDynamicProcessors.Add(Processor);
	}
	else
	{
		// a registration the execution-flags filter skipped leaves nothing to remove;
		// re-evaluating assumes the processor's execution flags did not change since (UMassProcessor::GetExecutionFlagsInternal)
		UObject* const EntityManagerOwner = EntityManager->GetOwner();
		check(EntityManagerOwner);
		checkf(Processor->ShouldExecute(EntityManagerOwner, ProcessorExecutionFlags) == false
			, TEXT("Unable to remove Processor '%s', as it was never added or already removed."), *Processor->GetName());
	}
}

void FPhaseCoordinator::RefreshDynamicProcessorScheduling(UMassProcessor& Processor, const FPhaseHandle Phase)
{
	// Matches the register and unregister paths, which carry the same restriction pending the threading cleanup.
	check(IsInGameThread());

	if (ensureMsgf(IsValidHandle(Phase)
		, TEXT("%hs called with an invalid phase handle for processor %s"), __FUNCTION__, *Processor.GetName()))
	{
		PendingDynamicProcessors.Enqueue(Processor, Phase.GetIndex(), EDynamicProcessorOperationType::Refresh);
	}
}

void FPhaseCoordinator::RefreshDynamicProcessorSchedulingInternal(TNotNull<UMassProcessor*> Processor, const int32 PhaseIndex)
{
	check(IsInGameThread());

	int32 Index = INDEX_NONE;
	if (DynamicProcessors.Find(Processor, Index))
	{
		// dirty the phase the processor was actually registered with, for the same reason the unregister path does
		const int32 RegisteredPhaseIndex = DynamicProcessorPhaseIndices[Index];
		MarkPhaseGraphDirty(RegisteredPhaseIndex);

		// The queue caches the processor's thread requirement, so that copy has to be rebuilt as well - and a
		// refresh changes no processor set, which is the case SetProcessors' equality early-out keeps.
		// For a grouped member the executing queue is the group's.
		const int32 ExecutingPhaseIndex = Phases.IsValidIndex(RegisteredPhaseIndex) && Phases[RegisteredPhaseIndex]->OwningGroupIndex != INDEX_NONE
			? Phases[RegisteredPhaseIndex]->OwningGroupIndex
			: RegisteredPhaseIndex;
		if (UE::Mass::Tweakables::bUseProcessingQueue && Phases.IsValidIndex(ExecutingPhaseIndex))
		{
			Phases[ExecutingPhaseIndex]->ProcessingQueue.MarkProcessorListDirty();
		}
	}
	else
	{
		// a registration the execution-flags filter skipped leaves nothing to refresh; same flags assumption as the unregister path
		UObject* const EntityManagerOwner = EntityManager->GetOwner();
		check(EntityManagerOwner);
		checkf(Processor->ShouldExecute(EntityManagerOwner, ProcessorExecutionFlags) == false
			, TEXT("Unable to refresh Processor '%s', as it was never added or already removed."), *Processor->GetName());
	}
}

void FPhaseCoordinator::AppendPhaseSeedProcessors(const FPhaseHandle Phase, TConstArrayView<UMassProcessor*> SeedProcessors)
{
	// queued through the dynamic-processor operations so the seed set never changes under an executing phase,
	// and so the unload sweep's pending-queue scrub covers it
	check(IsInGameThread());

	if (ensureMsgf(IsValidHandle(Phase), TEXT("%hs called with an invalid phase handle"), __FUNCTION__))
	{
		for (UMassProcessor* SeedProcessor : SeedProcessors)
		{
			if (SeedProcessor)
			{
				PendingDynamicProcessors.Enqueue(*SeedProcessor, Phase.GetIndex(), EDynamicProcessorOperationType::AppendSeed);
			}
		}
	}
}

bool FPhaseCoordinator::HasPendingOperationsBesideSeedAppends(TConstArrayView<int32> SeedAppendPhaseIndices)
{
	check(IsInGameThread());

	if (PendingDynamicProcessors.IsEmpty())
	{
		return false;
	}

	// every producer and the drain run on the game thread, so nothing is enqueued between the dequeue and the re-enqueue
	bool bFound = false;
	Private::RetainQueuedIf(PendingDynamicProcessors, [SeedAppendPhaseIndices, &bFound](const FDynamicProcessorOperation& Operation)
		{
			bFound |= Operation.Type != EDynamicProcessorOperationType::AppendSeed || SeedAppendPhaseIndices.Contains(Operation.PhaseIndex) == false;
			return true;
		});
	return bFound;
}

void FPhaseCoordinator::DiscardPendingSeedProcessorAppends(TConstArrayView<int32> DiscardedPhaseIndices)
{
	check(IsInGameThread());

	if (DiscardedPhaseIndices.IsEmpty() || PendingDynamicProcessors.IsEmpty())
	{
		return;
	}

	// every producer and the drain run on the game thread, so nothing is enqueued between the dequeue and the re-enqueue
	Private::RetainQueuedIf(PendingDynamicProcessors, [DiscardedPhaseIndices](const FDynamicProcessorOperation& Operation)
		{
			return Operation.Type != EDynamicProcessorOperationType::AppendSeed || DiscardedPhaseIndices.Contains(Operation.PhaseIndex) == false;
		});
}

void FPhaseCoordinator::AppendPhaseSeedProcessorInternal(TNotNull<UMassProcessor*> SeedProcessor, const int32 PhaseIndex)
{
	check(IsInGameThread());

	// RemovePhase filters the pending queue by phase index, so reaching a tombstone means that filter broke
	if (!ensureMsgf(Phases.IsValidIndex(PhaseIndex) && Phases[PhaseIndex]->bIsTombstoned == false
		, TEXT("%hs: dropping a seed addition targeting a removed phase (slot %d)"), __FUNCTION__, PhaseIndex))
	{
		return;
	}

	FPhaseState& PhaseState = *Phases[PhaseIndex];
	const UClass* SeedClass = SeedProcessor->GetClass();
	// by class, not identity: the phase's own seeds may already hold the class - its configured or descriptor seeds, or an earlier append of it
	if (PhaseState.SeedProcessors.ContainsByPredicate([SeedClass](const TObjectPtr<UMassProcessor>& Seed)
		{
			return Seed->GetClass() == SeedClass;
		}))
	{
		return;
	}

	const int32 CollisionGroupIndex = PhaseState.bIsGroup ? PhaseIndex : PhaseState.OwningGroupIndex;
	UMassProcessor* const SeedProcessorPtr = SeedProcessor;
	if (CollisionGroupIndex != INDEX_NONE
		&& ValidateSeedClassesAgainstGroup(CollisionGroupIndex, MakeArrayView(&SeedProcessorPtr, 1), /*IgnoredIndex=*/PhaseIndex
			, __FUNCTION__) == false)
	{
		return;
	}

	PhaseState.SeedProcessors.Add(SeedProcessorPtr);
	MarkPhaseGraphDirty(PhaseIndex);
}

void FPhaseCoordinator::DrainPendingDynamicProcessorOperations()
{
	FDynamicProcessorOperation Operation;
	while (PendingDynamicProcessors.Dequeue(Operation))
	{
		switch (Operation.Type)
		{
		case EDynamicProcessorOperationType::Add:
			RegisterDynamicProcessorInternal(Operation.Processor.Get(), Operation.PhaseIndex);
			break;
		case EDynamicProcessorOperationType::Remove:
			UnregisterDynamicProcessorInternal(Operation.Processor.Get(), Operation.PhaseIndex);
			break;
		case EDynamicProcessorOperationType::Refresh:
			RefreshDynamicProcessorSchedulingInternal(Operation.Processor.Get(), Operation.PhaseIndex);
			break;
		case EDynamicProcessorOperationType::AppendSeed:
			AppendPhaseSeedProcessorInternal(Operation.Processor.Get(), Operation.PhaseIndex);
			break;
		default:
			checkf(false, TEXT("Unhandled dynamic processor operation type %d."), static_cast<int32>(Operation.Type));
			break;
		}
	}
}

void FPhaseCoordinator::MarkPhaseGraphDirty(const int32 PhaseIndex)
{
	if (ensureMsgf(GraphBuildStates.IsValidIndex(PhaseIndex)
		, TEXT("%hs called with out-of-range phase index %d (have %d phases)"), __FUNCTION__, PhaseIndex, GraphBuildStates.Num()))
	{
		GraphBuildStates[PhaseIndex]->bProcessorsNeedRebuild = true;

		// a grouped member's processors execute through the group's graph, so its dirt has to reach that graph;
		// the member's own flag stays set too - LeaveGroupInternal resets its build state anyway
		const int32 OwningGroupIndex = Phases[PhaseIndex]->OwningGroupIndex;
		if (OwningGroupIndex != INDEX_NONE)
		{
			GraphBuildStates[OwningGroupIndex]->bProcessorsNeedRebuild = true;
		}
	}
}

void FPhaseCoordinator::TryApplyParkedUnloadSweep()
{
	// a driver ending phases off the game thread leaves the park for the ledger's pre-GC deadline, mirroring the
	// deferred-sweep flush that follows this call in OnPhaseEndInternal
	if (CurrentPhaseIndex == INDEX_NONE && IsInGameThread())
	{
		ApplyParkedUnloadSweep();
	}
}

void FPhaseCoordinator::ApplyParkedUnloadSweep()
{
	if (!ParkedUnloadManifest)
	{
		return;
	}
	const TUniquePtr<FModuleUnloadManifest> Manifest = MoveTemp(ParkedUnloadManifest);
	OnModulePackagesUnloaded(*Manifest);
	ModuleElementLedger::NotifyParkedWorkApplied(ManifestUnloadParticipantHandle);
}

void FPhaseCoordinator::OnModulePackagesUnloaded(const FModuleUnloadManifest& Manifest)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPhaseCoordinator::OnModulePackagesUnloaded);

	check(IsInGameThread());

	const auto IsFromUnloadedPackage = [&Manifest](const UObject* Object)
	{
		return Object && Manifest.IsAffected(Object->GetClass());
	};

	for (int32 PhaseIndex = 0; PhaseIndex < Phases.Num(); ++PhaseIndex)
	{
		FPhaseState& PhaseState = *Phases[PhaseIndex];
		bool bShouldRebuildProcessorsForThisPhase = false;

		// Clean up PhaseProcessor children first
		if (UMassCompositeProcessor* PhaseProcessor = PhaseState.PhaseProcessor)
		{
			TArray<const UMassProcessor*> ProcessorsToRemove;

			for (const UMassProcessor* Processor : PhaseProcessor->GetChildProcessorsView())
			{
				if (IsFromUnloadedPackage(Processor))
				{
					UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removed processor %ls (%ls)"
						, *Processor->GetName(), *Processor->GetClass()->GetPackage()->GetName());

					ProcessorsToRemove.Add(Processor);
					bShouldRebuildProcessorsForThisPhase = true;
				}
			}

			// mid-phase (only reachable from the parked-work deadline): clear in place so an Execute mid-walk survives; the next rebuild compacts
			const bool bClearInPlace = (CurrentPhaseIndex != INDEX_NONE);
			for (const UMassProcessor* Processor : ProcessorsToRemove)
			{
				if (bClearInPlace)
				{
					PhaseProcessor->ClearChildProcessorSlot(Processor);
				}
				else
				{
					PhaseProcessor->RemoveChildProcessor(Processor);
				}
			}
		}

		// Remove entries from PrunedProcessors
		TArray<TObjectPtr<UMassProcessor>>& PrunedProcessors = GraphBuildStates[PhaseIndex]->LastResult.PrunedProcessors;
		for (int32 Index = PrunedProcessors.Num() - 1; Index >= 0; --Index)
		{
			const UMassProcessor* Processor = PrunedProcessors[Index];
			if (IsFromUnloadedPackage(Processor))
			{
				UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removed pruned processor %ls (%ls)"
					, *Processor->GetName(), *Processor->GetClass()->GetPackage()->GetName());
				bShouldRebuildProcessorsForThisPhase = true;
				PrunedProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
		}

		// If we find a discarded CDO among the seed processors, trigger a processors rebuild
		for (int32 Index = PhaseState.SeedProcessors.Num() - 1; Index >= 0; --Index)
		{
			const TObjectPtr<UMassProcessor>& CDO = PhaseState.SeedProcessors[Index];

			if (IsFromUnloadedPackage(CDO))
			{
				UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removing config CDO %ls (%ls)"
					, *CDO->GetName(), *CDO->GetClass()->GetPackage()->GetName());
				bShouldRebuildProcessorsForThisPhase = true;
				PhaseState.SeedProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
		}

		// the retained group class can come from the unloaded package too (a UClass' own package, not its metaclass' -
		// IsFromUnloadedPackage tests the wrong one for classes).
		// Clear it and replace the live host, itself an instance of the dying class, with one of the fallback class - ExecutePhase requires a host.
		// Reached mid-phase from the parked-work deadline this swaps the host an Execute walk is running on, the second leg the deadline
		// callback's ensure records. Deferring it past the deadline is not an option: an instance of the unloaded class still reachable
		// after the collection is fatal at module cleanup (CheckLiveObjectsInModules), so the reference has to go here.
		if (const UClass* GroupClass = PhaseState.GroupClass.Get();
			GroupClass && Manifest.UnloadedPackageNames.Contains(GroupClass->GetPackage()->GetFName()))
		{
			UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: clearing group class %ls of phase %ls (%ls)"
				, *GroupClass->GetName(), *PhaseState.Name.ToString(), *GroupClass->GetPackage()->GetName());
			PhaseState.GroupClass = nullptr;
			if (PhaseState.PhaseProcessor)
			{
				if (Owner.IsValid())
				{
					CreatePhaseProcessorHost(PhaseState, *Owner.Get());
				}
				else
				{
					// no owner to recreate against, but keeping a host that instantiates the dying class is not an option -
					// a null host asserts on the next execution (and closes the phase with a defined outcome when DO_CHECK is off)
					PhaseState.PhaseProcessor = nullptr;
				}
			}
			bShouldRebuildProcessorsForThisPhase = true;
		}

		// Trigger a rebuild if we needed it
		if (bShouldRebuildProcessorsForThisPhase)
		{
			GraphBuildStates[PhaseIndex]->bProcessorsNeedRebuild = true;
		}
	}

	// every producer into PendingDynamicProcessors is game-thread-gated (RegisterDynamicProcessor's check), so
	// this drain cannot race an enqueue
	Private::RetainQueuedIf(PendingDynamicProcessors, [&IsFromUnloadedPackage](const FDynamicProcessorOperation& Operation)
		{
			if (IsFromUnloadedPackage(Operation.Processor.Get()))
			{
				UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removed pending dynamic processor %ls (%ls)"
					, *Operation.Processor->GetName(), *Operation.Processor->GetClass()->GetPackage()->GetName());
				return false;
			}
			return true;
		});

	// Remove entries from DynamicProcessors
	for (int32 Index = DynamicProcessors.Num() - 1; Index >= 0; --Index)
	{
		const UMassProcessor* Processor = DynamicProcessors[Index];
		if (IsFromUnloadedPackage(Processor))
		{
			UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removed dynamic processor %ls (%ls)"
				, *Processor->GetName(), *Processor->GetClass()->GetPackage()->GetName());

			MarkPhaseGraphDirty(DynamicProcessorPhaseIndices[Index]);

			DynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			DynamicProcessorPhaseIndices.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}

	// Remove entries from RemovedDynamicProcessors
	for (int32 Index = RemovedDynamicProcessors.Num() - 1; Index >= 0; --Index)
	{
		const UMassProcessor* Processor = RemovedDynamicProcessors[Index].Get();
		if (IsFromUnloadedPackage(Processor))
		{
			UE_LOGF(LogMass, Verbose, "OnModulePackagesUnloaded: removed pruned dynamic processor %ls (%ls)"
				, *Processor->GetName(), *Processor->GetClass()->GetPackage()->GetName());
			RemovedDynamicProcessors.RemoveAtSwap(Index, 1, EAllowShrinking::No);

			// There is no need to rebuild processors for this because it's beeing rebuilt anyway
		}
	}
}

void FPhaseCoordinator::OnNewArchetype(const FMassArchetypeHandle& NewArchetype)
{
	for (const TUniquePtr<FPhaseGraphBuildState>& GraphBuildState : GraphBuildStates)
	{
		GraphBuildState->bNewArchetypes = true;
	}
}

#if WITH_MASSENTITY_DEBUG
TConstArrayView<TUniquePtr<FPhaseCoordinator::FPhaseGraphBuildState>> FPhaseCoordinator::DebugGetGraphBuildStates() const
{
	return GraphBuildStates;
}

TConstArrayView<int32> FPhaseCoordinator::DebugGetGroupMemberIndices(const FPhaseHandle Group) const
{
	return IsGroupHandle(Group) ? TConstArrayView<int32>(Phases[Group.GetIndex()]->GroupMemberIndices) : TConstArrayView<int32>();
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
TConstArrayView<FPhaseCoordinator::FPhaseGraphBuildState> FPhaseCoordinator::DebugGetProcessingGraphBuildStates() const
{
	return {};
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASSENTITY_DEBUG

} // namespace UE::Mass
