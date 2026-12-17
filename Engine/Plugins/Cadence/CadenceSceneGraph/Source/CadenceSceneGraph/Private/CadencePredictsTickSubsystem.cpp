// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadencePredictsTickSubsystem.h"
#include "CadenceSceneGraphMemory.h"

#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "ExecutionPhase.h"
#include "ExecutionSubsystem.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "TickEvents.h"
#include "VerseExecution.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadencePredictsTickSubsystem)

namespace UE::CadenceSceneGraph::Private
{
	/**
	 * The phases Cadence replays: the ones a tick group runs.
	 * EndFrame is never predicted.
	 */
	TConstArrayView<ETickingGroup> ResimulatedPhaseGroups()
	{
		static const ETickingGroup Groups[] = { TG_PrePhysics, TG_StartPhysics, TG_DuringPhysics, TG_EndPhysics, TG_PostPhysics };
		return Groups;
	}

	static bool GPredictsTick = true;
	static FAutoConsoleVariableRef CVarPredictsTick(
		TEXT("cadence.PredictsTick"),
		GPredictsTick,
		TEXT("Clients run the <predicts> TickEvents handlers Predicts delivered, and Cadence replays them.\n")
		TEXT("0 = a client runs none of them and tracks nothing for them. Needs cadence.Enable."));

	/** Predicted ticking runs for World: the cvar is on and Cadence is enabled there. */
	bool IsPredictsTickEnabled(const UWorld* World)
	{
		return GPredictsTick && UCadenceSubsystem::GetActiveFor(World) != nullptr;
	}
}

bool UCadencePredictsTickSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UCadencePredictsTickSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	/** The dependencies allocate as themselves; what follows is the scene graph's. */
	UCadenceSubsystem* Cadence = Collection.InitializeDependency<UCadenceSubsystem>();
	UWorldExecutionSubsystem* Execution = Collection.InitializeDependency<UWorldExecutionSubsystem>();
	LLM_SCOPE_BYTAG(Cadence_SceneGraph);
	const verse::tick_events* TickEvents = verse::tick_events::FindForWorld(GetWorld());
	if (Cadence == nullptr || Execution == nullptr || TickEvents == nullptr)
	{
		return;
	}

	/** Replayed frames and alignment steps come from Cadence's predicted step. */
	Cadence->OnPredictedStep().AddUObject(this, &UCadencePredictsTickSubsystem::StepPhases);

	/** A forward frame: one node per phase, in the phase's own window, where the server runs its subscriptions. */
	const FString WorldName = GetWorld()->GetName();
	for (ETickingGroup Group : UE::CadenceSceneGraph::Private::ResimulatedPhaseGroups())
	{
		const verse::execution_listenable* Listenable = TickEvents->GetPhaseListenable(Group);
		IExecutionPhase* Phase = Listenable != nullptr ? Listenable->GetPhase() : nullptr;
		if (Phase == nullptr)
		{
			continue;
		}
		const FName Name(*FString::Printf(TEXT("PredictsTick_%d_%s"), static_cast<int32>(Group), *WorldName));
		TExecuteFn Run = [this, Group](float DeltaTime) { RunDeliveredFunctions(DeltaTime, Group); };
		IExecutionRegistrar& Registrar = *Phase;
		PhaseNodes[Group] = Registrar.RegisterFunction(Name, MoveTemp(Run));
	}
}

void UCadencePredictsTickSubsystem::Deinitialize()
{
	if (UCadenceSubsystem* Cadence = GetWorld() ? GetWorld()->GetSubsystem<UCadenceSubsystem>() : nullptr)
	{
		Cadence->OnPredictedStep().RemoveAll(this);
	}

	/** The execution subsystem may be gone already with its phase windows. */
	/** The nodes registered through them are this subsystem's to drop. */
	if (UExecutionSubsystem* ExecutionSystem = UExecutionSubsystem::Get())
	{
		UnregisterPhaseNodes(ExecutionSystem->GetManager());
	}

	Super::Deinitialize();
}

void UCadencePredictsTickSubsystem::BeginDestroy()
{
	/** A world purged without CleanupWorld skips Deinitialize: the nodes go while the manager is still reachable, a no-op after Deinitialize. */
	if (FExecutionManager* Manager = FExecutionManager::TryGet())
	{
		UnregisterPhaseNodes(*Manager);
	}

	Super::BeginDestroy();
}

void UCadencePredictsTickSubsystem::UnregisterPhaseNodes(FExecutionManager& Manager)
{
	for (FUpdateConnector& Node : PhaseNodes)
	{
		if (Node.IsConnected())
		{
			Manager.Unregister(Node);
		}
	}
}

UObject* UCadencePredictsTickSubsystem::PredictedStateOwnerOf(UObject* Object) const
{
	return PredictedStateOwnerResolver.IsBound() ? PredictedStateOwnerResolver.Execute(Object) : Object;
}

void UCadencePredictsTickSubsystem::SetPredictedStateOwnerResolver(FCadencePredictedStateOwner Resolver)
{
	PredictedStateOwnerResolver = MoveTemp(Resolver);
}

void UCadencePredictsTickSubsystem::StepPhases(float DeltaTime)
{
	for (ETickingGroup Group : UE::CadenceSceneGraph::Private::ResimulatedPhaseGroups())
	{
		RunDeliveredFunctions(DeltaTime, Group);
	}
}

void UCadencePredictsTickSubsystem::RunDeliveredFunctions(float DeltaTime, ETickingGroup Group)
{
	/** Nothing on the server, whose handlers are subscriptions the phase runs itself, and nothing while predicted ticking is off. */
	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client || !UE::CadenceSceneGraph::Private::IsPredictsTickEnabled(World))
	{
		return;
	}
	const verse::tick_events* TickEvents = verse::tick_events::FindForWorld(World);
	const verse::execution_listenable* Listenable = TickEvents != nullptr ? TickEvents->GetPhaseListenable(Group) : nullptr;
	if (Listenable == nullptr)
	{
		return;
	}

	/** An alignment step integrates only the objects the server's state restored, segment by segment: a handler runs for its own object or for its entity's transform. */
	UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
	const bool bAlignmentStep = Cadence->IsAlignmentStepActive();
	const TSet<UObject*>& AlignmentStepObjects = Cadence->GetAlignmentStepObjects();
	/** Timed as the Verse resim while a resimulated frame or an alignment step runs the handlers; a forward frame's handlers are the engine tick's. */
	TOptional<UE::Cadence::FCadencePerfScope> VerseResimScope;
	if (UCadenceSubsystem::IsResimulatingFrame(World))
	{
		VerseResimScope.Emplace(&Cadence->GetPerfCountersMutable(), UE::Cadence::EPerfPhase::VerseResim);
	}
	if (bAlignmentStep && AlignmentStepObjects.IsEmpty())
	{
		return;
	}

	/** Forward predicted work: the forces it applies count as input-driven, as the old predicted ticks' did. */
	/** The capture opens at the first function that runs, so an empty phase costs none. */
	/** A forward frame steps by what the physics clock advances, dilation included, so the state keeps to the instant its stamp names; a replay or alignment step brings its own delta. */
	const double StepDeltaSeconds = static_cast<double>(Cadence->HasForwardFrameDelta() ? Cadence->GetForwardFrameDeltaSeconds() : DeltaTime);
	TOptional<UCadenceSubsystem::FInputDispatchCaptureScope> Capture;
	Listenable->InvokePredictsHandlers(StepDeltaSeconds, [this, World, Group, bAlignmentStep, &AlignmentStepObjects, &Capture](UObject* Self)
	{
		/** In an alignment step a handler runs in each segment that holds its own object or its entity's transform; the step holds the states of the objects a segment is not for, and a flag or count a run flips is judged as it landed. */
		if (bAlignmentStep && !AlignmentStepObjects.Contains(Self) && !AlignmentStepObjects.Contains(PredictedStateOwnerOf(Self)))
		{
			return false;
		}
		if (!Capture.IsSet())
		{
			PhaseHandlersBegin.Broadcast(Group);
			Capture.Emplace(World);
		}
		return true;
	});
	if (Capture.IsSet())
	{
		PhaseHandlersEnd.Broadcast(Group);
	}
}

void UCadencePredictsTickSubsystem::GetResimulatedHandlerObjects(TArray<UObject*>& OutObjects) const
{
	/** Nothing to track while predicted ticking is off. */
	const verse::tick_events* TickEvents = UE::CadenceSceneGraph::Private::IsPredictsTickEnabled(GetWorld()) ? verse::tick_events::FindForWorld(GetWorld()) : nullptr;
	if (TickEvents == nullptr)
	{
		return;
	}
	/** Each object once, in the order first met: an object with several handlers is one source. */
	TSet<UObject*> Seen;
	Seen.Append(OutObjects);
	for (ETickingGroup Group : UE::CadenceSceneGraph::Private::ResimulatedPhaseGroups())
	{
		if (const verse::execution_listenable* Listenable = TickEvents->GetPhaseListenable(Group))
		{
			Listenable->ForEachPredictsHandler([&OutObjects, &Seen](UObject* Self)
			{
				bool bAlreadySeen = false;
				if (Self != nullptr)
				{
					Seen.Add(Self, &bAlreadySeen);
				}
				if (Self != nullptr && !bAlreadySeen)
				{
					OutObjects.Add(Self);
				}
			});
		}
	}
}
