// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassProcessingPhaseManager.h"
#include "MassEntitySettings.h"
#include "MassEntitySettingsInternal.h"
#include "MassWorldUtils.h"
#include "Mass/ProcessingTypes.h"
#include "Mass/Debugger.h"
#include "Mass/Processor.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "Mass/ModuleElementLedger.h"
#include "MassEntitySubsystem.h"
#include "MassLogging.h"
#include "Engine/World.h"
#include "Misc/StringOutputDevice.h"
#include "ObjectTraceDefines.h"
#if OBJECT_TRACE_ENABLED
#include "ObjectTrace.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassProcessingPhaseManager)

namespace UE::Mass::Tweakables
{
	bool bMakePrePhysicsTickFunctionHighPriority = true;

	namespace
	{
	FAutoConsoleVariableRef CVars[] = {
		{TEXT("mass.MakePrePhysicsTickFunctionHighPriority"), bMakePrePhysicsTickFunctionHighPriority, TEXT("Whether to make the PrePhysics tick function high priority - can minimise GameThread waits by starting parallel work as soon as possible")},
	};
	} // anonymous namespace
} // namespace UE::Mass::Tweakables

namespace UE::Mass::Private
{
	ETickingGroup PhaseToTickingGroup[static_cast<int32>(EMassProcessingPhase::MAX)]
	{
		ETickingGroup::TG_PrePhysics, // EMassProcessingPhase::PrePhysics
		ETickingGroup::TG_StartPhysics, // EMassProcessingPhase::StartPhysics
		ETickingGroup::TG_DuringPhysics, // EMassProcessingPhase::DuringPhysics
		ETickingGroup::TG_EndPhysics,	// EMassProcessingPhase::EndPhysics
		ETickingGroup::TG_PostPhysics,	// EMassProcessingPhase::PostPhysics
		ETickingGroup::TG_LastDemotable, // EMassProcessingPhase::FrameEnd
	};

	TArray<UE::Mass::FPhaseDescriptor> BuildCanonicalPhaseDescriptors(TConstArrayView<FMassProcessingPhaseConfig> ProcessingPhasesConfig)
	{
		TArray<UE::Mass::FPhaseDescriptor> PhaseDescriptors;
		PhaseDescriptors.AddDefaulted(static_cast<int32>(EMassProcessingPhase::MAX));

		for (int32 PhaseAsInt = 0; PhaseAsInt < static_cast<int32>(EMassProcessingPhase::MAX); ++PhaseAsInt)
		{
			const EMassProcessingPhase Phase = static_cast<EMassProcessingPhase>(PhaseAsInt);
			UE::Mass::FPhaseDescriptor& Descriptor = PhaseDescriptors[PhaseAsInt];
			// deliberately the raw enum entry name, not display text - phase names key FindPhaseByName and the
			// ProcessingPhase_* object names, so they must not vary with the editor locale
			Descriptor.Name = FName(StaticEnum<EMassProcessingPhase>()->GetNameStringByValue(PhaseAsInt));
			Descriptor.WellKnownPhase = Phase;
			if (ProcessingPhasesConfig.IsValidIndex(PhaseAsInt))
			{
				Descriptor.GroupClass = ProcessingPhasesConfig[PhaseAsInt].PhaseGroupClass;
				Descriptor.SeedProcessors = ObjectPtrDecay(ProcessingPhasesConfig[PhaseAsInt].ProcessorCDOs);
			}
			// the canonical phases form the world-tick cycle: pending pause toggles latch at the cycle boundaries
			Descriptor.bIsCycleStart = (Phase == EMassProcessingPhase::PrePhysics);
			Descriptor.bIsCycleEnd = (Phase == EMassProcessingPhase::FrameEnd);
		}

		return PhaseDescriptors;
	}
} // namespace UE::Mass::Private

//----------------------------------------------------------------------//
//  FMassProcessingPhase
//----------------------------------------------------------------------//
FMassProcessingPhase::FMassProcessingPhase()
{
	bCanEverTick = true;
	bStartWithTickEnabled = false;
	SupportedTickTypes = (1 << LEVELTICK_All) | (1 << LEVELTICK_TimeOnly);
}

void FMassProcessingPhase::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
	if (ShouldTick(TickType) == false)
	{
		return;
	}

	checkf(PhaseManager, TEXT("Manager is null which is not a supported case. Either this FMassProcessingPhase has not been initialized properly or it's been left dangling after the FMassProcessingPhase owner got destroyed."));

	PhaseManager->ExecutePhaseFromTick(*this, DeltaTime, CurrentThread, MyCompletionGraphEvent);
}

FString FMassProcessingPhase::DiagnosticMessage()
{
	return (PhaseManager ? PhaseManager->GetName() : TEXT("NULL-MassProcessingPhaseManager")) + TEXT("[ProcessingPhaseTick]");
}

FName FMassProcessingPhase::DiagnosticContext(bool bDetailed)
{
	return TEXT("MassProcessingPhase");
}

void FMassProcessingPhase::Initialize(FMassProcessingPhaseManager& InPhaseManager, const EMassProcessingPhase InPhase
	, const ETickingGroup InTickGroup)
{
	PhaseManager = &InPhaseManager;
	Phase = InPhase;
	TickGroup = InTickGroup;
}

//----------------------------------------------------------------------//
// FMassProcessingPhaseManager
//----------------------------------------------------------------------//
FMassProcessingPhaseManager::FMassProcessingPhaseManager(EProcessorExecutionFlags InProcessorExecutionFlags)
	: ProcessorExecutionFlags(InProcessorExecutionFlags)
{
	// register the canonical phases up front (with no processors yet) so that phase handles and the
	// OnPhaseStart/OnPhaseEnd delegates are usable straight away - consumers commonly subscribe to phase
	// events before Initialize gets called
	Coordinator.RegisterPhases(UE::Mass::Private::BuildCanonicalPhaseDescriptors({}));

	// lifetime-long like the coordinator's: DeclaredPhaseRegistrations survive Deinitialize and feed the next Initialize
	auto SweepRegistrationRecords = [this](const UE::Mass::FModuleUnloadContext&, const TSharedRef<const UE::Mass::FModuleUnloadManifest>& Manifest)
	{
		// applied unconditionally: nothing this sweep invalidates is held across a call that reaches it - the dynamic-record
		// entry points finish with the record first, and it never resizes DeclaredPhaseRegistrations under Initialize's walk
		OnModulePackagesUnloaded(*Manifest);
		return UE::Mass::EModuleUnloadDisposition::Applied;
	};
	auto DeadlineUnreachable = [](const UE::Mass::EModuleUnloadDeadline)
	{
		// deadlines are broadcast only to parked work, and this participant never parks
		checkNoEntry();
	};
	UnloadParticipantHandle = UE::Mass::ModuleElementLedger::RegisterManifestUnloadParticipant(MoveTemp(SweepRegistrationRecords)
		, MoveTemp(DeadlineUnreachable), TEXT("MassProcessingPhaseManager"));
}

FMassProcessingPhaseManager::~FMassProcessingPhaseManager()
{
	UE::Mass::ModuleElementLedger::UnregisterUnloadParticipant(UnloadParticipantHandle);
	UnsubscribeFromProcessorsAdded();
}

void FMassProcessingPhaseManager::UnsubscribeFromProcessorsAdded()
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	// weak: a manager outliving Deinitialize can be destroyed after the settings CDO, during the exit purge
	if (UMassEntitySettings* Settings = SubscribedSettings.Get())
	{
		FProcessorsAddedAccess::GetOnProcessorsAdded(*Settings).Remove(ProcessorsAddedHandle);
	}
	SubscribedSettings.Reset();
	ProcessorsAddedHandle.Reset();
}

void FMassProcessingPhaseManager::OnProcessorsAdded(TConstArrayView<UMassProcessor*> AddedCDOs)
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	check(IsInGameThread());
	const UMassEntitySettings* Settings = SubscribedSettings.Get();
	if (Coordinator.IsInitialized() == false || Settings == nullptr
		|| FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings) <= ProcessorsAddedSerialAtInitialize)
	{
		return;
	}

	PruneDeclaredPhaseRegistrations();
	for (UMassProcessor* AddedCDO : AddedCDOs)
	{
		UE::Mass::FPhaseHandle Phase;
		const EMassProcessingPhase ResolvedPhase = AddedCDO->GetResolvedProcessingPhase();
		if (ResolvedPhase < EMassProcessingPhase::MAX)
		{
			Phase = Coordinator.GetPhaseHandle(ResolvedPhase);
		}
		else if (const FDeclaredPhaseRegistration* Registration = DeclaredPhaseRegistrations.FindByPredicate(
			[DeclaredName = AddedCDO->GetProcessingPhaseName()](const FDeclaredPhaseRegistration& Candidate)
			{
				return Candidate.Name == DeclaredName;
			}))
		{
			Phase = Registration->Phase;
		}

		if (Phase.IsValid() == false)
		{
			// a phase registered only on some worlds makes this a legitimate per-world outcome
			UE_LOGF(LogMass, Verbose, "%hs: %ls declares phase '%ls', which %ls does not register declaratively; not added."
				, __FUNCTION__, *AddedCDO->GetName(), *AddedCDO->GetProcessingPhaseName().ToString(), *GetName());
			continue;
		}
		Coordinator.AppendPhaseSeedProcessors(Phase, MakeArrayView(&AddedCDO, 1));
	}
}

void FMassProcessingPhaseManager::Initialize(UObject& InOwner, TConstArrayView<FMassProcessingPhaseConfig> InProcessingPhasesConfig, const FString& DependencyGraphFileName)
{
	Initialize(InOwner, InProcessingPhasesConfig, EMassPhaseManagerInitFlags::None);
}

void FMassProcessingPhaseManager::Initialize(UObject& InOwner, TConstArrayView<FMassProcessingPhaseConfig> InProcessingPhasesConfig
	, const EMassPhaseManagerInitFlags Flags)
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	UWorld* World = InOwner.GetWorld();

	Owner = &InOwner;

	ProcessorExecutionFlags = UE::Mass::Utils::DetermineProcessorExecutionFlags(World, ProcessorExecutionFlags);
	const uint8 SupportedTickTypes = UE::Mass::Utils::DetermineProcessorSupportedTickTypes(World);

	for (int32 PhaseAsInt = 0; PhaseAsInt < static_cast<int32>(EMassProcessingPhase::MAX); ++PhaseAsInt)
	{
		FMassProcessingPhase& ProcessingPhase = ProcessingPhases[PhaseAsInt];
		ProcessingPhase.Initialize(*this, static_cast<EMassProcessingPhase>(PhaseAsInt), UE::Mass::Private::PhaseToTickingGroup[PhaseAsInt]);
		ProcessingPhase.SupportedTickTypes = SupportedTickTypes;
	}

	// replacing the base phases' seeds here and the declared phases' below drops the appends an earlier subscription left queued for them;
	// phases added directly with RegisterPhase, not through RegisterDeclaredPhase, are not redefined here, so their queued appends stay
	Coordinator.Initialize(InOwner, UE::Mass::Private::BuildCanonicalPhaseDescriptors(InProcessingPhasesConfig), ProcessorExecutionFlags);

	// subscribing in the same call that copies the configs leaves no broadcast unseen in between;
	// the serial only skips the broadcasts this call accounts for, through the copied configs or the declared-phase re-resolution below
	UMassEntitySettings* Settings = GetMutableDefault<UMassEntitySettings>();
	ProcessorsAddedSerialAtInitialize = FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings);
	if (EnumHasAnyFlags(Flags, EMassPhaseManagerInitFlags::ReceiveLateLoadedProcessors))
	{
		if (ProcessorsAddedHandle.IsValid() == false)
		{
			SubscribedSettings = Settings;
			ProcessorsAddedHandle = FProcessorsAddedAccess::GetOnProcessorsAdded(*Settings)
				.AddRaw(this, &FMassProcessingPhaseManager::OnProcessorsAdded);
		}
	}
	else
	{
		UnsubscribeFromProcessorsAdded();
	}

	// re-resolve declaratively registered phases' seeds, matching the cadence at which the canonical
	// descriptors above just re-read the base phases' seeds from settings
	PruneDeclaredPhaseRegistrations();
	for (const FDeclaredPhaseRegistration& Registration : DeclaredPhaseRegistrations)
	{
		UE::Mass::FPhaseDescriptor Descriptor;
		Descriptor.Name = Registration.Name;
		for (const TWeakObjectPtr<UMassProcessor>& ExplicitSeed : Registration.ExplicitSeeds)
		{
			// a dead weak seed was reclaimed by module unload or GC since registration;
			// it stays tracked but is not handed to the coordinator this round
			if (UMassProcessor* Seed = ExplicitSeed.Get())
			{
				Descriptor.SeedProcessors.Add(Seed);
			}
		}
		UE::Mass::Settings::AppendDeclaredProcessors(Descriptor);
		Coordinator.SetPhaseSeedProcessors(Registration.Phase, Descriptor.SeedProcessors);
	}
}

void FMassProcessingPhaseManager::PruneDeclaredPhaseRegistrations()
{
	// a stored handle that no longer matches the by-name lookup means the phase was removed (or the phase
	// set reshaped, regenerating the coordinator serial)
	for (int32 Index = DeclaredPhaseRegistrations.Num() - 1; Index >= 0; --Index)
	{
		if (Coordinator.FindPhaseByName(DeclaredPhaseRegistrations[Index].Name) != DeclaredPhaseRegistrations[Index].Phase)
		{
			DeclaredPhaseRegistrations.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
}

void FMassProcessingPhaseManager::OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest)
{
	check(IsInGameThread());

	// resolved garbage-tolerant below: an entry already marked garbage still has to be recognized as the manifest's, not skipped as merely dead
	const auto IsFromUnloadedPackage = [&Manifest](const UObject* Object)
	{
		return Object && Manifest.IsAffected(Object->GetClass());
	};

	for (FDeclaredPhaseRegistration& Registration : DeclaredPhaseRegistrations)
	{
		Registration.ExplicitSeeds.RemoveAllSwap([&IsFromUnloadedPackage](const TWeakObjectPtr<UMassProcessor>& Seed)
			{
				return IsFromUnloadedPackage(Seed.Get(/*bEvenIfGarbage=*/true));
			}, EAllowShrinking::No);
	}

	for (auto It = DynamicProcessorRegistrations.CreateIterator(); It; ++It)
	{
		if (IsFromUnloadedPackage(It.Key().ResolveObjectPtrEvenIfGarbage()))
		{
			It.RemoveCurrent();
		}
	}
}

void FMassProcessingPhaseManager::Deinitialize()
{
	UnsubscribeFromProcessorsAdded();
	DynamicProcessorRegistrations.Reset();
	Coordinator.Deinitialize();
}

void FMassProcessingPhaseManager::ExecutePhaseFromTick(const FMassProcessingPhase& Phase, const float DeltaTime
	, const ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
#if OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED
	if (const TSharedPtr<FMassEntityManager>& LocalEntityManager = Coordinator.GetEntityManager())
	{
		if (FMassTrace::IsManagerAllowedToTrace(*LocalEntityManager))
		{
			if (const UWorld* World = LocalEntityManager->GetWorld())
			{
				UE_TRACE_MASS_SET_MANAGER_RECORDING_TIME(*LocalEntityManager, FObjectTrace::GetWorldElapsedTime(World))
			}
			if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
			{
				FMassTrace::PrewarmOwnerId(&LocalEntityManager->GetTraceOwnerInfo().Get());
			}
		}
	}
#endif // OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED

	Coordinator.ExecutePhase(Coordinator.GetPhaseHandle(Phase.Phase), DeltaTime, MyCompletionGraphEvent, CurrentThread);
}

const FGraphEventRef& FMassProcessingPhaseManager::TriggerPhase(const EMassProcessingPhase Phase, const float DeltaTime
	, const FGraphEventRef& MyCompletionGraphEvent, ENamedThreads::Type CurrentThread)
{
	check(Phase != EMassProcessingPhase::MAX);

	const FMassProcessingPhase& ProcessingPhase = ProcessingPhases[static_cast<int32>(Phase)];
	// before Initialize binds the tick functions their Phase member is still MAX - TriggerPhase is a no-op
	// then. Between Initialize and Start it reaches the coordinator, whose disarmed ExecutePhase makes it a
	// no-op as well. Manual triggering counts as a LEVELTICK_All tick, and honors tick-type suppression the
	// same way the tick-function path does.
	if (ProcessingPhase.Phase != EMassProcessingPhase::MAX && ProcessingPhase.ShouldTick(LEVELTICK_All))
	{
		ExecutePhaseFromTick(ProcessingPhase, DeltaTime, CurrentThread, MyCompletionGraphEvent);
	}

	return MyCompletionGraphEvent;
}

void FMassProcessingPhaseManager::Start(UWorld& World)
{
	UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(&World);

	if (ensure(EntitySubsystem))
	{
		Start(EntitySubsystem->GetMutableEntityManager().AsShared());
	}
	else
	{
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Error, "Called %s while missing the EntitySubsystem", __FUNCTION__);
	}
}

void FMassProcessingPhaseManager::Start(const TSharedRef<FMassEntityManager>& InEntityManager)
{
#if WITH_MASSENTITY_DEBUG
	FMassDebugger::RegisterProcessorDataProvider(TEXT("Phase-executed processors"), InEntityManager, [WeakThis = AsWeak()](TArray<const UMassProcessor*>& OutProcessors)
	{
		if (TSharedPtr<FMassProcessingPhaseManager> SharedThis = WeakThis.Pin())
		{
			for (const FMassProcessingPhase& Phase : SharedThis->ProcessingPhases)
			{
				// null once Deinitialize cleared the phase processors (or before Initialize created them)
				if (const UMassCompositeProcessor* PhaseProcessor = Phase.DebugGetPhaseProcessor())
				{
					OutProcessors.Add(PhaseProcessor);
					OutProcessors.Append(PhaseProcessor->GetChildProcessorsView());
				}
			}
		}
	});

	FMassDebugger::RegisterProcessorDataProvider(TEXT("Pruned processors"), InEntityManager, [WeakThis = AsWeak()](TArray<const UMassProcessor*>& OutProcessors)
	{
		if (TSharedPtr<FMassProcessingPhaseManager> SharedThis = WeakThis.Pin())
		{
			TConstArrayView<TUniquePtr<FPhaseGraphBuildState>> BuildStates = SharedThis->DebugGetGraphBuildStates();
			for (const TUniquePtr<FPhaseGraphBuildState>& State : BuildStates)
			{
				OutProcessors.Append(ObjectPtrDecay(State->LastResult.PrunedProcessors));
			}
		}
	});
#endif // WITH_MASSENTITY_DEBUG

	Coordinator.SetEntityManager(InEntityManager);

	if (UWorld* World = InEntityManager->GetWorld())
	{
		EnableTickFunctions(*World);
	}
}

void FMassProcessingPhaseManager::EnableTickFunctions(const UWorld& World)
{
	check(Coordinator.GetEntityManager());

	const bool bIsGameWorld = World.IsGameWorld();

	for (FMassProcessingPhase& Phase : ProcessingPhases)
	{
		if (UE::Mass::Tweakables::bMakePrePhysicsTickFunctionHighPriority && (Phase.Phase == EMassProcessingPhase::PrePhysics))
		{
			constexpr bool bHighPriority = true;
			Phase.SetPriorityIncludingPrerequisites(bHighPriority);
		}

		Phase.RegisterTickFunction(World.PersistentLevel);
		Phase.SetTickFunctionEnable(true);
#if WITH_MASSENTITY_DEBUG
		if (Phase.DebugGetPhaseProcessor() && bIsGameWorld)
		{
			// not logging this in the editor mode since it messes up the game-recorded vislog display (with its progressively larger timestamp)
			FStringOutputDevice Ar;
			Phase.DebugGetPhaseProcessor()->DebugOutputDescription(Ar);
			UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "Enabling phase %ls tick:\n%ls"
				, *UEnum::GetValueAsString(Phase.Phase), *Ar);
		}
#endif // WITH_MASSENTITY_DEBUG
	}

	if (bIsGameWorld)
	{
		// not logging this in the editor mode since it messes up the game-recorded vislog display (with its progressively larger timestamp)
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "MassProcessingPhaseManager %ls.%ls has been started"
			, *GetNameSafe(Owner.Get()), *GetName());
	}
}

void FMassProcessingPhaseManager::Stop()
{
	Coordinator.ClearEntityManager();

	for (FMassProcessingPhase& Phase : ProcessingPhases)
	{
		Phase.SetTickFunctionEnable(false);
	}

	if (UObject* LocalOwner = Owner.Get())
	{
		UWorld* World = LocalOwner->GetWorld();
		if (World && World->IsGameWorld())
		{
			// not logging this in editor mode since it messes up the game-recorded vislog display (with its progressively larger timestamp)
			UE_MASS_DEBUG_LOGF(LocalOwner, LogMass, Log, "MassProcessingPhaseManager %ls.%ls has been stopped"
				, *GetNameSafe(LocalOwner), *GetName());
		}
	}
}

void FMassProcessingPhaseManager::Pause()
{
	if (IsPaused() == false)
	{
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "Scheduling Pause for next FrameEnd phase");
	}

	Coordinator.Pause();
}

void FMassProcessingPhaseManager::Resume()
{
	if (IsPaused())
	{
		UE_MASS_DEBUG_LOGF(Owner.Get(), LogMass, Log, "Scheduling Resume for next PrePhysics phase");
	}

	Coordinator.Resume();
}

FString FMassProcessingPhaseManager::GetName() const
{
	return GetNameSafe(Owner.Get()) + TEXT("_MassProcessingPhaseManager");
}

UE::Mass::FPhaseHandle FMassProcessingPhaseManager::ResolveProcessorPhase(const TNotNull<const UMassProcessor*> Processor, const TNotNull<const ANSICHAR*> CallerName) const
{
	// varargs bypass TNotNull's implicit conversion, so the log sites take the raw pointer
	const ANSICHAR* Caller = CallerName;
	// the name-overrides-enum rule as the settings sweep applies it: a well-known phase, whether from the enum
	// or a declared name spelling enum-name resolution accepts (qualified, core-redirected), needs no phase lookup
	const EMassProcessingPhase ResolvedPhase = Processor->GetResolvedProcessingPhase();
	if (ResolvedPhase != EMassProcessingPhase::MAX)
	{
		return Coordinator.GetPhaseHandle(ResolvedPhase);
	}
	const FName DeclaredPhaseName = Processor->GetProcessingPhaseName();
	if (DeclaredPhaseName.IsNone())
	{
		ensureMsgf(false, TEXT("%hs, Misconfigured processor %s, marked as ProcessingPhase == MAX"), Caller, *Processor->GetName());
		return UE::Mass::FPhaseHandle();
	}
	const UE::Mass::FPhaseHandle Phase = Coordinator.FindPhaseByName(DeclaredPhaseName);
	if (Phase.IsValid() == false)
	{
		// a phase registered only on some worlds makes an unresolved name a legitimate per-world outcome
		UE_LOGF(LogMass, Warning, "%hs: processor %ls declares membership in phase '%ls', which is not registered with this manager's coordinator; ignoring the call"
			, Caller, *Processor->GetName(), *DeclaredPhaseName.ToString());
	}
	return Phase;
}

bool FMassProcessingPhaseManager::RegisterDynamicProcessor(UMassProcessor& Processor)
{
	if (!ensureMsgf(IsInGameThread(), TEXT("%hs is a game-thread operation - it mutates the manager's registration record"), __FUNCTION__))
	{
		return false;
	}
	const UE::Mass::FPhaseHandle Phase = ResolveProcessorPhase(&Processor, __FUNCTION__);
	if (Phase.IsValid() == false)
	{
		return false;
	}
	DynamicProcessorRegistrations.FindOrAdd(&Processor).ForwardedPhases.Add(Phase);
	Coordinator.RegisterDynamicProcessor(Processor, Phase);
	return true;
}

void FMassProcessingPhaseManager::UnregisterDynamicProcessor(UMassProcessor& Processor)
{
	if (!ensureMsgf(IsInGameThread(), TEXT("%hs is a game-thread operation - it mutates the manager's registration record"), __FUNCTION__))
	{
		return;
	}
	FDynamicProcessorRecord* Record = DynamicProcessorRegistrations.Find(&Processor);
	if (Record == nullptr)
	{
		// a failed RegisterDynamicProcessor leaves no record either, and already reported to its caller
		UE_LOGF(LogMass, Warning, "%hs: %ls has no registration with this manager to remove; ignoring the call"
			, __FUNCTION__, *Processor.GetName());
		return;
	}
	// each call consumes one outstanding registration, a still-valid handle first - a stale one (its phase
	// removed, which already dropped the phase's dynamic processors) forwards nothing
	int32 ConsumedIndex = Record->ForwardedPhases.IndexOfByPredicate([this](const UE::Mass::FPhaseHandle& Handle)
		{
			return Coordinator.IsValidHandle(Handle);
		});
	UE::Mass::FPhaseHandle ForwardedHandle;
	if (ConsumedIndex != INDEX_NONE)
	{
		ForwardedHandle = Record->ForwardedPhases[ConsumedIndex];
	}
	else if (ensureMsgf(Record->ForwardedPhases.IsEmpty() == false
		, TEXT("%hs: a record with no forwarded handles should have been erased by the consume paths"), __FUNCTION__))
	{
		ConsumedIndex = Record->ForwardedPhases.Num() - 1;
	}
	else
	{
		DynamicProcessorRegistrations.Remove(&Processor);
		return;
	}
	// the record is consumed before the coordinator call so no pointer into the map outlives this function's own writes
	Record->ForwardedPhases.RemoveAtSwap(ConsumedIndex, 1, EAllowShrinking::No);
	if (Record->ForwardedPhases.IsEmpty())
	{
		DynamicProcessorRegistrations.Remove(&Processor);
	}
	if (ForwardedHandle.IsValid())
	{
		Coordinator.UnregisterDynamicProcessor(Processor, ForwardedHandle);
	}
}

void FMassProcessingPhaseManager::RefreshDynamicProcessorScheduling(UMassProcessor& Processor)
{
	if (!ensureMsgf(IsInGameThread(), TEXT("%hs is a game-thread operation - it reads the manager's registration record"), __FUNCTION__))
	{
		return;
	}
	const FDynamicProcessorRecord* Record = DynamicProcessorRegistrations.Find(&Processor);
	if (Record == nullptr)
	{
		UE_LOGF(LogMass, Warning, "%hs: %ls has no registration with this manager to refresh; ignoring the call"
			, __FUNCTION__, *Processor.GetName());
		return;
	}
	// any still-valid recorded handle serves - it only passes the coordinator's validation; the entry to
	// refresh (and the phase it dirties) is resolved there by processor identity
	const UE::Mass::FPhaseHandle* ValidHandle = Record->ForwardedPhases.FindByPredicate([this](const UE::Mass::FPhaseHandle& Handle)
		{
			return Coordinator.IsValidHandle(Handle);
		});
	if (ValidHandle)
	{
		Coordinator.RefreshDynamicProcessorScheduling(Processor, *ValidHandle);
	}
}

UE::Mass::FPhaseHandle FMassProcessingPhaseManager::RegisterDeclaredPhase(UE::Mass::FPhaseDescriptor Descriptor)
{
	// checked before any mutation or settings work - the coordinator's own guards sit past both
	if (!ensureMsgf(IsInGameThread()
			, TEXT("%hs is a game-thread operation - it mutates the manager's registration tracking and drives the settings' processor-list build"), __FUNCTION__)
		|| !ensureMsgf(Coordinator.IsBusy() == false
			, TEXT("%hs called while the coordinator is busy - the settings' processor-list build it forces is not safe under a running phase"), __FUNCTION__))
	{
		return UE::Mass::FPhaseHandle();
	}

	// register/remove cycles between initializations leave stale entries for this prune, not only Initialize's
	PruneDeclaredPhaseRegistrations();

	// the pre-augmentation seed set (the caller's explicit seeds) is what re-resolution reruns against - see Initialize
	FDeclaredPhaseRegistration Registration;
	Registration.Name = Descriptor.Name;
	Registration.ExplicitSeeds.Reserve(Descriptor.SeedProcessors.Num());
	for (UMassProcessor* ExplicitSeed : Descriptor.SeedProcessors)
	{
		Registration.ExplicitSeeds.Add(ExplicitSeed);
	}

	UE::Mass::Settings::AppendDeclaredProcessors(Descriptor);

	const UE::Mass::FPhaseHandle Phase = Coordinator.RegisterPhase(Descriptor);
	if (Phase.IsValid())
	{
		Registration.Phase = Phase;
		DeclaredPhaseRegistrations.Add(MoveTemp(Registration));
	}
	return Phase;
}
