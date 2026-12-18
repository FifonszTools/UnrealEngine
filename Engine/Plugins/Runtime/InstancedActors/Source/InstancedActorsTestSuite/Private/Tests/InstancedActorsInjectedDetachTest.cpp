// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstancedActorsInjectedTestFixture.h"
#include "InstancedActorsRepresentationSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "MassActorSubsystem.h"
#include "MassEntityTemplateRegistry.h"
#include "MassRepresentationFragments.h"
#include "MassSpawnerSubsystem.h"
#include "Mass/EntityManager.h"
#include "UObject/GarbageCollection.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace UE::InstancedActorsTestSuite::Private
{
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FInstancedActorsInjectedDetachTest, "System.InstancedActors.Injected.ReplicatedDetach", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FInstancedActorsInjectedDetachTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Scenario : { TEXT("Replacement"), TEXT("DeferredGC"), TEXT("PendingRemoval"),
		TEXT("RestartBeforeFlush"), TEXT("BeforeMaterialization"), TEXT("RepeatedReplacement"), TEXT("PendingRemovalWhileProcessing"),
		TEXT("ReplicatedActorReassigned"), TEXT("InitializedWithoutSpawn"), TEXT("EmptySpawn"), TEXT("DetachThenEndPlay"),
		TEXT("HeterogeneousSourcesDeferred"), TEXT("StaleHandleSpawned"), TEXT("StaleHandleWhileProcessing"),
		TEXT("BoundsShrinkWithCooked"), TEXT("BoundsShrinkEmptyManager"), TEXT("DroppedActorLinksWarning"),
		TEXT("SharedOwnerMatching1"), TEXT("SharedOwnerForeign1"),
		TEXT("ReleasePolicyReceived0"), TEXT("ReleasePolicyReceived3"), TEXT("ReleasePolicyCooked3") })
	{
		Names.Add(Scenario);
		Commands.Add(Scenario);
	}
}

bool FInstancedActorsInjectedDetachTest::RunTest(const FString& Scenario)
{
	FTestConsoleVariable EnableInjection(TEXT("IA.EnableExperimentalInstanceInjection"));
	EnableInjection.Set(TEXT("1"));
	FTestConsoleVariable DeferSpawning(TEXT("IA.DeferSpawnEntities"));
	DeferSpawning.Set(TEXT("1"));
	FTestConsoleVariable DeferDestruction(TEXT("IA.DeferDespawnEntityDestructionWhenLocked"));
	DeferDestruction.Set(TEXT("1"));
	FTestConsoleVariable DeferRemoval(TEXT("IA.DeferRuntimeRemoveInstancesEntityDestruction"));
	DeferRemoval.Set(TEXT("1"));
	FTestConsoleVariable ReleaseTemplates(TEXT("IA.EnableReleasingEntityTemplatesAndExemplarActors"));
	ReleaseTemplates.Set(TEXT("1"));
	FTestConsoleVariable ReleaseOnVisualization(TEXT("IA.ReleaseEntityTemplateWhenRemovingVisualization"));
	ReleaseOnVisualization.Set(TEXT("1"));

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("The fixture mesh exists"), Mesh)) { return false; }

	FInjectedTestWorld TestWorld(*this, true);
	if (!TestWorld.Create()) { return false; }
	UWorld* World = TestWorld.GetWorld();
	auto* Manager = World->SpawnActor<AInstancedActorsInjectedTestManager>();
	if (!TestNotNull(TEXT("The client manager exists"), Manager)) { return false; }
	Manager->SetRole(ROLE_SimulatedProxy);
	UInstancedActorsData* Cooked = nullptr;
	if (Scenario != TEXT("BoundsShrinkEmptyManager"))
	{
		Cooked = &Manager->GetOrCreateActorInstanceData(AActor::StaticClass(), FInstancedActorsTagSet(), false);
		Cooked->AddInstance(FTransform(FVector(100, 0, 0)), false);
		Cooked->SetupLoadedInstances();
	}
	Manager->SetupLoadedInstances();
	if (!TestWorld.BeginPlay()) { return false; }
	Manager->RequestRegistration();
	UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(World);
	if (!TestNotNull(TEXT("The subsystem exists"), Subsystem)) { return false; }
	Subsystem->Tick(0.0f);
	if (!TestTrue(TEXT("The client manager has started"), Manager->HasSpawnedEntities())) { return false; }

	FMassEntityManager& Mass = Manager->GetMassEntityManagerChecked();
	FMassEntityTemplateRegistry& TemplateRegistry = World->GetSubsystem<UMassSpawnerSubsystem>()->GetMutableTemplateRegistryInstance();
	const TArray<FMassEntityHandle> CookedEntities = Cooked ? Cooked->Entities : TArray<FMassEntityHandle>();

	auto ReceiveSource = [&](int32 Slot, bool bIncludeTransforms = true, TSubclassOf<AActor> SourceClass = AInstancedActorsInjectedTestMeshActor::StaticClass(), FVector Location = FVector::ZeroVector)
	{
		TStrongObjectPtr<UInstancedActorsInjectedTestData> Data(NewObject<UInstancedActorsInjectedTestData>(Manager));
		Manager->OnSubobjectCreatedFromReplication(Data.Get());
		DeliverInjectedSource(*Data, Slot, uint16(Slot), SourceClass);
		if (!bIncludeTransforms) { return Data; }
		const FTransform Transform(Location.IsZero() ? FVector(1000 * Slot, 0, 0) : Location);
		DeliverInjectedTransforms(*Data, 0, MakeArrayView(&Transform, 1));
		return Data;
	};

	if (Scenario == TEXT("BoundsShrinkWithCooked") || Scenario == TEXT("BoundsShrinkEmptyManager"))
	{
		const FBox InitialBounds = Manager->GetInstanceBounds();
		const FVector FarLocation(80000, -90000, 500);
		auto QueryManagerCount = [&](const FVector& Point)
		{
			int32 FoundCount = 0;
			Subsystem->ForEachManager(FBox(Point - FVector(10), Point + FVector(10)), [&](AInstancedActorsManager& Found)
			{
				if (&Found == Manager) { ++FoundCount; }
				return true;
			});
			return FoundCount;
		};
		TestEqual(TEXT("Far location is not indexed before receiving the injected source"), QueryManagerCount(FarLocation), 0);
		auto FarSource = ReceiveSource(Cooked ? 1 : 0, true, AInstancedActorsInjectedTestMeshActor::StaticClass(), FarLocation);
		Subsystem->Tick(0.0f);
		if (!TestEqual(TEXT("Far source materialized"), FarSource->Entities.Num(), 1)) { return false; }
		TestTrue(TEXT("Manager bounds expanded to include the far injected source"), Manager->GetInstanceBounds().IsInsideOrOn(FarLocation));
		TestEqual(TEXT("Spatial index finds the manager at the far injected location"), QueryManagerCount(FarLocation), 1);

		Manager->OnSubobjectDestroyFromReplication(FarSource.Get());
		TestEqual(TEXT("Detaching the far source removes it from the spatial index"), QueryManagerCount(FarLocation), 0);
		if (Cooked)
		{
			TestTrue(TEXT("Manager bounds shrank back to cooked bounds"), Manager->GetInstanceBounds().Equals(InitialBounds));
			TestEqual(TEXT("Manager remains discoverable at cooked bounds"), QueryManagerCount(FVector(100, 0, 0)), 1);
		}
		else
		{
			TestFalse(TEXT("Empty manager returns to invalid bounds after detaching its sole injected source"), Manager->GetInstanceBounds().IsValid != 0);
		}
		Manager->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		TestFalse(TEXT("EndPlay unregisters cleanly after bounds shrink"), Manager->GetManagerHandle().IsValid());
		return !HasAnyErrors();
	}

	if (Scenario == TEXT("DroppedActorLinksWarning"))
	{
		// Run non-warning suppression cases before the active-manager warning case because the warning latch is process-wide
		auto ActiveData1 = ReceiveSource(1, false);
		auto ActiveData2 = ReceiveSource(2, false);
		auto SpawnedData = ReceiveSource(3, true);
		Subsystem->Tick(0.0f);

		// 1. Destroying actor cached on an active manager must not warn
		AActor* DestroyingActor = World->SpawnActor<AActor>();
		DestroyingActor->SetRole(ROLE_SimulatedProxy);
		ActiveData1->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *DestroyingActor);
		DestroyingActor->Destroy();
		Manager->OnSubobjectDestroyFromReplication(ActiveData1.Get());

		// 2. Live actor on a stopped (EndPlay) manager must not warn
		auto StoppedManager = World->SpawnActor<AInstancedActorsInjectedTestManager>();
		StoppedManager->SetRole(ROLE_SimulatedProxy);
		StoppedManager->SetupLoadedInstances();
		StoppedManager->RequestRegistration();
		Subsystem->Tick(0.0f);
		TStrongObjectPtr<UInstancedActorsInjectedTestData> StoppedData(NewObject<UInstancedActorsInjectedTestData>(StoppedManager));
		StoppedManager->OnSubobjectCreatedFromReplication(StoppedData.Get());
		DeliverInjectedSource(*StoppedData, 0, 1);
		AActor* StoppedActor = World->SpawnActor<AActor>();
		StoppedActor->SetRole(ROLE_SimulatedProxy);
		StoppedData->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *StoppedActor);
		StoppedManager->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		StoppedManager->OnSubobjectDestroyFromReplication(StoppedData.Get());

		// 3. Live actor on an active manager logs at most once across detaches (pre-spawn cached + post-spawn re-cached)
		AActor* LiveActor1 = World->SpawnActor<AActor>();
		AActor* LiveActor2 = World->SpawnActor<AActor>();
		LiveActor1->SetRole(ROLE_SimulatedProxy);
		LiveActor2->SetRole(ROLE_SimulatedProxy);
		ActiveData2->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *LiveActor1);
		SpawnedData->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *LiveActor2);

		// Allow 0 or 1 occurrence in case an earlier test in the same process already latched the static flag
		AddExpectedMessage(TEXT("detached from replication while dropping"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		Manager->OnSubobjectDestroyFromReplication(ActiveData2.Get());
		Manager->OnSubobjectDestroyFromReplication(SpawnedData.Get());
		TestTrue(TEXT("Both active sources detached cleanly"), ActiveData2->IsTestDetached() && SpawnedData->IsTestDetached());
		TestFalse(TEXT("Detached spawned actor was unlinked from MassActorSubsystem"), World->GetSubsystem<UMassActorSubsystem>()->GetEntityHandleFromActor(LiveActor2).IsValid());
		return !HasAnyErrors();
	}

	if (Scenario.StartsWith(TEXT("StaleHandle")))
	{
		int32 EnsureCount = 0;
		FScopedEnsureHandler EnsureGuard([&EnsureCount](const FEnsureHandlerArgs&) { ++EnsureCount; return false; });

		auto Data = ReceiveSource(1, true, AInstancedActorsInjectedTestSourceActor::StaticClass());
		const FTransform SecondTransform(FVector(2000, 0, 0));
		DeliverInjectedTransforms(*Data, 1, MakeArrayView(&SecondTransform, 1));
		Subsystem->Tick(0.0f);
		if (!TestEqual(TEXT("The received source has two entities"), Data->Entities.Num(), 2)) { return false; }
		const TArray<FMassEntityHandle> LiveEntities = Data->Entities;
		const FInstancedActorsInstanceHandle StaleHandle(*Data, FInstancedActorsInstanceIndex(0));
		const FInstancedActorsInstanceIndex Second(1);
		if (Scenario == TEXT("StaleHandleWhileProcessing"))
		{
			const FMassEntityManager::FScopedProcessing ProcessingScope = Mass.NewProcessingScope();
			Manager->OnSubobjectDestroyFromReplication(Data.Get());
		}
		else
		{
			Manager->OnSubobjectDestroyFromReplication(Data.Get());
		}
		Mass.FlushCommands();
		TestTrue(TEXT("The source is detached"), Data->IsTestDetached());
		TestEqual(TEXT("A detached source has no valid instances"), int32(Data->NumValidInstances), 0);
		TestTrue(TEXT("A detached source has no negative free count"), Data->GetNumFreeInstances() >= 0);
		for (FMassEntityHandle Entity : LiveEntities) { TestFalse(TEXT("Detach destroys the received entities"), Mass.IsEntityValid(Entity)); }

		AActor* LateActor = World->SpawnActor<AActor>();
		if (!TestNotNull(TEXT("The late actor is spawned"), LateActor)) { return false; }
		LateActor->SetRole(ROLE_SimulatedProxy);
		StaleHandle.GetInstanceActorDataChecked().DestroyInstance(StaleHandle.GetInstanceIndex());
		Data->RuntimeRemoveInstances(MakeArrayView(&Second, 1));
		Data->SetReplicatedActor(StaleHandle.GetInstanceIndex(), *LateActor);
		Data->RuntimeRemoveAllInstances();
		Manager->OnSubobjectDestroyFromReplication(Data.Get());
		Mass.FlushCommands();
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("A detached source still has no valid instances"), int32(Data->NumValidInstances), 0);
		TestTrue(TEXT("A detached source still has no negative free count"), Data->GetNumFreeInstances() >= 0);
		TestTrue(TEXT("A detached source owns no entities"), Data->Entities.IsEmpty());
		TestEqual(TEXT("Repeated detach deinitializes an initialized source exactly once"), Data->DeinitializeCount, 1);
		TestFalse(TEXT("A detached source cannot request another life"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Data));
		TestEqual(TEXT("No ensure was reached"), EnsureCount, 0);
		return !HasAnyErrors();
	}

	const bool bInitializeWithoutTransforms = Scenario == TEXT("InitializedWithoutSpawn") || Scenario == TEXT("EmptySpawn");
	auto Old = ReceiveSource(1, !bInitializeWithoutTransforms);
	if (bInitializeWithoutTransforms)
	{
		Subsystem->Tick(0.0f);
		Old->Initialize();
		const bool bStartEmptySpawn = Scenario == TEXT("EmptySpawn");
		if (bStartEmptySpawn)
		{
			Old->SpawnEntities();
			TestTrue(TEXT("An empty spawn creates no entities"), Old->Entities.IsEmpty());
		}
		const FMassEntityTemplateID TemplateID = Old->EntityTemplateID;
		const FMassEntityTemplateID BaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(TemplateID, 0);
		TestNotNull(TEXT("Initialization registered its base template"), TemplateRegistry.FindTemplateFromTemplateID(BaseTemplateID));
		TWeakObjectPtr<UInstancedStaticMeshComponent> Component = Old->GetDefaultVisualizationChecked().ISMComponents[0];
		Manager->OnSubobjectDestroyFromReplication(Old.Get());
		TestEqual(TEXT("Detach deinitializes once"), Old->DeinitializeCount, 1);
		TestEqual(TEXT("Only a started spawn receives a despawn notification"), Old->DespawnCount, bStartEmptySpawn ? 1 : 0);
		Manager->OnSubobjectDestroyFromReplication(Old.Get());
		TestEqual(TEXT("Repeated detach does not deinitialize again"), Old->DeinitializeCount, 1);
		TestEqual(TEXT("Repeated detach does not despawn again"), Old->DespawnCount, bStartEmptySpawn ? 1 : 0);
		TestFalse(TEXT("Visualization resources are released"), Component.IsValid() && Component->IsRegistered());
		TestNull(TEXT("The finalized template is released"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
		TestNull(TEXT("The base template is released"), TemplateRegistry.FindTemplateFromTemplateID(BaseTemplateID));
		return !HasAnyErrors();
	}
	if (Scenario == TEXT("BeforeMaterialization"))
	{
		Manager->OnSubobjectDestroyFromReplication(Old.Get());
		TestEqual(TEXT("An uninitialized source has no deinitialization callback"), Old->DeinitializeCount, 0);
		TestFalse(TEXT("Detach cancels the pending request"), Manager->HasPendingInjectedInstanceWork());
		TestFalse(TEXT("A detached source cannot request another life"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Old));
		Old->MarkAsGarbage();
		Old.Reset();
		CollectGarbage(RF_NoFlags, true);
		Old = ReceiveSource(1);
	}
	const bool bHeterogeneous = Scenario.StartsWith(TEXT("HeterogeneousSources"));
	const TSubclassOf<AActor> LaterClass = bHeterogeneous ? AInstancedActorsInjectedTestOtherMeshActor::StaticClass() : AInstancedActorsInjectedTestMeshActor::StaticClass();
	auto Later = ReceiveSource(2, true, LaterClass);
	Subsystem->Tick(0.0f);
	const TArray<FMassEntityHandle> InitialEntities = Old->Entities;
	const TArray<FMassEntityHandle> LaterEntities = Later->Entities;
	if (!TestEqual(TEXT("The old source has one entity"), InitialEntities.Num(), 1) || !TestTrue(TEXT("The old entity is alive before detach"), Mass.IsEntityValid(InitialEntities[0]))) { return false; }
	if (!TestEqual(TEXT("The later source has one entity"), LaterEntities.Num(), 1) || !TestTrue(TEXT("The later entity is alive before detach"), Mass.IsEntityValid(LaterEntities[0]))) { return false; }

	const FMassEntityTemplateID LaterTemplateID = Later->EntityTemplateID;
	const FMassEntityTemplateID LaterBaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(LaterTemplateID, 0);
	const FMassRepresentationFragment LaterRepresentation = Mass.GetFragmentDataChecked<FMassRepresentationFragment>(LaterEntities[0]);
	const int16 InitialActorTemplateIndex = Mass.GetFragmentDataChecked<FMassRepresentationFragment>(InitialEntities[0]).HighResTemplateActorIndex;
	TArray<TWeakObjectPtr<UInstancedStaticMeshComponent>> LaterComponents;
	TArray<int32> LaterInstanceCounts;
	for (UInstancedStaticMeshComponent* Component : Later->GetDefaultVisualizationChecked().ISMComponents)
	{
		LaterComponents.Add(Component);
		LaterInstanceCounts.Add(Component->GetInstanceCount());
	}
	if (!TestFalse(TEXT("The later source has visualization components"), LaterComponents.IsEmpty())) { return false; }
	auto CheckSurvivors = [&]()
	{
		TestTrue(TEXT("Cooked entity identities are unchanged"), Cooked->Entities == CookedEntities);
		for (FMassEntityHandle Entity : CookedEntities) { TestTrue(TEXT("Each original cooked entity remains alive"), Mass.IsEntityValid(Entity)); }
		TestTrue(TEXT("Later source entity identities are unchanged"), Later->Entities == LaterEntities);
		TestTrue(TEXT("The later source retains its template identity"), Later->EntityTemplateID == LaterTemplateID);
		TestNotNull(TEXT("The later finalized template remains registered"), TemplateRegistry.FindTemplateFromTemplateID(LaterTemplateID));
		TestNotNull(TEXT("The later base template remains registered"), TemplateRegistry.FindTemplateFromTemplateID(LaterBaseTemplateID));
		for (FMassEntityHandle Entity : LaterEntities)
		{
			if (!TestTrue(TEXT("Each original later entity remains alive"), Mass.IsEntityValid(Entity))) { continue; }
			const FMassRepresentationFragment& Representation = Mass.GetFragmentDataChecked<FMassRepresentationFragment>(Entity);
			TestEqual(TEXT("The later actor template index is stable"), Representation.HighResTemplateActorIndex, LaterRepresentation.HighResTemplateActorIndex);
			TestTrue(TEXT("The later visualization handle is stable"), Representation.StaticMeshDescHandle == LaterRepresentation.StaticMeshDescHandle);
		}
		UInstancedActorsRepresentationSubsystem* Representation = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>();
		TestTrue(TEXT("The retained actor template still resolves to the later class"), Representation->GetTemplateActorClass(LaterRepresentation.HighResTemplateActorIndex) == LaterClass);
		for (int32 Index = 0; Index < LaterComponents.Num(); ++Index)
		{
			UInstancedStaticMeshComponent* Component = LaterComponents[Index].Get();
			if (!TestNotNull(TEXT("The later component still exists"), Component)) { continue; }
			TestTrue(TEXT("The later component remains registered"), Component->IsRegistered());
			TestTrue(TEXT("The later component retains its mesh"), Component->GetStaticMesh() == Mesh);
			TestEqual(TEXT("The later ISM population is unchanged"), Component->GetInstanceCount(), LaterInstanceCounts[Index]);
		}
	};
	CheckSurvivors();

	if (Scenario.StartsWith(TEXT("SharedOwner")))
	{
		TStrongObjectPtr<UInstancedActorsInjectedTestData> GuardData(NewObject<UInstancedActorsInjectedTestData>(Manager));
		FTestConsoleVariable FlagSharedFragment(TEXT("IA.FlagSharedFragmentInsteadOfNullify"));
		FlagSharedFragment.Set(TEXT("1"));
		const bool bForeign = Scenario.Contains(TEXT("Foreign"));
		FSharedStruct Fragment = FSharedStruct::Make<FInstancedActorsDataSharedFragment>();
		Fragment.Get<FInstancedActorsDataSharedFragment>().InstanceData = bForeign ? Later.Get() : GuardData.Get();
		GuardData->SetSharedInstancedActorDataStruct(Fragment);
		{
			int32 OwnershipDiagnostics = 0;
			FScopedEnsureHandler EnsureGuard([&](const FEnsureHandlerArgs& Args)
			{
				if (!FString(Args.Message).Contains(TEXT("shared fragment belongs to"))) { return false; }
				++OwnershipDiagnostics;
				TestTrue(TEXT("The diagnostic identifies the retiring source"), FString(Args.Message).Contains(GuardData->GetPathName()));
				TestTrue(TEXT("The diagnostic identifies the foreign owner"), FString(Args.Message).Contains(Later->GetPathName()));
				return true;
			});
			GuardData->Deinitialize();
			TestEqual(TEXT("Only a live foreign owner produces a diagnostic"), OwnershipDiagnostics, bForeign ? 1 : 0);
		}
		TestEqual(TEXT("Deinitialization still completes"), GuardData->DeinitializeCount, 1);
		const FInstancedActorsDataSharedFragment& Shared = Fragment.Get<FInstancedActorsDataSharedFragment>();
		TestTrue(TEXT("Owner pointer is preserved when flagging"), Shared.InstanceData.Get() == (bForeign ? Later.Get() : GuardData.Get()));
		TestEqual(TEXT("Foreign bookkeeping is not retired"), Shared.bInstancedActorsDataDespawnedEntities, !bForeign);
		CheckSurvivors();
		return !HasAnyErrors();
	}
	if (Scenario.StartsWith(TEXT("ReleasePolicy")))
	{
		const int32 Policy = FCString::Atoi(*Scenario.Right(1));
		const bool bRelease = (Policy & 1) != 0;
		const bool bReleaseVisualization = (Policy & 2) != 0;
		ReleaseTemplates.Set(bRelease ? TEXT("1") : TEXT("0"));
		ReleaseOnVisualization.Set(bReleaseVisualization ? TEXT("1") : TEXT("0"));
		const bool bReceived = Scenario.Contains(TEXT("Received"));
		UInstancedActorsData& Data = bReceived ? static_cast<UInstancedActorsData&>(*Old) : *Cooked;
		const FMassEntityTemplateID FinalizedID = Data.EntityTemplateID;
		const FMassEntityTemplateID BaseID = FMassEntityTemplateIDFactory::MakeFlavor(FinalizedID, 0);
		const TArray<FMassEntityHandle> BeforeEntities = Data.Entities;
		{
			const FMassEntityManager::FScopedProcessing ProcessingScope = Mass.NewProcessingScope();
			Data.DespawnEntities();
			Data.Deinitialize();
			TestEqual(TEXT("Cooked retirement invalidates the cache while processing")
				, TemplateRegistry.FindTemplateFromTemplateID(FinalizedID) == nullptr
				, !bReceived && (bRelease || bReleaseVisualization));
			TestNotNull(TEXT("Cleanup retains the base template while processing"), TemplateRegistry.FindTemplateFromTemplateID(BaseID));
		}
		Mass.FlushCommands();
		const bool bReleaseFinalized = bRelease || bReleaseVisualization;
		TestEqual(TEXT("Finalized template follows release policy"), TemplateRegistry.FindTemplateFromTemplateID(FinalizedID) == nullptr, bReleaseFinalized);
		TestEqual(TEXT("A deterministic base template survives deferred cleanup"), TemplateRegistry.FindTemplateFromTemplateID(BaseID) == nullptr, bReceived && bReleaseFinalized);
		for (FMassEntityHandle Entity : BeforeEntities) { TestFalse(TEXT("Cleanup destroyed every entity"), Mass.IsEntityValid(Entity)); }
		return !HasAnyErrors();
	}

	const FMassEntityTemplateID InitialTemplateID = Old->EntityTemplateID;
	const FMassEntityTemplateID InitialBaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(InitialTemplateID, 0);
	TestNotNull(TEXT("The old finalized template exists before detach"), TemplateRegistry.FindTemplateFromTemplateID(InitialTemplateID));
	TestNotNull(TEXT("The old base template exists before detach"), TemplateRegistry.FindTemplateFromTemplateID(InitialBaseTemplateID));
	TWeakObjectPtr<UInstancedStaticMeshComponent> InitialComponent = Old->GetDefaultVisualizationChecked().ISMComponents[0];
	if (Scenario.StartsWith(TEXT("PendingRemoval")))
	{
		const FInstancedActorsInstanceIndex Index(0);
		Old->RuntimeRemoveInstances(MakeArrayView(&Index, 1));
		TestTrue(TEXT("Removal waits for the removal processor"), Mass.IsEntityValid(InitialEntities[0]));
	}
	const bool bDeferDestruction = Scenario == TEXT("DeferredGC")
		|| Scenario == TEXT("RestartBeforeFlush")
		|| Scenario == TEXT("PendingRemovalWhileProcessing")
		|| Scenario == TEXT("DetachThenEndPlay")
		|| Scenario == TEXT("HeterogeneousSourcesDeferred");
	TUniquePtr<FMassEntityManager::FScopedProcessing> ProcessingScope;
	ON_SCOPE_EXIT
	{
		ProcessingScope.Reset();
		Mass.FlushCommands();
	};
	if (bDeferDestruction)
	{
		ProcessingScope.Reset(new FMassEntityManager::FScopedProcessing(Mass.NewProcessingScope()));
	}
	if (Scenario == TEXT("RestartBeforeFlush"))
	{
		Old->DespawnEntities();
		TestEqual(TEXT("The first despawn notifies once"), Old->DespawnCount, 1);
		Old->Deinitialize();
		ProcessingScope.Reset();
		TestTrue(TEXT("The old entity still awaits the deferred flush"), Mass.IsEntityValid(InitialEntities[0]));
		TestNotNull(TEXT("The old template remains until its entities are destroyed"), TemplateRegistry.FindTemplateFromTemplateID(InitialTemplateID));
		TestNotNull(TEXT("The old base template remains until its entities are destroyed"), TemplateRegistry.FindTemplateFromTemplateID(InitialBaseTemplateID));
		Old->Initialize();
		Old->SpawnEntities();
		TestTrue(TEXT("Restart has its own template identity"), Old->EntityTemplateID != InitialTemplateID);
		const FMassEntityTemplateID RestartedTemplateID = Old->EntityTemplateID;
		const FMassEntityTemplateID RestartedBaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(RestartedTemplateID, 0);
		TestTrue(TEXT("Restart has its own base template identity"), RestartedBaseTemplateID != InitialBaseTemplateID);
		const TArray<FMassEntityHandle> RestartedEntities = Old->Entities;
		Mass.FlushCommands();
		TestNotNull(TEXT("Old cleanup preserves the restarted template"), TemplateRegistry.FindTemplateFromTemplateID(RestartedTemplateID));
		TestNotNull(TEXT("Old cleanup preserves the restarted base template"), TemplateRegistry.FindTemplateFromTemplateID(RestartedBaseTemplateID));
		TestNull(TEXT("The first life's base template is released after flush"), TemplateRegistry.FindTemplateFromTemplateID(InitialBaseTemplateID));
		TestTrue(TEXT("Old cleanup preserves the restarted entity"), Mass.IsEntityValid(RestartedEntities[0]));
		ProcessingScope.Reset(new FMassEntityManager::FScopedProcessing(Mass.NewProcessingScope()));
	}

	AActor* ReplicatedActor = nullptr;
	if (Scenario == TEXT("ReplicatedActorReassigned"))
	{
		ReplicatedActor = World->SpawnActor<AActor>();
		ReplicatedActor->SetRole(ROLE_SimulatedProxy);
		Old->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *ReplicatedActor);
		Later->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *ReplicatedActor);
		// Reassigned actor is still cached on Old until detach clears it, allow the one-time warning if unlatched
		AddExpectedMessage(TEXT("detached from replication while dropping"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	}

	const FMassEntityTemplateID DetachedTemplateID = Old->EntityTemplateID;
	const FMassEntityTemplateID DetachedBaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(DetachedTemplateID, 0);
	const TArray<FMassEntityHandle> DetachedEntities = Old->Entities;
	TArray<TWeakObjectPtr<UInstancedStaticMeshComponent>> DetachedComponents;
	if (const FInstancedActorsVisualizationInfo* Visualization = Old->GetVisualization(0))
	{
		for (UInstancedStaticMeshComponent* Component : Visualization->ISMComponents) { DetachedComponents.Add(Component); }
	}
	if (Scenario == TEXT("RestartBeforeFlush"))
	{
		TestEqual(TEXT("The restarted life has an entity to detach"), DetachedEntities.Num(), 1);
		TestFalse(TEXT("The restarted life has components to detach"), DetachedComponents.IsEmpty());
	}
	auto CheckDetachedLifeResources = [&]()
	{
		for (FMassEntityHandle Entity : DetachedEntities) { TestFalse(TEXT("Each detached life entity is destroyed"), Mass.IsEntityValid(Entity)); }
		for (const auto& Component : DetachedComponents) { TestFalse(TEXT("Each detached life component is unregistered"), Component.IsValid() && Component->IsRegistered()); }
	};
	Manager->OnSubobjectDestroyFromReplication(Old.Get());
	TestEqual(TEXT("Detach deinitializes each life once"), Old->DeinitializeCount, Scenario == TEXT("RestartBeforeFlush") ? 2 : 1);
	TestEqual(TEXT("Detach does not despawn a retired life twice"), Old->DespawnCount, Scenario == TEXT("RestartBeforeFlush") ? 2 : 1);
	Manager->OnSubobjectDestroyFromReplication(Old.Get());
	TestEqual(TEXT("Repeated detach has no additional lifecycle callback"), Old->DeinitializeCount, Scenario == TEXT("RestartBeforeFlush") ? 2 : 1);
	if (!TestTrue(TEXT("Detach retires the old slot without renumbering later sources"), Manager->GetAllInstanceData().Num() == 3 && Manager->GetAllInstanceData()[1] != Old.Get() && Manager->GetAllInstanceData()[2] == Later.Get()))
	{
		return false;
	}
	if (InitialComponent.IsValid()) { TestEqual(TEXT("Retired components cannot route hits into a replacement"), Manager->GetTestComponentSlot(*InitialComponent), INDEX_NONE); }
	if (ReplicatedActor)
	{
		TestFalse(TEXT("Detach never destroys an externally replicated actor"), ReplicatedActor->IsActorBeingDestroyed());
		TestTrue(TEXT("Detach preserves a newer actor association"), World->GetSubsystem<UMassActorSubsystem>()->GetEntityHandleFromActor(ReplicatedActor) == LaterEntities[0]);
	}
	Old->MarkAsGarbage();
	Old.Reset();
	if (bDeferDestruction && Scenario != TEXT("RestartBeforeFlush"))
	{
		CollectGarbage(RF_NoFlags, true);
		TestTrue(TEXT("The command retains old components across GC"), InitialComponent.IsValid() && InitialComponent->IsRegistered());
		TestTrue(TEXT("Old entities wait for Mass mutation permission"), Mass.IsEntityValid(InitialEntities[0]));
		TestNotNull(TEXT("Deferred cleanup retains the base template across GC"), TemplateRegistry.FindTemplateFromTemplateID(InitialBaseTemplateID));
	}
	if (Scenario == TEXT("DetachThenEndPlay"))
	{
		Manager->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		ProcessingScope.Reset();
		Mass.FlushCommands();
		TestFalse(TEXT("Pending detach cleanup survives manager EndPlay"), Mass.IsEntityValid(InitialEntities[0]));
		TestFalse(TEXT("Pending detach components are released after EndPlay"), InitialComponent.IsValid() && InitialComponent->IsRegistered());
		TestNull(TEXT("Pending detach releases the finalized template after EndPlay"), TemplateRegistry.FindTemplateFromTemplateID(DetachedTemplateID));
		TestNull(TEXT("Pending detach releases the base template after EndPlay"), TemplateRegistry.FindTemplateFromTemplateID(DetachedBaseTemplateID));
		CheckDetachedLifeResources();
		return !HasAnyErrors();
	}
	auto Replacement = ReceiveSource(1);
	ProcessingScope.Reset();
	Mass.FlushCommands();
	CheckDetachedLifeResources();
	CheckSurvivors();
	if (bHeterogeneous)
	{
		UInstancedActorsRepresentationSubsystem* Representation = World->GetSubsystem<UInstancedActorsRepresentationSubsystem>();
		const TSubclassOf<AActor> ProbeClass = AInstancedActorsInjectedTestProbeActor::StaticClass();
		const int16 ProbeIndex = Representation->FindOrAddTemplateActor(ProbeClass);
		TestEqual(TEXT("Trait cleanup makes the retired actor template slot reusable"), ProbeIndex, InitialActorTemplateIndex);
		Representation->ReleaseTemplate(ProbeClass);
	}
	Subsystem->Tick(0.0f);
	TestFalse(TEXT("The old entity is destroyed"), Mass.IsEntityValid(InitialEntities[0]));
	TestNull(TEXT("Old template resources are retired"), TemplateRegistry.FindTemplateFromTemplateID(InitialTemplateID));
	TestNull(TEXT("Old base template resources are retired"), TemplateRegistry.FindTemplateFromTemplateID(InitialBaseTemplateID));
	if (DetachedTemplateID.IsValid())
	{
		TestNull(TEXT("The detached life's finalized template is retired"), TemplateRegistry.FindTemplateFromTemplateID(DetachedTemplateID));
		TestNull(TEXT("The detached life's base template is retired"), TemplateRegistry.FindTemplateFromTemplateID(DetachedBaseTemplateID));
	}
	TestFalse(TEXT("Old components are unregistered"), InitialComponent.IsValid() && InitialComponent->IsRegistered());
	TestTrue(TEXT("The replacement occupies the original server slot"), Manager->GetAllInstanceData()[1] == Replacement.Get());
	TestEqual(TEXT("The replacement materializes once"), Replacement->Entities.Num(), 1);
	CheckSurvivors();
	TestFalse(TEXT("Replacement receive work drains"), Manager->HasPendingInjectedInstanceWork());
	if (Scenario == TEXT("RepeatedReplacement"))
	{
		for (int32 Cycle = 0; Cycle < 3; ++Cycle)
		{
			const FMassEntityHandle Entity = Replacement->Entities[0];
			const FMassEntityTemplateID TemplateID = Replacement->EntityTemplateID;
			const FMassEntityTemplateID BaseTemplateID = FMassEntityTemplateIDFactory::MakeFlavor(TemplateID, 0);
			TestNotNull(TEXT("Each replacement owns a registered base template"), TemplateRegistry.FindTemplateFromTemplateID(BaseTemplateID));
			Manager->OnSubobjectDestroyFromReplication(Replacement.Get());
			Replacement->MarkAsGarbage();
			Replacement.Reset();
			CollectGarbage(RF_NoFlags, true);
			TestNull(TEXT("Each retired finalized template is released"), TemplateRegistry.FindTemplateFromTemplateID(TemplateID));
			TestNull(TEXT("Each retired base template is released"), TemplateRegistry.FindTemplateFromTemplateID(BaseTemplateID));
			Replacement = ReceiveSource(1);
			Subsystem->Tick(0.0f);
			TestFalse(TEXT("Each replaced population is destroyed"), Mass.IsEntityValid(Entity));
			TestEqual(TEXT("Each relevance return restores the population"), Replacement->Entities.Num(), 1);
			CheckSurvivors();
		}
	}
	return !HasAnyErrors();
}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
