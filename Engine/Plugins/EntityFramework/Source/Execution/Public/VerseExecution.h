// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ExecutionPhase.h"
#include "Cancelable.h"
#include "Engine/EngineBaseTypes.h"
#include "Misc/Optional.h"
#include "UObject/WeakObjectPtr.h"
#include "VerseEvent.h"
#include "VersePredictsTypes.h"

#include "SceneGraph.execution_subscription.gen.h"
#include "SceneGraph.execution_listenable.gen.h"
#include "SceneGraph.execution_event.gen.h"

#include "VerseExecution.generated.h"

#define UE_API EXECUTION_API

class UWorld;

namespace verse
{
	class execution_subscription;
}

UCLASS(MinimalAPI, Abstract)
class UBaseExecution : public UObject
{
	GENERATED_BODY()

public:

	UE_API void BeginDestroy() override;

	void SetPhase(IExecutionPhase* InPhase)
	{
		Phase = InPhase;
	}
	// The phase the subscriptions register in, null for the global manager
	IExecutionPhase* GetPhase() const
	{
		return Phase;
	}
	// What this execution is as a tick events phase: its execution phase, null for EndFrame which stays on the global manager,
	// the world its tick events belong to and its key, set by tick_events::Init and unset for one created elsewhere
	void SetTickEventsPhase(IExecutionPhase* InPhase, const UWorld* InWorld, ETickingGroup InGroup)
	{
		Phase = InPhase;
		OwningWorld = InWorld;
		TickEventsGroup = InGroup;
	}
	const UWorld* GetOwningWorld() const
	{
		return OwningWorld.Get();
	}
	TOptional<ETickingGroup> GetTickEventsGroup() const
	{
		return TickEventsGroup;
	}
	void RegisterSubscription(verse::execution_subscription* Subscription)
	{
		checkf(!RegisteredSubscriptions.Contains(Subscription), TEXT("Subscription should only be registered once"));
		RegisteredSubscriptions.Add(Subscription);
	}
	void UnregisterSubscription(verse::execution_subscription* Subscription)
	{
		RegisteredSubscriptions.Remove(Subscription);
	}
	int32 GetNumSubscriptions()
	{
		return RegisteredSubscriptions.Num();
	}

	UE_API void ClearSubscriptions();

	static UE_API void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

protected:
	IExecutionPhase* Phase = nullptr;
	TWeakObjectPtr<const UWorld> OwningWorld;
	TOptional<ETickingGroup> TickEventsGroup;
	TArray<TObjectPtr<verse::execution_subscription>> RegisteredSubscriptions;

	TObjectPtr<verse::execution_subscription> AwaitSubscription;
};

namespace verse
{
	class execution_subscription : public UObject
	{
		EXECUTION_SUBSCRIPTION_DEF()

		// Verse API
		UE_API void RunAfter(TNonNullPtr<execution_subscription>);
		UE_API void RunBefore(TNonNullPtr<execution_subscription>);

		EXECUTION_API void BeginDestroy() override;

		EXECUTION_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
		void ExecuteCallback(float DT);

	public:
		EXECUTION_API void Cancel();
		EXECUTION_API void Setup(TNotNull<UBaseExecution*> InOwner, TFunction<void(float)> InCallback, const FUpdateDependencies& InDependencies, IExecutionPhase* InPhase = nullptr, const TVerseFunction<void(FVerseValue const&)>& InVerseCallback = { EDefaultConstructVerseFunction::UnsafeDoNotUse });
		EXECUTION_API bool RegisterFunction();
		EXECUTION_API bool UnregisterFunction();

		// Unregisters the node and its Predicts registration, arming no rollback: for rollback and scope teardown
		EXECUTION_API void Discard();

		// Binds this subscription to `InSubscriberScope` and discards it when that scope cleans up
		void BindSubscriberScope(const TSharedRef<FContentScope>& InSubscriberScope);

		// A <predicts> callback, one Predicts can deliver to clients once the server registers it
		bool IsPredictsSubscription() const
		{
			return bPredictsCallback;
		}

		// The registration Predicts gave this subscription, the id its clients know it by, invalid while unregistered
		FVersePredictsID GetPredictsFuncID() const
		{
			return PredictsFuncID;
		}

		// The Verse object a <predicts> callback is bound to
		EXECUTION_API UObject* GetPredictsSelf() const;

	private:
		friend class execution_listenable;

		void UnbindSubscriberScopeCleanup();
		void UnregisterFromPredicts();

		FDelegateHandle CleanupHandle;
		TWeakPtr<FContentScope> SubscriberScope;

		TObjectPtr<UBaseExecution> Owner;
		IExecutionPhase* Phase = nullptr;
		FUpdateDependencies Dependencies;
		TFunction<void(float)> Callback;
		TVerseFunction<void(FVerseValue const&)> VerseCallback = { EDefaultConstructVerseFunction::UnsafeDoNotUse };

		FUpdateConnector Connector;

		// A <predicts> callback, set by the listenable that subscribed it
		bool bPredictsCallback = false;
		// The registration with Predicts, invalid while unregistered
		FVersePredictsID PredictsFuncID;
	};

	class execution_listenable : public UBaseExecution
	{
		EXECUTION_LISTENABLE_DEF()

		// Verse API		
		UE_API FVerseResult Await(TVerseCall<FVerseValue> Call);
		UE_API TInterfaceInstance<cancelable> Subscribe(TVerseFunction<void(FVerseValue const&)> Callback);

	public:
		// Visits the <predicts> callbacks subscribed here: the server's nodes
		UE_API void ForEachPredictsSubscription(TFunctionRef<void(const execution_subscription&)> Visitor) const;

		// Visits every <predicts> handler of this phase with its Verse object:
		// on the server the registered nodes, on a client the delivered functions.
		UE_API void ForEachPredictsHandler(TFunctionRef<void(UObject* Self)> Visitor) const;

		// Client: invokes each delivered <predicts> handler of this phase for which ShouldInvoke(Self) returns true,
		// sharing one client execution scope across the phase.
		UE_API void InvokePredictsHandlers(double DeltaTime, TFunctionRef<bool(UObject* Self)> ShouldInvoke) const;

	private:
		// A cancelled subscription registers again on rollback
		friend class execution_subscription;

		// Server: registers a <predicts> callback's node with Predicts, this listenable as its context
		void RegisterWithPredicts(execution_subscription& Subscription);

		TVal<TNonNullPtr<verse::subscribable_event_intrnl>> InternalEvent = EDefaultConstructNonNullPtr::UnsafeDoNotUse;
	};

	class execution_event : public UBaseExecution
	{
		EXECUTION_EVENT_DEF()

		// Verse API		
		EXECUTION_API FVerseResult Await(TVerseCall<FVerseValue> Call);
		EXECUTION_API TInterfaceInstance<cancelable> Subscribe(TVerseFunction<void(FVerseValue const&)> Callback);

	public:
		void SetEvent(const FUpdateConnector& InEventConnector)
		{
			EventConnector = InEventConnector;
		}
		FUpdateConnectorWeak GetEvent() const
		{
			return EventConnector;
		}

	private:
		TVal<TNonNullPtr<verse::subscribable_event_intrnl>> InternalEvent = EDefaultConstructNonNullPtr::UnsafeDoNotUse;

		FUpdateConnectorWeak EventConnector;
	};

}

#undef UE_API
