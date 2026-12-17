// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseExecution.h"
#include "VerseStm.h"
#include "VerseRuntimeType.h"
#include "VerseContentScope.h"
#include "Cancelable.h"
#include "Engine/World.h"
#include "IVersePredictsModule.h"
#include "VersePredictsContext.h"
#include "VerseValue.h"
#include "AutoRTFM.h"
#include "SceneGraph.execution_subscription.gen.ipp"
#include "SceneGraph.execution_listenable.gen.ipp"
#include "SceneGraph.execution_event.gen.ipp"

// ----------------------------------------------------------------
// UBaseExecution
// ----------------------------------------------------------------

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseExecution)
void UBaseExecution::BeginDestroy()
{
	UObject::BeginDestroy();

	ClearSubscriptions();
}

void UBaseExecution::ClearSubscriptions()
{
	TArray<TObjectPtr<verse::execution_subscription>> TmpRegisteredSubscriptions = RegisteredSubscriptions;
	for (verse::execution_subscription* Subscription :  TmpRegisteredSubscriptions)
	{
		if (IsValid(Subscription))
		{
			Subscription->UnregisterFunction();
		}
	}
	RegisteredSubscriptions.Reset();
	AwaitSubscription = nullptr;
}

void UBaseExecution::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	UBaseExecution* Instance = static_cast<UBaseExecution*>(InThis);

	Collector.AddReferencedObjects(Instance->RegisteredSubscriptions);
	Collector.AddReferencedObject(Instance->AwaitSubscription);
}

namespace verse {

	// ----------------------------------------------------------------
	// execution_subscription
	// ----------------------------------------------------------------
	EXECUTION_SUBSCRIPTION_IMPL()

	void execution_subscription::Cancel()
	{
		// Only a registration Predicts accepted is redone on rollback
		const bool bWasRegisteredWithPredicts = PredictsFuncID.IsValid();
		if (UnregisterFunction())
		{
			// Rollback re-subscribes to the update and, for a <predicts> callback the server registered, registers it again
			::Verse::Stm::OnRollback([this, bWasRegisteredWithPredicts]()
			{
				if (RegisterFunction())
				{
					if (execution_listenable* Listenable = Cast<execution_listenable>(Owner.Get()); Listenable != nullptr && bWasRegisteredWithPredicts && !PredictsFuncID.IsValid())
					{
						Listenable->RegisterWithPredicts(*this);
					}
				}
			});

			::Verse::Stm::OnCommit(
				[this]()
				{
					UnbindSubscriberScopeCleanup();
				});
		}

		// Here and not in UnregisterFunction: a GC-time unregister must not reach into Predicts
		UnregisterFromPredicts();
	}

	void execution_subscription::Discard()
	{
		UnbindSubscriberScopeCleanup();
		UnregisterFunction();
		UnregisterFromPredicts();
	}

	void execution_subscription::BindSubscriberScope(const TSharedRef<FContentScope>& InSubscriberScope)
	{
		SubscriberScope = InSubscriberScope;
		if (InSubscriberScope->ShouldExecuteCodeWithThisScope())
		{
			CleanupHandle = InSubscriberScope->OnContentScopeCleanup.AddWeakLambda(this,
				[this](bool)
				{
					CleanupHandle.Reset();
					Discard();
				});
		}
	}

	void execution_subscription::UnbindSubscriberScopeCleanup()
	{
		if (CleanupHandle.IsValid())
		{
			if (const TSharedPtr<FContentScope> Scope = SubscriberScope.Pin())
			{
				Scope->OnContentScopeCleanup.Remove(CleanupHandle);
			}
			CleanupHandle.Reset();
		}
	}

	void execution_subscription::UnregisterFromPredicts()
	{
		if (PredictsFuncID.IsValid())
		{
			VersePredicts().ServerUnregisterPredictsFunc(PredictsFuncID);
			PredictsFuncID = FVersePredictsID();
		}
	}

	UObject* execution_subscription::GetPredictsSelf() const
	{
		return bPredictsCallback ? VerseCallback.GetUObject() : nullptr;
	}

	void execution_subscription::RunAfter(TNonNullPtr<execution_subscription> InRunAfter)
	{
		Dependencies.RunAfter.Add(InRunAfter->Connector);
		if (Connector.IsConnected())
		{
			if (ensureMsgf(UExecutionSubsystem::Get(), TEXT("Expecting to have the Execution subsystem to exist by this time")) )
			{
				UExecutionSubsystem::Get()->GetManager().RunAfter(Connector, InRunAfter->Connector);
			}
		}
	}

	void execution_subscription::RunBefore(TNonNullPtr<execution_subscription> InRunBefore)
	{
		Dependencies.RunBefore.Add(InRunBefore->Connector);
		if (Connector.IsConnected())
		{
			if (ensureMsgf(UExecutionSubsystem::Get(), TEXT("Expecting to have the Execution subsystem to exist by this time")) )
			{
				UExecutionSubsystem::Get()->GetManager().RunBefore(Connector, InRunBefore->Connector);
			}
		}
	}

	void execution_subscription::BeginDestroy()
	{
		UnbindSubscriberScopeCleanup();
		UnregisterFunction();

		Super::BeginDestroy();
	}

	void execution_subscription::Setup(TNotNull<UBaseExecution*> InOwner, TFunction<void(float)> InCallback, const FUpdateDependencies& InDependencies, IExecutionPhase* InPhase, const TVerseFunction<void(FVerseValue const&)>& InVerseCallback)
	{
		Owner = InOwner;
		Callback = InCallback;
		Dependencies = InDependencies;
		Phase = InPhase;
		VerseCallback = InVerseCallback;
	}

	void execution_subscription::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		execution_subscription* Instance = static_cast<execution_subscription*>(InThis);
		Collector.AddReferencedObject(Instance->Owner);
		Instance->VerseCallback.AddReferencedObjects(Collector);
	}

	void execution_subscription::ExecuteCallback(float DT)
	{
		Callback(DT);
	}

	bool execution_subscription::RegisterFunction()
	{
		if (const TSharedPtr<FContentScope> Scope = SubscriberScope.Pin(); Scope && !Scope->ShouldExecuteCodeWithThisScope())
		{
			return false;
		}

		if (Connector.IsConnected())
		{
			UE_LOGF(LogExecutionManager, Warning, "Expecting the connectors to not be connected.")
			return false;
		}

		if (ensureMsgf(UExecutionSubsystem::Get(), TEXT("Expecting to have the Execution subsystem to exist by this time")) )
		{
			if (Phase)
			{
				Connector = Phase->RegisterObject(this, &execution_subscription::ExecuteCallback, Dependencies, 0.0);
			}
			else
			{
				Connector = UExecutionSubsystem::Get()->GetManager().RegisterObject(this, &execution_subscription::ExecuteCallback, Dependencies, 0.0);
			}
		}

		if (ensureMsgf(IsValid(Owner), TEXT("Expecting the owner to be valid at this point")))
		{
			Owner->RegisterSubscription(this);
		}

		return true;
	}

	bool execution_subscription::UnregisterFunction()
	{
		// Check if we are already unregistered
		if (!Connector.IsConnected())
		{
			return false;
		}

		//@todo-ec: we need a better way of ensuring these calls don't fail 
		// but as of now, Subsystems can disappear while we still have objects 
		// in the GC waiting to be destroyed so, we're extra safe. 
		if (UExecutionSubsystem::Get())
		{
			UExecutionSubsystem::Get()->GetManager().Unregister(Connector);
		}

		if (IsValid(Owner))
		{
			Owner->UnregisterSubscription(this);
		}
		return true;
	}

	// ----------------------------------------------------------------
	// execution_listenable
	// ----------------------------------------------------------------
	EXECUTION_LISTENABLE_IMPL()

	FVerseResult execution_listenable::Await(TVerseCall<FVerseValue> Call)
	{
		TSharedRef<FContentScope> SubscriberContentScope = FContentScopeGuard::GetActiveScope();

		// First time through need to setup the signal
		if (!AwaitSubscription)
		{
			AwaitSubscription = NewObject<execution_subscription>();
			AwaitSubscription->Setup(this, [this, SubscriberContentScope](float DT)
			{
				if (InternalEvent->GetAwaitCount() > 0)
				{
					FContentScopeGuard ContentScopeGuard(SubscriberContentScope);
					InternalEvent->Signal(FVerseValue((double)DT));
				}
				else
				{
					// No more awaits, we can unregister the signal
					AwaitSubscription->UnregisterFunction();
					AwaitSubscription = nullptr;
				}

			}, FUpdateDependencies(), Phase);
			AwaitSubscription->RegisterFunction();
		}

		return InternalEvent->Await(Call);
	}

	TInterfaceInstance<cancelable> execution_listenable::Subscribe(TVerseFunction<void(FVerseValue const&)> InCallback)
	{
		TSharedRef<FContentScope> SubscriberContentScope = FContentScopeGuard::GetActiveScope();
		execution_subscription* Subscription = NewObject<execution_subscription>();
		Subscription->BindSubscriberScope(SubscriberContentScope);

		// A <predicts> callback can run on clients: the server registers it with Predicts,
		// which delivers it to each client's listenable, for whoever runs the client's phases (InvokePredictsHandlers).
		// Subscribe itself is not <predicts>, so a client world that subscribes one keeps a plain node, registered nowhere.
		// Either way a <predicts> subscription goes with its transaction, as an event subscription does.
		// EndFrame is never predicted: it pushes data to rendering, so its handler stays a plain node
		const TOptional<ETickingGroup> Group = GetTickEventsGroup();
		const bool bEndFrame = Group.IsSet() && Group.GetValue() == TG_EndFrame;
		const bool bPredictsCallback = InCallback.CanBeCalledFromPredicts() && !bEndFrame;
		const UWorld* World = GetOwningWorld();
		const bool bServerWorld = World == nullptr || World->GetNetMode() != NM_Client;

		// The server's run of a <predicts> handler is bracketed,
		// so a transform written inside it travels with the frame's <predicts> payload (transform_component).
		Subscription->Setup(this, [SubscriberContentScope, InCallback, bServerPredictsRun = bPredictsCallback && bServerWorld](float DT)
		{
			if (!SubscriberContentScope->ShouldExecuteCodeWithThisScope())
			{
				return;
			}
			FContentScopeGuard ContentScopeGuard(SubscriberContentScope);
			FScopedServerPredictsContext ServerPredictsContext(bServerPredictsRun);
			InCallback(FExecutionContext::GetActiveContext(), FVerseValue((double)DT));
		}, FUpdateDependencies(), Phase, InCallback);
		if (Subscription->RegisterFunction() && bPredictsCallback)
		{
			Subscription->bPredictsCallback = true;
			if (bServerWorld)
			{
				RegisterWithPredicts(*Subscription);
			}
			// A rolled-back subscription takes its cleanup delegate with it
			::Verse::Stm::OnRollback([Subscription]()
			{
				Subscription->Discard();
			});
		}
		return Subscription;
	}

	void execution_listenable::RegisterWithPredicts(execution_subscription& Subscription)
	{
		IVersePredictsModule& Predicts = VersePredicts();
		const UWorld* World = GetOwningWorld();

		Predicts.ServerRegisterObject(World, this);
		Subscription.PredictsFuncID = Predicts.ServerRegisterPredictsFunc(World, this, Subscription.VerseCallback);
	}

	void execution_listenable::ForEachPredictsHandler(TFunctionRef<void(UObject*)> Visitor) const
	{
		IVersePredictsModule& Predicts = VersePredicts();
		FVersePredictsNode Node;
		const FVersePredictsID Context = Predicts.ObjectIdOf(this, &Node);
		if (Node.IsClient() && Context.IsValid())
		{
			Predicts.ClientForEachPredictsFuncInContext(Node, Context, Visitor);
			return;
		}

		// A callback Predicts turned down (its runtime off) has no id and reaches no client
		for (const TObjectPtr<execution_subscription>& Subscription : RegisteredSubscriptions)
		{
			if (Subscription != nullptr && Subscription->GetPredictsFuncID().IsValid())
			{
				Visitor(Subscription->GetPredictsSelf());
			}
		}
	}

	void execution_listenable::InvokePredictsHandlers(double DeltaTime, TFunctionRef<bool(UObject* Self)> ShouldInvoke) const
	{
		VersePredicts().ClientInvokePredictsFuncsInContext(this, DeltaTime, ShouldInvoke);
	}

	void execution_listenable::ForEachPredictsSubscription(TFunctionRef<void(const execution_subscription&)> Visitor) const
	{
		for (const TObjectPtr<execution_subscription>& Subscription : RegisteredSubscriptions)
		{
			if (Subscription != nullptr && Subscription->IsPredictsSubscription())
			{
				Visitor(*Subscription);
			}
		}
	}

	// ----------------------------------------------------------------
	// execution_event
	// ----------------------------------------------------------------
	EXECUTION_EVENT_IMPL()
	FVerseResult execution_event::Await(TVerseCall<FVerseValue> Call)
	{
		TSharedRef<FContentScope> SubscriberContentScope = FContentScopeGuard::GetActiveScope();

		// First time through need to setup the signal
		if (!AwaitSubscription)
		{
			FUpdateDependencies Dependencies;
			if (EventConnector.IsConnected())
			{
				Dependencies.RunAfter.Add(EventConnector);
			}

			AwaitSubscription = NewObject<execution_subscription>();
			AwaitSubscription->Setup(this, [this, SubscriberContentScope](float)
			{
				if (InternalEvent->GetAwaitCount() > 0)
				{
					FContentScopeGuard ContentScopeGuard(SubscriberContentScope);
					InternalEvent->Signal(FVerseValue(tuple<>()));
				}
				else
				{
					// No more awaits, we can unregister the signal
					AwaitSubscription->UnregisterFunction();
					AwaitSubscription = nullptr;
				}
			}, Dependencies);

			AwaitSubscription->RegisterFunction();
		}

		return InternalEvent->Await(Call);
	}

	TInterfaceInstance<cancelable> execution_event::Subscribe(TVerseFunction<void(FVerseValue const&)> InCallback)
	{
		TSharedRef<FContentScope> SubscriberContentScope = FContentScopeGuard::GetActiveScope();

		FUpdateDependencies Dependencies;
		if (EventConnector.IsConnected())
		{
			Dependencies.RunAfter.Add(EventConnector);
		}

		execution_subscription* Subscription = NewObject<execution_subscription>();
		Subscription->BindSubscriberScope(SubscriberContentScope);

		Subscription->Setup(this, [this, SubscriberContentScope, InCallback](float)
		{
			if (!SubscriberContentScope->ShouldExecuteCodeWithThisScope())
			{
				return;
			}
			FContentScopeGuard ContentScopeGuard(SubscriberContentScope);
			InCallback(FExecutionContext::GetActiveContext(), FVerseValue(tuple<>()));
		}, Dependencies);

		Subscription->RegisterFunction();
		return Subscription;
	}
}
