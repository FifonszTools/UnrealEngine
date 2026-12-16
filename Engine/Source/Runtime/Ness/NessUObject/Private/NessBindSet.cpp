// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindSet.h"
#include "NessBindContainerHelper.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

template<EPropertyKind ElemKind>
struct TSetPropertyBinding : IItemRangeBinding, FRefCountedCustomBinding
{
	using SetType = FScriptSet;
	using LeafType = EquivalentLeafType<ElemKind>;
	static constexpr bool bLeaves = !std::is_void_v<LeafType>;
	static constexpr bool bIsSet = true;

	const FScriptSetLayout							Layout;
	const TInnerProperty<ElemKind>					Inner;
	const TPropertyRangeSerializer<ElemKind>		Range;

	const TPropertyRangeSerializer<ElemKind>& GetKeyRange() const { return Range; }
	const TPropertyRangeSerializer<ElemKind>& GetItemRange() const { return Range; }

	TSetPropertyBinding(FSetProperty* In, FMemberBinding Elem)
	: IItemRangeBinding(GIds.Ranges.Set)
	, Layout(In->SetLayout)
	, Inner(In->ElementProp)
	, Range(Elem)
	{
		check(Layout.Size == GetStride());
		check(Inner.bHashable);
	}

	inline FStructDeclarationPtr DeclareCustom(FDeclId Id) const
	{
		FMemberId Members[] = { GIds.Members.Assign, GIds.Members.Remove, GIds.Members.Insert };
		FMemberSpec RangeSpec = Range.SpecMember();
		return Declare({Id, NoId, 0, EMemberPresence::AllowSparse, Members, {RangeSpec, RangeSpec, RangeSpec}});
	}

#if UE_USE_COMPACT_SET_AS_DEFAULT
	inline SIZE_T GetStride() const requires (bLeaves)	{ return sizeof(LeafType); }
#else
	inline SIZE_T GetStride() const requires (bLeaves)	{ return sizeof(TSparseSetElement<LeafType>); }
#endif
	inline SIZE_T GetStride() const						{ return Layout.Size; }

	inline int32 FindIndex(const FScriptSet& Set, const void* Elem) const
	{
		return Set.FindIndex(Elem, Layout, MakeHashFn(Inner), MakeIdenticalFn(Inner));
	}

#if UE_USE_COMPACT_SET_AS_DEFAULT
	inline void RemoveElem(FScriptSet& Set, const void* Elem) const
	{
		if (int32 Idx = FindIndex(Set, Elem); Idx != INDEX_NONE)
		{
			Set.RemoveAt(Idx, Layout, MakeHashFn(Inner), [this](void* Data)
				{
					Inner.DestroyItem(Data);
				});
		}
	}
#else
	inline void DestroyElem(FScriptSet& Set, int32 Idx) const
	{
		Inner.DestroyItem(Set.GetData(Idx, Layout));
	}

	inline void RemoveElem(FScriptSet& Set, const void* Elem) const
	{
		if (int32 Idx = FindIndex(Set, Elem); Idx != INDEX_NONE)
		{
			DestroyElem(Set, Idx);
			Set.RemoveAt(Idx, Layout);
		}
	}
#endif

	inline bool HasItem(const FScriptSet& Set, const void* Elem) const
	{
		return FindIndex(Set, Elem) != INDEX_NONE;
	}

	inline bool HasKey(const FScriptSet& Set, const void* Elem) const
	{
		return HasItem(Set, Elem);
	}

	inline void DestroyAll(FScriptSet& Set) const requires (bLeaves) {}
	inline void DestroyAll(FScriptSet& Set) const
	{
		uint8* It = static_cast<uint8*>(Set.GetData(0, Layout));
		SIZE_T Stride = GetStride();
		if (IsCompact(Set))
		{
			DestroyStridedItems(Inner, It, Set.NumUnchecked(), Stride);
		}
		else
		{
			for (int32 Idx = 0, Max = Set.GetMaxIndex(); Idx < Max; ++Idx)
			{
				if (Set.IsValidIndex(Idx))
				{
					DestroyValue(Inner.Property.Get(), It);
				}
				It += Stride;
			}
		}
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
#if UE_USE_COMPACT_SET_AS_DEFAULT
		const FScriptSet& Set = Ctx.Request.GetRange<FScriptSet>();
		Ctx.Items.SetAll(Set.GetData(0, Layout), Set.Num(), Layout.Size);
#else
		ReadSparseItems(/* out */ Ctx.Items, Ctx.Request.GetRange<FScriptSparseArray>(), Layout.SparseArrayLayout);
#endif
	}

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		FScriptSet& Set = Ctx.Request.GetRange<FScriptSet>();
		int32 NewNum = static_cast<int32>(Ctx.Request.NumTotal());

		if (Ctx.Request.IsFirstCall())
		{
			DestroyAll(Set);
			Set.Empty(NewNum, Layout);
			if (NewNum)
			{
				uint8* Items = SetNumUninitialized(Set, Layout, NewNum);
				InitStridedItems(Inner, Items, NewNum, GetStride());
				Ctx.Items.Set(Items, Ctx.Request.NumTotal(), static_cast<uint32>(GetStride()));
				Ctx.Items.RequestFinalCall();
			}
		}
		else
		{
			check(Ctx.Request.IsFinalCall());
			Set.Rehash(Layout, MakeHashFn(Inner));
		}
	}

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		SaveSetDelta(*this, Dst, *static_cast<const FScriptSet*>(Src), static_cast<const FScriptSet*>(Base.Get()), Ctx);
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		LoadSetDelta(*this, *static_cast<FScriptSet*>(Dst), Src);
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return DiffSet(*this, *static_cast<const FScriptSet*>(A), *static_cast<const FScriptSet*>(B));
	}

	// Load into empty set
	inline void AssignEmpty(FScriptSet& Dst, FRangeLoadView Src) const
	{
		SIZE_T Stride = GetStride();
		uint8* It = SetNumUninitialized(Dst, Layout, Src.Num());
		InitStridedItems(Inner, It, Src.Num(), Stride);

		if constexpr (bLeaves)
		{
			for (LeafType Item : CastAs<LeafType>(Src.AsLeaves()))
			{
				*reinterpret_cast<LeafType*>(It) = Item;
				It += Stride;
			}
		}
		else if constexpr (ElemKind == EPropertyKind::Range)
		{
			TConstArrayView<FRangeBinding> InnerBindings = Range.InnerBindings;
			for (FRangeLoadView Item : Src.AsRanges())
			{
				LoadRange(It, Item, InnerBindings);
				It += Stride;
			}
		}
		else
		{
			for (FStructLoadView Item : Src.AsStructs())
			{
				LoadStruct(It, Item);
				It += Stride;
			}
		}

		Dst.Rehash(Layout, MakeHashFn(Inner));
	}

	// Load leaves into non-empty set
	inline void InsertNonEmpty(FScriptSet& Dst, FRangeLoadView Src) const requires(bLeaves)
	{
		auto HashFn = MakeHashFn(Inner);
		auto IdenticalFn = MakeIdenticalFn(Inner);
		for (LeafType Item : CastAs<LeafType>(Src.AsLeaves()))
		{
			Dst.FindOrAdd(&Item, Layout, HashFn, IdenticalFn, [&Item](void* Elem)
			{
				*static_cast<LeafType*>(Elem) = Item;
			});
		}
	}

	// Load structs or ranges into non-empty set
	inline void InsertNonEmpty(FScriptSet& Dst, FRangeLoadView Src) const
	{
		// Written to avoid FProperty::CopyCompleteValue_InContainer dependency
		// Items are loaded into a temporary and relocated into the set unless a duplicate existed
		TArray<uint8, TInlineAllocator<64>> TmpData;
		TmpData.SetNumUninitialized(Inner.Size);
		void* Tmp = TmpData.GetData();

		auto HashFn = MakeHashFn(Inner);
		auto IdenticalFn = MakeIdenticalFn(Inner);

		if constexpr (ElemKind == EPropertyKind::Range)
		{
			TConstArrayView<FRangeBinding> InnerBindings = Range.InnerBindings;
			for (FRangeLoadView Item : Src.AsRanges())
			{
				TScopedItem Scope(Inner, Tmp);
				LoadRange(Tmp, Item, InnerBindings);
				Dst.FindOrAdd(Tmp, Layout, HashFn, IdenticalFn, [&Scope](void* Elem) { Scope.Relocate(Elem); });
			}
		}
		else
		{
			for (FStructLoadView Item : Src.AsStructs())
			{
				TScopedItem Scope(Inner, Tmp);
				LoadStruct(Tmp, Item);
				Dst.FindOrAdd(Tmp, Layout, HashFn, IdenticalFn, [&Scope](void* Elem) { Scope.Relocate(Elem); });
			}
		}
	}

	inline void Remove(FScriptSet& Dst, FRangeLoadView Src) const requires(bLeaves)
	{
		for (LeafType Item : CastAs<LeafType>(Src.AsLeaves()))
		{
			RemoveElem(Dst, &Item);
		}
	}

	inline void Remove(FScriptSet& Dst, FRangeLoadView Src) const
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(Inner.Size);
		void* Tmp = Buffer.GetData();

		if constexpr (ElemKind == EPropertyKind::Range)
		{
			TScopedItem Scope(Inner, Tmp);
			TConstArrayView<FRangeBinding> Inners = Range.InnerBindings;
			for (FRangeLoadView Item : Src.AsRanges())
			{
				LoadRange(Tmp, Item, Inners);
				RemoveElem(Dst, Tmp);
			}
		}
		else
		{
			for (FStructLoadView Item : Src.AsStructs())
			{
				TScopedItem Scope(Inner, Tmp);
				LoadStruct(Tmp, Item);
				RemoveElem(Dst, Tmp);
			}
		}
	}

	inline void DestroyRemoved(FScriptSet& Dst, int32 Idx) const
	{
		checkSlow(Idx < Dst.GetMaxIndex());
		checkSlow(!Dst.IsValidIndex(Idx));
		void* Elem = Dst.GetData(Idx, Layout);
		Inner.DestroyItem(Elem);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

FSetBindings::~FSetBindings() = default;

template<EPropertyKind ItemKind>
FRefCountedCustomBinding* FSetBindings::BindNew(FSetProperty* Property, FMemberBinding Elem, FSplitStructId Both)
{
	TSetPropertyBinding<ItemKind>* New = new TSetPropertyBinding<ItemKind>(Property, Elem);
	GUE.Customs.BindStruct(Both.BindId, *New, New->DeclareCustom(Both.DeclId), {});
	GUE.Defaults.BindZeroes(Both.BindId, Property->GetElementSize(), Property->GetMinAlignment());
	return New;
}

FRefCountedCustomBinding* FSetBindings::DeltaBindNew(FSetProperty* Property, FMemberBinding Elem, FSplitStructId Both)
{
	switch (GetPropertyKind(Elem))
	{
	case EPropertyKind::Range:		return BindNew<EPropertyKind::Range >(Property, Elem, Both);
	case EPropertyKind::Struct:		return BindNew<EPropertyKind::Struct>(Property, Elem, Both);
	case EPropertyKind::Bool:		return BindNew<EPropertyKind::Bool	>(Property, Elem, Both);
	case EPropertyKind::U8:			return BindNew<EPropertyKind::U8	>(Property, Elem, Both);
	case EPropertyKind::U16:		return BindNew<EPropertyKind::U16	>(Property, Elem, Both);
	case EPropertyKind::U32:		return BindNew<EPropertyKind::U32	>(Property, Elem, Both);
	case EPropertyKind::U64:		return BindNew<EPropertyKind::U64	>(Property, Elem, Both);
	case EPropertyKind::F32:		return BindNew<EPropertyKind::F32	>(Property, Elem, Both);
	case EPropertyKind::F64:		return BindNew<EPropertyKind::F64	>(Property, Elem, Both);
	default:						check(false); return nullptr;
	}
}

FBindId FSetBindings::Bind(FSetProperty* Property, FMemberBinding Elem)
{
	check(Elem.Offset == 0);

	// Index custom delta binding struct name
	FSplitType Param = Elem.IndexParameterName(GIds.Indexer);
	FBindId BindId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.Set, { Param.BindType }));

	if (TUniquePtr<FRefCountedCustomBinding>* Cached = Bindings.Find(BindId))
	{
		++(*Cached)->RefCount;
		return BindId;
	}

	FDeclId DeclId = Param.IsLowered()
		? FDeclId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.Set, { Param.DeclType }))
		: LowerCast(BindId);

	Bindings.Emplace(BindId, TUniquePtr<FRefCountedCustomBinding>(DeltaBindNew(Property, Elem, {BindId, DeclId})));
	return BindId;
}

void FSetBindings::Unbind(FBindId Id, FSetProperty*)
{
	// Element bindings need no recursive unbinding: set properties can't nest
	// containers, and leaf/struct/string element bindings own no factory instances
	TUniquePtr<FRefCountedCustomBinding>& Cached = Bindings.FindChecked(Id);
	if (--Cached->RefCount == 0)
	{
		GUE.Customs.DropStruct(Id);
		GUE.Defaults.Drop(Id);
		GUE.Factories->ExpiredBindings.Push(MoveTemp(Cached));
		Bindings.Remove(Id);
	}
}

} // namespace Ness::UE
