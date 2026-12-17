// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InstancedActorsInjectedTestFixture.h"
#include "InstancedActorsIteration.h"
#include "InstancedActorsSettingsTypes.h"
#include "Algo/Count.h"
#include "Engine/ActorChannel.h"
#include "Engine/NetConnection.h"
#include "Engine/PackageMapClient.h"
#include "GameFramework/Pawn.h"
#include "HAL/IConsoleManager.h"
#include "MassActorSubsystem.h"
#include "MassCommonFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
#include "Mass/ObserverNotificationTypes.h"
#include "Net/DataBunch.h"
#include "Net/DataReplication.h"
#include "Net/UnrealNetwork.h"
#include "UObject/GarbageCollection.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace UE::InstancedActorsTestSuite::Private
{
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FInstancedActorsInjectedReplicationAttachmentTest, "System.InstancedActors.Injected.Replication.Attachment", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FInstancedActorsInjectedReplicationAttachmentTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Name : { TEXT("LateSource"), TEXT("ReverseSources"), TEXT("SlotGap"), TEXT("BeforeBeginPlay"),
		TEXT("EarlyDeltasAndActor"), TEXT("CookedUnchanged"), TEXT("DuplicateSlot"), TEXT("DuplicateOccupiedSlot"),
		TEXT("InvalidSource"), TEXT("DestroyBeforeProperties"), TEXT("CancelPending"),
		TEXT("EndPlayPending"), TEXT("AttachedGC"), TEXT("SetupConflict") })
	{
		OutBeautifiedNames.Add(Name);
		OutTestCommands.Add(Name);
	}
}

bool FInstancedActorsInjectedReplicationAttachmentTest::RunTest(const FString& Parameters)
{
	FTestConsoleVariable EnableInjection(TEXT("IA.EnableExperimentalInstanceInjection"));
	EnableInjection.Set(TEXT("1"));
	FTestConsoleVariable DeferSpawning(TEXT("IA.DeferSpawnEntities"));
	DeferSpawning.Set(TEXT("1"));

	FInjectedTestWorld TestWorld(*this);
	if (!TestWorld.Create()) { return false; }
	UWorld* World = TestWorld.GetWorld();
	auto* Manager = World->SpawnActor<AInstancedActorsInjectedTestManager>();
	if (!TestNotNull(TEXT("The existing client manager exists"), Manager)) { return false; }
	Manager->SetRole(ROLE_SimulatedProxy);
	UInstancedActorsData* Cooked = nullptr;
	auto AddCooked = [&]
	{
		Cooked = &Manager->GetOrCreateActorInstanceData(AActor::StaticClass(), FInstancedActorsTagSet(), false);
		Cooked->ID = 37;
		Cooked->AddInstance(FTransform(FVector(1, 2, 3)), false);
		Cooked->SetupLoadedInstances();
	};
	if (Parameters != TEXT("SetupConflict")) { AddCooked(); }
	const bool bBeforeSetup = Parameters == TEXT("SetupConflict");
	if (!bBeforeSetup) { Manager->SetupLoadedInstances(); }

	TStrongObjectPtr<UInstancedActorsInjectedTestData> Received(NewObject<UInstancedActorsInjectedTestData>(Manager));
	Manager->OnSubobjectCreatedFromReplication(Received.Get());
	TestTrue(TEXT("Received data is classified as injected and transient before properties"), Received->IsInjectedInstanceData() && Received->HasAnyFlags(RF_Transient));
	if (Parameters == TEXT("DestroyBeforeProperties"))
	{
		Manager->OnSubobjectDestroyFromReplication(Received.Get());
		TestFalse(TEXT("Destruction before source receipt removes replay registration"), Manager->IsReplicatedSubObjectRegistered(Received.Get()));
		TestFalse(TEXT("Destruction before source receipt leaves no pending work"), Manager->HasPendingInjectedInstanceWork());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("EarlyDeltasAndActor"))
	{
		FInstancedActorsDeltaList& Deltas = Received->GetMutableInstanceDeltaList();
		Deltas.SetCurrentLifecyclePhaseIndex(FInstancedActorsInstanceIndex(0), 2);
		int32 Index = 0;
		Deltas.PostReplicatedAdd(MakeArrayView(&Index, 1), 1);
		Deltas.PostReplicatedChange(MakeArrayView(&Index, 1), 1);
		TestEqual(TEXT("Early deltas retain their state without accessing Mass"), Deltas.GetInstanceDeltas().Num(), 1);
		AActor* EarlyActor = World->SpawnActor<AActor>();
		EarlyActor->SetRole(ROLE_SimulatedProxy);
		Received->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *EarlyActor);
		Received->ClearReplicatedActor(FInstancedActorsInstanceIndex(0), *EarlyActor);
		EarlyActor->Destroy();
	}
	const bool bEarly = Parameters == TEXT("BeforeBeginPlay") || bBeforeSetup;
	if (bEarly)
	{
		DeliverInjectedSource(*Received, Parameters == TEXT("SetupConflict") ? 0 : 1, 100);
		TestTrue(TEXT("Receipt retains attachment intent before startup"), Manager->HasPendingInjectedInstanceWork());
		TestEqual(TEXT("Receipt never mutates the manager array inline"), Manager->GetAllInstanceData().Num(), Parameters == TEXT("SetupConflict") ? 0 : 1);
	}
	if (Parameters == TEXT("SetupConflict")) { AddCooked(); }
	if (bBeforeSetup) { Manager->SetupLoadedInstances(); }
	if (!TestWorld.BeginPlay()) { return false; }
	UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(World);
	if (!TestNotNull(TEXT("The subsystem is available"), Subsystem)) { return false; }

	Manager->RequestRegistration();
	Subsystem->Tick(0.0f);
	if (!TestTrue(TEXT("The client manager completes startup"), Manager->HasSpawnedEntities())) { return false; }
	const TArray<FMassEntityHandle> CookedEntities = Cooked->Entities;
	const uint16 CookedCursor = Manager->GetCookedAllocationCursor();
	const int32 InitialPopulationCount = Manager->InitialPopulationCount;

	if (Parameters == TEXT("CookedUnchanged"))
	{
		DeliverInjectedSource(*Cooked, 1, 100);
		TestEqual(TEXT("An injected notification cannot rewrite cooked identity"), Cooked->ID, uint16(37));
		TestNull(TEXT("Cooked data does not acquire an injected source"), Cooked->GetInjectedSourceActorClass().Get());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("SetupConflict"))
	{
		TestEqual(TEXT("Cooked setup wins a conflicting pre-setup slot"), Manager->GetAllInstanceData().Num(), 1);
		TestTrue(TEXT("Cooked entry is never replaced"), Manager->GetAllInstanceData()[0] == Cooked);
		TestFalse(TEXT("Conflicting pending work is discarded rather than polled forever"), Manager->HasPendingInjectedInstanceWork());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("InvalidSource"))
	{
		DeliverInjectedSource(*Received, INDEX_NONE, 100);
		TestFalse(TEXT("An unset slot is rejected"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Received));
		DeliverInjectedSource(*Received, int32(MAX_uint16) + 1, 100);
		TestFalse(TEXT("An unrepresentable slot is rejected"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Received));
		DeliverInjectedSource(*Received, 1, 100, nullptr);
		TestFalse(TEXT("An unresolved source is rejected until notification resolves it"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Received));
		TestFalse(TEXT("Rejected sources leave no pending work"), Manager->HasPendingInjectedInstanceWork());
		TestEqual(TEXT("Rejected sources do not change the manager array"), Manager->GetAllInstanceData().Num(), 1);
		return !HasAnyErrors();
	}

	TStrongObjectPtr<UInstancedActorsInjectedTestData> Later;
	if (Parameters == TEXT("ReverseSources") || Parameters == TEXT("SlotGap"))
	{
		Later.Reset(NewObject<UInstancedActorsInjectedTestData>(Manager));
		Manager->OnSubobjectCreatedFromReplication(Later.Get());
		DeliverInjectedSource(*Later, 2, 101, APawn::StaticClass());
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("A later source keeps its server slot despite a missing predecessor"), Manager->GetAllInstanceData().Num(), 3);
		TestNull(TEXT("The missing source leaves an empty slot"), Manager->GetAllInstanceData()[1].Get());
		TArray<UInstancedActorsData*> VisitedData;
		TestTrue(TEXT("Data iteration completes across a missing source"), Manager->ForEachInstanceData([&](UInstancedActorsData& Data)
		{
			VisitedData.Add(&Data);
			return true;
		}));
		if (TestEqual(TEXT("Data iteration skips the empty slot"), VisitedData.Num(), 2))
		{
			TestTrue(TEXT("Data iteration preserves server slot order"), VisitedData[0] == Cooked && VisitedData[1] == Later.Get());
		}
		if (Parameters == TEXT("SlotGap"))
		{
			TWeakObjectPtr<UInstancedActorsData> WeakLater(Later.Get());
			Later.Reset();
			CollectGarbage(RF_NoFlags, true);
			TestTrue(TEXT("The occupied server slot retains its source across the gap"), WeakLater.IsValid());
		}
	}
	if (!bEarly) { DeliverInjectedSource(*Received, 1, 100); }
	if (Parameters == TEXT("DuplicateSlot"))
	{
		TStrongObjectPtr<UInstancedActorsInjectedTestData> Duplicate(NewObject<UInstancedActorsInjectedTestData>(Manager));
		Manager->OnSubobjectCreatedFromReplication(Duplicate.Get());
		AddExpectedMessage(TEXT("already requested by"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		DeliverInjectedSource(*Duplicate, 1, 101);
		TestFalse(TEXT("A different object cannot claim an occupied server slot"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Duplicate));
	}
	if (Parameters == TEXT("DuplicateOccupiedSlot"))
	{
		Subsystem->Tick(0.0f);
		TStrongObjectPtr<UInstancedActorsInjectedTestData> Duplicate(NewObject<UInstancedActorsInjectedTestData>(Manager));
		Manager->OnSubobjectCreatedFromReplication(Duplicate.Get());
		AddExpectedMessage(TEXT("already occupied by"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
		DeliverInjectedSource(*Duplicate, 1, 101, APawn::StaticClass());
		TestFalse(TEXT("A different object cannot steal a materialized server slot"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Duplicate));
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("Only the first object occupies slot 1"), Manager->GetAllInstanceData().Num(), 2);
		TestTrue(TEXT("Original requester owns slot 1"), Manager->GetAllInstanceData()[1] == Received.Get());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("CancelPending"))
	{
		// Drop strong pointer first to verify pending receive map retains the source across GC until destroyed
		TWeakObjectPtr<UInstancedActorsData> WeakReceived(Received.Get());
		Received.Reset();
		CollectGarbage(RF_NoFlags, true);
		TestTrue(TEXT("Pending receive map retains the source across GC"), WeakReceived.IsValid());
		Manager->OnSubobjectDestroyFromReplication(WeakReceived.Get());
		CollectGarbage(RF_NoFlags, true);
		TestFalse(TEXT("Replicated destruction releases pending ownership"), WeakReceived.IsValid());
		Subsystem->Tick(0.0f);
		TestFalse(TEXT("Canceled sources leave no pending work"), Manager->HasPendingInjectedInstanceWork());
		TestEqual(TEXT("Canceled source is never published"), Manager->GetAllInstanceData().Num(), 1);
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("EndPlayPending"))
	{
		Manager->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		TestFalse(TEXT("Stopped managers reject new receive requests"), Manager->RequestMaterializeReplicatedInjectedInstanceData(*Received));
		Subsystem->Tick(0.0f);
		TestTrue(TEXT("Same-object restart retains accepted intent"), Manager->HasPendingInjectedInstanceWork());
		RestartManager(*Manager);
	}
	Subsystem->Tick(0.0f);
	const int32 ExpectedSlots = (Parameters == TEXT("ReverseSources") || Parameters == TEXT("SlotGap")) ? 3 : 2;
	if (!TestEqual(TEXT("Sources occupy exactly their server slots"), Manager->GetAllInstanceData().Num(), ExpectedSlots)) { return false; }
	TestTrue(TEXT("The received object itself is published"), Manager->GetAllInstanceData()[1] == Received.Get());
	TestEqual(TEXT("Persistent identity is not the array slot"), Received->GetInstanceDataID(), uint16(100));
	TestFalse(TEXT("Successful attachment consumes pending work"), Manager->HasPendingInjectedInstanceWork());
	TestEqual(TEXT("Attachment does not allocate cooked identity"), Manager->GetCookedAllocationCursor(), CookedCursor);
	if (Parameters != TEXT("EndPlayPending"))
	{
		TestTrue(TEXT("Cooked entity mappings remain unchanged"), Cooked->Entities == CookedEntities);
		TestEqual(TEXT("Attachment does not rerun whole-manager completion"), Manager->InitialPopulationCount, InitialPopulationCount);
	}
	DeliverInjectedSource(*Received, 1, 100);
	Subsystem->Tick(0.0f);
	TestEqual(TEXT("Repeated receipt cannot duplicate attachment"), Manager->GetAllInstanceData().Num(), ExpectedSlots);
	if (Parameters == TEXT("AttachedGC"))
	{
		TWeakObjectPtr<UInstancedActorsData> WeakReceived(Received.Get());
		Received.Reset();
		CollectGarbage(RF_NoFlags, true);
		TestTrue(TEXT("Published manager ownership retains the source"), WeakReceived.IsValid());
		TestTrue(TEXT("The retained object remains at its server slot"), Manager->GetAllInstanceData()[1] == WeakReceived.Get());
	}
	return !HasAnyErrors();
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FInstancedActorsInjectedReplicationMaterializationTest, "System.InstancedActors.Injected.Replication.Materialization", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FInstancedActorsInjectedReplicationMaterializationTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Name : { TEXT("NativeAdd"), TEXT("Growth"), TEXT("ReverseChunks"), TEXT("RecordGap"),
		TEXT("BeforeBootstrap"), TEXT("BeforeBeginPlay"), TEXT("EarlyDestroyed"), TEXT("AllDestroyed"),
		TEXT("FutureDestroyed"), TEXT("FutureRollback"), TEXT("EarlyActor"), TEXT("FutureActor"),
		TEXT("DeltaEndPlayFutureActor"), TEXT("ActorReplacement"), TEXT("ActorCanceled"), TEXT("DestroyedActor"),
		TEXT("LiveActorDespawnRespawnRelink"), TEXT("WholeChunkRemovalPrunesCachedActor"),
		TEXT("InitializeEndPlay"), TEXT("InitializeCancel"), TEXT("ObserverEndPlay"), TEXT("ReceiptDuringObserver"),
		TEXT("RemovalDuringReconciliation"), TEXT("RemovalDuringInitialization"), TEXT("Restart"), TEXT("StoppedReceipt"),
		TEXT("DestroyedRestart"), TEXT("AuthorityDestroyPending"), TEXT("AuthorityDestroyPendingSuffix"),
		TEXT("AuthorityDestroyAllPending"), TEXT("AuthorityDestroyPendingRestart"), TEXT("InvalidChunkImport") })
	{
		OutBeautifiedNames.Add(Name);
		OutTestCommands.Add(Name);
	}
}

bool FInstancedActorsInjectedReplicationMaterializationTest::RunTest(const FString& Parameters)
{
	FTestConsoleVariable DeferSpawning(TEXT("IA.DeferSpawnEntities"));
	DeferSpawning.Set(TEXT("1"));
	const bool bDeferredRemoval = Parameters == TEXT("LiveActorDespawnRespawnRelink");
	FTestConsoleVariable DeferRemoval(TEXT("IA.DeferRuntimeRemoveInstancesEntityDestruction"));
	DeferRemoval.Set(bDeferredRemoval ? TEXT("1") : TEXT("0"));
	FTestConsoleVariable EnableAdds(TEXT("IA.EnableExperimentalInstanceInjection"));
	EnableAdds.Set(TEXT("1"));

	FInjectedTestWorld AuthorityWorld(*this);
	FInjectedTestWorld ClientWorld(*this);
	if (!AuthorityWorld.Create() || !ClientWorld.Create()) { return false; }
	auto* Server = AuthorityWorld.GetWorld()->SpawnActor<AInstancedActorsInjectedTestManager>();
	auto* Client = ClientWorld.GetWorld()->SpawnActor<AInstancedActorsInjectedTestManager>();
	Client->SetRole(ROLE_SimulatedProxy);
	const FTransform ManagerTransform(FRotator(0, 35, 0), FVector(1000, -2000, 3000), FVector(2));
	for (auto* Manager : { Server, Client })
	{
		Manager->SetActorTransform(ManagerTransform);
		UInstancedActorsData& Cooked = Manager->GetOrCreateActorInstanceData(AActor::StaticClass(), FInstancedActorsTagSet(), false);
		Cooked.ID = 37;
		Cooked.AddInstance(FTransform(FVector(1, 2, 3)), false);
		Cooked.SetupLoadedInstances();
		Manager->SetupLoadedInstances();
	}
	if (!AuthorityWorld.BeginPlay()) { return false; }
	const bool bAuthorityDestroy = Parameters.StartsWith(TEXT("AuthorityDestroy"));
	if (bAuthorityDestroy)
	{
		Server->RequestRegistration();
		UInstancedActorsSubsystem::Get(AuthorityWorld.GetWorld())->Tick(0.0f);
	}
	TArray<FTransform> Expected;
	auto Append = [&]
	{
		const int32 Index = Expected.Num();
		FTransform Local(FRotator(12.5, Index % 360, -4.25), FVector(Index * 10.125, -20.25, 30.875), FVector(1.25, 2.5, 0.75));
		if (TestTrue(TEXT("Authority public API accepts a native source absent from cooked data"), Server->InjectActorInstance(AInstancedActorsInjectedTestSourceActor::StaticClass(), Local, false).IsValid())) { Expected.Add(Local); }
	};
	const int32 InitialCount = (Parameters == TEXT("ReverseChunks") || Parameters == TEXT("RecordGap")) ? 130 : Parameters == TEXT("NativeAdd") ? 1 : 4;
	for (int32 Index = 0; Index < InitialCount; ++Index) { Append(); }
	UInstancedActorsData* Source = Server->GetAllInstanceData().Last();
	TestTrue(TEXT("Authority publishes one separate injected IAD"), Source->IsInjectedInstanceData() && Server->GetAllInstanceData().Num() == 2);
	TestEqual(TEXT("Injected source has its own identity"), Source->GetInstanceDataID(), uint16(38));
	TestTrue(TEXT("Repeated authority adds reuse the same source"), Source->GetInjectedLocalTransforms().Num() == InitialCount);
	if (Parameters == TEXT("NativeAdd"))
	{
		UInstancedActorsData* Other = Server->GetOrCreateInjectedInstanceData(AInstancedActorsInjectedTestReplacementActor::StaticClass(), FInstancedActorsTagSet());
		if (!TestNotNull(TEXT("Authority can publish a different requested source"), Other)) { return false; }
		TestTrue(TEXT("Authority publication guarantees distinct source identities and slots"), Other->GetInstanceDataID() != Source->GetInstanceDataID() && Other->GetInjectedSource().InstanceDataSlot != Source->GetInjectedSource().InstanceDataSlot);
	}

	TStrongObjectPtr<UInstancedActorsInjectedTestData> Received(NewObject<UInstancedActorsInjectedTestData>(Client));
	Client->OnSubobjectCreatedFromReplication(Received.Get());
	auto DeliverSource = [&] { CopyAndDeliverInjectedSource(*Received, *Source); };
	auto DeliverRecords = [&] { CopyAndDeliverInjectedTransforms(*Received, *Source); };

	if (bAuthorityDestroy)
	{
		const bool bPendingSuffix = Parameters.Contains(TEXT("Suffix"));
		const bool bRestart = Parameters.EndsWith(TEXT("Restart"));
		const bool bAllDestroyed = Parameters == TEXT("AuthorityDestroyAllPending");
		if (!ClientWorld.BeginPlay()) { return false; }
		Client->RequestRegistration();
		UInstancedActorsSubsystem* ServerSubsystem = UInstancedActorsSubsystem::Get(AuthorityWorld.GetWorld());
		UInstancedActorsSubsystem* ClientSubsystem = UInstancedActorsSubsystem::Get(ClientWorld.GetWorld());
		ClientSubsystem->Tick(0.0f);
		const TArray<FMassEntityHandle> ServerCooked = Server->GetAllInstanceData()[0]->Entities;
		const TArray<FMassEntityHandle> ClientCooked = Client->GetAllInstanceData()[0]->Entities;
		TStrongObjectPtr<UInstancedActorsInjectedTestObserver> ServerObserver(NewObject<UInstancedActorsInjectedTestObserver>(AuthorityWorld.GetWorld()));
		TStrongObjectPtr<UInstancedActorsInjectedTestObserver> ClientObserver(NewObject<UInstancedActorsInjectedTestObserver>(ClientWorld.GetWorld()));
		ON_SCOPE_EXIT { ServerObserver->Observe = nullptr; ClientObserver->Observe = nullptr; };
		int32 ServerObserved = 0;
		int32 ClientObserved = 0;
		auto Observe = [&](FMassExecutionContext& Context, UInstancedActorsData& Data, int32& Count)
		{
			for (int32 Index = 0; Index < Context.GetNumEntities(); ++Index)
			{
				const FInstancedActorsFragment& Fragment = Context.GetFragmentView<FInstancedActorsFragment>()[Index];
				if (Fragment.InstanceData != &Data) { continue; }
				++Count;
				TestTrue(TEXT("Creation observers never see destroyed injected slots"), !bAllDestroyed && Fragment.InstanceIndex.GetIndex() != 1);
			}
		};
		ServerObserver->Observe = [&](FMassExecutionContext& Context) { Observe(Context, *Source, ServerObserved); };
		ClientObserver->Observe = [&](FMassExecutionContext& Context) { Observe(Context, *Received, ClientObserved); };
		Server->GetMassEntityManagerChecked().GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Add, ServerObserver.Get());
		Client->GetMassEntityManagerChecked().GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Add, ClientObserver.Get());
		if (bPendingSuffix)
		{
			TestTrue(TEXT("The server can materialize a prefix before destruction"), Server->TryInitializeInjectedInstanceData(*Source));
			TestTrue(TEXT("Only the first slot has spawned"), Server->TrySpawnPendingInjectedInstances(*Source, 1));
		}
		Source->DestroyInstance(FInstancedActorsInstanceIndex(InitialCount));
		Source->DestroyInstance(FInstancedActorsInstanceIndex());
		TestTrue(TEXT("Invalid authority indices add no deltas"), Source->GetInstanceDeltaList().GetInstanceDeltas().IsEmpty());
		for (int32 Index = 0; Index < InitialCount; ++Index)
		{
			if (bAllDestroyed || Index == 1) { Source->DestroyInstance(FInstancedActorsInstanceIndex(Index)); }
		}
		TestEqual(TEXT("Destroying pending records does not consume their slots"), Source->NumInstances, uint16(bPendingSuffix ? 1 : 0));
		if (bRestart)
		{
			Server->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
			TestEqual(TEXT("Level removal creates no destruction history"), Source->GetInstanceDeltaList().GetNumDestroyedInstanceDeltas(), uint16(0));
			RestartManager(*Server);
		}
		DeliverSource();
		TestTrue(TEXT("Injected removal retains no destruction deltas"), Source->GetInstanceDeltaList().GetInstanceDeltas().IsEmpty());
		DeliverRecords();
		ServerSubsystem->Tick(0.0f);
		ClientSubsystem->Tick(0.0f);
		const int32 LiveCount = bAllDestroyed ? 0 : InitialCount - 1;
		TestEqual(TEXT("Authority observers never see removed records restored"), ServerObserved, LiveCount + (bPendingSuffix && bRestart ? 1 : 0));
		TestEqual(TEXT("Client observers only see live records"), ClientObserved, LiveCount);
		for (UInstancedActorsData* Data : { Source, static_cast<UInstancedActorsData*>(Received.Get()) })
		{
			const int32 ExpectedSlots = Data == Source || !bAllDestroyed ? InitialCount : 0;
			TestEqual(TEXT("Only authority needs trailing lifetime slots"), Data->NumInstances, uint16(ExpectedSlots));
			if (!TestEqual(TEXT("Mappings cover the locally known slot range"), Data->Entities.Num(), ExpectedSlots)) { return false; }
			TestEqual(TEXT("Local storage retains its stable slot range"), Data->GetInjectedLocalTransforms().Num(), ExpectedSlots);
			for (int32 Index = 0; Index < ExpectedSlots; ++Index)
			{
				const FMassEntityHandle Entity = Data->Entities[Index];
				if (bAllDestroyed || Index == 1) { TestFalse(TEXT("Destroyed slots have no entity on either peer"), Entity.IsValid()); continue; }
				FMassEntityManager& Mass = Data->GetManagerChecked().GetMassEntityManagerChecked();
				if (!TestTrue(TEXT("Surviving slots have real Mass entities"), Mass.IsEntityValid(Entity))) { continue; }
				TestTrue(TEXT("Surviving transforms are unchanged"), Mass.GetFragmentDataChecked<FTransformFragment>(Entity).GetTransform().Equals(Expected[Index] * ManagerTransform));
				const FInstancedActorsFragment& Fragment = Mass.GetFragmentDataChecked<FInstancedActorsFragment>(Entity);
				TestTrue(TEXT("Surviving entities retain source and absolute index"), Fragment.InstanceData == Data && Fragment.InstanceIndex.GetIndex() == Index);
			}
		}
		const TArray<FMassEntityHandle> ServerEntities = Source->Entities;
		const TArray<FMassEntityHandle> ClientEntities = Received->Entities;
		DeliverSource(); DeliverRecords();
		ServerSubsystem->Tick(0.0f); ClientSubsystem->Tick(0.0f);
		TestTrue(TEXT("Repeated delivery neither resurrects nor duplicates instances"), Source->Entities == ServerEntities && Received->Entities == ClientEntities);
		TestFalse(TEXT("Authority consumes the request including destroyed slots"), Server->HasPendingInjectedInstanceWork());
		TestFalse(TEXT("Client consumes the request including destroyed slots"), Client->HasPendingInjectedInstanceWork());
		if (!bRestart) { TestTrue(TEXT("Authority cooked mappings are unchanged"), Server->GetAllInstanceData()[0]->Entities == ServerCooked); }
		TestTrue(TEXT("Client cooked mappings are unchanged"), Client->GetAllInstanceData()[0]->Entities == ClientCooked);
		return !HasAnyErrors();
	}

	const bool bEarlyReceipt = Parameters == TEXT("BeforeBeginPlay") || Parameters == TEXT("BeforeBootstrap");
	if (!bEarlyReceipt)
	{
		if (!ClientWorld.BeginPlay()) { return false; }
		Client->RequestRegistration();
		UInstancedActorsSubsystem::Get(ClientWorld.GetWorld())->Tick(0.0f);
		TestTrue(TEXT("The existing client manager is fully started before the new source arrives"), Client->HasSpawnedEntities());
	}
	const TArray<FMassEntityHandle> CookedEntities = Client->GetAllInstanceData()[0]->Entities;

	if (Parameters == TEXT("InvalidChunkImport"))
	{
		// Verify all validation branches in UInstancedActorsData::ImportReplicatedInjectedTransforms and clean recovery
		UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(ClientWorld.GetWorld());
		DeliverSource();
		constexpr int32 ChunkSize = FInstancedActorsInjectedTransformList::MaxTransformsPerChunk;
		constexpr int32 MaxInstances = int32(FInstancedActorsInstanceIndex::INSTANCED_INDEX_MAX) + 1;
		auto CheckCorruptedSnapshot = [&](const TCHAR* CaseName, TFunctionRef<void(TArray<FInstancedActorsInjectedTransformChunk>&)> BuildChunks, const TCHAR* ExpectedWarning)
		{
			TArray<FInstancedActorsInjectedTransformChunk>& Chunks = GetMutableReplicatedInjectedTransformChunks(*Received);
			Chunks.Reset();
			BuildChunks(Chunks);
			int32 EnsuresCaught = 0;
			AddExpectedMessage(ExpectedWarning, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			{
				FScopedEnsureHandler EnsureGuard([&EnsuresCaught](const FEnsureHandlerArgs&) { ++EnsuresCaught; return true; });
				NotifyReplicatedInjectedTransforms(*Received);
				// Second tick on the same bad snapshot must not re-log (one-time warning per snapshot)
				Subsystem->Tick(0.0f);
				Subsystem->Tick(0.0f);
			}
			TestGreaterThan(*FString::Printf(TEXT("%s triggered its ensure guard"), CaseName), EnsuresCaught, 0);
			TestTrue(FString::Printf(TEXT("%s did not partially import"), CaseName), Received->GetInjectedLocalTransforms().IsEmpty() && Received->Entities.IsEmpty());
			TestTrue(FString::Printf(TEXT("%s retained pending work for recovery"), CaseName), Client->HasPendingInjectedInstanceWork());
		};

		CheckCorruptedSnapshot(TEXT("InvalidFirstIndex"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			FInstancedActorsInjectedTransformChunk& Bad = Chunks.Emplace_GetRef();
			Bad.FirstInstanceIndex = FInstancedActorsInstanceIndex(); // INDEX_NONE -> 65535 == MaxInstances
			Bad.LiveMask = 1;
			Bad.LocalTransforms.Emplace(FTransform::Identity);
		}, TEXT("invalid chunk range, live mask or transform count"));

		CheckCorruptedSnapshot(TEXT("UnalignedFirstIndex"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			FInstancedActorsInjectedTransformChunk& Bad = Chunks.Emplace_GetRef(FInstancedActorsInstanceIndex(3));
			Bad.LiveMask = 1;
			Bad.LocalTransforms.Emplace(FTransform::Identity);
		}, TEXT("invalid chunk range, live mask or transform count"));

		CheckCorruptedSnapshot(TEXT("ZeroLiveMask"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			FInstancedActorsInjectedTransformChunk& Bad = Chunks.Emplace_GetRef(FInstancedActorsInstanceIndex(0));
			Bad.LiveMask = 0;
		}, TEXT("invalid chunk range, live mask or transform count"));

		CheckCorruptedSnapshot(TEXT("MaskCountMismatch"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			FInstancedActorsInjectedTransformChunk& Bad = Chunks.Emplace_GetRef(FInstancedActorsInstanceIndex(0));
			Bad.LiveMask = 0x3;
			Bad.LocalTransforms.Emplace(FTransform::Identity);
		}, TEXT("invalid chunk range, live mask or transform count"));

		CheckCorruptedSnapshot(TEXT("EndExceedsMaxInstances"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			// Last chunk starts at 65504; bit 31 addresses index 65535 (the invalid sentinel), so End == 65536 > MaxInstances (65535)
			const int32 LastAligned = (MaxInstances / ChunkSize) * ChunkSize;
			FInstancedActorsInjectedTransformChunk& Bad = Chunks.Emplace_GetRef(FInstancedActorsInstanceIndex(LastAligned));
			Bad.LiveMask = uint32(1) << (ChunkSize - 1);
			Bad.LocalTransforms.Emplace(FTransform::Identity);
		}, TEXT("live mask exceeds the chunk range or instance index limit"));

		CheckCorruptedSnapshot(TEXT("DuplicateChunkRange"), [](TArray<FInstancedActorsInjectedTransformChunk>& Chunks)
		{
			for (int32 Copy = 0; Copy < 2; ++Copy)
			{
				FInstancedActorsInjectedTransformChunk& Chunk = Chunks.Emplace_GetRef(FInstancedActorsInstanceIndex(0));
				Chunk.LiveMask = 1;
				Chunk.LocalTransforms.Emplace(FTransform::Identity);
			}
		}, TEXT("duplicate chunk range"));

		// Delivering a corrected snapshot must recover and materialize cleanly
		DeliverRecords();
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("A corrected snapshot materializes normally after invalid snapshots"), Received->Entities.Num(), InitialCount);
		TestFalse(TEXT("Corrected import consumes pending work"), Client->HasPendingInjectedInstanceWork());
		return !HasAnyErrors();
	}

	if (Parameters == TEXT("LiveActorDespawnRespawnRelink"))
	{
		UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(ClientWorld.GetWorld());
		FMassEntityManager& EntityManager = Client->GetMassEntityManagerChecked();
		UMassActorSubsystem* ActorSubsystem = ClientWorld.GetWorld()->GetSubsystem<UMassActorSubsystem>();
		DeliverSource();
		DeliverRecords();
		Subsystem->Tick(0.0f);
		if (!TestEqual(TEXT("Client materialized all records"), Received->Entities.Num(), InitialCount)) { return false; }

		AActor* LiveActor = ClientWorld.GetWorld()->SpawnActor<AActor>();
		AActor* RemovedActor = ClientWorld.GetWorld()->SpawnActor<AActor>();
		if (!TestNotNull(TEXT("Live actor exists"), LiveActor) || !TestNotNull(TEXT("Removed actor exists"), RemovedActor)) { return false; }
		LiveActor->SetRole(ROLE_SimulatedProxy);
		RemovedActor->SetRole(ROLE_SimulatedProxy);
		Received->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *LiveActor);
		Received->SetReplicatedActor(FInstancedActorsInstanceIndex(1), *RemovedActor);
		TestTrue(TEXT("Live actor linked before despawn"), ActorSubsystem->GetEntityHandleFromActor(LiveActor) == Received->Entities[0]);
		TestTrue(TEXT("Second actor linked before queued removal"), ActorSubsystem->GetEntityHandleFromActor(RemovedActor) == Received->Entities[1]);

		// Queue removal for slot 1 (deferred destruction leaves its entity pending in EntitiesPendingDestruction)
		const FInstancedActorsInstanceIndex RemovedIdx(1);
		Received->RuntimeRemoveInstances(MakeArrayView(&RemovedIdx, 1));
		TestFalse(TEXT("Slot 1 mapping cleared immediately"), Received->Entities[1].IsSet());

		// Despawn & deinitialize without EndPlay tearing down the actors: slot 0 must re-cache, queued-removal slot 1 must unlink without re-caching
		Received->DespawnEntities();
		TestFalse(TEXT("Despawn unlinks live actor from UMassActorSubsystem"), ActorSubsystem->GetEntityHandleFromActor(LiveActor).IsValid());
		TestFalse(TEXT("Despawn unlinks queued-removal actor from UMassActorSubsystem"), ActorSubsystem->GetEntityHandleFromActor(RemovedActor).IsValid());
		Received->Deinitialize();

		// Respawn without firing OnRep_InstanceHandle again: slot 0 must relink automatically, slot 1 stays unlinked
		Received->Initialize();
		Received->SpawnEntities();
		TestTrue(TEXT("Respawn relinks the live replicated actor automatically"), ActorSubsystem->GetEntityHandleFromActor(LiveActor) == Received->Entities[0]);
		TestTrue(TEXT("Respawn restores the actor fragment for slot 0"), EntityManager.GetFragmentDataChecked<FMassActorFragment>(Received->Entities[0]).Get() == LiveActor);
		TestFalse(TEXT("Queued-removal actor is not re-cached or relinked after respawn"), ActorSubsystem->GetEntityHandleFromActor(RemovedActor).IsValid());
		return !HasAnyErrors();
	}

	if (Parameters == TEXT("WholeChunkRemovalPrunesCachedActor"))
	{
		UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(ClientWorld.GetWorld());
		DeliverSource();
		DeliverRecords();
		AActor* CachedActor = ClientWorld.GetWorld()->SpawnActor<AActor>();
		if (!TestNotNull(TEXT("Cached actor exists"), CachedActor)) { return false; }
		CachedActor->SetRole(ROLE_SimulatedProxy);
		// Cache actor for slot 0 before first spawn, then remove the entire chunk on authority and deliver empty chunk list
		Received->SetReplicatedActor(FInstancedActorsInstanceIndex(0), *CachedActor);
		Source->RuntimeRemoveAllInstances();
		DeliverRecords();
		Subsystem->Tick(0.0f);
		TestTrue(TEXT("All-removed snapshot spawns no entities"), Received->Entities.IsEmpty());
		// Now add a new instance at slot 4; stale cached actor for removed slot 0 must never link or warn on later detach
		Append();
		DeliverRecords();
		Subsystem->Tick(0.0f);
		TestFalse(TEXT("Pruned cached actor is not linked to any entity"), ClientWorld.GetWorld()->GetSubsystem<UMassActorSubsystem>()->GetEntityHandleFromActor(CachedActor).IsValid());
		return !HasAnyErrors();
	}

	if (Parameters == TEXT("BeforeBootstrap")) { DeliverRecords(); }
	DeliverSource();
	if (Parameters != TEXT("ReverseChunks") && Parameters != TEXT("RecordGap")) { DeliverRecords(); }
	TestTrue(TEXT("Receipt never creates Mass entities synchronously"), Received->Entities.IsEmpty());
	if (bEarlyReceipt && !ClientWorld.BeginPlay()) { return false; }
	UInstancedActorsSubsystem* Subsystem = UInstancedActorsSubsystem::Get(ClientWorld.GetWorld());
	if (!TestNotNull(TEXT("Client subsystem exists"), Subsystem)) { return false; }
	Client->RequestRegistration();

	FMassEntityManager& EntityManager = Client->GetMassEntityManagerChecked();
	TStrongObjectPtr<UInstancedActorsInjectedTestObserver> Observer(NewObject<UInstancedActorsInjectedTestObserver>(ClientWorld.GetWorld()));
	ON_SCOPE_EXIT { Observer->Observe = nullptr; Received->InitializeCallback = nullptr; Received->ApplyDeltaCallback = nullptr; };
	int32 ObservedCount = 0;
	Observer->Observe = [&](FMassExecutionContext& Context)
	{
		for (int32 Index = 0; Index < Context.GetNumEntities(); ++Index)
		{
			const FMassEntityHandle Entity = Context.GetEntity(Index);
			const FInstancedActorsFragment& Fragment = EntityManager.GetFragmentDataChecked<FInstancedActorsFragment>(Entity);
			if (Fragment.InstanceData != Received.Get()) { continue; }
			++ObservedCount;
			TestTrue(TEXT("Mappings exist before creation observers"), Received->Entities[Fragment.InstanceIndex.GetIndex()] == Entity);
			if (Parameters == TEXT("EarlyDestroyed") || Parameters == TEXT("DestroyedActor") || Parameters == TEXT("DestroyedRestart"))
			{
				TestTrue(TEXT("Early destroyed record is never exposed to creation observers"), Fragment.InstanceIndex.GetIndex() != 1);
			}
		}
		if (ObservedCount && Parameters == TEXT("ReceiptDuringObserver") && Expected.Num() == InitialCount) { Append(); DeliverRecords(); }
		if (ObservedCount && Parameters == TEXT("ObserverEndPlay")) { Client->RouteEndPlay(EEndPlayReason::RemovedFromWorld); }
	};
	EntityManager.GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Add, Observer.Get());
	auto Destroyed = [&](int32 Index)
	{
		Source->DestroyInstance(FInstancedActorsInstanceIndex(Index));
		DeliverRecords();
	};
	const bool bEarlyDestroyed = Parameters == TEXT("EarlyDestroyed") || Parameters == TEXT("DestroyedActor") || Parameters == TEXT("DestroyedRestart");
	if (bEarlyDestroyed) { Destroyed(1); }
	if (Parameters == TEXT("AllDestroyed")) { for (int32 Index = 0; Index < InitialCount; ++Index) { Destroyed(Index); } }
	const bool bDeltaEndPlay = Parameters == TEXT("DeltaEndPlayFutureActor");
	const bool bFutureActor = Parameters == TEXT("FutureActor") || bDeltaEndPlay;
	AActor* Actor = nullptr;
	const bool bActorCase = Parameters == TEXT("EarlyActor") || bFutureActor || Parameters == TEXT("ActorReplacement") || Parameters == TEXT("ActorCanceled") || Parameters == TEXT("DestroyedActor");
	if (bActorCase)
	{
		Actor = ClientWorld.GetWorld()->SpawnActor<AActor>();
		Actor->SetRole(ROLE_SimulatedProxy);
		const int32 ActorIndex = bFutureActor ? InitialCount : 1;
		Received->SetReplicatedActor(FInstancedActorsInstanceIndex(ActorIndex), *Actor);
		if (Parameters == TEXT("ActorReplacement"))
		{
			AActor* Previous = Actor;
			Actor = ClientWorld.GetWorld()->SpawnActor<AActor>();
			Actor->SetRole(ROLE_SimulatedProxy);
			Received->SetReplicatedActor(FInstancedActorsInstanceIndex(1), *Actor);
			Received->ClearReplicatedActor(FInstancedActorsInstanceIndex(1), *Previous);
		}
		if (Parameters == TEXT("ActorCanceled")) { Received->ClearReplicatedActor(FInstancedActorsInstanceIndex(1), *Actor); }
	}
	int32 AppliedDeltaCount = 0;
	if (bDeltaEndPlay)
	{
		Received->GetMutableInstanceDeltaList().SetCurrentLifecyclePhaseIndex(FInstancedActorsInstanceIndex(0), 1);
		Received->ApplyDeltaCallback = [&]
		{
			if (++AppliedDeltaCount == 1) { Client->RouteEndPlay(EEndPlayReason::RemovedFromWorld); }
		};
	}
	if (Parameters == TEXT("RemovalDuringInitialization"))
	{
		TSharedRef<int32> InitializeCallbacks = MakeShared<int32>(0);
		Received->InitializeCallback = [InitializeCallbacks, Destroyed] { ++*InitializeCallbacks; Destroyed(1); };
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("Initialization callback delivered the newer removal"), *InitializeCallbacks, 1);
		TestEqual(TEXT("No creation callbacks run against stale imported state"), ObservedCount, 0);
		TestTrue(TEXT("The newer receive remains queued"), Client->HasPendingInjectedInstanceWork());
		Received->InitializeCallback = nullptr;
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("Only survivors are exposed to creation observers"), ObservedCount, InitialCount - 1);
		if (!TestEqual(TEXT("The surviving range is materialized"), Received->Entities.Num(), InitialCount)) { return false; }
		TestFalse(TEXT("The removed instance never materializes"), Received->Entities[1].IsSet());
		TestFalse(TEXT("Reconciliation consumes the queued update"), Client->HasPendingInjectedInstanceWork());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("RemovalDuringReconciliation"))
	{
		Subsystem->Tick(0.0f);
		if (!TestEqual(TEXT("The original population materializes"), ObservedCount, InitialCount)) { return false; }
		TStrongObjectPtr<UInstancedActorsInjectedTestObserver> RemovalObserver(NewObject<UInstancedActorsInjectedTestObserver>(ClientWorld.GetWorld()));
		ON_SCOPE_EXIT { RemovalObserver->Observe = nullptr; };
		int32 RemovalCallbacks = 0;
		RemovalObserver->Observe = [&](FMassExecutionContext& Context)
		{
			for (const FInstancedActorsFragment& Fragment : Context.GetFragmentView<FInstancedActorsFragment>())
			{
				if (Fragment.InstanceData == Received.Get() && Fragment.InstanceIndex.GetIndex() == 0)
				{
					++RemovalCallbacks;
					Destroyed(InitialCount);
				}
			}
		};
		EntityManager.GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, RemovalObserver.Get());
		Append();
		Destroyed(0);
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("Removal callback delivered the newer removal"), RemovalCallbacks, 1);
		TestEqual(TEXT("The stale addition triggers no creation callbacks"), ObservedCount, InitialCount);
		TestTrue(TEXT("The newer receive remains queued"), Client->HasPendingInjectedInstanceWork());
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("The canceled addition never triggers creation callbacks"), ObservedCount, InitialCount);
		if (!TestEqual(TEXT("Imported slots keep their identities"), Received->Entities.Num(), InitialCount + 1)) { return false; }
		TestFalse(TEXT("The canceled addition has no entity"), Received->Entities[InitialCount].IsSet());
		TestEqual(TEXT("Only original survivors remain"), int32(Received->NumValidInstances), InitialCount - 1);
		TestFalse(TEXT("Reconciliation consumes the queued update"), Client->HasPendingInjectedInstanceWork());
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("InitializeEndPlay")) { Received->InitializeCallback = [&] { Client->RouteEndPlay(EEndPlayReason::RemovedFromWorld); }; }
	if (Parameters == TEXT("InitializeCancel")) { Received->InitializeCallback = [&] { Client->OnSubobjectDestroyFromReplication(Received.Get()); }; }
	if (Parameters == TEXT("ReverseChunks") || Parameters == TEXT("RecordGap"))
	{
		GetMutableReplicatedInjectedTransformChunks(*Received) = { GetMutableReplicatedInjectedTransformChunks(*Source).Last() };
		NotifyReplicatedInjectedTransforms(*Received);
		Subsystem->Tick(0.0f);
		TestEqual(TEXT("A later range materializes without waiting for earlier ranges"), Received->Entities.Num(), InitialCount);
		const int32 FirstReceived = GetMutableReplicatedInjectedTransformChunks(*Source).Last().FirstInstanceIndex.GetIndex();
		for (int32 Index = 0; Index < InitialCount; ++Index)
		{
			TestEqual(TEXT("Only received slots have entities"), Received->Entities[Index].IsSet(), Index >= FirstReceived);
		}
		TestFalse(TEXT("Absent ranges do not leave an unfinishable request"), Client->HasPendingInjectedInstanceWork());
		bool bFoundSharedFragment = false;
		EntityManager.ForEachSharedFragment<FInstancedActorsDataSharedFragment>([&](FInstancedActorsDataSharedFragment& Shared)
		{
			if (Shared.InstanceData == Received.Get())
			{
				Shared.NumEntitySlotsCoveredByBulkLOD = InitialCount;
				bFoundSharedFragment = true;
			}
		});
		TestTrue(TEXT("The received source has bulk LOD state"), bFoundSharedFragment);
		GetMutableReplicatedInjectedTransformChunks(*Received) = GetMutableReplicatedInjectedTransformChunks(*Source);
		Swap(GetMutableReplicatedInjectedTransformChunks(*Received)[0], GetMutableReplicatedInjectedTransformChunks(*Received).Last());
		NotifyReplicatedInjectedTransforms(*Received);
	}
	Subsystem->Tick(0.0f);
	if (Parameters == TEXT("ReverseChunks") || Parameters == TEXT("RecordGap"))
	{
		bool bRewound = false;
		EntityManager.ForEachSharedFragment<FInstancedActorsDataSharedFragment>([&](const FInstancedActorsDataSharedFragment& Shared)
		{
			if (Shared.InstanceData == Received.Get()) { bRewound = Shared.NumEntitySlotsCoveredByBulkLOD == 0; }
		});
		TestTrue(TEXT("Filling earlier holes rewinds the bulk LOD prefix"), bRewound);
	}
	if (Parameters == TEXT("InitializeEndPlay") || Parameters == TEXT("InitializeCancel") || Parameters == TEXT("ObserverEndPlay"))
	{
		Observer->Observe = nullptr;
		EntityManager.FlushCommands();
		TestEqual(TEXT("Teardown or cancellation prevents surviving entity materialization"), Received->Entities.Num(), 0);
		if (Parameters == TEXT("InitializeEndPlay") || Parameters == TEXT("InitializeCancel")) { TestEqual(TEXT("Initialization cancellation runs no creation observers"), ObservedCount, 0); }
		return !HasAnyErrors();
	}
	if (Parameters == TEXT("ReceiptDuringObserver"))
	{
		TestTrue(TEXT("Receipt during callbacks retains newly available work"), Client->HasPendingInjectedInstanceWork());
		Subsystem->Tick(0.0f);
	}
	if (bDeltaEndPlay)
	{
		Observer->Observe = nullptr;
		EntityManager.FlushCommands();
		TestEqual(TEXT("Received delta tears down the population before actor replay"), AppliedDeltaCount, 1);
		TestTrue(TEXT("Delta teardown removes the materialized population"), Received->Entities.IsEmpty() && !Client->HasSpawnedEntities());
		RestartManager(*Client);
		Subsystem->Tick(0.0f);
	}
	if (Parameters == TEXT("Growth") || bFutureActor || Parameters == TEXT("FutureDestroyed") || Parameters == TEXT("FutureRollback"))
	{
		const int32 FutureIndex = Expected.Num();
		if (Parameters == TEXT("FutureRollback"))
		{
			Received->GetMutableInstanceDeltaList().SetCurrentLifecyclePhaseIndex(FInstancedActorsInstanceIndex(FutureIndex), 2);
			const TArray<int32> Indices = { 0 };
			Received->OnRep_InstanceDeltas(Indices);
			Received->OnRep_PreRemoveInstanceDeltas(Indices);
			Received->GetMutableInstanceDeltaList().RemoveLifecyclePhaseDelta(FInstancedActorsInstanceIndex(FutureIndex));
		}
		if (Parameters == TEXT("FutureActor"))
		{
			Client->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
			RestartManager(*Client);
			Subsystem->Tick(0.0f);
		}
		Append();
		if (Parameters == TEXT("FutureDestroyed")) { Destroyed(FutureIndex); }
		DeliverRecords(); Subsystem->Tick(0.0f);
	}
	const TArray<FMassEntityHandle> BeforeRepeat = Received->Entities;
	DeliverSource(); DeliverRecords(); Subsystem->Tick(0.0f); Subsystem->Tick(0.0f);
	TestTrue(TEXT("Repeated receipt and idle processing do not replace or duplicate entities"), Received->Entities == BeforeRepeat);
	if (Parameters == TEXT("Restart") || Parameters == TEXT("StoppedReceipt") || Parameters == TEXT("DestroyedRestart"))
	{
		Observer->Observe = nullptr;
		Client->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		if (Parameters == TEXT("StoppedReceipt")) { Append(); DeliverRecords(); }
		RestartManager(*Client);
		Subsystem->Tick(0.0f);
		if (Parameters == TEXT("DestroyedRestart")) { TestTrue(TEXT("Client restart retains live membership without destruction deltas"), !Received->Entities[1].IsSet() && Received->GetInstanceDeltaList().GetInstanceDeltas().IsEmpty()); }
	}
	TestEqual(TEXT("Received injected IAD occupies the authority slot"), Client->GetAllInstanceData().Num(), 2);
	TestTrue(TEXT("Received object itself is the manager population"), Client->GetAllInstanceData()[1] == Received.Get());
	TestTrue(TEXT("Requested source identity is preserved separately from the manager slot"), Received->GetInjectedSourceActorClass() == AInstancedActorsInjectedTestSourceActor::StaticClass() && Received->GetInstanceDataID() == Source->GetInstanceDataID());
	const int32 ExpectedSlots = Parameters == TEXT("AllDestroyed") ? 0 : Parameters == TEXT("FutureDestroyed") ? InitialCount : Expected.Num();
	TestEqual(TEXT("Materialized slots cover received live indices"), int32(Received->NumInstances), ExpectedSlots);
	TestEqual(TEXT("Local records cover received live indices"), Received->GetInjectedLocalTransforms().Num(), ExpectedSlots);
	TestFalse(TEXT("Fully materialized received state leaves no pending work"), Client->HasPendingInjectedInstanceWork());
	if (!TestEqual(TEXT("Entity mappings preserve received slots including holes"), Received->Entities.Num(), ExpectedSlots)) { return false; }
	for (int32 Index = 0; Index < ExpectedSlots; ++Index)
	{
		const bool bDestroyed = Parameters == TEXT("AllDestroyed") || (bEarlyDestroyed && Index == 1) || (Parameters == TEXT("FutureDestroyed") && Index == InitialCount);
		const FMassEntityHandle Entity = Received->Entities[Index];
		if (bDestroyed) { TestFalse(TEXT("Destroyed slot has no entity"), Entity.IsValid()); continue; }
		if (!TestTrue(TEXT("Received record has a real Mass entity"), EntityManager.IsEntityValid(Entity))) { continue; }
		TestTrue(TEXT("Local transform becomes the correct world transform"), EntityManager.GetFragmentDataChecked<FTransformFragment>(Entity).GetTransform().Equals(Expected[Index] * ManagerTransform));
		const FInstancedActorsFragment& Fragment = EntityManager.GetFragmentDataChecked<FInstancedActorsFragment>(Entity);
		TestTrue(TEXT("Mass association refers to the received source and absolute index"), Fragment.InstanceData == Received.Get() && Fragment.InstanceIndex.GetIndex() == Index);
		const FActorInstanceHandle ExpectedHandle = FActorInstanceHandle::MakeDehydratedActorHandle(*Client, FInstancedActorsInstanceIndex::BuildCompositeIndex(1, Index));
		TestTrue(TEXT("Composite handle uses the authority array slot, not persistent IAD identity"), EntityManager.GetFragmentDataChecked<FMassActorInstanceFragment>(Entity).Handle == ExpectedHandle);
	}
	if (bActorCase && Parameters != TEXT("DestroyedActor"))
	{
		const int32 Index = bFutureActor ? InitialCount : 1;
		const FMassActorFragment& Fragment = EntityManager.GetFragmentDataChecked<FMassActorFragment>(Received->Entities[Index]);
		TestTrue(TEXT("Hydrated actor association waits for its entity and honors cancellation/replacement"), Parameters == TEXT("ActorCanceled") ? !Fragment.IsValid() : Fragment.Get() == Actor);
	}
	TestFalse(TEXT("Client gameplay adds remain forbidden"), Client->InjectActorInstance(AActor::StaticClass(), FTransform::Identity).IsValid());
	TestFalse(TEXT("Client cannot use authority initialization API"), Client->TryInitializeInjectedInstanceData(*Received));
	TestFalse(TEXT("Client cannot use authority spawn API"), Client->TrySpawnPendingInjectedInstances(*Received, 1));
	TestFalse(TEXT("Client cannot author spawn requests"), Client->RequestSpawnPendingInjectedInstances(*Received));
	TestEqual(TEXT("Cooked population identity stays unchanged"), Client->GetAllInstanceData()[0]->ID, uint16(37));
	if (!bEarlyReceipt && !bFutureActor && Parameters != TEXT("Restart") && Parameters != TEXT("StoppedReceipt") && Parameters != TEXT("DestroyedRestart"))
	{
		TestTrue(TEXT("Cooked entity mappings are untouched"), Client->GetAllInstanceData()[0]->Entities == CookedEntities);
	}
	TestEqual(TEXT("Cooked population count stays unchanged"), int32(Client->GetAllInstanceData()[0]->NumInstances), 1);
	return !HasAnyErrors();
}

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FInstancedActorsInjectedRemovalReplicationTest, "System.InstancedActors.Injected.Replication.Removal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

void FInstancedActorsInjectedRemovalReplicationTest::GetTests(TArray<FString>& Names, TArray<FString>& Commands) const
{
	for (const TCHAR* Scenario : { TEXT("Spawned"), TEXT("Pending"), TEXT("Mixed"), TEXT("AllSpawned"), TEXT("AllPending"),
		TEXT("Iteration"), TEXT("Restart"), TEXT("NakRollback"), TEXT("All2048"), TEXT("All2049"),
		TEXT("ClientPrediction"), TEXT("Cooked") })
	{
		const FString Name = FString(TEXT("Delta.Deferred.")) + Scenario;
		Names.Add(Name);
		Commands.Add(Name);
	}
	for (const TCHAR* Scenario : { TEXT("Spawned"), TEXT("Pending"), TEXT("Mixed"), TEXT("AllPending"), TEXT("All2048"), TEXT("All2049") })
	{
		const FString Name = FString(TEXT("FullItem.Immediate.")) + Scenario;
		Names.Add(Name);
		Commands.Add(Name);
	}
}

bool FInstancedActorsInjectedRemovalReplicationTest::RunTest(const FString& Parameters)
{
	FString Mode, Destruction, Scenario, Remaining;
	Parameters.Split(TEXT("."), &Mode, &Remaining);
	Remaining.Split(TEXT("."), &Destruction, &Scenario);
	const bool bDeferred = Destruction == TEXT("Deferred");
	const bool bAll = Scenario.StartsWith(TEXT("All"));
	const bool bPending = Scenario.Contains(TEXT("Pending"));
	const bool bMixed = Scenario.EndsWith(TEXT("Mixed"));
	const int32 Count = Scenario == TEXT("All2049") ? 2049 : Scenario == TEXT("All2048") ? 2048 : 4;

	FTestConsoleVariable DeltaMode(TEXT("net.SupportFastArrayDelta"));
	DeltaMode.Set(Mode == TEXT("Delta") ? TEXT("1") : TEXT("0"));
	FTestConsoleVariable ChangeLimit(TEXT("net.MaxNumberOfAllowedTArrayChangesPerUpdate"));
	ChangeLimit.Set(TEXT("2048"));
	FTestConsoleVariable Adds(TEXT("IA.EnableExperimentalInstanceInjection"));
	Adds.Set(TEXT("1"));
	FTestConsoleVariable DeferSpawning(TEXT("IA.DeferSpawnEntities"));
	DeferSpawning.Set(TEXT("1"));
	FTestConsoleVariable DeferRemoval(TEXT("IA.DeferRuntimeRemoveInstancesEntityDestruction"));
	DeferRemoval.Set(bDeferred ? TEXT("1") : TEXT("0"));

	FInjectedTestWorld ServerWorld(*this);
	FInjectedTestWorld ClientWorld(*this);
	if (!ServerWorld.Create() || !ClientWorld.Create()) { return false; }
	auto* Server = ServerWorld.GetWorld()->SpawnActor<AInstancedActorsInjectedTestManager>();
	auto* Client = ClientWorld.GetWorld()->SpawnActor<AInstancedActorsInjectedTestManager>();
	if (!TestNotNull(TEXT("Server manager exists"), Server) || !TestNotNull(TEXT("Client manager exists"), Client)) { return false; }
	Client->SetRole(ROLE_SimulatedProxy);
	for (auto* Manager : { Server, Client })
	{
		UInstancedActorsData& Cooked = Manager->GetOrCreateActorInstanceData(AActor::StaticClass(), FInstancedActorsTagSet(), false);
		Cooked.AddInstance(FTransform(FVector(10, 20, 30)), false);
		Cooked.SetupLoadedInstances();
		Manager->SetupLoadedInstances();
	}
	if (!ServerWorld.BeginPlay() || !ClientWorld.BeginPlay()) { return false; }
	for (auto* Manager : { Server, Client })
	{
		Manager->RequestRegistration();
		Manager->GetInstancedActorSubsystemChecked().Tick(0.0f);
		if (!TestTrue(TEXT("Manager startup completed"), Manager->HasSpawnedEntities())) { return false; }
	}
	for (int32 Index = 0; Index < Count; ++Index)
	{
		if (!Server->InjectActorInstance(AInstancedActorsInjectedTestSourceActor::StaticClass(), FTransform(FVector(Index * 100, 0, 0)), false).IsValid())
		{
			AddError(TEXT("Instance injection was rejected"));
			return false;
		}
	}
	UInstancedActorsData* Source = Server->GetAllInstanceData().Last();
	TStrongObjectPtr<UInstancedActorsInjectedTestData> Received(NewObject<UInstancedActorsInjectedTestData>(Client));
	Client->OnSubobjectCreatedFromReplication(Received.Get());
	CopyAndDeliverInjectedSource(*Received, *Source);

	TStrongObjectPtr<UInstancedActorsInjectedTestNetDriver> ServerDriver(NewObject<UInstancedActorsInjectedTestNetDriver>());
	TStrongObjectPtr<UInstancedActorsInjectedTestNetDriver> ClientDriver(NewObject<UInstancedActorsInjectedTestNetDriver>());
	TStrongObjectPtr<USimulatedClientNetConnection> ServerConnection(NewObject<USimulatedClientNetConnection>());
	TStrongObjectPtr<USimulatedClientNetConnection> ClientConnection(NewObject<USimulatedClientNetConnection>());
	ServerConnection->InitConnection(ServerDriver.Get(), USOCK_Open, FURL());
	ClientConnection->InitConnection(ClientDriver.Get(), USOCK_Open, FURL());
	ServerConnection->SetInternalAck(false);
	ClientConnection->SetInternalAck(false);
	ServerDriver->ClientConnections.Add(ServerConnection.Get());
	ClientDriver->ServerConnection = ClientConnection.Get();
	ON_SCOPE_EXIT
	{
		ServerDriver->ClientConnections.Remove(ServerConnection.Get());
		ServerConnection->Driver = nullptr;
		ClientDriver->ServerConnection = nullptr;
		ClientConnection->Driver = nullptr;
	};
	TStrongObjectPtr<UActorChannel> ServerChannel(NewObject<UActorChannel>());
	TStrongObjectPtr<UActorChannel> ClientChannel(NewObject<UActorChannel>());
	ServerChannel->Connection = ServerConnection.Get();
	ClientChannel->Connection = ClientConnection.Get();
	ServerChannel->Actor = Server;
	ClientChannel->Actor = Client;
	FObjectReplicator Sender, Receiver;
	Sender.InitWithObject(Source, ServerConnection.Get());
	Receiver.InitWithObject(Received.Get(), ClientConnection.Get());
	Sender.StartReplicating(ServerChannel.Get());
	ClientDriver->GetNetGuidCache()->RegisterNetGUID_Client(Sender.ObjectNetGUID, Received.Get());
	Receiver.StartReplicating(ClientChannel.Get());
	int32 Sends = 0;
	int64 LastBits = 0;
	auto Send = [&](bool bDeliverAndAck = true)
	{
		++ServerDriver->ReplicationFrame;
		FNetBitWriter Writer(ServerConnection->PackageMap, 8 * 1024 * 1024);
		bool bSkipped = false;
		Sender.ReplicateCustomDeltaProperties(Writer, FReplicationFlags(), bSkipped);
		if (!TestFalse(TEXT("The send buffer did not overflow"), Writer.IsError())) { return false; }
		LastBits = Writer.GetNumBits();
		if (!LastBits) { return true; }
		FPacketIdRange PacketRange(++Sends);
		Sender.PostSendBunch(PacketRange, false);
		if (!bDeliverAndAck)
		{
			Sender.ReceivedNak(Sends);
			return true;
		}
		FNetBitReader Reader(ClientConnection->PackageMap, Writer.GetData(), LastBits);
		bool bUnmapped = false;
		const bool bRead = Receiver.ReceivedBunch(Reader, FReplicationFlags(), false, bUnmapped);
		if (!bRead || Reader.IsError()) { return false; }
		Receiver.PostReceivedBunch();
		ServerConnection->OutAckPacketId = Sends;
		return TestTrue(TEXT("The receiver consumed the payload"), Reader.AtEnd() && !bUnmapped);
	};

	if (!bPending)
	{
		if (!TestTrue(TEXT("Source initialized"), Server->TryInitializeInjectedInstanceData(*Source)) || !TestTrue(TEXT("Requested prefix spawned"), Server->TrySpawnPendingInjectedInstances(*Source, bMixed ? 2 : Count))) { return false; }
		if (!Send()) { AddError(TEXT("Initial records failed to arrive")); return false; }
		Client->GetInstancedActorSubsystemChecked().Tick(0.0f);
		if (!TestEqual(TEXT("Client has the original population"), Received->Entities.Num(), Count)) { return false; }
	}
	const TArray<FMassEntityHandle> OldServerEntities = Source->Entities;
	const TArray<FMassEntityHandle> OldClientEntities = Received->Entities;
	const FInstancedActorsInstanceIndex First(0);
	const TArray<FInstancedActorsInstanceIndex> Removed = { First, First, FInstancedActorsInstanceIndex(2), FInstancedActorsInstanceIndex(2), FInstancedActorsInstanceIndex(Count), FInstancedActorsInstanceIndex() };
	auto CheckCount = [&](UInstancedActorsData& Data, int32 Expected)
	{
		TestEqual(TEXT("Valid count matches surviving instances"), int32(Data.NumValidInstances), Expected);
		TestEqual(TEXT("Free count matches empty slots"), Data.GetNumFreeInstances(), Data.GetNumInstances() - Expected);
	};
	TStrongObjectPtr<UInstancedActorsInjectedTestObserver> Observer(NewObject<UInstancedActorsInjectedTestObserver>(Server->GetWorld()));
	ON_SCOPE_EXIT { Observer->Observe = nullptr; };
	Observer->Observe = [&](FMassExecutionContext& Context)
	{
		CheckCount(*Source, Algo::CountIf(Source->Entities, [](FMassEntityHandle Entity) { return Entity.IsSet(); }));
		for (FMassEntityHandle Entity : Context.GetEntities()) { TestFalse(TEXT("Removal observers cannot resolve consumed slots"), Source->Entities.Contains(Entity)); }
	};
	Server->GetMassEntityManagerChecked().GetObserverManager().AddObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, Observer.Get());

	if (Scenario == TEXT("ClientPrediction") || Scenario == TEXT("Cooked"))
	{
		UInstancedActorsData& Data = Scenario == TEXT("Cooked") ? *Server->GetAllInstanceData()[0] : *Received;
		const FMassEntityHandle Entity = Data.Entities[0];
		for (int32 Repeat = 0; Repeat < 2; ++Repeat)
		{
			Data.RuntimeRemoveInstances(MakeArrayView(&First, 1));
			CheckCount(Data, Scenario == TEXT("ClientPrediction") ? Count - 1 : 0);
		}
		RunRemovalProcessor(Data.GetManagerChecked());
		TestFalse(TEXT("Local removal destroys its entity"), Data.GetMassEntityManagerChecked().IsEntityValid(Entity));
		TestTrue(TEXT("Local removal writes no destruction deltas"), Data.GetInstanceDeltaList().GetInstanceDeltas().IsEmpty());
		return !HasAnyErrors();
	}

	auto Remove = [&]
	{
		if (bAll) { Source->RuntimeRemoveAllInstances(); }
		else if (Scenario == TEXT("Iteration"))
		{
			Server->ForEachInstance([&](const FInstancedActorsInstanceHandle& Handle, const FTransform&, FInstancedActorsIterationContext& Context)
			{
				if (Handle.GetInstanceActorData() == Source && (Handle.GetInstanceIndex().GetIndex() == 0 || Handle.GetInstanceIndex().GetIndex() == 2)) { Context.RemoveInstanceDeferred(Handle); }
				return true;
			});
		}
		else { Source->RuntimeRemoveInstances(Removed); }
	};
	Remove();
	Remove();
	Source->DestroyInstance(First);
	const int32 DestroyedCount = bAll ? Count : 2;
	TestEqual(TEXT("Removal creates no destruction history"), int32(Source->GetInstanceDeltaList().GetNumDestroyedInstanceDeltas()), 0);
	TestTrue(TEXT("Repeated and invalid removals create no deltas"), Source->GetInstanceDeltaList().GetInstanceDeltas().IsEmpty());
	int32 WireLiveCount = 0;
	for (const FInstancedActorsInjectedTransformChunk& Chunk : Source->GetReplicatedInjectedTransformChunks()) { WireLiveCount += Chunk.LocalTransforms.Num(); }
	TestEqual(TEXT("Only surviving transforms remain on the wire"), WireLiveCount, Count - DestroyedCount);
	if (bAll) { TestTrue(TEXT("Remove all retains no wire chunks"), Source->GetReplicatedInjectedTransformChunks().IsEmpty()); }
	CheckCount(*Source, bAll || bPending ? 0 : bMixed ? 1 : Count - DestroyedCount);
	RunRemovalProcessor(*Server);
	for (int32 Index = 0; Index < OldServerEntities.Num(); ++Index)
	{
		TestEqual(TEXT("Server removes exactly the selected entities"), !Server->GetMassEntityManagerChecked().IsEntityValid(OldServerEntities[Index]), bAll || Index == 0 || Index == 2);
	}
	if (Scenario == TEXT("NakRollback"))
	{
		// Simulate packet loss (NAK) on the removal packet, then resend and verify full convergence
		if (!Send(false)) { AddError(TEXT("NAK packet send failed")); return false; }
		TestTrue(TEXT("Dropped removal emitted wire bits"), LastBits > 0);
		Client->GetInstancedActorSubsystemChecked().Tick(0.0f);
		TestEqual(TEXT("Client still holds original entities before resend"), int32(Received->NumValidInstances), Count);
	}
	if (!Send()) { AddError(TEXT("Live state failed to arrive")); return false; }
	TestTrue(TEXT("Client receives no destruction history"), Received->GetInstanceDeltaList().GetInstanceDeltas().IsEmpty());
	int32 ReceivedLiveCount = 0;
	for (const FInstancedActorsInjectedTransformChunk& Chunk : Received->GetReplicatedInjectedTransformChunks()) { ReceivedLiveCount += Chunk.LocalTransforms.Num(); }
	TestEqual(TEXT("A fresh or existing client receives only survivors"), ReceivedLiveCount, Count - DestroyedCount);
	if (bAll) { TestTrue(TEXT("The client retains no empty wire chunks"), Received->GetReplicatedInjectedTransformChunks().IsEmpty()); }
	for (auto* Manager : { Server, Client }) { Manager->GetInstancedActorSubsystemChecked().Tick(0.0f); RunRemovalProcessor(*Manager); }
	for (UInstancedActorsData* Data : { Source, static_cast<UInstancedActorsData*>(Received.Get()) })
	{
		const int32 ExpectedSlots = (Data != Source && bPending && bAll) ? 0 : Count;
		if (!TestEqual(TEXT("Mappings cover the locally known range"), Data->Entities.Num(), ExpectedSlots)) { return false; }
		for (int32 Index = 0; Index < ExpectedSlots; ++Index)
		{
			TestEqual(TEXT("Both peers agree on the removed slots"), !Data->Entities[Index].IsSet(), bAll || Index == 0 || Index == 2);
		}
		CheckCount(*Data, Count - DestroyedCount);
		TestEqual(TEXT("Manager totals include the unchanged cooked instance"), Data->GetManagerChecked().GetNumValidInstances(), Count - DestroyedCount + 1);
		TestEqual(TEXT("Local storage preserves known stable slots"), Data->GetInjectedLocalTransforms().Num(), ExpectedSlots);
		for (int32 Index = 0; Index < ExpectedSlots; ++Index)
		{
			TestEqual(TEXT("Removed slots carry no live transform"), Data->IsInjectedInstanceLive(FInstancedActorsInstanceIndex(Index)), !bAll && Index != 0 && Index != 2);
		}
	}
	for (int32 Index = 0; Index < OldClientEntities.Num(); ++Index)
	{
		TestEqual(TEXT("Client destroys the old Mass entities"), !Client->GetMassEntityManagerChecked().IsEntityValid(OldClientEntities[Index]), bAll || Index == 0 || Index == 2);
	}
	if (Scenario == TEXT("Restart"))
	{
		TFunction<void(FMassExecutionContext&)> RemovalObserver = MoveTemp(Observer->Observe);
		Server->RouteEndPlay(EEndPlayReason::RemovedFromWorld);
		TestTrue(TEXT("Level hiding clears entity mappings"), Source->Entities.IsEmpty());
		TestEqual(TEXT("Level hiding creates no destruction history"), int32(Source->GetInstanceDeltaList().GetNumDestroyedInstanceDeltas()), 0);
		Observer->Observe = MoveTemp(RemovalObserver);
		RestartManager(*Server);
		Source->RuntimeRemoveInstances(Removed);
		TestEqual(TEXT("Repeated removal before respawn preserves survivors"), int32(Source->NumValidInstances), Count - DestroyedCount);
		Server->GetInstancedActorSubsystemChecked().Tick(0.0f);
		TestEqual(TEXT("Restart creates no destruction history"), int32(Source->GetInstanceDeltaList().GetNumDestroyedInstanceDeltas()), 0);
		if (!TestEqual(TEXT("Restart retains every stable slot"), Source->Entities.Num(), Count)) { return false; }
		for (int32 Index = 0; Index < Count; ++Index) { TestEqual(TEXT("Restart restores survivors but not destroyed slots"), Source->Entities[Index].IsSet(), Index != 0 && Index != 2); }
		if (!Send()) { AddError(TEXT("Replication after level hiding failed")); return false; }
		TestEqual(TEXT("Level hiding emits no new custom property payload"), LastBits, int64(0));
		Client->GetInstancedActorSubsystemChecked().Tick(0.0f);
		RunRemovalProcessor(*Client);
		CheckCount(*Source, Count - DestroyedCount);
		CheckCount(*Received, Count - DestroyedCount);
	}
	Remove();
	if (!Send()) { AddError(TEXT("Repeated removal failed to serialize")); return false; }
	TestEqual(TEXT("Repeated removal emits no new custom property payload"), LastBits, int64(0));
	if (!Server->InjectActorInstance(AInstancedActorsInjectedTestSourceActor::StaticClass(), FTransform(FVector(999, 0, 0)), false).IsValid()) { AddError(TEXT("A later add was rejected")); return false; }
	if (!Send()) { AddError(TEXT("Later addition failed to arrive")); return false; }
	for (auto* Manager : { Server, Client }) { Manager->GetInstancedActorSubsystemChecked().Tick(0.0f); }
	TestTrue(TEXT("Later additions get a new live slot on both peers"), Source->Entities.Num() == Count + 1 && Received->Entities.Num() == Count + 1 && Source->Entities.Last().IsSet() && Received->Entities.Last().IsSet());
	CheckCount(*Source, Count - DestroyedCount + 1);
	CheckCount(*Received, Count - DestroyedCount + 1);
	const int32 TotalCount = Count + 1;
	const FInstancedActorsInstanceIndex AddedIndex(Count);
	Server->GetMassEntityManagerChecked().GetObserverManager().RemoveObserverInstance(FInstancedActorsFragment::StaticStruct(), EMassObservedOperationFlags::Remove, Observer.Get());
	Source->RuntimeRemoveInstances(MakeArrayView(&AddedIndex, 1));
	if (!Server->InjectActorInstance(AInstancedActorsInjectedTestSourceActor::StaticClass(), FTransform(FVector(1234, 0, 0)), false).IsValid()) { AddError(TEXT("Add before flush was rejected")); return false; }
	if (!Send()) { AddError(TEXT("Add before flush failed to arrive")); return false; }
	for (auto* Manager : { Server, Client }) { Manager->GetInstancedActorSubsystemChecked().Tick(0.0f); RunRemovalProcessor(*Manager); }
	TestTrue(TEXT("Add before deferred flush keeps distinct slots"), Source->Entities.Num() == TotalCount + 1 && Received->Entities.Num() == TotalCount + 1 && !Source->Entities[Count].IsSet() && !Received->Entities[Count].IsSet() && Source->Entities.Last().IsSet() && Received->Entities.Last().IsSet());
	CheckCount(*Source, Count - DestroyedCount + 1);
	CheckCount(*Received, Count - DestroyedCount + 1);
	return !HasAnyErrors();
}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
