// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEditorSubsystemPrivate.h"

#include "Algo/AnyOf.h"
#include "AudioEditorScriptingUtils.h"
#include "Sound/SoundWave.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSourceParameterEdits.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "SubsonicEventCollectionEditorSubsystem"

namespace UE::Subsonic::EventCollectionEditorSubsystemSourceParametersPrivate
{
	using namespace EventCollectionEditorSubsystemPrivate;

	// A source parameter store an action holds, with the sound its candidates resolve against and the names it withholds.
	struct FStoreTarget
	{
		FGeneratorSourceParameterStore* Store = nullptr;
		Editor::SourceParameterEdits::FStoreSound Sound;
		TSet<FName> Hidden;
	};

	// The store at StorePath in the action memory Memory; null when StorePath names no editable store. Memory is the
	// action's own, which the edit paths write through the store.
	FStoreTarget ResolveStore(const void* Memory, const UScriptStruct& ActionStruct, FName StorePath)
	{
		FStoreTarget Target;
		const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Memory, &ActionStruct, StorePath);
		const UScriptStruct* StoreStruct = GetStructType(Resolved.Property);
		if (StoreStruct != FGeneratorSourceParameterStore::StaticStruct() || !IsEditableInEditor(*Resolved.Property))
		{
			return Target;
		}

		Target.Store = static_cast<FGeneratorSourceParameterStore*>(const_cast<void*>(Resolved.ValueAddress));
		Target.Hidden = Editor::SourceParameterEdits::ParseHiddenParameterNames(Resolved.Property->GetMetaData(TEXT("HiddenSourceParameters")));

		const FString PathText = StorePath.ToString();
		int32 SeparatorIndex = INDEX_NONE;
		if (!PathText.FindLastChar(TEXT('.'), SeparatorIndex))
		{
			return Target;
		}

		const FName ContextPath(*PathText.Left(SeparatorIndex));
		const Core::BindingUtils::FResolvedActionProperty Context = Core::BindingUtils::ResolvePropertyByPath(Memory, &ActionStruct, ContextPath);
		const UScriptStruct* ContextStruct = GetStructType(Context.Property);
		if (!ContextStruct || !Context.ValueAddress)
		{
			return Target;
		}

		// A sound context is a FGeneratorSourceContext, or a struct of a sound kind and the store (see
		// FGeneratorSourcePlayContext::Sound).
		const FStructProperty* SoundKindProperty = CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, Sound)));
		const FStructProperty* StoreProperty = CastField<FStructProperty>(ContextStruct->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlayContext, SourceParameters)));
		const void* ContextStoreAddress = StoreProperty ? StoreProperty->ContainerPtrToValuePtr<void>(Context.ValueAddress) : nullptr;
		const bool bIsStoreOfContext = ContextStoreAddress && ContextStoreAddress == Target.Store;
		const bool bIsPlayContext = bIsStoreOfContext && SoundKindProperty && SoundKindProperty->Struct == FInstancedStruct::StaticStruct();
		const bool bIsSoundContext = ContextStruct == FGeneratorSourceContext::StaticStruct();
		if (!bIsPlayContext && !bIsSoundContext)
		{
			return Target;
		}

		// The context property's own HiddenSourceParameters.
		Target.Hidden = Editor::SourceParameterEdits::ParseHiddenParameterNames(Context.Property->GetMetaData(TEXT("HiddenSourceParameters")));
		Target.Sound.bIsContextStore = true;
		if (bIsSoundContext)
		{
			const FGeneratorSourceContext* SoundContext = static_cast<const FGeneratorSourceContext*>(Context.ValueAddress);
			Target.Sound.Sound = SoundContext->Sound;
			return Target;
		}

		// The MetaSound kind's MetaSound Source, or Single mode's wave, whose inputs are candidates; a selector offers the
		// built-ins alone, as does a MetaSound Patch, which plays nothing yet.
		const FInstancedStruct* Kind = SoundKindProperty->ContainerPtrToValuePtr<FInstancedStruct>(Context.ValueAddress);
		bool bIsSoundSet = false;
		Target.Sound.Sound = Editor::PlayActionCardModel::FindKindSound(*Kind, true /* bLoad */, bIsSoundSet);
		return Target;
	}

	// The store StorePath names on an action of the event EventName, raising when there is none. With EAssetAccess::Write
	// the event must be local.
	FStoreTarget FindStore(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex, FName StorePath, EAssetAccess Access)
	{
		const Core::FSubsonicEvent* Event = Access == EAssetAccess::Write ? FindLocalEvent(FunctionName, Collection, EventName) : Collection.GetDefinition().FindEffectiveEvent(EventName);
		if (!Event)
		{
			if (Access == EAssetAccess::Read)
			{
				RaiseMissingEventError(FunctionName, Collection, EventName);
			}
			return FStoreTarget();
		}

		if (!ValidateActionIndex(FunctionName, *Event, EventName, ActionIndex) || !ValidateActionLoaded(FunctionName, *Event, EventName, ActionIndex))
		{
			return FStoreTarget();
		}

		if (!HasCanonicalIndices(StorePath.ToString()))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' must index arrays with plain numbers, as in 'Modifiers[0]'"), *StorePath.ToString()));
			return FStoreTarget();
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Event->GetActionCollection()[ActionIndex].GetAction();
		const UScriptStruct* ActionStruct = Action.GetScriptStruct();
		FStoreTarget Target = ResolveStore(Action.GetMemory(), *ActionStruct, StorePath);
		if (!Target.Store)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' on action %d of event '%s' is not a source parameter store the editor edits; name one, such as 'Context.SourceParameters' (see Properties in DescribeEventCollection)"),
				*StorePath.ToString(), ActionIndex, *EventName.ToString()));
		}
		return Target;
	}

	FSubsonicSourceParameterCandidate DescribeCandidate(const FName Group, const FAvailableSourceParameter& Candidate)
	{
		FSubsonicSourceParameterCandidate Description;
		Description.Name = Candidate.Info.ParameterName;
		Description.Group = Group;
		Description.Type = Candidate.BagDesc.ValueType;
		Description.ContainerType = Candidate.BagDesc.ContainerTypes.GetFirstContainerType();
		Description.TypeObject = Candidate.BagDesc.ValueTypeObject ? Candidate.BagDesc.ValueTypeObject->GetPathName() : FString();
		return Description;
	}

	// Runs Edit on the store StorePath names on a local action, then FinishActionEdit, in one undoable edit.
	void TransactStoreEdit(USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex, FName StorePath, const FText& Description, TFunctionRef<void(FStoreTarget&)> Edit)
	{
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(Collection, EventName), .Index = ActionIndex };
		TransactCollection(Collection, Description, [&Collection, &ActionHandle, StorePath, Edit](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			check(ActionDefinition);
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			const UScriptStruct* ActionStruct = ActionDefinition->GetAction().GetScriptStruct();
			check(Action && ActionStruct);
			FStoreTarget Target = ResolveStore(Action, *ActionStruct, StorePath);
			check(Target.Store);
			Edit(Target);
			FinishActionEdit(Collection, Definition, ActionHandle);
		});
	}
} // namespace UE::Subsonic::EventCollectionEditorSubsystemSourceParametersPrivate

namespace UE::Subsonic
{
	TArray<FSubsonicSourceParameterCandidate> USubsonicEventCollectionEditorSubsystem::GetSourceParameterCandidates(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath)
	{
		using namespace EventCollectionEditorSubsystemSourceParametersPrivate;

		TArray<FSubsonicSourceParameterCandidate> Candidates;
		if (!ValidateCollection(TEXT("GetSourceParameterCandidates"), Collection, EAssetAccess::Read))
		{
			return Candidates;
		}

		const FStoreTarget Target = FindStore(TEXT("GetSourceParameterCandidates"), *Collection, EventName, ActionIndex, StorePath, EAssetAccess::Read);
		if (!Target.Store)
		{
			return Candidates;
		}

		const TMap<FName, TArray<FAvailableSourceParameter>> Grouped = Editor::SourceParameterEdits::GetCandidates(*Target.Store, Target.Sound, Target.Hidden);
		for (const TPair<FName, TArray<FAvailableSourceParameter>>& Group : Grouped)
		{
			for (const FAvailableSourceParameter& Candidate : Group.Value)
			{
				Candidates.Add(DescribeCandidate(Group.Key, Candidate));
			}
		}
		return Candidates;
	}

	TArray<FName> USubsonicEventCollectionEditorSubsystem::GetSourceParameterNames(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath)
	{
		using namespace EventCollectionEditorSubsystemSourceParametersPrivate;

		TArray<FName> Names;
		if (!ValidateCollection(TEXT("GetSourceParameterNames"), Collection, EAssetAccess::Read))
		{
			return Names;
		}

		const FStoreTarget Target = FindStore(TEXT("GetSourceParameterNames"), *Collection, EventName, ActionIndex, StorePath, EAssetAccess::Read);
		if (Target.Store)
		{
			// Unsanitized, as candidates name them.
			for (const TPair<FName, FSourceParameterInfo>& Entry : Target.Store->GetParameterInfo())
			{
				Names.Add(Entry.Value.ParameterName);
			}
			Names.Sort(FNameLexicalLess());
		}
		return Names;
	}

	void USubsonicEventCollectionEditorSubsystem::SetSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName)
	{
		using namespace EventCollectionEditorSubsystemSourceParametersPrivate;

		if (!ValidateCollection(TEXT("SetSourceParameter"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const FStoreTarget Target = FindStore(TEXT("SetSourceParameter"), *Collection, EventName, ActionIndex, StorePath, EAssetAccess::Write);
		if (!Target.Store)
		{
			return;
		}

		const TMap<FName, TArray<FAvailableSourceParameter>> Grouped = Editor::SourceParameterEdits::GetCandidates(*Target.Store, Target.Sound, Target.Hidden);
		const bool bIsCandidate = Algo::AnyOf(Grouped, [ParameterName](const TPair<FName, TArray<FAvailableSourceParameter>>& Group)
		{
			return Group.Value.ContainsByPredicate([ParameterName](const FAvailableSourceParameter& Candidate) { return Candidate.Info.ParameterName == ParameterName; });
		});
		if (!bIsCandidate)
		{
			const FName BagName = FInstancedPropertyBag::SanitizePropertyName(ParameterName);
			const FSourceParameterInfo* SetInfo = Target.Store->FindParameterInfo(BagName);
			const bool bIsSet = SetInfo != nullptr;
			const FString Reason = bIsSet
				? FString(TEXT("the store sets it already; remove it with RemoveSourceParameter to set it again at its default"))
				: FString(TEXT("the Set Parameter menu doesn't offer it (see GetSourceParameterCandidates); add a sound input it doesn't list with AddCustomSourceParameter"));
			RaiseError(TEXT("SetSourceParameter"), FString::Printf(TEXT("can't set '%s' on '%s': %s"), *ParameterName.ToString(), *StorePath.ToString(), *Reason));
			return;
		}

		TransactStoreEdit(*Collection, EventName, ActionIndex, StorePath, LOCTEXT("SetSourceParameter", "Set Parameter"), [ParameterName](FStoreTarget& MutableTarget)
		{
			Editor::SourceParameterEdits::SetParameter(*MutableTarget.Store, MutableTarget.Sound, ParameterName);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::AddCustomSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName, EPropertyBagPropertyType Type, UObject* TypeObject, EPropertyBagContainerType ContainerType)
	{
		using namespace EventCollectionEditorSubsystemSourceParametersPrivate;

		if (!ValidateCollection(TEXT("AddCustomSourceParameter"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const FStoreTarget Target = FindStore(TEXT("AddCustomSourceParameter"), *Collection, EventName, ActionIndex, StorePath, EAssetAccess::Write);
		if (!Target.Store)
		{
			return;
		}

		// A sound context's store takes only the sound's inputs, and its action prunes any other entry.
		if (Target.Sound.bIsContextStore)
		{
			RaiseError(TEXT("AddCustomSourceParameter"), FString::Printf(TEXT("can't add '%s' to '%s': the editor offers Add Custom Parameter only on a store outside a sound context, such as Set Parameters' 'SourceParameters'"),
				*ParameterName.ToString(), *StorePath.ToString()));
			return;
		}

		// The typed name, trimmed.
		const FString NameText = ParameterName.IsNone() ? FString() : ParameterName.ToString();
		const FString TrimmedName = NameText.TrimStartAndEnd();
		const FText NameError = Editor::SourceParameterEdits::GetCustomParameterNameError(*Target.Store, TrimmedName, Target.Hidden);
		if (TrimmedName.IsEmpty() || !NameError.IsEmpty())
		{
			const FString Reason = TrimmedName.IsEmpty() ? FString(TEXT("ParameterName must not be None or blank")) : NameError.ToString();
			RaiseError(TEXT("AddCustomSourceParameter"), FString::Printf(TEXT("can't add '%s' to '%s': %s"), *NameText, *StorePath.ToString(), *Reason));
			return;
		}
		const FName AddedName(*TrimmedName);

		// Single values and arrays of the custom scalar types, and of the object types the store supports.
		const bool bIsOfferedContainer = ContainerType == EPropertyBagContainerType::None || ContainerType == EPropertyBagContainerType::Array;
		FName ObjectDataType;
		bool bIsOfferedType = Type != EPropertyBagPropertyType::Object && !TypeObject && Editor::SourceParameterEdits::GetCustomScalarTypes().Contains(Type);
		if (Type == EPropertyBagPropertyType::Object)
		{
			for (const FSubsonicObjectParameterType& ObjectType : FGeneratorSourceParameterStore::GetObjectParameterTypes())
			{
				if (TypeObject && ObjectType.ValueClass == TypeObject)
				{
					ObjectDataType = ObjectType.DataType;
					bIsOfferedType = true;
					break;
				}
			}
		}

		if (!bIsOfferedType || !bIsOfferedContainer)
		{
			RaiseError(TEXT("AddCustomSourceParameter"), TEXT("the Add Custom Parameter menu doesn't offer that type; use Bool, Int32, Float or String, or Object with TypeObject a class it lists, as a single value or an Array"));
			return;
		}

		if (TypeObject && !CheckCanReadAsset(TEXT("AddCustomSourceParameter"), TypeObject))
		{
			return;
		}

		TransactStoreEdit(*Collection, EventName, ActionIndex, StorePath, LOCTEXT("AddCustomSourceParameter", "Add Custom Parameter"), [AddedName, Type, ContainerType, TypeObject, ObjectDataType](FStoreTarget& MutableTarget)
		{
			Editor::SourceParameterEdits::AddCustomParameter(*MutableTarget.Store, AddedName, Type, ContainerType, TypeObject, ObjectDataType);
		});
	}

	void USubsonicEventCollectionEditorSubsystem::RemoveSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName)
	{
		using namespace EventCollectionEditorSubsystemSourceParametersPrivate;

		if (!ValidateCollection(TEXT("RemoveSourceParameter"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const FStoreTarget Target = FindStore(TEXT("RemoveSourceParameter"), *Collection, EventName, ActionIndex, StorePath, EAssetAccess::Write);
		if (!Target.Store)
		{
			return;
		}

		const FName BagName = ParameterName.IsNone() ? NAME_None : FInstancedPropertyBag::SanitizePropertyName(ParameterName);
		if (BagName.IsNone() || !Target.Store->FindParameterInfo(BagName))
		{
			RaiseError(TEXT("RemoveSourceParameter"), FString::Printf(TEXT("'%s' sets no parameter '%s' (see GetSourceParameterNames)"), *StorePath.ToString(), *ParameterName.ToString()));
			return;
		}

		TransactStoreEdit(*Collection, EventName, ActionIndex, StorePath, LOCTEXT("RemoveSourceParameter", "Remove Parameter"), [BagName](FStoreTarget& MutableTarget)
		{
			Editor::SourceParameterEdits::RemoveParameter(*MutableTarget.Store, BagName);
		});
	}
} // namespace UE::Subsonic

#undef LOCTEXT_NAMESPACE
