// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraParameterDefinitionsAssetOperations.h"
#include "Internationalization/Text.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraGraph.h"
#include "NiagaraParameterDefinitions.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(FNiagaraParameterDefinitionsAssetOperationsSpec, "Niagara.Editor.AssetOperations.ParameterDefinitions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UNiagaraSystem> OtherSystem;
	TStrongObjectPtr<UNiagaraParameterDefinitions> Definitions;
	TUniquePtr<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer> Transactions;

	bool IsSubscribed(const INiagaraParameterDefinitionsSubscriber& Subscriber) const
	{
		return Subscriber.GetIsSubscribedToParameterDefinitions(Definitions.Get());
	}

	FGuid DefinitionsId() const
	{
		return Definitions->GetDefinitionsUniqueId();
	}
END_DEFINE_SPEC(FNiagaraParameterDefinitionsAssetOperationsSpec)

void FNiagaraParameterDefinitionsAssetOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;
	using FCounter = FNiagaraEditorTestUtilities::TScopedDelegateCounter<FOnSubscribedParameterDefinitionsChanged>;

	BeforeEach([this]()
	{
		Transactions = MakeUnique<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer>();
		FGuid EmitterHandleId;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
		OtherSystem.Reset(FNiagaraEditorTestUtilities::CreateTestSystemWithEmitter(EmitterHandleId));
		for (UNiagaraSystem* Fixture : { System.Get(), OtherSystem.Get() })
		{
			Fixture->EnsureFullyLoaded();
		}
		Definitions.Reset(NewObject<UNiagaraParameterDefinitions>(GetTransientPackage(), NAME_None, RF_Transactional));
		Transactions->Reset();
	});

	AfterEach([this]()
	{
		System.Reset();
		OtherSystem.Reset();
		Definitions.Reset();
		Transactions.Reset();
	});

	It("Adds and removes, each in one undo step that broadcasts once for that system only", [this]()
	{
		FCounter Changes(System->GetOnSubscribedParameterDefinitionsChangedDelegate());
		FCounter OtherChanges(OtherSystem->GetOnSubscribedParameterDefinitionsChangedDelegate());
		TestTrue(TEXT("Adding succeeds"), AddParameterDefinitionsToSubscriber(*System, *Definitions));
		TestTrue(TEXT("The system is subscribed"), IsSubscribed(*System));
		TestEqual(TEXT("Broadcasting once, inside the transaction"), Changes.CountInsideTransaction, 1);
		TestEqual(TEXT("As one undo step"), Transactions->GetQueueLength(), 1);

		TestTrue(TEXT("Removing succeeds"), RemoveParameterDefinitionsFromSubscriber(*System, DefinitionsId()));
		TestFalse(TEXT("The system is not subscribed"), IsSubscribed(*System));
		TestEqual(TEXT("Broadcasting once more, inside the transaction"), Changes.CountInsideTransaction, 2);
		TestEqual(TEXT("And nowhere else"), Changes.Count, 2);
		TestEqual(TEXT("As another undo step"), Transactions->GetQueueLength(), 2);
		TestEqual(TEXT("The other system hears nothing"), OtherChanges.Count, 0);

		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestTrue(TEXT("Undo restores the subscription"), IsSubscribed(*System));
		TestTrue(TEXT("Undo again"), Transactions->Undo());
		TestFalse(TEXT("Undo removes the subscription"), IsSubscribed(*System));
		TestTrue(TEXT("Redo"), Transactions->Redo());
		TestTrue(TEXT("Redo subscribes again"), IsSubscribed(*System));
		TestTrue(TEXT("Redo again"), Transactions->Redo());
		TestFalse(TEXT("Redo removes the subscription again"), IsSubscribed(*System));
	});

	It("Adds to and removes from an emitter, which holds its own subscriptions", [this]()
	{
		UNiagaraEmitter* Emitter = System->GetEmitterHandles().Num() > 0 ? System->GetEmitterHandles()[0].GetInstance().Emitter.Get() : nullptr;
		if (Emitter == nullptr)
		{
			AddError(TEXT("Expected the system's emitter"));
			return;
		}
		FCounter Changes(Emitter->GetOnSubscribedParameterDefinitionsChangedDelegate());
		FCounter SystemChanges(System->GetOnSubscribedParameterDefinitionsChangedDelegate());
		TestTrue(TEXT("Adding succeeds"), AddParameterDefinitionsToSubscriber(*Emitter, *Definitions));
		TestTrue(TEXT("The emitter is subscribed"), IsSubscribed(*Emitter));
		TestFalse(TEXT("The system is not"), IsSubscribed(*System));
		TestEqual(TEXT("The emitter broadcasts once"), Changes.Count, 1);
		TestEqual(TEXT("The system does not"), SystemChanges.Count, 0);
		TestTrue(TEXT("Removing succeeds"), RemoveParameterDefinitionsFromSubscriber(*Emitter, DefinitionsId()));
		TestFalse(TEXT("The emitter is not subscribed"), IsSubscribed(*Emitter));
		TestEqual(TEXT("Two undo steps"), Transactions->GetQueueLength(), 2);
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestTrue(TEXT("Undo restores the emitter's subscription"), IsSubscribed(*Emitter));
	});

	It("Undoes a removal back to the parameter links it cleared", [this]()
	{
		const FNiagaraVariable Variable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("System.LinkedValue"));
		Definitions->AddParameter(Variable);
		UNiagaraScript* SpawnScript = System->GetSystemSpawnScript();
		UNiagaraScriptSource* Source = SpawnScript != nullptr ? Cast<UNiagaraScriptSource>(SpawnScript->GetLatestSource()) : nullptr;
		UNiagaraScriptVariable* Parameter = Source != nullptr && Source->NodeGraph != nullptr ? Source->NodeGraph->AddParameter(Variable) : nullptr;
		if (Parameter == nullptr || Definitions->GetParametersConst().Num() != 1 || Definitions->GetParametersConst()[0] == nullptr)
		{
			AddError(TEXT("Expected a definition parameter and a system parameter"));
			return;
		}
		AddParameterDefinitionsToSubscriber(*System, *Definitions, nullptr, false);
		Parameter->SetIsSubscribedToParameterDefinitions(true);
		Parameter->Metadata.SetVariableGuid(Definitions->GetParametersConst()[0]->Metadata.GetVariableGuid());
		Transactions->Reset();

		TestTrue(TEXT("Removing succeeds"), RemoveParameterDefinitionsFromSubscriber(*System, DefinitionsId()));
		TestFalse(TEXT("The parameter is no longer linked"), Parameter->GetIsSubscribedToParameterDefinitions());
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestTrue(TEXT("Undo restores the subscription"), IsSubscribed(*System));
		TestTrue(TEXT("And the parameter's link"), Parameter->GetIsSubscribedToParameterDefinitions());
		TestTrue(TEXT("Redo"), Transactions->Redo());
		TestFalse(TEXT("Redo clears the link again"), Parameter->GetIsSubscribedToParameterDefinitions());
	});

	It("Leaves another subscription's pending definitions changes for its own synchronization", [this]()
	{
		UNiagaraParameterDefinitions* Pending = NewObject<UNiagaraParameterDefinitions>(GetTransientPackage(), NAME_None, RF_Transactional);
		AddParameterDefinitionsToSubscriber(*System, *Definitions, nullptr, false);
		AddParameterDefinitionsToSubscriber(*System, *Pending, nullptr, false);
		Pending->AddParameter(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("System.PendingValue")));
		auto IsPending = [this, Pending]()
		{
			const FParameterDefinitionsSubscription* Subscription = System->GetParameterDefinitionsSubscriptions().FindByPredicate([Pending](const FParameterDefinitionsSubscription& Item) { return Item.Definitions == Pending; });
			return Subscription != nullptr && Subscription->CachedChangeIdHash != Pending->GetChangeIdHash();
		};
		TestTrue(TEXT("The other subscription has a change to synchronize"), IsPending());
		TestTrue(TEXT("Removing succeeds"), RemoveParameterDefinitionsFromSubscriber(*System, DefinitionsId()));
		TestTrue(TEXT("The other subscription still has it"), IsPending());
	});

	It("Refuses to add twice or remove when not subscribed, saying why and recording nothing", [this]()
	{
		FText Reason;
		TestTrue(TEXT("Removing is refused before adding"), !CanRemoveParameterDefinitionsFromSubscriber(*System, DefinitionsId(), Reason) && Reason.ToString().Contains(TEXT("is not subscribed")));
		AddParameterDefinitionsToSubscriber(*System, *Definitions, nullptr, false);
		TestTrue(TEXT("Adding again is refused"), !CanAddParameterDefinitionsToSubscriber(*System, *Definitions, Reason) && Reason.ToString().Contains(TEXT("already subscribed")));

		Transactions->Reset();
		FCounter Changes(System->GetOnSubscribedParameterDefinitionsChangedDelegate());
		FCounter OtherChanges(OtherSystem->GetOnSubscribedParameterDefinitionsChangedDelegate());
		FText AddReason;
		TestFalse(TEXT("A refused add"), AddParameterDefinitionsToSubscriber(*System, *Definitions, &AddReason));
		TestTrue(TEXT("Saying why"), AddReason.ToString().Contains(TEXT("already subscribed")));
		FText RemoveReason;
		TestFalse(TEXT("A refused remove"), RemoveParameterDefinitionsFromSubscriber(*OtherSystem, DefinitionsId(), &RemoveReason));
		TestTrue(TEXT("Saying why"), RemoveReason.ToString().Contains(TEXT("is not subscribed")));
		TestEqual(TEXT("Records nothing"), Transactions->GetQueueLength(), 0);
		TestEqual(TEXT("Broadcasts nothing"), Changes.Count + OtherChanges.Count, 0);
		TestEqual(TEXT("And keeps one subscription"), System->GetSubscribedParameterDefinitions().Num(), 1);
	});

	It("Records into the caller's transaction without one of its own", [this]()
	{
		{
			const FScopedTransaction Outer(NSLOCTEXT("NiagaraParameterDefinitionsAssetOperationsTests", "Outer", "Outer"));
			AddParameterDefinitionsToSubscriber(*System, *Definitions, nullptr, false);
			AddParameterDefinitionsToSubscriber(*OtherSystem, *Definitions, nullptr, false);
			RemoveParameterDefinitionsFromSubscriber(*OtherSystem, DefinitionsId(), nullptr, false);
		}
		TestEqual(TEXT("One undo step"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("The first system is subscribed"), IsSubscribed(*System));
		TestFalse(TEXT("The second is not"), IsSubscribed(*OtherSystem));
		TestTrue(TEXT("Undo"), Transactions->Undo());
		TestFalse(TEXT("Undo unsubscribes the first system"), IsSubscribed(*System));
		TestFalse(TEXT("And leaves the second unsubscribed"), IsSubscribed(*OtherSystem));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
