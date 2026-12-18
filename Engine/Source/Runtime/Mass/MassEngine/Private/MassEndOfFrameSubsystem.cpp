// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEndOfFrameSubsystem.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Mass/Debugger.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityTrace.h"
#include "Mass/ModuleElementLedger.h"
#include "Mass/PhaseCoordinator.h"
#include "Mass/ProcessingContext.h"
#include "MassEngineTypes.h"
#include "MassEntitySettings.h"
#include "MassEntitySettingsInternal.h"
#include "MassEntitySubsystem.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassRenderStateTeardown.h"
#include "Misc/CoreDelegates.h"
#include "ObjectTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEndOfFrameSubsystem)

namespace UE::MassEngine::EndOfFrame::Private
{
	bool bRunStagesInline = true;
	FAutoConsoleVariableRef CVarRunStagesInline(TEXT("mass.EndOfFrame.RunStagesInline"), bRunStagesInline
		, TEXT("Runs each stage's processors of the Mass end-of-frame pass on the game thread, without a runner task. The chunks of a parallel query still go to workers. No effect on a dedicated server, which always runs its stages this way."));
} // UE::MassEngine::EndOfFrame::Private

void UMassEndOfFrameSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	Collection.InitializeDependency<UMassEntitySubsystem>();
	const UWorld* World = GetWorld();
	if (World != nullptr && DoesCoreWaitForRequest(World->WorldType))
	{
		// A core created on request comes from one activation, so the rest of it is created as a dependency.
		// The stage processors look the signal subsystem up when the stages are built, and nothing else brings the teardown subsystem.
		Collection.InitializeDependency<UMassSignalSubsystem>();
		Collection.InitializeDependency<UMassRenderStateTeardownSubsystem>();
	}
	BindDelegates();
}

void UMassEndOfFrameSubsystem::PostInitialize()
{
	Super::PostInitialize();
	// Before play, like the component render state: a loading world or an editor world presents from its first draw.
	BuildStages();
}

void UMassEndOfFrameSubsystem::Deinitialize()
{
	UnbindDelegates();
	ReleaseStages();
	Super::Deinitialize();
}

bool UMassEndOfFrameSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return DoesCoreSupportWorldType(WorldType);
}

void UMassEndOfFrameSubsystem::BeginDestroy()
{
	// A world purged without cleanup skips Deinitialize, so the delegates come off here.
	UnbindDelegates();
	ReleaseStages();
	Super::BeginDestroy();
}

void UMassEndOfFrameSubsystem::BindDelegates()
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	EndOfFrameHandle = FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddUObject(this, &UMassEndOfFrameSubsystem::OnWorldPreSendAllEndOfFrameUpdates);
	TickEndHandle = FWorldDelegates::OnWorldTickEnd.AddUObject(this, &UMassEndOfFrameSubsystem::OnWorldTickEnd);
	EngineEndFrameHandle = FCoreDelegates::OnEndFrame.AddUObject(this, &UMassEndOfFrameSubsystem::OnEngineEndFrame);
	// The stage processors are held here, outside the phase coordinator's own sweep.
	// The ledger retires at OnPreExit and a registration after that would revive it, so none is made once the exit is requested.
	if (IsEngineExitRequested() == false)
	{
		UnloadParticipantHandle = UE::Mass::ModuleElementLedger::RegisterManifestUnloadParticipant(
			[this](const UE::Mass::FModuleUnloadContext&, const TSharedRef<const UE::Mass::FModuleUnloadManifest>& Manifest)
			{
				OnModulePackagesUnloaded(*Manifest);
				return UE::Mass::EModuleUnloadDisposition::Applied;
			}
			// Applied in the callback, so no parked work ever reaches a deadline.
			, [](UE::Mass::EModuleUnloadDeadline) {}
			, TEXT("MassEndOfFrameSubsystem"));
	}
	SubscribedSettings = GetMutableDefault<UMassEntitySettings>();
#if WITH_EDITOR
	SettingsChangeHandle = SubscribedSettings->GetOnSettingsChange().AddUObject(this, &UMassEndOfFrameSubsystem::RebuildStages);
#endif // WITH_EDITOR
	ProcessorsAddedHandle = FProcessorsAddedAccess::GetOnProcessorsAdded(*SubscribedSettings.Get())
		.AddUObject(this, &UMassEndOfFrameSubsystem::OnProcessorsAdded);
}

void UMassEndOfFrameSubsystem::UnbindDelegates()
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	ReleaseEndOfFramePoint();
	FWorldDelegates::OnWorldTickEnd.Remove(TickEndHandle);
	FCoreDelegates::OnEndFrame.Remove(EngineEndFrameHandle);
	TickEndHandle.Reset();
	EngineEndFrameHandle.Reset();
	if (UnloadParticipantHandle.IsValid())
	{
		UE::Mass::ModuleElementLedger::UnregisterUnloadParticipant(UnloadParticipantHandle);
	}
#if WITH_EDITOR
	if (UMassEntitySettings* Settings = SubscribedSettings.Get())
	{
		Settings->GetOnSettingsChange().Remove(SettingsChangeHandle);
	}
	SettingsChangeHandle.Reset();
#endif // WITH_EDITOR
	if (UMassEntitySettings* Settings = SubscribedSettings.Get())
	{
		FProcessorsAddedAccess::GetOnProcessorsAdded(*Settings).Remove(ProcessorsAddedHandle);
	}
	ProcessorsAddedHandle.Reset();
}

void UMassEndOfFrameSubsystem::BuildStages()
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	UMassEntitySettings* Settings = GetMutableDefault<UMassEntitySettings>();
	if (SettingsInitializedHandle.IsValid())
	{
		Settings->GetOnInitialized().Remove(SettingsInitializedHandle);
		SettingsInitializedHandle.Reset();
	}
	if (bStagesBuilt)
	{
		return;
	}
	// A world initialized ahead of engine init (the editor's startup world) waits for the processor list the stages are gathered from.
	Settings->BuildProcessorListAndPhases();
	if (Settings->HasBuiltProcessorList() == false)
	{
		SettingsInitializedHandle = Settings->GetOnInitialized().AddUObject(this, &UMassEndOfFrameSubsystem::BuildStages);
		return;
	}
	const UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World != nullptr ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (EntitySubsystem == nullptr)
	{
		return;
	}
	EntityManager = EntitySubsystem->GetMutableEntityManager().AsShared();

	BuildStage(SetupPipeline, SetupQueue, UE::MassEngine::EndOfFrameStageNames::Setup);
	BuildStage(ApplyPipeline, ApplyQueue, UE::MassEngine::EndOfFrameStageNames::Apply);
	ProcessorsAddedSerialAtBuild = FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings);
	bStagesBuilt = true;

#if WITH_MASSENTITY_DEBUG
	// The stage processors belong to no phase, so the debugger lists them through a provider of their own.
	FMassDebugger::RegisterProcessorDataProvider(TEXT("EndOfFrame"), EntityManager.ToSharedRef()
		, [WeakThis = TWeakObjectPtr<const UMassEndOfFrameSubsystem>(this)](TArray<const UMassProcessor*>& OutProcessors)
		{
			if (const UMassEndOfFrameSubsystem* Subsystem = WeakThis.Get())
			{
				for (const FMassRuntimePipeline* Pipeline : {&Subsystem->SetupPipeline, &Subsystem->ApplyPipeline})
				{
					for (const UMassProcessor* Processor : Pipeline->GetProcessorsView())
					{
						OutProcessors.Add(Processor);
					}
				}
			}
		});
#endif // WITH_MASSENTITY_DEBUG
}

void UMassEndOfFrameSubsystem::ReleaseStages()
{
	if (UMassEntitySettings* Settings = SubscribedSettings.Get())
	{
		Settings->GetOnInitialized().Remove(SettingsInitializedHandle);
	}
	SettingsInitializedHandle.Reset();
	if (bStagesBuilt == false)
	{
		return;
	}
	SetupQueue.SetProcessors({});
	ApplyQueue.SetProcessors({});
	SetupPipeline.Reset();
	ApplyPipeline.Reset();
	PendingStageProcessors.Reset();
	EntityManager.Reset();
	bStagesBuilt = false;
}

void UMassEndOfFrameSubsystem::OnProcessorsAdded(TConstArrayView<UMassProcessor*> AddedCDOs)
{
	using UE::Mass::Settings::Private::FProcessorsAddedAccess;
	// unbuilt stages read the settings when they get built
	const UMassEntitySettings* Settings = SubscribedSettings.Get();
	if (bStagesBuilt == false || Settings == nullptr || FProcessorsAddedAccess::GetProcessorsAddedSerial(*Settings) <= ProcessorsAddedSerialAtBuild)
	{
		return;
	}
	for (UMassProcessor* AddedCDO : AddedCDOs)
	{
		const FName DeclaredPhaseName = AddedCDO->GetProcessingPhaseName();
		if (DeclaredPhaseName == UE::MassEngine::EndOfFrameStageNames::Setup || DeclaredPhaseName == UE::MassEngine::EndOfFrameStageNames::Apply)
		{
			PendingStageProcessors.AddUnique(AddedCDO);
		}
	}

	// a signal processor subscribes when its instance initializes, so one held until the pass misses the signals raised before it;
	// held back where the pass would be too, at the engine loop's begin-frame broadcast only by an async processing window still open,
	// whose workers may signal while subscribing would grow the signal name map
	const UWorld* World = GetWorld();
	if (bStageExecuting == false && World != nullptr && World->bInTick == false
		&& EntityManager->IsProcessing() == false && EntityManager->IsFlushingCommands() == false)
	{
		ApplyPendingStageProcessors();
	}
}

void UMassEndOfFrameSubsystem::ApplyPendingStageProcessors()
{
	if (PendingStageProcessors.IsEmpty())
	{
		return;
	}
	ensureMsgf(bStageExecuting == false, TEXT("Mass end-of-frame pass: late-loaded stage processors applied while a stage was executing"));

	bool bSetupChanged = false;
	bool bApplyChanged = false;
	for (const TWeakObjectPtr<UMassProcessor>& WeakCDO : PendingStageProcessors)
	{
		const UMassProcessor* CDO = WeakCDO.Get();
		if (CDO == nullptr)
		{
			continue;
		}
		const bool bIsSetup = CDO->GetProcessingPhaseName() == UE::MassEngine::EndOfFrameStageNames::Setup;
		FMassRuntimePipeline& Pipeline = bIsSetup ? SetupPipeline : ApplyPipeline;
		const int32 NumBefore = Pipeline.Num();
		// unique by exact class, and filtered by execution flags, as the stage's own build is
		Pipeline.AppendUniqueRuntimeProcessorCopies(MakeArrayView(&CDO, 1), *this, EntityManager.ToSharedRef());
		if (Pipeline.Num() != NumBefore)
		{
			UE_LOGF(LogMassEngine, Log, "Mass end-of-frame pass: added late-loaded processor %ls to stage %ls", *CDO->GetName()
				, *CDO->GetProcessingPhaseName().ToString());
			if (bIsSetup)
			{
				bSetupChanged = true;
			}
			else
			{
				bApplyChanged = true;
			}
		}
	}
	PendingStageProcessors.Reset();

	if (bSetupChanged)
	{
		SetupQueue.SetProcessors(SetupPipeline.GetProcessorsView());
	}
	if (bApplyChanged)
	{
		ApplyQueue.SetProcessors(ApplyPipeline.GetProcessorsView());
	}
}

#if WITH_EDITOR
void UMassEndOfFrameSubsystem::RebuildStages(const FPropertyChangedEvent& /*PropertyChangedEvent*/)
{
	// The signal processors go with their received signals, so the pass drains them first.
	const bool bDrained = SendEndOfFrameUpdates();
	ensureMsgf(bDrained || bStagesBuilt == false, TEXT("Mass end-of-frame pass: the stages are rebuilt while the pass is held back, dropping the received signals"));
	ReleaseStages();
	BuildStages();
}
#endif // WITH_EDITOR

void UMassEndOfFrameSubsystem::BuildStage(FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue, const FName StageName)
{
	// The same sweep that seeds a declared processing phase, so a processor joins a stage with the one ProcessingPhaseName line.
	UE::Mass::FPhaseDescriptor Descriptor;
	Descriptor.Name = StageName;
	UE::Mass::Settings::AppendDeclaredProcessors(Descriptor);

	Pipeline.InitializeFromArray(Descriptor.SeedProcessors, *this, EntityManager.ToSharedRef());
	Queue.SetProcessors(Pipeline.GetProcessorsView());
}

void UMassEndOfFrameSubsystem::OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest)
{
	check(IsInGameThread());
	// The sweep edits the pipelines in place, with none of the parking FPhaseCoordinator does for a phase in flight.
	ensureMsgf(bStageExecuting == false, TEXT("Mass end-of-frame pass: a module unload reached the pass while a stage was executing"));
	const auto SweepStage = [&Manifest](FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue)
	{
		TArray<const UMassProcessor*> ProcessorsToRemove;
		for (const UMassProcessor* Processor : Pipeline.GetProcessorsView())
		{
			if (Processor != nullptr && Manifest.IsAffected(Processor->GetClass()))
			{
				ProcessorsToRemove.Add(Processor);
			}
		}
		if (ProcessorsToRemove.IsEmpty())
		{
			return;
		}
		for (const UMassProcessor* Processor : ProcessorsToRemove)
		{
			UE_LOGF(LogMassEngine, Verbose, "Mass end-of-frame pass: removed processor %ls (%ls)", *Processor->GetName(), *Processor->GetClass()->GetPackage()->GetName());
			Pipeline.RemoveProcessor(*Processor);
		}
		Queue.SetProcessors(Pipeline.GetProcessorsView());
	};
	SweepStage(SetupPipeline, SetupQueue);
	SweepStage(ApplyPipeline, ApplyQueue);

	PendingStageProcessors.RemoveAll([&Manifest](const TWeakObjectPtr<UMassProcessor>& WeakCDO)
		{
			const UMassProcessor* CDO = WeakCDO.Get();
			return CDO == nullptr || Manifest.IsAffected(CDO->GetClass());
		});
}

bool UMassEndOfFrameSubsystem::SendEndOfFrameUpdates()
{
	check(IsInGameThread());
	UWorld* World = GetWorld();
	if (bStagesBuilt == false || World == nullptr || EntityManager.IsValid() == false)
	{
		return false;
	}
	// The pass must not nest in a tick group (a scene capture from an actor tick), in a processing phase or in a command flush.
	// The frame's own end-of-frame point, or a fallback (the engine end of frame, the next tick's end), runs it once they are over.
	// A processing scope held open across the frame end holds back every entry point until it closes.
	if (World->bInTick || EntityManager->IsProcessing() || EntityManager->IsFlushingCommands())
	{
		return false;
	}
	bTickedSinceLastPass = false;
	ApplyPendingStageProcessors();

	// World time, so a paused or dilated world hands out the delta it shows and a fixed-step or replay run its own step.
	const double Now = World->GetTimeSeconds();
	const bool bFirstPass = LastPassFrame == MAX_uint64;
	const bool bRepeatInFrame = LastPassFrame == GFrameCounter;
	const float DeltaTime = (bFirstPass || bRepeatInFrame) ? 0.f : static_cast<float>(FMath::Max(0.0, Now - LastPassTimeSeconds));
	if (bRepeatInFrame == false)
	{
		LastPassTimeSeconds = Now;
	}
	LastPassFrame = GFrameCounter;

	TRACE_CPUPROFILER_EVENT_SCOPE(UMassEndOfFrameSubsystem::SendEndOfFrameUpdates);
#if OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED
	if (FMassTrace::IsManagerAllowedToTrace(*EntityManager))
	{
		UE_TRACE_MASS_SET_MANAGER_RECORDING_TIME(*EntityManager, FObjectTrace::GetWorldElapsedTime(World))
		if (UE_TRACE_CHANNELEXPR_IS_ENABLED(MassChannel))
		{
			FMassTrace::PrewarmOwnerId(&EntityManager->GetTraceOwnerInfo().Get());
		}
	}
#endif // OBJECT_TRACE_ENABLED && UE_MASS_TRACE_ENABLED

	// A skipped stage flushes nothing, so the commands deferred since the previous pass (an entity removal in a paused world) land here, before the gate reads the entities.
	if (EntityManager->Defer().HasPendingCommands())
	{
		EntityManager->FlushCommands();
	}
	RunStage(SetupPipeline, SetupQueue, DeltaTime);
	RunStage(ApplyPipeline, ApplyQueue, DeltaTime);
	return true;
}

void UMassEndOfFrameSubsystem::RunStage(const FMassRuntimePipeline& Pipeline, UE::Mass::FProcessingQueue& Queue, const float DeltaTime)
{
	// A queue execution costs a command flush, and a runner task when not inline, even for processors that would touch nothing.
	if (Pipeline.IsEmpty() || StageHasWork(Pipeline) == false)
	{
		return;
	}
	TGuardValue<bool> ExecutingGuard(bStageExecuting, true);
	// The game thread blocks on the stage and nearly every stage processor requires it, so a runner task on a worker only adds a wait.
	Queue.SetRunInline(UE::MassEngine::EndOfFrame::Private::bRunStagesInline);
	Queue.Execute(FMassProcessingContext(EntityManager.ToSharedRef(), DeltaTime), ENamedThreads::GameThread);
}

bool UMassEndOfFrameSubsystem::StageHasWork(const FMassRuntimePipeline& Pipeline) const
{
	for (UMassProcessor* Processor : Pipeline.GetProcessorsView())
	{
		if (Processor != nullptr && Processor->HasPendingWork(*EntityManager))
		{
			return true;
		}
	}
	return false;
}

void UMassEndOfFrameSubsystem::ReleaseEndOfFramePoint()
{
	check(IsInGameThread());
	if (EndOfFrameHandle.IsValid())
	{
		FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.Remove(EndOfFrameHandle);
		EndOfFrameHandle.Reset();
	}
}

void UMassEndOfFrameSubsystem::OnWorldPreSendAllEndOfFrameUpdates(UWorld* World)
{
	if (World == GetWorld())
	{
		SendEndOfFrameUpdates();
	}
}

void UMassEndOfFrameSubsystem::OnWorldTickEnd(UWorld* World, ELevelTick /*TickType*/, float /*DeltaSeconds*/)
{
	if (World != GetWorld())
	{
		return;
	}
	// A tick of an earlier engine frame that nothing presented gets its pass now, with this tick's work.
	// A commandlet ends no engine frame, so its world presents every other tick this way.
	// A second tick in the same engine frame waits for the frame's end instead.
	const uint64 EngineFrame = UEngine::GetEngineFrameCounter();
	const bool bPreviousTickUnpresented = bTickedSinceLastPass && LastTickEngineFrame < EngineFrame;
	bTickedSinceLastPass = true;
	LastTickEngineFrame = EngineFrame;
	if (bPreviousTickUnpresented)
	{
		SendEndOfFrameUpdates();
	}
}

void UMassEndOfFrameSubsystem::OnEngineEndFrame()
{
	// A headless game or a window that stopped drawing ticks its world without reaching the world's end-of-frame point.
	// The engine end of frame then runs the pass the tick is still owed.
	if (bTickedSinceLastPass)
	{
		SendEndOfFrameUpdates();
	}
}
