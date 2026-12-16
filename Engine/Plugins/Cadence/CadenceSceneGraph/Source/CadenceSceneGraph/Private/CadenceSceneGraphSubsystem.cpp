// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceSceneGraphSubsystem.h"

#include "CadenceEntityStateSource.h"
#include "CadencePredictsTickSubsystem.h"
#include "CadencePredictsVarStateSource.h"
#include "CadencePredictsVarsSubsystem.h"
#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "ExecutionEngine.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Math/UnrealMathUtility.h"
#include "PhysicsReplicationEntityComponent.h"
#include "PossessableComponent.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "VerseEvent.h"
#include "VerseInputEventsBase.h"
#include "VerseInputReplicatedDataComponent.h"
#include "VerseVM/VVMVerseClass.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceSceneGraphSubsystem)

namespace UE::CadenceSceneGraph::Private
{
	/**
	 * The entity Object is or belongs to: itself, or the nearest entity up its outer chain,
	 * which every component and inner object of an entity is outered to.
	 */
	verse::entity* EntityOwning(UObject* Object)
	{
		if (verse::entity* Entity = Cast<verse::entity>(Object))
		{
			return Entity;
		}
		return Object != nullptr ? Object->GetTypedOuter<verse::entity>() : nullptr;
	}

	/**
	 * Cadence frames a transform stays offered after predicted code last touched it, measured from the head:
	 * longer than the state ring, so a transform a deep rewind re-reads is still tracked
	 * when the replay reaches it, and short enough that a one-off read does not keep a ring forever.
	 */
	constexpr uint64 PredictedAccessKeepFrames = 300;
	static_assert(PredictedAccessKeepFrames > static_cast<uint64>(UE::Cadence::HistoryFrames), "a predicted access must outlive the state ring");
}

const APlayerState* UE::CadenceSceneGraph::ResolvePossessingPlayer(const verse::possessable_component* Possessable)
{
	return Possessable ? Possessable->ResolvePossessingPlayerState() : nullptr;
}

UObject* UE::CadenceSceneGraph::GetDriverKey(UObject* Object)
{
	if (verse::entity* Entity = UE::CadenceSceneGraph::Private::EntityOwning(Object))
	{
		return Entity;
	}
	return Object;
}

void UE::CadenceSceneGraph::ResolveDrivingPlayers(const UObject* DriverKey, const verse::possessable_component* Possessable, TArray<const APlayerState*>& OutPlayers)
{
	const UWorld* World = DriverKey ? DriverKey->GetWorld() : nullptr;
	if (const UCadenceSceneGraphSubsystem* SceneGraph = World ? World->GetSubsystem<UCadenceSceneGraphSubsystem>() : nullptr)
	{
		SceneGraph->GetSubscribedDrivers(DriverKey, OutPlayers);
	}
	if (const APlayerState* Possessing = ResolvePossessingPlayer(Possessable))
	{
		OutPlayers.AddUnique(Possessing);
	}
}

void UE::CadenceSceneGraph::AddPredictedStateCandidate(UWorld& World, UObject* Owner, TSet<verse::transform_component*>& Offered, TArray<FCadenceTrackedCandidate>& OutCandidates)
{
	verse::entity* Entity = UE::CadenceSceneGraph::Private::EntityOwning(Owner);
	verse::transform_component* Transform = Entity ? Entity->GetComponentByType<verse::transform_component>() : nullptr;
	if (Transform == nullptr || Transform->GetWorld() != &World || Entity->GetComponentByType<verse::physics_replication_component>() != nullptr || Offered.Contains(Transform))
	{
		return;
	}
	Offered.Add(Transform);

	/** The possessable names the player whose input a resim re-fires, null when no player drives the entity. */
	verse::possessable_component* Possessable = Entity->GetComponentByType<verse::possessable_component>();
	FCadenceTrackedCandidate& Candidate = OutCandidates.AddDefaulted_GetRef();
	Candidate.CorrelationObject = Transform;
	Candidate.MakeSource = [Transform, Possessable]() -> TSharedRef<ICadenceStateSource>
	{
		return MakeShared<FCadenceEntityTransformStateSource>(Transform, Possessable);
	};
}

UObject* UE::CadenceSceneGraph::ResolvePredictedStateOwner(UObject* Object)
{
	verse::entity* Entity = UE::CadenceSceneGraph::Private::EntityOwning(Object);
	verse::transform_component* Transform = Entity ? Entity->GetComponentByType<verse::transform_component>() : nullptr;
	return Transform != nullptr ? Transform : Object;
}

namespace UE::CadenceSceneGraph
{
	/** Verse-side features only Cadence uses; each is off by default and follows cadence.Enable. */
	static const TCHAR* const VerseIntegrationCVarNames[] =
	{
		TEXT("SceneGraph.Transform.StampReplicatedServerFrame"),
	};

	/** The CVars that decide the sync. A change to one syncs again. */
	static const TCHAR* const VerseIntegrationSyncTriggers[] =
	{
		TEXT("cadence.Enable"),
	};

	/**
	 * Finds a CVar by name without frequent-call tracking. These lookups run at each world's init and teardown and on a
	 * trigger change, not per frame, but a test pass creates hundreds of worlds and trips the tracking warning.
	 * The pointer is not cached, because a Verse module can register its CVar after this plugin loads.
	 */
	static IConsoleVariable* FindVerseIntegrationCVar(const TCHAR* Name)
	{
		return IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
	}

	static void SyncVerseIntegrationCVars()
	{
		const IConsoleVariable* CadenceEnable = FindVerseIntegrationCVar(TEXT("cadence.Enable"));
		const bool bEnable = CadenceEnable != nullptr && CadenceEnable->GetInt() != 0;
		for (const TCHAR* Name : VerseIntegrationCVarNames)
		{
			if (IConsoleVariable* CVar = FindVerseIntegrationCVar(Name))
			{
				CVar->Set(bEnable, ECVF_SetByCode);
			}
		}
	}

	static int32 VerseIntegrationCVarSyncWorlds = 0;
	static FDelegateHandle VerseIntegrationCVarSyncHandles[UE_ARRAY_COUNT(VerseIntegrationSyncTriggers)];

	/** Every world syncs at init, before its Verse simulation subscribes to input, since a Verse module may register its CVar after this plugin loads. */
	static void InstallVerseIntegrationCVarSync()
	{
		++VerseIntegrationCVarSyncWorlds;
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(VerseIntegrationSyncTriggers); ++Index)
		{
			IConsoleVariable* Trigger = FindVerseIntegrationCVar(VerseIntegrationSyncTriggers[Index]);
			if (Trigger && !VerseIntegrationCVarSyncHandles[Index].IsValid())
			{
				VerseIntegrationCVarSyncHandles[Index] = Trigger->OnChangedDelegate().AddLambda([](IConsoleVariable*) { SyncVerseIntegrationCVars(); });
			}
		}
		SyncVerseIntegrationCVars();
	}

	/** The last world to go removes the hooks, so a later change cannot call into an unloaded module. */
	static void UninstallVerseIntegrationCVarSync()
	{
		if (--VerseIntegrationCVarSyncWorlds > 0)
		{
			return;
		}
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(VerseIntegrationSyncTriggers); ++Index)
		{
			IConsoleVariable* Trigger = FindVerseIntegrationCVar(VerseIntegrationSyncTriggers[Index]);
			if (Trigger && VerseIntegrationCVarSyncHandles[Index].IsValid())
			{
				Trigger->OnChangedDelegate().Remove(VerseIntegrationCVarSyncHandles[Index]);
			}
			VerseIntegrationCVarSyncHandles[Index].Reset();
		}
	}
}

bool UCadenceSceneGraphSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UCadenceSceneGraphSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	UE::CadenceSceneGraph::InstallVerseIntegrationCVarSync();

	if (UCadenceStateCacheSubsystem* StateCache = Collection.InitializeDependency<UCadenceStateCacheSubsystem>())
	{
		StateCache->AddTrackingProvider(this);
		RegisteredWith = StateCache;
	}

	if (UCadenceInputSubsystem* Input = Collection.InitializeDependency<UCadenceInputSubsystem>())
	{
		RemoteInputFiredHandle = Input->OnClientRemoteInputFired.AddUObject(this, &UCadenceSceneGraphSubsystem::SignalRemoteVerseInput);
		ResimLocalInputHandle = Input->OnResimLocalInput.AddUObject(this, &UCadenceSceneGraphSubsystem::ResimClientVerseInput);
		Input->PatchLocalVerseInputHook.BindUObject(this, &UCadenceSceneGraphSubsystem::PatchClientVerseInput);
		InputSubsystem = Input;
	}

	if (UCadenceSubsystem* Cadence = Collection.InitializeDependency<UCadenceSubsystem>())
	{
		PerfCounters = &Cadence->GetPerfCountersMutable();
		CadenceSubsystem = Cadence;
		MemoryFootprintHandle = Cadence->OnMemoryFootprint.AddUObject(this, &UCadenceSceneGraphSubsystem::AddMemoryFootprint);
		FrameRecordCapacity = Cadence->GetHistoryBudget().FrameRecords;
		EngagementChangedHandle = Cadence->OnEngagementChanged().AddUObject(this, &UCadenceSceneGraphSubsystem::HandleEngagementChanged);
		HistoryBudgetChangedHandle = Cadence->OnHistoryBudgetChanged().AddUObject(this, &UCadenceSceneGraphSubsystem::HandleHistoryBudgetChanged);
		ForwardFrameCompleteHandle = Cadence->OnForwardFrameComplete().AddUObject(this, &UCadenceSceneGraphSubsystem::HandleForwardFrameComplete);
	}

	/** A process-wide VerseInput hook; the handler keeps to this world's components. */
	ClientInputExecutedHandle = UVerseReplicatedInputDataComponent::OnClientInputExecuted().AddUObject(this, &UCadenceSceneGraphSubsystem::RecordClientVerseInput);

	PossessableAddedHandle = verse::possessable_component::OnAddedToSceneNative().AddUObject(this, &UCadenceSceneGraphSubsystem::HandlePossessableAddedToScene);
	PossessableRemovingHandle = verse::possessable_component::OnRemovingFromSceneNative().AddUObject(this, &UCadenceSceneGraphSubsystem::HandlePossessableRemovingFromScene);
	/** Once, for possessables already in the scene; the notifications keep the set from here. */
	const UWorld* World = GetWorld();
	ForEachObjectOfClass(verse::possessable_component::StaticClass(), [this, World](UObject* Object)
	{
		verse::possessable_component* Possessable = Cast<verse::possessable_component>(Object);
		if (Possessable != nullptr && World != nullptr && Possessable->GetWorld() == World)
		{
			ScenePossessables.Add(Possessable);
		}
	});

	/** The tick subsystem knows objects only. */
	/** This subsystem tells it which object the state cache tracks a handler's object by. */
	if (UCadencePredictsTickSubsystem* PredictsTick = Collection.InitializeDependency<UCadencePredictsTickSubsystem>())
	{
		PredictsTick->SetPredictedStateOwnerResolver(FCadencePredictedStateOwner::CreateStatic(&UE::CadenceSceneGraph::ResolvePredictedStateOwner));
	}
}

void UCadenceSceneGraphSubsystem::Deinitialize()
{
	if (UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get())
	{
		StateCache->RemoveTrackingProvider(this);
	}
	RegisteredWith.Reset();

	if (UCadenceSubsystem* Cadence = CadenceSubsystem.Get())
	{
		Cadence->OnMemoryFootprint.Remove(MemoryFootprintHandle);
		Cadence->OnEngagementChanged().Remove(EngagementChangedHandle);
		Cadence->OnHistoryBudgetChanged().Remove(HistoryBudgetChangedHandle);
		Cadence->OnForwardFrameComplete().Remove(ForwardFrameCompleteHandle);
	}
	CadenceSubsystem.Reset();
	MemoryFootprintHandle.Reset();
	HistoryBudgetChangedHandle.Reset();
	ForwardFrameCompleteHandle.Reset();
	EngagementChangedHandle.Reset();
	PerfCounters = nullptr;

	if (UCadenceInputSubsystem* Input = InputSubsystem.Get())
	{
		Input->OnClientRemoteInputFired.Remove(RemoteInputFiredHandle);
		Input->OnResimLocalInput.Remove(ResimLocalInputHandle);
		if (Input->PatchLocalVerseInputHook.IsBoundToObject(this))
		{
			Input->PatchLocalVerseInputHook.Unbind();
		}
	}
	RemoteInputFiredHandle.Reset();
	ResimLocalInputHandle.Reset();
	InputSubsystem.Reset();

	UVerseReplicatedInputDataComponent::OnClientInputExecuted().Remove(ClientInputExecutedHandle);
	ClientInputExecutedHandle.Reset();
	ClientVerseInputRecords.Empty();

	/** A context the client runtime already forgot (world cleanup) has nothing to remove from, and asking would assert. */
	IVersePredictsModule& Predicts = VersePredicts();
	for (const TPair<TWeakObjectPtr<const UObject>, FDelegateHandle>& Listener : DriverRegistrationListeners)
	{
		FVersePredictsNode Node;
		const UObject* Context = Listener.Key.Get();
		if (Context != nullptr && Predicts.ObjectIdOf(Context, &Node).IsValid() && Node.IsClient())
		{
			Predicts.ClientRemovePredictsFuncRegistrationListener(const_cast<UObject*>(Context), Listener.Value);
		}
	}
	DriverRegistrationListeners.Reset();

	verse::possessable_component::OnAddedToSceneNative().Remove(PossessableAddedHandle);
	verse::possessable_component::OnRemovingFromSceneNative().Remove(PossessableRemovingHandle);
	PossessableAddedHandle.Reset();
	PossessableRemovingHandle.Reset();
	ScenePossessables.Reset();

	if (UCadenceSubsystem* Cadence = OrderedWith.Get(); Cadence != nullptr && OrderedPrePhysicsTick != nullptr)
	{
		Cadence->RemoveInputOrdering(*OrderedPrePhysicsTick);
	}
	OrderedPrePhysicsTick = nullptr;
	OrderedWith.Reset();

	UE::CadenceSceneGraph::UninstallVerseIntegrationCVarSync();

	Super::Deinitialize();
}

void UCadenceSceneGraphSubsystem::SignalRemoteVerseInput(const APlayerState& SourcePS, const UInputAction* Action, ETriggerEvent TriggerEvent, const FCadenceInputEntry& Entry, uint64 LocalFrame, bool bResim)
{
	/** A client has no controller for another player; its player_input copy lives on the PlayerState. */
	TArray<UVerseReplicatedInputDataComponent*> Components;
	SourcePS.GetComponents(Components);
	if (Components.IsEmpty())
	{
		return;
	}

	/** ConvertToType converts in place, so it runs on a copy. */
	FInputActionValue Converted = Entry.Value;
	const FVector Value = Converted.ConvertToType(EInputActionValueType::Axis3D).Get<FVector>();
	for (UVerseReplicatedInputDataComponent* Component : Components)
	{
		Component->Client_SignalExternallyDeliveredInput(Action, Value, TriggerEvent, Entry.ElapsedProcessedTime);
	}
}

void UCadenceSceneGraphSubsystem::RecordClientVerseInput(UVerseReplicatedInputDataComponent& Component, const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)
{
	UWorld* World = GetWorld();
	const APlayerController* PC = Component.GetOwningPlayerController();
	if (World == nullptr || Component.GetWorld() != World || World->GetNetMode() != NM_Client || PC == nullptr || !PC->IsLocalController())
	{
		return;
	}

	/** Cadence's own recorder replays this player; one record per frame or the input fires twice. */
	if (UCadenceInputSubsystem::HasLocalRecorder(PC) || !UCadenceInputSubsystem::IsInputEnabled() || UCadenceSubsystem::GetActiveFor(World) == nullptr)
	{
		return;
	}

	const uint64 Frame = UCadenceSubsystem::GetLocalInputFrameKey(World);
	TArray<FRecordedVerseInputFrame>& Ring = ClientVerseInputRecords.FindOrAdd(PC);
	/** The slot a frame maps to moves with the capacity, so a ring sized under an earlier budget starts over. */
	const int32 Capacity = FrameRecordCapacity;
	if (Ring.Num() != Capacity)
	{
		Ring.Reset();
		Ring.SetNum(Capacity);
	}
	FRecordedVerseInputFrame& Slot = Ring[Frame % static_cast<uint64>(Ring.Num())];
	if (Slot.Frame != Frame)
	{
		Slot.Frame = Frame;
		Slot.Inputs.Reset();
	}
	Slot.Inputs.Add(FRecordedVerseInput{ Action, Value, TriggerEvent, ElapsedTime });

	/** A press or a release, a press also as the first level of an action after a frame without one, and a Triggered after a frame without one (a hold reaching its threshold): a coalesced group never folds the edge with the frames before it. */
	bool bEdge = TriggerEvent == ETriggerEvent::Started || TriggerEvent == ETriggerEvent::Completed || TriggerEvent == ETriggerEvent::Canceled;
	if (!bEdge && (TriggerEvent == ETriggerEvent::Triggered || TriggerEvent == ETriggerEvent::Ongoing) && Frame > 0)
	{
		const FRecordedVerseInputFrame& Before = Ring[(Frame - 1) % static_cast<uint64>(Ring.Num())];
		/** Wanted None: any level event of the action in the frame before; else that event alone. */
		auto HadBefore = [&Before, Action, Frame](ETriggerEvent Wanted)
		{
			return Before.Frame == Frame - 1 && Before.Inputs.ContainsByPredicate([Action, Wanted](const FRecordedVerseInput& Earlier)
			{
				return Earlier.Action.Get() == Action && ((Wanted == ETriggerEvent::None) ? (Earlier.TriggerEvent == ETriggerEvent::Triggered || Earlier.TriggerEvent == ETriggerEvent::Ongoing) : Earlier.TriggerEvent == Wanted);
			});
		};
		/** A level after a frame without one, or a hold crossing its threshold either way (a Triggered after Ongoing alone, an Ongoing after Triggered alone), is an edge. */
		bEdge = !HadBefore(ETriggerEvent::None) || !HadBefore(TriggerEvent);
	}
	if (bEdge)
	{
		if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World))
		{
			StateCache->MarkInputEdgeFrame(Frame, INDEX_NONE);
		}
	}
}

void UCadenceSceneGraphSubsystem::ResimClientVerseInput(const APlayerController& PC, uint64 FirstFrame, uint64 LastFrame, ECadenceResimInput Mode)
{
	UE::Cadence::FCadencePerfScope VerseResimScope(PerfCounters, UE::Cadence::EPerfPhase::VerseResim);
	const TArray<FRecordedVerseInputFrame>* Ring = ClientVerseInputRecords.Find(&PC);
	if (Ring == nullptr || Ring->IsEmpty())
	{
		return;
	}

	TArray<UVerseReplicatedInputDataComponent*> Components;
	UVerseReplicatedInputDataComponent::GetComponentsForController(&PC, Components);
	if (Components.IsEmpty())
	{
		return;
	}

	/** The phase of a coalesced step's re-fire: with the local edges folded, a release the span ends on is raised after the step. */
	const UCadenceSubsystem* PhaseCadence = UCadenceSubsystem::GetActiveFor(GetWorld());
	const ECadenceSpanInputPhase Phase = (PhaseCadence != nullptr) ? PhaseCadence->GetResimInputPhase() : ECadenceSpanInputPhase::All;

	/** Copied: a signalled handler runs Verse that can touch the records. One frame re-raises what it executed, in order. */
	TArray<FRecordedVerseInput, TInlineAllocator<8>> Inputs;
	/** A later part of a step run in parts resolves its levels as a span does, of one frame too. */
	const bool bLevels = CadenceIsLevelsPhase(Phase);
	if (LastFrame <= FirstFrame && !bLevels)
	{
		/** One frame has no span to end on: everything is raised before the step. */
		if (Phase == ECadenceSpanInputPhase::AfterStep)
		{
			return;
		}
		const FRecordedVerseInputFrame& Slot = (*Ring)[FirstFrame % Ring->Num()];
		if (Slot.Frame != FirstFrame)
		{
			return;
		}
		Inputs.Append(Slot.Inputs);
	}
	else
	{
		/** A coalesced step: each action once over the folded frames, as the server resolves a frame over its span: every edge the frames hold with its recorded value, a level as the frames' dt-weighted mean (an edge starts a group, so a press is the first frame's), an amount summed, a button held whole; an action's events in the order they last occurred, the actions in the order they were first recorded. */
		struct FMergedAction
		{
			TWeakObjectPtr<const UInputAction> Action;
			FVector Weighted = FVector::ZeroVector;
			FVector Sum = FVector::ZeroVector;
			FVector LastLevel = FVector::ZeroVector;
			FVector EdgeValue[FCadenceSpanEventTimes::NumEvents] = { FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
			float ElapsedTime[FCadenceSpanEventTimes::NumEvents] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
			uint64 LastLevelFrame = TNumericLimits<uint64>::Max();
			FVector LastLevelContribution = FVector::ZeroVector;
			/** The time of the span's frames without a record that follow a level of the action: time it no longer held, which its mean counts as zero level. */
			double IdleWeightAfterLevel = 0.0;
			/** Where each of the action's trigger events last occurred in the span: the order they are raised in, and the release raised after the step. */
			FCadenceSpanEventTimes Times;
		};
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld());
		/** A frame without a recorded clock weighs as the driver's own fallback does: the last forward frame's dt, else one physics step. */
		const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(GetWorld());
		const double FallbackWeight = (Cadence != nullptr) ? FMath::Max(Cadence->GetLastVariableFrameDt(), UCadenceSubsystem::GetPhysicsStepSeconds(GetWorld())) : 0.0;
		TArray<FMergedAction, TInlineAllocator<8>> Merged;
		double TotalWeight = 0.0;
		/** The span's whole time, frames without a record included: where a release falls in the span is judged on it. */
		double SpanWeight = 0.0;
		/** The records' own order over the span, the order they were raised in: finer than the frame. */
		uint64 NextRecordOrder = 0;
		for (uint64 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
		{
			const FCadenceFrameMeta* Meta = StateCache != nullptr ? StateCache->FindFrameMeta(Frame) : nullptr;
			/** A recorded frame weighs its own dt, zero when a dispatch cap left it none; only a frame without a recorded clock takes the fallback. */
			const double Weight = (Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? FMath::Max(Meta->FrameDt, 0.0) : ((FallbackWeight > 0.0) ? FallbackWeight : 1.0);
			const double SpanWeightBeforeFrame = SpanWeight;
			SpanWeight += Weight;
			const FRecordedVerseInputFrame& Slot = (*Ring)[Frame % Ring->Num()];
			/** A frame is recorded here only when an input was raised in it. One without a record after a level of an action is time the action no longer held and weighs as zero level in its mean; one before any level of the action is left out of the mean, so a fresh press counts whole, as the server counts it. */
			if (Slot.Frame != Frame)
			{
				for (FMergedAction& Entry : Merged)
				{
					Entry.IdleWeightAfterLevel += (Entry.LastLevelFrame != TNumericLimits<uint64>::Max()) ? Weight : 0.0;
				}
				continue;
			}
			TotalWeight += Weight;
			for (const FRecordedVerseInput& Input : Slot.Inputs)
			{
				const int32 Order = FCadenceSpanEventTimes::IndexOf(Input.TriggerEvent);
				if (Order == INDEX_NONE)
				{
					continue;
				}
				FMergedAction* Entry = Merged.FindByPredicate([&Input](const FMergedAction& Candidate) { return Candidate.Action == Input.Action; });
				if (Entry == nullptr)
				{
					Entry = &Merged.AddDefaulted_GetRef();
					Entry->Action = Input.Action;
				}
				Entry->Times.Note(Input.TriggerEvent, NextRecordOrder++, SpanWeightBeforeFrame, Frame);
				Entry->EdgeValue[Order] = Input.Value;
				Entry->ElapsedTime[Order] = Input.ElapsedTime;
				if (Input.TriggerEvent == ETriggerEvent::Triggered || Input.TriggerEvent == ETriggerEvent::Ongoing)
				{
					/** A frame's later level event for the action replaces its earlier one in the mean: the frame weighs once, whatever it recorded. */
					const FVector Contribution = Input.Value * Weight;
					Entry->Weighted += (Entry->LastLevelFrame == Frame) ? Contribution - Entry->LastLevelContribution : Contribution;
					/** And in the sum: a cumulative amount is the frame's, counted once. */
					Entry->Sum += (Entry->LastLevelFrame == Frame) ? Input.Value - Entry->LastLevel : Input.Value;
					Entry->LastLevelFrame = Frame;
					Entry->LastLevelContribution = Contribution;
					Entry->LastLevel = Input.Value;
				}
			}
		}
		/** 1 when Frame's record holds Action's Event, 0 when the frame ran without it, INDEX_NONE while the frame has no recorded clock and its record can still come. */
		auto LevelHeldIn = [Ring, StateCache](uint64 Frame, const UInputAction* Action, ETriggerEvent Event) -> int32
		{
			const FRecordedVerseInputFrame& Slot = (*Ring)[Frame % Ring->Num()];
			if (Slot.Frame != Frame)
			{
				const FCadenceFrameMeta* Meta = (StateCache != nullptr) ? StateCache->FindFrameMeta(Frame) : nullptr;
				return (Meta != nullptr && (Meta->FrameDt > 0.0 || Meta->TimeSeconds > 0.0)) ? 0 : INDEX_NONE;
			}
			const bool bHeld = Slot.Inputs.ContainsByPredicate([Action, Event](const FRecordedVerseInput& Input)
			{
				return Input.Action.Get() == Action && Input.TriggerEvent == Event;
			});
			return bHeld ? 1 : 0;
		};
		for (const FMergedAction& Entry : Merged)
		{
			const UInputAction* Action = Entry.Action.Get();
			if (Action == nullptr)
			{
				continue;
			}
			FVector Level = Entry.LastLevel;
			if (UCadenceInputSubsystem::IsCumulativeInputAction(Action))
			{
				Level = Entry.Sum;
			}
			else if (Action->ValueType != EInputActionValueType::Boolean)
			{
				const double LevelWeight = TotalWeight + Entry.IdleWeightAfterLevel;
				Level = (LevelWeight > 0.0) ? Entry.Weighted / LevelWeight : Entry.LastLevel;
			}
			/** Each event once, in the order of its last record: a release before the press that followed it, and the release the span ends on after the step. */
			/** An axis' mean and a summed amount carry in their value how long the action was held; a button's level does not, so its release is placed by the span's time. */
			const bool bLevelCarriesTiming = Action->ValueType != EInputActionValueType::Boolean || UCadenceInputSubsystem::IsCumulativeInputAction(Action);
			const FCadenceSpanEventPlan Plan = CadencePlanSpanEvents(Entry.Times, SpanWeight, bLevelCarriesTiming);
			const bool bAmount = UCadenceInputSubsystem::IsCumulativeInputAction(Action);
			for (const int32 Order : Plan.Order)
			{
				const ETriggerEvent Event = FCadenceSpanEventTimes::EventAt(Order);
				const bool bLevel = Event == ETriggerEvent::Triggered || Event == ETriggerEvent::Ongoing;
				if (bLevels)
				{
					/** A held level alone, and only one the input before the step left standing: an amount was the first part's, and so was a level neither neighbouring frame holds, which can be the action's one press. */
					if (!bLevel || bAmount || !CadenceSpanLevelStands(Entry.Times, Plan, Order, Phase == ECadenceSpanInputPhase::LevelsOnlyBeforeEnd))
					{
						continue;
					}
					/** The same event in a neighbouring frame makes it a held level; until the frame after is recorded a first frame cannot be told from a one-shot, and an axis is taken as held, a button as pressed once. */
					const int32 HeldAfter = LevelHeldIn(LastFrame + 1, Action, Event);
					const bool bHeldBefore = FirstFrame > 0 && LevelHeldIn(FirstFrame - 1, Action, Event) == 1;
					if (!bHeldBefore && HeldAfter != 1 && (HeldAfter != INDEX_NONE || Action->ValueType == EInputActionValueType::Boolean))
					{
						continue;
					}
				}
				else if (Phase != ECadenceSpanInputPhase::All && Plan.bAfterStep[Order] != (Phase == ECadenceSpanInputPhase::AfterStep))
				{
					continue;
				}
				Inputs.Add(FRecordedVerseInput{ Entry.Action, bLevel ? Level : Entry.EdgeValue[Order], Event, Entry.ElapsedTime[Order] });
			}
		}
	}
	for (const FRecordedVerseInput& Input : Inputs)
	{
		const UInputAction* Action = Input.Action.Get();
		if (Action == nullptr)
		{
			continue;
		}
		for (UVerseReplicatedInputDataComponent* Component : Components)
		{
			Component->Client_SignalExternallyDeliveredInput(Action, Input.Value, Input.TriggerEvent, Input.ElapsedTime);
		}
	}
}

void UCadenceSceneGraphSubsystem::HandleForwardFrameComplete()
{
	UWorld* World = GetWorld();
	if (World == nullptr || World->GetNetMode() != NM_Client || ClientVerseInputRecords.IsEmpty())
	{
		return;
	}
	const uint64 Frame = UCadenceSubsystem::GetLocalInputFrameKey(World);
	if (Frame == 0)
	{
		return;
	}
	UCadenceStateCacheSubsystem* StateCache = nullptr;
	for (const TPair<TWeakObjectPtr<const APlayerController>, TArray<FRecordedVerseInputFrame>>& Pair : ClientVerseInputRecords)
	{
		const TArray<FRecordedVerseInputFrame>& Ring = Pair.Value;
		if (Ring.IsEmpty())
		{
			continue;
		}
		const FRecordedVerseInputFrame& Before = Ring[(Frame - 1) % static_cast<uint64>(Ring.Num())];
		const FRecordedVerseInputFrame& Current = Ring[Frame % static_cast<uint64>(Ring.Num())];
		if (Before.Frame != Frame - 1)
		{
			continue;
		}
		for (const FRecordedVerseInput& Earlier : Before.Inputs)
		{
			const UInputAction* Action = Earlier.Action.Get();
			if (Action == nullptr || (Earlier.TriggerEvent != ETriggerEvent::Triggered && Earlier.TriggerEvent != ETriggerEvent::Ongoing))
			{
				continue;
			}
			const bool bLevelNow = Current.Frame == Frame && Current.Inputs.ContainsByPredicate([Action](const FRecordedVerseInput& Now)
			{
				return Now.Action.Get() == Action && (Now.TriggerEvent == ETriggerEvent::Triggered || Now.TriggerEvent == ETriggerEvent::Ongoing);
			});
			if (!bLevelNow)
			{
				StateCache = (StateCache != nullptr) ? StateCache : UCadenceStateCacheSubsystem::GetActiveFor(World);
				if (StateCache != nullptr)
				{
					StateCache->MarkInputEdgeFrame(Frame, INDEX_NONE);
				}
				break;
			}
		}
	}
}

bool UCadenceSceneGraphSubsystem::PatchClientVerseInput(const APlayerController& PC, uint64 LocalFrame, const UInputAction* Action, const FCadenceInputEntry& Accepted, bool bRejected, uint64& OutPatchedFrame)
{
	TArray<FRecordedVerseInputFrame>* Ring = ClientVerseInputRecords.Find(&PC);
	if (Ring == nullptr || Ring->IsEmpty() || Action == nullptr)
	{
		return false;
	}

	/** ConvertToType converts in place, so it runs on a copy. */
	FInputActionValue Converted = Accepted.Value;
	const FVector Value = Converted.ConvertToType(EInputActionValueType::Axis3D).Get<FVector>();

	/** The stamp maps to a frame only to the server step's resolution, and several of the owner's frames can share one step: the record carrying the server's event and elapsed time is taken from the whole history, the nearest frame first and the newer on a tie, then the one carrying the elapsed time alone; failing that, the server's event alone in the frame or a frame either side, the nearest newest first, else the newest record of the action there. */
	FRecordedVerseInputFrame* FoundSlot = nullptr;
	int32 FoundIndex = INDEX_NONE;
	uint64 FoundFrame = LocalFrame;
	auto Distance = [LocalFrame](uint64 Frame) { return Frame > LocalFrame ? Frame - LocalFrame : LocalFrame - Frame; };
	/** The stamp names the frame to a server step's resolution, so the record lies within the client frames one step can hold; a press of the same action, event and elapsed time further away is another one, and a late correction leaves it alone. */
	constexpr uint64 MaxPatchFrameDistance = 16;
	/** The elapsed time names the event even when the server's validation changed its trigger event: the time alone is tried once time and event together found nothing; a rejection carries the owner's own event and never needs it. */
	for (int32 TimePass = 0; TimePass < (bRejected ? 1 : 2) && FoundSlot == nullptr; ++TimePass)
	{
		const bool bMatchEventToo = TimePass == 0;
		for (FRecordedVerseInputFrame& Slot : *Ring)
		{
			if (Slot.Frame == TNumericLimits<uint64>::Max() || Distance(Slot.Frame) > MaxPatchFrameDistance || (FoundSlot != nullptr && (Distance(Slot.Frame) > Distance(FoundFrame) || (Distance(Slot.Frame) == Distance(FoundFrame) && Slot.Frame < FoundFrame))))
			{
				continue;
			}
			for (int32 Index = Slot.Inputs.Num() - 1; Index >= 0; --Index)
			{
				const FRecordedVerseInput& Input = Slot.Inputs[Index];
				if (Input.Action.Get() == Action && (!bMatchEventToo || EnumHasAnyFlags(Accepted.TriggerEventMask, Input.TriggerEvent)) && FMath::IsNearlyEqual(Input.ElapsedTime, Accepted.ElapsedProcessedTime, 0.0015f))
				{
					FoundSlot = &Slot;
					FoundIndex = Index;
					FoundFrame = Slot.Frame;
					break;
				}
			}
		}
	}
	const uint64 Candidates[] = { LocalFrame, LocalFrame + 1, LocalFrame > 0 ? LocalFrame - 1 : LocalFrame, LocalFrame + 2, LocalFrame > 1 ? LocalFrame - 2 : LocalFrame };
	/** A rejection names the owner's own event and drops only a record carrying it; a value patch for an event no longer recorded falls back to the newest of the action. */
	const int32 NumPasses = bRejected ? 1 : 2;
	for (int32 Pass = 0; Pass < NumPasses && FoundSlot == nullptr; ++Pass)
	{
		const bool bMatchEvent = Pass == 0;
		for (const uint64 Frame : Candidates)
		{
			FRecordedVerseInputFrame& Slot = (*Ring)[Frame % Ring->Num()];
			if (Slot.Frame != Frame)
			{
				continue;
			}
			for (int32 Index = Slot.Inputs.Num() - 1; Index >= 0 && FoundSlot == nullptr; --Index)
			{
				const FRecordedVerseInput& Input = Slot.Inputs[Index];
				if (Input.Action.Get() == Action && (!bMatchEvent || EnumHasAnyFlags(Accepted.TriggerEventMask, Input.TriggerEvent)))
				{
					FoundSlot = &Slot;
					FoundIndex = Index;
					FoundFrame = Frame;
				}
			}
			if (FoundSlot != nullptr)
			{
				break;
			}
		}
	}
	if (FoundSlot == nullptr)
	{
		return false;
	}

	/** A rejection drops the record: the server raised nothing for it, so a replay raises nothing either, and the rewound state undoes what the owner predicted with it. */
	if (bRejected)
	{
		FoundSlot->Inputs.RemoveAt(FoundIndex);
		/** The input changes shape at this frame, so a resim never folds it with the frames before it. */
		if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld()))
		{
			StateCache->MarkInputEdgeFrame(FoundFrame, INDEX_NONE);
		}
		OutPatchedFrame = FoundFrame;
		return true;
	}
	FRecordedVerseInput* Found = &FoundSlot->Inputs[FoundIndex];

	/** The server's one event replaces the recorded one as its value does; a mask of several leaves the event alone. */
	const uint8 EventBits = static_cast<uint8>(Accepted.TriggerEventMask);
	const ETriggerEvent NewEvent = (EventBits != 0 && FMath::IsPowerOfTwo(EventBits)) ? Accepted.TriggerEventMask : Found->TriggerEvent;
	if (Found->Value.Equals(Value, UE_KINDA_SMALL_NUMBER) && Found->TriggerEvent == NewEvent)
	{
		return false;
	}
	/** A server event that turns the record into a press or a release, or a hold across its threshold either way, marks a boundary the owner's callback did not: a resim never folds the frame with those before it. */
	auto IsEdgeEvent = [](ETriggerEvent Event) { return Event == ETriggerEvent::Started || Event == ETriggerEvent::Completed || Event == ETriggerEvent::Canceled; };
	const bool bCrossesThreshold = (NewEvent == ETriggerEvent::Triggered) != (Found->TriggerEvent == ETriggerEvent::Triggered);
	if ((IsEdgeEvent(NewEvent) && !IsEdgeEvent(Found->TriggerEvent)) || bCrossesThreshold)
	{
		if (UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(GetWorld()))
		{
			StateCache->MarkInputEdgeFrame(FoundFrame, INDEX_NONE);
		}
	}
	Found->Value = Value;
	Found->TriggerEvent = NewEvent;
	OutPatchedFrame = FoundFrame;
	return true;
}

#if WITH_CHAOS_VISUAL_DEBUGGER
void UCadenceSceneGraphSubsystem::ForEachRecordedVerseInputForVD(const APlayerController& PC, uint64 LocalFrame, TFunctionRef<void(const UInputAction* Action, const FVector& Value, ETriggerEvent TriggerEvent, float ElapsedTime)> Visit) const
{
	/** The slot and action checks are ResimClientVerseInput's, so the records show what a replay of the frame re-raises. */
	const TArray<FRecordedVerseInputFrame>* Ring = ClientVerseInputRecords.Find(&PC);
	if (Ring == nullptr || Ring->IsEmpty())
	{
		return;
	}
	const FRecordedVerseInputFrame& Slot = (*Ring)[LocalFrame % Ring->Num()];
	if (Slot.Frame != LocalFrame)
	{
		return;
	}
	for (const FRecordedVerseInput& Input : Slot.Inputs)
	{
		if (const UInputAction* Action = Input.Action.Get())
		{
			Visit(Action, Input.Value, Input.TriggerEvent, Input.ElapsedTime);
		}
	}
}
#endif

void UCadenceSceneGraphSubsystem::EnsurePrePhysicsOrderedAfterInput()
{
	UWorld* World = GetWorld();
	UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	UWorldExecutionSubsystem* Execution = World ? World->GetSubsystem<UWorldExecutionSubsystem>() : nullptr;
	FTickFunction* PrePhysicsTick = Execution ? Execution->GetPrePhysicsTickFunction() : nullptr;
	if (PrePhysicsTick == OrderedPrePhysicsTick && Cadence == OrderedWith.Get())
	{
		return;
	}

	if (UCadenceSubsystem* PreviousCadence = OrderedWith.Get(); PreviousCadence != nullptr && OrderedPrePhysicsTick != nullptr)
	{
		PreviousCadence->RemoveInputOrdering(*OrderedPrePhysicsTick);
	}

	/** Cadence keeps the prerequisites current, and holds them only while it runs. */
	if (Cadence != nullptr && PrePhysicsTick != nullptr)
	{
		Cadence->OrderAfterLocalInput(*PrePhysicsTick);
	}
	OrderedPrePhysicsTick = PrePhysicsTick;
	OrderedWith = Cadence;
}

TStatId UCadenceSceneGraphSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCadenceSceneGraphSubsystem, STATGROUP_Tickables);
}

void UCadenceSceneGraphSubsystem::Tick(float DeltaTime)
{
	EnsurePrePhysicsOrderedAfterInput();

	for (auto It = ClientVerseInputRecords.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}
}

void UCadenceSceneGraphSubsystem::HandlePossessableAddedToScene(verse::possessable_component& Possessable)
{
	if (Possessable.GetWorld() == GetWorld())
	{
		ScenePossessables.Add(&Possessable);
	}
}

void UCadenceSceneGraphSubsystem::HandlePossessableRemovingFromScene(verse::possessable_component& Possessable)
{
	ScenePossessables.Remove(&Possessable);
}

void UCadenceSceneGraphSubsystem::RefreshSubscribedDrivers(UWorld& World)
{
	if (World.GetNetMode() != NM_Client)
	{
		return;
	}
	/** Handler removals have no Predicts notification yet, so a gather also runs every so often; sooner while a player's events are not known to Predicts, whose first handler no listener would hear. */
	constexpr uint64 RefreshFrames = 60;
	constexpr uint64 PendingRefreshFrames = 4;
	const uint64 Interval = bDriverContextsPending ? PendingRefreshFrames : RefreshFrames;
	bool bRefresh = bSubscribedDriversDirty || LastDriverGatherFrame == TNumericLimits<uint64>::Max() || GFrameCounter - LastDriverGatherFrame >= Interval;
	if (!bRefresh)
	{
		int32 NumPlayers = 0;
		if (const AGameStateBase* GameState = World.GetGameState())
		{
			for (const APlayerState* Player : GameState->PlayerArray)
			{
				if (Player != nullptr)
				{
					++NumPlayers;
					bRefresh |= !GatheredPlayers.Contains(Player);
				}
			}
		}
		bRefresh |= NumPlayers != GatheredPlayers.Num();
	}
	if (bRefresh)
	{
		GatherSubscribedDrivers(World);
	}
}

void UCadenceSceneGraphSubsystem::GatherSubscribedDrivers(UWorld& World)
{
	SubscribedDrivers.Reset();
	SubscribedHandlerObjects.Reset();
	GatheredPlayers.Reset();
	bSubscribedDriversDirty = false;
	bDriverContextsPending = false;
	LastDriverGatherFrame = GFrameCounter;

	for (TMap<TWeakObjectPtr<const UObject>, FDelegateHandle>::TIterator It = DriverRegistrationListeners.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}

	const AGameStateBase* GameState = World.GetNetMode() == NM_Client ? World.GetGameState() : nullptr;
	if (GameState == nullptr)
	{
		return;
	}

	/** Every player's input_events live on its PlayerState's input component on every client; each of the five events is a Predicts context whose registered functions name the handler's object. */
	IVersePredictsModule& Predicts = VersePredicts();
	for (const APlayerState* Player : GameState->PlayerArray)
	{
		if (Player == nullptr)
		{
			continue;
		}
		GatheredPlayers.Add(Player);
		const UVerseReplicatedInputDataComponent* PlayerInput = Player->FindComponentByClass<UVerseReplicatedInputDataComponent>();
		if (PlayerInput == nullptr)
		{
			continue;
		}
		PlayerInput->ForEachUsableClientInputEvents([this, &Predicts, Player](const UVerseInputEventsBase& Events)
		{
			const verse::subscribable_event_intrnl* EventObjects[] = { Events.GetActivationTriggeredEvent(), Events.GetActivationCanceledEvent(), Events.GetDetectionBeginEvent(), Events.GetDetectionOngoingEvent(), Events.GetDetectionEndEvent() };
			for (const verse::subscribable_event_intrnl* Event : EventObjects)
			{
				FVersePredictsNode Node;
				const FVersePredictsID Context = Event != nullptr ? Predicts.ObjectIdOf(Event, &Node) : FVersePredictsID();
				if (!Context.IsValid() || !Node.IsClient())
				{
					bDriverContextsPending |= Event != nullptr;
					continue;
				}
				ListenForDriverHandlers(Event);
				Predicts.ClientForEachPredictsFuncInContext(Node, Context, [this, Player](UObject* HandlerObject)
				{
					UObject* DriverKey = UE::CadenceSceneGraph::GetDriverKey(HandlerObject);
					/** A handler object in no entity names no driver while one of its <predicts> vars cannot be cached: the input would be replayed onto state no rewind restored. */
					const UVerseClass* HandlerClass = (DriverKey == HandlerObject && HandlerObject != nullptr) ? Cast<UVerseClass>(HandlerObject->GetClass()) : nullptr;
					if (DriverKey != nullptr && (Cast<verse::entity>(DriverKey) != nullptr || HandlerClass == nullptr || !UE::CadenceSceneGraph::HasUncachedPredictsVars(*HandlerClass)))
					{
						SubscribedDrivers.FindOrAdd(DriverKey).AddUnique(Player);
						SubscribedHandlerObjects.AddUnique(HandlerObject);
					}
				});
			}
		});
	}
}

void UCadenceSceneGraphSubsystem::EnsureDriverSources(UWorld& World)
{
	UCadencePredictsVarsSubsystem* PredictsVars = World.GetSubsystem<UCadencePredictsVarsSubsystem>();
	if (PredictsVars == nullptr || World.GetNetMode() != NM_Client)
	{
		return;
	}
	/** TODO: derive the replayed players from the <predicts> input subscriptions in UCadenceSubsystem::GatherResimPlayers, so a handler object needs no source to name them. */
	TArray<UObject*, TInlineAllocator<16>> DriverOnlyObjects;
	/** Copied: GetComponentByType can bring pending components into the scene, whose handlers a gather then walks. */
	const TArray<TWeakObjectPtr<UObject>> HandlerObjects = SubscribedHandlerObjects;
	for (const TWeakObjectPtr<UObject>& WeakHandlerObject : HandlerObjects)
	{
		UObject* HandlerObject = WeakHandlerObject.Get();
		/** An entity with a transform names its players through the transform's source, and one whose body Chaos simulates is left to the physics resim, as in AddPredictedStateCandidate. */
		const verse::entity* Entity = UE::CadenceSceneGraph::Private::EntityOwning(HandlerObject);
		const bool bEntityStateOffered = Entity != nullptr && (Entity->GetComponentByType<verse::transform_component>() != nullptr || Entity->GetComponentByType<verse::physics_replication_component>() != nullptr);
		if (HandlerObject != nullptr && !bEntityStateOffered)
		{
			DriverOnlyObjects.Add(HandlerObject);
		}
	}
	PredictsVars->SyncDriverSources(DriverOnlyObjects);
}

void UCadenceSceneGraphSubsystem::ListenForDriverHandlers(const UObject* Context)
{
	if (Context == nullptr || DriverRegistrationListeners.Contains(Context))
	{
		return;
	}
	const FDelegateHandle Handle = VersePredicts().ClientAddPredictsFuncRegistrationListener(const_cast<UObject*>(Context), FClientOnPredictsFuncRegistered::CreateUObject(this, &UCadenceSceneGraphSubsystem::OnDriverHandlerRegistered));
	DriverRegistrationListeners.Add(Context, Handle);
}

void UCadenceSceneGraphSubsystem::OnDriverHandlerRegistered(const FPredictsFuncRegistration&)
{
	bSubscribedDriversDirty = true;
}

void UCadenceSceneGraphSubsystem::GetSubscribedDrivers(const UObject* DriverKey, TArray<const APlayerState*>& OutPlayers) const
{
	const TArray<TWeakObjectPtr<const APlayerState>>* Drivers = DriverKey != nullptr ? SubscribedDrivers.Find(DriverKey) : nullptr;
	if (Drivers == nullptr)
	{
		return;
	}
	for (const TWeakObjectPtr<const APlayerState>& Driver : *Drivers)
	{
		if (const APlayerState* Player = Driver.Get())
		{
			OutPlayers.AddUnique(Player);
		}
	}
}

void UCadenceSceneGraphSubsystem::HandleEngagementChanged(bool bRunning)
{
	if (const UCadenceSubsystem* Cadence = bRunning ? CadenceSubsystem.Get() : nullptr)
	{
		FrameRecordCapacity = Cadence->GetHistoryBudget().FrameRecords;
	}
}

void UCadenceSceneGraphSubsystem::HandleHistoryBudgetChanged()
{
	HandleEngagementChanged(true);
}

void UCadenceSceneGraphSubsystem::AddMemoryFootprint(UE::Cadence::FCadenceMemoryFootprint& OutFootprint) const
{
	uint64 RecordBytes = ClientVerseInputRecords.GetAllocatedSize();
	uint64 NumFrames = 0;
	for (const TPair<TWeakObjectPtr<const APlayerController>, TArray<FRecordedVerseInputFrame>>& Pair : ClientVerseInputRecords)
	{
		RecordBytes += Pair.Value.GetAllocatedSize();
		NumFrames += Pair.Value.Num();
		for (const FRecordedVerseInputFrame& Frame : Pair.Value)
		{
			RecordBytes += Frame.Inputs.GetAllocatedSize();
		}
	}
	OutFootprint.Add(TEXT("SceneGraph.VerseRecords"), RecordBytes, NumFrames);
	uint64 DriverBytes = SubscribedDrivers.GetAllocatedSize() + SubscribedHandlerObjects.GetAllocatedSize() + GatheredPlayers.GetAllocatedSize() + DriverRegistrationListeners.GetAllocatedSize();
	for (const TPair<TObjectKey<UObject>, TArray<TWeakObjectPtr<const APlayerState>>>& Pair : SubscribedDrivers)
	{
		DriverBytes += Pair.Value.GetAllocatedSize();
	}
	OutFootprint.Add(TEXT("SceneGraph.Drivers"), DriverBytes, SubscribedDrivers.Num());
	OutFootprint.Add(TEXT("SceneGraph.PredictedAccesses"), PredictedAccesses.GetAllocatedSize(), PredictedAccesses.Num());
	OutFootprint.Add(TEXT("SceneGraph.Possessables"), ScenePossessables.GetAllocatedSize(), ScenePossessables.Num());
}

void UCadenceSceneGraphSubsystem::GatherTracked_GameThread(UWorld& World, TArray<FCadenceTrackedCandidate>& OutCandidates)
{
	UE::Cadence::FCadencePerfScope SyncScope(PerfCounters, UE::Cadence::EPerfPhase::SyncTracked);
	/** Entities a player's input drives through a <predicts> handler: tracked so a resim rewinds them and re-fires that player's input. */
	TSet<verse::transform_component*> Offered;
	RefreshSubscribedDrivers(World);
	for (const TPair<TObjectKey<UObject>, TArray<TWeakObjectPtr<const APlayerState>>>& Pair : SubscribedDrivers)
	{
		/** A key that is no entity is a handler's own object, which has no transform to offer. */
		if (verse::entity* Entity = Cast<verse::entity>(Pair.Key.ResolveObjectPtr()))
		{
			UE::CadenceSceneGraph::AddPredictedStateCandidate(World, Entity, Offered, OutCandidates);
		}
	}
	EnsureDriverSources(World);

	/** Copied: GetComponentByType in AddPredictedStateCandidate can bring pending components into the scene, which edits the set. */
	TArray<verse::possessable_component*, TInlineAllocator<16>> Possessed;
	for (TSet<TWeakObjectPtr<verse::possessable_component>>::TIterator It = ScenePossessables.CreateIterator(); It; ++It)
	{
		verse::possessable_component* Possessable = It->Get();
		if (Possessable == nullptr)
		{
			It.RemoveCurrent();
			continue;
		}
		if (Possessable->GetWorld() == &World && UE::CadenceSceneGraph::ResolvePossessingPlayer(Possessable) != nullptr)
		{
			Possessed.Add(Possessable);
		}
	}
	for (verse::possessable_component* Possessable : Possessed)
	{
		UE::CadenceSceneGraph::AddPredictedStateCandidate(World, Possessable, Offered, OutCandidates);
	}

	/** Objects whose <predicts> handlers a replay re-runs: the entity state they predict is rewound with them. */
	if (const UCadencePredictsTickSubsystem* PredictsTick = World.GetSubsystem<UCadencePredictsTickSubsystem>())
	{
		TArray<UObject*> Objects;
		PredictsTick->GetResimulatedHandlerObjects(Objects);
		for (UObject* Object : Objects)
		{
			UE::CadenceSceneGraph::AddPredictedStateCandidate(World, Object, Offered, OutCandidates);
		}
	}

	/**
	 * Transforms predicted Verse code read or wrote lately, with the transforms their globals follow:
	 * tracked so a rewind restores them and a replayed frame plays a server-driven one back.
	 * Dropped once the accesses stop.
	 * The sync runs outside replays, so the frame here is the head.
	 */
	const uint64 HeadFrame = UCadenceSubsystem::GetCadenceFrameNumber(&World);
	for (TMap<TObjectKey<verse::transform_component>, FPredictedAccess>::TIterator It = PredictedAccesses.CreateIterator(); It; ++It)
	{
		verse::transform_component* Transform = It.Value().Transform.Get();
		if (Transform == nullptr || HeadFrame > It.Value().LastAccessFrame + UE::CadenceSceneGraph::Private::PredictedAccessKeepFrames)
		{
			It.RemoveCurrent();
			continue;
		}
		UE::CadenceSceneGraph::AddPredictedStateCandidate(World, Transform, Offered, OutCandidates);
	}
}

bool UCadenceSceneGraphSubsystem::ReadUntrackedState_GameThread(const UObject& Object, FCadenceBodyState& OutState) const
{
	const verse::transform_component* Transform = Cast<verse::transform_component>(&Object);
	if (Transform == nullptr)
	{
		return false;
	}
	/** As FCadenceEntityTransformStateSource reads it, through the untracked read: this is asked from inside a predicted write's tracking. */
	const FTransform Local = Transform->GetLocalFTransformUntracked();
	OutState.X = Local.GetLocation();
	OutState.R = Local.GetRotation();
	OutState.S = Local.GetScale3D();
	OutState.V = FVector::ZeroVector;
	OutState.W = FVector::ZeroVector;
	OutState.bSleeping = false;
	return true;
}

void UCadenceSceneGraphSubsystem::TrackPredictedState_GameThread(UObject& Object)
{
	verse::transform_component* Transform = Cast<verse::transform_component>(&Object);
	if (Transform == nullptr)
	{
		return;
	}

	const UCadenceSubsystem* Cadence = CadenceSubsystem.Get();
	const uint64 Frame = (Cadence != nullptr) ? Cadence->GetCadenceFrameNumber() : 0;

	auto&& NoteNewAccess = [this, Frame](verse::transform_component* Accessed)
	{
		FPredictedAccess& Access = PredictedAccesses.FindOrAdd(TObjectKey<verse::transform_component>(Accessed));
		if (Access.Transform.Get() == Accessed && Access.LastAccessFrame >= Frame)
		{
			return false;
		}
		Access.Transform = Accessed;
		Access.LastAccessFrame = Frame;
		return true;
	};

	/**
	 * The transform and every transform its global follows up the chain,
	 * parent or origin: a rewind restores those first,
	 * and a replayed frame plays a server-driven one back, so the dependent global heals right.
	 * A replayed access names an older frame than the head, so a stamp only ever moves forward.
	 * A transform noted at this frame or later noted its chain with it, so the walk ends there.
	 * That also ends an origin loop, which nothing refuses at runtime.
	 */
	if (!NoteNewAccess(Transform))
	{
		return;
	}

	for (const verse::entity* Entity = verse::transform_component::GetOriginParentEntity(Transform->GetEntityChecked()); Entity != nullptr; Entity = verse::transform_component::GetOriginParentEntity(Entity))
	{
		verse::transform_component* Ancestor = Entity->GetComponentByType<verse::transform_component>();
		if (Ancestor != nullptr && !NoteNewAccess(Ancestor))
		{
			return;
		}
	}
}

namespace UE::CadenceSceneGraph::Private
{
	/** Where Transform is drawn with every offset up its chain composed the way the transforms themselves compose, which a scale offset needs to reach what follows it. */
	FTransform ComposeDrawnTransform(const UCadenceStateCacheSubsystem& StateCache, const verse::transform_component& Transform, int32 Depth)
	{
		FTransform Local = Transform.GetLocalFTransformUntracked();
		FVector Translation;
		FQuat Rotation;
		FVector Scale;
		if (StateCache.GetVisualOffset(&Transform, Translation, Rotation, Scale))
		{
			Local.AddToTranslation(Translation);
			Local.SetRotation((Rotation * Local.GetRotation()).GetNormalized());
			Local.SetScale3D(Local.GetScale3D() + Scale);
		}

		FTransform Space = Transform.GetDependentTransform();
		const verse::entity* Entity = Transform.GetEntity();
		const verse::entity* FollowedEntity = Entity ? verse::transform_component::GetOriginParentEntity(Entity) : nullptr;
		const verse::transform_component* Followed = FollowedEntity ? UE::SceneGraphAPI::GetRelevantTransformComponent(FollowedEntity) : nullptr;
		/** The depth limit keeps a corrupt hierarchy from hanging the draw. */
		if (Followed != nullptr && Depth < 64)
		{
			const FTransform FollowedSimulated = Followed->GetGlobalFTransformUntracked();
			const FTransform FollowedDrawn = ComposeDrawnTransform(StateCache, *Followed, Depth + 1);
			/** An origin can place its follower off the transform it follows, and that placement is kept under the drawn one. */
			Space = Space.Equals(FollowedSimulated, 0.0) ? FollowedDrawn : Space.GetRelativeTransform(FollowedSimulated) * FollowedDrawn;
		}
		return Local * Space;
	}
}

bool UCadenceSceneGraphSubsystem::GetRenderTransform_GameThread(const UObject& Object, FTransform& OutWorld) const
{
	const verse::transform_component* Transform = Cast<verse::transform_component>(&Object);
	const UCadenceStateCacheSubsystem* StateCache = RegisteredWith.Get();
	if (Transform == nullptr || StateCache == nullptr)
	{
		return false;
	}

	/**
	 * A source's offset is the error of its own local transform.
	 * So a transform is drawn where it is simulated, moved by the offset of every transform up the chain it follows, parent or origin, its own first.
	 * Each moves what follows it rigidly, about where that transform itself is simulated.
	 * The presentation's reads, and a corrupt hierarchy must not hang the draw.
	 */
	bool bOffset = false;
	bool bScaleOffset = false;
	/** Read once an offset is found: most walks find none, and their caller then reads the transform itself. */
	FTransform Drawn;
	const verse::transform_component* Followed = Transform;
	for (int32 Depth = 0; Followed != nullptr && Depth <= 64; ++Depth)
	{
		FVector Translation;
		FQuat Rotation;
		FVector Scale;
		if (StateCache->GetVisualOffset(Followed, Translation, Rotation, Scale))
		{
			if (!bOffset)
			{
				Drawn = Transform->GetGlobalFTransformUntracked();
				bOffset = true;
			}
			/** The offset is in the space Followed's local transform is in, the transform of what it follows. */
			const FTransform Space = Followed->GetDependentTransform();
			const FVector WorldTranslation = Space.TransformVector(Translation);
			const FQuat WorldRotation = Space.GetRotation() * Rotation * Space.GetRotation().Inverse();
			const FVector Pivot = Followed->GetGlobalFTransformUntracked().GetLocation();
			Drawn.SetLocation(Pivot + WorldTranslation + WorldRotation.RotateVector(Drawn.GetLocation() - Pivot));
			bScaleOffset |= !Scale.IsZero();
			Drawn.SetRotation((WorldRotation * Drawn.GetRotation()).GetNormalized());
		}

		const verse::entity* Entity = Followed->GetEntity();
		const verse::entity* FollowedEntity = Entity ? verse::transform_component::GetOriginParentEntity(Entity) : nullptr;
		Followed = FollowedEntity ? UE::SceneGraphAPI::GetRelevantTransformComponent(FollowedEntity) : nullptr;
	}

	if (bOffset)
	{
		/** A scale offset does not move what follows it rigidly, so such a chain is composed link by link instead. */
		OutWorld = bScaleOffset ? UE::CadenceSceneGraph::Private::ComposeDrawnTransform(*StateCache, *Transform, 0) : Drawn;
	}
	return bOffset;
}
