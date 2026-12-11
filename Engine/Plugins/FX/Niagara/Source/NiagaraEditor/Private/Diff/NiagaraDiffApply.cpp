// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Diff/NiagaraDiffApply.h"

#include "Algo/StableSort.h"
#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraScratchPadAssetOperations.h"
#include "AssetOperations/NiagaraSimulationStageAssetOperations.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "Diff/NiagaraDiffStackFocus.h"
#include "Diff/NiagaraDiffTypes.h"
#include "Diff/NiagaraDiffUtilities.h"
#include "Diff/NiagaraStackDiffer.h"
#include "DiffUtils.h"
#include "NiagaraClipboard.h"
#include "NiagaraDataInterface.h"
#include "NiagaraEditorModule.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScratchPadContainer.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraScriptSourceBase.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessModule.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "ViewModels/NiagaraScratchPadScriptViewModel.h"
#include "ViewModels/NiagaraScratchPadViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraParameterHandle.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"
#include "ViewModels/TNiagaraViewModelManager.h"

#define LOCTEXT_NAMESPACE "NiagaraDiffApply"

namespace NiagaraDiffApplyPrivate
{
	using namespace UE::Niagara::Diff;

	/** What a property entry was compared on: an object, or a struct inside one. */
	struct FPropertyOwner
	{
		const UStruct* Struct = nullptr;
		void* Data = nullptr;
		UObject* Object = nullptr;

		/** Emitter version data notifies through the emitter instead of PostEditChangeProperty. */
		bool bIsEmitterData = false;
		FGuid EmitterVersion;

		/** Member of the emitter data holding Data when Data is an element of it, e.g. an event handler. */
		FName EmitterDataMember;
	};

	void GatherApplicableChainsRecursive(const FNiagaraDiffEntry& Entry, TArray<const FNiagaraDiffEntry*>& InOutChain, TArray<TArray<const FNiagaraDiffEntry*>>& OutChains)
	{
		InOutChain.Add(&Entry);
		if (Entry.Kind != ENiagaraDiffKind::Container && !Entry.bCosmetic)
		{
			OutChains.Add(InOutChain);
		}
		for (const TSharedRef<FNiagaraDiffEntry>& Child : Entry.Children)
		{
			GatherApplicableChainsRecursive(*Child, InOutChain, OutChains);
		}
		InOutChain.Pop();
	}

	/** The chain's last entry and everything under it that's a change, each as a root-first chain. */
	void GatherApplicableChains(TConstArrayView<const FNiagaraDiffEntry*> RootFirstChain, TArray<TArray<const FNiagaraDiffEntry*>>& OutChains)
	{
		if (RootFirstChain.IsEmpty())
		{
			return;
		}
		TArray<const FNiagaraDiffEntry*> Chain(RootFirstChain.Left(RootFirstChain.Num() - 1));
		GatherApplicableChainsRecursive(*RootFirstChain.Last(), Chain, OutChains);
	}

	int32 FindLinkIndex(TConstArrayView<const FNiagaraDiffEntry*> Chain, ENiagaraDiffCategory Category)
	{
		return Chain.IndexOfByPredicate([Category](const FNiagaraDiffEntry* Link) { return Link->Category == Category; });
	}

	/** A moved item is on both sides; when one side can't find it by the entry's id, it was paired by name with an item of another id, and adding or removing it would be wrong. */
	bool FailPairedByName(FText& OutError)
	{
		OutError = LOCTEXT("PairedByName", "This was paired by name with a different item on the other side, so it can't be taken.");
		return false;
	}

	/** By the new side's id, then the old side's for an emitter paired by name; a name alone could pick an emitter the differ paired with another. */
	FNiagaraEmitterHandle* FindEmitterHandle(UNiagaraSystem& System, const FNiagaraDiffEntry& EmitterEntry)
	{
		TArray<FNiagaraEmitterHandle>& Handles = System.GetEmitterHandles();
		const FGuid& NewId = EmitterEntry.Locator.EmitterHandleId;
		const FGuid& OldId = EmitterEntry.Locator.OldItemId;
		FNiagaraEmitterHandle* Handle = Handles.FindByPredicate([&NewId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == NewId; });
		if (Handle == nullptr && OldId.IsValid())
		{
			Handle = Handles.FindByPredicate([&OldId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == OldId; });
		}
		return Handle;
	}

	FNiagaraEmitterHandle* FindChainEmitterHandle(TConstArrayView<const FNiagaraDiffEntry*> Chain, UNiagaraSystem& System)
	{
		const int32 EmitterIndex = FindLinkIndex(Chain, ENiagaraDiffCategory::Emitter);
		return EmitterIndex != INDEX_NONE ? FindEmitterHandle(System, *Chain[EmitterIndex]) : nullptr;
	}

	TConstArrayView<UNiagaraRendererProperties*> GetRenderers(const FNiagaraEmitterHandle& Handle)
	{
		if (Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless)
		{
			const UNiagaraStatelessEmitter* StatelessEmitter = Handle.GetStatelessEmitter();
			return StatelessEmitter ? StatelessEmitter->GetRenderers() : TConstArrayView<UNiagaraRendererProperties*>();
		}
		const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterData();
		return EmitterData ? EmitterData->GetRenderers() : TConstArrayView<UNiagaraRendererProperties*>();
	}

	/** Items paired by name or class have a different id on each side. */
	const FGuid& GetItemId(const FNiagaraDiffLocator& Locator, const FGuid& NewId, bool bIsOldSide)
	{
		return bIsOldSide && Locator.OldItemId.IsValid() ? Locator.OldItemId : NewId;
	}

	bool ResolvePropertyOwner(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 LeafIndex, UNiagaraSystem& System, bool bIsOldSide, FPropertyOwner& OutOwner)
	{
		for (int32 LinkIndex = LeafIndex - 1; LinkIndex >= 0; --LinkIndex)
		{
			const FNiagaraDiffEntry& Link = *Chain[LinkIndex];
			const ENiagaraDiffCategory ParentCategory = LinkIndex > 0 ? Chain[LinkIndex - 1]->Category : ENiagaraDiffCategory::Root;
			if (Link.Category == ENiagaraDiffCategory::Renderer && Link.Locator.RendererMergeId.IsValid())
			{
				const FGuid& MergeId = GetItemId(Link.Locator, Link.Locator.RendererMergeId, bIsOldSide);
				FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
				UNiagaraRendererProperties* const* Renderer = Handle ? GetRenderers(*Handle).FindByPredicate([&MergeId](const UNiagaraRendererProperties* Candidate) { return Candidate && Candidate->GetMergeId() == MergeId; }) : nullptr;
				if (Renderer == nullptr)
				{
					return false;
				}
				OutOwner.Object = *Renderer;
				break;
			}
			if (Link.Category == ENiagaraDiffCategory::StatelessModule && Link.Locator.StatelessModuleMergeId.IsValid())
			{
				const FGuid& MergeId = GetItemId(Link.Locator, Link.Locator.StatelessModuleMergeId, bIsOldSide);
				FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
				UNiagaraStatelessEmitter* StatelessEmitter = Handle ? Handle->GetStatelessEmitter() : nullptr;
				const TObjectPtr<UNiagaraStatelessModule>* Module = StatelessEmitter ? StatelessEmitter->GetModules().FindByPredicate([&MergeId](const UNiagaraStatelessModule* Candidate) { return Candidate && Candidate->GetMergeId() == MergeId; }) : nullptr;
				if (Module == nullptr)
				{
					return false;
				}
				OutOwner.Object = *Module;
				break;
			}
			if (Link.Category == ENiagaraDiffCategory::SimulationStage)
			{
				const FGuid& UsageId = GetItemId(Link.Locator, Link.Locator.UsageId, bIsOldSide);
				FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
				FVersionedNiagaraEmitterData* EmitterData = Handle ? Handle->GetEmitterData() : nullptr;
				UNiagaraSimulationStageBase* const* Stage = EmitterData ? EmitterData->GetSimulationStages().FindByPredicate([&UsageId](const UNiagaraSimulationStageBase* Candidate) { return Candidate && Candidate->Script && Candidate->Script->GetUsageId() == UsageId; }) : nullptr;
				if (Stage == nullptr)
				{
					return false;
				}
				OutOwner.Object = *Stage;
				break;
			}
			if (Link.Category == ENiagaraDiffCategory::EventHandler)
			{
				FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
				FVersionedNiagaraEmitterData* EmitterData = Handle ? Handle->GetEmitterData() : nullptr;
				FNiagaraEventScriptProperties* EventHandler = EmitterData ? EmitterData->GetEventHandlerByIdUnsafe(GetItemId(Link.Locator, Link.Locator.UsageId, bIsOldSide)) : nullptr;
				if (EventHandler == nullptr)
				{
					return false;
				}
				OutOwner.Struct = FNiagaraEventScriptProperties::StaticStruct();
				OutOwner.Data = EventHandler;
				OutOwner.Object = Handle->GetInstance().Emitter;
				OutOwner.bIsEmitterData = true;
				OutOwner.EmitterVersion = Handle->GetInstance().Version;
				OutOwner.EmitterDataMember = FName("EventHandlerScriptProps");
				return true;
			}
			if (Link.Category == ENiagaraDiffCategory::Property && Link.Kind == ENiagaraDiffKind::Container && ParentCategory == ENiagaraDiffCategory::Emitter)
			{
				FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
				if (Handle == nullptr)
				{
					return false;
				}
				if (Handle->GetEmitterMode() == ENiagaraEmitterMode::Stateless)
				{
					OutOwner.Object = Handle->GetStatelessEmitter();
					break;
				}
				OutOwner.Struct = FVersionedNiagaraEmitterData::StaticStruct();
				OutOwner.Data = Handle->GetEmitterData();
				OutOwner.Object = Handle->GetInstance().Emitter;
				OutOwner.bIsEmitterData = true;
				OutOwner.EmitterVersion = Handle->GetInstance().Version;
				return OutOwner.Data != nullptr && OutOwner.Object != nullptr;
			}
			if (Link.Category == ENiagaraDiffCategory::Property && Link.Kind == ENiagaraDiffKind::Container && ParentCategory == ENiagaraDiffCategory::System)
			{
				OutOwner.Object = &System;
				break;
			}
		}
		if (OutOwner.Object == nullptr)
		{
			return false;
		}
		OutOwner.Struct = OutOwner.Object->GetClass();
		OutOwner.Data = OutOwner.Object;
		return true;
	}

	/** Calls Visit for each object reference in the value, through structs and arrays. */
	void ForEachObjectReference(const FProperty& Property, void* Value, TFunctionRef<void(const FObjectProperty&, void*)> Visit, int32 Depth = 0)
	{
		if (Depth > 8)
		{
			return;
		}
		for (int32 ArrayIndex = 0; ArrayIndex < Property.ArrayDim; ++ArrayIndex)
		{
			void* Element = static_cast<uint8*>(Value) + ArrayIndex * Property.GetElementSize();
			if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(&Property))
			{
				Visit(*ObjectProperty, Element);
			}
			else if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
			{
				for (TFieldIterator<FProperty> InnerIt(StructProperty->Struct); InnerIt; ++InnerIt)
				{
					ForEachObjectReference(**InnerIt, InnerIt->ContainerPtrToValuePtr<void>(Element), Visit, Depth + 1);
				}
			}
			else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property))
			{
				FScriptArrayHelper Helper(ArrayProperty, Element);
				for (int32 Index = 0; Index < Helper.Num(); ++Index)
				{
					ForEachObjectReference(*ArrayProperty->Inner, Helper.GetRawPtr(Index), Visit, Depth + 1);
				}
			}
		}
	}

	/** A reference into the source's package that isn't owned by what's being copied can't be carried over, as there's nothing in the target to point it at. */
	bool HasUnownedSourceReference(const FProperty& Property, const void* Value, const UObject& SourceOwner)
	{
		bool bFound = false;
		ForEachObjectReference(Property, const_cast<void*>(Value),
			[&bFound, &SourceOwner](const FObjectProperty& ObjectProperty, void* Element)
			{
				const UObject* Object = ObjectProperty.GetObjectPropertyValue(Element);
				bFound |= Object != nullptr && !Object->IsAsset() && Object->GetPackage() == SourceOwner.GetPackage() && !Object->IsIn(&SourceOwner);
			}
		);
		return bFound;
	}

	/** Owned objects such as data interfaces are duplicated into the target rather than shared with the source. */
	void DuplicateOwnedObjects(const FProperty& Property, void* Value, const UObject& SourceOwner, UObject& TargetOuter)
	{
		ForEachObjectReference(Property, Value,
			[&SourceOwner, &TargetOuter](const FObjectProperty& ObjectProperty, void* Element)
			{
				UObject* Object = ObjectProperty.GetObjectPropertyValue(Element);
				if (Object != nullptr && Object->IsIn(&SourceOwner))
				{
					ObjectProperty.SetObjectPropertyValue(Element, DuplicateObject<UObject>(Object, &TargetOuter));
				}
			}
		);
	}

	/** Records the instanced objects a property path passes through, e.g. a component renderer's template component, which recording the owner doesn't cover. */
	void ModifyOwnedObjectsOnPath(TConstArrayView<FPropertySoftPath> Prefixes, const FPropertyOwner& Owner)
	{
		for (const FPropertySoftPath& Prefix : Prefixes)
		{
			const FResolvedProperty Resolved = Prefix.Resolve(Owner.Struct, Owner.Data);
			const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Resolved.Property);
			UObject* Child = ObjectProperty && Resolved.Object ? ObjectProperty->GetObjectPropertyValue_InContainer(Resolved.Object) : nullptr;
			if (Child != nullptr && Child->IsIn(Owner.Object))
			{
				// Not every instanced object is created transactional, and without it the change can't be undone.
				Child->SetFlags(RF_Transactional);
				Child->Modify();
			}
		}
	}

	/** Copies the value at Path, or at the deepest part of it both sides have, e.g. the whole array when an element was added. */
	bool CopyPropertyValue(const FPropertySoftPath& Path, const FPropertyOwner& Source, const FPropertyOwner& Target, FText& OutError)
	{
		TArray<FPropertySoftPath> Prefixes;
		for (int32 Depth = 1; ; ++Depth)
		{
			Prefixes.Add(Path.GetRootProperty(Depth));
			if (Prefixes.Last() == Path || Depth > 32)
			{
				break;
			}
		}

		FResolvedProperty SourceResolved;
		FResolvedProperty TargetResolved;
		int32 ResolvedPrefixIndex = Prefixes.Num() - 1;
		for (; ResolvedPrefixIndex >= 0; --ResolvedPrefixIndex)
		{
			SourceResolved = Prefixes[ResolvedPrefixIndex].Resolve(Source.Struct, Source.Data);
			TargetResolved = Prefixes[ResolvedPrefixIndex].Resolve(Target.Struct, Target.Data);
			if (SourceResolved.Property != nullptr && SourceResolved.Property == TargetResolved.Property && SourceResolved.Object && TargetResolved.Object)
			{
				break;
			}
			SourceResolved = FResolvedProperty();
		}
		if (SourceResolved.Property == nullptr)
		{
			OutError = LOCTEXT("PropertyNotFound", "The property couldn't be found on both sides.");
			return false;
		}

		const FProperty* RootProperty = Prefixes[0].Resolve(Target.Struct, Target.Data).Property;
		FProperty* ChangedProperty = const_cast<FProperty*>(SourceResolved.Property);
		void* TargetValue = SourceResolved.Property->ContainerPtrToValuePtr<void>(const_cast<void*>(TargetResolved.Object));
		const void* SourceValue = SourceResolved.Property->ContainerPtrToValuePtr<void>(SourceResolved.Object);
		if (HasUnownedSourceReference(*SourceResolved.Property, SourceValue, *Source.Object))
		{
			OutError = LOCTEXT("ForeignReference", "The value refers to another part of the source, which can't be carried over.");
			return false;
		}

		Target.Object->Modify();
		ModifyOwnedObjectsOnPath(MakeArrayView(Prefixes).Left(ResolvedPrefixIndex), Target);
		if (!Target.bIsEmitterData)
		{
			Target.Object->PreEditChange(const_cast<FProperty*>(RootProperty));
		}
		SourceResolved.Property->CopyCompleteValue(TargetValue, SourceValue);
		DuplicateOwnedObjects(*SourceResolved.Property, TargetValue, *Source.Object, *Target.Object);

		FPropertyChangedEvent ChangedEvent(ChangedProperty, EPropertyChangeType::ValueSet);
		if (Target.bIsEmitterData)
		{
			const FProperty* MemberProperty = Target.EmitterDataMember.IsNone() ? RootProperty : FVersionedNiagaraEmitterData::StaticStruct()->FindPropertyByName(Target.EmitterDataMember);
			ChangedEvent.SetActiveMemberProperty(const_cast<FProperty*>(MemberProperty));
			CastChecked<UNiagaraEmitter>(Target.Object)->PostEditChangeVersionedProperty(ChangedEvent, Target.EmitterVersion);
		}
		else
		{
			ChangedEvent.SetActiveMemberProperty(const_cast<FProperty*>(RootProperty));
			Target.Object->PostEditChangeProperty(ChangedEvent);
			if (ChangedProperty != RootProperty)
			{
				// Some owners only react to their own members, e.g. a simulation stage recompiles when its DataInterface binding is set, not one of its fields.
				FPropertyChangedEvent RootChangedEvent(const_cast<FProperty*>(RootProperty), EPropertyChangeType::ValueSet);
				Target.Object->PostEditChangeProperty(RootChangedEvent);
			}
		}
		return true;
	}

	bool ApplyProperty(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 LeafIndex, const FDiffApplyContext& Context, FText& OutError)
	{
		FPropertyOwner Source;
		FPropertyOwner Target;
		if (!ResolvePropertyOwner(Chain, LeafIndex, Context.GetSource(), Context.bApplyToNew, Source) || !ResolvePropertyOwner(Chain, LeafIndex, Context.GetTarget(), !Context.bApplyToNew, Target) || Source.Struct != Target.Struct)
		{
			OutError = LOCTEXT("OwnerNotFound", "What this property belongs to couldn't be found on both sides.");
			return false;
		}
		return CopyPropertyValue(Chain[LeafIndex]->Locator.PropertyPath, Source, Target, OutError);
	}

	/** The parameter entry is the one below the User Parameters container. */
	bool ApplyUserParameter(const FNiagaraDiffEntry& ParameterEntry, const FDiffApplyContext& Context, FText& OutError)
	{
		UNiagaraSystem& SourceSystem = Context.GetSource();
		UNiagaraSystem& TargetSystem = Context.GetTarget();
		FNiagaraUserRedirectionParameterStore& SourceStore = SourceSystem.GetExposedParameters();
		FNiagaraUserRedirectionParameterStore& TargetStore = TargetSystem.GetExposedParameters();

		const FName Name(*ParameterEntry.Label.ToString());
		TArray<FNiagaraVariable> SourceParameters;
		TArray<FNiagaraVariable> TargetParameters;
		SourceStore.GetUserParameters(SourceParameters);
		TargetStore.GetUserParameters(TargetParameters);
		const FNiagaraVariable* SourceParameter = SourceParameters.FindByPredicate([Name](const FNiagaraVariable& Candidate) { return Candidate.GetName() == Name; });
		const FNiagaraVariable* TargetParameter = TargetParameters.FindByPredicate([Name](const FNiagaraVariable& Candidate) { return Candidate.GetName() == Name; });
		if (SourceParameter == nullptr && TargetParameter == nullptr)
		{
			return true;
		}

		TargetSystem.Modify();
		// Removed as the stack's delete would, leaving what reads it to the other changes being taken.
		const bool bTypeChanged = SourceParameter && TargetParameter && SourceParameter->GetType() != TargetParameter->GetType();
		if (SourceParameter == nullptr || bTypeChanged)
		{
			TargetStore.RemoveParameter(*TargetParameter);
			TargetSystem.HandleVariableRemoved(*TargetParameter, true);
			if (SourceParameter == nullptr)
			{
				return true;
			}
			TargetParameter = nullptr;
		}
		FNiagaraVariable AddedParameter;
		if (TargetParameter == nullptr)
		{
			AddedParameter = *SourceParameter;
			TargetStore.AddParameter(AddedParameter);
			TargetParameter = &AddedParameter;
		}
		if (SourceParameter->GetType().IsDataInterface())
		{
			UNiagaraDataInterface* SourceInterface = SourceStore.GetDataInterface(*SourceParameter);
			UNiagaraDataInterface* TargetInterface = TargetStore.GetDataInterface(*TargetParameter);
			if (SourceInterface == nullptr || TargetInterface == nullptr || SourceInterface->GetClass() != TargetInterface->GetClass())
			{
				TargetStore.SetDataInterface(SourceInterface ? DuplicateObject<UNiagaraDataInterface>(SourceInterface, &TargetSystem) : nullptr, *TargetParameter);
			}
			else
			{
				TargetInterface->Modify();
				SourceInterface->CopyTo(TargetInterface);
			}
		}
		else if (SourceParameter->GetType().IsUObject())
		{
			UObject* SourceObject = SourceStore.GetUObject(*SourceParameter);
			const bool bIsOwnedInstance = SourceObject && !SourceObject->IsAsset() && SourceObject->GetPackage() == SourceSystem.GetPackage();
			TargetStore.SetUObject(bIsOwnedInstance ? DuplicateObject<UObject>(SourceObject, &TargetSystem) : SourceObject, *TargetParameter);
		}
		else
		{
			TargetStore.SetParameterData(SourceStore.GetParameterData(*SourceParameter), *TargetParameter);
			TargetStore.OnParameterChange(*TargetParameter);
			return true;
		}
		TargetStore.OnInterfaceChange();
		return true;
	}

	struct FFoundModule
	{
		UNiagaraNodeFunctionCall* Node = nullptr;
		FStackSource Stack;
		FString UniqueEmitterName;
	};

	FFoundModule FindModule(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& ModuleEntry, UNiagaraSystem& System, bool bIsOldSide)
	{
		const FGuid& NodeGuid = GetItemId(ModuleEntry.Locator, ModuleEntry.Locator.ModuleNodeGuid, bIsOldSide);
		FStackOwner Owner;
		if (FindLinkIndex(Chain, ENiagaraDiffCategory::Emitter) == INDEX_NONE)
		{
			Owner = FStackOwner::FromSystem(System);
		}
		else if (FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System))
		{
			Owner = FStackOwner::FromEmitter(&System, Handle->GetInstance());
		}
		for (const FStackSource& Stack : Owner.Stacks)
		{
			TArray<UNiagaraNodeFunctionCall*> ModuleNodes;
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Stack.OutputNode, ModuleNodes);
			UNiagaraNodeFunctionCall* const* Found = ModuleNodes.FindByPredicate([&NodeGuid](const UNiagaraNodeFunctionCall* Candidate) { return Candidate->NodeGuid == NodeGuid; });
			if (Found != nullptr)
			{
				return { *Found, Stack, Owner.UniqueEmitterName };
			}
		}
		return FFoundModule();
	}

	FFoundModule FindSourceModule(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& ModuleEntry, const FDiffApplyContext& Context)
	{
		return FindModule(Chain, ModuleEntry, Context.GetSource(), Context.bApplyToNew);
	}

	FFoundModule FindTargetModule(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& ModuleEntry, const FDiffApplyContext& Context)
	{
		return FindModule(Chain, ModuleEntry, Context.GetTarget(), !Context.bApplyToNew);
	}

	TOptional<FNiagaraVariable> GetRapidIterationParameter(const FFoundModule& Module, const UNiagaraStackFunctionInput& Input)
	{
		if (Module.Node == nullptr || !FNiagaraStackGraphUtilities::IsRapidIterationType(Input.GetInputType()))
		{
			return {};
		}
		const FNiagaraParameterHandle AliasedHandle = FNiagaraParameterHandle::CreateAliasedModuleParameterHandle(Input.GetInputParameterHandle(), Module.Node);
		return FNiagaraStackGraphUtilities::CreateRapidIterationParameter(Module.UniqueEmitterName, Module.Stack.Usage, AliasedHandle.GetParameterHandleString(), Input.GetInputType());
	}

	/** Every compiled script running the module's stack, e.g. a GPU emitter's compute script as well as its update script. */
	TArray<UNiagaraScript*> GetScriptsRunningStack(TConstArrayView<const FNiagaraDiffEntry*> Chain, UNiagaraSystem& System, ENiagaraScriptUsage Usage)
	{
		TArray<UNiagaraScript*> Scripts;
		if (FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System))
		{
			if (FVersionedNiagaraEmitterData* EmitterData = Handle->GetEmitterData())
			{
				EmitterData->GetScripts(Scripts, false);
			}
		}
		else
		{
			Scripts = { System.GetSystemSpawnScript(), System.GetSystemUpdateScript() };
		}
		Scripts.RemoveAll([Usage](const UNiagaraScript* Script) { return Script == nullptr || !Script->ContainsUsage(Usage); });
		return Scripts;
	}

	/** A rapid iteration value behind a function default is invisible to the stack but still compiled, so it's mirrored directly. */
	void MirrorRapidIterationValue(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& ModuleEntry, const UNiagaraStackFunctionInput& SourceInput, const UNiagaraStackFunctionInput& TargetInput, const FDiffApplyContext& Context)
	{
		const FFoundModule SourceModule = FindSourceModule(Chain, ModuleEntry, Context);
		const FFoundModule TargetModule = FindTargetModule(Chain, ModuleEntry, Context);
		const TOptional<FNiagaraVariable> SourceParameter = GetRapidIterationParameter(SourceModule, SourceInput);
		const TOptional<FNiagaraVariable> TargetParameter = GetRapidIterationParameter(TargetModule, TargetInput);
		if (!SourceParameter.IsSet() || !TargetParameter.IsSet() || SourceModule.Stack.Script == nullptr)
		{
			return;
		}
		const uint8* SourceValue = SourceModule.Stack.Script->RapidIterationParameters.GetParameterData(*SourceParameter);
		for (UNiagaraScript* Script : GetScriptsRunningStack(Chain, Context.GetTarget(), TargetModule.Stack.Usage))
		{
			const bool bHasValue = Script->RapidIterationParameters.GetParameterData(*TargetParameter) != nullptr;
			if (SourceValue == nullptr && !bHasValue)
			{
				continue;
			}
			Script->Modify();
			if (SourceValue != nullptr)
			{
				Script->RapidIterationParameters.SetParameterData(SourceValue, *TargetParameter, true);
			}
			else
			{
				Script->RapidIterationParameters.RemoveParameter(*TargetParameter);
			}
		}
	}

	/** A module paired by name has a different node guid on each side, and without its own the focus falls back to the first module with that name. */
	FNiagaraDiffStackFocus MakeSideStackFocus(TConstArrayView<const FNiagaraDiffEntry*> Chain, bool bIsOldSide)
	{
		FNiagaraDiffStackFocus Focus = MakeStackFocus(Chain);
		const int32 ModuleIndex = FindLinkIndex(Chain, ENiagaraDiffCategory::Module);
		if (ModuleIndex != INDEX_NONE)
		{
			const FNiagaraDiffLocator& ModuleLocator = Chain[ModuleIndex]->Locator;
			Focus.ModuleNodeGuid = GetItemId(ModuleLocator, ModuleLocator.ModuleNodeGuid, bIsOldSide);
		}
		return Focus;
	}

	UNiagaraStackFunctionInput* FindStackInput(FNiagaraSystemViewModel& ViewModel, const FNiagaraDiffStackFocus& Focus)
	{
		UNiagaraStackEntry* OwnerRoot = FindFocusOwnerRoot(ViewModel, Focus);
		// The row lookup falls back to the module when the input isn't there, which the cast rejects.
		return OwnerRoot ? Cast<UNiagaraStackFunctionInput>(FindFocusRow(*OwnerRoot, Focus)) : nullptr;
	}

	/** A static switch shown as another input's inline edit condition has no row of its own. */
	UNiagaraStackFunctionInput* FindInlineEditConditionOwner(FNiagaraSystemViewModel& ViewModel, const FNiagaraDiffStackFocus& Focus)
	{
		FNiagaraDiffStackFocus ModuleFocus = Focus;
		ModuleFocus.InputName.Reset();
		UNiagaraStackEntry* OwnerRoot = FindFocusOwnerRoot(ViewModel, ModuleFocus);
		UNiagaraStackEntry* Module = OwnerRoot ? FindFocusRow(*OwnerRoot, ModuleFocus) : nullptr;
		if (Module == nullptr)
		{
			return nullptr;
		}
		TArray<UNiagaraStackFunctionInput*> Inputs;
		Module->GetUnfilteredChildrenOfType(Inputs, true);
		const FName SwitchName(*Focus.InputName);
		UNiagaraStackFunctionInput* const* Found = Inputs.FindByPredicate(
			[SwitchName](const UNiagaraStackFunctionInput* Candidate)
			{
				const TOptional<FNiagaraVariable> Condition = Candidate->GetShowEditConditionInline() ? Candidate->GetEditConditionVariable() : TOptional<FNiagaraVariable>();
				return Condition.IsSet() && (Condition->GetName() == SwitchName || FNiagaraParameterHandle(Condition->GetName()).GetName() == SwitchName);
			}
		);
		return Found ? *Found : nullptr;
	}

	/** Adds or removes the target's Set Parameters target so both nodes assign the same parameters; OutIsDone when it was removed and there's no value left to copy. */
	bool MatchAssignmentTarget(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 InputIndex, FDiffApplyContext& Context, bool& OutIsDone, FText& OutError)
	{
		OutIsDone = false;
		const int32 ModuleIndex = InputIndex - 1;
		UNiagaraNodeAssignment* SourceNode = Cast<UNiagaraNodeAssignment>(FindSourceModule(Chain, *Chain[ModuleIndex], Context).Node);
		UNiagaraNodeAssignment* TargetNode = Cast<UNiagaraNodeAssignment>(FindTargetModule(Chain, *Chain[ModuleIndex], Context).Node);
		if (SourceNode == nullptr || TargetNode == nullptr)
		{
			OutError = LOCTEXT("AssignmentNotFound", "The Set Parameters module couldn't be found on both sides.");
			return false;
		}
		const FName TargetName(*Chain[InputIndex]->Locator.InputPath);
		const int32 SourceIndex = SourceNode->FindAssignmentTarget(TargetName);
		const int32 TargetIndex = TargetNode->FindAssignmentTarget(TargetName);
		if (SourceIndex == INDEX_NONE && TargetIndex != INDEX_NONE)
		{
			TargetNode->RemoveParameter(TargetNode->GetAssignmentTarget(TargetIndex));
			OutIsDone = true;
		}
		else if (SourceIndex != INDEX_NONE && TargetIndex == INDEX_NONE)
		{
			TargetNode->AddParameter(SourceNode->GetAssignmentTarget(SourceIndex), SourceNode->GetAssignmentDefaults()[SourceIndex]);
		}
		Context.MarkTargetStacksChanged();
		return true;
	}

	void RetargetClipboardScratchPads(TConstArrayView<const UNiagaraClipboardFunctionInput*> Inputs, TConstArrayView<const FNiagaraDiffEntry*> Chain, FDiffApplyContext& Context);

	bool ApplyModuleInput(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 InputIndex, FDiffApplyContext& Context, FText& OutError)
	{
		const FNiagaraDiffEntry& InputEntry = *Chain[InputIndex];
		if (InputEntry.Locator.bIsAssignmentModule && (InputEntry.Kind == ENiagaraDiffKind::Added || InputEntry.Kind == ENiagaraDiffKind::Removed))
		{
			bool bIsDone = false;
			if (!MatchAssignmentTarget(Chain, InputIndex, Context, bIsDone, OutError))
			{
				return false;
			}
			if (bIsDone)
			{
				return true;
			}
		}

		const FNiagaraDiffStackFocus SourceFocus = MakeSideStackFocus(Chain.Left(InputIndex + 1), Context.bApplyToNew);
		const FNiagaraDiffStackFocus TargetFocus = MakeSideStackFocus(Chain.Left(InputIndex + 1), !Context.bApplyToNew);
		UNiagaraStackFunctionInput* SourceInput = FindStackInput(Context.GetSourceViewModel(), SourceFocus);
		UNiagaraStackFunctionInput* TargetInput = FindStackInput(Context.GetTargetViewModel(), TargetFocus);
		if (SourceInput == nullptr && TargetInput == nullptr)
		{
			UNiagaraStackFunctionInput* SourceOwner = FindInlineEditConditionOwner(Context.GetSourceViewModel(), SourceFocus);
			UNiagaraStackFunctionInput* TargetOwner = FindInlineEditConditionOwner(Context.GetTargetViewModel(), TargetFocus);
			if (SourceOwner != nullptr && TargetOwner != nullptr)
			{
				TargetOwner->SetEditConditionEnabled(SourceOwner->GetEditConditionEnabled());
				return true;
			}
		}
		if (SourceInput == nullptr || TargetInput == nullptr)
		{
			OutError = LOCTEXT("InputNotFound", "The input couldn't be found in both stacks.");
			return false;
		}
		// The clipboard refuses a value of another type, e.g. a Set Parameters target retyped under the same name.
		if (SourceInput->GetInputType() != TargetInput->GetInputType())
		{
			OutError = FText::Format(LOCTEXT("InputTypeDiffers", "The input is a {0} on one side and a {1} on the other, so its value can't be copied."), SourceInput->GetInputType().GetNameText(), TargetInput->GetInputType().GetNameText());
			return false;
		}

		// Copying a linked, dynamic or function default would make it an override, so those are reset instead.
		const UNiagaraStackFunctionInput::EValueMode SourceMode = SourceInput->GetValueMode();
		const bool bSourceIsLocalOrData = SourceMode == UNiagaraStackFunctionInput::EValueMode::Local || SourceMode == UNiagaraStackFunctionInput::EValueMode::Data || SourceMode == UNiagaraStackFunctionInput::EValueMode::ObjectAsset;
		const UNiagaraClipboardFunctionInput* ClipboardInput = SourceInput->CanReset() || bSourceIsLocalOrData ? SourceInput->ToClipboardFunctionInput(GetTransientPackage()) : nullptr;
		if (ClipboardInput != nullptr)
		{
			RetargetClipboardScratchPads(MakeArrayView(&ClipboardInput, 1), Chain, Context);
			TargetInput->SetValueFromClipboardFunctionInput(*ClipboardInput);
			return true;
		}
		if (TargetInput->CanReset())
		{
			TargetInput->Reset();
		}

		const int32 ModuleIndex = FindLinkIndex(Chain, ENiagaraDiffCategory::Module);
		if (SourceMode == UNiagaraStackFunctionInput::EValueMode::DefaultFunction && ModuleIndex != INDEX_NONE)
		{
			MirrorRapidIterationValue(Chain, *Chain[ModuleIndex], *SourceInput, *TargetInput, Context);
		}
		return true;
	}

	/** The scratch pad list of a system, or of one emitter, with the object owning it. */
	struct FScratchPadList
	{
		TArray<TObjectPtr<UNiagaraScript>>* Scripts = nullptr;
		UObject* Owner = nullptr;
	};

	FScratchPadList GetScratchPadList(UNiagaraSystem& System, FNiagaraEmitterHandle* EmitterHandle)
	{
		if (EmitterHandle == nullptr)
		{
			return { &System.ScratchPadScripts, &System };
		}
		FVersionedNiagaraEmitterData* EmitterData = EmitterHandle->GetEmitterData();
		UNiagaraScratchPadContainer* Container = EmitterData ? EmitterData->ScratchPads.Get() : nullptr;
		return Container ? FScratchPadList{ &Container->Scripts, Container } : FScratchPadList();
	}

	UNiagaraScript* FindScratchPadByName(const FScratchPadList& List, FName Name)
	{
		const TObjectPtr<UNiagaraScript>* Found = List.Scripts ? List.Scripts->FindByPredicate([Name](const UNiagaraScript* Candidate) { return Candidate && Candidate->GetFName() == Name; }) : nullptr;
		return Found ? Found->Get() : nullptr;
	}

	UNiagaraScript* AddScratchPadCopy(const FScratchPadList& List, const UNiagaraScript& Source)
	{
		// The copy keeps the source's name where it can, as diffs pair scratch pads by name.
		UNiagaraScript* Copy = UE::Niagara::AssetOperations::AddScratchPad(*List.Owner, *List.Scripts, Source, Source.GetFName(), true, false);
		UE::Niagara::AssetOperations::OnScratchPadListChanged().Broadcast(*List.Owner);
		return Copy;
	}

	/** Replaces the graph and settings inside Target, keeping the object so the modules calling it still do. */
	bool CopyScratchPadContents(UNiagaraScript& Source, UNiagaraScript& Target)
	{
		const FGuid SourceVersion = Source.GetExposedVersion().VersionGuid;
		const FGuid TargetVersion = Target.GetExposedVersion().VersionGuid;
		const FVersionedNiagaraScriptData* SourceData = Source.GetScriptData(SourceVersion);
		FVersionedNiagaraScriptData* TargetData = Target.GetScriptData(TargetVersion);
		const UNiagaraScriptSourceBase* SourceGraph = Source.GetSource(SourceVersion);
		if (SourceData == nullptr || TargetData == nullptr || SourceGraph == nullptr)
		{
			return false;
		}

		// Scratch pads aren't always created transactional, and without it the change can't be undone.
		Target.SetFlags(RF_Transactional);
		Target.Modify();
		static const TSet<FName> KeptProperties = { FName("Source"), FName("Version") };
		for (TFieldIterator<FProperty> PropertyIt(FVersionedNiagaraScriptData::StaticStruct()); PropertyIt; ++PropertyIt)
		{
			if (!KeptProperties.Contains(PropertyIt->GetFName()))
			{
				PropertyIt->CopyCompleteValue_InContainer(TargetData, SourceData);
			}
		}
		// The script's own editable settings, e.g. validation rules, which are instanced so they're duplicated rather than shared.
		for (TFieldIterator<FProperty> PropertyIt(UNiagaraScript::StaticClass()); PropertyIt; ++PropertyIt)
		{
			if (PropertyIt->HasAnyPropertyFlags(CPF_Edit) && !PropertyIt->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst))
			{
				PropertyIt->CopyCompleteValue_InContainer(&Target, &Source);
				DuplicateOwnedObjects(**PropertyIt, PropertyIt->ContainerPtrToValuePtr<void>(&Target), Source, Target);
			}
		}
		UNiagaraScriptSourceBase* NewGraph = DuplicateObject<UNiagaraScriptSourceBase>(SourceGraph, &Target, MakeUniqueObjectName(&Target, SourceGraph->GetClass(), SourceGraph->GetFName()));
		Target.SetSource(NewGraph, TargetVersion);
		UE::Niagara::AssetOperations::RefreshScriptCallers(Target, TEXT("Scratch pad taken from a diff"), false);
		return true;
	}

	bool ApplyScratchPad(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 ScratchPadIndex, FDiffApplyContext& Context, FText& OutError)
	{
		const bool bIsEmitterScratchPad = FindLinkIndex(Chain, ENiagaraDiffCategory::Emitter) != INDEX_NONE;
		FNiagaraEmitterHandle* SourceHandle = bIsEmitterScratchPad ? FindChainEmitterHandle(Chain, Context.GetSource()) : nullptr;
		FNiagaraEmitterHandle* TargetHandle = bIsEmitterScratchPad ? FindChainEmitterHandle(Chain, Context.GetTarget()) : nullptr;
		const FScratchPadList SourceList = GetScratchPadList(Context.GetSource(), SourceHandle);
		const FScratchPadList TargetList = GetScratchPadList(Context.GetTarget(), TargetHandle);
		if (SourceList.Scripts == nullptr || TargetList.Scripts == nullptr)
		{
			OutError = LOCTEXT("ScratchPadListNotFound", "The scratch pads couldn't be found on both sides.");
			return false;
		}

		const FName Name(*Chain[ScratchPadIndex]->Label.ToString());
		UNiagaraScript* SourceScript = FindScratchPadByName(SourceList, Name);
		UNiagaraScript* TargetScript = FindScratchPadByName(TargetList, Name);
		if (SourceScript == nullptr && TargetScript == nullptr)
		{
			return true;
		}
		// Each open editor edits a copy, whose unapplied edits the notifications below would drop.
		TArray<TSharedPtr<FNiagaraSystemViewModel>> OpenViewModels;
		if (TargetScript != nullptr)
		{
			TNiagaraViewModelManager<UNiagaraSystem, FNiagaraSystemViewModel>::GetAllViewModelsForObject(&Context.GetTarget(), OpenViewModels);
		}
		const bool bHasUnappliedEdits = OpenViewModels.ContainsByPredicate([TargetScript](const TSharedPtr<FNiagaraSystemViewModel>& OpenViewModel)
		{
			UNiagaraScratchPadViewModel* OpenScratchPads = OpenViewModel.IsValid() ? OpenViewModel->GetScriptScratchPadViewModel() : nullptr;
			const TSharedPtr<FNiagaraScratchPadScriptViewModel> OpenScratchPad = OpenScratchPads != nullptr ? OpenScratchPads->GetViewModelForScript(TargetScript) : nullptr;
			return OpenScratchPad.IsValid() && OpenScratchPad->HasUnappliedChanges();
		});
		if (bHasUnappliedEdits)
		{
			OutError = LOCTEXT("ScratchPadHasUnappliedEdits", "The scratch pad has unapplied edits in the open editor; apply or discard them first.");
			return false;
		}
		if (SourceScript == nullptr)
		{
			// The diff's own stack changes handle the calls; any left over call nothing.
			UE::Niagara::AssetOperations::RemoveScratchPad(*TargetList.Owner, *TargetList.Scripts, *TargetScript, false);
			UE::Niagara::AssetOperations::OnScratchPadListChanged().Broadcast(*TargetList.Owner);
		}
		else if (TargetScript == nullptr)
		{
			AddScratchPadCopy(TargetList, *SourceScript);
		}
		else
		{
			if (!CopyScratchPadContents(*SourceScript, *TargetScript))
			{
				OutError = LOCTEXT("ScratchPadDataNotFound", "The scratch pad's graph or settings couldn't be found on both sides.");
				return false;
			}
			UE::Niagara::AssetOperations::OnScratchPadChanged().Broadcast(*TargetScript);
		}
		Context.MarkTargetStacksChanged();
		return true;
	}

	/** The script the target should call in place of one the source calls: the same asset, or for a source scratch pad the target's of the same name, copied over first if needed. */
	UNiagaraScript* MapScriptToTarget(UNiagaraScript* SourceScript, TConstArrayView<const FNiagaraDiffEntry*> Chain, const FDiffApplyContext& Context)
	{
		if (SourceScript == nullptr || SourceScript->GetPackage() != Context.GetSource().GetPackage())
		{
			return SourceScript;
		}
		const bool bIsEmitterScratchPad = SourceScript->GetOuter() != &Context.GetSource();
		const FScratchPadList TargetList = GetScratchPadList(Context.GetTarget(), bIsEmitterScratchPad ? FindChainEmitterHandle(Chain, Context.GetTarget()) : nullptr);
		if (TargetList.Scripts == nullptr)
		{
			return nullptr;
		}
		UNiagaraScript* TargetScratchPad = FindScratchPadByName(TargetList, SourceScript->GetFName());
		return TargetScratchPad ? TargetScratchPad : AddScratchPadCopy(TargetList, *SourceScript);
	}

	/** Points a clipboard value's scratch pad dynamic inputs at the target's, so pasting it doesn't add another copy of each. */
	void RetargetClipboardScratchPads(const UNiagaraClipboardFunctionInput& Input, TConstArrayView<const FNiagaraDiffEntry*> Chain, FDiffApplyContext& Context)
	{
		for (const UNiagaraClipboardFunctionInput* Child : Input.ChildrenInputs)
		{
			if (Child != nullptr)
			{
				RetargetClipboardScratchPads(*Child, Chain, Context);
			}
		}
		UNiagaraClipboardFunction* Dynamic = Input.Dynamic;
		if (Dynamic == nullptr)
		{
			return;
		}
		UNiagaraScript* SourceScript = Dynamic->Script.Get();
		const bool bIsSourceScratchPad = SourceScript != nullptr && !SourceScript->IsAsset() && SourceScript->GetPackage() == Context.GetSource().GetPackage();
		if (bIsSourceScratchPad)
		{
			if (UNiagaraScript* TargetScript = MapScriptToTarget(SourceScript, Chain, Context))
			{
				Dynamic->Script = TargetScript;
			}
		}
		for (const UNiagaraClipboardFunctionInput* DynamicInput : Dynamic->Inputs)
		{
			if (DynamicInput != nullptr)
			{
				RetargetClipboardScratchPads(*DynamicInput, Chain, Context);
			}
		}
	}

	/** Retargets the inputs' scratch pads. Copying one over notifies the target's scratch pad panel, which pasting needs, as it only uses scratch pads the panel knows. */
	void RetargetClipboardScratchPads(TConstArrayView<const UNiagaraClipboardFunctionInput*> Inputs, TConstArrayView<const FNiagaraDiffEntry*> Chain, FDiffApplyContext& Context)
	{
		for (const UNiagaraClipboardFunctionInput* Input : Inputs)
		{
			if (Input != nullptr)
			{
				RetargetClipboardScratchPads(*Input, Chain, Context);
			}
		}
	}

	/** A module copied from the source still calls the source's scratch pad, so it's pointed at the target's. */
	void RetargetScratchPadCall(UNiagaraNodeFunctionCall& CopiedModule, TConstArrayView<const FNiagaraDiffEntry*> Chain, const FDiffApplyContext& Context)
	{
		UNiagaraScript* TargetScript = MapScriptToTarget(CopiedModule.FunctionScript, Chain, Context);
		if (TargetScript != nullptr && TargetScript != CopiedModule.FunctionScript)
		{
			CopiedModule.Modify();
			CopiedModule.FunctionScript = TargetScript;
			CopiedModule.RefreshFromExternalChanges();
		}
	}

	/** Points the scratch pad calls in a module's group at the target's, returning each changed call with the script to restore. */
	TArray<TPair<UNiagaraNodeFunctionCall*, UNiagaraScript*>> PointGroupScratchPadCallsAtTarget(UNiagaraNodeFunctionCall& Module, TConstArrayView<const FNiagaraDiffEntry*> Chain, const FDiffApplyContext& Context)
	{
		TArray<TPair<UNiagaraNodeFunctionCall*, UNiagaraScript*>> OriginalScripts;
		TArray<FNiagaraStackGraphUtilities::FStackNodeGroup> Groups;
		FNiagaraStackGraphUtilities::GetStackNodeGroups(Module, Groups);
		const FNiagaraStackGraphUtilities::FStackNodeGroup* Group = Groups.FindByPredicate([&Module](const FNiagaraStackGraphUtilities::FStackNodeGroup& Candidate) { return Candidate.EndNode == &Module; });
		if (Group == nullptr)
		{
			return OriginalScripts;
		}
		TArray<UNiagaraNode*> GroupNodes;
		Group->GetAllNodesInGroup(GroupNodes);
		for (UNiagaraNode* GroupNode : GroupNodes)
		{
			UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(GroupNode);
			UNiagaraScript* SourceScript = Call ? Call->FunctionScript.Get() : nullptr;
			const UObject* SourceOuter = SourceScript ? SourceScript->GetOuter() : nullptr;
			const bool bIsScratchPad = SourceOuter != nullptr && (SourceOuter == &Context.GetSource() || SourceOuter->IsA<UNiagaraScratchPadContainer>());
			UNiagaraScript* TargetScript = bIsScratchPad ? MapScriptToTarget(SourceScript, Chain, Context) : nullptr;
			if (TargetScript != nullptr && TargetScript != SourceScript)
			{
				OriginalScripts.Emplace(Call, SourceScript);
				Call->FunctionScript = TargetScript;
			}
		}
		return OriginalScripts;
	}

	/** A copied emitter still calls the source system's scratch pads; its own are copied with it. */
	void RetargetSystemScratchPadCalls(const FNiagaraEmitterHandle& CopiedHandle, const FDiffApplyContext& Context)
	{
		const FVersionedNiagaraEmitterData* EmitterData = CopiedHandle.GetEmitterMode() == ENiagaraEmitterMode::Standard ? CopiedHandle.GetEmitterData() : nullptr;
		const UNiagaraScriptSource* GraphSource = EmitterData ? Cast<UNiagaraScriptSource>(EmitterData->GraphSource) : nullptr;
		if (GraphSource == nullptr || GraphSource->NodeGraph == nullptr)
		{
			return;
		}
		TArray<UNiagaraNodeFunctionCall*> Calls;
		GraphSource->NodeGraph->GetNodesOfClass<UNiagaraNodeFunctionCall>(Calls);
		for (UNiagaraNodeFunctionCall* Call : Calls)
		{
			if (Call->FunctionScript != nullptr && Call->FunctionScript->GetOuter() == &Context.GetSource())
			{
				RetargetScratchPadCall(*Call, {}, Context);
			}
		}
	}

	TArray<UNiagaraNodeFunctionCall*> GetStackModules(const FStackSource& Stack)
	{
		TArray<UNiagaraNodeFunctionCall*> ModuleNodes;
		if (Stack.OutputNode != nullptr)
		{
			FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*Stack.OutputNode, ModuleNodes);
		}
		return ModuleNodes;
	}

	const FStackSource* FindStack(const FStackOwner& Owner, ENiagaraScriptUsage Usage, const FGuid& UsageId)
	{
		return Owner.Stacks.FindByPredicate([Usage, &UsageId](const FStackSource& Candidate) { return Candidate.Usage == Usage && Candidate.UsageId == UsageId; });
	}

	FStackOwner GetChainStackOwner(TConstArrayView<const FNiagaraDiffEntry*> Chain, UNiagaraSystem& System, FGuid& OutEmitterHandleId)
	{
		OutEmitterHandleId = FGuid();
		if (FindLinkIndex(Chain, ENiagaraDiffCategory::Emitter) == INDEX_NONE)
		{
			return FStackOwner::FromSystem(System);
		}
		FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
		if (Handle == nullptr)
		{
			return FStackOwner();
		}
		OutEmitterHandleId = Handle->GetId();
		return FStackOwner::FromEmitter(&System, Handle->GetInstance());
	}

	/** Pairs the two lists as the differ does, by id and then by key, and maps each source id to its target's where they differ, so an item placed after one paired by name or class can find it; the diff drops such pairs when nothing else about them differs. */
	template<typename ItemType, typename IdGetterType, typename KeyGetterType>
	TMap<FGuid, FGuid> GetPairedTargetIds(TConstArrayView<ItemType> SourceItems, TConstArrayView<ItemType> TargetItems, IdGetterType GetId, KeyGetterType GetKey, const FDiffApplyContext& Context)
	{
		TArray<FGuid> SourceIds;
		TArray<FString> SourceKeys;
		for (const ItemType& Item : SourceItems)
		{
			SourceIds.Add(GetId(Item));
			SourceKeys.Add(GetKey(Item));
		}
		TArray<FGuid> TargetIds;
		TArray<FString> TargetKeys;
		for (const ItemType& Item : TargetItems)
		{
			TargetIds.Add(GetId(Item));
			TargetKeys.Add(GetKey(Item));
		}
		const bool bSourceIsOld = Context.bApplyToNew;
		const FMatchResult Match = bSourceIsOld ? MatchItems(SourceIds, TargetIds, SourceKeys, TargetKeys) : MatchItems(TargetIds, SourceIds, TargetKeys, SourceKeys);
		TMap<FGuid, FGuid> PairedTargetIds;
		for (const TPair<int32, int32>& Pair : Match.Matched)
		{
			const int32 SourceIndex = bSourceIsOld ? Pair.Key : Pair.Value;
			const int32 TargetIndex = bSourceIsOld ? Pair.Value : Pair.Key;
			if (SourceIds[SourceIndex] != TargetIds[TargetIndex])
			{
				PairedTargetIds.Add(SourceIds[SourceIndex], TargetIds[TargetIndex]);
			}
		}
		return PairedTargetIds;
	}

	FGuid GetModuleNodeGuid(const UNiagaraNodeFunctionCall* Module)
	{
		return Module ? Module->NodeGuid : FGuid();
	}

	FString GetModuleKey(const UNiagaraNodeFunctionCall* Module)
	{
		return Module ? GetModulePairingKey(*Module) : FString();
	}

	FGuid MapToTargetId(const TMap<FGuid, FGuid>& PairedTargetIds, const FGuid& SourceId)
	{
		const FGuid* TargetId = PairedTargetIds.Find(SourceId);
		return TargetId ? *TargetId : SourceId;
	}

	/** Where in TargetModules a module goes to follow the same neighbour it follows in SourceModules: after the nearest earlier source module the target also has. */
	int32 GetMatchingInsertIndex(TConstArrayView<UNiagaraNodeFunctionCall*> SourceModules, int32 SourcePosition, TConstArrayView<UNiagaraNodeFunctionCall*> TargetModules, const UNiagaraNodeFunctionCall* MovingTargetNode, const TMap<FGuid, FGuid>& PairedTargetIds)
	{
		for (int32 SourceIndex = SourcePosition - 1; SourceIndex >= 0; --SourceIndex)
		{
			const FGuid NeighbourGuid = MapToTargetId(PairedTargetIds, SourceModules[SourceIndex]->NodeGuid);
			const int32 TargetIndex = TargetModules.IndexOfByPredicate([&NeighbourGuid, MovingTargetNode](const UNiagaraNodeFunctionCall* Candidate) { return Candidate != MovingTargetNode && Candidate->NodeGuid == NeighbourGuid; });
			if (TargetIndex != INDEX_NONE)
			{
				return TargetIndex + 1;
			}
		}
		return 0;
	}

	/** Copying a module through graph text rounds data interface values, so its inputs are set again through the stack, which copies them exactly. */
	void SyncCopiedModuleInputs(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 ModuleIndex, FDiffApplyContext& Context)
	{
		const FNiagaraDiffStackFocus SourceFocus = MakeSideStackFocus(Chain.Left(ModuleIndex + 1), Context.bApplyToNew);
		const FNiagaraDiffStackFocus TargetFocus = MakeSideStackFocus(Chain.Left(ModuleIndex + 1), !Context.bApplyToNew);
		UNiagaraStackEntry* SourceRoot = FindFocusOwnerRoot(Context.GetSourceViewModel(), SourceFocus);
		UNiagaraStackEntry* TargetRoot = FindFocusOwnerRoot(Context.GetTargetViewModel(), TargetFocus);
		UNiagaraStackModuleItem* SourceItem = SourceRoot ? Cast<UNiagaraStackModuleItem>(FindFocusRow(*SourceRoot, SourceFocus)) : nullptr;
		UNiagaraStackModuleItem* TargetItem = TargetRoot ? Cast<UNiagaraStackModuleItem>(FindFocusRow(*TargetRoot, TargetFocus)) : nullptr;
		if (SourceItem == nullptr || TargetItem == nullptr)
		{
			return;
		}
		UNiagaraClipboardContent* ClipboardContent = UNiagaraClipboardContent::Create();
		SourceItem->Copy(ClipboardContent);
		if (ClipboardContent->Functions.Num() == 1 && ClipboardContent->Functions[0] != nullptr)
		{
			const TArray<const UNiagaraClipboardFunctionInput*> Inputs(ClipboardContent->Functions[0]->Inputs);
			RetargetClipboardScratchPads(Inputs, Chain, Context);
			TargetItem->SetInputValuesFromClipboardFunctionInputs(Inputs);
		}
	}

	FGuid GetStageUsageId(const UNiagaraSimulationStageBase* Stage)
	{
		return Stage && Stage->Script ? Stage->Script->GetUsageId() : FGuid();
	}

	/** What the differ pairs stages by when their usage ids differ. */
	FString GetStageKey(const UNiagaraSimulationStageBase* Stage)
	{
		return Stage ? Stage->SimulationStageName.ToString() : FString();
	}

	FGuid GetEventHandlerUsageId(const FNiagaraEventScriptProperties& EventHandler)
	{
		return EventHandler.Script ? EventHandler.Script->GetUsageId() : FGuid();
	}

	/** What the differ pairs event handlers by when their usage ids differ. */
	FString GetEventHandlerKey(const FNiagaraEventScriptProperties& EventHandler)
	{
		return EventHandler.SourceEventName.ToString();
	}

	/** The target's usage id for a source simulation stage or event handler stack, which differs for one the differ paired by name. */
	FGuid MapStackUsageId(const FStackOwner& SourceOwner, const FStackOwner& TargetOwner, const FStackSource& SourceStack, const FDiffApplyContext& Context)
	{
		const FVersionedNiagaraEmitterData* SourceData = SourceOwner.Emitter.GetEmitterData();
		const FVersionedNiagaraEmitterData* TargetData = TargetOwner.Emitter.GetEmitterData();
		if (SourceData == nullptr || TargetData == nullptr || !SourceStack.UsageId.IsValid())
		{
			return SourceStack.UsageId;
		}
		TMap<FGuid, FGuid> PairedTargetIds;
		if (SourceStack.Usage == ENiagaraScriptUsage::ParticleSimulationStageScript)
		{
			PairedTargetIds = GetPairedTargetIds<UNiagaraSimulationStageBase*>(SourceData->GetSimulationStages(), TargetData->GetSimulationStages(), &GetStageUsageId, &GetStageKey, Context);
		}
		else if (SourceStack.Usage == ENiagaraScriptUsage::ParticleEventScript)
		{
			PairedTargetIds = GetPairedTargetIds<FNiagaraEventScriptProperties>(SourceData->GetEventHandlers(), TargetData->GetEventHandlers(), &GetEventHandlerUsageId, &GetEventHandlerKey, Context);
		}
		return MapToTargetId(PairedTargetIds, SourceStack.UsageId);
	}

	bool ApplyModuleStructure(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 ModuleIndex, FDiffApplyContext& Context, FText& OutError)
	{
		const FNiagaraDiffEntry& ModuleEntry = *Chain[ModuleIndex];
		UNiagaraSystem& TargetSystem = Context.GetTarget();
		FGuid SourceHandleId;
		FGuid TargetHandleId;
		const FStackOwner SourceOwner = GetChainStackOwner(Chain, Context.GetSource(), SourceHandleId);
		const FStackOwner TargetOwner = GetChainStackOwner(Chain, TargetSystem, TargetHandleId);
		const FFoundModule SourceModule = FindSourceModule(Chain, ModuleEntry, Context);
		const FFoundModule TargetModule = FindTargetModule(Chain, ModuleEntry, Context);

		// Already absent on both sides, e.g. it went with the stage or emitter holding it.
		if (SourceModule.Node == nullptr && TargetModule.Node == nullptr)
		{
			return true;
		}
		if (ModuleEntry.Kind == ENiagaraDiffKind::Moved && (SourceModule.Node == nullptr || TargetModule.Node == nullptr || ModuleEntry.Locator.OldItemId.IsValid()))
		{
			return FailPairedByName(OutError);
		}
		if (SourceModule.Node == nullptr)
		{
			if (!UE::Niagara::AssetOperations::RemoveModule(TargetSystem, UE::Niagara::AssetOperations::Private::MakeModuleHandle(TargetSystem, *TargetModule.Node), false)) //-V595
			{
				OutError = LOCTEXT("ModuleRemoveFailed", "The module couldn't be removed, e.g. because it's inherited from a parent emitter.");
				return false;
			}
			Context.MarkTargetStacksChanged();
			return true;
		}

		const FStackSource* TargetStack = FindStack(TargetOwner, SourceModule.Stack.Usage, MapStackUsageId(SourceOwner, TargetOwner, SourceModule.Stack, Context));
		if (TargetStack == nullptr || TargetStack->Script == nullptr)
		{
			OutError = LOCTEXT("StackNotFound", "The stack the module is in doesn't exist on the target, e.g. its event handler or simulation stage hasn't been taken yet.");
			return false;
		}
		const TArray<UNiagaraNodeFunctionCall*> SourceModules = GetStackModules(SourceModule.Stack);
		const TArray<UNiagaraNodeFunctionCall*> TargetModules = GetStackModules(*TargetStack);
		const int32 SourcePosition = SourceModules.IndexOfByKey(SourceModule.Node);
		const int32 InsertIndex = GetMatchingInsertIndex(SourceModules, SourcePosition, TargetModules, TargetModule.Node, GetPairedTargetIds<UNiagaraNodeFunctionCall*>(SourceModules, TargetModules, &GetModuleNodeGuid, &GetModuleKey, Context));

		UNiagaraNodeFunctionCall* MovedModule = nullptr;
		if (TargetModule.Node == nullptr)
		{
			if (SourceModule.Stack.Script == nullptr)
			{
				OutError = LOCTEXT("SourceScriptNotFound", "The module's script couldn't be found on the source.");
				return false;
			}
			// The copy goes through text, which can't reference a scratch pad private to the source's package, so the source calls the target's while it's copied.
			const TArray<TPair<UNiagaraNodeFunctionCall*, UNiagaraScript*>> OriginalScripts = PointGroupScratchPadCallsAtTarget(*SourceModule.Node, Chain, Context);
			FNiagaraStackGraphUtilities::MoveModule(*SourceModule.Stack.Script, *SourceModule.Node, TargetSystem, TargetHandleId, TargetStack->Usage, TargetStack->UsageId, InsertIndex, true, MovedModule);
			for (const TPair<UNiagaraNodeFunctionCall*, UNiagaraScript*>& OriginalScript : OriginalScripts)
			{
				OriginalScript.Key->FunctionScript = OriginalScript.Value;
			}
			if (MovedModule != nullptr)
			{
				// Copies get new ids; the module keeps its own so later diffs pair it with the source again.
				UNiagaraGraph* TargetGraph = MovedModule->GetNiagaraGraph();
				const bool bIdIsFree = TargetGraph && !TargetGraph->Nodes.ContainsByPredicate([&SourceModule](const UEdGraphNode* Node) { return Node && Node->NodeGuid == SourceModule.Node->NodeGuid; });
				if (bIdIsFree)
				{
					MovedModule->NodeGuid = SourceModule.Node->NodeGuid;
				}
				// Copying into another package drops a call to a scratch pad the target doesn't share, which would leave it calling nothing.
				if (MovedModule->FunctionScript == nullptr)
				{
					MovedModule->FunctionScript = SourceModule.Node->FunctionScript;
				}
				RetargetScratchPadCall(*MovedModule, Chain, Context);
			}
		}
		else
		{
			// Already following the right neighbour, which is also the one move that would connect the module next to itself.
			const bool bIsSameStack = TargetModule.Stack.Usage == TargetStack->Usage && TargetModule.Stack.UsageId == TargetStack->UsageId;
			if (bIsSameStack && TargetModules.IndexOfByKey(TargetModule.Node) == InsertIndex)
			{
				return true;
			}
			if (TargetModule.Stack.Script == nullptr)
			{
				OutError = LOCTEXT("TargetScriptNotFound", "The module's script couldn't be found on the target.");
				return false;
			}
			FNiagaraStackGraphUtilities::MoveModule(*TargetModule.Stack.Script, *TargetModule.Node, TargetSystem, TargetHandleId, TargetStack->Usage, TargetStack->UsageId, InsertIndex, false, MovedModule);
		}
		if (MovedModule == nullptr)
		{
			OutError = LOCTEXT("ModuleMoveFailed", "The module couldn't be added to the target stack.");
			return false;
		}
		if (UNiagaraGraph* Graph = MovedModule->GetNiagaraGraph())
		{
			FNiagaraStackGraphUtilities::RelayoutGraph(*Graph);
			Graph->NotifyGraphNeedsRecompile();
		}
		Context.MarkTargetStacksChanged();
		if (TargetModule.Node == nullptr)
		{
			SyncCopiedModuleInputs(Chain, ModuleIndex, Context);
		}
		return true;
	}

	/** After the nearest earlier item both sides have, the placement every list in a diff uses. */
	template<typename ItemType, typename IdGetterType>
	int32 GetNeighbourInsertIndex(TConstArrayView<ItemType> SourceItems, int32 SourcePosition, TConstArrayView<ItemType> TargetItems, const FGuid& MovingId, IdGetterType GetId, const TMap<FGuid, FGuid>& PairedTargetIds)
	{
		for (int32 SourceIndex = SourcePosition - 1; SourceIndex >= 0; --SourceIndex)
		{
			const FGuid NeighbourId = GetId(SourceItems[SourceIndex]);
			const FGuid TargetNeighbourId = MapToTargetId(PairedTargetIds, NeighbourId);
			const int32 TargetIndex = TargetItems.IndexOfByPredicate([&TargetNeighbourId, &NeighbourId, &MovingId, &GetId](const ItemType& Candidate) { return GetId(Candidate) == TargetNeighbourId && NeighbourId != MovingId; });
			if (TargetIndex != INDEX_NONE)
			{
				return TargetIndex + 1;
			}
		}
		return 0;
	}

	/** A new script for a stage or event handler that keeps the source's usage id, so later diffs pair the two. */
	UNiagaraScript* CreateStackScript(UObject& Outer, const FVersionedNiagaraEmitterData& EmitterData, ENiagaraScriptUsage Usage, const FGuid& UsageId, FName BaseName)
	{
		UNiagaraScript* Script = NewObject<UNiagaraScript>(&Outer, MakeUniqueObjectName(&Outer, UNiagaraScript::StaticClass(), BaseName), RF_Transactional);
		Script->SetUsage(Usage);
		Script->SetUsageId(UsageId);
		Script->SetLatestSource(EmitterData.GraphSource);
		return Script;
	}

	void DestroyStackNodes(UNiagaraGraph& Graph, ENiagaraScriptUsage Usage, const FGuid& UsageId)
	{
		TArray<UNiagaraNode*> StackNodes;
		Graph.BuildTraversal(StackNodes, Usage, UsageId);
		for (UNiagaraNode* Node : StackNodes)
		{
			Node->Modify();
			Node->DestroyNode();
		}
	}

	/** By name, as the differ compares event sources and a revision can give an id to a different emitter; false when the target has no emitter of that name. */
	bool MapEventSourceEmitterId(const FGuid& SourceEmitterId, const FDiffApplyContext& Context, FGuid& OutTargetEmitterId)
	{
		OutTargetEmitterId = SourceEmitterId;
		if (!SourceEmitterId.IsValid())
		{
			return true;
		}
		// A source handler already reading from a missing emitter is copied as it is.
		const FNiagaraEmitterHandle* EventSource = Context.GetSource().GetEmitterHandles().FindByPredicate([&SourceEmitterId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == SourceEmitterId; });
		if (EventSource == nullptr)
		{
			return true;
		}
		const TArray<FNiagaraEmitterHandle>& TargetHandles = Context.GetTarget().GetEmitterHandles();
		const FNiagaraEmitterHandle* TargetEventSource = TargetHandles.FindByPredicate([EventSource](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetName() == EventSource->GetName(); });
		if (TargetEventSource == nullptr)
		{
			return false;
		}
		OutTargetEmitterId = TargetEventSource->GetId();
		return true;
	}

	FText MakeMissingEventSourceError(const FGuid& SourceEmitterId, const FDiffApplyContext& Context)
	{
		const FNiagaraEmitterHandle* EventSource = Context.GetSource().GetEmitterHandles().FindByPredicate([&SourceEmitterId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == SourceEmitterId; });
		return FText::Format(LOCTEXT("EventSourceNotInTarget", "The event is read from {0}, which {1} doesn't have; take that emitter as well."), EventSource ? FText::FromName(EventSource->GetName()) : FText::GetEmpty(), FText::FromString(Context.GetTarget().GetName()));
	}

	/** A copied emitter still reading events from an emitter the target lacks once everything is taken, e.g. its generator wasn't taken with it. */
	void ReportMissingEventSources(const FDiffApplyContext& Context, TArray<FText>& OutErrors)
	{
		for (const FNiagaraEmitterHandle& Handle : Context.GetTarget().GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard ? Handle.GetEmitterData() : nullptr;
			if (EmitterData == nullptr || !Context.CopiedEmitterHandleIds.Contains(Handle.GetId()))
			{
				continue;
			}
			for (const FNiagaraEventScriptProperties& EventHandler : EmitterData->GetEventHandlers())
			{
				FGuid TargetEmitterId;
				if (!MapEventSourceEmitterId(EventHandler.SourceEmitterID, Context, TargetEmitterId))
				{
					OutErrors.Add(FText::Format(LOCTEXT("ApplyErrorFormat", "{0}: {1}"), FText::FromName(Handle.GetName()), MakeMissingEventSourceError(EventHandler.SourceEmitterID, Context)));
				}
			}
		}
	}

	/** Copied emitters keep the source's handle ids in their event handlers, so those are remapped, including ones waiting for an emitter copied after them. */
	void RemapCopiedEventSources(const FDiffApplyContext& Context)
	{
		for (FNiagaraEmitterHandle& Handle : Context.GetTarget().GetEmitterHandles())
		{
			const FVersionedNiagaraEmitter Emitter = Handle.GetInstance();
			FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard ? Emitter.GetEmitterData() : nullptr;
			// The target's own emitters read target ids already, and mapping those by name could change what they read.
			if (EmitterData == nullptr || !Context.CopiedEmitterHandleIds.Contains(Handle.GetId()))
			{
				continue;
			}
			for (const FNiagaraEventScriptProperties& EventHandler : EmitterData->GetEventHandlers())
			{
				FGuid MappedId;
				if (MapEventSourceEmitterId(EventHandler.SourceEmitterID, Context, MappedId) && MappedId != EventHandler.SourceEmitterID && EventHandler.Script != nullptr)
				{
					Emitter.Emitter->Modify();
					EmitterData->GetEventHandlerByIdUnsafe(EventHandler.Script->GetUsageId())->SourceEmitterID = MappedId;
				}
			}
		}
	}

	bool ApplyEventSourceEmitter(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 LeafIndex, const FDiffApplyContext& Context, FText& OutError)
	{
		FPropertyOwner Source;
		FPropertyOwner Target;
		if (!ResolvePropertyOwner(Chain, LeafIndex, Context.GetSource(), Context.bApplyToNew, Source) || !ResolvePropertyOwner(Chain, LeafIndex, Context.GetTarget(), !Context.bApplyToNew, Target) || Target.Struct != FNiagaraEventScriptProperties::StaticStruct() || Source.Struct != Target.Struct)
		{
			OutError = LOCTEXT("EventHandlerNotFound", "The event handler couldn't be found on both sides.");
			return false;
		}
		const FNiagaraEventScriptProperties* SourceHandler = static_cast<const FNiagaraEventScriptProperties*>(Source.Data);
		FNiagaraEventScriptProperties* TargetHandler = static_cast<FNiagaraEventScriptProperties*>(Target.Data);
		FGuid TargetEmitterId;
		if (!MapEventSourceEmitterId(SourceHandler->SourceEmitterID, Context, TargetEmitterId))
		{
			OutError = MakeMissingEventSourceError(SourceHandler->SourceEmitterID, Context);
			return false;
		}
		FProperty* IdProperty = FindFProperty<FProperty>(FNiagaraEventScriptProperties::StaticStruct(), GET_MEMBER_NAME_CHECKED(FNiagaraEventScriptProperties, SourceEmitterID));
		Target.Object->Modify();
		TargetHandler->SourceEmitterID = TargetEmitterId;
		FPropertyChangedEvent ChangedEvent(IdProperty, EPropertyChangeType::ValueSet);
		ChangedEvent.SetActiveMemberProperty(FVersionedNiagaraEmitterData::StaticStruct()->FindPropertyByName(Target.EmitterDataMember));
		CastChecked<UNiagaraEmitter>(Target.Object)->PostEditChangeVersionedProperty(ChangedEvent, Target.EmitterVersion);
		return true;
	}

	bool ApplyEventHandlerStructure(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& HandlerEntry, FDiffApplyContext& Context, FText& OutError)
	{
		FNiagaraEmitterHandle* SourceHandle = FindChainEmitterHandle(Chain, Context.GetSource());
		FNiagaraEmitterHandle* TargetHandle = FindChainEmitterHandle(Chain, Context.GetTarget());
		FVersionedNiagaraEmitterData* SourceData = SourceHandle ? SourceHandle->GetEmitterData() : nullptr;
		FVersionedNiagaraEmitterData* TargetData = TargetHandle ? TargetHandle->GetEmitterData() : nullptr;
		UNiagaraScriptSource* TargetSource = TargetData ? Cast<UNiagaraScriptSource>(TargetData->GraphSource) : nullptr;
		if (SourceData == nullptr || TargetSource == nullptr || TargetSource->NodeGraph == nullptr)
		{
			OutError = LOCTEXT("EmitterNotFound", "The emitter couldn't be found on both sides.");
			return false;
		}
		const FVersionedNiagaraEmitter TargetEmitter = TargetHandle->GetInstance();
		const FGuid& UsageId = HandlerEntry.Locator.UsageId;
		const FNiagaraEventScriptProperties* SourceHandler = SourceData->GetEventHandlers().FindByPredicate([&UsageId](const FNiagaraEventScriptProperties& Candidate) { return Candidate.Script && Candidate.Script->GetUsageId() == UsageId; });
		const bool bTargetHasHandler = TargetData->GetEventHandlerByIdUnsafe(UsageId) != nullptr;
		FGuid TargetEventSourceId;
		if (SourceHandler && !bTargetHasHandler && !MapEventSourceEmitterId(SourceHandler->SourceEmitterID, Context, TargetEventSourceId))
		{
			OutError = MakeMissingEventSourceError(SourceHandler->SourceEmitterID, Context);
			return false;
		}

		// Created before the emitter is recorded, so undo restores the handler list before resetting it.
		UNiagaraScript* AddedScript = SourceHandler && !bTargetHasHandler ? CreateStackScript(*TargetEmitter.Emitter, *TargetData, ENiagaraScriptUsage::ParticleEventScript, UsageId, FName("EventScript")) : nullptr;
		FNiagaraSystemUpdateContext UpdateContext;
		UpdateContext.SetDestroyOnAdd(true);
		UpdateContext.Add(TargetEmitter, true);
		TargetEmitter.Emitter->Modify();
		TargetSource->NodeGraph->Modify();
		if (SourceHandler == nullptr)
		{
			if (bTargetHasHandler)
			{
				TargetEmitter.Emitter->RemoveEventHandlerByUsageId(UsageId, TargetEmitter.Version);
				DestroyStackNodes(*TargetSource->NodeGraph, ENiagaraScriptUsage::ParticleEventScript, UsageId);
			}
		}
		else if (AddedScript != nullptr)
		{
			FNiagaraEventScriptProperties Handler = *SourceHandler;
			Handler.Script = AddedScript;
			Handler.SourceEmitterID = TargetEventSourceId;
			TargetEmitter.Emitter->AddEventHandler(Handler, TargetEmitter.Version);
			FNiagaraStackGraphUtilities::ResetGraphForOutput(*TargetSource->NodeGraph, ENiagaraScriptUsage::ParticleEventScript, UsageId);
		}
		Context.MarkTargetStacksChanged();
		return true;
	}

	bool ApplySimulationStageStructure(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& StageEntry, FDiffApplyContext& Context, FText& OutError)
	{
		FNiagaraEmitterHandle* SourceHandle = FindChainEmitterHandle(Chain, Context.GetSource());
		FNiagaraEmitterHandle* TargetHandle = FindChainEmitterHandle(Chain, Context.GetTarget());
		FVersionedNiagaraEmitterData* SourceData = SourceHandle ? SourceHandle->GetEmitterData() : nullptr;
		FVersionedNiagaraEmitterData* TargetData = TargetHandle ? TargetHandle->GetEmitterData() : nullptr;
		UNiagaraScriptSource* TargetSource = TargetData ? Cast<UNiagaraScriptSource>(TargetData->GraphSource) : nullptr;
		if (SourceData == nullptr || TargetSource == nullptr || TargetSource->NodeGraph == nullptr)
		{
			OutError = LOCTEXT("EmitterNotFound", "The emitter couldn't be found on both sides.");
			return false;
		}
		const FGuid& UsageId = StageEntry.Locator.UsageId;
		const TArray<UNiagaraSimulationStageBase*> SourceStages(SourceData->GetSimulationStages());
		TArray<UNiagaraSimulationStageBase*> TargetStages(TargetData->GetSimulationStages());
		const int32 SourcePosition = SourceStages.IndexOfByPredicate([&UsageId](const UNiagaraSimulationStageBase* Stage) { return GetStageUsageId(Stage) == UsageId; });
		UNiagaraSimulationStageBase* TargetStage = nullptr;
		if (UNiagaraSimulationStageBase* const* Found = TargetStages.FindByPredicate([&UsageId](const UNiagaraSimulationStageBase* Stage) { return GetStageUsageId(Stage) == UsageId; }))
		{
			TargetStage = *Found;
		}
		if (StageEntry.Kind == ENiagaraDiffKind::Moved && (SourcePosition == INDEX_NONE || TargetStage == nullptr))
		{
			return FailPairedByName(OutError);
		}

		if (SourcePosition == INDEX_NONE)
		{
			if (TargetStage != nullptr && !UE::Niagara::AssetOperations::RemoveSimulationStage(*TargetStage, false))
			{
				OutError = LOCTEXT("StageRemoveFailed", "The simulation stage couldn't be removed, e.g. because it's inherited from a parent emitter.");
				return false;
			}
			Context.MarkTargetStacksChanged();
			return true;
		}

		const FVersionedNiagaraEmitter TargetEmitter = TargetHandle->GetInstance();
		if (TargetStage == nullptr)
		{
			// A plain duplicate keeps the stage's settings and merge id; its script is replaced by one on the target's graph.
			// Both are created before the emitter is recorded, so undo restores the stage list before resetting them.
			TargetStage = CastChecked<UNiagaraSimulationStageBase>(StaticDuplicateObject(SourceStages[SourcePosition], TargetEmitter.Emitter));
			TargetStage->Script = CreateStackScript(*TargetStage, *TargetData, ENiagaraScriptUsage::ParticleSimulationStageScript, UsageId, FName("SimulationStage"));
			TargetEmitter.Emitter->Modify();
			TargetSource->NodeGraph->Modify();
			TargetEmitter.Emitter->AddSimulationStage(TargetStage, TargetEmitter.Version);
			FNiagaraStackGraphUtilities::ResetGraphForOutput(*TargetSource->NodeGraph, ENiagaraScriptUsage::ParticleSimulationStageScript, UsageId);
			TargetStages.Add(TargetStage);
			UE::Niagara::AssetOperations::OnSimulationStageListChanged().Broadcast(TargetEmitter);
		}
		Context.MarkTargetStacksChanged();
		const int32 InsertIndex = GetNeighbourInsertIndex<UNiagaraSimulationStageBase*>(SourceStages, SourcePosition, TargetStages, UsageId, &GetStageUsageId, GetPairedTargetIds<UNiagaraSimulationStageBase*>(SourceStages, TargetStages, &GetStageUsageId, &GetStageKey, Context));
		if (TargetStages.IndexOfByKey(TargetStage) != InsertIndex && !UE::Niagara::AssetOperations::MoveSimulationStage(*TargetStage, InsertIndex, false))
		{
			OutError = LOCTEXT("StageMoveFailed", "The simulation stage couldn't be moved, e.g. because it's inherited from a parent emitter.");
			return false;
		}
		return true;
	}

	/** Standard and lightweight emitters share the renderer list calls but not a class. */
	struct FRendererOwner
	{
		UNiagaraEmitter* Emitter = nullptr;
		UNiagaraStatelessEmitter* StatelessEmitter = nullptr;
		FGuid Version;

		UObject* GetObject() const { return Emitter ? static_cast<UObject*>(Emitter) : StatelessEmitter; }

		void Add(UNiagaraRendererProperties* Renderer) const
		{
			if (Emitter != nullptr)
			{
				Emitter->AddRenderer(Renderer, Version);
			}
			else
			{
				StatelessEmitter->AddRenderer(Renderer, Version);
			}
		}

		void Remove(UNiagaraRendererProperties* Renderer) const
		{
			if (Emitter != nullptr)
			{
				Emitter->RemoveRenderer(Renderer, Version);
			}
			else
			{
				StatelessEmitter->RemoveRenderer(Renderer, Version);
			}
		}

		void Move(UNiagaraRendererProperties* Renderer, int32 NewIndex) const
		{
			if (Emitter != nullptr)
			{
				Emitter->MoveRenderer(Renderer, NewIndex, Version);
			}
			else
			{
				StatelessEmitter->MoveRenderer(Renderer, NewIndex, Version);
			}
		}
	};

	bool FindRendererOwner(TConstArrayView<const FNiagaraDiffEntry*> Chain, UNiagaraSystem& System, FRendererOwner& OutOwner, TArray<UNiagaraRendererProperties*>& OutRenderers)
	{
		FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, System);
		if (Handle == nullptr)
		{
			return false;
		}
		if (Handle->GetEmitterMode() == ENiagaraEmitterMode::Stateless)
		{
			OutOwner.StatelessEmitter = Handle->GetStatelessEmitter();
		}
		else
		{
			OutOwner.Emitter = Handle->GetInstance().Emitter;
			OutOwner.Version = Handle->GetInstance().Version;
		}
		OutRenderers = TArray<UNiagaraRendererProperties*>(GetRenderers(*Handle));
		return OutOwner.GetObject() != nullptr;
	}

	FGuid GetRendererMergeId(const UNiagaraRendererProperties* Renderer)
	{
		return Renderer ? Renderer->GetMergeId() : FGuid();
	}

	/** What the differ pairs renderers by when their merge ids differ. */
	FString GetRendererKey(const UNiagaraRendererProperties* Renderer)
	{
		return Renderer ? Renderer->GetClass()->GetPathName() : FString();
	}

	bool ApplyRendererStructure(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 RendererIndex, FDiffApplyContext& Context, FText& OutError)
	{
		const FGuid& MergeId = Chain[RendererIndex]->Locator.RendererMergeId;
		FRendererOwner SourceOwner;
		FRendererOwner TargetOwner;
		TArray<UNiagaraRendererProperties*> SourceRenderers;
		TArray<UNiagaraRendererProperties*> TargetRenderers;
		if (!FindRendererOwner(Chain, Context.GetSource(), SourceOwner, SourceRenderers) || !FindRendererOwner(Chain, Context.GetTarget(), TargetOwner, TargetRenderers))
		{
			OutError = LOCTEXT("EmitterNotFound", "The emitter couldn't be found on both sides.");
			return false;
		}
		const int32 SourcePosition = SourceRenderers.IndexOfByPredicate([&MergeId](const UNiagaraRendererProperties* Candidate) { return Candidate && Candidate->GetMergeId() == MergeId; });
		UNiagaraRendererProperties* const* TargetRenderer = TargetRenderers.FindByPredicate([&MergeId](const UNiagaraRendererProperties* Candidate) { return Candidate && Candidate->GetMergeId() == MergeId; });
		if (Chain[RendererIndex]->Kind == ENiagaraDiffKind::Moved && (SourcePosition == INDEX_NONE || TargetRenderer == nullptr))
		{
			return FailPairedByName(OutError);
		}

		if (SourcePosition == INDEX_NONE)
		{
			if (TargetRenderer == nullptr)
			{
				return true;
			}
			TargetOwner.Remove(*TargetRenderer);
			Context.MarkTargetStacksChanged();
			return true;
		}

		// After the nearest earlier renderer the target also has, matching how modules are placed.
		const TMap<FGuid, FGuid> PairedTargetIds = GetPairedTargetIds<UNiagaraRendererProperties*>(SourceRenderers, TargetRenderers, &GetRendererMergeId, &GetRendererKey, Context);
		int32 InsertIndex = 0;
		for (int32 SourceIndex = SourcePosition - 1; SourceIndex >= 0; --SourceIndex)
		{
			const FGuid NeighbourId = SourceRenderers[SourceIndex] ? SourceRenderers[SourceIndex]->GetMergeId() : FGuid();
			const FGuid TargetNeighbourId = MapToTargetId(PairedTargetIds, NeighbourId);
			const int32 TargetIndex = TargetRenderers.IndexOfByPredicate([&TargetNeighbourId, &NeighbourId, &MergeId](const UNiagaraRendererProperties* Candidate) { return Candidate && Candidate->GetMergeId() == TargetNeighbourId && NeighbourId != MergeId; });
			if (TargetIndex != INDEX_NONE)
			{
				InsertIndex = TargetIndex + 1;
				break;
			}
		}

		UNiagaraRendererProperties* Renderer = TargetRenderer ? *TargetRenderer : nullptr;
		if (Renderer == nullptr)
		{
			// A plain duplicate keeps the merge id, unlike the stack's paste, so later diffs pair it with the source again.
			Renderer = CastChecked<UNiagaraRendererProperties>(StaticDuplicateObject(SourceRenderers[SourcePosition], TargetOwner.GetObject()));
			TargetOwner.Add(Renderer);
			TargetRenderers.Add(Renderer);
		}
		const int32 CurrentIndex = TargetRenderers.IndexOfByKey(Renderer);
		// Moving past its own slot counts that slot, so the index is one lower when moving down.
		const int32 NewIndex = CurrentIndex < InsertIndex ? InsertIndex - 1 : InsertIndex;
		if (CurrentIndex != NewIndex)
		{
			TargetOwner.Move(Renderer, NewIndex);
		}
		Context.MarkTargetStacksChanged();
		return true;
	}

	FGuid GetStatelessModuleMergeId(const TObjectPtr<UNiagaraStatelessModule>& Module)
	{
		return Module ? Module->GetMergeId() : FGuid();
	}

	/** What the differ pairs lightweight modules by when their merge ids differ. */
	FString GetStatelessModuleKey(const TObjectPtr<UNiagaraStatelessModule>& Module)
	{
		return Module ? Module->GetClass()->GetPathName() : FString();
	}

	/** Lightweight modules are an editable array on the emitter, so they're edited as the details panel would. */
	bool ApplyStatelessModuleStructure(TConstArrayView<const FNiagaraDiffEntry*> Chain, const FNiagaraDiffEntry& ModuleEntry, FDiffApplyContext& Context, FText& OutError)
	{
		FNiagaraEmitterHandle* SourceHandle = FindChainEmitterHandle(Chain, Context.GetSource());
		FNiagaraEmitterHandle* TargetHandle = FindChainEmitterHandle(Chain, Context.GetTarget());
		UNiagaraStatelessEmitter* SourceEmitter = SourceHandle ? SourceHandle->GetStatelessEmitter() : nullptr;
		UNiagaraStatelessEmitter* TargetEmitter = TargetHandle ? TargetHandle->GetStatelessEmitter() : nullptr;
		FArrayProperty* ModulesProperty = FindFProperty<FArrayProperty>(UNiagaraStatelessEmitter::StaticClass(), FName("Modules"));
		if (SourceEmitter == nullptr || TargetEmitter == nullptr || ModulesProperty == nullptr)
		{
			OutError = LOCTEXT("StatelessEmitterNotFound", "The lightweight emitter couldn't be found on both sides.");
			return false;
		}

		const FGuid& MergeId = ModuleEntry.Locator.StatelessModuleMergeId;
		const TArray<TObjectPtr<UNiagaraStatelessModule>>& SourceModules = SourceEmitter->GetModules();
		TArray<TObjectPtr<UNiagaraStatelessModule>>& TargetModules = *ModulesProperty->ContainerPtrToValuePtr<TArray<TObjectPtr<UNiagaraStatelessModule>>>(TargetEmitter);
		const int32 SourcePosition = SourceModules.IndexOfByPredicate([&MergeId](const TObjectPtr<UNiagaraStatelessModule>& Module) { return GetStatelessModuleMergeId(Module) == MergeId; });
		const int32 TargetPosition = TargetModules.IndexOfByPredicate([&MergeId](const TObjectPtr<UNiagaraStatelessModule>& Module) { return GetStatelessModuleMergeId(Module) == MergeId; });
		if (SourcePosition == INDEX_NONE && TargetPosition == INDEX_NONE)
		{
			return true;
		}
		if (ModuleEntry.Kind == ENiagaraDiffKind::Moved && (SourcePosition == INDEX_NONE || TargetPosition == INDEX_NONE))
		{
			return FailPairedByName(OutError);
		}
		// Placed after the neighbour it follows on the source, counted without itself.
		const int32 NeighbourIndex = SourcePosition != INDEX_NONE ? GetNeighbourInsertIndex<TObjectPtr<UNiagaraStatelessModule>>(SourceModules, SourcePosition, TargetModules, MergeId, &GetStatelessModuleMergeId, GetPairedTargetIds<TObjectPtr<UNiagaraStatelessModule>>(SourceModules, TargetModules, &GetStatelessModuleMergeId, &GetStatelessModuleKey, Context)) : INDEX_NONE;
		const int32 InsertIndex = TargetPosition != INDEX_NONE && TargetPosition < NeighbourIndex ? NeighbourIndex - 1 : NeighbourIndex;
		if (TargetPosition != INDEX_NONE && TargetPosition == InsertIndex)
		{
			return true;
		}

		TargetEmitter->Modify();
		TargetEmitter->PreEditChange(ModulesProperty);
		EPropertyChangeType::Type ChangeType = EPropertyChangeType::ValueSet;
		if (SourcePosition == INDEX_NONE)
		{
			TargetModules.RemoveAt(TargetPosition);
			ChangeType = EPropertyChangeType::ArrayRemove;
		}
		else
		{
			UNiagaraStatelessModule* Module = TargetPosition != INDEX_NONE ? TargetModules[TargetPosition].Get() : CastChecked<UNiagaraStatelessModule>(StaticDuplicateObject(SourceModules[SourcePosition], TargetEmitter));
			// Posted as a value change rather than an add, which would treat the copy as a new module to initialize.
			if (TargetPosition != INDEX_NONE)
			{
				TargetModules.RemoveAt(TargetPosition);
			}
			TargetModules.Insert(Module, InsertIndex);
		}
		FPropertyChangedEvent ChangedEvent(ModulesProperty, ChangeType);
		TargetEmitter->PostEditChangeProperty(ChangedEvent);
		Context.MarkTargetStacksChanged();
		return true;
	}

	bool ApplyEmitterStructure(const FNiagaraDiffEntry& EmitterEntry, FDiffApplyContext& Context, FText& OutError)
	{
		UNiagaraSystem& SourceSystem = Context.GetSource();
		UNiagaraSystem& TargetSystem = Context.GetTarget();
		const FNiagaraEmitterHandle* SourceHandle = FindEmitterHandle(SourceSystem, EmitterEntry);
		const FNiagaraEmitterHandle* TargetHandle = FindEmitterHandle(TargetSystem, EmitterEntry);
		if (SourceHandle == nullptr && TargetHandle == nullptr)
		{
			return true;
		}
		if (SourceHandle == nullptr)
		{
			UE::Niagara::AssetOperations::DeleteEmitter(TargetSystem, *TargetHandle, false); //-V595
			Context.MarkTargetStacksChanged();
			return true;
		}

		FGuid TargetHandleId = TargetHandle ? TargetHandle->GetId() : FGuid();
		if (!TargetHandleId.IsValid())
		{
			// Handle ids can't be kept, so later diffs pair the copy with the source by name.
			TargetHandleId = UE::Niagara::AssetOperations::CopyEmitterHandle(SourceSystem, *SourceHandle, TargetSystem, SourceHandle->GetName(), false, true);
			if (!TargetHandleId.IsValid())
			{
				OutError = LOCTEXT("EmitterCopyFailed", "The emitter couldn't be copied into the target.");
				return false;
			}
			if (const FNiagaraEmitterHandle* CopiedHandle = TargetSystem.GetEmitterHandles().FindByPredicate([&TargetHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == TargetHandleId; }))
			{
				RetargetSystemScratchPadCalls(*CopiedHandle, Context);
			}
			Context.CopiedEmitterHandleIds.Add(TargetHandleId);
			RemapCopiedEventSources(Context);
			Context.MarkTargetStacksChanged();
		}

		// After the nearest earlier emitter the target also has, as modules and renderers are placed.
		const TArray<FNiagaraEmitterHandle>& SourceHandles = SourceSystem.GetEmitterHandles();
		TArray<FNiagaraEmitterHandle>& TargetHandles = TargetSystem.GetEmitterHandles();
		const int32 SourcePosition = SourceHandles.IndexOfByPredicate([SourceHandle](const FNiagaraEmitterHandle& Candidate) { return &Candidate == SourceHandle; });
		int32 InsertIndex = 0;
		for (int32 SourceIndex = SourcePosition - 1; SourceIndex >= 0; --SourceIndex)
		{
			const FNiagaraEmitterHandle& Neighbour = SourceHandles[SourceIndex];
			const int32 TargetIndex = TargetHandles.IndexOfByPredicate([&Neighbour, &TargetHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() != TargetHandleId && (Candidate.GetId() == Neighbour.GetId() || Candidate.GetName() == Neighbour.GetName()); });
			if (TargetIndex != INDEX_NONE)
			{
				InsertIndex = TargetIndex + 1;
				break;
			}
		}
		const int32 CurrentIndex = TargetHandles.IndexOfByPredicate([&TargetHandleId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == TargetHandleId; });
		const int32 NewIndex = CurrentIndex < InsertIndex ? InsertIndex - 1 : InsertIndex;
		if (CurrentIndex == INDEX_NONE || CurrentIndex == NewIndex)
		{
			return CurrentIndex != INDEX_NONE;
		}

		// Reordering invalidates the indices cached by live handle views.
		UE::Niagara::AssetOperations::OnPreEmitterListChange().Broadcast(TargetSystem);
		FNiagaraEditorUtilities::KillSystemInstances(TargetSystem);
		TargetSystem.Modify();
		FNiagaraEmitterHandle MovedHandle = TargetHandles[CurrentIndex];
		TargetHandles.RemoveAt(CurrentIndex);
		TargetHandles.Insert(MovedHandle, NewIndex);
		TargetSystem.ComputeEmittersExecutionOrder();
		UE::Niagara::AssetOperations::FinishEmitterListChange(TargetSystem);
		Context.MarkTargetStacksChanged();
		return true;
	}

	bool IsSettingSupported(ENiagaraDiffSetting Setting)
	{
		switch (Setting)
		{
			case ENiagaraDiffSetting::EmitterEnabled:
			case ENiagaraDiffSetting::EmitterName:
			case ENiagaraDiffSetting::ModuleEnabled:
			case ENiagaraDiffSetting::EventSourceEmitter:
			case ENiagaraDiffSetting::ModuleScript:
			case ENiagaraDiffSetting::ModuleVersion:
				return true;
			default:
				return false;
		}
	}

	/** Script and version changes go through the stack, which upgrades the module's inputs as the version menu does. */
	bool ApplyModuleScriptOrVersion(TConstArrayView<const FNiagaraDiffEntry*> Chain, FDiffApplyContext& Context, FText& OutError)
	{
		const int32 ModuleIndex = FindLinkIndex(Chain, ENiagaraDiffCategory::Module);
		UNiagaraNodeFunctionCall* SourceNode = ModuleIndex != INDEX_NONE ? FindSourceModule(Chain, *Chain[ModuleIndex], Context).Node : nullptr;
		const FNiagaraDiffStackFocus Focus = ModuleIndex != INDEX_NONE ? MakeSideStackFocus(Chain.Left(ModuleIndex + 1), !Context.bApplyToNew) : FNiagaraDiffStackFocus();
		UNiagaraStackEntry* TargetRoot = SourceNode ? FindFocusOwnerRoot(Context.GetTargetViewModel(), Focus) : nullptr;
		UNiagaraStackModuleItem* TargetItem = TargetRoot ? Cast<UNiagaraStackModuleItem>(FindFocusRow(*TargetRoot, Focus)) : nullptr;
		if (SourceNode == nullptr || TargetItem == nullptr)
		{
			OutError = LOCTEXT("ModuleNotFound", "The module couldn't be found on both sides.");
			return false;
		}
		UNiagaraScript* TargetScript = MapScriptToTarget(SourceNode->FunctionScript, Chain, Context);
		if (TargetScript == nullptr)
		{
			OutError = LOCTEXT("ModuleScriptNotFound", "The module's script couldn't be found for the target.");
			return false;
		}
		if (TargetItem->GetModuleNode().FunctionScript != TargetScript)
		{
			TargetItem->ReassignModuleScript(TargetScript);
		}
		if (TargetItem->GetModuleNode().SelectedScriptVersion != SourceNode->SelectedScriptVersion)
		{
			TargetItem->ChangeScriptVersion(SourceNode->SelectedScriptVersion);
		}
		Context.MarkTargetStacksChanged();
		return true;
	}

	bool ApplySetting(TConstArrayView<const FNiagaraDiffEntry*> Chain, int32 LeafIndex, FDiffApplyContext& Context, FText& OutError)
	{
		const FNiagaraDiffEntry& Leaf = *Chain[LeafIndex];
		switch (Leaf.Locator.Setting)
		{
			case ENiagaraDiffSetting::EmitterEnabled:
			{
				FNiagaraEmitterHandle* SourceHandle = FindChainEmitterHandle(Chain, Context.GetSource());
				FNiagaraEmitterHandle* TargetHandle = FindChainEmitterHandle(Chain, Context.GetTarget());
				if (SourceHandle == nullptr || TargetHandle == nullptr)
				{
					OutError = LOCTEXT("EmitterNotFound", "The emitter couldn't be found on both sides.");
					return false;
				}
				Context.GetTarget().Modify();
				TargetHandle->SetIsEnabled(SourceHandle->GetIsEnabled(), Context.GetTarget(), true);
				return true;
			}
			case ENiagaraDiffSetting::EmitterName:
			{
				FNiagaraEmitterHandle* SourceHandle = FindChainEmitterHandle(Chain, Context.GetSource());
				FNiagaraEmitterHandle* TargetHandle = FindChainEmitterHandle(Chain, Context.GetTarget());
				if (SourceHandle == nullptr || TargetHandle == nullptr)
				{
					OutError = LOCTEXT("EmitterNotFound", "The emitter couldn't be found on both sides.");
					return false;
				}
				// Renaming makes a taken name unique rather than failing, which would leave a different name than the source's, e.g. when two emitters swap names.
				const FName SourceName = SourceHandle->GetName();
				const FGuid TargetId = TargetHandle->GetId();
				if (Context.GetTarget().GetEmitterHandles().ContainsByPredicate([&SourceName, &TargetId](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() != TargetId && Candidate.GetName() == SourceName; }))
				{
					OutError = FText::Format(LOCTEXT("EmitterNameTaken", "Another emitter in {0} is already called {1}; rename that one first."), FText::FromString(Context.GetTarget().GetName()), FText::FromName(SourceName));
					return false;
				}
				if (!UE::Niagara::AssetOperations::RenameEmitter(Context.GetTarget(), *TargetHandle, SourceName, false))
				{
					OutError = LOCTEXT("EmitterRenameFailed", "The emitter couldn't be renamed.");
					return false;
				}
				Context.MarkTargetStacksChanged();
				return true;
			}
			case ENiagaraDiffSetting::ModuleEnabled:
			{
				const int32 ModuleIndex = FindLinkIndex(Chain, ENiagaraDiffCategory::Module);
				UNiagaraNodeFunctionCall* SourceNode = ModuleIndex != INDEX_NONE ? FindSourceModule(Chain, *Chain[ModuleIndex], Context).Node : nullptr;
				UNiagaraNodeFunctionCall* TargetNode = ModuleIndex != INDEX_NONE ? FindTargetModule(Chain, *Chain[ModuleIndex], Context).Node : nullptr;
				if (SourceNode == nullptr || TargetNode == nullptr)
				{
					OutError = LOCTEXT("ModuleNotFound", "The module couldn't be found on both sides.");
					return false;
				}
				FNiagaraStackGraphUtilities::SetModuleIsEnabled(*TargetNode, FNiagaraStackGraphUtilities::GetModuleIsEnabled(*SourceNode).Get(true));
				return true;
			}
			case ENiagaraDiffSetting::ModuleScript:
			case ENiagaraDiffSetting::ModuleVersion:
				return ApplyModuleScriptOrVersion(Chain, Context, OutError);
			case ENiagaraDiffSetting::EventSourceEmitter:
				return ApplyEventSourceEmitter(Chain, LeafIndex, Context, OutError);
			default:
				OutError = LOCTEXT("SettingNotSupported", "Applying this setting isn't supported yet.");
				return false;
		}
	}

	struct FPendingApply
	{
		const TArray<const FNiagaraDiffEntry*>* Chain = nullptr;
		int32 ApplyIndex = INDEX_NONE;

		const FNiagaraDiffEntry& GetEntry() const { return *(*Chain)[ApplyIndex]; }

		/** The entry holding the list the item is in; null for emitters, which are at the top. */
		const FNiagaraDiffEntry* GetListEntry() const { return ApplyIndex > 0 ? (*Chain)[ApplyIndex - 1] : nullptr; }
	};

	bool IsPlacedByPosition(const FNiagaraDiffEntry& Entry)
	{
		const bool bIsStructural = Entry.Kind == ENiagaraDiffKind::Added || Entry.Kind == ENiagaraDiffKind::Removed || Entry.Kind == ENiagaraDiffKind::Moved;
		const bool bIsListItem = Entry.Category == ENiagaraDiffCategory::Module || Entry.Category == ENiagaraDiffCategory::Emitter || Entry.Category == ENiagaraDiffCategory::Renderer || Entry.Category == ENiagaraDiffCategory::SimulationStage || Entry.Category == ENiagaraDiffCategory::StatelessModule;
		return bIsStructural && bIsListItem;
	}

	/** INDEX_NONE when the source doesn't have the item. */
	int32 FindSourceListPosition(const FPendingApply& Apply, const FDiffApplyContext& Context)
	{
		TConstArrayView<const FNiagaraDiffEntry*> Chain = *Apply.Chain;
		const FNiagaraDiffEntry& Entry = Apply.GetEntry();
		UNiagaraSystem& Source = Context.GetSource();
		switch (Entry.Category)
		{
			case ENiagaraDiffCategory::Module:
			{
				const FFoundModule Module = FindSourceModule(Chain, Entry, Context);
				return Module.Node ? GetStackModules(Module.Stack).IndexOfByKey(Module.Node) : INDEX_NONE;
			}
			case ENiagaraDiffCategory::Emitter:
			{
				const FNiagaraEmitterHandle* Handle = FindEmitterHandle(Source, Entry);
				return Handle ? Source.GetEmitterHandles().IndexOfByPredicate([Handle](const FNiagaraEmitterHandle& Candidate) { return &Candidate == Handle; }) : INDEX_NONE;
			}
			case ENiagaraDiffCategory::Renderer:
			{
				const FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, Source);
				return Handle ? GetRenderers(*Handle).IndexOfByPredicate([&Entry](const UNiagaraRendererProperties* Candidate) { return Candidate && Candidate->GetMergeId() == Entry.Locator.RendererMergeId; }) : INDEX_NONE;
			}
			case ENiagaraDiffCategory::SimulationStage:
			{
				const FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, Source);
				const FVersionedNiagaraEmitterData* EmitterData = Handle ? Handle->GetEmitterData() : nullptr;
				return EmitterData ? EmitterData->GetSimulationStages().IndexOfByPredicate([&Entry](const UNiagaraSimulationStageBase* Stage) { return GetStageUsageId(Stage) == Entry.Locator.UsageId; }) : INDEX_NONE;
			}
			case ENiagaraDiffCategory::StatelessModule:
			{
				const FNiagaraEmitterHandle* Handle = FindChainEmitterHandle(Chain, Source);
				const UNiagaraStatelessEmitter* StatelessEmitter = Handle ? Handle->GetStatelessEmitter() : nullptr;
				return StatelessEmitter ? StatelessEmitter->GetModules().IndexOfByPredicate([&Entry](const TObjectPtr<UNiagaraStatelessModule>& Module) { return GetStatelessModuleMergeId(Module) == Entry.Locator.StatelessModuleMergeId; }) : INDEX_NONE;
			}
			default:
				return INDEX_NONE;
		}
	}

	/** Placing after the source neighbour only rebuilds a list's order if its items go in source order, all before anything inside them; emitters and their names go first so event handlers find them. */
	TArray<FPendingApply> OrderForApply(TConstArrayView<FPendingApply> Pending, const FDiffApplyContext& Context)
	{
		TMap<const FNiagaraDiffEntry*, TArray<TPair<int32, FPendingApply>>> ItemsByList;
		for (const FPendingApply& Apply : Pending)
		{
			if (IsPlacedByPosition(Apply.GetEntry()))
			{
				ItemsByList.FindOrAdd(Apply.GetListEntry()).Emplace(FindSourceListPosition(Apply, Context), Apply);
			}
		}

		TArray<FPendingApply> Ordered;
		for (const FPendingApply& Apply : Pending)
		{
			if (!IsPlacedByPosition(Apply.GetEntry()))
			{
				Ordered.Add(Apply);
				continue;
			}
			TArray<TPair<int32, FPendingApply>> ListItems;
			if (ItemsByList.RemoveAndCopyValue(Apply.GetListEntry(), ListItems))
			{
				Algo::StableSortBy(ListItems, &TPair<int32, FPendingApply>::Key);
				for (const TPair<int32, FPendingApply>& Item : ListItems)
				{
					Ordered.Add(Item.Value);
				}
			}
		}
		Algo::StableSortBy(Ordered, [](const FPendingApply& Apply) { return Apply.GetEntry().Category == ENiagaraDiffCategory::Emitter || Apply.GetEntry().Locator.Setting == ENiagaraDiffSetting::EmitterName ? 0 : 1; });
		return Ordered;
	}
}

namespace UE::Niagara::Diff
{
	int32 FindApplyEntry(TConstArrayView<const FNiagaraDiffEntry*> RootFirstChain, FText& OutReason)
	{
		using namespace NiagaraDiffApplyPrivate;

		if (RootFirstChain.IsEmpty())
		{
			OutReason = LOCTEXT("NothingSelected", "Nothing is selected.");
			return INDEX_NONE;
		}
		const int32 LeafIndex = RootFirstChain.Num() - 1;
		const FNiagaraDiffEntry& Leaf = *RootFirstChain[LeafIndex];

		// Scratch pads are taken whole: merging two versions of a graph isn't supported.
		const int32 ScratchPadsIndex = FindLinkIndex(RootFirstChain, ENiagaraDiffCategory::ScratchPad);
		if (ScratchPadsIndex != INDEX_NONE)
		{
			if (ScratchPadsIndex + 1 > LeafIndex)
			{
				OutReason = LOCTEXT("SelectChange", "Select a change, or a group of changes, to take.");
				return INDEX_NONE;
			}
			return ScratchPadsIndex + 1;
		}

		// A user parameter is applied whole, including the properties of a data interface.
		const int32 UserParametersIndex = FindLinkIndex(RootFirstChain, ENiagaraDiffCategory::UserParameter);
		if (UserParametersIndex != INDEX_NONE)
		{
			if (UserParametersIndex + 1 > LeafIndex)
			{
				OutReason = LOCTEXT("SelectChange", "Select a change, or a group of changes, to take.");
				return INDEX_NONE;
			}
			return UserParametersIndex + 1;
		}

		if (Leaf.Kind == ENiagaraDiffKind::Container)
		{
			OutReason = LOCTEXT("SelectChange", "Select a change, or a group of changes, to take.");
			return INDEX_NONE;
		}

		// A change anywhere inside a module input, e.g. in one of its dynamic inputs, takes the whole input.
		const int32 ModuleIndex = FindLinkIndex(RootFirstChain, ENiagaraDiffCategory::Module);
		if (ModuleIndex != INDEX_NONE && RootFirstChain.IsValidIndex(ModuleIndex + 1) && RootFirstChain[ModuleIndex + 1]->Category == ENiagaraDiffCategory::Input)
		{
			return ModuleIndex + 1;
		}

		const bool bIsStructural = Leaf.Kind == ENiagaraDiffKind::Added || Leaf.Kind == ENiagaraDiffKind::Removed || Leaf.Kind == ENiagaraDiffKind::Moved;
		const bool bIsListItem = Leaf.Category == ENiagaraDiffCategory::Module || Leaf.Category == ENiagaraDiffCategory::Emitter || Leaf.Category == ENiagaraDiffCategory::EventHandler || Leaf.Category == ENiagaraDiffCategory::SimulationStage || Leaf.Category == ENiagaraDiffCategory::StatelessModule;
		if (bIsStructural && (bIsListItem || (Leaf.Category == ENiagaraDiffCategory::Renderer && Leaf.Locator.RendererMergeId.IsValid())))
		{
			return LeafIndex;
		}
		if (bIsStructural)
		{
			OutReason = LOCTEXT("StructuralNotSupported", "Adding, removing and moving isn't supported yet.");
			return INDEX_NONE;
		}

		if (Leaf.Locator.Setting != ENiagaraDiffSetting::None)
		{
			if (!IsSettingSupported(Leaf.Locator.Setting))
			{
				OutReason = LOCTEXT("SettingNotSupported", "Applying this setting isn't supported yet.");
				return INDEX_NONE;
			}
			return LeafIndex;
		}
		if (Leaf.Category == ENiagaraDiffCategory::Property && !(Leaf.Locator.PropertyPath == FPropertySoftPath()))
		{
			return LeafIndex;
		}
		OutReason = LOCTEXT("NotSupported", "Taking this change isn't supported yet.");
		return INDEX_NONE;
	}

	FNiagaraSystemViewModel& FDiffApplyContext::GetSourceViewModel()
	{
		if (!SourceViewModel.IsValid())
		{
			SourceViewModel = CreateDiffSystemViewModel(GetSource());
		}
		return *SourceViewModel;
	}

	FNiagaraSystemViewModel& FDiffApplyContext::GetTargetViewModel()
	{
		if (!TargetViewModel.IsValid())
		{
			TargetViewModel = FNiagaraEditorModule::Get().GetExistingViewModelForSystem(&GetTarget());
			// An open editor's stacks refresh on its tick, so changes made before this still need a refresh; a new one is built from them.
			if (!TargetViewModel.IsValid())
			{
				TargetViewModel = CreateDiffSystemViewModel(GetTarget(), false);
				bOwnsTargetViewModel = true;
				bTargetStacksChanged = false;
			}
		}
		if (bTargetStacksChanged)
		{
			TargetViewModel->RefreshAll();
			bTargetStacksChanged = false;
		}
		return *TargetViewModel;
	}

	FDiffApplyContext::~FDiffApplyContext()
	{
		if (SourceViewModel.IsValid())
		{
			SourceViewModel->Cleanup();
		}
		if (TargetViewModel.IsValid() && bOwnsTargetViewModel)
		{
			TargetViewModel->Cleanup();
		}
		else if (bTargetStacksChanged)
		{
			// Taking only scratch pads never needs the view model, but an open editor still has to show them.
			const TSharedPtr<FNiagaraSystemViewModel> OpenViewModel = TargetViewModel.IsValid() ? TargetViewModel : FNiagaraEditorModule::Get().GetExistingViewModelForSystem(&GetTarget());
			if (OpenViewModel.IsValid())
			{
				OpenViewModel->RefreshAll();
			}
		}
	}

	int32 ApplyChanges(TConstArrayView<TArray<const FNiagaraDiffEntry*>> RootFirstChains, FDiffApplyContext& Context, TArray<FText>& OutErrors)
	{
		using namespace NiagaraDiffApplyPrivate;

		TArray<TArray<const FNiagaraDiffEntry*>> LeafChains;
		for (const TArray<const FNiagaraDiffEntry*>& RootFirstChain : RootFirstChains)
		{
			GatherApplicableChains(RootFirstChain, LeafChains);
		}
		TArray<FPendingApply> Pending;
		TSet<const FNiagaraDiffEntry*> Seen;
		for (const TArray<const FNiagaraDiffEntry*>& LeafChain : LeafChains)
		{
			FText Reason;
			const int32 ApplyIndex = FindApplyEntry(LeafChain, Reason);
			if (ApplyIndex != INDEX_NONE && !Seen.Contains(LeafChain[ApplyIndex]))
			{
				Seen.Add(LeafChain[ApplyIndex]);
				Pending.Add({ &LeafChain, ApplyIndex });
			}
		}

		int32 NumApplied = 0;
		for (const FPendingApply& Apply : OrderForApply(Pending, Context))
		{
			FText Error;
			if (ApplyChange(*Apply.Chain, Context, Error))
			{
				++NumApplied;
			}
			else
			{
				OutErrors.Add(FText::Format(LOCTEXT("ApplyErrorFormat", "{0}: {1}"), (*Apply.Chain)[Apply.ApplyIndex]->Label, Error));
			}
		}
		ReportMissingEventSources(Context, OutErrors);
		return NumApplied;
	}

	bool CanApplyChanges(TConstArrayView<const FNiagaraDiffEntry*> RootFirstChain, FText& OutReason)
	{
		using namespace NiagaraDiffApplyPrivate;

		TArray<TArray<const FNiagaraDiffEntry*>> LeafChains;
		GatherApplicableChains(RootFirstChain, LeafChains);
		if (LeafChains.IsEmpty())
		{
			OutReason = LOCTEXT("NothingToTake", "Select a difference, or a group of differences, to take.");
			return false;
		}
		for (const TArray<const FNiagaraDiffEntry*>& LeafChain : LeafChains)
		{
			if (FindApplyEntry(LeafChain, OutReason) != INDEX_NONE)
			{
				return true;
			}
		}
		return false;
	}

	bool ApplyChange(TConstArrayView<const FNiagaraDiffEntry*> RootFirstChain, FDiffApplyContext& Context, FText& OutError)
	{
		using namespace NiagaraDiffApplyPrivate;

		const int32 ApplyIndex = FindApplyEntry(RootFirstChain, OutError);
		if (ApplyIndex == INDEX_NONE || Context.OldSystem == nullptr || Context.NewSystem == nullptr)
		{
			return false;
		}
		const FNiagaraDiffEntry& ApplyEntry = *RootFirstChain[ApplyIndex];
		if (ApplyEntry.Category == ENiagaraDiffCategory::Module)
		{
			return ApplyModuleStructure(RootFirstChain, ApplyIndex, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::ScratchPad)
		{
			return ApplyScratchPad(RootFirstChain, ApplyIndex, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::Emitter)
		{
			return ApplyEmitterStructure(ApplyEntry, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::EventHandler)
		{
			return ApplyEventHandlerStructure(RootFirstChain, ApplyEntry, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::SimulationStage)
		{
			return ApplySimulationStageStructure(RootFirstChain, ApplyEntry, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::StatelessModule)
		{
			return ApplyStatelessModuleStructure(RootFirstChain, ApplyEntry, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::Renderer && ApplyEntry.Kind != ENiagaraDiffKind::Changed)
		{
			return ApplyRendererStructure(RootFirstChain, ApplyIndex, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::Input)
		{
			return ApplyModuleInput(RootFirstChain, ApplyIndex, Context, OutError);
		}
		if (ApplyEntry.Category == ENiagaraDiffCategory::UserParameter)
		{
			return ApplyUserParameter(ApplyEntry, Context, OutError);
		}
		if (ApplyEntry.Locator.Setting != ENiagaraDiffSetting::None)
		{
			return ApplySetting(RootFirstChain, ApplyIndex, Context, OutError);
		}
		return ApplyProperty(RootFirstChain, ApplyIndex, Context, OutError);
	}
}

#undef LOCTEXT_NAMESPACE
