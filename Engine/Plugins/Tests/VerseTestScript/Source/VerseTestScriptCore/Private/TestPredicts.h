// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseTestScriptCmd.TestPredictsManagedObjects.func_listener_test_class.gen.h"
#include "VerseTestScriptCore.TestPredictsManagedObjects.gen.h"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.managed_with_net_relevancy.gen.h"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.managed_with_setobjectid.gen.h"
#include "VerseTestScriptCmd.TestPredictsManagedObjects.some_managed_class.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_class.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_subclass.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.compatible_native_subclass_of_incompatible.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.incompatible_native_class.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeCompatibility.incompatible_native_subclass.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeEvent.some_class.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeStruct.native_predicts_struct.gen.h"
#include "VerseTestScriptCmd.TestPredictsNativeStruct.native_predicts_struct_holder.gen.h"
#include "VerseTestScriptCore.TestPredictsPredictedBool.gen.h"
#include "VerseTestScriptCmd.TestPredictsPredictedBool.predicted_bool_test_class.gen.h"

#include "VerseEvent.h"
#include "VersePredicts.h"
#include "VersePredictsUtils.h"

namespace verse {
class some_managed_class : public UObject
{
    SOME_MANAGED_CLASS_BODY()

    TVal<int64> TestField3;

    void CheckContentScopeWorldContext()
    {
        ULANG_ASSERT(VersePredicts().IsRunningInClientPredictsContext());
        ULANG_ASSERT(FContentScopeGuard::GetActiveScope()->GetWorldContext() != nullptr);
    }

public:
    TVal<TNonNullPtr<subscribable_event_intrnl>> NativeEvent{EDefaultConstructNonNullPtr::UnsafeDoNotUse};

    FVersePredictsNode PredictsNode;
};

class some_class : public UObject
{
    SOME_CLASS_BODY()

    TVal<TNonNullPtr<subscribable_event_intrnl>> SomeEvent{EDefaultConstructNonNullPtr::UnsafeDoNotUse};

    void NativeSignalSomeEvent(int64 Value) { SomeEvent->Signal(FVerseValue{Value}); }

    int64 GetSomeEventSubscriptionCount() { return SomeEvent->GetSubscriptionCount(); }
};

class managed_with_setobjectid : public UObject
{
    MANAGED_WITH_SETOBJECTID_BODY()

public:
    TVal<TNonNullPtr<subscribable_event_intrnl>> Event{EDefaultConstructNonNullPtr::UnsafeDoNotUse};

    int64 GetSecretInt() const { return SecretInt; }

    int SecretInt{0};
};

class managed_with_net_relevancy : public UObject
{
    MANAGED_WITH_NET_RELEVANCY_BODY()

public:
    void SetNetRelevantForClient(bool bRelevant, int64 ClientID);
    void SetIrisScopeForClient(bool bRelevant, int64 ClientID);
    void NotifyIrisScopeChangedForClient(int64 ClientID);
    TOptional<TNonNullPtr<managed_with_net_relevancy>> ClientReplica() const;
    void SetClientHandlerValid(bool bValid) { bClientHandlerValid = bValid; }
    void SetIrisRelevancyPending(bool bPending) { bIrisRelevancyPending = bPending; }
    void SetAlwaysRelevant(bool bValue) { bAlwaysRelevant = bValue; }
    void SetNeverRelevant(bool bValue) { bNeverRelevant = bValue; }
    void AssignIrisHandle();
    void RetireIrisHandle();
    void RetireAndReassignSameIrisHandle();
    void AsyncStopIrisReplication();
    void CreateClientReplica(FVersePredictsNode Node, int64 Handle);
    void DestroyClientReplica(FVersePredictsNode Node, int64 Handle);
    static void DestroyClientReplicaNow(FVersePredictsNode Node, int64 Handle);
    void RegisterWithPredicts() { VersePredicts().ServerRegisterObject(nullptr, this); }
    void UnregisterFromPredicts() { VersePredicts().ServerUnregisterObject(this); }
    bool IsPredictsRegistered() const { return VersePredicts().IsObjectRegistered(this); }
    int64 RelevancyFollowerCount();
    int64 GetClientSetObjectIDCount() const { return ClientSetObjectIDCount; }

    void Crash();

    void SetYTo3() { Y.Set(3, this); }

    bool bClientHandlerValid{true};
    int64 ClientSetObjectIDCount{0};

    // Server: the clients whose Iris scope holds this object.
    TSet<FVersePredictsNode> RelevantForNode;
    TWeakObjectPtr<managed_with_net_relevancy> RelevancySource;
    int32 FollowerIndex{INDEX_NONE};
    // What the handler answers for this object instead of Tracked; Pending wins over the other two.
    bool bIrisRelevancyPending{false};
    bool bAlwaysRelevant{false};
    bool bNeverRelevant{false};
    // Server: the handle this object replicates under, 0 for none. Client replica: the handle it was
    // created under.
    int64 IrisHandle{0};
    // Server: the identity an AlwaysRelevant object is sent with; it does not depend on IrisHandle.
    // Client: set on the object such an identity resolves to, which outlives every handle.
    int32 StableIndex{INDEX_NONE};
    // Client: the server object whose Iris replica this is, independent of its current handle.
    TWeakObjectPtr<managed_with_net_relevancy> ReplicaOwner;
    verse::TPtr<int64> Y;
    verse::TPtr<int64> Plain;
    verse::TPtr<int64> Mirror;
};

class predicted_bool_test_class : public UObject
{
    PREDICTED_BOOL_TEST_CLASS_BODY()

public:
    predicted_bool_test_class() : bValue{MakeWeakObjectPtr(this), [this] { ++RollbackCount; }} {}

    void ServerSet(bool Value) { bValue.Set(Value); }
    void ClientSet(bool Value) { bValue.Set(Value); }
    void OnServerValueChanged(int64 NewServerEpoch) { bValue.OnServerValueChanged(NewServerEpoch); }

    bool GetValue() const { return bool{bValue}; }
    int64 GetEpoch() const { return bValue.GetEpoch(); }
    int64 GetServerEpoch() const { return bValue.GetServerEpoch(); }
    int64 GetRollbackCount() const { return RollbackCount; }

    void FirePendingTimers() { VersePredicts().DebugCallPendingTickFunctions(); }

private:
    FPredictedBool bValue;
    int32 RollbackCount{0};
};

class func_listener_test_class : public UObject
{
    FUNC_LISTENER_TEST_CLASS_BODY()

public:
    TVal<TNonNullPtr<subscribable_event_intrnl>> Event{EDefaultConstructNonNullPtr::UnsafeDoNotUse};

    // Verse-visible getters
    int64 FireCount() const { return Fires.Num(); }
    TOptional<FVerseValue> FireSelfAt(int64 Index) const;
    TOptional<int64> FireFuncIDAt(int64 Index) const;
    int64 SubscriptionCount() const { return Event->GetSubscriptionCount(); }
    int64 CurrentEnumeratedCount();

    // Internal: registers the func-registration listener on this client against `Event`.
    // Called from the managed handler's `ClientSetObjectID` thunk, which runs after
    // post-replication thunks have committed the Event shell into the field.
    void StartListening();

    // Verse-visible: tears down the listener installed by `StartListening`. After this,
    // further <predicts> func registrations against `Event` do not mutate `Fires`.
    void StopListening();

    struct FObservedFire
    {
        FVersePredictsID FuncCellID;
        TWeakObjectPtr<UObject> SelfObject;
    };
    TArray<FObservedFire> Fires;
    FDelegateHandle ListenerHandle;
};

struct native_predicts_struct
{
    NATIVE_PREDICTS_STRUCT_BODY()
    int64 Marked = 0;
    int64 Unmarked = 0;
};

class native_predicts_struct_holder : public UObject
{
    NATIVE_PREDICTS_STRUCT_HOLDER_BODY()

public:
    TPtr<native_predicts_struct> S;
    TPtr<native_predicts_struct> PlainS;
};

class compatible_native_class : public UObject
{
    COMPATIBLE_NATIVE_CLASS_BODY()
};

class compatible_native_subclass : public compatible_native_class
{
    COMPATIBLE_NATIVE_SUBCLASS_BODY()
};

class incompatible_native_subclass : public compatible_native_class
{
    INCOMPATIBLE_NATIVE_SUBCLASS_BODY()
};

class incompatible_native_class : public UObject
{
    INCOMPATIBLE_NATIVE_CLASS_BODY()
};

class compatible_native_subclass_of_incompatible : public incompatible_native_class
{
    COMPATIBLE_NATIVE_SUBCLASS_OF_INCOMPATIBLE_BODY()
};

}
