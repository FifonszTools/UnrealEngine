# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }
using { /Verse.org/SceneGraph }
using { /Verse.org/SpatialMath }
using { /Verse.org/Simulation }
using { /Verse.org/Simulation/Tags }

@available{MinUploadedAtFNVersion := 4310}
Perception<public> := module:
    @doc("Hearing perception data.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_data<public> := class<castable>:
        @doc("Loudness at the source, in decibels.")
        Loudness<public>:float
        @doc("Global position the sound came from, at observation time.")
        Position<public>:vector3 = vector3{}
        @doc("Tags classifying this sound.")
        SoundTags<public>:[]tag = array{}

    @doc("Predicate invoked per `hearing_detection_event`.\n{
        }The event is delivered to the subscriber only when the filter succeeds.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_filter<public> := type{_(:hearing_detection_event)<decides><reads>:void}

    # One receiver's subscription to hearing events, plus a record of which emitters it has already been told about.
    @available{MinUploadedAtFNVersion := 4420}
    hearing_subscription<internal> := class(sense_subscription(hearing_filter)):
        # The Active event sent for each emitter whose detection has not ended yet. It is resent as the Inactive that ends the detection.
        # Tracked per subscription because each subscriber's filter can accept different emitters.
        var Delivered<internal>:[hearing_emitter_component]hearing_detection_event = map{}

    # Ends a delivered `hearing_detection_event` when its Inactive is sent. A delivery of its Active that is still queued sees it as Active.
    @available{MinUploadedAtFNVersion := 4420}
    hearing_detection_end<internal> := class(sense_event_update):
        # The event to end.
        Event<internal>:hearing_detection_event
        # The `hearing_data` when the emitter stopped being heard.
        Data<internal>:hearing_data

        Apply<override>()<transacts>:void =
            Event.SetDetectionState(sense_detection_state.Inactive)
            set Event.HearingData = Data

    HearingPassiveEmissionLoudnessToolTip<localizes>:message = "Loudness of the passive emission at the source, in decibels."
    HearingPassiveEmissionSoundTagsToolTip<localizes>:message = "Tags applied to the passive emission sound."

    @doc("Marks an entity as something that can be heard.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_emitter_component<native><public> := class<final_super>(component, spatial_sense_emitter):

        @doc("Whether passive emission is active.\n{
            }When true, this emitter is discoverable by hearing detectors via its passive channel.\n{
            }Emit pulses are unaffected.")
        var PassiveEmissionEnabled<public><getter(GetPassiveEmissionEnabled)><setter(SetPassiveEmissionEnabled)>:logic = external{}

        # Stores the value of PassiveEmissionEnabled. Only the getter and setter below should touch it.
        var PassiveEmissionEnabledInternal<private>:logic = false

        # Getter for PassiveEmissionEnabled.
        GetPassiveEmissionEnabled<private>(:accessor)<transacts>:logic =
            PassiveEmissionEnabledInternal

        # Setter for PassiveEmissionEnabled.
        # The emitter stays registered with the broadphase whatever the flag says, because registration only
        # tracks overlap geometry. Whether the emitter is audible is decided by each flag transition instead.
        SetPassiveEmissionEnabled<private>(:accessor, NewValue:logic)<transacts>:void =
            WasEnabled := PassiveEmissionEnabledInternal
            set PassiveEmissionEnabledInternal = NewValue
            if (Simulating?):
                # Both transitions are written out separately because `?` on a logic fails when the value is false.
                if (NewValue?, not WasEnabled?):
                    NotifyPassiveEmissionChanged(NewValue)
                if (not NewValue?, WasEnabled?):
                    NotifyPassiveEmissionChanged(NewValue)

        # Tells every overlapping detector that the flag changed.
        # The on-demand overlap query uses the same test as the broadphase, so any detector that already has
        # an open detection for this emitter is guaranteed to be included.
        NotifyPassiveEmissionChanged<private>(NewValue:logic)<transacts>:void =
            for (Comp : QueryDetectorOverlaps(Self), Detector := hearing_detector_component[Comp]):
                Detector.OnPassiveEmissionChanged(Self, NewValue)

        @doc("Passive Loudness at the source, in decibels.")
        @editable:
            ToolTip := HearingPassiveEmissionLoudnessToolTip
        var PassiveEmissionLoudness<public>:float

        @doc("Passive emission Tags applied to this emitter's sound.")
        @editable:
            ToolTip := HearingPassiveEmissionSoundTagsToolTip
        var PassiveEmissionSoundTags<public>:[]tag = array{}

        # Handle that removes this emitter from the broadphase. Only set while the emitter is registered.
        var Registration<private>:?cancelable = false

        # The handle that events about this emitter use, once it has been created.
        @available{MinUploadedAtFNVersion := 4420}
        HandleCache<internal>:hearing_emitter_component_handle_cache = hearing_emitter_component_handle_cache{}

        # True between OnBeginSimulation and OnEndSimulation. The setter only registers the emitter while this is true.
        var Simulating<private>:logic = false

        # Whether this emitter registers with the broadphase so detectors can discover it.
        # Emitters that only exist to attribute a pulse override this to return false.
        ParticipatesInBroadphase<internal>()<transacts>:logic = true

        # The tag of the engine noise this emitter stands in for, as text. Empty for a sound made in Verse.
        @available{MinUploadedAtFNVersion := 4430}
        GetNoiseTag<internal>()<transacts>:string = ""

        OnBeginSimulation<override>():void =
            (super:)OnBeginSimulation()
            set Simulating = true
            EnsureRegistered()

        # The component instance is reused if its entity re-enters the scene, so remove the registration here.
        OnEndSimulation<override>():void =
            set Simulating = false
            ReleaseRegistration()
            (super:)OnEndSimulation()

        # Registers with the broadphase if not already registered, so it is safe to call repeatedly.
        # The handle is stored only when registration succeeds, so a refused attempt can be retried later.
        EnsureRegistered<private>()<transacts>:void =
            if (not Registration?, ParticipatesInBroadphase()?, Reg := RegisterEmitter[]):
                set Registration = option{Reg}

        # Removes this emitter from the broadphase.
        # The registry then sends an Inactive for every detection of this emitter that is still open.
        ReleaseRegistration<private>()<transacts>:void =
            if (Reg := Registration?):
                Reg.Cancel()
            set Registration = false

        @doc("Returns the entity this emitter attributes perceptions to.\n{
            }Override for dynamic attribution.\n{
            }Defaults to the emitter's own entity.")
        GetRepresentedEntity<public>()<transacts>:entity_handle = MakeEntityHandle(Entity)

        @doc("Returns this emitter's passive hearing_data.")
        GetPassiveHearingData<public>()<transacts>:hearing_data =
            hearing_data:
                Loudness  := PassiveEmissionLoudness
                # An entity without its own transform_component takes its parent's transform, because this walks up the scene hierarchy.
                Position  := (if (Represented := GetRepresentedEntity().GetEntity[]) then Represented else Entity).GetGlobalTransform().Translation
                SoundTags := PassiveEmissionSoundTags

        @doc("Fires a one-shot hearing_detection_event with DetectionState = Instant to overlapping detectors, carrying the given SenseData.\n{
            }Fires regardless of PassiveEmissionEnabled.")
        Emit<public>(SenseData:hearing_data):void =
            # Overlaps are queried on demand, so a pulse is delivered immediately and works even if this emitter is not registered.
            for (Comp : QueryDetectorOverlaps(Self), Detector := hearing_detector_component[Comp]):
                Detector.PulseInstant(Self, SenseData)

    @doc("Stands in for an actor that made a noise, so an engine-side sound can be attributed in Verse.\n{
        }Subscribers see a `hearing_emitter_component`, because it is one - the actor behind it is never\n{
        }surfaced. Attached to the actor's interop entity, so `GetRepresentedEntity` already resolves to the\n{
        }right subject and `Position` already tracks the actor.")
    @available{MinUploadedAtFNVersion := 4420}
    actor_hearing_emitter_component<epic_internal><native> := class<final_super>(hearing_emitter_component):

        # Stored natively because it is written by the engine-side bridge, which runs outside any Verse call.
        var ActorLoudness<private><native>:float = 0.0

        # Where the noise was made, which is not necessarily where the actor is standing.
        var ActorNoisePosition<private><native>:vector3 = vector3{}

        # Incremented by the bridge before and after each noise is delivered, so the hearing data built for it is only reused by the detectors that hear that noise.
        var ActorNoiseId<private><native>:int = 0

        # FAINoiseEvent::Tag of the noise being delivered, as text. Written by the bridge with the loudness and the position, and emptied after the delivery.
        @available{MinUploadedAtFNVersion := 4430}
        var ActorNoiseTag<private><native>:string = ""

        # The hearing data built for the noise with this id.
        var CachedNoiseData<private>:?tuple(int, hearing_data) = false

        # This emitter only attributes a noise to an actor, so it does not register with the broadphase.
        # The bridge finds listeners by querying with the noise's own radius.
        ParticipatesInBroadphase<override>()<transacts>:logic = false

        GetNoiseTag<override>()<transacts>:string = ActorNoiseTag

        # Returns the loudness and position the bridge stored. The inherited version describes a Verse-authored
        # emitter, which does not fit a noise raised from the engine.
        GetPassiveHearingData<override>()<transacts>:hearing_data =
            if (Cached := CachedNoiseData?, Cached(0) = ActorNoiseId):
                Cached(1)
            else:
                Data := hearing_data:
                    Loudness  := ActorLoudness
                    Position  := ActorNoisePosition
                    SoundTags := PassiveEmissionSoundTags
                set CachedNoiseData = option{(ActorNoiseId, Data)}
                Data

    @doc("Marks an entity as something that can hear.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_detector_component<native><public> := class<final_super>(component, spatial_sense_detector, sense_subscription_host):

        @doc("The emitter type this detector pairs with.")
        EmitterType<override>:castable_subtype(spatial_sense_emitter) = hearing_emitter_component

        # Receivers of this detector's events, each with its own filter and delivery record.
        var Subscriptions<private>:[]hearing_subscription = array{}

        # Answers the Rewind Debugger's baseline request for this detector.
        @available{MinUploadedAtFNVersion := 4430}
        var TraceHook<private>:?hearing_trace_hook = false

        # Succeeds while a Rewind Debugger recording runs.
        IsTraceRecording<private>()<reads><decides>:void = TraceHook?.Recording?

        # Subscription decisions about the event being dispatched, recorded in one call once every subscription has seen it.
        var PendingTraceReceivers<private>:[]entity = array{}
        var PendingTraceSubscriptionIds<private>:[]int = array{}
        var PendingTraceDelivered<private>:[]logic = array{}

        # Queues one subscription's decision for `FlushTraceOffers`.
        QueueTraceOffer<private>(Receiver:entity, SubscriptionId:int, Delivered:logic)<transacts>:void =
            set PendingTraceReceivers += array{Receiver}
            set PendingTraceSubscriptionIds += array{SubscriptionId}
            set PendingTraceDelivered += array{Delivered}

        # Records the queued decisions about Emitter, then clears them.
        FlushTraceOffers<private>(Emitter:component, State:sense_detection_state)<transacts>:void =
            if (PendingTraceReceivers.Length > 0):
                TraceSenseDeliveries(Self, Emitter, State, PendingTraceReceivers, PendingTraceSubscriptionIds, PendingTraceDelivered)
                set PendingTraceReceivers = array{}
                set PendingTraceSubscriptionIds = array{}
                set PendingTraceDelivered = array{}

        # Records the change, then offers it to every subscriber and records what each one decided.
        # Active and Inactive come only from passive detections. Native code does not see those, because they also depend on `PassiveEmissionEnabled`.
        EnqueueEventTraced<private>(HearingEmitter:hearing_emitter_component, State:sense_detection_state, Data:hearing_data)<transacts>:void =
            if (not (State = sense_detection_state.Instant)):
                TraceHearingTransition(Self, HearingEmitter, HearingEmitter.Entity, State, Data.Loudness, Data.Position)
            var Spare:?hearing_detection_event = false
            for (Sub : Subscriptions):
                set Spare = OfferTraced(Sub, HearingEmitter, State, Data, Spare)
            FlushTraceOffers(HearingEmitter, State)

        # Calls `EnqueueEventTo` and queues the subscription's decision for `FlushTraceOffers`.
        # Every delivery adds one entry to `Queue`. An Active the subscription already holds is not an offer and is not queued.
        OfferTraced<private>(Sub:hearing_subscription, HearingEmitter:hearing_emitter_component, State:sense_detection_state, Data:hearing_data, Spare:?hearing_detection_event)<transacts>:?hearing_detection_event =
            WasHeld := logic{Sub.Delivered[HearingEmitter]}
            Before := Queue.PendingCount()
            Result := EnqueueEventTo(Sub, HearingEmitter, State, Data, Spare)
            if (Queue.PendingCount() > Before):
                QueueTraceOffer(Sub.Receiver, Sub.Id, true)
            else if (State = sense_detection_state.Instant or (State = sense_detection_state.Active and not WasHeld?)):
                QueueTraceOffer(Sub.Receiver, Sub.Id, false)
            Result

        # Records the passive sounds heard now, then the Actives each subscription holds.
        WriteTraceBaseline<internal>()<transacts>:void =
            for (Emitter -> Data : CurrentHeard):
                TraceHearingTransition(Self, Emitter, Emitter.Entity, sense_detection_state.Active, Data.Loudness, Data.Position)
            for (Sub : Subscriptions, Emitter -> Event : Sub.Delivered):
                TraceSenseDelivery(Self, Emitter, Sub.Receiver, Sub.Id, sense_detection_state.Active, true)

        # Counter used to give each subscription a unique sense_subscription.Id.
        var NextSubscriptionId<private>:int = 0
        # The hearing_data captured when each detection opened.
        # Keyed by emitter rather than by entity, because several emitters can represent the same entity.
        var CurrentHeard<private>:[hearing_emitter_component]hearing_data = map{}
        # Emitters the broadphase reports as overlapping this detector. CurrentHeard holds only the subset of
        # these that are currently audible.
        var SpatialOverlap<private>:[hearing_emitter_component]logic = map{}
        # Handle that removes this detector from the broadphase. Only set while it has at least one subscriber.
        var Registration<private>:?cancelable = false
        # True once registered, so repeated calls to EnsureRegistered (one per Subscribe) do nothing.
        var Registered<private>:logic = false
        # True between OnBeginSimulation and OnEndSimulation. Subscribe only registers the detector while this is true.
        var Simulating<private>:logic = false
        # Delivery is deferred. OnSpatialChange runs inside a transaction so it can only queue events,
        # and OnSimulate delivers them from outside the transaction.
        Queue<private>:sense_dispatch_queue = sense_dispatch_queue{}
        # The handle that every event from this detector uses, created on first use.
        var CachedHandle<private>:?hearing_detector_handle = false

        OnSimulate<override>()<suspends>:void =
            loop:
                Queue.WaitForWork()
                Queue.Drain()

        # Ends every detection delivered to a subscriber. The component instance is reused if its entity re-enters the scene,
        # so clear all registration state and queued work here.
        OnEndSimulation<override>():void =
            set Simulating = false
            if (Registered?):
                StopListeningForEngineNoises(Self)
            if (Reg := Registration?):
                Reg.Cancel()
            set Registration = false
            set Registered = false

            # Cleared before draining, so a subscriber added by a receiver during the drain has no detection to replay.
            Heard := CurrentHeard
            set CurrentHeard = map{}
            set SpatialOverlap = map{}
            # Delivers what is queued first, so every Active a subscriber holds has reached it before it is ended.
            Queue.Drain()
            for (End : TakeDeliveredEnds(Heard)):
                if (IsSubscribed[End(0).Id]):
                    End(1).Apply()
                    End(0).Receiver.SendDown(End(1).Event)
            Queue.Clear()
            if (IsTraceRecording[]):
                TraceDetectionsReset(Self)
            (super:)OnEndSimulation()

        # Empties every subscription's delivery record, returning the subscription and the end of each Active it held.
        @available{MinUploadedAtFNVersion := 4420}
        TakeDeliveredEnds<private>(Heard:[hearing_emitter_component]hearing_data)<transacts>:[]tuple(hearing_subscription, hearing_detection_end) =
            var Ends:[]tuple(hearing_subscription, hearing_detection_end) = array{}
            for (Sub : Subscriptions):
                for (Emitter -> Held : Sub.Delivered):
                    Data := if (Cached := Heard[Emitter]) then Cached else Held.HearingData
                    set Ends += array{(Sub, hearing_detection_end{Event := Held, Data := Data})}
                    if (IsTraceRecording[]):
                        TraceSenseDelivery(Self, Emitter, Sub.Receiver, Sub.Id, sense_detection_state.Inactive, true)
                set Sub.Delivered = map{}
            Ends

        # Succeeds while the subscription with this id has not been cancelled.
        IsSubscribed<private>(Id:int)<reads><decides>:void =
            Live := for (S : Subscriptions, S.Id = Id) { S }
            Live.Length > 0

        OnBeginSimulation<override>():void =
            (super:)OnBeginSimulation()
            set Simulating = true
            set TraceHook = option{hearing_trace_hook{Owner := Self, Detector := Self}}
            # If subscribers were added while this detector was out of the scene, register now that it has entered.
            if (Subscriptions.Length > 0):
                EnsureRegistered()

        @doc("Subscribes Receiver to hearing events.\n{
            }When a `hearing_detection_event` from this detector passes Filter, it is sent down to Receiver.\n{
            }Cancel the returned cancelable to unsubscribe.")
        Subscribe<public>(Receiver:entity, Filter:hearing_filter)<transacts>:cancelable =
            Sub := hearing_subscription{Id := NextSubscriptionId, Receiver := Receiver, Filter := Filter}
            set NextSubscriptionId = NextSubscriptionId + 1
            set Subscriptions = Subscriptions + array{Sub}
            # The first subscriber registers this detector with the broadphase, but only while it is in the scene.
            if (Simulating?):
                EnsureRegistered()
            # Replay the open detections so a subscriber that joins mid-detection still receives the Active.
            # This does nothing for the first subscriber, as nothing is open yet.
            for (HeardEmitter -> Data : CurrentHeard):
                if (IsTraceRecording[]):
                    OfferTraced(Sub, HeardEmitter, sense_detection_state.Active, Data, false)
                    FlushTraceOffers(HeardEmitter, sense_detection_state.Active)
                else:
                    EnqueueEventTo(Sub, HeardEmitter, sense_detection_state.Active, Data, false)
            sense_cancelable{Host := Self, Id := Sub.Id}

        # Registers with the broadphase if not already registered, so it is safe to call repeatedly.
        # The registered flag is set only when registration succeeds, so a refused attempt can be retried later.
        EnsureRegistered<private>()<transacts>:void =
            if (not Registered?, Reg := RegisterDetector[]):
                set Registration = option{Reg}
                set Registered = true
                ListenForEngineNoises(Self)

        # Unregisters from the broadphase once the last subscription is gone, and discards the cached detections.
        ReleaseRegistrationIfUnused<private>()<transacts>:void =
            if (Subscriptions.Length = 0):
                if (Registered?):
                    StopListeningForEngineNoises(Self)
                if (Reg := Registration?):
                    Reg.Cancel()
                set Registration = false
                set Registered = false
                set CurrentHeard = map{}
                set SpatialOverlap = map{}
                if (IsTraceRecording[]):
                    TraceDetectionsReset(Self)

        # Called by the broadphase from inside its transaction, so this can only queue events. OnSimulate delivers them.
        OnSpatialChange<override>(Emitter:spatial_sense_emitter, State:sense_detection_state)<transacts>:void =
            if (HearingEmitter := hearing_emitter_component[Emitter]):
                case (State):
                    sense_detection_state.Active =>
                        if (set SpatialOverlap[HearingEmitter] = true) {}
                        # Audibility is checked at the moment of overlap. If the flag changes later, OnPassiveEmissionChanged handles it.
                        if (HearingEmitter.PassiveEmissionEnabled?):
                            OpenPassive(HearingEmitter)
                    sense_detection_state.Inactive =>
                        DropSpatialOverlap(HearingEmitter)
                        ClosePassive(HearingEmitter)
                    # sense_detection_state is an open enum, so a default case is required.
                    _ => {}

        # Starts a passive detection for an overlapping emitter and snapshots its data for the lifetime of that detection.
        OpenPassive<private>(HearingEmitter:hearing_emitter_component)<transacts>:void =
            if (not CurrentHeard[HearingEmitter]):
                Data := HearingEmitter.GetPassiveHearingData()
                if (set CurrentHeard[HearingEmitter] = Data) {}
                EnqueueEvent(HearingEmitter, sense_detection_state.Active, Data)

        # Ends a passive detection. This checks the cached entry rather than the flag, because an Active that
        # was already delivered must still be followed by an Inactive.
        ClosePassive<private>(HearingEmitter:hearing_emitter_component)<transacts>:void =
            if (Data := CurrentHeard[HearingEmitter]):
                var Remaining:[hearing_emitter_component]hearing_data = map{}
                for (K -> V : CurrentHeard):
                    if (not (K = HearingEmitter)):
                        set Remaining = ConcatenateMaps(Remaining, map{K => V})
                set CurrentHeard = Remaining
                EnqueueEvent(HearingEmitter, sense_detection_state.Inactive, Data)

        # Handles the flag changing while the emitter is already overlapping, after the overlap transition has passed.
        OnPassiveEmissionChanged<internal>(HearingEmitter:hearing_emitter_component, bEnabled:logic)<transacts>:void =
            if (bEnabled?):
                # Only open a detection for an overlap the broadphase has reported. The on-demand query can find
                # overlapping pairs that the broadphase has not reported yet.
                if (SpatialOverlap[HearingEmitter]?):
                    OpenPassive(HearingEmitter)
            else:
                ClosePassive(HearingEmitter)

        # Removes one emitter from the set of overlaps reported by the broadphase.
        DropSpatialOverlap<private>(HearingEmitter:hearing_emitter_component)<transacts>:void =
            var Remaining:[hearing_emitter_component]logic = map{}
            for (K -> V : SpatialOverlap):
                if (not (K = HearingEmitter)):
                    set Remaining = ConcatenateMaps(Remaining, map{K => V})
            set SpatialOverlap = Remaining

        @doc("Deliver a one-shot Instant hearing_detection_event carrying Data to this detector's accepting subscribers.\n{
            }Called by hearing_emitter_component.Emit for each detector its active emission reaches.")
        PulseInstant<internal>(Emitter:hearing_emitter_component, Data:hearing_data)<transacts>:void =
            if (IsTraceRecording[]):
                # Native code does not see a Verse `Emit`. Its Instant is recorded here.
                TraceHearingTransition(Self, Emitter, Emitter.Entity, sense_detection_state.Instant, Data.Loudness, Data.Position)
                EnqueueEventTraced(Emitter, sense_detection_state.Instant, Data)
            else:
                var Spare:?hearing_detection_event = false
                for (Sub : Subscriptions):
                    set Spare = EnqueueEventTo(Sub, Emitter, sense_detection_state.Instant, Data, Spare)

        @doc("Deliver a one-shot Instant event for a noise raised outside Verse, so one sound reaches both\n{
            }engine listeners and hearing detectors.\n{
            }Reads its data from Emitter, which for an `actor_hearing_emitter_component` reports the loudness\n{
            }the caller stored on it and the position of the entity it stands on.")
        OnNoiseHeard<epic_internal><native_callable>(Emitter:hearing_emitter_component)<transacts>:void =
            Data := Emitter.GetPassiveHearingData()
            var Spare:?hearing_detection_event = false
            for (Sub : Subscriptions):
                set Spare = EnqueueEventTo(Sub, Emitter, sense_detection_state.Instant, Data, Spare)

        @doc("Does what `OnNoiseHeard` does, and also records each subscription's decision for the Rewind Debugger.\n{
            }Native code calls this one instead while a recording runs.")
        OnNoiseHeardTraced<epic_internal><native_callable>(Emitter:hearing_emitter_component)<transacts>:void =
            EnqueueEventTraced(Emitter, sense_detection_state.Instant, Emitter.GetPassiveHearingData())

        # Reached publicly through hearing_detector_handle.GetCurrentHearingData.
        GetCurrentHearingData<internal>(Emitter:hearing_emitter_component)<decides><transacts>:hearing_data =
            CurrentHeard[Emitter]

        @doc("Drop the subscription with this id.\n{
            }Dropping one that is already gone is a no-op.")
        RemoveSubscriptionById<override>(Id:int)<transacts>:void =
            var Remaining:[]hearing_subscription = array{}
            var Removed:[]entity = array{}
            for (S : Subscriptions):
                if (not (S.Id = Id)):
                    set Remaining = Remaining + array{S}
                else:
                    set Removed = Removed + array{S.Receiver}
            set Subscriptions = Remaining
            # Discard queued events for any receiver that no longer has a subscription.
            # A receiver that still holds another subscription keeps its queue.
            for (R : Removed):
                if (IsTraceRecording[]):
                    TraceSubscriptionReset(Self, R, Id)
                var StillSubscribed:logic = false
                for (S : Remaining):
                    if (S.Receiver = R):
                        set StillSubscribed = true
                if (not StillSubscribed?):
                    Queue.RemoveFor(R)
            # When the last subscriber is removed, the detector unregisters from the broadphase.
            ReleaseRegistrationIfUnused()

        # --- Event construction --------------------------------------------------------------
        # Creates the event that is delivered to a subscriber.
        BuildEvent<private>(HearingEmitter:hearing_emitter_component, State:sense_detection_state, Data:hearing_data)<transacts>:hearing_detection_event =
            hearing_detection_event:
                Emitter        := GetEmitterHandle(HearingEmitter)
                Detector       := GetHandle()
                DetectedEntity := HearingEmitter.GetRepresentedEntity()
                DetectionState := State
                HearingData    := Data
                Tag            := HearingEmitter.GetNoiseTag()

        # Returns the handle that events about HearingEmitter use, creating it on first use.
        GetEmitterHandle<private>(HearingEmitter:hearing_emitter_component)<transacts>:component_handle(hearing_emitter_component) =
            if (Cached := HearingEmitter.HandleCache.Handle?):
                Cached
            else:
                Made := component_handle(hearing_emitter_component){Entity := option{HearingEmitter.Entity}, Component := option{HearingEmitter}}
                set HearingEmitter.HandleCache.Handle = option{Made}
                Made

        # Returns the handle that events from this detector use.
        GetHandle<private>()<transacts>:hearing_detector_handle =
            if (Cached := CachedHandle?):
                Cached
            else:
                Made := hearing_detector_handle{Entity := option{Entity}, Component := option{Self}}
                set CachedHandle = option{Made}
                Made

        # Offers a state change to every subscriber. An event that one subscriber did not keep is passed to the next, so it is not built again.
        EnqueueEvent<private>(HearingEmitter:hearing_emitter_component, State:sense_detection_state, Data:hearing_data)<transacts>:void =
            if (IsTraceRecording[]):
                EnqueueEventTraced(HearingEmitter, State, Data)
            else:
                var Spare:?hearing_detection_event = false
                for (Sub : Subscriptions):
                    set Spare = EnqueueEventTo(Sub, HearingEmitter, State, Data, Spare)

        # Offers one event to one subscription. How each state is handled:
        #   Active:   delivered if the filter accepts it and the subscriber has not already been told Active.
        #   Inactive: the Active the subscriber was sent is resent with the state and data updated, without checking the filter.
        #   Instant:  delivered if the filter accepts it, and never recorded as delivered.
        # Spare is an event for the same change that an earlier subscriber did not keep. Returns the event this subscriber did not keep, if any.
        EnqueueEventTo<private>(Sub:hearing_subscription, HearingEmitter:hearing_emitter_component, State:sense_detection_state, Data:hearing_data, Spare:?hearing_detection_event)<transacts>:?hearing_detection_event =
            case (State):
                sense_detection_state.Active =>
                    if (Sub.Delivered[HearingEmitter]):
                        Spare
                    else:
                        Event := if (Built := Spare?) then Built else BuildEvent(HearingEmitter, State, Data)
                        # A filter only reads the event, so a rejected event can be reused. A kept event is sent again later as the Inactive, so only this subscriber can have it.
                        if (Sub.Filter[Event]):
                            if (set Sub.Delivered[HearingEmitter] = Event) {}
                            Queue.Enqueue(Sub.Receiver, Event)
                            false
                        else:
                            option{Event}
                sense_detection_state.Inactive =>
                    if (Held := Sub.Delivered[HearingEmitter]):
                        var Remaining:[hearing_emitter_component]hearing_detection_event = map{}
                        for (K -> V : Sub.Delivered):
                            if (not (K = HearingEmitter)):
                                set Remaining = ConcatenateMaps(Remaining, map{K => V})
                        set Sub.Delivered = Remaining
                        Queue.EnqueueUpdated(Sub.Receiver, Held, hearing_detection_end{Event := Held, Data := Data})
                    Spare
                sense_detection_state.Instant =>
                    Event := if (Built := Spare?) then Built else BuildEvent(HearingEmitter, State, Data)
                    if (Sub.Filter[Event]):
                        Queue.Enqueue(Sub.Receiver, Event)
                    # Instant events are never stored or changed after delivery, so all subscribers can share one.
                    option{Event}
                # Ignore any other state.
                _ => Spare

    @doc("Handle to a `hearing_detector_component`. Use to read the current `hearing_data` for an emitter during an active detection.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_detector_handle<public> := class<computes><final><epic_internal>(component_handle(hearing_detector_component)):
        @doc("Returns the current hearing_data for the given emitter as heard by this detector.\n{
            }Fails if the detector is not currently detecting the given emitter.")
        GetCurrentHearingData<public>(Emitter:component_handle(hearing_emitter_component))<decides><transacts>:hearing_data =
            GetComponent[].GetCurrentHearingData[Emitter.GetComponent[]]

    # Holds the handle that events about one hearing emitter use, once an event first needs it.
    # A separate class declared after hearing_emitter_component, because the emitter cannot have a field of this type itself (Verse error V3509).
    @available{MinUploadedAtFNVersion := 4420}
    hearing_emitter_component_handle_cache<internal> := class:
        var Handle<internal>:?component_handle(hearing_emitter_component) = false

    @doc("Perception event for hearing. `DetectionState` is `Active` or `Inactive` for passive sources, and `Instant` for one-shot pulses sent by `Emit`.")
    @available{MinUploadedAtFNVersion := 4420}
    hearing_detection_event<public> := class(sense_detection_event):
        @doc("The `hearing_emitter_component` that produced this detection.")
        Emitter<public>:component_handle(hearing_emitter_component)
        @doc("The `hearing_detector_component` that observed this detection.")
        Detector<public>:hearing_detector_handle
        @doc("The `hearing_data` from when the detection began. When the detection ends, it is updated to what the emitter reports at that moment. An `Instant` pulse keeps the data it was sent with.")
        var<internal> HearingData<public>:hearing_data
        @doc("The tag of the engine noise that produced this event, as text. Empty for a sound made in Verse. The engine tag is a name, so compare it without regard to case.")
        @available{MinUploadedAtFNVersion := 4430}
        Tag<epic_internal>:string = ""

    # Writes a hearing detector's baseline for the Rewind Debugger.
    @available{MinUploadedAtFNVersion := 4430}
    hearing_trace_hook<internal> := class(perception_trace_hook):
        # The detector whose state this writes.
        Detector<internal>:hearing_detector_component

        WriteTraceBaseline<override>()<transacts>:void = Detector.WriteTraceBaseline()
