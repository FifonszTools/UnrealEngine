# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

TestPredictsManagedObjects<public> := module:
    some_managed_class<public><native> := class:
        Z<public><predicts>:int = 43

        # some unused fields to test codegen/vni/binding
        TestField1<predicts>:subscribable_event_intrnl(int) = subscribable_event_intrnl(int){}
        TestField2<predicts>:int = 3
        TestField3<predicts><native>:int = 4

        NativeEvent<epic_internal><predicts><native>:subscribable_event_intrnl(int) = subscribable_event_intrnl(int){}

        CheckContentScopeWorldContext<public><native>()<predicts>:void

    @predicts_compatible
    managed_with_setobjectid<public><native> := class:
        Event<predicts><native>:subscribable_event_intrnl(int) = subscribable_event_intrnl(int){}
        GetSecretInt<native><public>()<predicts>:int

    managed_with_net_relevancy<public><native> := class:
        SetNetRelevantForClient<public><native>(:logic, :int)<transacts>:void
        SetIrisScopeForClient<public><native>(:logic, :int)<transacts>:void
        NotifyIrisScopeChangedForClient<public><native>(:int)<transacts>:void
        # finds the current client's Iris replica without consulting Predicts bindings
        ClientReplica<public><native>()<transacts><decides>:managed_with_net_relevancy
        SetClientHandlerValid<public><native>(:logic)<transacts>:void
        SetIrisRelevancyPending<public><native>(:logic)<transacts>:void
        SetAlwaysRelevant<public><native>(:logic)<transacts>:void
        SetNeverRelevant<public><native>(:logic)<transacts>:void
        AssignIrisHandle<public><native>()<transacts>:void
        RetireIrisHandle<public><native>()<transacts>:void
        RetireAndReassignSameIrisHandle<public><native>()<transacts>:void
        AsyncStopIrisReplication<public><native>()<transacts>:void
        RegisterWithPredicts<public><native>()<transacts>:void
        UnregisterFromPredicts<public><native>()<transacts>:void
        IsPredictsRegistered<public><native>()<transacts>:logic
        RelevancyFollowerCount<public><native>()<transacts>:int
        GetClientSetObjectIDCount<public><native>()<transacts>:int
        Crash<public><native>()<predicts>:void
        SetYTo3<public><native>()<predicts>:void
        var Y<public><predicts><native>:int = 45

        # fields that are no <predicts> vars: native code can still send one with the payload once it
        # registered it (see RegisterNativeField)
        var Plain<public><native>:int = 0
        var Mirror<public><native>:int = 0

    func_listener_test_class<public><native> := class:
        Event<epic_internal><predicts><native>:subscribable_event_intrnl(int) = subscribable_event_intrnl(int){}
        FireCount<public><native>()<transacts>:int
        FireSelfAt<public><native>(Index:int)<transacts><decides>:any
        FireFuncIDAt<public><native>(Index:int)<transacts><decides>:int
        SubscriptionCount<public><native>()<transacts>:int
        CurrentEnumeratedCount<public><native>()<transacts>:int
        StopListening<public><native>()<transacts>:void

    Setup<public><native>()<transacts>:void

    ServerMakeManagedObject<public><native>()<transacts>:some_managed_class
    ServerMakeManagedObjectWithNetRelevancy<public><native>()<transacts>:managed_with_net_relevancy
    ServerMakeFuncListenerTestObject<public><native>()<transacts>:func_listener_test_class
    ServerMakeRelevancyFollower<public><native>(Source:managed_with_net_relevancy)<transacts>:managed_with_net_relevancy
    RelevancySourceCount<public><native>()<transacts>:int
    # how many followers' client objects the current client has: a follower's client object is created when
    # the client asks for it, whether or not predicts knows it yet
    ClientLiveFollowerCount<public><native>()<transacts>:int
    FuncCellID<public><native>(SubscriptionID:int)<transacts>:int
    DeferIrisRetireNotifications<public><native>(Defer:logic)<transacts>:void
    DeliverIrisRetireNotifications<public><native>()<transacts>:void
    DeferClientIrisReplicaChanges<public><native>(Defer:logic)<transacts>:void
    ApplyDeferredClientIrisReplicaChanges<public><native>()<transacts>:void
    # while set, a client keeps its replica object when the object's handle ends, and the replica under the
    # object's next handle is that same object
    ClientKeepReplicaAcrossHandles<public><native>(Keep:logic)<transacts>:void
    # while set, detaching a client replica removes it from IrisReplicas_Client without marking it garbage
    ClientSkipMarkGarbageOnDetach<public><native>(Skip:logic)<transacts>:void
    # while set, newly created client replicas get a dedicated non-package UObject outer
    ClientUseDedicatedReplicaOuter<public><native>(UseOuter:logic)<transacts>:void
    ClientMarkOuterAsGarbage<public><native>(Object:any)<transacts>:void
    ClientRecordWeakWatch<public><native>(Object:any)<transacts>:void
    ClientIsWeakWatchAlive<public><native>()<transacts>:logic

    # registers `FieldName` of `Obj`'s class with IVersePredictsModule::RegisterNativeReplicatedField,
    # and answers whether the module then finds a field under that name
    RegisterNativeField<public><native>(Obj:any, FieldName:string)<transacts>:logic
    # whether `Obj` is a root of the server's reachability walk through a native field
    IsNativeFieldRoot<public><native>(Obj:any)<transacts>:logic
    # from now on a client claims every received `FieldName` and copies its value into the receiving
    # object's `MirrorName` field, so the stock write leaves `FieldName` alone
    ClientClaimFieldInto<public><native>(FieldName:string, MirrorName:string)<transacts>:void
    ClientStopClaiming<public><native>()<transacts>:void
    ClientClaimedCount<public><native>()<transacts>:int

    ClientPretendManagedObjectsHaventReplicatedYet<public><native>(Pretend:logic)<transacts>:void
    ClientPretendManagedClassIsLoading<public><native>(Loading:logic)<transacts>:void
    ClientCallPredictsReplicationRetryFunc<public><native>()<transacts>:void
    ClientAssertNoStagedFields<public><native>(PayloadPending:logic)<transacts>:void
    # sends an invalid packet through the receiver, discarding pending data and stopping the connection
    ClientDiscardPendingPayload<public><native>()<transacts>:void
    ServerAddEventTrigger<public><native>(Root:any, Event:any)<transacts>:void
    ServerAddExtraRoot<public><native>(Object:any)<transacts>:void
    # Runs already queued tick work for the current node and reports whether there was any.
    RunPendingTickFunctions<public><native>()<transacts>:logic
    ClientIsBoundObjectUsable<public><native>(Object:any)<transacts>:logic
    # asks the public client access check from a client predicts context
    ClientIsObjectValid<public><native>(Object:any)<predicts>:logic
    ClientTestAsyncClassLoading<public><native>()<transacts>:void
    ClientPinTestCreateClass<public><native>()<transacts>:void
    ClientPinTestResolveClass<public><native>()<transacts>:void
    ClientPinTestCompleteClassLoad<public><native>()<transacts>:void
    ClientPinTestIsClassAlive<public><native>()<transacts>:logic
    ClientPinTestMountContent<public><native>()<transacts>:void
    ClientPinTestDismountContent<public><native>()<transacts>:void

TestPredictsNativeEvent<public> := module:
    @predicts_compatible
    some_class<public><native> := class:
        NativeSignalSomeEvent<public><native>(:int)<predicts>:void
        GetSomeEventSubscriptionCount<public><native>()<predicts>:int
        SomeEvent<epic_internal><predicts><native>:subscribable_event_intrnl(int) = subscribable_event_intrnl(int){}

TestPredictsPredictedBool<public> := module:
    # wraps a C++ FPredictedBool so unit tests can drive and inspect every state transition
    @predicts_compatible
    predicted_bool_test_class<public><native> := class:
        ServerSet<public><native>(:logic)<predicts>:void
        ClientSet<public><native>(:logic)<predicts>:void
        OnServerValueChanged<public><native>(:int)<predicts>:void
        GetValue<public><native>()<predicts>:logic
        GetEpoch<public><native>()<predicts>:int
        GetServerEpoch<public><native>()<predicts>:int
        GetRollbackCount<public><native>()<predicts>:int
        FirePendingTimers<public><native>()<predicts>:void

    ServerMakePredictedBoolTestObject<public><native>()<transacts>:predicted_bool_test_class

TestPredictsNativeStruct<public> := module:
    native_predicts_struct<public><native> := struct<computes>:
        Marked<public><native><predicts>:int = 0
        Unmarked<public><native>:int = 0

    @predicts_compatible
    native_predicts_struct_holder<public><native> := class:
        var S<public><predicts><native>:native_predicts_struct = native_predicts_struct{}
        # a field that is no <predicts> var, which the native field tests register and mark by hand
        var PlainS<public><native>:native_predicts_struct = native_predicts_struct{}

TestPredictsNativeCompatibility<public> := module:
    @predicts_compatible
    compatible_native_class<public><native> := class {}

    # Opted in, as is its native parent: replication sends it, also through a field typed as the parent.
    @predicts_compatible
    compatible_native_subclass<public><native> := class(compatible_native_class) {}

    # Not opted in, though its native parent is. A field typed as the parent can hold it; replication refuses it.
    incompatible_native_subclass<public><native> := class(compatible_native_class) {}

    incompatible_native_class<public><native> := class {}

    # Opted in, but its native parent is not: every native class in the hierarchy must opt in.
    @predicts_compatible
    compatible_native_subclass_of_incompatible<public><native> := class(incompatible_native_class) {}

    # Replicates to clients as the engine's replication ticker does: once the content scope running this tick ends,
    # outside any content scope and transaction. Yield the tick (NextTick) to let it run.
    ReplicateToClientsFromTicker<public><native>()<transacts>:void

    # Record the Verse runtime errors reported since the last reset. A block cannot otherwise see an error raised after
    # it has finished, such as one raised by the replication ticker.
    ResetRuntimeErrors<public><native>()<transacts>:void
    GetRuntimeErrorCount<public><native>()<transacts>:int
    # Fails if no runtime error was reported since the last reset.
    GetLastRuntimeErrorDiagnosticName<public><native>()<transacts><decides>:string

TestPredictsClientExecution<public> := module:
    WaitInClientExecution<public><native>(Seconds:float)<predicts>:void
    # Shifts the active script timer backward by Seconds without sleeping.
    AdvanceClientExecutionTime<public><native>(Seconds:float)<predicts>:void
    # Signals Event outside any active FContentScopeGuard, matching engine tick and input dispatch.
    SignalEventOutsideContentScope<public><native>(Event:any)<transacts>:void

TestPredictsClientErrorReport<public> := module:
    ResetClientErrorReport<public><native>()<transacts>:void

    # These fail if no report was received since the last reset
    GetClientErrorReportDiagnosticName<public><native>()<transacts><decides>:string
    GetClientErrorReportMessage<public><native>()<transacts><decides>:string

    ClientErrorReportCallstackContains<public><native>(Text:string)<transacts><decides>:void
