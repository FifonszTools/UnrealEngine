// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicBindingUtils.h"

#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/StructView.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicEventCollection.h"
#include "SubsonicExecutor.h"
#include "SubsonicParameterStore.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "Algo/AllOf.h"
#include "Editor.h"
#include "Misc/MessageDialog.h"
#endif // WITH_EDITOR

#define LOCTEXT_NAMESPACE "SubsonicBindingUtils"


namespace UE::Subsonic::Core::BindingUtils
{
	namespace BindingUtilsPrivate
	{
		FResolvedActionProperty TryResolveInBag(const FInstancedPropertyBag* Bag, FName PropertyName)
		{
			if (const UPropertyBag* BagStruct = Bag ? Bag->GetPropertyBagStruct() : nullptr)
			{
				if (const FPropertyBagPropertyDesc* Desc = BagStruct->FindPropertyDescByName(PropertyName); Desc && Desc->CachedProperty)
				{
					if (const FConstStructView View = Bag->GetValue(); View.IsValid())
					{
						return FResolvedActionProperty
						{
							.Property = Desc->CachedProperty,
							.ValueAddress = Desc->CachedProperty->ContainerPtrToValuePtr<void>(View.GetMemory())
						};
					}
				}
			}

			return { };
		}

		// Whether a reference of From's kind can be stored into To's kind: the same kind, whose values copy as they
		// are, or a hard object reference into a soft one. A soft reference never drives a hard one, as that needs a
		// load, and no other mix of kinds (weak, lazy, class) shares a value layout.
		bool CanStoreObjectReference(const FObjectPropertyBase& From, const FObjectPropertyBase& To)
		{
			if (From.GetClass() == To.GetClass())
			{
				return true;
			}

			const bool bFromHardObject = From.IsA<FObjectProperty>() && !From.IsA<FClassProperty>();
			const bool bToSoftObject = To.IsA<FSoftObjectProperty>() && !To.IsA<FSoftClassProperty>();
			return bFromHardObject && bToSoftObject;
		}

		// The hard object property of From, if every object it holds implements the interface To holds: From's class
		// implements it. Null for any other pair, a class property among them.
		const FObjectProperty* FindObjectForInterface(const FProperty& From, const FProperty& To)
		{
			const FInterfaceProperty* ToInterface = CastField<FInterfaceProperty>(&To);
			const FObjectProperty* FromObject = CastField<FObjectProperty>(&From);
			const bool bImplements = ToInterface && FromObject && !FromObject->IsA<FClassProperty>() && FromObject->PropertyClass && ToInterface->InterfaceClass
				&& FromObject->PropertyClass->ImplementsInterface(ToInterface->InterfaceClass);
			return bImplements ? FromObject : nullptr;
		}
	} // namespace BindingUtilsPrivate

	FName MakePathName(TConstArrayView<FName> Segments)
	{
		if (Segments.IsEmpty())
		{
			return NAME_None;
		}

		if (Segments.Num() == 1)
		{
			return Segments.Last();
		}

		TStringBuilder<256> Builder;
		Segments[0].AppendString(Builder);
		for (int32 Index = 1; Index < Segments.Num(); ++Index)
		{
			Builder.AppendChar(TEXT('.'));
			Segments[Index].AppendString(Builder);
		}

		return FName(Builder.ToView());
	}

	bool ArePropertiesBindingCompatible(const FProperty* FromBag, const FProperty* ToAction)
	{
		check(FromBag);
		check(ToAction);

		// A parameter holds one value, so it never drives a fixed-size array property, whose value is several. SameType
		// does not compare ArrayDim.
		if (FromBag->ArrayDim != 1 || ToAction->ArrayDim != 1)
		{
			return false;
		}

		if (ToAction->SameType(FromBag))
		{
			return true;
		}

		// FFloatProperty <-> FDoubleProperty in either direction. Blueprint emits "float"
		// pin literals through MakeLiteralDouble (MakeLiteralFloat has no UFUNCTION
		// marker), so the bag entry can be FDoubleProperty while the action UPROPERTY
		// is FFloatProperty -- and vice versa when an action field is typed double.
		// Conversion happens at copy time in CopyCompatibleValue.
		const bool bFromFloat  = FromBag->IsA<FFloatProperty>();
		const bool bFromDouble = FromBag->IsA<FDoubleProperty>();
		const bool bToFloat    = ToAction->IsA<FFloatProperty>();
		const bool bToDouble   = ToAction->IsA<FDoubleProperty>();
		if ((bFromFloat || bFromDouble) && (bToFloat || bToDouble))
		{
			return true;
		}

		if (BindingUtilsPrivate::FindObjectForInterface(*FromBag, *ToAction))
		{
			return true;
		}

		const FObjectPropertyBase* ActionObj = CastField<FObjectPropertyBase>(ToAction);
		const FObjectPropertyBase* BagObj = CastField<FObjectPropertyBase>(FromBag);

		return ActionObj && BagObj && BagObj->PropertyClass->IsChildOf(ActionObj->PropertyClass)
			&& BindingUtilsPrivate::CanStoreObjectReference(*BagObj, *ActionObj);
	}

	bool CopyCompatibleValue(const FProperty* FromProp, const void* FromAddr, const FProperty* ToProp, void* ToAddr)
	{
		if (!FromProp || !ToProp || !FromAddr || !ToAddr)
		{
			return false;
		}

		// One value into one value, as ArePropertiesBindingCompatible admits: CopyCompleteValue copies ArrayDim elements,
		// which would run past a single value on either side.
		if (FromProp->ArrayDim != 1 || ToProp->ArrayDim != 1)
		{
			return false;
		}

		// Exact-type match: strict memcpy via the destination property's CopyCompleteValue.
		if (ToProp->SameType(FromProp))
		{
			ToProp->CopyCompleteValue(ToAddr, FromAddr);
			return true;
		}

		// Float <-> double conversion. Read via the source's typed getter to avoid relying on
		// the byte-level layout of either property; cast via static_cast<double>, write via the
		// destination's typed setter.
		const FFloatProperty*  FromFloat  = CastField<FFloatProperty>(FromProp);
		const FDoubleProperty* FromDouble = CastField<FDoubleProperty>(FromProp);
		if (FromFloat || FromDouble)
		{
			const double Value = FromFloat
				? static_cast<double>(FromFloat->GetPropertyValue(FromAddr))
				: FromDouble->GetPropertyValue(FromAddr);

			if (const FFloatProperty* ToFloat = CastField<FFloatProperty>(ToProp))
			{
				ToFloat->SetPropertyValue(ToAddr, static_cast<float>(Value));
				return true;
			}
			if (const FDoubleProperty* ToDouble = CastField<FDoubleProperty>(ToProp))
			{
				ToDouble->SetPropertyValue(ToAddr, Value);
				return true;
			}
		}

		// Object subclass widening: pointer copy is type-stable across an IsChildOf relation between properties of
		// one kind. A hard reference into a soft one is read as an object and stored as a path, since the two kinds
		// lay their values out differently. Mirrors the asymmetric direction (FromBag IsChildOf ToAction) and the
		// kinds ArePropertiesBindingCompatible admits, so the two helpers stay in sync on accepted shapes.
		const FObjectPropertyBase* FromObj = CastField<FObjectPropertyBase>(FromProp);
		const FObjectPropertyBase* ToObj   = CastField<FObjectPropertyBase>(ToProp);
		if (FromObj && ToObj && FromObj->PropertyClass->IsChildOf(ToObj->PropertyClass) && BindingUtilsPrivate::CanStoreObjectReference(*FromObj, *ToObj))
		{
			if (FromObj->GetClass() == ToObj->GetClass())
			{
				ToProp->CopyCompleteValue(ToAddr, FromAddr);
			}
			else
			{
				ToObj->SetObjectPropertyValue(ToAddr, FromObj->GetObjectPropertyValue(FromAddr));
			}
			return true;
		}

		// An object into an interface it implements: the interface holds the object and its interface address.
		if (const FObjectProperty* FromObject = BindingUtilsPrivate::FindObjectForInterface(*FromProp, *ToProp))
		{
			const FInterfaceProperty* ToInterface = CastFieldChecked<FInterfaceProperty>(ToProp);
			UObject* Object = FromObject->GetObjectPropertyValue(FromAddr);
			ToInterface->SetPropertyValue(ToAddr, FScriptInterface(Object, Object ? Object->GetInterfaceAddress(ToInterface->InterfaceClass) : nullptr));
			return true;
		}

		return false;
	}

	bool CopyBoundParameter(const FExecutorContext& Context, FName ParamName, const FProperty& ToProp, void* ToAddr)
	{
		const FExecutorContext::FBoundParameter Bound = Context.FindBoundParameter(ParamName, [&ToProp](const FProperty& FromProp)
		{
			return ArePropertiesBindingCompatible(&FromProp, &ToProp);
		});

		return Bound.Property && CopyCompatibleValue(Bound.Property, Bound.ValueAddress, &ToProp, ToAddr);
	}

	FResolvedActionProperty ResolvePropertyByPath(const void* ContainerPtr, const UScriptStruct* OwningStruct, FName PropertyName)
	{
		if (!ContainerPtr || !OwningStruct || PropertyName.IsNone())
		{
			return { };
		}

		TStringBuilder<256> NameBuilder;
		PropertyName.ToString(NameBuilder);
		const FStringView NameView(NameBuilder);

		// Splits a segment that may carry a "[N]" suffix into its property name and
		// optional integer index. "Modifiers[0]" -> ("Modifiers", 0); "Sound" -> ("Sound", INDEX_NONE).
		auto ParseSegment = [](FStringView SegmentView, FName& OutName, int32& OutArrayIndex)
		{
			OutArrayIndex = INDEX_NONE;

			int32 BracketStart = INDEX_NONE;
			if (!SegmentView.FindChar(TEXT('['), BracketStart))
			{
				OutName = FName(SegmentView);
				return;
			}

			OutName = FName(SegmentView.Left(BracketStart));

			const FStringView AfterBracket = SegmentView.RightChop(BracketStart + 1);
			int32 BracketEnd = INDEX_NONE;
			if (!AfterBracket.FindChar(TEXT(']'), BracketEnd))
			{
				return;
			}

			OutArrayIndex = FCString::Atoi(AfterBracket.GetData());
		};

		const UScriptStruct* InstancedBagStruct = TBaseStructure<FInstancedPropertyBag>::Get();
		const UScriptStruct* InstancedStructStruct = TBaseStructure<FInstancedStruct>::Get();

		const void* CurrentContainer = ContainerPtr;
		const UScriptStruct* CurrentStruct = OwningStruct;

		int32 SegmentStart = 0;
		while (SegmentStart < NameView.Len())
		{
			int32 RelativeDot = INDEX_NONE;
			const FStringView Tail = NameView.RightChop(SegmentStart);
			Tail.FindChar(TEXT('.'), RelativeDot);
			const int32 SegmentEnd = (RelativeDot == INDEX_NONE) ? NameView.Len() : SegmentStart + RelativeDot;
			const bool bIsLastSegment = (SegmentEnd == NameView.Len());

			FName SegmentName;
			int32 ArrayIndex = INDEX_NONE;
			ParseSegment(NameView.Mid(SegmentStart, SegmentEnd - SegmentStart), SegmentName, ArrayIndex);

			FProperty* Found = CurrentStruct ? CurrentStruct->FindPropertyByName(SegmentName) : nullptr;
			if (!Found)
			{
				return { };
			}

			// Array indexing: "Modifiers[N]" -- the property must be an FArrayProperty and
			// the index must be in range. The element value sits at FScriptArrayHelper::GetRawPtr(N);
			// when the path continues past this segment, descend into the element's struct (unwrapping
			// FInstancedStruct if the array element is one).
			if (ArrayIndex != INDEX_NONE)
			{
				FArrayProperty* ArrayProp = CastField<FArrayProperty>(Found);
				if (!ArrayProp)
				{
					return { };
				}

				FScriptArrayHelper ArrayHelper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(const_cast<void*>(CurrentContainer)));
				if (ArrayIndex < 0 || ArrayIndex >= ArrayHelper.Num())
				{
					return { };
				}

				void* ElementAddr = ArrayHelper.GetRawPtr(ArrayIndex);

				if (bIsLastSegment)
				{
					return FResolvedActionProperty
					{
						.Property = ArrayProp->Inner,
						.ValueAddress = ElementAddr
					};
				}

				FStructProperty* InnerStructProp = CastField<FStructProperty>(ArrayProp->Inner);
				if (!InnerStructProp)
				{
					return { };
				}

				if (InnerStructProp->Struct == InstancedStructStruct)
				{
					const FInstancedStruct* Inst = static_cast<const FInstancedStruct*>(ElementAddr);
					CurrentStruct = Inst->GetScriptStruct();
					CurrentContainer = Inst->GetMemory();
					if (!CurrentStruct || !CurrentContainer)
					{
						return { };
					}
				}
				else
				{
					CurrentStruct = InnerStructProp->Struct;
					CurrentContainer = ElementAddr;
				}

				SegmentStart = SegmentEnd + 1; // skip the dot
				continue;
			}

			if (bIsLastSegment)
			{
				return FResolvedActionProperty
				{
					.Property = Found,
					.ValueAddress = Found->ContainerPtrToValuePtr<void>(CurrentContainer)
				};
			}

			FStructProperty* StructProp = CastField<FStructProperty>(Found);
			if (!StructProp)
			{
				// Path passes through a non-struct field -- invalid (no way to descend).
				return { };
			}

			const void* InnerContainer = StructProp->ContainerPtrToValuePtr<void>(CurrentContainer);

			// FInstancedPropertyBag transition: the bag's contents are dynamic and not part
			// of the bag's UScriptStruct, so the next segment is looked up as a bag entry.
			// If that entry is itself an FStructProperty and more path segments follow, the
			// walk continues into the entry's struct value memory.
			if (StructProp->Struct == InstancedBagStruct)
			{
				const int32 BagKeyStart = SegmentEnd + 1; // skip the dot
				if (BagKeyStart >= NameView.Len())
				{
					return { };
				}

				int32 BagKeyRelDot = INDEX_NONE;
				NameView.RightChop(BagKeyStart).FindChar(TEXT('.'), BagKeyRelDot);
				const int32 BagKeyEnd = (BagKeyRelDot == INDEX_NONE) ? NameView.Len() : BagKeyStart + BagKeyRelDot;
				const FName BagKey(NameView.Mid(BagKeyStart, BagKeyEnd - BagKeyStart));

				const FResolvedActionProperty BagEntry = BindingUtilsPrivate::TryResolveInBag(
					static_cast<const FInstancedPropertyBag*>(InnerContainer), BagKey);
				if (!BagEntry.Property)
				{
					return { };
				}

				if (BagKeyEnd == NameView.Len())
				{
					// Bag entry is the terminal segment.
					return BagEntry;
				}

				// More segments follow -- the bag entry must be a FStructProperty for the
				// descent to continue into its struct value memory.
				const FStructProperty* EntryStructProp = CastField<FStructProperty>(BagEntry.Property);
				if (!EntryStructProp)
				{
					return { };
				}

				CurrentContainer = BagEntry.ValueAddress;
				CurrentStruct = EntryStructProp->Struct;
				SegmentStart = BagKeyEnd + 1; // skip the dot
				continue;
			}

			// Unwrap a standalone FInstancedStruct UPROPERTY the same way the array path does,
			// so paths like "SomeField.InnerField" work when SomeField is an FInstancedStruct.
			if (StructProp->Struct == InstancedStructStruct)
			{
				const FInstancedStruct* Inst = static_cast<const FInstancedStruct*>(InnerContainer);
				CurrentStruct = Inst->GetScriptStruct();
				CurrentContainer = Inst->GetMemory();
				if (!CurrentStruct || !CurrentContainer)
				{
					return { };
				}
				SegmentStart = SegmentEnd + 1; // skip the dot
				continue;
			}

			CurrentContainer = InnerContainer;
			CurrentStruct = StructProp->Struct;
			SegmentStart = SegmentEnd + 1; // skip the dot
		}

		return { };
	}

#if WITH_EDITOR
	bool IsAudioHandleSlotPath(const FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct, FName PropertyPath)
	{
		const FResolvedActionProperty Resolved = ResolvePropertyByPath(&Action, &ActionStruct, PropertyPath);
		const FStructProperty* StructProperty = CastField<FStructProperty>(Resolved.Property);
		return StructProperty && DataStoreNames::IsAudioHandleType(StructProperty->Struct);
	}

	FName GetConstantBindingName()
	{
		static const FName ConstantBindingName(TEXT("<Constant>"));
		return ConstantBindingName;
	}

	const FPropertyBagPropertyDesc* FindEventBindingSource(const FSubsonicEvent& Event, FName ParamName, const FProperty& Target)
	{
		const FPropertyBagPropertyDesc* Desc = Event.GetParameters().FindPropertyDescByName(ParamName);
		return Desc && Desc->CachedProperty && ArePropertiesBindingCompatible(Desc->CachedProperty, &Target) ? Desc : nullptr;
	}

	FBindingSource FindBindingSource(const FSubsonicEventCollectionDefinition& Definition, const FSubsonicEvent* Event, FName ParamName, const FProperty& Target)
	{
		const auto CanDrive = [&Target](const FPropertyBagPropertyDesc* Desc)
		{
			return Desc && Desc->CachedProperty && ArePropertiesBindingCompatible(Desc->CachedProperty, &Target);
		};

		// The event's own parameter first, whatever its access, when it can drive Target. One a cook keeps is read at runtime.
		// One a cook strips is the constant seeding copies in: a cook re-keys the binding so that it reads nothing (see
		// FSubsonicEvent::MakeCookedCopy), and the editor's read stops at it, so no collection parameter of the name replaces it.
		if (Event)
		{
			if (const FPropertyBagPropertyDesc* Desc = FindEventBindingSource(*Event, ParamName, Target))
			{
				return { .Store = &Event->GetParameters(), .Desc = Desc, .bIsEventParameter = true };
			}
		}

		const TArray<const FSubsonicEventCollectionDefinition*> Ancestors = Definition.GetEffectiveAncestors();

		// Then the entries of the collection's levels a cook keeps, Public parameters and audio handles, the only ones a cooked
		// build has: the first of the name is the one if it can drive Target. One that cannot ends the search, as the cooked
		// collection keeps only the first such entry of a name, and leaves Target to the constant seeding copies in.
		TOptional<FBindingSource> Found;
		const auto SearchPublicLevel = [&CanDrive, &Found, ParamName](const FSubsonicParameterStore& Store)
		{
			if (const FPropertyBagPropertyDesc* Desc = Store.FindPropertyDescByName(ParamName); Desc && Store.IsKeptByCook(ParamName))
			{
				Found = CanDrive(Desc) ? FBindingSource{ .Store = &Store, .Desc = Desc } : FBindingSource{ };
			}
			return Found.IsSet();
		};

		if (!SearchPublicLevel(Definition.GetParameters()))
		{
			for (const FSubsonicEventCollectionDefinition* Ancestor : Ancestors)
			{
				if (Ancestor && SearchPublicLevel(Ancestor->GetParameters()))
				{
					break;
				}
			}
		}

		if (Found.IsSet() && Found->Store)
		{
			return Found.GetValue();
		}

		// No kept entry of the name that a read at runtime finds and that can drive Target: the nearest parameter of the
		// collection's levels that a cook strips and that can, the constant seeding copies in, which no read at runtime replaces.
		const auto CanDriveAsConstant = [&CanDrive, ParamName](const FSubsonicParameterStore& Store, const FPropertyBagPropertyDesc* Desc)
		{
			return CanDrive(Desc) && !Store.IsKeptByCook(ParamName);
		};

		if (const FPropertyBagPropertyDesc* Desc = Definition.GetParameters().FindPropertyDescByName(ParamName); CanDriveAsConstant(Definition.GetParameters(), Desc))
		{
			return { .Store = &Definition.GetParameters(), .Desc = Desc };
		}

		for (const FSubsonicEventCollectionDefinition* Ancestor : Ancestors)
		{
			if (!Ancestor)
			{
				continue;
			}

			if (const FPropertyBagPropertyDesc* Desc = Ancestor->GetParameters().FindPropertyDescByName(ParamName); CanDriveAsConstant(Ancestor->GetParameters(), Desc))
			{
				return { .Store = &Ancestor->GetParameters(), .Desc = Desc };
			}
		}

		return { };
	}

	void SeedBindings(const FSubsonicEventCollectionDefinition& Definition, const FSubsonicEvent* Event, FSubsonicEventActionBase& Action, const UScriptStruct& ActionStruct)
	{
		struct FSeed
		{
			FName ParamName;
			FName Path;
			int32 Depth = 0;
		};
		TArray<FSeed, TInlineAllocator<16>> Seeds;
		for (const TPair<FName, FSubsonicEventActionBoundProperties>& BindingPair : Action.GetBindings())
		{
			for (const FName& Path : BindingPair.Value.Properties)
			{
				TStringBuilder<256> PathBuilder;
				Path.ToString(PathBuilder);
				Seeds.Add(FSeed{ BindingPair.Key, Path, GetPathDepth(PathBuilder.ToView()) });
			}
		}
		Seeds.Sort([](const FSeed& A, const FSeed& B) { return A.Depth < B.Depth; });

		// Each path resolves as its turn comes, after any copy of what holds it, which can move the memory it names.
		for (const FSeed& Seed : Seeds)
		{
			const FResolvedActionProperty Resolved = ResolvePropertyByPath(&Action, &ActionStruct, Seed.Path);
			if (!Resolved.Property || !Resolved.ValueAddress || Resolved.Property->HasMetaData("NoBinding"))
			{
				continue;
			}

			const FBindingSource Source = FindBindingSource(Definition, Event, Seed.ParamName, *Resolved.Property);
			if (!Source.Store || !Source.Desc)
			{
				continue;
			}

			// CopyCompatibleValue, as the runtime overlay does: the gate admits pairs of another width or kind, such as an
			// object parameter driving a soft object field, which a raw copy would corrupt.
			const FConstStructView BagView = Source.Store->GetConstParameters().GetValue();
			if (const void* SourceAddress = Source.Desc->CachedProperty->ContainerPtrToValuePtr<const void>(BagView.GetMemory()))
			{
				CopyCompatibleValue(Source.Desc->CachedProperty, SourceAddress, Resolved.Property, const_cast<void*>(Resolved.ValueAddress));
			}
		}
	}

	FStaleBindingsMap FindStaleBindings(const FSubsonicEventCollectionDefinition& Definition, const FCollectionHandle& ParentHandle)
	{
		FStaleBindingsMap StaleBindings;

		for (const TPair<FName, FSubsonicEvent>& EventPair : Definition.GetEvents())
		{
			const FSubsonicEvent& Event = EventPair.Value;
			const FEventHandle EventHandle = { .Collection = ParentHandle, .EventName = EventPair.Key };

			int32 ActionIndex = 0;
			for (const FSubsonicEventActionDefinition& ActionDef : Event.GetActionCollection())
			{
				const FActionHandle ActionHandle = { .Event = EventHandle, .Index = ActionIndex++ };
				const TInstancedStruct<FSubsonicEventActionBase>& Action = ActionDef.GetAction();
				const FSubsonicEventActionBase* ActionBase = Action.GetPtr();
				const UScriptStruct* ActionStructType = Action.GetScriptStruct();
				if (!ActionBase || !ActionStructType)
				{
					continue;
				}

				for (const TPair<FName, FSubsonicEventActionBoundProperties>& BindingPair : ActionBase->GetBindings())
				{
					// A binding is stale only when no parameter of its name can drive it, as a cooked build reads them: the
					// event's own, else the collection's or an inherited ancestor's (see FindBindingSource).
					const FName& ParamName = BindingPair.Key;
					for (const FName& BoundPropName : BindingPair.Value.Properties)
					{
						// A handle binding is never pruned: SyncAudioHandles declares a missing name, and validation reports
						// one whose entry has another type.
						if (IsAudioHandleSlotPath(*ActionBase, *ActionStructType, BoundPropName))
						{
							continue;
						}

						// const_cast is safe here: ResolvePropertyByPath does not write through
						// ContainerPtr. Only the returned ValueAddress would permit writes, and it is
						// discarded. BoundPropName is an action-relative, dot- and bracket-qualified path
						// (e.g. "Context.Sound", "Modifiers[0].Sound") authored by the editor binding
						// extension, so ResolvePropertyByPath is required to descend nested structs and
						// indexed elements; a top-level name lookup would flag every such binding as stale.
						const FResolvedActionProperty Resolved = ResolvePropertyByPath(const_cast<FSubsonicEventActionBase*>(ActionBase), ActionStructType, BoundPropName);
						if (!Resolved.Property || !FindBindingSource(Definition, &Event, ParamName, *Resolved.Property).Desc)
						{
							StaleBindings.FindOrAdd(ParamName).Add(FStalePropertyHandle { .Action = ActionHandle, .Property = BoundPropName });
						}
					}
				}
			}
		}

		return StaleBindings;
	}

	FName FindRenameCandidate(const FSubsonicEventCollectionDefinition& Definition, FName OldParamName, const TArray<FStalePropertyHandle>& StaleEntries)
	{
		// The property each stale binding drives, with the event whose action holds it. Each entry's path resolves as
		// FindStaleBindings resolves it, so a nested, instanced or array-element path (e.g.
		// "Context.Sound.Container.SoundData[0].EntryData.AttackTime") gives its leaf property, where a lookup among the
		// action's own members would find none and leave every such binding behind on a rename.
		struct FStaleTarget
		{
			const FSubsonicEvent* Event = nullptr;
			const FProperty* Property = nullptr;
		};
		TArray<FStaleTarget> StaleTargets;
		TSet<FName> StaleEventNames;
		for (const FStalePropertyHandle& Entry : StaleEntries)
		{
			StaleEventNames.Add(Entry.Action.Event.EventName);
			if (const FSubsonicEventActionDefinition* ActionDef = Definition.FindAction(Entry.Action))
			{
				const TInstancedStruct<FSubsonicEventActionBase>& Action = ActionDef->GetAction();
				const FSubsonicEventActionBase* ActionBase = Action.GetPtr();
				const UScriptStruct* ActionStruct = Action.GetScriptStruct();
				if (ActionBase && ActionStruct)
				{
					// const_cast is safe here, as in FindStaleBindings: ResolvePropertyByPath does not write through
					// ContainerPtr, and the returned ValueAddress is discarded.
					const FResolvedActionProperty Resolved = ResolvePropertyByPath(const_cast<FSubsonicEventActionBase*>(ActionBase), ActionStruct, Entry.Property);
					if (Resolved.Property)
					{
						StaleTargets.Add({ .Event = Definition.FindEvent(Entry.Action.Event.EventName), .Property = Resolved.Property });
					}
				}
			}
		}

		if (StaleTargets.IsEmpty())
		{
			return NAME_None;
		}

		// A parameter renamed in place keeps its ID, so the one that had OldParamName's ID takes its bindings, if it can drive
		// every stale target and each reads it under its new name (see FSubsonicParameterStore::FindRenamedParameter). This
		// settles a rename the search by type below finds ambiguous, as when another parameter of the type is bound nowhere.
		const auto FindRenamedInStore = [&Definition, &StaleTargets, OldParamName](const FSubsonicParameterStore& Store)
		{
			const FName Renamed = Store.FindRenamedParameter(OldParamName);
			const FPropertyBagPropertyDesc* Desc = Renamed.IsNone() ? nullptr : Store.FindPropertyDescByName(Renamed);
			const bool bTakesEveryBinding = Desc && Desc->CachedProperty && Algo::AllOf(StaleTargets, [&Definition, &Store, Desc, Renamed](const FStaleTarget& Target)
			{
				return ArePropertiesBindingCompatible(Desc->CachedProperty, Target.Property)
					&& FindBindingSource(Definition, Target.Event, Renamed, *Target.Property).Store == &Store;
			});
			return bTakesEveryBinding ? Renamed : FName();
		};

		if (const FName Renamed = FindRenamedInStore(Definition.GetParameters()); !Renamed.IsNone())
		{
			return Renamed;
		}

		if (StaleEventNames.Num() == 1)
		{
			if (const FSubsonicEvent* Event = Definition.FindEvent(*StaleEventNames.CreateConstIterator()))
			{
				if (const FName Renamed = FindRenamedInStore(Event->GetParameters()); !Renamed.IsNone())
				{
					return Renamed;
				}
			}
		}

		// Collect all parameter names referenced by ANY binding across the ENTIRE collection,
		// so that pre-existing parameters bound elsewhere are excluded as rename candidates.
		TSet<FName> ExistingBoundParams;
		for (const TPair<FName, FSubsonicEvent>& EventPair : Definition.GetEvents())
		{
			for (const FSubsonicEventActionDefinition& ActionDef : EventPair.Value.GetActionCollection())
			{
				if (const FSubsonicEventActionBase* ActionBase = ActionDef.GetAction().GetPtr())
				{
					for (const TPair<FName, FSubsonicEventActionBoundProperties>& BindingPair : ActionBase->GetBindings())
					{
						ExistingBoundParams.Add(BindingPair.Key);
					}
				}
			}
		}

		// The parameters of the collection's bag whose type can drive every stale target: an event's parameter of one of
		// these names cannot be told apart from the collection's, as a binding names either the same way.
		TSet<FName> CollectionNames;

		// The one parameter of Store's bag that could have taken OldParamName's place: not the old name, bound nowhere, of a
		// type that can drive every stale target, and the one every stale binding would read under its name (see
		// FindBindingSource), so a collection parameter that an event's own of its name comes before is not the
		// collection's candidate. An event's parameter of a name the collection's bag also offers is none either. Unset when
		// the bag holds no such parameter, or several (ambiguous).
		const auto FindCandidateInStore = [&](const FSubsonicParameterStore& Store, bool bIsCollectionStore) -> TOptional<FName>
		{
			const UPropertyBag* Bag = Store.GetConstParameters().GetPropertyBagStruct();
			if (!Bag)
			{
				return { };
			}

			TArray<FName, TInlineAllocator<2>> Candidates;
			for (const FPropertyBagPropertyDesc& Desc : Bag->GetPropertyDescs())
			{
				if (Desc.Name == OldParamName || ExistingBoundParams.Contains(Desc.Name) || !Desc.CachedProperty
					|| !Algo::AllOf(StaleTargets, [&Desc](const FStaleTarget& Target) { return ArePropertiesBindingCompatible(Desc.CachedProperty, Target.Property); }))
				{
					continue;
				}

				if (bIsCollectionStore)
				{
					CollectionNames.Add(Desc.Name);
				}
				else if (CollectionNames.Contains(Desc.Name))
				{
					continue;
				}

				const bool bIsReadByEveryBinding = Algo::AllOf(StaleTargets, [&Definition, &Store, &Desc](const FStaleTarget& Target)
				{
					return FindBindingSource(Definition, Target.Event, Desc.Name, *Target.Property).Store == &Store;
				});
				if (bIsReadByEveryBinding)
				{
					Candidates.Add(Desc.Name);
				}
			}

			return Candidates.Num() == 1 ? TOptional<FName>(Candidates[0]) : TOptional<FName>();
		};

		// Check the collection bag first (most common rename target), then the event's own. Scanning per-bag prevents
		// unrelated parameters in other bags from creating false ambiguity.
		if (const TOptional<FName> Result = FindCandidateInStore(Definition.GetParameters(), true /* bIsCollectionStore */))
		{
			return *Result;
		}

		// An event's parameter reaches only its own actions, and the candidate takes every stale binding of OldParamName,
		// so an event's bag is searched only while those bindings all belong to it.
		if (StaleEventNames.Num() == 1)
		{
			if (const FSubsonicEvent* Event = Definition.FindEvent(*StaleEventNames.CreateConstIterator()))
			{
				if (const TOptional<FName> Result = FindCandidateInStore(Event->GetParameters(), false /* bIsCollectionStore */))
				{
					return *Result;
				}
			}
		}

		return NAME_None;
	}

	void PromptForStaleBindings(const FSubsonicEventCollectionDefinition& Definition, const FStaleBindingsMap& StaleBindings, EStaleBindingResponse& OutResponse)
	{
		// Detect rename candidates for each stale parameter.
		TMap<FName, FName> RenameMap;
		for (const TPair<FName, TArray<FStalePropertyHandle>>& Pair : StaleBindings)
		{
			const FName Candidate = FindRenameCandidate(Definition, Pair.Key, Pair.Value);
			if (!Candidate.IsNone())
			{
				RenameMap.Add(Pair.Key, Candidate);
			}
		}

		const bool bCanRebind = RenameMap.Num() == StaleBindings.Num();

		if (bCanRebind)
		{
			// All stale params have rename candidates -- offer the rebind option.
			TArray<FText> RenameTexts;
			for (const TPair<FName, FName>& Pair : RenameMap)
			{
				RenameTexts.Add(FText::Format(LOCTEXT("RenameMapping", "{0} -> {1}"),
					FText::FromName(Pair.Key), FText::FromName(Pair.Value)));
			}
			const FText RenameList = FText::Join(FText::FromString(TEXT("\r\n\t* ")), RenameTexts);

			const FText Title = LOCTEXT("StaleBindingRename_Title", "Parameter Renamed");
			const FText Message = FText::Format(
				LOCTEXT("StaleBindingRenameWarning",
					"The following parameter(s) have been renamed:\r\n\t{0}\r\n"
					"- Update affected action property bindings to the new name? (Yes)\r\n"
					"- Remove the stale bindings? (No)\r\n"
					"- Cancel the parameter rename? (Cancel)"),
				RenameList);

			const EAppReturnType::Type Result = FMessageDialog::Open(EAppMsgType::YesNoCancel, Message, Title);
			switch (Result)
			{
				case EAppReturnType::Yes:
				{
					OutResponse = EStaleBindingResponse::Rebind;
				}
				break;

				case EAppReturnType::No:
				{
					OutResponse = EStaleBindingResponse::RemoveBindings;
				}
				break;

				case EAppReturnType::Cancel:
				default:
				{
					OutResponse = EStaleBindingResponse::Revert;
				}
				break;
			}
		}
		else
		{
			// No rename candidates -- show the standard removal/revert dialog.
			TArray<FText> ParamTexts;
			Algo::Transform(StaleBindings, ParamTexts, [](const TPair<FName, TArray<FStalePropertyHandle>>& Pair) { return FText::FromName(Pair.Key); });
			const FText ParamList = FText::Join(FText::FromString(TEXT("\r\n\t* ")), ParamTexts);

			const FText Title = LOCTEXT("StaleBindingWarning_Title", "Binding Removal Required");
			const FText Message = FText::Format(
				LOCTEXT("StaleBindingWarning",
					"The following parameter(s) have property bindings that are no longer valid "
					"due to removal or type/name change:\r\n\t{0}\r\n\r\n"
					"Would you like to remove the affected bindings (Yes) or revert the parameter change (No)?"),
				ParamList);

			const EAppReturnType::Type Result = FMessageDialog::Open(EAppMsgType::YesNo, Message, Title);
			OutResponse = Result == EAppReturnType::No
				? EStaleBindingResponse::Revert
				: EStaleBindingResponse::RemoveBindings;
		}
	}
#endif // WITH_EDITOR
} // namespace UE::Subsonic::Core::BindingUtils

#undef LOCTEXT_NAMESPACE
