// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBindMap.h"
#include "NessRestoreOverridableInternal.h"
#include "NessSaveOverridableInternal.h"
#include "Serialization/ArchiveSerializedPropertyChain.h"
#include "UObject/OverriddenPropertySet.h"

class FArrayProperty;

namespace Ness::UE
{

class FOverridableArrayBindings
{
	// Cached bindings shared per element shape, released when the last bound property unbinds
	TMap<FBindId, TUniquePtr<FRefCountedCustomBinding>> Bindings;

public:
	~FOverridableArrayBindings();

	FBindId	Bind(FArrayProperty* Property, FMemberBinding InnerBinding);
	void	Unbind(FBindId Id, FArrayProperty*);
};

////////////////////////////////////////////////////////////////////////////////////////////////

class FOverridableMapBindings
{
	TMap<FBindId, FRefCountedMapBinding> Bindings;

public:
	~FOverridableMapBindings();

	FBindId Bind(FMapProperty* Property, FBindId PairId, FMapMemberBindings Members);

	// Returns the pair id the dropped binding referenced so the caller can release it
	FBindId Unbind(FMapProperty* Property, FBindId CustomId);
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Todo: Temporary utilities that allow us to access overridable serialization state with just a pointer
// to property data. These should be replaced by keeping track of the current override node.

inline void FindPropertyWithData(UObject* Owner, const void* PropertyData,
								 const TFunctionRef<void(const FPropertyVisitorContext& /*Context*/)> PropertyMatchFunc)
{
	TSet<const FProperty*> VisitedProperties;

	Owner->GetClass()->Visit(Owner, [&VisitedProperties, PropertyData, &PropertyMatchFunc](const FPropertyVisitorContext& Context)->EPropertyVisitorControlFlow
	{
		const FPropertyVisitorPath& PropertyPath = Context.Path;
		const FPropertyVisitorData& Data = Context.Data;

		const FProperty* Property = PropertyPath.Top().Property;

		if (!Property || VisitedProperties.Contains(Property))
		{
			return EPropertyVisitorControlFlow::StepOver;
		}

		if (Data.PropertyData == PropertyData)
		{
			// We don't stop the visit here because we want to find the innermost matching property.
			PropertyMatchFunc(Context);
		}

		VisitedProperties.Emplace(Property);

		// Don't step into references to other objects to avoid cycles.
		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			return EPropertyVisitorControlFlow::StepOver;
		}
		else
		{
			return EPropertyVisitorControlFlow::StepInto;
		}
	});
}

inline const FOverriddenPropertyNode* GetOverriddenNode(const FOverriddenPropertySet& Overrides, const void* PropertyData)
{
	const FOverriddenPropertyNode* CurrentNode = nullptr;

	FindPropertyWithData(Overrides.GetOwner(), PropertyData, [&CurrentNode, &Overrides](const FPropertyVisitorContext& Context)
	{
		const FPropertyVisitorPath& PropertyPath = Context.Path;

		FArchiveSerializedPropertyChain PropertyChain = PropertyPath.ToSerializedPropertyChain();

		if (const FOverriddenPropertyNode* Node = Overrides.GetOverriddenPropertyNode(&PropertyChain))
		{
			CurrentNode = Node;
		}
	});

	return CurrentNode;
}

inline FOverriddenPropertyNode* RestoreOverriddenOperation(FOverriddenPropertySet& Overrides, EOverriddenPropertyOperation Operation, const void* PropertyData, FPropertyVisitorPath* PathPtr = nullptr)
{
	FPropertyVisitorPath FoundPath;

	FindPropertyWithData(Overrides.GetOwner(), PropertyData, [&FoundPath](const FPropertyVisitorContext& Context)
	{
		FoundPath = Context.Path;
	});

	FOverriddenPropertyNode* OverriddenNode = nullptr;

	if (FoundPath.Num() > 0)
	{
		FArchiveSerializedPropertyChain PropertyChain = FoundPath.ToSerializedPropertyChain();
		OverriddenNode = Overrides.RestoreOverriddenPropertyOperation(Operation, &PropertyChain, /*Property*/nullptr);

	}

	if (PathPtr)
	{
		*PathPtr = FoundPath;
	}

	return OverriddenNode;
}

////////////////////////////////////////////////////////////////////////////////////////////////

template<typename BindingType, typename ScriptType>
void SaveSetOverrides(const BindingType& Binding, FMemberBuilder& Dst, const ScriptType& Src, const ScriptType* Default, const FSaveContext& Ctx,
					  const FOverriddenPropertySet* Overrides)
{
	if (Overrides && Default)
	{
		TBitArray<> RemoveIds = MakeEmptySubset(Default->GetMaxIndex());
		TBitArray<> InsertIds = MakeEmptySubset(Src.GetMaxIndex());
		TBitArray<> ModifyIds = MakeEmptySubset(Src.GetMaxIndex());
		bool bIsFullyReplaced = false;

		Binding.SaveOverrides(Dst, Src, *Default, *Overrides, RemoveIds, InsertIds, ModifyIds, bIsFullyReplaced);

		// Keys and set elements are never delta-saved
		const FSaveContext NoDefaults = Ctx.WithoutDefaults();
		const FSaveContext& ItemCtx = BindingType::bIsSet ? NoDefaults : Ctx;

		if (bIsFullyReplaced)
		{
			SaveAllAs(GIds.Members.Assign, Dst, Src, Binding.Layout, Binding.GetItemRange(), ItemCtx);
		}
		else
		{
			SaveSomeAs(GIds.Members.Remove, Dst, *Default, Binding.Layout, RemoveIds, Binding.GetKeyRange(), NoDefaults);
			SaveSomeAs(GIds.Members.Insert, Dst, Src, Binding.Layout, InsertIds, Binding.GetItemRange(), ItemCtx);
			SaveSomeAs(GIds.Members.Modify, Dst, Src, Binding.Layout, ModifyIds, Binding.GetItemRange(), ItemCtx);
			checkf(!Dst.IsEmpty(), TEXT("SaveSetOverrides called, but found nothing to save"));
		}
	}
	else
	{
		// Overridable bindings share the delta save of the binding they derive from
		SaveSetDelta<typename BindingType::DeltaBinding>(Binding, Dst, Src, Default, Ctx);
	}
}

template<typename BindingType, typename ScriptType>
void AssignSetOverrides(const BindingType& Binding, ScriptType& Dst, FRangeLoadView Range, FOverriddenPropertySet* Overrides)
{
	Binding.DestroyAll(Dst);
	Dst.Empty(Dst.Max(), Binding.Layout);
	Binding.AssignEmpty(Dst, Range);
	Binding.RestoreOverrides(Dst, Range, Overrides, EOverriddenPropertyOperation::Replace);
}

template<typename BindingType, typename ScriptType>
void LoadDeltaOverrides(const BindingType& Binding, ScriptType& Dst, FOptionalMemberId Name, FRangeLoadView Range, FOverriddenPropertySet* Overrides)
{
	if (Name == GIds.Members.Insert)
	{
		InsertSetItems(Binding, Dst, Range);
		Binding.RestoreOverrides(Dst, Range, Overrides, EOverriddenPropertyOperation::Add);
	}
	else if (Name == GIds.Members.Remove)
	{
		Binding.RestoreOverrides(Dst, Range, Overrides, EOverriddenPropertyOperation::Remove);
		Binding.Remove(Dst, Range);
	}
	else
	{
		check(Name == GIds.Members.Modify);	
		Binding.RestoreOverrides(Dst, Range, Overrides, EOverriddenPropertyOperation::Modified);
	}
}

template<typename BindingType, typename ScriptType>
void LoadSetOverrides(const BindingType& Binding, ScriptType& Dst, FStructLoadView Src, FOverriddenPropertySet* Overrides)
{
	FMemberLoader Members(Src);
	check(Members.HasMore());
	if (Members.PeekNameUnchecked() == GIds.Members.Assign)
	{
		AssignSetOverrides(Binding, Dst, Members.GrabRange(), Overrides);
		check(!Members.HasMore());
	}
	else do
	{
		FMemberId Name = Members.PeekNameUnchecked();
		LoadDeltaOverrides(Binding, Dst, Name, Members.GrabRange(), Overrides);
	}
	while (Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FORCENOINLINE void FindMapOverrides(const FMapProperty* MapProperty, const FScriptMap& Map, const FScriptMap& Default, const FOverriddenPropertySet& Overrides,
					  TBitArray<>& RemoveIds, TBitArray<>& InsertIds, TBitArray<>& ModifyIds, bool& bIsFullyReplaced);

template <EPropertyKind KeyKind, EPropertyKind ValueKind>
struct TOverridableMapBinding : TMapPropertyCustomBinding<KeyKind, ValueKind>
{
	using Super = TMapPropertyCustomBinding<KeyKind, ValueKind>;
	using Super::Layout;
	using Super::InnerKey;
	using Super::InnerValue;
	using Super::KeyRange;
	using Super::PairRange;

	TUniquePtr<FMapProperty>	MapProperty;

	TOverridableMapBinding(FMapProperty* Map, FMapMemberBindings Members)
		: Super(Map, Members)
		, MapProperty(CastFieldChecked<FMapProperty>(DuplicateProperty(Map).Release()))
	{
	}

	FStructDeclarationPtr Declare(FDeclId Id) const
	{
		FMemberId Members[] = { GIds.Members.Assign, GIds.Members.Remove, GIds.Members.Insert, GIds.Members.Modify };
		FMemberSpec KeysSpec = KeyRange.SpecMember();
		FMemberSpec PairsSpec = PairRange.SpecMember();
		return Ness::Declare({ Id, NoId, 0, EMemberPresence::AllowSparse, Members, {PairsSpec, KeysSpec, PairsSpec, PairsSpec} });
	}

	inline void SaveOverrides(FMemberBuilder& Dst, const FScriptMap& Map, const FScriptMap& Default,
							  const FOverriddenPropertySet& Overrides,
							  TBitArray<>& RemoveIds, TBitArray<>& InsertIds, TBitArray<>& ModifyIds, bool& bIsFullyReplaced) const
	{
		FindMapOverrides(MapProperty.Get(), Map, Default, Overrides, RemoveIds, InsertIds, ModifyIds, bIsFullyReplaced);
	}

	inline void RestoreMapProperty(const FScriptMap& Map, const void* Key, EOverriddenPropertyOperation Operation, FOverriddenPropertySet& Overrides) const
	{
		// Note: when this function is called in a loop, we still need to fetch the MapNode 
		// on every iteration as the previous iteration might have reallocated the node.
		if (FOverriddenPropertyNode* MapNode = RestoreOverriddenOperation(Overrides, EOverriddenPropertyOperation::Modified, &Map))
		{
			FOverriddenPropertyNodeID KeyID = FOverriddenPropertyNodeID::FromMapKey(MapProperty->GetKeyProperty(), Key);
			Overrides.RestoreSubPropertyOperation(Operation, *MapNode, KeyID);
		}
	}

	// The "Remove" member is declared with KeysSpec, i.e. it's a range of bare
	// keys, not Key/Value pairs - unlike Assign/Insert/Modify, which use PairsSpec.
	inline void RestoreRemovedKeys(const FScriptMap& Map, FRangeLoadView Src, FOverriddenPropertySet& Overrides) const
	{
		using LeafType = EquivalentLeafType<KeyKind>;
		for (LeafType Item : CastAs<LeafType>(Src.AsLeaves()))
		{
			RestoreMapProperty(Map, &Item, EOverriddenPropertyOperation::Remove, Overrides);
		}
	}

	inline void RestoreRemovedKeys(const FScriptMap& Map, FRangeLoadView Src, FOverriddenPropertySet& Overrides) const requires (KeyKind == EPropertyKind::Range)
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(InnerKey.Size);
		void* Tmp = Buffer.GetData();
		InnerKey.InitItem(Tmp);
		for (FRangeLoadView Item : Src.AsRanges())
		{
			LoadRange(Tmp, Item, KeyRange.InnerBindings);
			RestoreMapProperty(Map, Tmp, EOverriddenPropertyOperation::Remove, Overrides);
		}
		InnerKey.DestroyItem(Tmp);
	}

	inline void RestoreRemovedKeys(const FScriptMap& Map, FRangeLoadView Src, FOverriddenPropertySet& Overrides) const requires (KeyKind == EPropertyKind::Struct)
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(InnerKey.Size);
		void* Tmp = Buffer.GetData();
		for (FStructLoadView Item : Src.AsStructs())
		{
			TScopedItem Scope(InnerKey, Tmp);
			LoadStruct(Tmp, Item);
			RestoreMapProperty(Map, Tmp, EOverriddenPropertyOperation::Remove, Overrides);
		}
	}

	inline void RestoreOverrides(const FScriptMap& Map, FRangeLoadView Src,
								 FOverriddenPropertySet* Overrides, EOverriddenPropertyOperation Operation) const
	{
		if (Overrides)
		{
			if (Operation == EOverriddenPropertyOperation::Replace)
			{
				RestoreOverriddenOperation(*Overrides, EOverriddenPropertyOperation::Replace, &Map);
			}
			else if (Operation == EOverriddenPropertyOperation::Remove)
			{
				if (!Src.IsEmpty())
				{
					RestoreRemovedKeys(Map, Src, *Overrides);
				}
			}
			else if (Operation == EOverriddenPropertyOperation::Add ||
					 Operation == EOverriddenPropertyOperation::Modified)
			{
				TArray<uint8, TInlineAllocator<64>> Buffer;
				Buffer.SetNumUninitialized(Layout.SetLayout.Size);
				void* Tmp = Buffer.GetData();

				TScopedItem ValueScope(InnerValue, static_cast<uint8*>(Tmp) + Layout.ValueOffset);

				if (!Src.IsEmpty())
				{
					FOptionalSchemaId InnerLoadIds[2];
					FStructRangeLoadView Structs = Src.AsStructs();
					Structs.GetSchema().GetInnerLoadIds(/* out */ MakeArrayView(InnerLoadIds));
					for (FStructLoadView Struct : Structs)
					{
						TScopedItem KeyScope(InnerKey, Tmp);
						LoadStruct(Tmp, Struct);
						RestoreMapProperty(Map, Tmp, Operation, *Overrides);
					}
				}
			}
			else
			{
				checkf(false, TEXT("Unsupported override operation for maps"));
			}
		}
	}

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		SaveSetOverrides(*this, Dst, *static_cast<const FScriptMap*>(Src), static_cast<const FScriptMap*>(Base.Get()), Ctx, GetSaveOverrides());
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		LoadSetOverrides(*this, *static_cast<FScriptMap*>(Dst), Src, GetRestoreOverrides());
	}
};

} // namespace Ness::UE
