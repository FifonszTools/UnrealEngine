// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEditorSubsystemPrivate.h"

#include "AudioEditorScriptingUtils.h"
#include "EdGraphSchema_K2.h"
#include "Misc/Char.h"
#include "Misc/StringOutputDevice.h"
#include "PropertyBagDetails.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicCollectionUtilities.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicParameterBagSchema.h"
#include "SubsonicParameterStore.h"
#include "SoundContainerEditorHooks.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "SubsonicEventCollectionEditorSubsystem"

namespace UE::Subsonic::EventCollectionEditorSubsystemParametersPrivate
{
	using namespace UE::Audio::EditorScripting;
	using namespace EventCollectionEditorSubsystemPrivate;

	// "'/Game/SC_Footsteps'" for the collection's own parameters, "event 'Play'" for an event's.
	FString DescribeScope(const USubsonicEventCollection& Collection, FName EventName)
	{
		if (EventName.IsNone())
		{
			return FString::Printf(TEXT("'%s'"), *ToDisplayPath(&Collection));
		}
		return FString::Printf(TEXT("event '%s'"), *EventName.ToString());
	}

	// The store EventName names: the collection's own for None, else that local event's. Null when the event is missing.
	FSubsonicParameterStore* FindMutableStore(Core::FSubsonicEventCollectionDefinition& Definition, const USubsonicEventCollection& Collection, FName EventName)
	{
		if (EventName.IsNone())
		{
			return &Definition.GetMutableParameters();
		}

		Core::FSubsonicEvent* Event = Definition.FindMutableEvent(MakeEventHandle(Collection, EventName));
		return Event ? &Event->GetMutableParameters() : nullptr;
	}

	// The read-only store EventName names, raising when the event is inherited or missing.
	const FSubsonicParameterStore* FindStore(const TCHAR* FunctionName, USubsonicEventCollection& Collection, FName EventName)
	{
		if (EventName.IsNone())
		{
			return &Collection.GetDefinition().GetParameters();
		}

		const Core::FSubsonicEvent* Event = FindLocalEvent(FunctionName, Collection, EventName);
		return Event ? &Event->GetParameters() : nullptr;
	}

	// The parent collection whose own store is Store, or null.
	const UObject* FindStoreOwner(const Core::FSubsonicEventCollectionDefinition& Definition, const FSubsonicParameterStore* Store)
	{
		for (const Core::FSubsonicEventCollectionDefinition* Ancestor : Definition.GetEffectiveAncestors())
		{
			if (&Ancestor->GetParameters() == Store)
			{
				return Core::CollectionUtilities::FindReferencedCollectionObject(Definition, Ancestor->GetCollectionId());
			}
		}
		return nullptr;
	}

	void RaiseAudioHandleError(const TCHAR* FunctionName, FName Name)
	{
		RaiseError(FunctionName, FString::Printf(TEXT("'%s' is an audio object, not a parameter; name the audio objects actions use with SetActionAudioHandle"), *Name.ToString()));
	}

	// The parameter Name names in Store, raising when it is missing, inherited or an audio object.
	const FPropertyBagPropertyDesc* FindEditableParameter(const TCHAR* FunctionName, const USubsonicEventCollection& Collection, FName EventName, const FSubsonicParameterStore& Store, FName Name)
	{
		if (Name.IsNone())
		{
			RaiseError(FunctionName, TEXT("Name must not be None"));
			return nullptr;
		}

		// The bag stores names sanitized (see FSubsonicParameterStore).
		const FName BagName = FInstancedPropertyBag::SanitizePropertyName(Name);
		const FPropertyBagPropertyDesc* Desc = Store.FindPropertyDescByName(BagName);
		if (Desc && Core::DataStoreNames::IsAudioHandleParameter(*Desc))
		{
			RaiseAudioHandleError(FunctionName, BagName);
			return nullptr;
		}

		if (Desc)
		{
			return Desc;
		}

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
		const FSubsonicParameterStore* SourceStore = nullptr;
		const FPropertyBagPropertyDesc* InheritedDesc = EventName.IsNone() ? Definition.FindEffectiveCollectionParameterDesc(BagName, SourceStore) : nullptr;
		if (InheritedDesc && Core::DataStoreNames::IsAudioHandleParameter(*InheritedDesc))
		{
			RaiseAudioHandleError(FunctionName, BagName);
		}
		else if (InheritedDesc)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("parameter '%s' is inherited from '%s'; call OverrideInheritedParameter to edit it in '%s'"),
				*BagName.ToString(), *ToDisplayPath(FindStoreOwner(Definition, SourceStore)), *ToDisplayPath(&Collection)));
		}
		else
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s has no parameter '%s'; add it with AddParameter (see Parameters in DescribeEventCollection)"), *DescribeScope(Collection, EventName), *BagName.ToString()));
		}
		return nullptr;
	}

	// Raises unless Name can name a parameter. OutBagName is the name the bag stores, with spaces and other allowed characters
	// replaced.
	bool SanitizeNewName(const TCHAR* FunctionName, const TCHAR* ArgumentName, FName Name, FName& OutBagName)
	{
		if (Name.IsNone())
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s must not be None"), ArgumentName));
			return false;
		}

		const FString NameText = Name.ToString();
		if (!FInstancedPropertyBag::IsPropertyNameValid(NameText))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' holds characters a parameter name can't; use letters, digits and underscores"), *NameText));
			return false;
		}

		OutBagName = FInstancedPropertyBag::SanitizePropertyName(NameText);
		return true;
	}

	// The loaded collections, other than Collection, whose effective ancestors include it.
	TArray<USubsonicEventCollection*> FindLoadedDescendants(const USubsonicEventCollection& Collection)
	{
		const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
		TArray<USubsonicEventCollection*> Descendants;
		for (TObjectIterator<USubsonicEventCollection> It; It; ++It)
		{
			USubsonicEventCollection* Descendant = *It;
			const bool bIsCandidate = Descendant != &Collection && IsValid(Descendant) && !Descendant->HasAnyFlags(RF_ClassDefaultObject);
			if (!bIsCandidate)
			{
				continue;
			}

			const TArray<const Core::FSubsonicEventCollectionDefinition*> Ancestors = Descendant->GetDefinition().GetEffectiveAncestors();
			if (Ancestors.Contains(&Definition))
			{
				Descendants.Add(Descendant);
			}
		}
		return Descendants;
	}

	// Records a descendant the edit changes, which no editor may have made transactional, so undo restores it.
	void ModifyDescendant(USubsonicEventCollection& Descendant)
	{
		Descendant.SetFlags(RF_Transactional);
		Descendant.Modify();
	}

	// Raises when Name is taken in the store, or for a collection parameter by an event or audio object here or in a loaded
	// child. A local parameter may take an inherited parameter's name.
	bool ValidateParameterNameIsFree(const TCHAR* FunctionName, const USubsonicEventCollection& Collection, FName EventName, const FSubsonicParameterStore& Store, FName Name)
	{
		using Core::CollectionUtilities::FNameInUse;

		if (!EventName.IsNone())
		{
			if (Store.FindPropertyDescByName(Name))
			{
				RaiseError(FunctionName, FString::Printf(TEXT("event '%s' already has a parameter '%s'; pick another name, or change that one with RenameParameter or RemoveParameter"),
					*EventName.ToString(), *Name.ToString()));
				return false;
			}
			return true;
		}

		const FNameInUse Use = Core::CollectionUtilities::FindNameInUse(Collection.GetDefinition(), Name);
		const bool bIsParameter = Use.Kind == FNameInUse::EKind::Parameter;
		if (bIsParameter && !Use.Collection)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' already has a parameter '%s'; pick another name, or change that one with RenameParameter or RemoveParameter"),
				*ToDisplayPath(&Collection), *Name.ToString()));
			return false;
		}

		if (Use.IsSet() && !bIsParameter)
		{
			const FString UseText = Core::CollectionUtilities::DescribeNameInUse(Use).ToString();
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' is already %s; events, collection parameters and audio objects need different names, so pick another name (RenameEvent and SetActionAudioHandle rename the others)"),
				*Name.ToString(), *UseText));
			return false;
		}

		// A child collection holds the parameter too, so its events and audio objects can't take the name either.
		for (const USubsonicEventCollection* Descendant : FindLoadedDescendants(Collection))
		{
			const FNameInUse DescendantUse = Core::CollectionUtilities::FindNameInUse(Descendant->GetDefinition(), Name);
			const bool bIsDescendantParameter = DescendantUse.Kind == FNameInUse::EKind::Parameter;
			if (DescendantUse.IsSet() && !bIsDescendantParameter)
			{
				const FString UseText = Core::CollectionUtilities::DescribeNameInUse(DescendantUse).ToString();
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' is already %s in '%s', which inherits from '%s'; pick another name, or rename that one there"),
					*Name.ToString(), *UseText, *ToDisplayPath(Descendant), *ToDisplayPath(&Collection)));
				return false;
			}
		}
		return true;
	}

	FString GetTypeName(EPropertyBagPropertyType Type)
	{
		return StaticEnum<EPropertyBagPropertyType>()->GetNameStringByValue(static_cast<int64>(Type));
	}

	bool IsObjectType(EPropertyBagPropertyType Type)
	{
		return Type == EPropertyBagPropertyType::Object
			|| Type == EPropertyBagPropertyType::SoftObject
			|| Type == EPropertyBagPropertyType::Class
			|| Type == EPropertyBagPropertyType::SoftClass;
	}

	// Raises unless USubsonicParameterBagSchema::SupportsPinTypeContainer accepts ContainerType for a parameter of PinType.
	bool ValidateContainerType(const TCHAR* FunctionName, const FEdGraphPinType& PinType, EPropertyBagContainerType ContainerType)
	{
		const UEnum* ContainerEnum = StaticEnum<EPropertyBagContainerType>();
		const bool bIsKnownContainer = ContainerEnum->IsValidEnumValue(static_cast<int64>(ContainerType)) && ContainerType != EPropertyBagContainerType::Count;
		if (!bIsKnownContainer)
		{
			RaiseError(FunctionName, TEXT("ContainerType must be None, Array or Set"));
			return false;
		}

		if (ContainerType == EPropertyBagContainerType::None)
		{
			return true;
		}

		const bool bIsArray = ContainerType == EPropertyBagContainerType::Array;
		const bool bIsSet = ContainerType == EPropertyBagContainerType::Set;
		const EPinContainerType PinContainerType = bIsArray ? EPinContainerType::Array : EPinContainerType::Set;
		const Editor::USubsonicParameterBagSchema* Schema = GetDefault<Editor::USubsonicParameterBagSchema>();
		if ((!bIsArray && !bIsSet) || !Schema->SupportsPinTypeContainer(nullptr, PinType, PinContainerType))
		{
			const FString ContainerName = ContainerEnum->GetNameStringByValue(static_cast<int64>(ContainerType));
			RaiseError(FunctionName, FString::Printf(TEXT("the Variables tab doesn't offer a %s of that type; an Array takes any type but Struct, and a Set only Object or SoftObject"), *ContainerName));
			return false;
		}
		return true;
	}

	// Whether the schema supports ContainerType for Type with TypeObject; None always is.
	bool IsContainerOffered(EPropertyBagPropertyType Type, UObject* TypeObject, EPropertyBagContainerType ContainerType)
	{
		if (ContainerType == EPropertyBagContainerType::None)
		{
			return true;
		}

		const bool bIsArray = ContainerType == EPropertyBagContainerType::Array;
		const bool bIsSet = ContainerType == EPropertyBagContainerType::Set;
		if (!bIsArray && !bIsSet)
		{
			return false;
		}

		const FEdGraphPinType ValuePinType = UE::StructUtils::GetPropertyDescAsPin(FPropertyBagPropertyDesc(TEXT("Value"), Type, TypeObject));
		const EPinContainerType PinContainerType = bIsArray ? EPinContainerType::Array : EPinContainerType::Set;
		return GetDefault<Editor::USubsonicParameterBagSchema>()->SupportsPinTypeContainer(nullptr, ValuePinType, PinContainerType);
	}

	// Raises unless USubsonicParameterBagSchema accepts Type with TypeObject as ContainerType, and unless the user can read
	// TypeObject.
	bool ValidateParameterType(const TCHAR* FunctionName, EPropertyBagPropertyType Type, UObject* TypeObject, EPropertyBagContainerType ContainerType)
	{
		const UEnum* TypeEnum = StaticEnum<EPropertyBagPropertyType>();
		const bool bIsEnumValue = TypeEnum->IsValidEnumValue(static_cast<int64>(Type));
		const bool bIsKnownType = bIsEnumValue && Type != EPropertyBagPropertyType::None && Type != EPropertyBagPropertyType::Count;
		if (!bIsKnownType)
		{
			RaiseError(FunctionName, TEXT("Type must be a parameter type, such as Float or Object"));
			return false;
		}

		const FString TypeName = GetTypeName(Type);
		const bool bIsObjectType = IsObjectType(Type);
		UClass* TypeClass = Cast<UClass>(TypeObject);
		if (bIsObjectType && !TypeClass)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s parameters need TypeObject, the class they hold, such as SoundWave"), *TypeName));
			return false;
		}

		const bool bIsStructType = Type == EPropertyBagPropertyType::Struct;
		if (bIsStructType && !Cast<UScriptStruct>(TypeObject))
		{
			RaiseError(FunctionName, TEXT("Struct parameters need TypeObject, the struct they hold, such as SoundContainer"));
			return false;
		}

		// The schema offers no enum, so an Enum type is refused below whatever its TypeObject.
		const bool bIsEnumType = Type == EPropertyBagPropertyType::Enum;

		const bool bTakesTypeObject = bIsObjectType || bIsEnumType || bIsStructType;
		if (!bTakesTypeObject && TypeObject)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s parameters take no TypeObject; pass None"), *TypeName));
			return false;
		}

		// The type tree lists every object class under one node, whose leaves carry the class (see IsPinTypeAccepted).
		FEdGraphPinType PinType;
		if (bIsObjectType)
		{
			PinType.PinCategory = UEdGraphSchema_K2::AllObjectTypes;
			PinType.PinSubCategoryObject = TypeClass;
		}
		else
		{
			const FPropertyBagPropertyDesc Desc(TEXT("Value"), Type, TypeObject);
			PinType = UE::StructUtils::GetPropertyDescAsPin(Desc);
		}

		// A type must come back from its own pin, so one no pin gives back, such as Int16, is refused.
		bool bIsOffered = bIsObjectType;
		if (!bIsObjectType)
		{
			FPropertyBagPropertyDesc OfferedDesc(TEXT("Value"), EPropertyBagPropertyType::None);
			UE::StructUtils::SetPropertyDescFromPin(OfferedDesc, PinType);
			bIsOffered = OfferedDesc.ValueType == Type;
		}
		const bool bIsChild = bIsObjectType;
		if (!bIsOffered || !Editor::USubsonicParameterBagSchema::IsPinTypeAccepted(PinType, bIsChild))
		{
			if (bIsObjectType)
			{
				RaiseError(FunctionName, FString::Printf(TEXT("'%s' is not a class the Variables tab offers for parameters; use a class Sound actions take, such as SoundWave"), *TypeClass->GetName()));
			}
			else
			{
				const FString OfferedName = TypeObject ? FString::Printf(TEXT("%s '%s'"), *TypeName, *TypeObject->GetName()) : TypeName;
				RaiseError(FunctionName, FString::Printf(TEXT("the Variables tab doesn't offer %s parameters; use Bool, Int32, Float, Double, String, an object type, or Struct with TypeObject SoundContainer"), *OfferedName));
			}
			return false;
		}

		// The pin of the type itself, rather than the type tree's object node.
		const FEdGraphPinType ValuePinType = UE::StructUtils::GetPropertyDescAsPin(FPropertyBagPropertyDesc(TEXT("Value"), Type, TypeObject));
		if (!ValidateContainerType(FunctionName, ValuePinType, ContainerType))
		{
			return false;
		}

		return !TypeObject || CheckCanReadAsset(FunctionName, TypeObject);
	}

	struct FBindingToMove
	{
		USubsonicEventCollection* Collection = nullptr;
		Core::FActionHandle Action;
		FName PropertyPath;
	};

	// The bindings among Collection's local events, or only EventName's when set, that read the parameter Name of Store
	// (see BindingUtils::FindBindingSource).
	void FindBindingsReading(USubsonicEventCollection& Collection, FName EventName, const FSubsonicParameterStore& Store, FName Name, TArray<FBindingToMove>& OutBindings)
	{
		const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
		for (const TPair<FName, Core::FSubsonicEvent>& EventPair : Definition.GetEvents())
		{
			if (!EventName.IsNone() && EventPair.Key != EventName)
			{
				continue;
			}

			const TArray<Core::FSubsonicEventActionDefinition>& Actions = EventPair.Value.GetActionCollection();
			for (int32 ActionIndex = 0; ActionIndex < Actions.Num(); ++ActionIndex)
			{
				const TInstancedStruct<Core::FSubsonicEventActionBase>& Action = Actions[ActionIndex].GetAction();
				const UScriptStruct* ActionType = Action.GetScriptStruct();
				if (!ActionType)
				{
					continue;
				}

				const TMap<FName, Core::FSubsonicEventActionBoundProperties>& Bindings = Action.Get().GetBindings();
				const Core::FSubsonicEventActionBoundProperties* BoundProperties = Bindings.Find(Name);
				if (!BoundProperties)
				{
					continue;
				}

				for (const FName PropertyPath : BoundProperties->Properties)
				{
					const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionType, PropertyPath);
					if (!Resolved.Property)
					{
						continue;
					}

					const Core::BindingUtils::FBindingSource Source = Core::BindingUtils::FindBindingSource(Definition, &EventPair.Value, Name, *Resolved.Property);
					if (Source.Store == &Store)
					{
						const Core::FActionHandle ActionHandle { .Event = MakeEventHandle(Collection, EventPair.Key), .Index = ActionIndex };
						OutBindings.Add({ .Collection = &Collection, .Action = ActionHandle, .PropertyPath = PropertyPath });
					}
				}
			}
		}
	}

	void MoveBindings(const TArray<FBindingToMove>& Bindings, FName NewName)
	{
		for (const FBindingToMove& Binding : Bindings)
		{
			Core::FSubsonicEventActionDefinition* ActionDefinition = Binding.Collection->GetMutableDefinition().FindMutableAction(Binding.Action);
			Core::FSubsonicEventActionBase* Action = ActionDefinition ? ActionDefinition->GetMutableActionBase() : nullptr;
			if (Action)
			{
				// Replaces the binding the path had.
				Action->AddPropertyBinding(NewName, Binding.PropertyPath);
			}
		}
	}

	// Raises when a store that a moved binding searches for its parameter, other than Store, already holds NewName, as the
	// binding could then read that parameter in place of the renamed one (see BindingUtils::FindBindingSource).
	bool ValidateNewNameUnshadowed(const TCHAR* FunctionName, const TArray<FBindingToMove>& Bindings, const FSubsonicParameterStore& Store, FName OldName, FName NewName)
	{
		for (const FBindingToMove& Binding : Bindings)
		{
			const Core::FSubsonicEventCollectionDefinition& Definition = Binding.Collection->GetDefinition();
			const Core::FSubsonicEvent* Event = Definition.FindEvent(Binding.Action.Event.EventName);
			const FSubsonicParameterStore* EventStore = Event ? &Event->GetParameters() : nullptr;
			const bool bIsOtherEventStore = EventStore && EventStore != &Store;
			const FPropertyBagPropertyDesc* EventDesc = bIsOtherEventStore ? EventStore->FindPropertyDescByName(NewName) : nullptr;
			const bool bEventHolds = EventDesc != nullptr;
			const FSubsonicParameterStore& CollectionStore = Definition.GetParameters();
			const bool bIsOtherCollectionStore = &CollectionStore != &Store;
			const FPropertyBagPropertyDesc* CollectionDesc = bIsOtherCollectionStore ? CollectionStore.FindPropertyDescByName(NewName) : nullptr;
			const bool bCollectionHolds = CollectionDesc != nullptr;
			FString Holder;
			if (bEventHolds)
			{
				Holder = FString::Printf(TEXT("event '%s' of '%s'"), *Binding.Action.Event.EventName.ToString(), *ToDisplayPath(Binding.Collection));
			}
			else if (bCollectionHolds)
			{
				Holder = FString::Printf(TEXT("'%s'"), *ToDisplayPath(Binding.Collection));
			}
			else
			{
				for (const Core::FSubsonicEventCollectionDefinition* Ancestor : Definition.GetEffectiveAncestors())
				{
					const FSubsonicParameterStore& AncestorStore = Ancestor->GetParameters();
					const bool bIsOtherAncestorStore = &AncestorStore != &Store;
					const FPropertyBagPropertyDesc* AncestorDesc = bIsOtherAncestorStore ? AncestorStore.FindPropertyDescByName(NewName) : nullptr;
					if (AncestorDesc)
					{
						Holder = FString::Printf(TEXT("'%s'"), *ToDisplayPath(FindStoreOwner(Definition, &AncestorStore)));
						break;
					}
				}
			}

			if (!Holder.IsEmpty())
			{
				RaiseError(FunctionName, FString::Printf(TEXT("%s already has a parameter '%s', which the binding of '%s' in event '%s' of '%s' could read in place of the renamed '%s'; pick another name"),
					*Holder, *NewName.ToString(), *Binding.PropertyPath.ToString(), *Binding.Action.Event.EventName.ToString(), *ToDisplayPath(Binding.Collection), *OldName.ToString()));
				return false;
			}
		}
		return true;
	}

	// Removes, logs and returns the bindings no parameter can drive any longer, in Collection and, with bIncludeDescendants,
	// in the loaded collections that inherit from it, whose refresh would drop them unrecorded and unreported.
	void RemoveAndReportStaleBindings(USubsonicEventCollection& Collection, Core::FSubsonicEventCollectionDefinition& Definition, bool bIncludeDescendants, TArray<FSubsonicRemovedBinding>& OutRemoved)
	{
		const Core::BindingUtils::FStaleBindingsMap RemovedHere = RemoveAndLogStaleBindings(Collection, Definition);
		AppendRemovedBindings(Collection, RemovedHere, OutRemoved);
		if (!bIncludeDescendants)
		{
			return;
		}

		for (USubsonicEventCollection* Descendant : FindLoadedDescendants(Collection))
		{
			const Core::BindingUtils::FStaleBindingsMap StaleBindings = Core::BindingUtils::FindStaleBindings(Descendant->GetDefinition(), Descendant->GetHandle());
			if (!StaleBindings.IsEmpty())
			{
				ModifyDescendant(*Descendant);
				const Core::BindingUtils::FStaleBindingsMap RemovedInDescendant = RemoveAndLogStaleBindings(*Descendant, Descendant->GetMutableDefinition());
				AppendRemovedBindings(*Descendant, RemovedInDescendant, OutRemoved);
			}
		}
	}

	void DescribeParameter(const FSubsonicParameterStore& Store, const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess Access, const FString& InheritedFrom, TArray<FSubsonicParameterDescription>& OutParameters)
	{
		FSubsonicParameterDescription& Description = OutParameters.AddDefaulted_GetRef();
		Description.Name = Desc.Name;
		Description.Type = Desc.ValueType;
		Description.TypeObject = Desc.ValueTypeObject ? Desc.ValueTypeObject->GetPathName() : FString();
		Description.ContainerType = Desc.ContainerTypes.GetFirstContainerType();
		Description.bIsPublic = Access == ESubsonicMemberAccess::Public;
		Description.bIsInherited = !InheritedFrom.IsEmpty();
		Description.InheritedFrom = InheritedFrom;

		// Exported against itself, so default and zero values have text too.
		const uint8* BagMemory = Store.GetConstParameters().GetValue().GetMemory();
		if (Desc.CachedProperty && BagMemory)
		{
			const void* Value = Desc.CachedProperty->ContainerPtrToValuePtr<void>(BagMemory);
			Desc.CachedProperty->ExportTextItem_Direct(Description.Value, Value, Value, nullptr, PPF_None);
		}
	}

	void SortByName(TArray<FSubsonicParameterDescription>& Parameters)
	{
		Parameters.Sort([](const FSubsonicParameterDescription& A, const FSubsonicParameterDescription& B)
		{
			return A.Name.LexicalLess(B.Name);
		});
	}
	// Gives the parameter Desc names Type, TypeObject and ContainerType in one undoable edit, migrating the value where it
	// converts, and returns the bindings it breaks. Nothing when they're unchanged.
	TArray<FSubsonicRemovedBinding> RetypeParameter(USubsonicEventCollection& Collection, FName EventName, const FPropertyBagPropertyDesc& Desc, EPropertyBagPropertyType Type, UObject* TypeObject, EPropertyBagContainerType ContainerType, const FText& Description)
	{
		TArray<FSubsonicRemovedBinding> RemovedBindings;
		const FPropertyBagContainerTypes ContainerTypes = ContainerType == EPropertyBagContainerType::None ? FPropertyBagContainerTypes() : FPropertyBagContainerTypes(ContainerType);
		const bool bIsUnchanged = Desc.ValueType == Type && Desc.ValueTypeObject == TypeObject && Desc.ContainerTypes == ContainerTypes;
		if (bIsUnchanged)
		{
			return RemovedBindings;
		}

		const FName BagName = Desc.Name;
		TransactCollection(Collection, Description, [&Collection, EventName, BagName, Type, TypeObject, &ContainerTypes, &RemovedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, Collection, EventName);
			check(MutableStore);

			Editor::EventCollectionEdits::ChangeParameterDescs(*MutableStore, [BagName, Type, TypeObject, &ContainerTypes](TArray<FPropertyBagPropertyDesc>& Descs)
			{
				FPropertyBagPropertyDesc* RetypedDesc = Descs.FindByPredicate([BagName](const FPropertyBagPropertyDesc& Candidate) { return Candidate.Name == BagName; });
				check(RetypedDesc);
				RetypedDesc->ValueType = Type;
				RetypedDesc->ValueTypeObject = TypeObject;
				RetypedDesc->ContainerTypes = ContainerTypes;
			});

			RemoveAndReportStaleBindings(Collection, Definition, EventName.IsNone(), RemovedBindings);
			Definition.BindAllParameters();
		});
		return RemovedBindings;
	}

} // namespace UE::Subsonic::EventCollectionEditorSubsystemParametersPrivate

namespace UE::Subsonic::EventCollectionEditorSubsystemPrivate
{
	void ConformSoundContainerValue(const FProperty& Property, void* Value)
	{
		const bool bIsSoundContainer = GetStructType(&Property) == FSoundContainer::StaticStruct();
		const FSoundContainerRules* SoundRules = &UE::SoundContainer::Editor::GetDefaultRules();
		if (bIsSoundContainer && SoundRules)
		{
			FSoundContainer* Sounds = static_cast<FSoundContainer*>(Value);
			Sounds->Conform(*SoundRules);
		}
	}

	void AppendRemovedBindings(USubsonicEventCollection& Collection, const Core::BindingUtils::FStaleBindingsMap& StaleBindings, TArray<FSubsonicRemovedBinding>& OutRemoved)
	{
		for (const TPair<FName, TArray<Core::BindingUtils::FStalePropertyHandle>>& Pair : StaleBindings)
		{
			for (const Core::BindingUtils::FStalePropertyHandle& Entry : Pair.Value)
			{
				FSubsonicRemovedBinding& Removed = OutRemoved.AddDefaulted_GetRef();
				Removed.Collection = &Collection;
				Removed.EventName = Entry.Action.Event.EventName;
				Removed.ActionIndex = Entry.Action.Index;
				Removed.PropertyPath = Entry.Property;
				Removed.ParameterName = Pair.Key;
			}
		}
	}

	void DescribeCollectionParameters(const USubsonicEventCollection& Collection, TArray<FSubsonicParameterDescription>& OutParameters)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		const Core::FSubsonicEventCollectionDefinition& Definition = Collection.GetDefinition();
		const TArray<const Core::FSubsonicEventCollectionDefinition*> Ancestors = Definition.GetEffectiveAncestors();
		Definition.ForEachEffectiveParameter([&Definition, &Ancestors, &OutParameters](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess Access, bool bIsInherited, const Core::FEventCollectionAncestorMetadata& Source)
		{
			if (Core::DataStoreNames::IsAudioHandleParameter(Desc))
			{
				return;
			}

			if (!bIsInherited)
			{
				DescribeParameter(Definition.GetParameters(), Desc, Access, FString(), OutParameters);
				return;
			}

			const Core::FSubsonicEventCollectionDefinition* const* Ancestor = Ancestors.FindByPredicate([&Source](const Core::FSubsonicEventCollectionDefinition* Candidate)
			{
				return Candidate->GetCollectionId() == Source.CollectionId;
			});
			if (Ancestor)
			{
				const UObject* AncestorObject = Core::CollectionUtilities::FindReferencedCollectionObject(Definition, Source.CollectionId);
				DescribeParameter((*Ancestor)->GetParameters(), Desc, Access, ToDisplayPath(AncestorObject), OutParameters);
			}
		});
		SortByName(OutParameters);
	}

	void DescribeEventParameters(const Core::FSubsonicEvent& Event, const FString& InheritedFrom, TArray<FSubsonicParameterDescription>& OutParameters)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		const FSubsonicParameterStore& Store = Event.GetParameters();
		Store.ForEachParameter([&Store, &InheritedFrom, &OutParameters](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess Access)
		{
			if (!Core::DataStoreNames::IsAudioHandleParameter(Desc))
			{
				DescribeParameter(Store, Desc, Access, InheritedFrom, OutParameters);
			}
		});
		SortByName(OutParameters);
	}
} // namespace UE::Subsonic::EventCollectionEditorSubsystemPrivate

namespace UE::Subsonic
{
	FName USubsonicEventCollectionEditorSubsystem::AddParameter(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagPropertyType Type, TArray<FSubsonicRemovedBinding>& OutRemovedBindings, UObject* TypeObject, bool bIsPublic, EPropertyBagContainerType ContainerType)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		OutRemovedBindings.Reset();
		if (!ValidateCollection(TEXT("AddParameter"), Collection, EAssetAccess::Write))
		{
			return NAME_None;
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("AddParameter"), *Collection, EventName);
		FName BagName;
		if (!Store
			|| !SanitizeNewName(TEXT("AddParameter"), TEXT("Name"), Name, BagName)
			|| !ValidateParameterNameIsFree(TEXT("AddParameter"), *Collection, EventName, *Store, BagName)
			|| !ValidateParameterType(TEXT("AddParameter"), Type, TypeObject, ContainerType))
		{
			return NAME_None;
		}

		TransactCollection(*Collection, LOCTEXT("AddParameter", "Add Subsonic Parameter"), [Collection, EventName, BagName, Type, TypeObject, bIsPublic, ContainerType, &OutRemovedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, *Collection, EventName);
			check(MutableStore);
			Editor::EventCollectionEdits::ChangeParameterDescs(*MutableStore, [BagName, Type, TypeObject, ContainerType](TArray<FPropertyBagPropertyDesc>& Descs)
			{
				Descs.Emplace(BagName, ContainerType, Type, TypeObject);
			});

			if (bIsPublic)
			{
				MutableStore->SetMemberAccess(BagName, ESubsonicMemberAccess::Public);
			}

			// A public parameter can hide an inherited one of its name that bindings read, here and in child collections.
			RemoveAndReportStaleBindings(*Collection, Definition, EventName.IsNone(), OutRemovedBindings);
			Definition.BindAllParameters();
		});
		return BagName;
	}

	FName USubsonicEventCollectionEditorSubsystem::RenameParameter(USubsonicEventCollection* Collection, FName EventName, FName Name, FName NewName, TArray<FSubsonicRemovedBinding>& OutRemovedBindings)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		OutRemovedBindings.Reset();
		if (!ValidateCollection(TEXT("RenameParameter"), Collection, EAssetAccess::Write))
		{
			return NAME_None;
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("RenameParameter"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("RenameParameter"), *Collection, EventName, *Store, Name) : nullptr;
		FName NewBagName;
		if (!Desc || !SanitizeNewName(TEXT("RenameParameter"), TEXT("NewName"), NewName, NewBagName))
		{
			return NAME_None;
		}

		// A change of case alone is ignored.
		const FName OldBagName = Desc->Name;
		if (NewBagName == OldBagName)
		{
			return OldBagName;
		}

		if (!ValidateParameterNameIsFree(TEXT("RenameParameter"), *Collection, EventName, *Store, NewBagName))
		{
			return NAME_None;
		}

		// Found before the rename, while each still reads the parameter. A collection parameter is read by loaded collections
		// that inherit from this one too.
		TArray<FBindingToMove> Bindings;
		FindBindingsReading(*Collection, EventName, *Store, OldBagName, Bindings);
		if (EventName.IsNone())
		{
			for (USubsonicEventCollection* Descendant : FindLoadedDescendants(*Collection))
			{
				FindBindingsReading(*Descendant, NAME_None, *Store, OldBagName, Bindings);
			}
		}

		if (!ValidateNewNameUnshadowed(TEXT("RenameParameter"), Bindings, *Store, OldBagName, NewBagName))
		{
			return NAME_None;
		}

		TransactCollection(*Collection, LOCTEXT("RenameParameter", "Rename Subsonic Parameter"), [Collection, EventName, OldBagName, NewBagName, &Bindings, &OutRemovedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, *Collection, EventName);
			check(MutableStore);

			// The store moves a renamed parameter's access level from its old name, so the names it remembers are brought up to
			// date first.
			MutableStore->MoveAccessToRenamedParameters();
			MutableStore->RememberParameterNames();

			// Renamed in place, keeping the parameter's ID and value.
			Editor::EventCollectionEdits::ChangeParameterDescs(*MutableStore, [OldBagName, NewBagName](TArray<FPropertyBagPropertyDesc>& Descs)
			{
				FPropertyBagPropertyDesc* RenamedDesc = Descs.FindByPredicate([OldBagName](const FPropertyBagPropertyDesc& Candidate) { return Candidate.Name == OldBagName; });
				check(RenamedDesc);
				RenamedDesc->Name = NewBagName;
			});

			// The access level moves to the new name before the stale-binding scan, which reads it.
			MutableStore->MoveAccessToRenamedParameters();
			MutableStore->RememberParameterNames();

			for (const FBindingToMove& Binding : Bindings)
			{
				if (Binding.Collection != Collection)
				{
					ModifyDescendant(*Binding.Collection);
				}
			}
			MoveBindings(Bindings, NewBagName);

			// Drops any binding the renamed parameter can't drive after all, or now hides from the parameter that drove it.
			RemoveAndReportStaleBindings(*Collection, Definition, EventName.IsNone(), OutRemovedBindings);
			Definition.BindAllParameters();
		});
		return NewBagName;
	}

	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::SetParameterType(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagPropertyType Type, UObject* TypeObject)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		if (!ValidateCollection(TEXT("SetParameterType"), Collection, EAssetAccess::Write))
		{
			return TArray<FSubsonicRemovedBinding>();
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("SetParameterType"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("SetParameterType"), *Collection, EventName, *Store, Name) : nullptr;
		if (!Desc || !ValidateParameterType(TEXT("SetParameterType"), Type, TypeObject, EPropertyBagContainerType::None))
		{
			return TArray<FSubsonicRemovedBinding>();
		}

		// The container stays unless the new type can't be held in it.
		const EPropertyBagContainerType CurrentContainer = Desc->ContainerTypes.GetFirstContainerType();
		const EPropertyBagContainerType KeptContainer = IsContainerOffered(Type, TypeObject, CurrentContainer) ? CurrentContainer : EPropertyBagContainerType::None;
		return RetypeParameter(*Collection, EventName, *Desc, Type, TypeObject, KeptContainer, LOCTEXT("SetParameterType", "Set Subsonic Parameter Type"));
	}

	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::SetParameterContainerType(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagContainerType ContainerType)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		if (!ValidateCollection(TEXT("SetParameterContainerType"), Collection, EAssetAccess::Write))
		{
			return TArray<FSubsonicRemovedBinding>();
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("SetParameterContainerType"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("SetParameterContainerType"), *Collection, EventName, *Store, Name) : nullptr;
		if (!Desc)
		{
			return TArray<FSubsonicRemovedBinding>();
		}

		UObject* TypeObject = const_cast<UObject*>(Desc->ValueTypeObject.Get());
		const FEdGraphPinType ValuePinType = UE::StructUtils::GetPropertyDescAsPin(FPropertyBagPropertyDesc(TEXT("Value"), Desc->ValueType, TypeObject));
		if (!ValidateContainerType(TEXT("SetParameterContainerType"), ValuePinType, ContainerType))
		{
			return TArray<FSubsonicRemovedBinding>();
		}
		return RetypeParameter(*Collection, EventName, *Desc, Desc->ValueType, TypeObject, ContainerType, LOCTEXT("SetParameterContainerType", "Set Subsonic Parameter Container"));
	}

	void USubsonicEventCollectionEditorSubsystem::SetParameterValue(USubsonicEventCollection* Collection, FName EventName, FName Name, const FString& Value)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		if (!ValidateCollection(TEXT("SetParameterValue"), Collection, EAssetAccess::Write))
		{
			return;
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("SetParameterValue"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("SetParameterValue"), *Collection, EventName, *Store, Name) : nullptr;
		if (!Desc)
		{
			return;
		}

		if (!Desc->CachedProperty)
		{
			RaiseError(TEXT("SetParameterValue"), FString::Printf(TEXT("parameter '%s' has no value to set; give it a type with SetParameterType"), *Desc->Name.ToString()));
			return;
		}

		// Imported into a copy so a value that fails leaves the store and the undo history untouched.
		const FProperty& Property = *Desc->CachedProperty;
		const FString ParameterName = Desc->Name.ToString();
		FInstancedPropertyBag EditedBag = Store->GetConstParameters();
		void* EditedValue = Property.ContainerPtrToValuePtr<void>(EditedBag.GetMutableValue().GetMemory());
		const void* CurrentValue = Property.ContainerPtrToValuePtr<void>(Store->GetConstParameters().GetValue().GetMemory());

		// An array or a set names its element type, as in TArray<float>.
		FString ExtendedTypeName;
		const FString TypeName = Property.GetCPPType(&ExtendedTypeName) + ExtendedTypeName;

		FStringOutputDevice ImportErrors;
		const TCHAR* ValueEnd = Property.ImportText_Direct(*Value, EditedValue, nullptr, PPF_None, &ImportErrors);
		if (!ValueEnd)
		{
			RaiseError(TEXT("SetParameterValue"), FString::Printf(TEXT("'%s' is not a valid %s for parameter '%s'. %s"), *Value, *TypeName, *ParameterName, *ImportErrors));
			return;
		}

		while (FChar::IsWhitespace(*ValueEnd))
		{
			++ValueEnd;
		}
		if (*ValueEnd != TEXT('\0'))
		{
			RaiseError(TEXT("SetParameterValue"), FString::Printf(TEXT("'%s' is not a valid %s for parameter '%s'; '%s' was left over"), *Value, *TypeName, *ParameterName, ValueEnd));
			return;
		}

		ConformSoundContainerValue(Property, EditedValue);

		if (!ValidateReferencedAssetsReadable(TEXT("SetParameterValue"), Property, EditedValue, CurrentValue, ParameterName))
		{
			return;
		}

		if (Property.Identical(CurrentValue, EditedValue))
		{
			return;
		}

		const FName BagName = Desc->Name;
		TransactCollection(*Collection, LOCTEXT("SetParameterValue", "Set Subsonic Parameter Value"), [Collection, EventName, BagName, &EditedBag](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, *Collection, EventName);
			check(MutableStore);
			const FPropertyBagPropertyDesc* MutableDesc = MutableStore->FindPropertyDescByName(BagName);
			check(MutableDesc && MutableDesc->CachedProperty);
			const FProperty* MutableProperty = MutableDesc->CachedProperty;
			void* StoredValue = MutableProperty->ContainerPtrToValuePtr<void>(MutableStore->GetParameters().GetMutableValue().GetMemory());
			const void* NewValue = MutableProperty->ContainerPtrToValuePtr<void>(EditedBag.GetValue().GetMemory());
			MutableProperty->CopyCompleteValue(StoredValue, NewValue);

			// Copies the new value into the properties bound to it.
			Definition.BindAllParameters();
		});
	}

	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::SetParameterPublic(USubsonicEventCollection* Collection, FName EventName, FName Name, bool bIsPublic)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		TArray<FSubsonicRemovedBinding> RemovedBindings;
		if (!ValidateCollection(TEXT("SetParameterPublic"), Collection, EAssetAccess::Write))
		{
			return RemovedBindings;
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("SetParameterPublic"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("SetParameterPublic"), *Collection, EventName, *Store, Name) : nullptr;
		if (!Desc)
		{
			return RemovedBindings;
		}

		const FName BagName = Desc->Name;
		const ESubsonicMemberAccess Access = bIsPublic ? ESubsonicMemberAccess::Public : ESubsonicMemberAccess::Private;
		const ESubsonicMemberAccess CurrentAccess = Store->GetMemberAccess(BagName);
		if (CurrentAccess == Access)
		{
			return RemovedBindings;
		}

		const FText TransactionDescription = bIsPublic
			? LOCTEXT("MakeParameterPublic", "Make Subsonic Parameter Public")
			: LOCTEXT("MakeParameterPrivate", "Make Subsonic Parameter Private");
		TransactCollection(*Collection, TransactionDescription, [Collection, EventName, BagName, Access, &RemovedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, *Collection, EventName);
			check(MutableStore);
			MutableStore->SetMemberAccess(BagName, Access);

			// Which parameter of a name a binding reads depends on access (see BindingUtils::FindBindingSource).
			RemoveAndReportStaleBindings(*Collection, Definition, EventName.IsNone(), RemovedBindings);
			Definition.BindAllParameters();
		});
		return RemovedBindings;
	}

	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::RemoveParameter(USubsonicEventCollection* Collection, FName EventName, FName Name)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		TArray<FSubsonicRemovedBinding> RemovedBindings;
		if (!ValidateCollection(TEXT("RemoveParameter"), Collection, EAssetAccess::Write))
		{
			return RemovedBindings;
		}

		const FSubsonicParameterStore* Store = FindStore(TEXT("RemoveParameter"), *Collection, EventName);
		const FPropertyBagPropertyDesc* Desc = Store ? FindEditableParameter(TEXT("RemoveParameter"), *Collection, EventName, *Store, Name) : nullptr;
		if (!Desc)
		{
			return RemovedBindings;
		}

		const FName BagName = Desc->Name;
		TransactCollection(*Collection, LOCTEXT("RemoveParameter", "Remove Subsonic Parameter"), [Collection, EventName, BagName, &RemovedBindings](Core::FSubsonicEventCollectionDefinition& Definition)
		{
			FSubsonicParameterStore* MutableStore = FindMutableStore(Definition, *Collection, EventName);
			check(MutableStore);

			// Cleared first: SetMemberAccess ignores a name the bag no longer holds.
			MutableStore->SetMemberAccess(BagName, ESubsonicMemberAccess::Private);
			Editor::EventCollectionEdits::ChangeParameterDescs(*MutableStore, [BagName](TArray<FPropertyBagPropertyDesc>& Descs)
			{
				Descs.RemoveAll([BagName](const FPropertyBagPropertyDesc& Candidate) { return Candidate.Name == BagName; });
			});

			RemoveAndReportStaleBindings(*Collection, Definition, EventName.IsNone(), RemovedBindings);
			Definition.BindAllParameters();
		});
		return RemovedBindings;
	}

	TArray<FSubsonicRemovedBinding> USubsonicEventCollectionEditorSubsystem::OverrideInheritedParameter(USubsonicEventCollection* Collection, FName Name)
	{
		using namespace EventCollectionEditorSubsystemParametersPrivate;

		TArray<FSubsonicRemovedBinding> RemovedBindings;
		if (!ValidateCollection(TEXT("OverrideInheritedParameter"), Collection, EAssetAccess::Write))
		{
			return RemovedBindings;
		}

		if (Name.IsNone())
		{
			RaiseError(TEXT("OverrideInheritedParameter"), TEXT("Name must not be None"));
			return RemovedBindings;
		}

		const FName BagName = FInstancedPropertyBag::SanitizePropertyName(Name);
		const Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		const FPropertyBagPropertyDesc* LocalDesc = Definition.GetParameters().FindPropertyDescByName(BagName);
		if (LocalDesc && Core::DataStoreNames::IsAudioHandleParameter(*LocalDesc))
		{
			RaiseAudioHandleError(TEXT("OverrideInheritedParameter"), BagName);
			return RemovedBindings;
		}

		if (LocalDesc)
		{
			RaiseError(TEXT("OverrideInheritedParameter"), FString::Printf(TEXT("'%s' has its own parameter '%s' already; edit it with the other parameter functions"),
				*ToDisplayPath(Collection), *BagName.ToString()));
			return RemovedBindings;
		}

		const FSubsonicParameterStore* Source = Editor::EventCollectionEdits::FindInheritedParameterSource(Definition, BagName);
		const FPropertyBagPropertyDesc* SourceDesc = Source ? Source->FindPropertyDescByName(BagName) : nullptr;
		if (!SourceDesc)
		{
			RaiseError(TEXT("OverrideInheritedParameter"), FString::Printf(TEXT("'%s' inherits no parameter '%s'; add one with AddParameter (see Parameters in DescribeEventCollection)"),
				*ToDisplayPath(Collection), *BagName.ToString()));
			return RemovedBindings;
		}

		if (Core::DataStoreNames::IsAudioHandleParameter(*SourceDesc))
		{
			RaiseAudioHandleError(TEXT("OverrideInheritedParameter"), BagName);
			return RemovedBindings;
		}

		TransactCollection(*Collection, LOCTEXT("OverrideInheritedParameter", "Override Inherited Subsonic Parameter"), [Collection, BagName, &RemovedBindings](Core::FSubsonicEventCollectionDefinition& MutableDefinition)
		{
			Editor::EventCollectionEdits::OverrideInheritedParameter(MutableDefinition, BagName);

			// The copy holds the inherited value and access, but a public copy hides the parameter from descendants that bound
			// another parent's parameter of its name.
			RemoveAndReportStaleBindings(*Collection, MutableDefinition, true /* bIncludeDescendants */, RemovedBindings);
			MutableDefinition.BindAllParameters();
		});
		return RemovedBindings;
	}
} // namespace UE::Subsonic

#undef LOCTEXT_NAMESPACE
