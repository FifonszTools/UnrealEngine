// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstancedActorsInjectedTestFixture.h"
#include "InstancedActorsRuntimeRemovalProcessor.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassEntityTemplateRegistry.h"
#include "MassRepresentationFragments.h"
#include "MassSpawnerSubsystem.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Executor.h"
#include "Mass/ObserverManager.h"
#include "Mass/ProcessingContext.h"
#include "Mass/ProcessingQueue.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace UE::InstancedActorsTestSuite::Private
{
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FInstancedActorsInjectedDeferredDespawnTest, "System.InstancedActors.Injected.DeferredDespawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FInstancedActorsInjectedDeferredDespawnTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Scenario : { TEXT("QueuePreFlush"), TEXT("QueueObserver"),
		TEXT("LegacyObserver"), TEXT("QueueRemovalObserver"), TEXT("QueueRemovalObserverImmediate"),
		TEXT("QueueTwoBatches"), TEXT("QueueRestart"), TEXT("QueueRestartImmediate"),
		TEXT("Coalesced"), TEXT("CoalescedAppend"),
		TEXT("MultiSource"), TEXT("MultiSourceQueuedRemovals"), TEXT("PendingRemovalForcesDeferral") })
	{
		Names.Add(Scenario);
		Commands.Add(Scenario);
	}
}

bool FInstancedActorsInjectedDeferredDespawnTest::RunTest(const FString& Scenario)
{
	FTestConsoleVariable EnableInjection(TEXT("IA.EnableExperimentalInstanceInjection"));
	EnableInjection.Set(TEXT("1"));
	FTestConsoleVariable DeferSpawning(TEXT("IA.DeferSpawnEntities"));
	DeferSpawning.Set(TEXT("1"));
	FTestConsoleVariable DeferDestruction(TEXT("IA.DeferDespawnEntityDestructionWhenLocked"));
	DeferDestruction.Set(Scenario.StartsWith(TEXT("PendingRemovalForcesDeferral")) ? TEXT("0") : TEXT("1"));
	FTestConsoleVariable DeliverRemovals(TEXT("mass.observers.DeliverRemovalsUnderLock"));
	DeliverRemovals.Set(Scenario.EndsWith(TEXT("Immediate")) ? TEXT("1") : TEXT("0"));
	FTestConsoleVariable DeferRemoval(TEXT("IA.DeferRuntimeRemoveInstancesEntityDestruction"));
	DeferRemoval.Set(TEXT("1"));
	FTestConsoleVariable ReleaseTemplates(TEXT("IA.EnableReleasingEntityTemplatesAndExemplarActors"));
	ReleaseTemplates.Set(TEXT("1"));
	FTestConsoleVariable ReleaseOnVisualization(TEXT("IA.ReleaseEntityTemplateWhenRemovingVisualization"));
	ReleaseOnVisualization.Set(TEXT("1"));

	int32 EnsureCount = 0;
	FScopedEnsureHandler EnsureGuard([&EnsureCount](const FEnsureHandlerArgs&) { ++EnsureCount; return false; });

	FInjectedTestWorld TestWorld(*this, true);
	if (!TestWorld.Create()) { return false; }
	UWorld* World = TestWorld.GetWorld();
	auto* Manager = World->SpawnActor<AInstancedActorsInjectedTestManager>();
	if (!TestNotNull(TEXT("The manager exists"), Manager)) { return false; }

	const bool bMultiSource = Scenario.StartsWith(TEXT("MultiSource"));
	const bool bPendingRemovalForcesDeferral = Scenario.StartsWith(TEXT("PendingRemovalForcesDeferral"));
	if (!bMultiSource && !bPendingRemovalForcesDeferral) { Manager->SetRole(ROLE_SimulatedProxy); }
	UInstancedActorsData& Cooked = Manager->GetOrCreateActorInstanceData(AActor::StaticClass(), FInstancedActorsTagSet(), false);
	Cooked.AddInstance(FTransform(FVector(100, 0, 0)), false);
	Cooked.SetupLoadedInstances();
	Manager->SetupLoadedInstances();
	if (!TestWorld.BeginPlay()) { return false; }
	Manager->RequestRegistration();
	UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(World);
	if (!TestNotNull(TEXT("The subsystem exists"), Subsystem)) { return false; }
	Subsystem->Tick(0.0f);
	if (!TestTrue(TEXT("The manager has started"), Manager->HasSpawnedEntities())) { return false; }

	FMassEntityManager& Mass = Manager->GetMassEntityManagerChecked();
	FMassEntityTemplateRegistry& TemplateRegistry = World->GetSubsystem<UMassSpawnerSubsystem>()->GetMutableTemplateRegistryInstance();

	if (bPendingRemovalForcesDeferral)
	{
		// Verify that queued removal batches force deferred despawn even when IA.DeferDespawnEntityDestructionWhenLocked=0,
		// and that restarting refreshes the flagged shared fragment
		FTestConsoleVariable FlagSharedFragment(TEXT("IA.FlagSharedFragmentInsteadOfNullify"));
		FlagSharedFragment.Set(TEXT("1"));

		const TArray<FTransform> Input = { FTransform(FVector(1000, 0, 0)), FTransform(FVector(2000, 0, 0)) };
		FInstancedActorsInstanceIndex FirstRecord;
		auto* Data = Cast<UInstancedActorsInjectedTestData>(Manager->SeedInjectedTransforms(AInstancedActorsInjectedTestMeshActor::StaticClass(), FInstancedActorsTagSet(), Input, FirstRecord));
		if (!TestNotNull(TEXT("Authority injected source created"), Data)) { return false; }
		Subsystem->Tick(0.0f);
		if (!TestEqual(TEXT("Authority source materialized"), Data->Entities.Num(), 2)) { return false; }

		const FMassEntityHandle FirstEntity = Data->Entities[0];
		const FMassEntityHandle SecondEntity = Data->Entities[1];
		const FMassEntityTemplateID FirstTemplateID = Data->EntityTemplateID;

		// Queue removal of slot 0 via the removal processor into a separate un-flushed buffer so NumPendingEntityBatches > 0
		const FInstancedActorsInstanceIndex RemoveIdx(0);
		Data->RuntimeRemoveInstances(MakeArrayView(&RemoveIdx, 1));
		TStrongObjectPtr<UInstancedActorsRuntimeRemovalProcessor> RemovalProcessor(NewObject<UInstancedActorsRuntimeRemovalProcessor>(World));
		RemovalProcessor->CallInitialize(TNotNull<UObject*>(World), Mass.AsShared());
		TSharedPtr<FMassCommandBuffer> RemovalBuffer = MakeShared<FMassCommandBuffer>();
		{
			FMassExecutionContext RemovalContext = Mass.CreateExecutionContext(0.0f);
			RemovalContext.SetDeferredCommandBuffer(RemovalBuffer);
			RemovalProcessor->CallExecute(Mass, RemovalContext);
		}
		TestTrue(TEXT("Removal batch is queued in command buffer"), RemovalBuffer->HasPendingCommands());

		// Despawn & Deinitialize with DeferDespawn=0 and unlocked Mass: pending removal batch must still force deferred destruction
		Data->DespawnEntities();
		Data->Deinitialize();
		TestTrue(TEXT("Pending removal batch forced deferred destruction of remaining entity"), Mass.IsEntityValid(SecondEntity));
		TestTrue(TEXT("Pending removal entity still awaits its batch flush"), Mass.IsEntityValid(FirstEntity));

		// Restart before flushing: BuildTemplate must refresh the despawned shared fragment and spawn the surviving slot
		Data->Initialize();
		Data->SpawnEntities();
		TestEqual(TEXT("Restart preserved the surviving slot"), int32(Data->NumValidInstances), 1);
		const FMassEntityHandle RestartedEntity = Data->GetEntity(FInstancedActorsInstanceIndex(1));
		TestTrue(TEXT("Restart spawned a new live entity for slot 1"), Mass.IsEntityValid(RestartedEntity) && RestartedEntity != SecondEntity);

		// Verify the refreshed shared fragment points to Data and is not marked despawned
		bool bFoundLiveSharedFragment = false;
		Mass.ForEachSharedFragment<FInstancedActorsDataSharedFragment>([&](const FInstancedActorsDataSharedFragment& Shared)
		{
			if (Shared.InstanceData == Data && !Shared.bInstancedActorsDataDespawnedEntities)
			{
				bFoundLiveSharedFragment = true;
			}
		});
		TestTrue(TEXT("Restart refreshed the shared fragment for the new life"), bFoundLiveSharedFragment);

		// Flush both old batches: old entities must be destroyed while the restarted entity stays alive
		Mass.FlushCommands(RemovalBuffer);
		Mass.FlushCommands();
		TestFalse(TEXT("Old removed entity destroyed on flush"), Mass.IsEntityValid(FirstEntity));
		TestFalse(TEXT("Old despawned entity destroyed on flush"), Mass.IsEntityValid(SecondEntity));
		TestTrue(TEXT("Restarted entity survives old deferred cleanup"), Mass.IsEntityValid(RestartedEntity));
		TestNotNull(TEXT("Restarted template remains registered"), TemplateRegistry.FindTemplateFromTemplateID(Data->EntityTemplateID));
		TestEqual(TEXT("No ensure was reached"), EnsureCount, 0);
		return !HasAnyErrors();
	}

	if (bMultiSource)
	{
		const bool bQueuedRemovals = Scenario == TEXT("MultiSourceQueuedRemovals");
		const TSubclassOf<AActor> Classes[] = { AInstancedActorsInjectedTestMeshActor::StaticClass(), AInstancedActorsInjectedTestSourceActor::StaticClass(), AInstancedActorsInjectedTestReplacementActor::StaticClass() };
		TArray<UInstancedActorsInjectedTestData*> Sources;
		TArray<FMassEntityTemplateID> TemplateIDs;
		TArray<FMassEntityHandle> SpawnedEntities;
		TArray<TWeakObjectPtr<UInstancedStaticMeshComponent>> Components;
		for (int32 SourceIndex = 0; SourceIndex < UE_ARRAY_COUNT(Classes); ++SourceIndex)
		{
			TArray<FTransform> Input;
			for (int32 Index = 0; Index < 3; ++Index) { Input.Add(FTransform(FVector(10000 + Index * 100, -20000 + SourceIndex * 1000, 30))); }
			FInstancedActorsInstanceIndex FirstRecord;
			auto* Data = Cast<UInstancedActorsInjectedTestData>(Manager->SeedInjectedTransforms(Classes[SourceIndex], FInstancedActorsTagSet(), Input, FirstRecord));
			if (!TestNotNull(TEXT("Each injected source is created"), Data)) { return false; }
			if (!TestTrue(TEXT("Each injected source initializes"), Manager->TryInitializeInjectedInstanceData(*Data))) { return false; }
			if (!TestTrue(TEXT("Each injected source spawns"), Manager->TrySpawnPendingInjectedInstances(*Data, 3))) { return false; }
			Sources.Add(Data);
			TemplateIDs.Add(Data->EntityTemplateID);
			SpawnedEntities.Append(Data->Entities);
			for (int32 VisualizationIndex = 0; VisualizationIndex < Data->GetVisualizationCount(); ++VisualizationIndex)
			{
				for (UInstancedStaticMeshComponent* Component : Data->GetVisualizationChecked(VisualizationIndex).ISMComponents) { Components.Add(Component); }
			}
		}
		TestFalse(TEXT("The mesh source has visualization components"), Components.IsEmpty());
		TestEqual(TEXT("Every source spawned its population"), SpawnedEntities.Num(), 9);

		TStrongObjectPtr<UInstancedActorsInjectedTestObserver> Observer(NewObject<UInstancedActorsInjectedTestObserver>(World));
		ON_SCOPE_EXIT { Observer->Observe = nullptr; };
		TMap<FMassEntityHandle, int32> RemovedEntities;
		Observer->Observe = [&RemovedEntities](FMassExecutionContext& Context)
		{
			for (FMassExecutionContext::FEntityIterator It = Context.CreateEntityIterator(); It; ++It) { ++RemovedEntities.FindOrAdd(Context.GetEntity(It)); }
		};
		Mass.GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, Observer.Get());

		TSharedPtr<FMassCommandBuffer> RemovalBuffer = MakeShared<FMassCommandBuffer>();
		if (bQueuedRemovals)
		{
			TStrongObjectPtr<UInstancedActorsRuntimeRemovalProcessor> RemovalProcessor(NewObject<UInstancedActorsRuntimeRemovalProcessor>(World));
			RemovalProcessor->CallInitialize(TNotNull<UObject*>(World), Mass.AsShared());
			for (UInstancedActorsInjectedTestData* Data : Sources)
			{
				const FInstancedActorsInstanceIndex First(0);
				Data->RuntimeRemoveInstances(MakeArrayView(&First, 1));
			}
			UE::Mass::FProcessingContext ProcessingContext(Mass, 0.0f, false);
			ProcessingContext.SetCommandBuffer(RemovalBuffer);
			UE::Mass::Executor::Run(*RemovalProcessor, ProcessingContext);
			TestTrue(TEXT("The removal batches are still queued"), RemovalBuffer->HasPendingCommands());
			Mass.AppendCommands(RemovalBuffer);
		}
		{
			TSharedPtr<FMassObserverManager::FObserverLock> Lock = Mass.GetOrMakeObserversLock();
			Manager->DespawnAllEntities();
			for (UInstancedActorsInjectedTestData* Data : Sources)
			{
				TestEqual(TEXT("Each source hands its visualizations to the deferred command"), Data->GetVisualizationCount(), 0);
				TestTrue(TEXT("Each source clears its mapping"), Data->Entities.IsEmpty());
			}
		}
		Mass.FlushCommands();
		Mass.FlushCommands();
		Observer->Observe = nullptr;

		for (FMassEntityHandle Entity : SpawnedEntities)
		{
			TestFalse(TEXT("Every spawned entity is destroyed"), Mass.IsEntityValid(Entity));
			const int32* Count = RemovedEntities.Find(Entity);
			TestEqual(TEXT("Every spawned entity is removed exactly once"), Count ? *Count : 0, 1);
		}
		for (int32 SourceIndex = 0; SourceIndex < Sources.Num(); ++SourceIndex)
		{
			TestNull(TEXT("Each finalized template is released"), TemplateRegistry.FindTemplateFromTemplateID(TemplateIDs[SourceIndex]));
			TestEqual(TEXT("Each source despawned once"), Sources[SourceIndex]->DespawnCount, 1);
		}
		for (const TWeakObjectPtr<UInstancedStaticMeshComponent>& Component : Components) { TestFalse(TEXT("Each visualization component is retired"), Component.IsValid() && Component->IsRegistered()); }
		TestEqual(TEXT("No component routing is left"), Manager->GetTestComponentCount(), 0);
		TestEqual(TEXT("No ensure was reached"), EnsureCount, 0);
		return !HasAnyErrors();
	}

	auto ReceiveSource = [&](int32 Slot, TSubclassOf<AActor> SourceClass = AInstancedActorsInjectedTestMeshActor::StaticClass())
	{
		TStrongObjectPtr<UInstancedActorsInjectedTestData> Data(NewObject<UInstancedActorsInjectedTestData>(Manager));
		Manager->OnSubobjectCreatedFromReplication(Data.Get());
		DeliverInjectedSource(*Data, Slot, uint16(Slot), SourceClass);
		const FTransform Transform(FVector(1000 * Slot, 0, 0));
		DeliverInjectedTransforms(*Data, 0, MakeArrayView(&Transform, 1));
		return Data;
	};

	if (Scenario.StartsWith(TEXT("Coalesced")))
	{
		TArray<TStrongObjectPtr<UInstancedActorsInjectedTestData>> Sources;
		Sources.Add(ReceiveSource(1));
		Sources.Add(ReceiveSource(2, AInstancedActorsInjectedTestSourceActor::StaticClass()));
		for (auto& Source : Sources)
		{
			TArray<FTransform> MoreTransforms;
			for (int32 Index = 1; Index < 6; ++Index) { MoreTransforms.Emplace(FVector(Index * 100, 0, 0)); }
			DeliverInjectedTransforms(*Source, 1, MoreTransforms);
		}
		for (int32 Pass = 0; Pass < 3; ++Pass) { Subsystem->Tick(0.0f); }
		TArray<FMassEntityTemplateID> Templates;
		for (auto& Source : Sources)
		{
			if (!TestEqual(TEXT("Each source spawned six entities"), Source->Entities.Num(), 6)) { return false; }
			Templates.Add(Source->EntityTemplateID);
		}
		TSharedRef<FMassEntityManager> KeepMassAlive = Mass.AsShared();
		TSharedPtr<FMassCommandBuffer> Buffer = MakeShared<FMassCommandBuffer>();
		TStrongObjectPtr<UInstancedActorsRuntimeRemovalProcessor> Processor(NewObject<UInstancedActorsRuntimeRemovalProcessor>(World));
		Processor->CallInitialize(TNotNull<UObject*>(World), Mass.AsShared());
		TStrongObjectPtr<UInstancedActorsInjectedTestObserver> Observer(NewObject<UInstancedActorsInjectedTestObserver>(World));
		ON_SCOPE_EXIT { Observer->Observe = nullptr; };
		Mass.GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, Observer.Get());
		bool bDestroyedManager = false;
		FMassCommandBuffer* FirstBuffer = nullptr;
		TArray<FMassEntityHandle> Removed;
		TArray<int32> Notifications;
		bool bLastRound = false;
		Observer->Observe = [&](FMassExecutionContext& Context)
		{
			bool bObservedTarget = false;
			for (int32 Index = 0; Index < Removed.Num(); ++Index)
			{
				if (Context.GetEntities().Contains(Removed[Index]))
				{
					++Notifications[Index];
					bObservedTarget = true;
				}
			}
			if (!bObservedTarget) { return; }
			if (bLastRound && !bDestroyedManager)
			{
				bDestroyedManager = World->DestroyActor(Manager, true);
				TestTrue(TEXT("A removal observer tears down both sources"), bDestroyedManager);
			}
			for (const auto Template : Templates)
			{
				TestNotNull(TEXT("Every source template survives the combined removal callbacks"), TemplateRegistry.FindTemplateFromTemplateID(Template));
			}
		};
		for (int32 Round = 0; Round < 3; ++Round)
		{
			Removed.Reset();
			Notifications.Init(0, 4);
			bLastRound = Round == 2;
			FMassExecutionContext Context = Mass.CreateExecutionContext(0.0f);
			if (Scenario.Contains(TEXT("Append"))) { Context.SetDeferredCommandBuffer(Buffer); }
			if (Round == 0) { FirstBuffer = &Context.Defer(); }
			if (Round == 2) { TestTrue(TEXT("The third round reuses the first command buffer"), FirstBuffer == &Context.Defer()); }
			for (auto& Source : Sources)
			{
				for (int32 Offset = 0; Offset < 2; ++Offset)
				{
					const FInstancedActorsInstanceIndex Index(Round * 2 + Offset);
					Removed.Add(Source->GetEntity(Index));
					Source->RuntimeRemoveInstances(MakeArrayView(&Index, 1));
					Processor->CallExecute(Mass, Context);
				}
			}
			for (const auto Entity : Removed) { TestTrue(TEXT("All extracted entities await flushing"), Mass.IsEntityValid(Entity)); }
			if (Scenario.Contains(TEXT("Append")) && Round == 2)
			{
				TSharedPtr<FMassCommandBuffer> Destination = MakeShared<FMassCommandBuffer>();
				Destination->MoveAppend(*Buffer);
				Mass.FlushCommands(Destination);
				TestFalse(TEXT("Moving commands empties their source buffer"), Buffer->HasPendingCommands());
			}
			else
			{
				Context.FlushDeferred();
			}
			for (int32 Index = 0; Index < Removed.Num(); ++Index)
			{
				TestFalse(TEXT("The flush destroyed each requested entity"), Mass.IsEntityValid(Removed[Index]));
				TestEqual(TEXT("Each entity is observed exactly once"), Notifications[Index], 1);
			}
			Observer->Observe = nullptr;
			TestFalse(TEXT("The flushed buffer has no pending commands"), Context.Defer().HasPendingCommands());
		}
		TestTrue(TEXT("The final round reached callback teardown"), bDestroyedManager);
		for (const auto Template : Templates)
		{
			TestNull(TEXT("Completing all batches releases each retired template"), TemplateRegistry.FindTemplateFromTemplateID(Template));
		}
		TestEqual(TEXT("No ensure was reached"), EnsureCount, 0);
		return !HasAnyErrors();
	}

	const bool bTwoBatches = Scenario.Contains(TEXT("TwoBatches"));
	const bool bRestart = Scenario.Contains(TEXT("Restart"));
	const bool bRemovalObserver = Scenario.Contains(TEXT("RemovalObserver"));
	auto Old = ReceiveSource(1);
	if (bTwoBatches || bRestart)
	{
		const FTransform Transform(FVector(2000, 0, 0));
		DeliverInjectedTransforms(*Old, 1, MakeArrayView(&Transform, 1));
	}
	Subsystem->Tick(0.0f);
	if (!TestEqual(TEXT("The received source spawned its entities"), Old->Entities.Num(), (bTwoBatches || bRestart) ? 2 : 1)) { return false; }

	const FMassEntityHandle Target = Old->Entities[0];
	const FMassEntityHandle SecondTarget = bTwoBatches ? Old->Entities[1] : FMassEntityHandle();
	const FMassEntityTemplateID TemplateID = Old->EntityTemplateID;
	FMassEntityTemplateID RestartedTemplateID;
	FMassEntityHandle RestartedEntity;
	TSharedRef<FMassEntityManager> KeepMassAlive = Mass.AsShared();
	bool bDestroyedManager = false;
	int32 TargetRemovalNotifications = 0;
	int32 SecondRemovalNotifications = 0;
	TFunction<void()> DestroyManager;

	TStrongObjectPtr<UInstancedActorsInjectedTestObserver> RemovalObserver(NewObject<UInstancedActorsInjectedTestObserver>(World));
	TStrongObjectPtr<UInstancedActorsInjectedBoundaryObserver> CreationObserver(NewObject<UInstancedActorsInjectedBoundaryObserver>(World));
	ON_SCOPE_EXIT { RemovalObserver->Observe = nullptr; CreationObserver->Observe = nullptr; };

	RemovalObserver->Observe = [&](FMassExecutionContext& Context)
	{
		if (bTwoBatches && Context.GetEntities().Contains(SecondTarget))
		{
			++SecondRemovalNotifications;
			TestNotNull(TEXT("The second batch retains its template through removal observers"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
		}
		if (!Context.GetEntities().Contains(Target)) { return; }
		++TargetRemovalNotifications;
		TestNotNull(TEXT("The extracted entity retains its finalized template until removal observers run"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
		if (bRemovalObserver)
		{
			DestroyManager();
			TestNotNull(TEXT("Teardown during removal retains the template until the callback returns"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
		}
	};
	Mass.GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, RemovalObserver.Get());

	DestroyManager = [&]
	{
		if (bDestroyedManager) { return; }
		bDestroyedManager = World->DestroyActor(Manager, true);
		TestTrue(TEXT("Normal world actor destruction accepts the manager"), bDestroyedManager);
	};

	TSharedPtr<FMassObserverManager::FObserverLock> ObserverLock = Mass.GetOrMakeObserversLock();
	FMassEntityHandle Probe;
	if (Scenario.Contains(TEXT("Observer")) && !bRemovalObserver)
	{
		CreationObserver->Observe = DestroyManager;
		Mass.GetObserverManager().AddObserverInstance(FInstancedActorsInjectedBoundaryFragment::StaticStruct(), EMassObservedOperationFlags::CreateEntity, CreationObserver.Get());
		FMassElementBitSet Composition;
		Composition.Add<FInstancedActorsInjectedBoundaryFragment>();
		Probe = Mass.CreateEntity(Mass.CreateArchetype(Composition));
		TestNotNull(TEXT("The probe has its observed fragment"), Mass.GetFragmentDataPtr<FInstancedActorsInjectedBoundaryFragment>(Probe));
		TestFalse(TEXT("The phase observer lock delays the callback"), bDestroyedManager);
	}
	const FInstancedActorsInstanceIndex Index(0);
	Old->RuntimeRemoveInstances(MakeArrayView(&Index, 1));
	TestTrue(TEXT("Runtime removal leaves the entity alive before processing"), Mass.IsEntityValid(Target));
	TStrongObjectPtr<UInstancedActorsRuntimeRemovalProcessor> Processor(NewObject<UInstancedActorsRuntimeRemovalProcessor>(World));
	Processor->CallInitialize(TNotNull<UObject*>(World), Mass.AsShared());

	auto PreFlush = [&]
	{
		TestTrue(TEXT("The real removal processor extracted the target"), Mass.GetFragmentDataChecked<FMassRepresentationFragment>(Target).bIsPendingDestruction);
		ObserverLock.Reset();
		if (bRestart)
		{
			Old->DespawnEntities();
			Old->Deinitialize();
			Old->Initialize();
			Old->SpawnEntities();
			RestartedTemplateID = Old->EntityTemplateID;
			RestartedEntity = Old->GetEntity(FInstancedActorsInstanceIndex(1));
			TestTrue(TEXT("The restarted life spawned its surviving slot"), Mass.IsEntityValid(RestartedEntity));
			TestTrue(TEXT("The received source has a distinct template for its new life"), RestartedTemplateID != TemplateID);
		}
		if (Scenario.Contains(TEXT("PreFlush"))) { DestroyManager(); }
		if (bTwoBatches)
		{
			const FInstancedActorsInstanceIndex SecondIndex(1);
			Old->RuntimeRemoveInstances(MakeArrayView(&SecondIndex, 1));
			TStrongObjectPtr<UInstancedActorsRuntimeRemovalProcessor> SecondProcessor(NewObject<UInstancedActorsRuntimeRemovalProcessor>(World));
			SecondProcessor->CallInitialize(TNotNull<UObject*>(World), Mass.AsShared());
			auto SecondPreFlush = [&]
			{
				TestTrue(TEXT("The second processor extracted its own batch"), Mass.GetFragmentDataChecked<FMassRepresentationFragment>(SecondTarget).bIsPendingDestruction);
				DestroyManager();
			};
			if (Scenario.StartsWith(TEXT("Queue")))
			{
				UE::Mass::FProcessingQueue Queue;
				Queue.AddProcessor(TNotNull<UMassProcessor*>(SecondProcessor.Get()));
				Queue.Execute(UE::Mass::FProcessingContext(Mass), ENamedThreads::GameThread, {}, SecondPreFlush);
			}
			else
			{
				FGraphEventRef Event = UE::Mass::Executor::TriggerParallelTasks(*SecondProcessor, UE::Mass::FProcessingContext(Mass), [] {}, ENamedThreads::GameThread, SecondPreFlush);
				FTaskGraphInterface::Get().WaitUntilTaskCompletes(Event, ENamedThreads::GameThread);
			}
			TestTrue(TEXT("The outer batch is still awaiting its own flush"), Mass.IsEntityValid(Target));
			TestFalse(TEXT("The inner batch completed first"), Mass.IsEntityValid(SecondTarget));
			TestNotNull(TEXT("Completing the inner batch does not release the outer batch resources"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
		}
	};
	if (Scenario.StartsWith(TEXT("Queue")))
	{
		UE::Mass::FProcessingQueue Queue;
		Queue.AddProcessor(TNotNull<UMassProcessor*>(Processor.Get()));
		Queue.Execute(UE::Mass::FProcessingContext(Mass), ENamedThreads::GameThread, {}, PreFlush);
	}
	else
	{
		FGraphEventRef Event = UE::Mass::Executor::TriggerParallelTasks(*Processor, UE::Mass::FProcessingContext(Mass), [] {}, ENamedThreads::GameThread, PreFlush);
		FTaskGraphInterface::Get().WaitUntilTaskCompletes(Event, ENamedThreads::GameThread);
	}
	if (bRestart)
	{
		TestTrue(TEXT("The old completion preserves the restarted entity"), Mass.IsEntityValid(RestartedEntity));
		TestNotNull(TEXT("The old completion preserves the restarted template"), TemplateRegistry.FindTemplateFromTemplateID(RestartedTemplateID));
		bDestroyedManager = World->DestroyActor(Manager, true);
	}
	TestTrue(TEXT("The scenario reached manager destruction"), bDestroyedManager);
	TestFalse(TEXT("The normal command flush destroyed the extracted entity"), Mass.IsEntityValid(Target));
	TestEqual(TEXT("The target received one removal notification"), TargetRemovalNotifications, 1);
	TestEqual(TEXT("The second target receives exactly its own removal notification"), SecondRemovalNotifications, bTwoBatches ? 1 : 0);
	TestNull(TEXT("The final completed batch releases the retired template"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
	if (Probe.IsSet() && Mass.IsEntityValid(Probe)) { Mass.DestroyEntity(Probe); }
	TestEqual(TEXT("No ensure was reached"), EnsureCount, 0);
	return !HasAnyErrors();
}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
