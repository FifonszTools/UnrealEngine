// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestPredicts.h"
#include "VerseTestScriptCore.TestPredictsClientErrorReport.gen.ipp"
#include "VerseTestScriptCore.TestPredictsClientExecution.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.func_listener_test_class.gen.ipp"
#include "VerseTestScriptCore.TestPredictsManagedObjects.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.managed_with_net_relevancy.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.managed_with_setobjectid.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.some_managed_class.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_class.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_subclass.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_subclass_of_incompatible.gen.ipp"
#include "VerseTestScriptCore.TestPredictsNativeCompatibility.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.incompatible_native_class.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.incompatible_native_subclass.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeEvent.some_class.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeStruct.native_predicts_struct.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsNativeStruct.native_predicts_struct_holder.gen.ipp"
#include "VerseTestScriptCore.TestPredictsPredictedBool.gen.ipp"
#include "VerseTestScriptCmd.TestPredictsPredictedBool.predicted_bool_test_class.gen.ipp"

#include "AutoRTFM.h"
#include "HAL/PlatformProcess.h"
#include "IVersePredictsModule.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VerseContentScope.h"
#include "VerseEvent.h"
#include "VersePredicts.h"
#include "VersePredictsContext.h"
#if !WITH_ENGINE
#include "VersePredictsTesting.h"
#endif
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMRuntimeError.h"

namespace verse {

#if WITH_ENGINE
static void RaiseUnavailableWithEngine(const TCHAR* Name)
{
    RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
        TEXT("`%s` needs the <predicts> test environment, which is only available without the engine."), Name);
}
#endif

// Stands in for each client's Iris replica set: the objects a client currently has, by the handle it
// knows them under, owned here as Iris would own them. An identity built from a handle resolves on a
// client only through a replica in here.
using FClientReplica = TStrongObjectPtr<managed_with_net_relevancy>;
static TMap<FVersePredictsNode, TMap<int64, FClientReplica>> IrisReplicas_Client;
// The client objects of AlwaysRelevant server objects, by StableIndex. Their identity does not depend on
// a handle, so they stay through every scope change and handle change.
static TMap<FVersePredictsNode, TMap<int32, FClientReplica>> StableObjects_Client;
// A follower's client object belongs to its source's replica: it is found by the source's handle and the
// follower index, and is destroyed with that replica.
static TMap<FVersePredictsNode, TMap<TPair<int64, int32>, TWeakObjectPtr<managed_with_net_relevancy>>> RelevancyFollowers_Client;
static managed_with_net_relevancy* SomeManagedObjectWithNetRelevancy_Server;
static int32 NextRelevancyFollowerIndex{0};
static int32 NextStableIndex{0};
static int64 NextIrisHandle{0};
// Iris delivers a retired handle's scope-outs per connection, in its own order relative to other
// connections' scope-ins; tests hold them back to choose that order.
static bool bDeferIrisRetireNotifications{false};
static TArray<int64> DeferredIrisRetireNotifications;
// The client's Iris replica changes (creation, destruction) land in their own order relative to the
// predicts payload; tests hold them back to land the payload first.
static bool bDeferClientIrisReplicaChanges{false};
static TArray<TFunction<void()>> DeferredClientIrisReplicaChanges;
// A client normally gets a new object for each handle. A test can make it keep the object when a handle ends and
// hand the same one out under the next handle, as a system that owns the object across handles would.
static bool bClientKeepsReplicaAcrossHandles{false};
static bool bClientSkipMarkGarbageOnDetach{false};
static bool bClientUseDedicatedReplicaOuter{false};
static TWeakObjectPtr<UObject> ClientWeakWatch;
static TMap<FVersePredictsNode, TMap<TWeakObjectPtr<managed_with_net_relevancy>, FClientReplica>> KeptReplicas_Client;
#if !WITH_ENGINE
static managed_with_net_relevancy* NewClientObject(FVersePredictsNode Node)
{
    TGuardValue<int32> NodeIDGuard{Verse::Predicts::Testing::NodeID, Node.Value};
    UObject* Outer = bClientUseDedicatedReplicaOuter ? static_cast<UObject*>(NewObject<compatible_native_class>()) : GetTransientPackage();
    return NewObject<managed_with_net_relevancy>(Outer);
}

static managed_with_net_relevancy* FindOrAddStableClientObject(FVersePredictsNode Node, int32 StableIndex)
{
    FClientReplica& Entry = StableObjects_Client.FindOrAdd(Node).FindOrAdd(StableIndex);
    if (!Entry.IsValid())
    {
        managed_with_net_relevancy* Added = NewClientObject(Node);
        Added->StableIndex = StableIndex;
        Entry.Reset(Added);
    }
    return Entry.Get();
}
#endif

void managed_with_net_relevancy::Crash()
{
    UE_LOGF(LogTemp, Fatal, "managed_with_net_relevancy::Crash called - shouldn't get here");
}

void managed_with_net_relevancy::SetNetRelevantForClient(bool bRelevant, int64 ClientID)
{
    SetIrisScopeForClient(bRelevant, ClientID);
    NotifyIrisScopeChangedForClient(ClientID);
}

#if WITH_ENGINE
void managed_with_net_relevancy::SetIrisScopeForClient(bool bRelevant, int64 ClientID)
{
    RaiseUnavailableWithEngine(TEXT("SetIrisScopeForClient"));
}
#else
void managed_with_net_relevancy::SetIrisScopeForClient(bool bRelevant, int64 ClientID)
{
    FVersePredictsNode Node{int32(ClientID)};

    if (bRelevant)
    {
        RelevantForNode.Add(Node);
    }
    else
    {
        RelevantForNode.Remove(Node);
    }

    check(IrisHandle != 0);
    if (bRelevant)
    {
        CreateClientReplica(Node, IrisHandle);
    }
    else
    {
        // when a managed object becomes irrelevant to some client, the client will deallocate
        // the object altogether; this can happen in any order and isn't necessarily in sync
        // with `<predicts>`.
        DestroyClientReplica(Node, IrisHandle);
    }
}

void managed_with_net_relevancy::CreateClientReplica(FVersePredictsNode Node, int64 Handle)
{
    if (bDeferClientIrisReplicaChanges)
    {
        DeferredClientIrisReplicaChanges.Add([this, Node, Handle] { CreateClientReplica(Node, Handle); });
        return;
    }

    FClientReplica& Entry = IrisReplicas_Client.FindOrAdd(Node).FindOrAdd(Handle);
    if (Entry.IsValid())
    {
        return;
    }

    if (bAlwaysRelevant)
    {
        // The client's instance of a stable-named object is the same object under every handle.
        Entry.Reset(FindOrAddStableClientObject(Node, StableIndex));
        return;
    }

    FClientReplica Kept;
    if (KeptReplicas_Client.FindOrAdd(Node).RemoveAndCopyValue(this, Kept) && Kept.IsValid())
    {
        Kept->IrisHandle = Handle;
        Entry.Reset(Kept.Get());
        return;
    }

    managed_with_net_relevancy* Added = NewClientObject(Node);
    Added->RelevantForNode.Add(Node);
    Added->IrisHandle = Handle;
    Added->ReplicaOwner = this;
    Entry.Reset(Added);
}

void managed_with_net_relevancy::DestroyClientReplica(FVersePredictsNode Node, int64 Handle)
{
    if (bDeferClientIrisReplicaChanges)
    {
        DeferredClientIrisReplicaChanges.Add([Node, Handle] { DestroyClientReplicaNow(Node, Handle); });
        return;
    }
    DestroyClientReplicaNow(Node, Handle);
}

void managed_with_net_relevancy::DestroyClientReplicaNow(FVersePredictsNode Node, int64 Handle)
{
    FClientReplica Removed;
    if (IrisReplicas_Client.FindOrAdd(Node).RemoveAndCopyValue(Handle, Removed) && Removed.IsValid() && Removed->StableIndex == INDEX_NONE)
    {
        if (bClientKeepsReplicaAcrossHandles)
        {
            KeptReplicas_Client.FindOrAdd(Node).Add(Removed->ReplicaOwner, MoveTemp(Removed));
        }
        else if (!bClientSkipMarkGarbageOnDetach)
        {
            Removed->MarkAsGarbage();
        }
    }

    using FFollowerMap = TMap<TPair<int64, int32>, TWeakObjectPtr<managed_with_net_relevancy>>;
    for (FFollowerMap::TIterator It{RelevancyFollowers_Client.FindOrAdd(Node).CreateIterator()}; It; ++It)
    {
        if (It.Key().Key != Handle)
        {
            continue;
        }

        if (managed_with_net_relevancy* Follower = It.Value().Get())
        {
            Follower->MarkAsGarbage();
        }
        It.RemoveCurrent();
    }
}
#endif

#if WITH_ENGINE
void managed_with_net_relevancy::NotifyIrisScopeChangedForClient(int64 ClientID)
{
    RaiseUnavailableWithEngine(TEXT("NotifyIrisScopeChangedForClient"));
}

TOptional<TNonNullPtr<managed_with_net_relevancy>> managed_with_net_relevancy::ClientReplica() const
{
    RaiseUnavailableWithEngine(TEXT("ClientReplica"));
    return NullOpt;
}

void managed_with_net_relevancy::AsyncStopIrisReplication()
{
    RaiseUnavailableWithEngine(TEXT("AsyncStopIrisReplication"));
}

void managed_with_net_relevancy::RetireIrisHandle()
{
    RaiseUnavailableWithEngine(TEXT("RetireIrisHandle"));
}

void managed_with_net_relevancy::RetireAndReassignSameIrisHandle()
{
    RaiseUnavailableWithEngine(TEXT("RetireAndReassignSameIrisHandle"));
}
#else
void managed_with_net_relevancy::NotifyIrisScopeChangedForClient(int64 ClientID)
{
    FVersePredictsNode Node{int32(ClientID)};
    VersePredicts().DebugNotifyIrisScopeChanged(this, uint64(IrisHandle), Node, RelevantForNode.Contains(Node));
}

TOptional<TNonNullPtr<managed_with_net_relevancy>> managed_with_net_relevancy::ClientReplica() const
{
    const FVersePredictsNode Node{Verse::Predicts::Testing::NodeID};
    check(Node.IsClient());
    const TMap<int64, FClientReplica>* Replicas = IrisReplicas_Client.Find(Node);
    const FClientReplica* Replica = Replicas ? Replicas->Find(IrisHandle) : nullptr;
    if (!Replica || !Replica->IsValid())
    {
        return NullOpt;
    }
    return TNonNullPtr<managed_with_net_relevancy>{Replica->Get()};
}

void managed_with_net_relevancy::AsyncStopIrisReplication()
{
    // Iris's asynchronous end of replication: the object leaves every connection's scope while it still
    // resolves (an ordinary scope-out per client, replica destroyed), and the handle is freed later with
    // no further notification.
    TSet<FVersePredictsNode> WasInScopeFor = RelevantForNode;
    for (FVersePredictsNode Node : WasInScopeFor)
    {
        SetIrisScopeForClient(false, Node.Value);
        NotifyIrisScopeChangedForClient(Node.Value);
    }
    IrisHandle = 0;
}

void managed_with_net_relevancy::RetireIrisHandle()
{
    // Iris's immediate end of replication: the handle is gone at once.
    const int64 RetiredHandle = IrisHandle;
    IrisHandle = 0;
    const TSet<FVersePredictsNode> WasInScopeFor = MoveTemp(RelevantForNode);
    RelevantForNode.Reset();

    for (FVersePredictsNode Node : WasInScopeFor)
    {
        DestroyClientReplica(Node, RetiredHandle);
        if (bDeferIrisRetireNotifications)
        {
            DeferredIrisRetireNotifications.Add(RetiredHandle);
        }
        else
        {
            VersePredicts().DebugNotifyIrisScopeOutUnresolved(uint64(RetiredHandle));
        }
    }
}

void managed_with_net_relevancy::RetireAndReassignSameIrisHandle()
{
    // Models Iris static handle reuse across same-frame remove + same-parent re-add: the old internal
    // index leaves scope unresolved under Handle while the new live incarnation keeps the same Handle value.
    const int64 ReusedHandle = IrisHandle;
    RetireIrisHandle();
    IrisHandle = ReusedHandle;
}
#endif

void managed_with_net_relevancy::AssignIrisHandle()
{
    IrisHandle = ++NextIrisHandle;
}

#if WITH_ENGINE
int64 managed_with_net_relevancy::RelevancyFollowerCount()
{
    RaiseUnavailableWithEngine(TEXT("RelevancyFollowerCount"));
    return 0;
}
#else
int64 managed_with_net_relevancy::RelevancyFollowerCount() { return VersePredicts().DebugNumRelevancyFollowers(this); }
#endif

TOptional<FVerseValue> func_listener_test_class::FireSelfAt(int64 Index) const
{
    if (Index < 0 || Index >= int64(Fires.Num()))
    {
        return NullOpt;
    }
    UObject* Obj = Fires[int32(Index)].SelfObject.Get();
    if (!Obj)
    {
        return NullOpt;
    }
    return FVerseValue{TObjectPtr<UObject>{Obj}};
}

TOptional<int64> func_listener_test_class::FireFuncIDAt(int64 Index) const
{
    if (Index < 0 || Index >= int64(Fires.Num()))
    {
        return NullOpt;
    }
    return int64(Fires[int32(Index)].FuncCellID.Value);
}

int64 func_listener_test_class::CurrentEnumeratedCount()
{
    IVersePredictsModule& Predicts = VersePredicts();
    FVersePredictsNode Node;
    const FVersePredictsID Context = Predicts.ObjectIdOf(Event.Get(), &Node);
    int64 Count = 0;
    Predicts.ClientForEachPredictsFuncInContext(Node, Context, [&Count](UObject*)
    {
        ++Count;
    });
    return Count;
}

void func_listener_test_class::StartListening()
{
    FClientOnPredictsFuncRegistered Delegate =
        FClientOnPredictsFuncRegistered::CreateWeakLambda(this, [this](const FPredictsFuncRegistration& Reg) {
            Fires.Add({Reg.FuncCellID, TWeakObjectPtr<UObject>{Reg.SelfObject}});
        });
    ListenerHandle = VersePredicts().ClientAddPredictsFuncRegistrationListener(Event.Get(), ::MoveTemp(Delegate));
}

void func_listener_test_class::StopListening()
{
    VersePredicts().ClientRemovePredictsFuncRegistrationListener(Event.Get(), ListenerHandle);
    ListenerHandle = {};
}

namespace TestPredictsManagedObjects {
static bool bClientPretendManagedObjectsHaventReplicatedYet;
static some_managed_class* SomeManagedObject;
static TArray<func_listener_test_class*> FuncListenerTestObjects_Server;
static TMap<FVersePredictsNode, TMap<int32, func_listener_test_class*>> FuncListenerTestObjects_Client;
void ClientCallPredictsReplicationRetryFunc() { VersePredicts().DebugCallPendingTickFunctions(); }

#if WITH_ENGINE
void ClientDiscardPendingPayload()
{
    RaiseUnavailableWithEngine(TEXT("ClientDiscardPendingPayload"));
}
#else
void ClientDiscardPendingPayload()
{
    VersePredicts().DebugClientReceiveInvalidPacket();
}
#endif

void ServerAddEventTrigger(const FVerseValue& Root, const FVerseValue& Event)
{
    VersePredicts().ServerAddEventTriggers(nullptr, Root.AsUObjectChecked(), {Event.AsUObjectChecked()});
}

void ServerAddExtraRoot(const FVerseValue& Object)
{
    VersePredicts().ServerAddExtraRoot(nullptr, Object.AsUObjectChecked());
}

bool RunPendingTickFunctions()
{
    return VersePredicts().DebugCallPendingTickFunctions();
}

bool ClientIsBoundObjectUsable(const FVerseValue& Object)
{
    return VersePredicts().IsBoundClientObjectUsable(Object.AsUObjectChecked());
}

#if WITH_ENGINE
void ClientAssertNoStagedFields(bool bExpectPendingPayload)
{
    RaiseUnavailableWithEngine(TEXT("ClientAssertNoStagedFields"));
}
#else
void ClientAssertNoStagedFields(bool bExpectPendingPayload)
{
    VersePredicts().DebugClientAssertNoStagedFields(FVersePredictsNode{Verse::Predicts::Testing::NodeID}, bExpectPendingPayload);
}
#endif

bool ClientIsObjectValid(const FVerseValue& Object)
{
    check(VersePredicts().IsRunningInClientPredictsContext());
    return !VersePredicts().ClientShouldAbortOnAccessOf(Object.AsUObjectChecked());
}

#if WITH_ENGINE
void ClientTestAsyncClassLoading()
{
    RaiseUnavailableWithEngine(TEXT("ClientTestAsyncClassLoading"));
}
#else
void ClientTestAsyncClassLoading()
{
    // The async loader defers requests in active transactions.
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        IVersePredictsModule& Predicts = VersePredicts();
        UClass* Class = some_managed_class::StaticClass();
        const FString ClassPath{Class->GetPathName()};
        int32 PendingLoadCount = 0;
        checkf(!Predicts.DebugCallPendingTickFunctions(), TEXT("Unexpected initial payload retry"));
        checkf(Predicts.DebugClientTryLoadClass(ClassPath, &PendingLoadCount) == Class && PendingLoadCount == 0,
            TEXT("Initial class lookup failed; pending packages: %d"), PendingLoadCount);

        {
            Class->SetInternalFlags(EInternalObjectFlags_AsyncLoading);
            ON_SCOPE_EXIT
            {
                Class->ClearInternalFlags(EInternalObjectFlags_AsyncLoading);
            };

            for (int32 AttemptIndex = 0; AttemptIndex < 8; ++AttemptIndex)
            {
                checkf(!Predicts.DebugClientTryLoadClass(ClassPath, &PendingLoadCount) && PendingLoadCount == 1,
                    TEXT("Async class lookup attempt %d failed; pending packages: %d"), AttemptIndex, PendingLoadCount);
            }
        }

        checkf(Predicts.DebugClientTryLoadClass(ClassPath) == Class, TEXT("Loaded class lookup failed"));
        FlushAsyncLoading();
        checkf(Predicts.DebugClientTryLoadClass(ClassPath, &PendingLoadCount) == Class && PendingLoadCount == 0,
            TEXT("Class load completion failed; pending packages: %d"), PendingLoadCount);
        checkf(!Predicts.DebugCallPendingTickFunctions(), TEXT("Class load completion scheduled a payload retry"));

        Predicts.DebugClientCompleteClassPackageLoad(ClassPath);
        checkf(!Predicts.DebugCallPendingTickFunctions(), TEXT("Successful class load scheduled a payload retry"));

        UPackage* ReadinessPackage = CreatePackage(TEXT("/PredictsAsyncLoadTests/Readiness"));
        TStrongObjectPtr<UClass> ReadinessClass{NewObject<UClass>(ReadinessPackage,
            MakeUniqueObjectName(ReadinessPackage, UClass::StaticClass(), TEXT("ReadinessClass")))};
        TStrongObjectPtr<UObjectRedirector> ClassRedirector{NewObject<UObjectRedirector>(ReadinessPackage,
            MakeUniqueObjectName(ReadinessPackage, UObjectRedirector::StaticClass(), TEXT("ClassRedirector")))};
        ClassRedirector->DestinationObject = ReadinessClass.Get();

        const EObjectFlags PendingLoadFlags[]{RF_NeedLoad, RF_NeedPostLoad, RF_NeedPostLoadSubobjects, RF_WillBeLoaded};
        UObject* const LoadTargets[]{ReadinessClass.Get(), ClassRedirector.Get()};
        for (UObject* LoadTarget : LoadTargets)
        {
            const FString LoadTargetPath{LoadTarget->GetPathName()};
            for (EObjectFlags PendingLoadFlag : PendingLoadFlags)
            {
                LoadTarget->SetFlags(PendingLoadFlag);
                ON_SCOPE_EXIT
                {
                    LoadTarget->ClearFlags(PendingLoadFlag);
                };
                checkf(!Predicts.DebugClientTryLoadClass(LoadTargetPath, &PendingLoadCount) && PendingLoadCount == 1,
                    TEXT("Class lookup accepted pending load flags: %s (flags: 0x%x; pending packages: %d)"),
                    *LoadTargetPath, static_cast<uint32>(PendingLoadFlag), PendingLoadCount);
            }
            checkf(Predicts.DebugClientTryLoadClass(LoadTargetPath) == ReadinessClass.Get(),
                TEXT("Class lookup failed after clearing pending load flags: %s"), *LoadTargetPath);
        }
        FlushAsyncLoading();
        checkf(Predicts.DebugClientTryLoadClass(ClassPath, &PendingLoadCount) == Class && PendingLoadCount == 0,
            TEXT("Class readiness load requests did not complete; pending packages: %d"), PendingLoadCount);

        const FString MissingClassPath{TEXT("/PredictsAsyncLoadTests/MissingClass.MissingClass")};
        for (int32 AttemptIndex = 0; AttemptIndex < 8; ++AttemptIndex)
        {
            checkf(!Predicts.DebugClientTryLoadClass(MissingClassPath, &PendingLoadCount) && PendingLoadCount == 1,
                TEXT("Missing class lookup attempt %d failed; pending packages: %d"), AttemptIndex, PendingLoadCount);
        }

        FlushAsyncLoading();
        checkf(Predicts.DebugClientTryLoadClass(ClassPath, &PendingLoadCount) == Class && PendingLoadCount == 0,
            TEXT("Failed load completion failed; pending packages: %d"), PendingLoadCount);
        checkf(!Predicts.DebugCallPendingTickFunctions(), TEXT("Failed class load scheduled a payload retry"));
        checkf(!Predicts.DebugClientTryLoadClass(MissingClassPath, &PendingLoadCount) && PendingLoadCount == 1,
            TEXT("Failed load retry failed; pending packages: %d"), PendingLoadCount);

        // The synthetic payload needs both server and client in this process.
        if (!Verse::Predicts::Testing::IsFrankenClient())
        {
            Predicts.DebugNetModeOverrideServer();
            Setup();
            SomeManagedObject = NewObject<some_managed_class>();
            const FVersePredictsID ObjectID = Predicts.ServerRegisterObject(nullptr, SomeManagedObject);
            checkf(ObjectID.IsValid(), TEXT("Stale retry test object registration failed"));
            bClientPretendManagedObjectsHaventReplicatedYet = true;
            Predicts.DebugReplicateToClients();

            Predicts.DebugNetModeOverrideClient(1);
            bClientPretendManagedObjectsHaventReplicatedYet = false;
            Predicts.DebugClientMarkConnectionStale();
            checkf(Predicts.DebugCallPendingTickFunctions(), TEXT("Stale retry test did not schedule a retry"));
            checkf(!Predicts.DebugFindObjectWithID(ObjectID), TEXT("Stale connection resumed its queued payload"));
        }

        Predicts.ResetAllDataAndCallbacks();
        FlushAsyncLoading();
    });
}
#endif

static TWeakObjectPtr<UClass> PinTestClass;
static FString PinTestClassPath;

void ClientPinTestCreateClass()
{
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        UPackage* Package = CreatePackage(TEXT("/PredictsClassPinTests/PinnedClass"));
        UClass* Class = NewObject<UClass>(Package, MakeUniqueObjectName(Package, UClass::StaticClass(), TEXT("PinnedClass")));
        PinTestClass = Class;
        PinTestClassPath = Class->GetPathName();
    });
}

void ClientPinTestResolveClass()
{
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        checkf(VersePredicts().DebugClientTryLoadClass(PinTestClassPath) == PinTestClass.Get(),
            TEXT("Class lookup failed: %s"), *PinTestClassPath);
    });
}

void ClientPinTestCompleteClassLoad()
{
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        VersePredicts().DebugClientCompleteClassPackageLoad(PinTestClassPath);
    });
}

bool ClientPinTestIsClassAlive()
{
    return PinTestClass.IsValid();
}

static const TCHAR* const PinTestMountRoot = TEXT("/PredictsClassPinTests/");

static FString PinTestContentPath()
{
    return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("PredictsClassPinTests/"));
}

void ClientPinTestMountContent()
{
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        FPackageName::RegisterMountPoint(PinTestMountRoot, PinTestContentPath());
    });
}

void ClientPinTestDismountContent()
{
    AutoRTFM::OnCommit<AutoRTFM::EOpenBehavior::SameAsClosed>([]
    {
        FPackageName::UnRegisterMountPoint(PinTestMountRoot, PinTestContentPath());
    });
}

#if WITH_ENGINE
void Setup()
{
    RaiseUnavailableWithEngine(TEXT("Setup"));
}
#else
void Setup()
{
    bClientPretendManagedObjectsHaventReplicatedYet = false;
    SomeManagedObject = nullptr;
    IrisReplicas_Client = {};
    StableObjects_Client = {};
    SomeManagedObjectWithNetRelevancy_Server = nullptr;
    NextRelevancyFollowerIndex = 0;
    NextStableIndex = 0;
    NextIrisHandle = 0;
    bDeferIrisRetireNotifications = false;
    DeferredIrisRetireNotifications.Reset();
    bDeferClientIrisReplicaChanges = false;
    DeferredClientIrisReplicaChanges.Reset();
    bClientKeepsReplicaAcrossHandles = false;
    bClientSkipMarkGarbageOnDetach = false;
    bClientUseDedicatedReplicaOuter = false;
    ClientWeakWatch.Reset();
    KeptReplicas_Client.Reset();
    RelevancyFollowers_Client.Reset();
    FuncListenerTestObjects_Server = {};
    FuncListenerTestObjects_Client = {};

    IVersePredictsModule& Predicts = VersePredicts();
    Predicts.DebugIsObjectRelevantForClient = [](UObject* Source, FVersePredictsNode ClientNode) {
        const managed_with_net_relevancy* Managed = Cast<managed_with_net_relevancy>(Source);
        return Managed && Managed->RelevantForNode.Contains(ClientNode);
    };
    Predicts.DebugGetIrisHandle = [](UObject* Source) -> uint64 {
        const managed_with_net_relevancy* Managed = Cast<managed_with_net_relevancy>(Source);
        return Managed ? uint64(Managed->IrisHandle) : 0;
    };

    static const TCHAR* SomeManagedObjectID_1 = TEXT("some_managed_obj_1");
    Predicts.WithManagedObjectHandler(
        TEXT("TestPredictsManagedObjects_1"), [&](FVersePredictsManagedObjectHandler& Handler) {
            Handler.ServerClaimObject = [](UObject* Obj) -> bool { return !!Cast<some_managed_class>(Obj); };

            Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info) {
                check(Obj == SomeManagedObject);
                FString ObjectID{SomeManagedObjectID_1};
                Info.ManagedID << ObjectID;
            };

            Handler.ClientFindObjectWithID = [&](FVersePredictsManagedObjectClient& Info) -> UObject* {
                if (bClientPretendManagedObjectsHaventReplicatedYet)
                {
                    return nullptr;
                }

                FString ManagedID;
                Info.ManagedID << ManagedID;
                if (ManagedID == SomeManagedObjectID_1)
                {
                    if (!SomeManagedObject->PredictsNode.IsValid())
                    {
                        SomeManagedObject->PredictsNode = Info.Node;
                    }
                    return SomeManagedObject;
                }

                return nullptr;
            };
        });

    static const TCHAR* SomeManagedObjectID_2 = TEXT("some_managed_obj_2");
    Predicts.WithManagedObjectHandler(
        TEXT("TestPredictsManagedObjects_2"), [&](FVersePredictsManagedObjectHandler& Handler) {
            Handler.ServerClaimObject = [](UObject* Obj) -> bool { return !!Cast<managed_with_setobjectid>(Obj); };

            Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info) {
                auto* SomeManagedObj = Cast<managed_with_setobjectid>(Obj);
                check(SomeManagedObj);
                FString ObjectID{SomeManagedObjectID_2};
                Info.ManagedID << ObjectID;
            };

            Handler.ClientSetObjectID = [&](UObject* InObj, FVersePredictsManagedObjectClient& Info) {
                FString ManagedID;
                Info.ManagedID << ManagedID;

                ULANG_ENSURE(ManagedID == SomeManagedObjectID_2);
                managed_with_setobjectid* Obj = CastChecked<managed_with_setobjectid>(InObj);

                // by the time this native handler is invoked by predicts-core, the objects'
                // <predicts> fields must have been initialized
                if (ULANG_ENSURE(Obj->Event.Get().IsInitialized()))
                {
                    // the value of this field is returned by GetSecretInt() and is compared to 23
                    // in the unit test; this is how we actually make sure that `SetObjectID` (this
                    // function) was invoked at all
                    Obj->SecretInt = 23;
                }
            };
        });

    static const TCHAR* SomeManagedObjectID_3 = TEXT("some_managed_obj_3");
    Predicts.WithManagedObjectHandler(
        TEXT("TestPredictsManagedObjects_3"), [&](FVersePredictsManagedObjectHandler& Handler) {
            Handler.ServerClaimObject = [](UObject* Obj) -> bool { return !!Cast<managed_with_net_relevancy>(Obj); };

            // The identity of a tracked object carries the handle it is built from (the object's own, or
            // its relevancy source's), as the engine handlers' does. An AlwaysRelevant object is named by
            // its StableIndex instead, as a stable-named object is by its path.
            Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info) {
                FString ObjectID{SomeManagedObjectID_3};
                const managed_with_net_relevancy* Managed{CastChecked<managed_with_net_relevancy>(Obj)};
                int32 FollowerIndex{INDEX_NONE};
                int64 Handle{0};
                int32 StableIndex{INDEX_NONE};
                if (Managed->bAlwaysRelevant)
                {
                    StableIndex = Managed->StableIndex;
                }
                else
                {
                    const managed_with_net_relevancy* Source{Managed->RelevancySource.Get()};
                    FollowerIndex = Managed->FollowerIndex;
                    Handle = (Source ? Source : Managed)->IrisHandle;
                    // A header is first sent to a client the object is relevant for, and a tracked object is
                    // relevant only while its source replicates.
                    check(Handle != 0);
                }
                Info.ManagedID << ObjectID << FollowerIndex << Handle << StableIndex;
            };

            Handler.ServerGetIrisRelevancyInfo = [](UObject* Obj) -> FIrisRelevancyInfo {
                const managed_with_net_relevancy* Managed{CastChecked<managed_with_net_relevancy>(Obj)};
                if (Managed->bIrisRelevancyPending)
                {
                    return {FIrisRelevancyInfo::EStatus::Pending};
                }
                if (Managed->bAlwaysRelevant)
                {
                    return {FIrisRelevancyInfo::EStatus::AlwaysRelevant};
                }
                if (Managed->bNeverRelevant)
                {
                    return {FIrisRelevancyInfo::EStatus::NeverRelevant};
                }

                managed_with_net_relevancy* Source{Managed->RelevancySource.Get()};
                if (Managed->FollowerIndex != INDEX_NONE && !Source)
                {
                    return {FIrisRelevancyInfo::EStatus::NeverRelevant};
                }
                const managed_with_net_relevancy* RelevancyObject{Source ? Source : Managed};
                if (RelevancyObject->bIrisRelevancyPending)
                {
                    return {FIrisRelevancyInfo::EStatus::Pending};
                }
                return {FIrisRelevancyInfo::EStatus::Tracked, Source};
            };

            Handler.ClientFindObjectWithID = [&](FVersePredictsManagedObjectClient& Info) -> UObject* {
                if (bClientPretendManagedObjectsHaventReplicatedYet)
                {
                    return nullptr;
                }

                FString ManagedID;
                Info.ManagedID << ManagedID;
                if (ManagedID == SomeManagedObjectID_3)
                {
                    int32 FollowerIndex{INDEX_NONE};
                    int64 Handle{0};
                    int32 StableIndex{INDEX_NONE};
                    Info.ManagedID << FollowerIndex << Handle << StableIndex;

                    if (StableIndex != INDEX_NONE)
                    {
                        return FindOrAddStableClientObject(Info.Node, StableIndex);
                    }

                    // The identity names its source by handle; a handle this client has no replica for
                    // can't be resolved, as with Iris.
                    const FClientReplica* SourceReplica =
                        IrisReplicas_Client.FindOrAdd(Info.Node).Find(Handle);
                    if (!SourceReplica || !SourceReplica->IsValid())
                    {
                        return nullptr;
                    }

                    if (FollowerIndex != INDEX_NONE)
                    {
                        TWeakObjectPtr<managed_with_net_relevancy>& Entry =
                            RelevancyFollowers_Client.FindOrAdd(Info.Node).FindOrAdd(TPair<int64, int32>{Handle, FollowerIndex});
                        if (!Entry.IsValid())
                        {
                            managed_with_net_relevancy* Follower = NewClientObject(Info.Node);
                            Follower->FollowerIndex = FollowerIndex;
                            Entry = Follower;
                        }
                        return Entry.Get();
                    }
                    return SourceReplica->Get();
                }

                return nullptr;
            };

            Handler.ClientSetObjectID = [](UObject* Obj, FVersePredictsManagedObjectClient&) {
                ++CastChecked<managed_with_net_relevancy>(Obj)->ClientSetObjectIDCount;
            };

            Handler.ClientIsObjectValid = [&](const UObject* Obj, FVersePredictsManagedObjectClient& Info) -> bool {
                const managed_with_net_relevancy* Managed = CastChecked<managed_with_net_relevancy>(Obj);
                if (!Managed->bClientHandlerValid)
                {
                    return false;
                }
                if (Managed->FollowerIndex != INDEX_NONE)
                {
                    // A follower is valid while the server's relevancy for it holds. Predicts has no ID to look that up
                    // by until the follower's payload commits, and asks about a follower before then only while its
                    // header is relevant.
                    return !VersePredicts().IsClientObject(Obj) || VersePredicts().DebugClientIsObjectRelevant(Obj);
                }
                // A replica is valid for as long as it exists, as the engine handlers judge it; the caller
                // has already checked IsValid(Obj).
                return true;
            };
        });

    Predicts.WithManagedObjectHandler(
        TEXT("TestPredictsManagedObjects_FuncListener"), [&](FVersePredictsManagedObjectHandler& Handler) {
            Handler.ServerClaimObject = [](UObject* Obj) -> bool { return !!Cast<func_listener_test_class>(Obj); };

            Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info) {
                int32 Index = FuncListenerTestObjects_Server.Find(Cast<func_listener_test_class>(Obj));
                check(Index != INDEX_NONE);
                Info.ManagedID << Index;
            };

            Handler.ClientFindObjectWithID = [&](FVersePredictsManagedObjectClient& Info) -> UObject* {
                int32 Index{0};
                Info.ManagedID << Index;
                TMap<int32, func_listener_test_class*>& ClientMap = FuncListenerTestObjects_Client.FindOrAdd(Info.Node);
                func_listener_test_class*& Slot = ClientMap.FindOrAdd(Index);
                if (!Slot)
                {
                    TGuardValue NodeIDGuard{Verse::Predicts::Testing::NodeID, Info.Node.Value};
                    Slot = NewObject<func_listener_test_class>();
                }
                return Slot;
            };

            // StartListening must run post-field-apply so Event.Get() is the replicated shell.
            Handler.ClientSetObjectID = [](UObject* InObj, FVersePredictsManagedObjectClient& Info) {
                TGuardValue NodeIDGuard{Verse::Predicts::Testing::NodeID, Info.Node.Value};
                CastChecked<func_listener_test_class>(InObj)->StartListening();
            };
        });
}
#endif

TNonNullPtr<managed_with_net_relevancy> ServerMakeManagedObjectWithNetRelevancy()
{
    ULANG_ASSERT(!SomeManagedObjectWithNetRelevancy_Server);
    SomeManagedObjectWithNetRelevancy_Server = NewObject<managed_with_net_relevancy>();
    SomeManagedObjectWithNetRelevancy_Server->StableIndex = NextStableIndex++;
    SomeManagedObjectWithNetRelevancy_Server->AssignIrisHandle();
    return SomeManagedObjectWithNetRelevancy_Server;
}

TNonNullPtr<managed_with_net_relevancy> ServerMakeRelevancyFollower(TNonNullPtr<managed_with_net_relevancy> Source)
{
    managed_with_net_relevancy* Follower = NewObject<managed_with_net_relevancy>();
    Follower->RelevancySource = Source.Get();
    Follower->FollowerIndex = NextRelevancyFollowerIndex++;
    Follower->StableIndex = NextStableIndex++;
    // A follower may itself be Iris-replicated and be another follower's source.
    Follower->AssignIrisHandle();
    return Follower;
}

#if WITH_ENGINE
int64 RelevancySourceCount()
{
    RaiseUnavailableWithEngine(TEXT("RelevancySourceCount"));
    return 0;
}
#else
int64 RelevancySourceCount() { return VersePredicts().DebugNumRelevancySources(); }
#endif

#if WITH_ENGINE
int64 ClientLiveFollowerCount()
{
    RaiseUnavailableWithEngine(TEXT("ClientLiveFollowerCount"));
    return 0;
}

int64 FuncCellID(int64 SubscriptionID)
{
    RaiseUnavailableWithEngine(TEXT("FuncCellID"));
    return 0;
}
#else
int64 ClientLiveFollowerCount()
{
    int64 Count = 0;
    const FVersePredictsNode Node{Verse::Predicts::Testing::NodeID};
    if (const TMap<TPair<int64, int32>, TWeakObjectPtr<managed_with_net_relevancy>>* Followers = RelevancyFollowers_Client.Find(Node))
    {
        for (const auto& [Key, Follower] : *Followers)
        {
            if (Follower.IsValid())
            {
                ++Count;
            }
        }
    }
    return Count;
}

int64 FuncCellID(int64 SubscriptionID)
{
    return int64(VersePredicts().DebugServerFuncCellID(FVersePredictsID{SubscriptionID}).Value);
}
#endif

void DeferIrisRetireNotifications(bool bDefer) { bDeferIrisRetireNotifications = bDefer; }

void DeferClientIrisReplicaChanges(bool bDefer) { bDeferClientIrisReplicaChanges = bDefer; }

void ClientKeepReplicaAcrossHandles(bool bKeep) { bClientKeepsReplicaAcrossHandles = bKeep; }

void ClientSkipMarkGarbageOnDetach(bool bSkip) { bClientSkipMarkGarbageOnDetach = bSkip; }

void ClientUseDedicatedReplicaOuter(bool bUseOuter) { bClientUseDedicatedReplicaOuter = bUseOuter; }

void ClientMarkOuterAsGarbage(const FVerseValue& Object)
{
    UObject* Obj = Object.AsUObjectChecked();
    UObject* Outer = Obj->GetOuter();
    check(Outer && Outer != GetTransientPackage());
    Outer->MarkAsGarbage();
}

void ClientRecordWeakWatch(const FVerseValue& Object)
{
    ClientWeakWatch = Object.AsUObjectChecked();
}

bool ClientIsWeakWatchAlive()
{
    return ClientWeakWatch.IsValid();
}

void ApplyDeferredClientIrisReplicaChanges()
{
    // A held-back change is applied now even while further changes are still being held back.
    TGuardValue<bool> DeferGuard{bDeferClientIrisReplicaChanges, false};
    TArray<TFunction<void()>> Pending = MoveTemp(DeferredClientIrisReplicaChanges);
    for (TFunction<void()>& Change : Pending)
    {
        Change();
    }
}

#if WITH_ENGINE
void DeliverIrisRetireNotifications()
{
    RaiseUnavailableWithEngine(TEXT("DeliverIrisRetireNotifications"));
}
#else
void DeliverIrisRetireNotifications()
{
    TArray<int64> Pending = MoveTemp(DeferredIrisRetireNotifications);
    for (int64 Handle : Pending)
    {
        VersePredicts().DebugNotifyIrisScopeOutUnresolved(uint64(Handle));
    }
}
#endif

// The property of `Class`, or of one of its super classes, that Verse calls `VerseName`.
static FProperty* FindPropertyByVerseName(const UClass* Class, const FString& VerseName)
{
    for (TFieldIterator<FProperty> It{Class}; It; ++It)
    {
        if (Verse::Names::UEPropToVerseName(It->GetFName()).Equals(VerseName, ESearchCase::CaseSensitive))
        {
            return *It;
        }
    }
    return nullptr;
}

bool RegisterNativeField(const FVerseValue& Obj, const verse::string& FieldName)
{
    UClass* Class = Obj.AsUObjectChecked()->GetClass();
    const FString VerseName{UTF8_TO_TCHAR(*FieldName)};
    const FAnsiString Name{StringCast<ANSICHAR>(*FieldName).Get()};
    const FProperty* Property = FindPropertyByVerseName(Class, VerseName);
    // on the class that declares the field, so an object of a derived class finds it through its super class.
    // the module takes any name: a field the class does not have goes in under its Verse name, which no property carries
    VersePredicts().RegisterNativeReplicatedField(
        Property ? Property->GetOwnerClass() : Class, Name, Property ? Property->GetFName() : FName{*VerseName});
    return VersePredicts().FindNativeReplicatedField(Class, Name) != nullptr;
}

bool IsNativeFieldRoot(const FVerseValue& Obj) { return VersePredicts().DebugIsNativeFieldRoot(Obj.AsUObjectChecked()); }

static FDelegateHandle NativeFieldClaimHandle;
static FString NativeFieldClaimedName;
static FString NativeFieldMirrorName;
static int64 NumNativeFieldClaims;

// The claiming listener: a received `NativeFieldClaimedName` goes into the object's `NativeFieldMirrorName` field instead.
// A function of its own, since a lambda written inside UE_AUTORTFM_OPEN has no closed variant for a transaction to call.
static void ClaimNativeField(const UObject*, UObject& Object, TArrayView<FPredictsReceivedField> Fields, uint64)
{
    for (FPredictsReceivedField& Field : Fields)
    {
        if (!Field.Property || !Field.Value
            || !Verse::Names::UEPropToVerseName(Field.Property->GetFName()).Equals(NativeFieldClaimedName, ESearchCase::CaseSensitive))
        {
            continue;
        }
        const FProperty* Mirror = FindPropertyByVerseName(Object.GetClass(), NativeFieldMirrorName);
        if (Mirror && Mirror->SameType(Field.Property))
        {
            Mirror->CopyCompleteValue(Mirror->ContainerPtrToValuePtr<void>(&Object), Field.Value);
            Field.bClaimed = true;
            ++NumNativeFieldClaims;
        }
    }
}

void ClientStopClaiming()
{
    UE_AUTORTFM_OPEN
    {
        IVersePredictsModule::ClientOnFieldsReceived.Remove(NativeFieldClaimHandle);
        NativeFieldClaimHandle.Reset();
    };
}

void ClientClaimFieldInto(const verse::string& FieldName, const verse::string& MirrorName)
{
    ClientStopClaiming();
    NativeFieldClaimedName = UTF8_TO_TCHAR(*FieldName);
    NativeFieldMirrorName = UTF8_TO_TCHAR(*MirrorName);
    NumNativeFieldClaims = 0;
    UE_AUTORTFM_OPEN
    {
        NativeFieldClaimHandle = IVersePredictsModule::ClientOnFieldsReceived.AddStatic(&ClaimNativeField);
    };
}

int64 ClientClaimedCount() { return NumNativeFieldClaims; }

TNonNullPtr<some_managed_class> ServerMakeManagedObject()
{
    ULANG_ASSERT(!SomeManagedObject);
    SomeManagedObject = NewObject<some_managed_class>();
    return SomeManagedObject;
}

TNonNullPtr<func_listener_test_class> ServerMakeFuncListenerTestObject()
{
    func_listener_test_class* NewTestObject = NewObject<func_listener_test_class>();
    FuncListenerTestObjects_Server.Add(NewTestObject);
    return NewTestObject;
}

void ClientPretendManagedObjectsHaventReplicatedYet(bool Value)
{
    bClientPretendManagedObjectsHaventReplicatedYet = Value;
}

void ClientPretendManagedClassIsLoading(bool bLoading)
{
    AutoRTFM::Open([bLoading]
    {
        UClass* Class = some_managed_class::StaticClass();
        if (bLoading)
        {
            Class->SetInternalFlags(EInternalObjectFlags_AsyncLoading);
        }
        else
        {
            Class->ClearInternalFlags(EInternalObjectFlags_AsyncLoading);
        }
    });
}
}

namespace TestPredictsPredictedBool {
TNonNullPtr<predicted_bool_test_class> ServerMakePredictedBoolTestObject()
{
    return NewObject<predicted_bool_test_class>();
}
}

namespace TestPredictsNativeCompatibility {
struct FReportedRuntimeErrors
{
    int64 Count = 0;
    Verse::ERuntimeDiagnostic LastDiagnostic{};
};
static FReportedRuntimeErrors ReportedRuntimeErrors;

void ReplicateToClientsFromTicker()
{
#if WITH_ENGINE
    RaiseUnavailableWithEngine(TEXT("ReplicateToClientsFromTicker"));
#else
    // The engine replicates from FTSTicker, which runs after Verse content scopes have ended and outside any
    // transaction. The harness's equivalent is the moment the root content scope of this tick is popped.
    AutoRTFM::OnCommit([]
    {
        verse::FContentScopeGuard::OnInactive([]
        {
            check(!verse::FContentScopeGuard::IsActive() && !AutoRTFM::IsTransactional());
            VersePredicts().DebugReplicateToClients();
        });
    });
#endif
}

void ResetRuntimeErrors()
{
    UE_AUTORTFM_OPEN
    {
        [[maybe_unused]] static const FDelegateHandle ObserverHandle{
            FVerseRuntimeErrorDelegates::OnVerseRuntimeError.AddLambda(
                [](const Verse::ERuntimeDiagnostic Diagnostic, const FText&, const FString&)
                {
                    ++ReportedRuntimeErrors.Count;
                    ReportedRuntimeErrors.LastDiagnostic = Diagnostic;
                })};

        ReportedRuntimeErrors = {};
    };
}

int64 GetRuntimeErrorCount()
{
    return ReportedRuntimeErrors.Count;
}

TOptional<verse::string> GetLastRuntimeErrorDiagnosticName()
{
    if (ReportedRuntimeErrors.Count == 0)
    {
        return NullOpt;
    }

    return verse::string{FString{Verse::GetRuntimeDiagnosticInfo(ReportedRuntimeErrors.LastDiagnostic).Name}};
}
}

namespace TestPredictsClientExecution {
void WaitInClientExecution(double Seconds)
{
    AutoRTFM::Open([Seconds]
    {
        check(VersePredicts().IsRunningInClientPredictsContext());
        FPlatformProcess::SleepNoStats(static_cast<float>(Seconds));
    });
}

void AdvanceClientExecutionTime(double Seconds)
{
#if WITH_ENGINE
    RaiseUnavailableWithEngine(TEXT("AdvanceClientExecutionTime"));
#else
    AutoRTFM::Open([Seconds]
    {
        check(VersePredicts().IsRunningInClientPredictsContext());
#if WITH_VERSE_BPVM
        verse::FScopedClientPredictsContext::DebugAdvanceExecutionTime(Seconds);
#endif
    });
#endif
}

void SignalEventOutsideContentScope(const FVerseValue& EventValue)
{
    UObject* EventObject = EventValue.AsUObjectChecked();
    TWeakObjectPtr<verse::event> WeakEvent = CastChecked<verse::event>(EventObject);
    AutoRTFM::OnCommit([WeakEvent]
    {
        verse::FContentScopeGuard::OnInactive([WeakEvent]
        {
            check(!verse::FContentScopeGuard::IsActive() && !AutoRTFM::IsTransactional());
            if (verse::event* Event = WeakEvent.Get())
            {
#if WITH_VERSE_BPVM && !WITH_ENGINE
                verse::FScopedClientPredictsContext::DebugRunWithZeroScriptTimerDepth([Event]
                {
                    Event->Signal(FVerseValue{FVerseValue::EConstruct::UninitializedValue});
                });
#else
                Event->Signal(FVerseValue{FVerseValue::EConstruct::UninitializedValue});
#endif
            }
        });
    });
}
}

namespace TestPredictsClientErrorReport {
static TOptional<FVersePredictsClientRuntimeError> LastClientErrorReport;

void ResetClientErrorReport()
{
    UE_AUTORTFM_OPEN
    {
        [[maybe_unused]] static const FDelegateHandle ObserverHandle{
            IVersePredictsModule::ServerOnPredictsClientRuntimeErrorReport.AddLambda(
                [](const FVersePredictsClientRuntimeError& Report) { LastClientErrorReport = Report; })};
    };

    LastClientErrorReport.Reset();
}

TOptional<verse::string> GetClientErrorReportDiagnosticName()
{
    if (!LastClientErrorReport.IsSet())
    {
        return NullOpt;
    }

    return verse::string{FString{Verse::GetRuntimeDiagnosticInfo(LastClientErrorReport->Diagnostic).Name}};
}

TOptional<verse::string> GetClientErrorReportMessage()
{
    if (!LastClientErrorReport.IsSet())
    {
        return NullOpt;
    }

    return verse::string{FString{LastClientErrorReport->Message}};
}

TOptional<EVerseTrue> ClientErrorReportCallstackContains(const verse::string& Text)
{
    if (!LastClientErrorReport.IsSet())
    {
        return NullOpt;
    }

    return FString{LastClientErrorReport->Callstack}.Contains(UTF8_TO_TCHAR(*Text))
               ? TOptional<EVerseTrue>{EVerseTrue::Value}
               : NullOpt;
}
}
}
