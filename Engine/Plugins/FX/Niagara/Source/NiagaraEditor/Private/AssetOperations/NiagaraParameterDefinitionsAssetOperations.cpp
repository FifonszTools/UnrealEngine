// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraParameterDefinitionsAssetOperations.h"

#include "Containers/Set.h"
#include "Internationalization/Text.h"
#include "Misc/Guid.h"
#include "NiagaraEditorData.h"
#include "NiagaraGraph.h"
#include "NiagaraParameterDefinitions.h"
#include "NiagaraParameterDefinitionsSubscriber.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptVariable.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "UObject/SoftObjectPath.h"

#define LOCTEXT_NAMESPACE "NiagaraParameterDefinitionsAssetOperations"

namespace UE::Niagara::AssetOperations
{

namespace ParameterDefinitionsAssetOperationsPrivate
{
	UObject* FindSubscriberOwner(const INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		const FString PathName = Subscriber.GetSourceObjectPathName();
		return PathName.IsEmpty() ? nullptr : FSoftObjectPath(PathName).ResolveObject();
	}

	// A system's GetAllSourceScripts runs load fixups that must not be recorded in the caller's transaction, so its two scripts are read directly.
	TArray<UNiagaraScriptSourceBase*> GetSubscriberSourceScripts(INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		if (UNiagaraSystem* System = Cast<UNiagaraSystem>(FindSubscriberOwner(Subscriber)))
		{
			UNiagaraScript* SpawnScript = System->GetSystemSpawnScript();
			UNiagaraScript* UpdateScript = System->GetSystemUpdateScript();
			return { SpawnScript != nullptr ? SpawnScript->GetLatestSource() : nullptr, UpdateScript != nullptr ? UpdateScript->GetLatestSource() : nullptr };
		}
		return Subscriber.GetAllSourceScripts();
	}

	// A versioned script without data for its version has no graph, and its subscription list cannot be read safely.
	UObject* ResolveSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		UObject* Owner = FindSubscriberOwner(Subscriber);
		if (Owner == nullptr)
		{
			return nullptr;
		}
		const TArray<UNiagaraScriptSourceBase*> Sources = GetSubscriberSourceScripts(Subscriber);
		return Sources.Num() > 0 && !Sources.Contains(nullptr) ? Owner : nullptr;
	}

	// Removing synchronizes the subscribers a subscriber owns too, so each of them must resolve.
	bool ResolvesWithOwnedSubscribers(INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		if (ResolveSubscriber(Subscriber) == nullptr)
		{
			return false;
		}
		for (INiagaraParameterDefinitionsSubscriber* OwnedSubscriber : Subscriber.GetOwnedParameterDefinitionsSubscribers())
		{
			if (OwnedSubscriber != nullptr && !ResolvesWithOwnedSubscribers(*OwnedSubscriber))
			{
				return false;
			}
		}
		return true;
	}

	FText MakeUnresolvedReason(const INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		return FText::Format(LOCTEXT("UnresolvedSubscriber", "'{0}' has no object or source graphs to hold parameter definitions."), FText::FromString(Subscriber.GetSourceObjectPathName()));
	}

	// Synchronizing records none of its own writes, so everything it can write is recorded first, owned subscribers included.
	void ModifySubscriberForSynchronize(INiagaraParameterDefinitionsSubscriber& Subscriber)
	{
		if (UObject* Owner = FindSubscriberOwner(Subscriber))
		{
			Owner->Modify();
		}
		TSet<UNiagaraGraph*> Graphs;
		for (UNiagaraScriptSourceBase* SourceBase : GetSubscriberSourceScripts(Subscriber))
		{
			UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(SourceBase);
			if (Source != nullptr && Source->NodeGraph != nullptr)
			{
				Graphs.Add(Source->NodeGraph);
			}
		}
		for (UNiagaraGraph* Graph : Graphs)
		{
			Graph->Modify();
			for (const TPair<FNiagaraVariable, TObjectPtr<UNiagaraScriptVariable>>& MetaDataPair : Graph->GetAllMetaData())
			{
				if (MetaDataPair.Value != nullptr)
				{
					MetaDataPair.Value->Modify();
				}
			}
		}
		for (UNiagaraEditorParametersAdapterBase* ParametersAdapterBase : Subscriber.GetEditorOnlyParametersAdapters())
		{
			if (ParametersAdapterBase == nullptr)
			{
				continue;
			}
			ParametersAdapterBase->Modify();
			if (UNiagaraEditorParametersAdapter* ParametersAdapter = Cast<UNiagaraEditorParametersAdapter>(ParametersAdapterBase))
			{
				for (UNiagaraScriptVariable* ScriptVariable : ParametersAdapter->GetParameters())
				{
					if (ScriptVariable != nullptr)
					{
						ScriptVariable->Modify();
					}
				}
			}
		}
		for (INiagaraParameterDefinitionsSubscriber* OwnedSubscriber : Subscriber.GetOwnedParameterDefinitionsSubscribers())
		{
			if (OwnedSubscriber != nullptr)
			{
				ModifySubscriberForSynchronize(*OwnedSubscriber);
			}
		}
	}

	// The last match, as the runtime unsubscribe takes when two definitions assets share an id.
	int32 FindSubscriptionIndex(const TArray<FParameterDefinitionsSubscription>& Subscriptions, const FGuid& DefinitionsUniqueId)
	{
		return Subscriptions.FindLastByPredicate([&DefinitionsUniqueId](const FParameterDefinitionsSubscription& Subscription)
		{
			return Subscription.Definitions != nullptr && Subscription.Definitions->GetDefinitionsUniqueId() == DefinitionsUniqueId;
		});
	}
}

bool CanAddParameterDefinitionsToSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const UNiagaraParameterDefinitions& Definitions, FText& OutReason)
{
	if (ParameterDefinitionsAssetOperationsPrivate::ResolveSubscriber(Subscriber) == nullptr)
	{
		OutReason = ParameterDefinitionsAssetOperationsPrivate::MakeUnresolvedReason(Subscriber);
		return false;
	}
	if (Subscriber.GetIsSubscribedToParameterDefinitions(&Definitions))
	{
		OutReason = FText::Format(LOCTEXT("AlreadySubscribed", "'{0}' is already subscribed to '{1}'."), FText::FromString(Subscriber.GetSourceObjectPathName()), FText::FromString(Definitions.GetName()));
		return false;
	}
	return true;
}

bool AddParameterDefinitionsToSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, UNiagaraParameterDefinitions& Definitions, FText* OutReason, bool bShouldTransact)
{
	FText Reason;
	if (!CanAddParameterDefinitionsToSubscriber(Subscriber, Definitions, Reason))
	{
		if (OutReason != nullptr)
		{
			*OutReason = MoveTemp(Reason);
		}
		return false;
	}

	const FScopedTransaction Transaction(LOCTEXT("AddParameterDefinitions", "Add parameter definitions"), bShouldTransact);
	ParameterDefinitionsAssetOperationsPrivate::FindSubscriberOwner(Subscriber)->Modify();
	Subscriber.SubscribeToParameterDefinitions(&Definitions);
	return true;
}

bool CanRemoveParameterDefinitionsFromSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const FGuid& DefinitionsUniqueId, FText& OutReason)
{
	if (!ParameterDefinitionsAssetOperationsPrivate::ResolvesWithOwnedSubscribers(Subscriber))
	{
		OutReason = ParameterDefinitionsAssetOperationsPrivate::MakeUnresolvedReason(Subscriber);
		return false;
	}
	if (ParameterDefinitionsAssetOperationsPrivate::FindSubscriptionIndex(Subscriber.GetParameterDefinitionsSubscriptions(), DefinitionsUniqueId) == INDEX_NONE)
	{
		OutReason = FText::Format(LOCTEXT("NotSubscribed", "'{0}' is not subscribed to parameter definitions with id {1}."), FText::FromString(Subscriber.GetSourceObjectPathName()), FText::FromString(DefinitionsUniqueId.ToString(EGuidFormats::DigitsWithHyphens)));
		return false;
	}
	return true;
}

bool RemoveParameterDefinitionsFromSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const FGuid& DefinitionsUniqueId, FText* OutReason, bool bShouldTransact)
{
	FText Reason;
	if (!CanRemoveParameterDefinitionsFromSubscriber(Subscriber, DefinitionsUniqueId, Reason))
	{
		if (OutReason != nullptr)
		{
			*OutReason = MoveTemp(Reason);
		}
		return false;
	}

	// Synchronizing reads a system's source scripts through its load fixups, which undo must not revert.
	if (UNiagaraSystem* System = Cast<UNiagaraSystem>(ParameterDefinitionsAssetOperationsPrivate::FindSubscriberOwner(Subscriber)))
	{
		System->EnsureFullyLoaded();
	}

	const FScopedTransaction Transaction(LOCTEXT("RemoveParameterDefinitions", "Remove parameter definitions"), bShouldTransact);
	ParameterDefinitionsAssetOperationsPrivate::ModifySubscriberForSynchronize(Subscriber);
	TArray<FParameterDefinitionsSubscription>& Subscriptions = Subscriber.GetParameterDefinitionsSubscriptions();
	Subscriptions.RemoveAtSwap(ParameterDefinitionsAssetOperationsPrivate::FindSubscriptionIndex(Subscriptions, DefinitionsUniqueId));
	// Only the removed definitions are synchronized: links to them break, and other subscriptions' pending changes, which would write node pins, wait.
	// The runtime unsubscribe broadcasts again after synchronizing, which already broadcasts.
	FSynchronizeWithParameterDefinitionsArgs Args;
	Args.SpecificDefinitionsUniqueIds.Add(DefinitionsUniqueId);
	Subscriber.SynchronizeWithParameterDefinitions(Args);
	return true;
}

}

#undef LOCTEXT_NAMESPACE
