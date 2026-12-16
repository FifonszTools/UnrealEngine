// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "UObject/ObjectKey.h"
#include "Engine/EngineBaseTypes.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/Processor.h"
#include "Mass/PhaseCoordinator.h"
#include "Mass/ModuleUnloadTypes.h"
#include "Misc/EnumClassFlags.h"
#include "MassProcessingPhaseManager.generated.h"


struct FMassProcessingPhaseManager;
class UMassProcessor;
class UMassCompositeProcessor;
class UMassEntitySettings;
struct FMassArchetypeHandle;
struct FMassEntityManager;
struct FMassCommandBuffer;
struct FMassProcessingPhaseConfig;


USTRUCT()
struct FMassProcessingPhaseConfig
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = Mass, config)
	FName PhaseName;

	UPROPERTY(EditAnywhere, Category = Mass, config, NoClear)
	TSubclassOf<UMassCompositeProcessor> PhaseGroupClass = UMassCompositeProcessor::StaticClass();

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMassProcessor>> ProcessorCDOs;

#if WITH_EDITORONLY_DATA
	// this processor is available only in editor since it's used to present the user the order in which processors
	// will be executed when given processing phase gets triggered
	UPROPERTY(Transient)
	TObjectPtr<UMassCompositeProcessor> PhaseProcessor = nullptr;

	UPROPERTY(VisibleAnywhere, Category = Mass, Transient)
	FText Description;
#endif //WITH_EDITORONLY_DATA
};

/**
 * Tick-function shell binding one EMassProcessingPhase to the level tick. All the phase's actual state and
 * execution logic live in the owning manager's UE::Mass::FPhaseCoordinator - ExecuteTick just filters on the
 * tick type and forwards.
 */
struct FMassProcessingPhase : public FTickFunction
{
	using FOnPhaseEvent = UE::Mass::FOnPhaseEvent;

	MASSENTITY_API FMassProcessingPhase();
	FMassProcessingPhase(const FMassProcessingPhase& Other) = delete;
	FMassProcessingPhase& operator=(const FMassProcessingPhase& Other) = delete;

protected:
	// FTickFunction interface
	MASSENTITY_API virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
	MASSENTITY_API virtual FString DiagnosticMessage() override;
	MASSENTITY_API virtual FName DiagnosticContext(bool bDetailed) override;
	// End of FTickFunction interface

	bool ShouldTick(const ELevelTick TickType) const
	{
		return SupportedTickTypes & (1 << TickType);
	}

public:
	MASSENTITY_API void Initialize(FMassProcessingPhaseManager& InPhaseManager, const EMassProcessingPhase InPhase, const ETickingGroup InTickGroup);

	UE_DEPRECATED(6.0, "The phase processor now lives in the owning manager's UE::Mass::FPhaseCoordinator. "
		"Use the overload without the processor parameter.")
	void Initialize(FMassProcessingPhaseManager& InPhaseManager, const EMassProcessingPhase InPhase
		, const ETickingGroup InTickGroup, UMassCompositeProcessor&)
	{
		Initialize(InPhaseManager, InPhase, InTickGroup);
	}

	void AddSupportedTickType(const ELevelTick TickType)
	{
		SupportedTickTypes |= (1 << TickType);
	}
	void RemoveSupportedTickType(const ELevelTick TickType)
	{
		SupportedTickTypes &= ~(1 << TickType);
	}

#if WITH_MASSENTITY_DEBUG
	const UMassCompositeProcessor* DebugGetPhaseProcessor() const;
#endif // WITH_MASSENTITY_DEBUG

protected:
	friend FMassProcessingPhaseManager;

	EMassProcessingPhase Phase = EMassProcessingPhase::MAX;

private:
	FMassProcessingPhaseManager* PhaseManager = nullptr;
	uint8 SupportedTickTypes = 0;

	//-----------------------------------------------------------------------------
	// DEPRECATED
	//-----------------------------------------------------------------------------
protected:
	UE_DEPRECATED(5.9, "Parallel-execution completion flows through the owning manager's UE::Mass::FPhaseCoordinator; this function does nothing. Use the manager's GetOnPhaseEnd to run code when a phase completes.")
	void OnParallelExecutionDone(const float /*DeltaTime*/)
	{
	}

	UE_DEPRECATED(5.9, "Execution mode is now decided per phase by UE::Mass::FPhaseCoordinator (registration intent combined with the mass.FullyParallel console variable at phase start) and is no longer reflected here; this always returns the pre-coordinator default of true.")
	bool IsConfiguredForParallelMode() const
	{
		return true;
	}

	UE_DEPRECATED(5.9, "Execution mode is now decided per phase by UE::Mass::FPhaseCoordinator (registration intent combined with the mass.FullyParallel console variable at phase start); this function does nothing.")
	void ConfigureForParallelMode()
	{
	}

	UE_DEPRECATED(5.9, "Execution mode is now decided per phase by UE::Mass::FPhaseCoordinator (registration intent combined with the mass.FullyParallel console variable at phase start); this function does nothing.")
	void ConfigureForSingleThreadMode()
	{
	}
};

struct UE_DEPRECATED(6.0, "Use UE::Mass::FPhaseProcessorConfigurationHelper instead; it takes the seed processors "
		"directly and expects dynamic processors pre-filtered to the target phase.")
	FMassPhaseProcessorConfigurationHelper
{
	FMassPhaseProcessorConfigurationHelper(UMassCompositeProcessor& InOutPhaseProcessor, const FMassProcessingPhaseConfig& InPhaseConfig, UObject& InProcessorOuter, EMassProcessingPhase InPhase)
		: PhaseProcessor(InOutPhaseProcessor), PhaseConfig(InPhaseConfig), ProcessorOuter(InProcessorOuter), Phase(InPhase)
	{
	}

	/**
	 * @param InWorldExecutionFlags - provide EProcessorExecutionFlags::None to let underlying code decide
	 */
	void Configure(TArrayView<UMassProcessor* const> DynamicProcessors, TArray<TWeakObjectPtr<UMassProcessor>>& InOutRemovedDynamicProcessors
		, EProcessorExecutionFlags InWorldExecutionFlags, const TSharedRef<FMassEntityManager>& EntityManager
		, FMassProcessorDependencySolver::FResult& InOutOptionalResult)
	{
		TArray<UMassProcessor*> PhaseDynamicProcessors;
		for (UMassProcessor* Processor : DynamicProcessors)
		{
			checkf(Processor != nullptr, TEXT("Dynamic processor provided to MASS is null."));
			if (Processor->GetProcessingPhase() == Phase)
			{
				PhaseDynamicProcessors.Add(Processor);
			}
		}

		UE::Mass::FPhaseProcessorConfigurationHelper Helper(PhaseProcessor, PhaseConfig.ProcessorCDOs, ProcessorOuter);
		Helper.bInitializeCreatedProcessors = bInitializeCreatedProcessors;
		Helper.bIsGameRuntime = bIsGameRuntime;
		Helper.Configure(PhaseDynamicProcessors, InOutRemovedDynamicProcessors, InWorldExecutionFlags, EntityManager, InOutOptionalResult);
	}

	UMassCompositeProcessor& PhaseProcessor;
	const FMassProcessingPhaseConfig& PhaseConfig;
	UObject& ProcessorOuter;
	EMassProcessingPhase Phase;
	bool bInitializeCreatedProcessors = true;
	bool bIsGameRuntime = true;
};

/** Options for FMassProcessingPhaseManager::Initialize, decided anew by each call. */
enum class EMassPhaseManagerInitFlags : uint8
{
	None = 0,

	/**
	 * Receive the processors UMassEntitySettings' processors-added broadcast reports until the next Initialize or Deinitialize:
	 * auto-registering classes a load-notification rebuild lists whose path the settings have not announced yet.
	 * Each reported CDO is queued as a seed of its declared phase and instantiated at that phase's next start.
	 * Meant for managers initialized from the settings' phase configs, which those processors extend.
	 * A manager built from configs of its own should not set it: it would get base-phase seeds its configs never held,
	 * which ones depending on load and Initialize timing.
	 */
	ReceiveLateLoadedProcessors = 1 << 0,
};
ENUM_CLASS_FLAGS(EMassPhaseManagerInitFlags);

/**
 * The world-bound driver of Mass processing phases. Hosts a UE::Mass::FPhaseCoordinator (which owns the
 * phases' processor graphs and execution) plus one FMassProcessingPhase tick function per EMassProcessingPhase,
 * mapped to the corresponding ETickingGroup - making phase execution part of the regular world tick. Start
 * registers and enables the tick functions; arbitrary code can be run at phase boundaries via GetOnPhaseStart
 * and GetOnPhaseEnd. Phase-scheduling needs beyond the level tick can drive the coordinator directly - see
 * GetPhaseCoordinator.
 */
struct FMassProcessingPhaseManager : public TSharedFromThis<FMassProcessingPhaseManager>
{
public:
	using FPhaseGraphBuildState = UE::Mass::FPhaseCoordinator::FPhaseGraphBuildState;

	MASSENTITY_API explicit FMassProcessingPhaseManager(EProcessorExecutionFlags InProcessorExecutionFlags = EProcessorExecutionFlags::None);
	MASSENTITY_API virtual ~FMassProcessingPhaseManager();
	FMassProcessingPhaseManager(const FMassProcessingPhaseManager& Other) = delete;
	FMassProcessingPhaseManager& operator=(const FMassProcessingPhaseManager& Other) = delete;

	/**
	 * Direct access to the hosted coordinator, intended for executing and observing phases beyond the level tick
	 * (ExecutePhase, handle-keyed delegates, dynamic processors),
	 * and for binding an entity manager directly when Start's side effects are not wanted -
	 * that is how tick-less drivers (like the test phase managers) arm execution,
	 * skipping both Start's tick-function enabling and its debug processor-provider registration.
	 * Also a route to appending custom phases (FPhaseCoordinator::RegisterPhase); phases meant to pick up declared members belong in RegisterDeclaredPhase.
	 */
	UE::Mass::FPhaseCoordinator& GetPhaseCoordinator()
	{
		return Coordinator;
	}
	const UE::Mass::FPhaseCoordinator& GetPhaseCoordinator() const
	{
		return Coordinator;
	}

	const TSharedPtr<FMassEntityManager>& GetEntityManager() const
	{
		return Coordinator.GetEntityManager();
	}
	FMassEntityManager& GetEntityManagerRef()
	{
		return Coordinator.GetEntityManagerRef();
	}

	/** Retrieves OnPhaseStart multicast delegate's reference for a given Phase */
	FMassProcessingPhase::FOnPhaseEvent& GetOnPhaseStart(const EMassProcessingPhase Phase)
	{
		check(Phase < EMassProcessingPhase::MAX);
		check(static_cast<int32>(Phase) >= 0);
		return Coordinator.GetOnPhaseStart(Coordinator.GetPhaseHandle(Phase));
	}
	/** Retrieves OnPhaseEnd multicast delegate's reference for a given Phase */
	FMassProcessingPhase::FOnPhaseEvent& GetOnPhaseEnd(const EMassProcessingPhase Phase)
	{
		check(Phase < EMassProcessingPhase::MAX);
		check(static_cast<int32>(Phase) >= 0);
		return Coordinator.GetOnPhaseEnd(Coordinator.GetPhaseHandle(Phase));
	}

	/**
	 *  Populates the hosted coordinator's phases with Processors read from MassEntitySettings configuration.
	 *  Calling this function overrides previous configuration of Phases.
	 *  ProcessingPhasesConfig is copied during the call and no view of it is retained,
	 *  so callers may pass storage that is later mutated in place, such as the settings CDO's phase configs.
	 *  Same as the flags overload with EMassPhaseManagerInitFlags::None: the manager does not receive late-loaded processors.
	 */
	MASSENTITY_API void Initialize(UObject& InOwner, TConstArrayView<FMassProcessingPhaseConfig> ProcessingPhasesConfig, const FString& DependencyGraphFileName = TEXT(""));

	/**
	 * Populates the hosted coordinator's phases from ProcessingPhasesConfig, as the overload without flags does, with the given options.
	 * With EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors the manager also receives the processors
	 * UMassEntitySettings' processors-added broadcast reports after this call, until the next Initialize or Deinitialize;
	 * without it, a subscription a previous Initialize made is dropped.
	 * Either way, each RegisterDeclaredPhase phase is re-resolved here against the settings' current list,
	 * so late-loaded members present at this call join it whatever the flags.
	 * Seed appends still queued for the phases this call redefines, the base phases and this manager's RegisterDeclaredPhase phases, are dropped
	 * with each phase's accepted seed replacement, so those phases' seeds come from this call alone;
	 * a declared phase whose replacement FPhaseCoordinator::SetPhaseSeedProcessors rejects keeps its old seeds and its queued appends.
	 * Appends queued for phases added directly with FPhaseCoordinator::RegisterPhase, not through RegisterDeclaredPhase, stay queued.
	 * @param InOwner the object the phases' processors are created for; its world decides the tick types on every call,
	 *	and the execution flags only while neither the constructor nor an earlier Initialize has set them
	 * @param ProcessingPhasesConfig the base phases' processors, copied during the call
	 * @param Flags options for this initialization; nothing carries over from a previous call
	 */
	MASSENTITY_API void Initialize(UObject& InOwner, TConstArrayView<FMassProcessingPhaseConfig> ProcessingPhasesConfig
		, EMassPhaseManagerInitFlags Flags);

	/**
	 * Tears the phases down, disarming execution and unbinding the entity manager (IsRunning reports false
	 * afterwards). Needs to be called before destruction, ideally before owner's BeginDestroy (an FGCObject
	 * limitation of the embedded coordinator).
	 */
	MASSENTITY_API void Deinitialize();

	MASSENTITY_API const FGraphEventRef& TriggerPhase(const EMassProcessingPhase Phase, const float DeltaTime, const FGraphEventRef& MyCompletionGraphEvent
		, ENamedThreads::Type CurrentThread = ENamedThreads::GameThread);

	/**
	 *  Stores EntityManager associated with given world's MassEntitySubsystem and kicks off phase ticking.
	 */
	MASSENTITY_API void Start(UWorld& World);

	/**
	 *  Stores InEntityManager as the entity manager. It also kicks off phase ticking if the given InEntityManager is tied to a UWorld.
	 */
	MASSENTITY_API void Start(const TSharedRef<FMassEntityManager>& InEntityManager);
	MASSENTITY_API void Stop();
	bool IsRunning() const
	{
		return Coordinator.IsRunning();
	}

	/**
	 * Determine if this Phase Manager is currently paused.
	 *
	 * While paused, phases will transition as usual, but processors
	 * will not be executed.
	 *
	 * @return True if this PhaseManager is currently paused; else False
	 */
	bool IsPaused() const;

	/**
	 * Controls whether the processing-queue path blocks the calling (game) thread to completion during each phase,
	 * with non-pumping waits, so foreign game-thread tasks cannot be serviced mid-phase. Only has an effect while
	 * mass.UseProcessingQueue is true. Defaults to off, which is what game and PIE worlds run with.
	 * UMassEntityEditorSubsystem always enables it for the editor's own phase manager. Editor worlds driven by
	 * UMassSimulationSubsystem enable it through mass.Simulation.BlockMainThreadInEditorWorlds, which defaults to
	 * off to match game behavior.
	 */
	void SetBlockMainThreadDuringProcessing(const bool bInBlock)
	{
		Coordinator.SetBlockMainThreadDuringProcessing(bInBlock);
	}
	bool ShouldBlockMainThreadDuringProcessing() const
	{
		return Coordinator.ShouldBlockMainThreadDuringProcessing();
	}

	/**
	 * Pause this phase manager at the earliest opportunity (on next FrameEnd phase end).
	 * This allows the current phase cycle to complete before the pause takes effect.
	 */
	MASSENTITY_API void Pause();

	/**
	 * Unpause this phase manager at the earliest opportunity (on next PrePhysics phase start).
	 */
	MASSENTITY_API void Resume();

	MASSENTITY_API FString GetName() const;

	/**
	 * Registers a dynamic processor.
	 * This needs to be a fully formed processor and will be slotted in during the next tick.
	 * Keyed on the processor's declared phase: ProcessingPhaseName when set, the configured ProcessingPhase otherwise.
	 * A declared name resolves against the coordinator's registered phases, appended ones included, then against the well-known names.
	 * The coordinator's handle-keyed overload remains the route for targeting a phase the processor does not itself declare.
	 * @return whether the registration was accepted and forwarded (the coordinator's execution-flags filter may still skip it, see FPhaseCoordinator::RegisterDynamicProcessor);
	 *	false (warning-logged) when the declared phase name is not registered, re-register once the phase exists.
	 */
	MASSENTITY_API bool RegisterDynamicProcessor(UMassProcessor& Processor);
	/**
	 * Removes a previously registered dynamic processor, consuming this manager's registration record.
	 * An unregister of a registration whose phase has since been removed is a quiet no-op.
	 * A processor with no registration here, including one whose RegisterDynamicProcessor returned false, is a warning-logged no-op.
	 * Coordinator-registered processors are the coordinator's to unregister.
	 */
	MASSENTITY_API void UnregisterDynamicProcessor(UMassProcessor& Processor);
	/**
	 * Queues a rebuild of the processor's phase graph, applied when that phase next executes, to pick up scheduling
	 * changes such as its game thread requirement or execution order. Does not re-initialize the processor or move
	 * it between phases.
	 */
	MASSENTITY_API void RefreshDynamicProcessorScheduling(UMassProcessor& Processor);

	/**
	 * Appends a custom phase (see FPhaseCoordinator::RegisterPhase) with declarative membership applied and kept current.
	 * Auto-registering processors declaring the phase's name (UMassProcessor::ProcessingPhaseName)
	 * are appended to the descriptor's seeds now (UE::Mass::Settings::AppendDeclaredProcessors).
	 * The membership is re-resolved on every Initialize, the same cadence at which base phases re-read their seeds from settings.
	 * Game thread, between phase executions only (both ensured).
	 * @param Descriptor the phase's registration-time description; explicit seeds are kept alongside the declared ones, across re-resolutions too.
	 * @return handle of the newly appended phase; an invalid handle if the descriptor got rejected.
	 */
	MASSENTITY_API UE::Mass::FPhaseHandle RegisterDeclaredPhase(UE::Mass::FPhaseDescriptor Descriptor);

	FTickFunction& GetProcessingPhaseTickFunction(EMassProcessingPhase Phase)
	{
		check(Phase < EMassProcessingPhase::MAX);
		check(static_cast<int32>(Phase) >= 0);
		return ProcessingPhases[static_cast<int32>(Phase)];
	}

	const FTickFunction& GetProcessingPhaseTickFunction(EMassProcessingPhase Phase) const
	{
		check(Phase < EMassProcessingPhase::MAX);
		check(static_cast<int32>(Phase) >= 0);
		return ProcessingPhases[static_cast<int32>(Phase)];
	}

#if WITH_MASSENTITY_DEBUG
	TConstArrayView<FMassProcessingPhase>  DebugGetProcessingPhases() const;
	TConstArrayView<TUniquePtr<FPhaseGraphBuildState>> DebugGetGraphBuildStates() const;

	UE_DEPRECATED(5.9, "The build states moved behind TUniquePtr and no contiguous view of them exists - use DebugGetGraphBuildStates. This function returns an empty view.")
	TConstArrayView<FPhaseGraphBuildState> DebugGetProcessingGraphBuildStates() const;
#endif // WITH_MASSENTITY_DEBUG

protected:
	/** Override this function if you want to modify how the phase tick functions get executed. */
	MASSENTITY_API virtual void EnableTickFunctions(const UWorld& World);

	friend FMassProcessingPhase;

	/**
	 *  Called by the given Phase's tick function; applies driver-side (Engine-coupled) per-phase work,
	 *  then forwards to the coordinator's ExecutePhase.
	 */
	MASSENTITY_API void ExecutePhaseFromTick(const FMassProcessingPhase& Phase, float DeltaTime
		, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent);

	/**
	 * Maps a processor to the phase its configuration declares (ProcessingPhaseName first, ProcessingPhase as the fallback).
	 * Unresolvable declarations are diagnosed under the caller's name.
	 * @param Processor the processor whose declaration to resolve.
	 * @param CallerName the entry point named in the diagnostics.
	 * @return the declared phase's handle; an invalid handle when the declaration does not resolve.
	 */
	MASSENTITY_API UE::Mass::FPhaseHandle ResolveProcessorPhase(TNotNull<const UMassProcessor*> Processor, TNotNull<const ANSICHAR*> CallerName) const;

protected:
	UE::Mass::FPhaseCoordinator Coordinator;

	FMassProcessingPhase ProcessingPhases[static_cast<uint8>(EMassProcessingPhase::MAX)];

	TWeakObjectPtr<UObject> Owner;

	EProcessorExecutionFlags ProcessorExecutionFlags = EProcessorExecutionFlags::None;

	/**
	 * One record per processor with manager-routed dynamic registrations outstanding.
	 * Unregister and refresh consume the record rather than re-resolving the declared name, which may have started resolving since registration.
	 */
	struct FDynamicProcessorRecord
	{
		/** One handle per forwarded registration - a processor may be registered into several phases at once. */
		TArray<UE::Mass::FPhaseHandle, TInlineAllocator<1>> ForwardedPhases;
	};
	TMap<TObjectKey<UMassProcessor>, FDynamicProcessorRecord> DynamicProcessorRegistrations;

	/**
	 * One entry per RegisterDeclaredPhase call, driving seed re-resolution on Initialize.
	 * Stale entries (phase removed, or the phase set reshaped) are pruned by Initialize and RegisterDeclaredPhase.
	 */
	struct FDeclaredPhaseRegistration
	{
		UE::Mass::FPhaseHandle Phase;
		FName Name;
		/**
		 * The caller's explicit seeds, held weakly.
		 * The coordinator's module-unload scrub drops a reclaimed seed from its rooted copy while the phase lives; re-resolution skips dead entries.
		 */
		TArray<TWeakObjectPtr<UMassProcessor>> ExplicitSeeds;
	};
	TArray<FDeclaredPhaseRegistration> DeclaredPhaseRegistrations;

	/** Drops tracking entries whose phase no longer stands under their name (removed, or the set reshaped). */
	MASSENTITY_API void PruneDeclaredPhaseRegistrations();

	/**
	 * Manifest unload sweep over the two registration records above: explicit seeds and dynamic-registration keys
	 * whose class the manifest names are removed.
	 * Seeds: a re-resolution (Initialize) before the collection must not hand the coordinator an explicit seed from a dying package
	 * (the declared ones are swept by the settings' participant).
	 * Keys: an unregister for a dying processor arriving after the broadcast must not forward to the coordinator, whose drain
	 * would call into the unloaded class (FPhaseCoordinator::UnregisterDynamicProcessorInternal's ShouldExecute check).
	 */
	MASSENTITY_API void OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest);

	UE::Mass::FModuleUnloadParticipantHandle UnloadParticipantHandle;

private:
	/**
	 * Handler of UMassEntitySettings' processors-added broadcast (UE::Mass::Settings::Private::FProcessorsAddedAccess):
	 * queues each added CDO as a seed of its declared phase on the coordinator
	 * (FPhaseCoordinator::AppendPhaseSeedProcessors), so an initialized manager instantiates late-loaded processors at the phase's next start.
	 * A well-known phase always resolves; another declared name resolves only against this manager's RegisterDeclaredPhase phases,
	 * the phases whose membership is declarative. A name this manager does not register is skipped quietly.
	 */
	void OnProcessorsAdded(TConstArrayView<UMassProcessor*> AddedCDOs);

	void UnsubscribeFromProcessorsAdded();

	FDelegateHandle ProcessorsAddedHandle;
	TWeakObjectPtr<UMassEntitySettings> SubscribedSettings;

	/**
	 * The settings' processors-added serial as of the last Initialize: broadcasts at or below it were already accounted for by that Initialize,
	 * through the copied configs or the declared-phase re-resolution.
	 */
	uint32 ProcessorsAddedSerialAtInitialize = 0;

	//-----------------------------------------------------------------------------
	// DEPRECATED
	//-----------------------------------------------------------------------------
protected:
	UE_DEPRECATED(6.0, "Use RegisterDynamicProcessor instead. Registration is now deferred to the next phase boundary rather than applied immediately.")
	void RegisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor)
	{
		RegisterDynamicProcessor(*Processor);
	}

	UE_DEPRECATED(6.0, "Use UnregisterDynamicProcessor instead. "
		"Unregistration is now deferred to the next phase boundary rather than applied immediately.")
	void UnregisterDynamicProcessorInternal(TNotNull<UMassProcessor*> Processor)
	{
		UnregisterDynamicProcessor(*Processor);
	}

	UE_DEPRECATED(6.0, "Pending dynamic-processor operations are drained by the hosted UE::Mass::FPhaseCoordinator from a single "
		"cross-phase queue at the start of the next phase execution, whichever phase that is; this function does nothing.")
	void HandlePendingDynamicProcessorOperations(const int32 /*PhaseIndex*/)
	{
	}

	UE_DEPRECATED(6.0, "Phases are registered with the hosted UE::Mass::FPhaseCoordinator during Initialize; this function does nothing.")
	void CreatePhases()
	{
	}

	UE_DEPRECATED(6.0, "Phase start flows through UE::Mass::FPhaseCoordinator::ExecutePhase; this function does nothing. "
		"Use GetOnPhaseStart to run code when a phase starts.")
	void OnPhaseStart(FMassProcessingPhase& /*Phase*/)
	{
	}

	UE_DEPRECATED(6.0, "Phase end flows through UE::Mass::FPhaseCoordinator::ExecutePhase; this function does nothing. "
		"Use GetOnPhaseEnd to run code when a phase completes.")
	void OnPhaseEnd(FMassProcessingPhase& /*Phase*/)
	{
	}

	UE_DEPRECATED(6.0, "The hosted UE::Mass::FPhaseCoordinator observes archetype creation itself; this function does nothing.")
	void OnNewArchetype(const FMassArchetypeHandle& /*NewArchetype*/)
	{
	}

#if WITH_MASSENTITY_DEBUG
	UE_DEPRECATED(6.0, "Vestigial hook: it was already empty in 5.8 and the phase manager no longer subscribes to the debugger's "
		"entity-manager events. Bind FMassDebugger::OnEntityManagerInitialized directly if you need the notification.")
	void OnDebugEntityManagerInitialized(const FMassEntityManager&)
	{
	}

	UE_DEPRECATED(6.0, "Vestigial hook: it was already empty in 5.8 and the phase manager no longer subscribes to the debugger's "
		"entity-manager events. Bind FMassDebugger::OnEntityManagerDeinitialized directly if you need the notification.")
	void OnDebugEntityManagerDeinitialized(const FMassEntityManager&)
	{
	}
#endif // WITH_MASSENTITY_DEBUG
};

//----------------------------------------------------------------------//
// inlines
//----------------------------------------------------------------------//
#if WITH_MASSENTITY_DEBUG
inline const UMassCompositeProcessor* FMassProcessingPhase::DebugGetPhaseProcessor() const
{
	return PhaseManager
		? PhaseManager->GetPhaseCoordinator().GetPhaseProcessor(PhaseManager->GetPhaseCoordinator().GetPhaseHandle(Phase))
		: nullptr;
}

inline TConstArrayView<FMassProcessingPhase>  FMassProcessingPhaseManager::DebugGetProcessingPhases() const
{
	return MakeArrayView(ProcessingPhases, static_cast<uint8>(EMassProcessingPhase::MAX));
}

inline TConstArrayView<TUniquePtr<FMassProcessingPhaseManager::FPhaseGraphBuildState>>
	FMassProcessingPhaseManager::DebugGetGraphBuildStates() const
{
	return Coordinator.DebugGetGraphBuildStates();
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
inline TConstArrayView<FMassProcessingPhaseManager::FPhaseGraphBuildState> FMassProcessingPhaseManager::DebugGetProcessingGraphBuildStates() const
{
	return {};
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASSENTITY_DEBUG

inline bool FMassProcessingPhaseManager::IsPaused() const
{
	return Coordinator.IsPaused();
}
