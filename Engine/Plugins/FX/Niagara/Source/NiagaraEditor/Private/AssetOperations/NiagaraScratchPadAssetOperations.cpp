// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraScratchPadAssetOperations.h"

#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeParameterMapSet.h"
#include "NiagaraScratchPadContainer.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "ViewModels/NiagaraScratchPadUtilities.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

#define LOCTEXT_NAMESPACE "NiagaraScratchPadAssetOperations"

namespace UE::Niagara::AssetOperations
{

namespace ScratchPadPrivate
{
	/** A scratch pad Owner no longer lists, which stays in Owner for undo. */
	UNiagaraScript* FindRemovedScratchPad(const UObject& Owner, const TArray<TObjectPtr<UNiagaraScript>>& Scripts, FName Name)
	{
		UNiagaraScript* Existing = Cast<UNiagaraScript>(StaticFindObjectFast(UNiagaraScript::StaticClass(), const_cast<UObject*>(&Owner), Name));
		const bool bIsScratchPadUsage = Existing != nullptr && (Existing->GetUsage() == ENiagaraScriptUsage::Module || Existing->GetUsage() == ENiagaraScriptUsage::Function || Existing->GetUsage() == ENiagaraScriptUsage::DynamicInput);
		return bIsScratchPadUsage && !Scripts.Contains(Existing) ? Existing : nullptr;
	}

	/** The stack input override pin a dynamic input call supplies, null for a call that supplies none. */
	UEdGraphPin* FindDynamicInputOverridePin(const UNiagaraNodeFunctionCall& Caller)
	{
		for (const UEdGraphPin* Pin : Caller.Pins)
		{
			if (Pin->Direction != EGPD_Output)
			{
				continue;
			}
			for (UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (Linked != nullptr && Cast<UNiagaraNodeParameterMapSet>(Linked->GetOwningNode()) != nullptr)
				{
					return Linked;
				}
			}
		}
		return nullptr;
	}
}

FOnScratchPadListChanged& OnScratchPadListChanged()
{
	static FOnScratchPadListChanged Delegate;
	return Delegate;
}

FOnScratchPadChanged& OnScratchPadChanged()
{
	static FOnScratchPadChanged Delegate;
	return Delegate;
}

bool CanNameScratchPad(const UObject& Owner, const TArray<TObjectPtr<UNiagaraScript>>& Scripts, FName Name, FText& OutReason)
{
	UObject* Existing = StaticFindObjectFast(UObject::StaticClass(), const_cast<UObject*>(&Owner), Name);
	if (Existing == nullptr || ScratchPadPrivate::FindRemovedScratchPad(Owner, Scripts, Name) != nullptr)
	{
		return true;
	}
	UNiagaraScript* ExistingScript = Cast<UNiagaraScript>(Existing);
	OutReason = ExistingScript != nullptr && Scripts.Contains(ExistingScript)
		? FText::Format(LOCTEXT("ScratchPadNameTaken", "'{0}' already has a scratch pad named '{1}'."), FText::FromString(Owner.GetPathName()), FText::FromName(Name))
		: FText::Format(LOCTEXT("ScratchPadNameInUse", "'{0}' is the name of '{1}'s {2}; choose another."), FText::FromName(Name), FText::FromString(Owner.GetName()), FText::FromString(Existing->GetClass()->GetName()));
	return false;
}

UNiagaraScript* AddScratchPad(UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, const UNiagaraScript& Source, FName Name, bool bMakeUnique, bool bShouldTransact)
{
	FText Reason;
	const bool bCanName = CanNameScratchPad(Owner, Scripts, Name, Reason);
	if (!bCanName && !bMakeUnique)
	{
		return nullptr;
	}

	const FScopedTransaction Transaction(LOCTEXT("AddScratchPad", "Add scratch pad script"), bShouldTransact);
	// Without it, undoing the add would leave the script listed in its outer.
	Owner.SetFlags(RF_Transactional);
	Owner.Modify();
	if (UNiagaraScript* Removed = ScratchPadPrivate::FindRemovedScratchPad(Owner, Scripts, Name))
	{
		Removed->SetFlags(RF_Transactional);
		Removed->Rename(*MakeUniqueObjectName(&Owner, UNiagaraScript::StaticClass(), Name).ToString(), nullptr, REN_DontCreateRedirectors);
	}
	const FName CopyName = bCanName ? Name : MakeUniqueObjectName(&Owner, UNiagaraScript::StaticClass(), Name);
	UNiagaraScript* Copy = DuplicateObject<UNiagaraScript>(&Source, &Owner, CopyName);
	Copy->ClearFlags(RF_Standalone | RF_Public | RF_Transient);
	Scripts.Add(Copy);
	return Copy;
}

void RemoveScratchPad(UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, UNiagaraScript& Script, bool bShouldTransact)
{
	const FScopedTransaction Transaction(LOCTEXT("RemoveScratchPad", "Delete scratch pad script"), bShouldTransact);
	TArray<UNiagaraNodeFunctionCall*> Callers;
	FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(&Script, Callers);
	for (UNiagaraNodeFunctionCall* Caller : Callers)
	{
		Caller->Modify();
		Caller->FunctionScript = nullptr;
	}
	// A merge from the parent replaces an emitter's container with one that is not transactional.
	Owner.SetFlags(RF_Transactional);
	Owner.Modify();
	Scripts.Remove(&Script);
}

void RemoveScratchPadAndCallers(UNiagaraSystem& System, UObject& Owner, TArray<TObjectPtr<UNiagaraScript>>& Scripts, UNiagaraScript& Script, bool bShouldTransact)
{
	const FScopedTransaction Transaction(LOCTEXT("RemoveScratchPadAndCallers", "Delete scratch pad script"), bShouldTransact);
	TArray<UNiagaraNodeFunctionCall*> Callers;
	FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(&Script, Callers);
	for (UNiagaraNodeFunctionCall* Caller : Callers)
	{
		// A call nested in a dynamic input removed earlier in the loop has already left its graph.
		UEdGraph* Graph = Caller->GetGraph();
		FNiagaraEmitterHandle EmitterHandle;
		if (Graph == nullptr || !Graph->Nodes.Contains(Caller) || !FindStackEmitterHandle(System, *Caller, EmitterHandle))
		{
			continue;
		}
		if (Script.GetUsage() == ENiagaraScriptUsage::Module)
		{
			RemoveModule(System, Private::MakeModuleHandle(System, *Caller), false);
		}
		else if (UEdGraphPin* OverridePin = ScratchPadPrivate::FindDynamicInputOverridePin(*Caller))
		{
			UEdGraphNode* OverrideNode = OverridePin->GetOwningNode();
			FNiagaraStackGraphUtilities::RemoveNodesForStackFunctionInputOverridePin(*OverridePin);
			OverrideNode->Modify();
			OverrideNode->RemovePin(OverridePin);
			CastChecked<UNiagaraGraph>(Graph)->NotifyGraphNeedsRecompile();
			FNiagaraStackGraphUtilities::RelayoutGraph(*Graph);
		}
	}
	RemoveScratchPad(Owner, Scripts, Script, false);
	System.RequestCompile(false);
	OnScratchPadListChanged().Broadcast(Owner);
}

TArray<TObjectPtr<UNiagaraScript>>* FindScratchPadList(UNiagaraSystem& System, const UNiagaraScript& Script, UObject*& OutOwner, FGuid& OutEmitterHandleId)
{
	OutOwner = nullptr;
	OutEmitterHandleId = FGuid();
	if (System.ScratchPadScripts.Contains(&Script))
	{
		OutOwner = &System;
		return &System.ScratchPadScripts;
	}
	for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
	{
		FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard ? Handle.GetEmitterData() : nullptr;
		if (EmitterData == nullptr)
		{
			continue;
		}
		UNiagaraScratchPadContainer* Container = nullptr;
		if (EmitterData->ScratchPads != nullptr && EmitterData->ScratchPads->Scripts.Contains(&Script))
		{
			Container = EmitterData->ScratchPads;
		}
		else if (EmitterData->GetParent().Emitter == nullptr && EmitterData->ParentScratchPads != nullptr && EmitterData->ParentScratchPads->Scripts.Contains(&Script))
		{
			Container = EmitterData->ParentScratchPads;
		}
		if (Container != nullptr)
		{
			OutOwner = Container;
			OutEmitterHandleId = Handle.GetId();
			return &Container->Scripts;
		}
	}
	return nullptr;
}

bool CanMoveScratchPad(UNiagaraSystem& System, const UNiagaraScript& Script, const FNiagaraEmitterHandle& TargetEmitterHandle, FText& OutReason)
{
	const FGuid TargetEmitterHandleId = TargetEmitterHandle.GetId();
	UObject* Owner = nullptr;
	FGuid EmitterHandleId;
	if (FindScratchPadList(System, Script, Owner, EmitterHandleId) == nullptr)
	{
		OutReason = FText::Format(LOCTEXT("MoveNotScratchPad", "'{0}' is not a scratch pad of '{1}' or of one of its emitters."), FText::FromString(Script.GetName()), FText::FromString(System.GetName()));
		return false;
	}
	if (EmitterHandleId == TargetEmitterHandleId)
	{
		OutReason = FText::Format(LOCTEXT("MoveSameOwner", "'{0}' is already there."), FText::FromString(Script.GetName()));
		return false;
	}
	if (!TargetEmitterHandleId.IsValid())
	{
		return true;
	}
	const FNiagaraEmitterHandle* TargetHandle = System.GetEmitterHandles().FindByPredicate([&TargetEmitterHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == TargetEmitterHandleId; });
	const FVersionedNiagaraEmitterData* TargetData = TargetHandle != nullptr && TargetHandle->GetEmitterMode() == ENiagaraEmitterMode::Standard ? TargetHandle->GetEmitterData() : nullptr;
	if (TargetData == nullptr || TargetData->ScratchPads == nullptr)
	{
		OutReason = LOCTEXT("MoveNoEmitter", "The system has no emitter with module stacks under that handle.");
		return false;
	}
	TArray<UNiagaraNodeFunctionCall*> Callers;
	FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(const_cast<UNiagaraScript*>(&Script), Callers);
	for (const UNiagaraNodeFunctionCall* Caller : Callers)
	{
		// Other systems' nodes, open editors' copies and nodes already removed from their graph are not calls of this system.
		const UEdGraph* Graph = Caller->GetGraph();
		if (!Caller->IsIn(&System) || Graph == nullptr || !Graph->Nodes.Contains(Caller))
		{
			continue;
		}
		FNiagaraEmitterHandle CallerStackEmitterHandle;
		FGuid CallerEmitterHandleId;
		if (FindStackEmitterHandle(System, *Caller, CallerStackEmitterHandle))
		{
			CallerEmitterHandleId = CallerStackEmitterHandle.GetId();
		}
		else
		{
			const UNiagaraScript* CallingScript = Caller->GetTypedOuter<UNiagaraScript>();
			UObject* CallingOwner = nullptr;
			if (CallingScript == nullptr || FindScratchPadList(System, *CallingScript, CallingOwner, CallerEmitterHandleId) == nullptr)
			{
				continue;
			}
		}
		if (CallerEmitterHandleId != TargetEmitterHandleId)
		{
			const FNiagaraEmitterHandle* CallerHandle = System.GetEmitterHandles().FindByPredicate([&CallerEmitterHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == CallerEmitterHandleId; });
			OutReason = FText::Format(LOCTEXT("MoveCalledElsewhere", "'{0}' is called from {1}, which could not call a scratch pad of emitter '{2}'."),
				FText::FromString(Script.GetName()),
				CallerHandle != nullptr ? FText::Format(LOCTEXT("MoveCallerEmitter", "emitter '{0}'"), FText::FromName(CallerHandle->GetName())) : LOCTEXT("MoveCallerSystem", "the system"),
				FText::FromName(TargetHandle->GetName()));
			return false;
		}
	}
	return true;
}

void MoveScratchPad(UNiagaraSystem& System, UNiagaraScript& Script, const FNiagaraEmitterHandle& TargetEmitterHandle, bool bShouldTransact)
{
	FText Reason;
	if (!CanMoveScratchPad(System, Script, TargetEmitterHandle, Reason))
	{
		return;
	}
	const FGuid TargetEmitterHandleId = TargetEmitterHandle.GetId();
	UObject* SourceOwner = nullptr;
	FGuid SourceEmitterHandleId;
	TArray<TObjectPtr<UNiagaraScript>>* SourceScripts = FindScratchPadList(System, Script, SourceOwner, SourceEmitterHandleId);
	UObject* TargetOwner = &System;
	TArray<TObjectPtr<UNiagaraScript>>* TargetScripts = &System.ScratchPadScripts;
	if (TargetEmitterHandleId.IsValid())
	{
		const FNiagaraEmitterHandle* TargetHandle = System.GetEmitterHandles().FindByPredicate([&TargetEmitterHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == TargetEmitterHandleId; });
		UNiagaraScratchPadContainer* Container = TargetHandle->GetEmitterData()->ScratchPads;
		TargetOwner = Container;
		TargetScripts = &Container->Scripts;
	}

	const FScopedTransaction Transaction(LOCTEXT("MoveScratchPad", "Move scratch pad script"), bShouldTransact);
	SourceOwner->SetFlags(RF_Transactional);
	SourceOwner->Modify();
	TargetOwner->SetFlags(RF_Transactional);
	TargetOwner->Modify();
	Script.SetFlags(RF_Transactional);
	Script.Modify();

	const FName OldName = Script.GetFName();
	if (UNiagaraScript* Removed = ScratchPadPrivate::FindRemovedScratchPad(*TargetOwner, *TargetScripts, OldName))
	{
		Removed->SetFlags(RF_Transactional);
		Removed->Rename(*MakeUniqueObjectName(TargetOwner, UNiagaraScript::StaticClass(), OldName).ToString(), nullptr, REN_DontCreateRedirectors);
	}
	const FName NewName = CanNameScratchPad(*TargetOwner, *TargetScripts, OldName, Reason) ? OldName : MakeUniqueObjectName(TargetOwner, UNiagaraScript::StaticClass(), OldName);
	Script.Rename(*NewName.ToString(), TargetOwner, REN_DontCreateRedirectors);
	SourceScripts->Remove(&Script);
	TargetScripts->Add(&Script);

	if (NewName != OldName)
	{
		TArray<UNiagaraNodeFunctionCall*> Callers;
		FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(&Script, Callers);
		for (UNiagaraNodeFunctionCall* Caller : Callers)
		{
			if (Caller->IsIn(&System))
			{
				FNiagaraScratchPadUtilities::FixFunctionInputsFromFunctionScriptRename(*Caller, NewName);
				Caller->MarkNodeRequiresSynchronization(TEXT("ScratchPad script moved"), true);
			}
		}
	}
	System.RequestCompile(false);
	OnScratchPadListChanged().Broadcast(*SourceOwner);
	OnScratchPadListChanged().Broadcast(*TargetOwner);
}

void RefreshScriptCallers(UNiagaraScript& Script, const TCHAR* Reason, bool bShouldTransact)
{
	const FScopedTransaction Transaction(LOCTEXT("RefreshScriptCallers", "Refresh modules calling a script"), bShouldTransact);
	TArray<UNiagaraNodeFunctionCall*> Callers;
	FNiagaraEditorUtilities::GetReferencingFunctionCallNodes(&Script, Callers);
	for (UNiagaraNodeFunctionCall* Caller : Callers)
	{
		// Recorded before the pins change, so undo restores the pins along with the script.
		Caller->Modify();
		Caller->RefreshFromExternalChanges();
		Caller->MarkNodeRequiresSynchronization(Reason, true);
	}
}

}

#undef LOCTEXT_NAMESPACE
