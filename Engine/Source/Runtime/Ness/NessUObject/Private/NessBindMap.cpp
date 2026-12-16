// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindMap.h"
#include "NessBindOverridableContainer.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace Ness::UE
{

FMapBindings::~FMapBindings() = default;

namespace
{

template<EPropertyKind KeyKind, EPropertyKind ValueKind>
FRefCountedCustomBinding* New3(FMapProperty* Property, FMapMemberBindings Members, const FSplitStructId& BothMap, TConstArrayView<FInnerStruct> Inners)
{
	if (Property->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic))
	{
		TOverridableMapBinding<KeyKind, ValueKind>* Binding = new TOverridableMapBinding<KeyKind, ValueKind>(Property, Members);
		GUE.Customs.BindStruct(BothMap.BindId, *Binding, Binding->Declare(BothMap.DeclId), Inners);
		return Binding;
	}

	TMapPropertyCustomBinding<KeyKind, ValueKind>* Binding = new TMapPropertyCustomBinding<KeyKind, ValueKind>(Property, Members);
	GUE.Customs.BindStruct(BothMap.BindId, *Binding, Binding->Declare(BothMap.DeclId), Inners);
	GUE.Defaults.BindZeroes(BothMap.BindId, Property->GetElementSize(), Property->GetMinAlignment());
	return Binding;
}

template<EPropertyKind KeyKind>
FRefCountedCustomBinding* New2(FMapProperty* Property, FMapMemberBindings Members, const FSplitStructId& BothMap, TConstArrayView<FInnerStruct> Inners)
{
	switch (GetPropertyKind(Members.Value))
	{
	case EPropertyKind::Range:		return New3<KeyKind, EPropertyKind::Range>(Property, Members, BothMap, Inners);
	case EPropertyKind::Struct:		return New3<KeyKind, EPropertyKind::Struct>(Property, Members, BothMap, Inners);
	case EPropertyKind::Bool:		return New3<KeyKind, EPropertyKind::Bool>(Property, Members, BothMap, Inners);
	case EPropertyKind::U8:			return New3<KeyKind, EPropertyKind::U8>(Property, Members, BothMap, Inners);
	case EPropertyKind::U16:		return New3<KeyKind, EPropertyKind::U16>(Property, Members, BothMap, Inners);
	case EPropertyKind::U32:		return New3<KeyKind, EPropertyKind::U32>(Property, Members, BothMap, Inners);
	case EPropertyKind::U64:		return New3<KeyKind, EPropertyKind::U64>(Property, Members, BothMap, Inners);
	case EPropertyKind::F32:		return New3<KeyKind, EPropertyKind::F32>(Property, Members, BothMap, Inners);
	case EPropertyKind::F64:		return New3<KeyKind, EPropertyKind::F64>(Property, Members, BothMap, Inners);
	default:						check(false); return nullptr;
	}
}

} // anonymous namespace

FRefCountedCustomBinding* MakeMapBinding(FMapProperty* Property, FMapMemberBindings Members, const FSplitStructId& BothMap, TConstArrayView<FInnerStruct> Inners)
{
	switch (GetPropertyKind(Members.Key))
	{
	case EPropertyKind::Range:		return New2<EPropertyKind::Range>(Property, Members, BothMap, Inners);
	case EPropertyKind::Struct:		return New2<EPropertyKind::Struct>(Property, Members, BothMap, Inners);
	case EPropertyKind::Bool:		return New2<EPropertyKind::Bool>(Property, Members, BothMap, Inners);
	case EPropertyKind::U8:			return New2<EPropertyKind::U8>(Property, Members, BothMap, Inners);
	case EPropertyKind::U16:		return New2<EPropertyKind::U16>(Property, Members, BothMap, Inners);
	case EPropertyKind::U32:		return New2<EPropertyKind::U32>(Property, Members, BothMap, Inners);
	case EPropertyKind::U64:		return New2<EPropertyKind::U64>(Property, Members, BothMap, Inners);
	case EPropertyKind::F32:		return New2<EPropertyKind::F32>(Property, Members, BothMap, Inners);
	case EPropertyKind::F64:		return New2<EPropertyKind::F64>(Property, Members, BothMap, Inners);
	default:						check(false); return nullptr;
	}
}

FPredeclaration PredeclarePair(const FMapMemberBindings& Bindings)
{
	const FBindId PairId = Bindings.Pair.InnermostId.Get().AsStructBindId();
	const FMemberId Names[2] = { GIds.Members.Key, GIds.Members.Value };
	const FMemberSpec Specs[2] = { ToSpec(Bindings.Key), ToSpec(Bindings.Value) };
	// FPairBindings::Bind() has bound the pair that Bindings.Pair ids
	return FPredeclaration(GUE.Predeclarations, {GUE.Schemas.GetStruct(PairId).DeclId, NoId, 0, EMemberPresence::RequireAll, Names, Specs});
}

FBindId UnbindMapCustom(TMap<FBindId, FRefCountedMapBinding>& Cache, FBindId CustomId)
{
	FRefCountedMapBinding& Cached = Cache.FindChecked(CustomId);
	FBindId PairId = Cached.PairId;
	if (--Cached.Binding->RefCount == 0)
	{
		GUE.Customs.DropStruct(CustomId);
		if (Cached.bBoundDefault)
		{
			GUE.Defaults.Drop(CustomId);
		}
		GUE.Factories->ExpiredBindings.Push(MoveTemp(Cached.Binding));
		Cache.Remove(CustomId);
	}
	return PairId;
}

FBindId BindMapCustom(TMap<FBindId, FRefCountedMapBinding>& Cache, FMapProperty* Property, FBindId PairId, FMapMemberBindings Members, bool bOverridable)
{
	// MakeMapBinding picks the binding type and whether defaults are bound from the property flag
	check(bOverridable == Property->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic));
	const FConcreteTypenameId MapTypename = bOverridable ? GIds.Templates.OverridableMap : GIds.Templates.Map;

	// Index custom delta binding struct name
	FSplitStructId BothMap;
	TArray<FInnerStruct, TInlineAllocator<4>> Inners;
	if (Members.Key.RangeBindings.Num() + Members.Value.RangeBindings.Num() > 0)
	{
		FSplitType BothKey = Members.Key.IndexParameterName(GIds.Indexer);
		FSplitType BothValue = Members.Value.IndexParameterName(GIds.Indexer);
		checkf(BothKey.IsLowered() || BothValue.IsLowered(), TEXT("Key or Value is range-bound and should be type-erased / lowered"));
		FType BindParams[2] = {BothKey.BindType, BothValue.BindType};
		FType DeclParams[2] = {BothKey.DeclType, BothValue.DeclType};

		BothMap = IndexSplitParametricUEStruct(GIds.Scopes.CoreUObject, MapTypename, BindParams, DeclParams);

		Inners.Emplace(GIds.Members.Assign, PairId);
		if (BothKey.IsLowered())
		{
			Inners.Emplace(GIds.Members.Remove, GIds.Indexer.IndexBindId(BothKey.BindType));
		}
		Inners.Emplace(GIds.Members.Insert, PairId);
		if (bOverridable)
		{
			Inners.Emplace(GIds.Members.Modify, PairId);
		}
	}
	else
	{
		checkf(!Members.Key.IndexParameterName(GIds.Indexer).IsLowered(), TEXT("Only range-bound keys or values should be type-erased / lowered"));
		checkf(!Members.Value.IndexParameterName(GIds.Indexer).IsLowered(), TEXT("Only range-bound keys or values should be type-erased / lowered"));

		FParametricTypeId PairTypename = GIds.Indexer.Resolve(Members.Pair.InnermostId.Get().AsStruct()).Name.AsParametric();
		TConstArrayView<FType> PairParams = GIds.Indexer.Resolve(PairTypename).GetParameters();
		FType MapParams[2] = { PairParams[0], PairParams[1] }; // Local copy to avoid use-after-free
		BothMap = FDualStructId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, MapTypename, MapParams));
	}

	if (FRefCountedMapBinding* Cached = Cache.Find(BothMap.BindId))
	{
		++Cached->Binding->RefCount;
		return BothMap.BindId;
	}

	FRefCountedCustomBinding* Custom = MakeMapBinding(Property, Members, BothMap, Inners);
	Cache.Emplace(BothMap.BindId, FRefCountedMapBinding{TUniquePtr<FRefCountedCustomBinding>(Custom), PairId, /*bBoundDefault*/ !bOverridable});
	return BothMap.BindId;
}

FBindId FMapBindings::Bind(FMapProperty* Property, FBindId PairId, FMapMemberBindings Members)
{
	return BindMapCustom(Bindings, Property, PairId, Members, /*bOverridable*/ false);
}

FBindId FMapBindings::Unbind(FBindId CustomId)
{
	return UnbindMapCustom(Bindings, CustomId);
}

////////////////////////////////////////////////////////////////////////////////////////////////

FBindId FPairBindings::BindImpl(FMemberBinding Key, FMemberBinding Value)
{
	check(Key.Offset == 0 && Value.Offset > 0);

	// Index names, can be optimized by checking if KeyParam / BindParam IsLowered()
	// or better checking if either one of them is a range
	FSplitType KeyParam = Key.IndexParameterName(GIds.Indexer);
	FSplitType ValueParam = Value.IndexParameterName(GIds.Indexer);
	FBindId BindId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.Pair, { KeyParam.BindType, ValueParam.BindType }));

	if (FRefCountedPair* Cached = Bindings.Find(BindId))
	{
		++Cached->RefCount;
		return BindId;
	}

	FDeclId DeclId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.Pair, { KeyParam.DeclType, ValueParam.DeclType }));

	FMemberBinding KV[2] = { Key, Value };
	FMemberId Members[2] = { GIds.Members.Key, GIds.Members.Value };
	FMemberSpec Specs[2] = { ToSpec(Key), ToSpec(Value) };

	GUE.Schemas.BindStruct(BindId, KV, {DeclId, NoId, 0, EMemberPresence::RequireAll, Members, {Specs}});

	Bindings.Emplace(BindId, FRefCountedPair{1});
	return BindId;
}

void FPairBindings::Unbind(FBindId Id)
{
	FRefCountedPair& Cached = Bindings.FindChecked(Id);
	if (--Cached.RefCount == 0)
	{
		// Todo: leak: exact-match load plans point directly at the registry FSchemaBinding and
		// blueprint regeneration drops mid-load, so dropping the schema here corrupts live
		// batches. Leak it until load plans pin their schemas, evicting the cache entry
		// still makes rebinds re-index and revalidate the schema
		//GUE.Schemas.DropStruct(Id);
		Bindings.Remove(Id);
	}
}

} // namespace Ness::UE
