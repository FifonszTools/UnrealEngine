// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEditorSubsystemPrivate.h"

#include "AudioEditorScriptingUtils.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "UObject/PropertyAccessUtil.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "SubsonicEventCollectionEditorSubsystem"

namespace UE::Subsonic::EventCollectionEditorSubsystemBindingsPrivate
{
	using namespace UE::Audio::EditorScripting;
	using namespace EventCollectionEditorSubsystemPrivate;

	// The action at ActionIndex of the local event EventName, raising when there is none or it is empty.
	const TInstancedStruct<Core::FSubsonicEventActionBase>* FindAction(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex)
	{
		const Core::FSubsonicEvent* Event = FindLocalEvent(FunctionName, Collection, EventName);
		if (!Event || !ValidateActionIndex(FunctionName, *Event, EventName, ActionIndex))
		{
			return nullptr;
		}

		if (!ValidateActionLoaded(FunctionName, *Event, EventName, ActionIndex))
		{
			return nullptr;
		}
		return &Event->GetActionCollection()[ActionIndex].GetAction();
	}

	void RaiseAudioHandlePathError(const TCHAR* FunctionName, const FString& Path)
	{
		RaiseError(FunctionName, FString::Printf(TEXT("'%s' is an audio handle; set it with SetActionAudioHandle"), *Path));
	}

	// Whether NoBinding marks Property or the container that holds it, as metadata on a container covers its elements.
	bool IsMarkedNoBinding(const FProperty& Property)
	{
		static const FName NoBindingName = "NoBinding";
		const FProperty* ContainerProperty = Property.GetOwner<FProperty>();
		const bool bIsContainerMarked = ContainerProperty && ContainerProperty->HasMetaData(NoBindingName);
		return bIsContainerMarked || Property.HasMetaData(NoBindingName);
	}

	// Returns the property at PropertyPath of Action, raising when it can't take a binding (see the refusals below).
	const FProperty* ValidateBindableProperty(const TCHAR* FunctionName, const TInstancedStruct<Core::FSubsonicEventActionBase>& Action, FName PropertyPath)
	{
		const UScriptStruct* ActionType = Action.GetScriptStruct();
		const FString Path = PropertyPath.ToString();
		if (!HasCanonicalIndices(Path))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' must index arrays with plain numbers, as in 'SoundData[0]'"), *Path));
			return nullptr;
		}

		const TArray<FString> EnclosingPaths = GetEnclosingPaths(Path);
		const FString RootName = EnclosingPaths.IsEmpty() ? Path : EnclosingPaths[0];
		const FProperty* RootProperty = FindFProperty<FProperty>(ActionType, FName(RootName));
		const EPropertyAccessResultFlags GetAccess = RootProperty ? PropertyAccessUtil::CanGetPropertyValue(RootProperty) : EPropertyAccessResultFlags::PermissionDenied;
		const bool bIsShown = RootProperty && RootProperty->HasAnyPropertyFlags(CPF_Edit) && !EnumHasAnyFlags(GetAccess, EPropertyAccessResultFlags::PermissionDenied);
		if (!bIsShown)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' has no editable property '%s'; its editable properties are: %s"),
				*ActionType->GetName(), *RootName, *JoinEditablePropertyNames(*ActionType)));
			return nullptr;
		}

		if (!Action.Get().IsPropertyVisible(RootProperty->GetFName()))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is hidden while the action is set up as it is, so the editor offers no binding for it; change what hides it first, such as the sound, with SetContainerSound or SetMetaSound"), *RootName));
			return nullptr;
		}

		const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionType, PropertyPath);
		if (!Resolved.Property)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' has no property at '%s' (see the exported value of '%s' in DescribeEventCollection)"),
				*ActionType->GetName(), *Path, *RootName));
			return nullptr;
		}

		if (Core::BindingUtils::IsAudioHandleSlotPath(Action.Get(), *ActionType, PropertyPath))
		{
			RaiseAudioHandlePathError(FunctionName, Path);
			return nullptr;
		}

		TArray<FString> Paths = EnclosingPaths;
		Paths.Add(Path);
		for (const FString& CandidatePath : Paths)
		{
			const FName CandidateName(CandidatePath);
			const Core::BindingUtils::FResolvedActionProperty Candidate = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionType, CandidateName);
			if (!Candidate.Property)
			{
				continue;
			}

			if (IsAudioHandleType(GetStructType(Candidate.Property)))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' is inside the audio handle '%s'; set the handle with SetActionAudioHandle"), *Path, *CandidatePath));
				return nullptr;
			}

			// A member not editable in the editor takes no binding.
			if (!IsEditableInEditor(*Candidate.Property))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' can't be bound, as '%s' is read-only; bind an editable property (see Properties in DescribeEventCollection)"), *Path, *CandidatePath));
				return nullptr;
			}

			if (IsMarkedNoBinding(*Candidate.Property))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' can't be bound, as '%s' is marked NoBinding; set its value with SetActionProperty"), *Path, *CandidatePath));
				return nullptr;
			}

			// The binding of a value drives everything in it, so nothing inside it takes one.
			const bool bIsTargetPath = CandidatePath == Path;
			if (bIsTargetPath)
			{
				continue;
			}

			// An entry's values stay at their defaults while a binding supplies its wave.
			const int32 EntryIndex = FindEntryDataIndex(Path, CandidatePath, Candidate.Property);
			const FName WavePath = EntryIndex == INDEX_NONE ? NAME_None : SoundContainer::MakeWavePropertyPath(CandidateName, EntryIndex);
			const bool bIsEntryValue = !WavePath.IsNone() && WavePath != PropertyPath;
			const FName WaveParameter = bIsEntryValue ? Action.Get().GetBoundParameterForProperty(WavePath) : NAME_None;
			if (!WaveParameter.IsNone())
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' stays at its default while the entry's wave is bound to parameter '%s' (at '%s'); call UnbindActionProperty on '%s' first"),
					*Path, *WaveParameter.ToString(), *WavePath.ToString(), *WavePath.ToString()));
				return nullptr;
			}

			// An entry's stop or decay takes no binding while its container loops.
			const FStructProperty* ContainerProperty = CastField<FStructProperty>(Candidate.Property);
			const UScriptStruct* CandidateStruct = ContainerProperty ? ContainerProperty->Struct.Get() : nullptr;
			const bool bIsContainer = CandidateStruct && CandidateStruct->IsChildOf(FSoundContainer::StaticStruct()) && Candidate.ValueAddress;
			const FSoundContainer* Sounds = bIsContainer ? static_cast<const FSoundContainer*>(Candidate.ValueAddress) : nullptr;
			if (Sounds && SoundContainer::IsBindingLeftOutByLoop(*Sounds, CandidateName, PropertyPath))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' takes no binding while '%s' loops, as a loop never reaches its end; set its PlaybackMode to OneShot with SetActionProperty first"),
					*Path, *CandidatePath));
				return nullptr;
			}

			const FName EnclosingParameter = Action.Get().GetBoundParameterForProperty(CandidateName);
			if (!EnclosingParameter.IsNone())
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' is inside '%s', which is bound to parameter '%s'; call UnbindActionProperty on '%s' first"),
					*Path, *CandidatePath, *EnclosingParameter.ToString(), *CandidatePath));
				return nullptr;
			}
		}
		return Resolved.Property;
	}

	// Raises unless a binding of ParameterName on Target, in an action of Event, reads a parameter (see
	// BindingUtils::FindBindingSource) that the binding menu offers for Target (see BindingMenu::CanOfferParameter).
	bool ValidateBindingSource(const TCHAR* FunctionName, const USubsonicEventCollection& Collection, FName EventName, const Core::FSubsonicEvent& Event, FName ParameterName, const FProperty& Target, const FString& Path)
	{
		const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
		const Core::BindingUtils::FBindingSource Source = Core::BindingUtils::FindBindingSource(Definition, &Event, ParameterName, Target);
		const bool bIsAudioHandle = Source.Desc && Core::DataStoreNames::IsAudioHandleParameter(*Source.Desc);
		if (Source.Desc && Source.Desc->CachedProperty && !bIsAudioHandle)
		{
			if (Editor::BindingMenu::CanOfferParameter(*Source.Desc->CachedProperty, Target))
			{
				return true;
			}

			// If Target is marked ExactClass and the parameter's class is a subclass of Target's, then the type gate admits the
			// parameter and the menu leaves it out, since every object it holds is one Target refuses.
			const FString TargetClassName = CastFieldChecked<FObjectPropertyBase>(&Target)->PropertyClass->GetName();
			RaiseError(FunctionName, FString::Printf(TEXT("parameter '%s' is a %s, and '%s' takes exactly a %s, no subclass; bind a %s parameter, or change the class with SetParameterType"),
				*ParameterName.ToString(), *Source.Desc->CachedProperty->GetCPPType(), *Path, *TargetClassName, *TargetClassName));
			return false;
		}

		const FPropertyBagPropertyDesc* EventDesc = Event.GetParameters().FindPropertyDescByName(ParameterName);
		const FSubsonicParameterStore* CollectionStore = nullptr;
		const FPropertyBagPropertyDesc* CollectionDesc = Definition.FindEffectiveCollectionParameterDesc(ParameterName, CollectionStore);
		const FPropertyBagPropertyDesc* NamedDesc = EventDesc ? EventDesc : CollectionDesc;
		if (!NamedDesc)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("event '%s' has no parameter '%s', nor has '%s' or a parent collection; add it with AddParameter (see Parameters in DescribeEventCollection)"),
				*EventName.ToString(), *ParameterName.ToString(), *ToDisplayPath(&Collection)));
			return false;
		}

		if (bIsAudioHandle || Core::DataStoreNames::IsAudioHandleParameter(*NamedDesc))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is an audio object, not a parameter; name the audio objects actions use with SetActionAudioHandle"), *ParameterName.ToString()));
			return false;
		}

		const FString ParameterType = NamedDesc->CachedProperty ? NamedDesc->CachedProperty->GetCPPType() : FString(TEXT("unknown"));
		RaiseError(FunctionName, FString::Printf(TEXT("parameter '%s' is a %s, which can't drive '%s', a %s; bind a parameter of its type, or change the type with SetParameterType"),
			*ParameterName.ToString(), *ParameterType, *Path, *Target.GetCPPType()));
		return false;
	}

	// Each bound path of Action with the parameter that drives it.
	TMap<FName, FName> GetBindingsByPath(const Core::FSubsonicEventActionBase& Action)
	{
		TMap<FName, FName> BindingsByPath;
		for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.GetBindings())
		{
			for (const FName PropertyPath : Binding.Value.Properties)
			{
				BindingsByPath.Add(PropertyPath, Binding.Key);
			}
		}
		return BindingsByPath;
	}

	// The bindings in Before, other than the one on BoundPath, that After no longer holds.
	void AppendReplacedBindings(USubsonicEventCollection& Collection, const Core::FActionHandle& ActionHandle, const TMap<FName, FName>& Before, const TMap<FName, FName>& After, FName BoundPath, TArray<FSubsonicRemovedBinding>& OutRemoved)
	{
		for (const TPair<FName, FName>& Binding : Before)
		{
			const FName* AfterParameter = After.Find(Binding.Key);
			const bool bIsKept = AfterParameter && *AfterParameter == Binding.Value;
			if (Binding.Key == BoundPath || bIsKept)
			{
				continue;
			}

			FSubsonicRemovedBinding& Removed = OutRemoved.AddDefaulted_GetRef();
			Removed.Collection = &Collection;
			Removed.EventName = ActionHandle.Event.EventName;
			Removed.ActionIndex = ActionHandle.Index;
			Removed.PropertyPath = Binding.Key;
			Removed.ParameterName = Binding.Value;
		}
	}
} // namespace UE::Subsonic::EventCollectionEditorSubsystemBindingsPrivate

namespace UE::Subsonic
{
	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::BindActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath, FName ParameterName)
	{
		using namespace EventCollectionEditorSubsystemBindingsPrivate;

		TArray<FSubsonicRemovedBinding> ReplacedBindings;
		if (!ValidateCollection(TEXT("BindActionProperty"), Collection, EAssetAccess::Write))
		{
			return ReplacedBindings;
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = FindAction(TEXT("BindActionProperty"), *Collection, EventName, ActionIndex);
		const FProperty* Target = Action ? ValidateBindableProperty(TEXT("BindActionProperty"), *Action, PropertyPath) : nullptr;
		if (!Target)
		{
			return ReplacedBindings;
		}

		if (ParameterName.IsNone())
		{
			RaiseError(TEXT("BindActionProperty"), TEXT("ParameterName must not be None; to remove a binding, call UnbindActionProperty"));
			return ReplacedBindings;
		}

		// Bindings name parameters as the bag stores them (see FSubsonicParameterStore).
		const FName BagName = FInstancedPropertyBag::SanitizePropertyName(ParameterName);
		const Core::FSubsonicEvent* Event = Collection->GetDefinition().FindEvent(EventName);
		check(Event);
		if (!ValidateBindingSource(TEXT("BindActionProperty"), *Collection, EventName, *Event, BagName, *Target, PropertyPath.ToString()))
		{
			return ReplacedBindings;
		}

		const FName CurrentParameter = Action->Get().GetBoundParameterForProperty(PropertyPath);
		if (CurrentParameter == BagName)
		{
			return ReplacedBindings;
		}

		const UScriptStruct* ActionType = Action->GetScriptStruct();
		const TMap<FName, FName> BindingsBefore = GetBindingsByPath(Action->Get());
		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("BindActionProperty", "Add Subsonic Parameter Binding"), [Collection, &ActionHandle, ActionType, PropertyPath, BagName, &BindingsBefore, &ReplacedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			check(ActionDefinition);
			Core::FSubsonicEventActionBase* MutableAction = ActionDefinition->GetMutableActionBase();
			check(MutableAction);

			// Binding the sounds or a wave removes the bindings the new one supplies.
			Editor::EventCollectionEdits::BindPickedProperty(Definition, ActionHandle.Event.EventName, *MutableAction, *ActionType, BagName, PropertyPath);
			FinishActionEdit(*Collection, Definition, ActionHandle);

			const Core::FSubsonicEventActionDefinition* EditedDefinition = Definition.FindAction(ActionHandle);
			check(EditedDefinition);
			const Core::FSubsonicEventActionBase* EditedAction = EditedDefinition->GetAction().GetPtr();
			check(EditedAction);
			const TMap<FName, FName> BindingsAfter = GetBindingsByPath(*EditedAction);
			AppendReplacedBindings(*Collection, ActionHandle, BindingsBefore, BindingsAfter, PropertyPath, ReplacedBindings);
		});
		return ReplacedBindings;
	}

	void USubsonicEventCollectionEditorSubsystem::UnbindActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath)
	{
		using namespace EventCollectionEditorSubsystemBindingsPrivate;

		if (!ValidateCollection(TEXT("UnbindActionProperty"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = FindAction(TEXT("UnbindActionProperty"), *Collection, EventName, ActionIndex);
		if (!Action)
		{
			return;
		}

		// A handle member binds its handle's name, which only SetActionAudioHandle changes.
		if (Core::BindingUtils::IsAudioHandleSlotPath(Action->Get(), *Action->GetScriptStruct(), PropertyPath))
		{
			RaiseAudioHandlePathError(TEXT("UnbindActionProperty"), PropertyPath.ToString());
			return;
		}

		const FName CurrentParameter = Action->Get().GetBoundParameterForProperty(PropertyPath);
		if (CurrentParameter.IsNone())
		{
			RaiseError(TEXT("UnbindActionProperty"), FString::Printf(TEXT("'%s' of action %d of event '%s' isn't bound (see Bindings in DescribeEventCollection)"),
				*PropertyPath.ToString(), ActionIndex, *EventName.ToString()));
			return;
		}

		const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(*Collection, EventName), .Index = ActionIndex };
		TransactCollection(*Collection, LOCTEXT("UnbindActionProperty", "Remove Subsonic Parameter Binding"), [Collection, &ActionHandle, PropertyPath](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			check(ActionDefinition);
			Core::FSubsonicEventActionBase* MutableAction = ActionDefinition->GetMutableActionBase();
			check(MutableAction);
			Editor::EventCollectionEdits::UnbindActionProperty(*MutableAction, PropertyPath);
			FinishActionEdit(*Collection, Definition, ActionHandle);
		});
	}
} // namespace UE::Subsonic

#undef LOCTEXT_NAMESPACE
