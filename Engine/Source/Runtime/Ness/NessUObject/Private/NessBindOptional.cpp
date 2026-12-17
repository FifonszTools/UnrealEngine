// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindOptional.h"
#include "NessBindContainerHelper.h"
#include "NessPropertyBindingFactories.h" // GUE.Factories->PersistentRanges
#include "NessStringUtil.h"
#include "NessUObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

static constexpr std::string_view TrivialOptionalName = "UETrivialOptional";
template<uint32 ItemSize>
TTrivialOptionalBinding<ItemSize>::TTrivialOptionalBinding()
: IItemRangeBinding(GIds.Indexer.IndexRangeBindName(ToAnsiView(Concat<TrivialOptionalName, HexString<ItemSize>>)))
{}

// FOptionalBindings (NessBindOptional.h) constructs these as members, from other translation
// units, so their out-of-line constructor must be explicitly instantiated here where it's defined.
template struct TTrivialOptionalBinding<1>;
template struct TTrivialOptionalBinding<2>;
template struct TTrivialOptionalBinding<4>;
template struct TTrivialOptionalBinding<8>;
template struct TTrivialOptionalBinding<12>;
template struct TTrivialOptionalBinding<16>;
template struct TTrivialOptionalBinding<24>;
template struct TTrivialOptionalBinding<32>;

struct FTrivialOptionalBinding : FRefCountedItemRangeBinding
{
	const uint32 ItemSize;
	explicit FTrivialOptionalBinding(uint32 Size) : FRefCountedItemRangeBinding(GIds.Ranges.TrivialOptional), ItemSize(Size) {}

	uint32		GetItemSize() const						{ return ItemSize; }
	const void*	GetItem(const void* Range) const		{ return GetBoolOptionalItem(Range, ItemSize); }
	void		ResetItem(void* Range) const			{ SetBoolOptional(Range, ItemSize, false); }
	void*		RecreateItem(void* Range, bool&) const	{ return RecreateBoolOptionalItem(Range, ItemSize); }
};

struct FOptionalBindingBase : FRefCountedItemRangeBinding
{
	const TUniquePtr<FProperty>		Inner;
	const uint32					ItemSize;
	const bool						bConstructor;
	const bool						bDestructor;

	explicit FOptionalBindingBase(const FProperty* In, FConcreteTypenameId BindName)
	: FRefCountedItemRangeBinding(BindName)
	, Inner(DuplicateProperty(In))
	, ItemSize(In->GetElementSize())
	, bConstructor(HasConstructor(In))
	, bDestructor(HasDestructor(In))
	{}

	uint32 GetItemSize() const { return ItemSize; }

	void InitItem(void* Value) const
	{
		if (bConstructor)
		{
			ConstructValue(Inner.Get(), Value);
		}
		else
		{
			FMemory::Memzero(Value, ItemSize);
		}
	}
};

// Optional of a value with its own unset state, e.g. a non-nullable object pointer that uses null
struct FIntrusiveOptionalBinding : FOptionalBindingBase
{
	explicit FIntrusiveOptionalBinding(const FProperty* In)
	: FOptionalBindingBase(In, GIds.Ranges.IntrusiveOptional)
	{}

	const void*	GetItem(const void* Range) const
	{
		return Inner->IsIntrusiveOptionalValueSet(Range) ? Range : nullptr;
	}

	void ResetItem(void* Range) const
	{
		Inner->ClearIntrusiveOptionalValue(Range);
	}

	void* RecreateItem(void* Range, bool&) const
	{
		if (bDestructor)
		{
			DestroyValue(Inner.Get(), Range);
		}
		InitItem(Range);
		return Range;
	}
};

struct FNonIntrusiveOptionalBinding : FOptionalBindingBase
{
	explicit FNonIntrusiveOptionalBinding(const FProperty* In)
	: FOptionalBindingBase(In, GIds.Ranges.NonIntrusiveOptional)
	{}

	const void*	GetItem(const void* Range) const
	{
		return GetBoolOptionalItem(Range, ItemSize);
	}

	void		ResetItem(void* Range) const
	{
		if (bDestructor && GetBoolOptionalItem(Range, ItemSize))
		{
			DestroyValue(Inner.Get(), Range);
		}
		SetBoolOptional(Range, ItemSize, false);
	}

	void*		RecreateItem(void* Range, bool&) const
	{
		ResetItem(Range);
		InitItem(Range);
		SetBoolOptional(Range, ItemSize, true);
		return Range;
	}
};

FOptionalBindings::~FOptionalBindings() = default;

IItemRangeBinding* FOptionalBindings::BindNew(FProperty* Inner, bool& bOutAllocated)
{
	bOutAllocated = true;
	if (Inner->HasIntrusiveUnsetOptionalState())
	{
		return new TUniRangeBinding<FIntrusiveOptionalBinding>(Inner);
	}
	if (HasConstructor(Inner) || HasDestructor(Inner))
	{
		return new TUniRangeBinding<FNonIntrusiveOptionalBinding>(Inner);
	}

	bOutAllocated = false;
	switch (Inner->GetElementSize())
	{
		case 1:		return &Trivial1;
		case 2:		return &Trivial2;
		case 4:		return &Trivial4;
		case 8:		return &Trivial8;
		case 12:	return &Trivial12;
		case 16:	return &Trivial16;
		case 24:	return &Trivial24;
		case 32:	return &Trivial32;
		default:
			bOutAllocated = true;
			return new TUniRangeBinding<FTrivialOptionalBinding>(Inner->GetElementSize());
	}
}

FOptionalBindings::FBindingMap& FOptionalBindings::GetBindings(const FProperty* Inner)
{
	return Inner->HasIntrusiveUnsetOptionalState() ? IntrusiveBindings : Bindings;
}

FRangeBinding FOptionalBindings::Bind(FProperty* Inner, FMemberBinding Key)
{
	check(Key.Offset == 0);

	FBindingMap& Cache = GetBindings(Inner);
	if (TUniquePtr<FRefCountedItemRangeBinding>* Cached = Cache.Find(FParameterBinding(Key)))
	{
		++(*Cached)->RefCount;
		return FRangeBinding(**Cached, ESizeType::Uni);
	}

	bool bAllocated = true;
	IItemRangeBinding* Out = BindNew(Inner, /* out */ bAllocated);
	if (Key.RangeBindings.Num())
	{
		Key.RangeBindings = GUE.Factories->PersistentRanges.Clone(Key.RangeBindings);
	}
	// if allocated track it in the bindings list
	if (bAllocated)
	{
		Cache.Emplace(Key, TUniquePtr<FRefCountedItemRangeBinding>(static_cast<FRefCountedItemRangeBinding*>(Out)));
	}
	return FRangeBinding(*Out, ESizeType::Uni);
}

void FOptionalBindings::Unbind(FRangeMemberBinding Member, FProperty* Inner)
{
	// Reconstruct the cache key from the member's inner shape,
	// HashSkipOffset only reads the innermost type/id and the inner range bindings
	FMemberBinding Key(0);
	Key.InnermostType = Member.InnerTypes[Member.NumRanges - 1];
	Key.InnermostId = Member.InnermostId;
	Key.RangeBindings = MakeArrayView(Member.RangeBindings + 1, Member.NumRanges - 1);

	FBindingMap& Cache = GetBindings(Inner);
	TUniquePtr<FRefCountedItemRangeBinding>* Cached = Cache.Find(FParameterBinding(Key));
	if (Cached && --(*Cached)->RefCount == 0)
	{
		GUE.Factories->ExpiredBindings.Push(MoveTemp(*Cached));
		Cache.Remove(FParameterBinding(Key));
	}
}

} // namespace Ness::UE
