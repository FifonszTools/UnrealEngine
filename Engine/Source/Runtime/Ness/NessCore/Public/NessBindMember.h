// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBindCpp.h"
#include "NessBuild.h"
#include "NessDiffMember.h"
#include "NessLoadMember.h"
#include "NessSave.h"
#include "NessSpecifyMember.h"
#include "NessVisitMember.h"
#include "Concepts/SameAs.h"
#include "Misc/Optional.h"
#include "Templates/RefCounting.h"
#include "Templates/TypeCompatibleBytes.h"
#include "Templates/UnrealTypeTraits.h"
#include "Traits/ElementType.h"
#include "Traits/IsContiguousContainer.h"
#include <array>

#define UE_API NESSCORE_API
namespace Ness
{
template<class T, uint8 N>
class TOutItems;
template<class T, uint8 N = 1>
class TOutRange;


// Base of every memberwise member
struct FAnyMember {};

template<typename S>
struct TAnyMember : FAnyMember { using Spec_ = S; };

// Plain or retyped member without any custom code
template<typename T, typename Runtime>
struct TRegularMember : TAnyMember<GetMemberSpec<T, Runtime>> {};

// Pre-specified custom or synthetic member
template<typename T>
struct TSpecialMember : TAnyMember<TMemberSpec<T>> {};

template<typename InnermostT, ESizeType... Rs>
struct TSpecialMember<TMemberSpec<InnermostT, Rs...>> : TAnyMember<TMemberSpec<InnermostT, Rs...>> {};

// Super member, must be the first member
template<typename SuperT, typename Runtime>
struct TSuperMember : TAnyMember<TMemberSpec<SuperT>> {};

////////////////////////////////////////////////////////////////////////////////////////////////

// Default temporary load and save state for memberwise custom bindings
struct FNoState {};

// Passed to Serializer::Diff() of custom and synthetic members
template<class T>
struct TDiffScope
{
	const T&						A;
	const T&						B;
	FDiffContext&					Ctx;
};

// Passed to Serializer::Save() of custom and synthetic members and to FinishSave(). State is what PrepareSave() returned, if anything.
template<class T, class SaveState>
struct TSaveScope
{
	const T&						Src;
	const T*						Base;	// Baseline that Src is delta-saved from, if any
	const FSaveContext&				Ctx;
	UE_NO_UNIQUE_ADDRESS SaveState	State;
};

// Passed to Serializer::Load() of custom and synthetic members and to FinishLoad(). State is what PrepareLoad() returned, if anything.
template<class T, class LoadState>
struct TLoadScope
{
	T&								Dst;
	UE_NO_UNIQUE_ADDRESS LoadState	State;
};

////////////////////////////////////////////////////////////////////////////////////////////////
// Save parameters of custom and synthetic members

// Type-erased output of the member currently being saved, reused for all members of a struct
struct FOutMember
{
	const FSaveContext&		Ctx;
	FBuiltValue				Result = {};
	bool					bSaved = false;

	// For structs / ranges of structs
	FBindId					Id;				// Static inner id or runtime id of dynamic struct(s)
	FBaseline				Base{nullptr};	// Same member of the enclosing baseline, only set for custom struct members saved as their own type
	FMemberBuilder			Tmp;			// Reused to build all inner structs

	inline void				Assign(FBuiltValue InResult)
	{
		check(!bSaved);
		Result = InResult;
		bSaved = true;
	}

	inline FBuiltValue		Consume()
	{
		checkf(bSaved, TEXT("Member wasn't saved, Serializer::Save() must assign or save its out parameter"));
		bSaved = false;
		return Result;
	}
};

struct FOutMemberBase
{
	FOutMember& Ref;

	explicit FOutMemberBase(FOutMember& InRef) : Ref(InRef) {}

	[[nodiscard]] UE_API FBuiltStruct* SaveStructFull(const void* Struct) const;
	[[nodiscard]] UE_API FBuiltStruct* SaveStructDelta(const void* Struct, FBaseline Base) const;
	[[nodiscard]] inline FBuiltStruct* SaveStructDeltaOrFull(const void* Struct, FBaseline Base) const
	{
		return Base.Get() ? SaveStructDelta(Struct, Base) : SaveStructFull(Struct);
	}
};

// Saves a static struct member, or a dynamic struct member whose type is only known at runtime
template<class T>
class TOut : protected FOutMemberBase
{
public:
	static constexpr bool bDynamic = std::is_same_v<T, FDynamicStruct>;

	// Not inherited from FOutMemberBase since older clang then fails with a false -Walign-mismatch
	explicit TOut(FOutMember& InRef) : FOutMemberBase(InRef) {}

	// Save all members
	inline void SaveFull(const T& Struct) requires (!bDynamic)
	{
		Ref.Assign({.Struct = SaveStructFull(&Struct)});
	}

	// Save members that differ from Base, or all members if Base is null
	inline void SaveDelta(const T& Struct, const T* Base) requires (!bDynamic)
	{
		Ref.Assign({.Struct = SaveStructDeltaOrFull(&Struct, FBaseline(Base))});
	}

	// Save members that differ from the same member in FSaveScope::Base, or all members if there is none
	//
	// Only custom members saved as their own type have one
	inline void SaveDelta(const T& Struct) requires (!bDynamic)
	{
		Ref.Assign({.Struct = SaveStructDeltaOrFull(&Struct, Ref.Base)});
	}

	// @param Id	Runtime id of Struct
	inline void SaveFull(const void* Struct, FBindId Id) requires (bDynamic)
	{
		Ref.Id = Id;
		Ref.Assign({.Struct = SaveStructFull(Struct)});
	}

	// @param Base	Optional instance of the same runtime type as Struct
	// @param Id	Runtime id of Struct
	inline void SaveDelta(const void* Struct, const void* Base, FBindId Id) requires (bDynamic)
	{
		Ref.Id = Id;
		Ref.Assign({.Struct = SaveStructDeltaOrFull(Struct, FBaseline(Base))});
	}
};

// Saves an arithmetic or enum member, values of other types must be cast explicitly
template<LeafType T>
class TOut<T> : protected FOutMemberBase
{
public:
	// Not inherited from FOutMemberBase since older clang then fails with a false -Walign-mismatch
	explicit TOut(FOutMember& InRef) : FOutMemberBase(InRef) {}

	inline void operator=(::UE::CSameAs<T> auto Value)
	{
		Ref.Assign({.Leaf = ValueCast(Value)});
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FOutItems
{
	FOutMember&					Ref;
	uint8*						Data;
	uint64						NumItems;
};

// Struct items and what's needed to save them, resolved once per non-empty range
struct FOutStructItems : FOutItems
{
	const FStructDeclaration*	Declaration = nullptr;	// Null if empty
	FStructBinding				Binding;				// Null if empty
	const void*					Default = nullptr;		// Optional default that structs are delta-saved from
	bool						bFull = false;			// Whether all members are saved rather than a delta from Default

	[[nodiscard]] UE_API FBuiltStruct* SaveItem(const void* Struct) const;
};

template<class T, uint8 N>
using OutItemsBase = std::conditional_t<(N == 1 && !LeafType<T>), FOutStructItems, FOutItems>;

// Saves a struct range item, or a dynamic struct item via its address if its type is only known at runtime
//
// Whether it's saved in full or as a delta was chosen when the items were allocated, see TOutRange
template<class T>
class TOutStructItem
{
	const FOutStructItems&	Items;
	FBuiltStruct*&			Slot;

	friend TOutItems<T, 1>;
	TOutStructItem(const FOutStructItems& InItems, FBuiltStruct*& InSlot) : Items(InItems), Slot(InSlot) {}

public:
	// Only callable on the temporary that TOutItems::operator[] returns, a stored item could outlive its items
	inline void Save(const T& Struct) const && requires (!std::is_same_v<T, FDynamicStruct>)		{ Slot = Items.SaveItem(&Struct); }
	inline void Save(const void* Struct) const && requires (std::is_same_v<T, FDynamicStruct>)		{ Slot = Items.SaveItem(Struct); }
};

// Range items to be saved one by one, e.g. Items[Idx] = Leaf or Items[Idx].Save(Struct)
//
// Prefer TFiller, which assigns them in order and checks that all were assigned
template<class T, uint8 N>
class TOutItems : protected OutItemsBase<T, N>
{
public:
	using Base = OutItemsBase<T, N>;

	explicit TOutItems(Base Items) : Base(Items) {}

	uint64 Num() const { return this->NumItems; }

	[[nodiscard]] decltype(auto) operator[](uint64 Idx) const
	{
		check(Idx < this->NumItems);
		if constexpr (N > 1)
		{
			return TOutRange<T, N - 1>(this->Ref, reinterpret_cast<FBuiltRange**>(this->Data) + Idx);
		}
		else if constexpr (LeafType<T>)
		{
			return reinterpret_cast<T*>(this->Data)[Idx];
		}
		else
		{
			return TOutStructItem<T>(*this, reinterpret_cast<FBuiltStruct**>(this->Data)[Idx]);
		}
	}
};

// Fills TOutItems in order and checks all items were assigned
template<class T, uint8 N = 1>
class TFiller : protected TOutItems<T, N>
{
	using Super = TOutItems<T, N>;
	uint64 Pos = 0;

public:
	UE_NONCOPYABLE(TFiller);
	explicit TFiller(Super Items) : Super(Items) {}
	~TFiller() { check(Pos == Super::Num()); }

	template<class InT>
	TFiller& operator<<(InT&& Item) requires (N == 1 && LeafType<T> && ::UE::CSameAs<std::remove_cv_t<std::remove_reference_t<InT>>, T>)
	{
		Super::operator[](Pos++) = Forward<InT>(Item);
		return *this;
	}

	template<class InT>
	TFiller& operator<<(InT&& Item) requires (N == 1 && !LeafType<T> && requires (TOutStructItem<T> Out) { MoveTemp(Out).Save(Forward<InT>(Item)); })
	{
		Super::operator[](Pos++).Save(Forward<InT>(Item));
		return *this;
	}

	// Get next nested range, which must be saved
	TOutRange<T, N - 1> AddRange() requires (N > 1)
	{
		return Super::operator[](Pos++);
	}
};

struct FOutRangeBase : protected FOutMemberBase
{
	explicit FOutRangeBase(FOutMember& InRef, FBuiltRange** InSlot = nullptr) : FOutMemberBase(InRef), Slot(InSlot) {}

	// Nested range item to assign, null when saving the range member itself
	FBuiltRange** Slot;

	// Assign the range member or nested range item
	UE_API void AssignRange(FBuiltRange* Range) const;

	// Allocate and assign range, empty ranges are saved as null
	// @param bZero	Null item pointers so that unassigned struct / nested range items are null rather than garbage
	UE_API FOutItems NewItems(uint64 NumItems, SIZE_T ItemSize, bool bZero) const;

	// Allocate and assign range of Ref.Id structs and resolve how to save them unless it's empty
	//
	// @param bDelta	Whether structs are delta-saved from Default rather than saved in full
	// @param Default	Optional override of the context default of Ref.Id
	UE_API FOutStructItems NewStructItems(uint64 NumItems, bool bDelta, const void* Default = nullptr) const;
};

// Saves a range member of leaves, static structs, dynamic structs or N-1 nested ranges of those
//
// Either SaveAll() from some iterable or allocate New() items and fill them in manually.
//
// Struct items are either saved in full or as deltas, which is chosen when they're allocated:
//  * NewFull() / SaveAllFull() save all members of each item
//  * NewDelta() / SaveAllDelta() only save what differs from the context default of the item type, if it has one.
//    Serializer::Load() must then load each item into an instance that equals that default.
//
// A dynamic struct range is homogeneous and takes the runtime id shared by all its structs.
// Its items are assigned const void* by default, or const ItemT& if allocated with a static type.
template<class T, uint8 N>
class TOutRange : protected FOutRangeBase
{
public:
	static constexpr bool bDynamic = std::is_same_v<T, FDynamicStruct>;
	static constexpr bool bLeaves = N == 1 && LeafType<T>;
	static constexpr SIZE_T ItemSize = bLeaves ? sizeof(T) : sizeof(FBuiltValue); // FBuiltStruct* or FBuiltRange*

	using FOutRangeBase::FOutRangeBase;

	static constexpr bool bStructItems = N == 1 && !bLeaves;

	// Allocate leaves or nested ranges
	TOutItems<T, N> New(uint64 Num) requires (!bStructItems && !bDynamic)
	{
		return TOutItems<T, N>(NewItems(Num, ItemSize, /* zero */ !bLeaves));
	}

	// Allocate nested ranges of dynamic structs
	//
	// @param ItemT		Optional static type of all structs in the range, if known where it's allocated
	template<class ItemT = FDynamicStruct>
	TOutItems<ItemT, N> New(uint64 Num, FBindId Id) requires (!bStructItems && bDynamic)
	{
		static_assert(!LeafType<ItemT>);
		SetDynamicId(Id);
		return TOutItems<ItemT, N>(NewItems(Num, ItemSize, /* zero */ true));
	}

	TOutItems<T, N> NewFull(uint64 Num) requires (bStructItems && !bDynamic)
	{
		return TOutItems<T, N>(NewStructItems(Num, /* delta */ false));
	}

	TOutItems<T, N> NewDelta(uint64 Num) requires (bStructItems && !bDynamic)
	{
		return TOutItems<T, N>(NewStructItems(Num, /* delta */ true));
	}

	// @param Default	Used instead of the context default of T, must outlive the returned items
	TOutItems<T, N> NewDelta(uint64 Num, const T& Default) requires (bStructItems && !bDynamic)
	{
		return TOutItems<T, N>(NewStructItems(Num, /* delta */ true, &Default));
	}

	// @param ItemT		Optional static type of all structs in the range, if known where it's allocated
	template<class ItemT = FDynamicStruct>
	TOutItems<ItemT, N> NewFull(uint64 Num, FBindId Id) requires (bStructItems && bDynamic)
	{
		static_assert(!LeafType<ItemT>);
		SetDynamicId(Id);
		return TOutItems<ItemT, N>(NewStructItems(Num, /* delta */ false));
	}

	// @param ItemT		Optional static type of all structs in the range, if known where it's allocated
	template<class ItemT = FDynamicStruct>
	TOutItems<ItemT, N> NewDelta(uint64 Num, FBindId Id) requires (bStructItems && bDynamic)
	{
		static_assert(!LeafType<ItemT>);
		SetDynamicId(Id);
		return TOutItems<ItemT, N>(NewStructItems(Num, /* delta */ true));
	}

	// Save all leaves as is
	template<class InType>
	void SaveAll(const InType& Items) requires (bLeaves)
	{
		Fill(New(Items.Num()), Items, [](const auto& Item) -> const auto& { return Item; });
	}

	// Save a container via a leaf range binding of its type, e.g. an FString as char8_t
	template<class RangeType>
	void SaveVia(const ILeafRangeBinding& Binding, const RangeType& Range) requires (bLeaves)
	{
		AssignRange(SaveLeafRange(&Range, Binding, ReflectLeaf<T>, Ref.Ctx));
	}

	// Save all leaves or nested ranges using a projection
	//
	// Nested dynamic struct ranges must be allocated with New(Num, Id) instead
	//
	// @param Func	Item -> T when N == 1
	//				(TOutRange<T, N-1>, Item) -> void that saves the nested range when N > 1
	template<class InType, class Fn>
	void SaveAll(const InType& Items, Fn&& Func) requires (!bStructItems && !bDynamic)
	{
		Fill(New(Items.Num()), Items, Func);
	}

	// Save all structs as is, see NewFull() / NewDelta()
	template<class InType>
	void SaveAllFull(const InType& Items) requires (bStructItems && !bDynamic)
	{
		Fill(NewFull(Items.Num()), Items, [](const auto& Item) -> const auto& { return Item; });
	}
	template<class InType>
	void SaveAllDelta(const InType& Items) requires (bStructItems && !bDynamic)
	{
		Fill(NewDelta(Items.Num()), Items, [](const auto& Item) -> const auto& { return Item; });
	}

	// Save all structs using a projection, see NewFull() / NewDelta()
	//
	// @param Func	Item -> T or const T&
	template<class InType, class Fn>
	void SaveAllFull(const InType& Items, Fn&& Func) requires (bStructItems && !bDynamic)
	{
		Fill(NewFull(Items.Num()), Items, Func);
	}
	template<class InType, class Fn>
	void SaveAllDelta(const InType& Items, Fn&& Func) requires (bStructItems && !bDynamic)
	{
		Fill(NewDelta(Items.Num()), Items, Func);
	}

	// Save all dynamic structs using a projection, see NewFull() / NewDelta()
	//
	// @param Func	Item -> const void*
	template<class InType, class Fn>
	void SaveAllFull(const InType& Items, FBindId Id, Fn&& Func) requires (bStructItems && bDynamic)
	{
		Fill(NewFull(Items.Num(), Id), Items, Func);
	}
	template<class InType, class Fn>
	void SaveAllDelta(const InType& Items, FBindId Id, Fn&& Func) requires (bStructItems && bDynamic)
	{
		Fill(NewDelta(Items.Num(), Id), Items, Func);
	}

private:
	void SetDynamicId(FBindId Id)
	{
		checkf(Ref.Id == FBindId{} || Ref.Id == Id, TEXT("All dynamic structs saved by a member must share the same runtime id"));
		Ref.Id = Id;
	}

	template<class InType, class Fn>
	static void Fill(TOutItems<T, N> Out, const InType& Items, Fn&& Func)
	{
		TFiller<T, N> Filler(Out);
		for (auto&& Item : Items)
		{
			if constexpr (N > 1)
			{
				Func(Filler.AddRange(), Item);
			}
			else
			{
				Filler << Func(Item);
			}
		}
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////
// Load parameters of custom and synthetic members

// Loads a static struct member or a dynamic struct member, whose instances must be of the saved runtime type
template<class T>
class TIn
{
	FStructLoadView View;

public:
	static constexpr bool bDynamic = std::is_same_v<T, FDynamicStruct>;

	explicit TIn(FStructLoadView In) : View(In) {}

	// Load into an existing instance
	void Load(T& Dst) const requires (!bDynamic)	{ LoadStruct(&Dst, View); }
	void Load(void* Dst) const requires (bDynamic)	{ LoadStruct(Dst, View); }

	// Load into a default-constructed instance
	[[nodiscard]] T Load() const requires (!bDynamic && std::is_default_constructible_v<T>)
	{
		T Out{};
		LoadStruct(&Out, View);
		return Out;
	}

	// Construct instance in uninitialized memory, e.g. for types that lack a default constructor
	void ConstructAndLoad(void* Dst) const			{ ConstructAndLoadStruct(Dst, View); }
};

// Loads an arithmetic or enum member
template<LeafType T>
class TIn<T>
{
	FLeafView View;

public:
	explicit TIn(FLeafView In) : View(In) {}

	[[nodiscard]] T Load() const					{ return View.As<T>(); }
	operator T() const								{ return View.As<T>(); }
};

////////////////////////////////////////////////////////////////////////////////////////////////

// TInRange iterator for structs and ranges
template<class ItemT, class IteratorT>
class TInIterator
{
	IteratorT It;

public:
	explicit TInIterator(IteratorT In) : It(In) {}

	ItemT			operator*() const								{ return ItemT(*It); }
	TInIterator&	operator++()									{ ++It; return *this; }
	bool			operator!=(const TInIterator& Rhs) const		{ return It != Rhs.It; }
};

// Iterable struct or nested range items of a TInRange
template<class ItemT, class ViewT>
class TInItems
{
	ViewT View;

public:
	explicit TInItems(ViewT In) : View(In) {}

	auto begin() const		{ return TInIterator<ItemT, decltype(View.begin())>(View.begin()); }
	auto end() const		{ return TInIterator<ItemT, decltype(View.end())>(View.end()); }
};

// Loads a range member
template<class T, uint8 N = 1>
class TInRange
{
	FRangeLoadView View;

public:
	static constexpr bool bDynamic = std::is_same_v<T, FDynamicStruct>;
	static constexpr bool bLeaves = N == 1 && LeafType<T>;

	explicit TInRange(FRangeLoadView In) : View(In) {}

	uint64	Num() const		{ return View.Num(); }
	bool	IsEmpty() const	{ return View.IsEmpty(); }

	auto begin() const		{ return Items().begin(); }
	auto end() const		{ return Items().end(); }

	// Typed view of the nested ranges, leaves or structs
	auto Items() const
	{
		if constexpr (N > 1)
		{
			return TInItems<TInRange<T, N - 1>, FNestedRangeLoadView>(View.AsRanges());
		}
		else if constexpr (!LeafType<T>)
		{
			return TInItems<TIn<T>, FStructRangeLoadView>(View.AsStructs());
		}
		else
		{
			return View.AsLeaves().template As<T>();
		}
	}

	// Load into a container via a leaf range binding of its type, e.g. an FString from char8_t
	template<class RangeType>
	void LoadVia(const ILeafRangeBinding& Binding, RangeType& Dst) const requires (bLeaves)
	{
		Binding.LoadLeaves(&Dst, View.AsLeaves());
	}

	// Replace contents of Dst with all loaded leaves or default-constructed and loaded structs
	//
	// Structs must have been saved in full, or as deltas from a default that equals a default-constructed T
	template<class ContainerT>
	void LoadAll(ContainerT& Dst) const requires (!bDynamic && N == 1)
	{
		using NumT = decltype(Dst.Num());
		if constexpr (bLeaves && TIsContiguousContainer<ContainerT>::Value && std::is_same_v<TElementType_T<ContainerT>, T> &&
					  requires { Dst.SetNumUninitialized(NumT(0), EAllowShrinking::No); })
		{
			// Bulk copy, memcpy or bits -> bools
			Dst.SetNumUninitialized(static_cast<NumT>(Num()), EAllowShrinking::No);
			Items().Copy(Dst.GetData(), Num() * sizeof(T));
		}
		else
		{
			Dst.Reset();
			if (!IsEmpty())
			{
				Dst.Reserve(static_cast<NumT>(Num()));
				for (auto&& Item : *this)
				{
					if constexpr (bLeaves)
					{
						Dst.Add(Item);
					}
					else
					{
						Item.Load(Dst.Emplace_GetRef());
					}
				}
			}
		}
	}

	// Replace contents of Dst with one item per loaded item
	//
	// @param Func	Makes container item from T, TIn<T> or TInRange<T, N-1>
	template<class ContainerT, class Fn>
	void LoadAll(ContainerT& Dst, Fn&& Func) const
	{
		Dst.Reset();
		if (!IsEmpty())
		{
			Dst.Reserve(static_cast<decltype(Dst.Num())>(Num()));
			for (auto&& Item : *this)
			{
				Dst.Add(Func(Item));
			}
		}
	}

	// Load into existing items, e.g. items that were created when loading a previous member
	//
	// @param Items	Must contain Num() items
	// @param Func	Item& -> T& for leaves and static structs
	//				Item& -> void* to instance of saved runtime type for dynamic structs
	template<class ItemsT, class Fn>
	void LoadInto(ItemsT& Items, Fn&& Func) const requires (N == 1)
	{
		check(static_cast<uint64>(Items.Num()) == Num());
		if (!IsEmpty())
		{
			auto It = begin();
			for (auto&& Item : Items)
			{
				if constexpr (bLeaves)
				{
					Func(Item) = *It;
				}
				else
				{
					(*It).Load(Func(Item));
				}
				++It;
			}
		}
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

template<uint16>
struct TMemberIndex{};

template <uint16 N>
using MakeMemberIndexSequence = TMakeIntegerSequence<uint16, N>;

////////////////////////////////////////////////////////////////////////////////////////////////

namespace Private
{

// Member types of built members, i.e. Spec::ReflectedTypes except dynamic structs are built
// as static structs with a runtime id. The schema builder detects varying ids and makes the
// schema member dynamic, see FStructSchemaBuilder::NoteMembersRecursively().
template<class Spec>
inline constexpr auto BuiltTypes = []
{
	std::array<FMemberType, Spec::NumRanges + 1> Out = Spec::ReflectedTypes;
	if (Spec::bInnermostDynamicStruct)
	{
		Out[Spec::NumRanges] = DefaultStructType;
	}
	return Out;
}();

template<class T>
inline constexpr FMemberBindType InnermostBindType = DefaultStructBindType;

template<LeafType T>
inline constexpr FMemberBindType InnermostBindType<T> = FMemberBindType(ReflectLeaf<T>);

// Bind type of the range inside range Idx, or of the innermost type if range Idx is the last
template<class Spec>
constexpr FMemberBindType GetInnerBindType(uint8 Idx)
{
	const uint8 InnerIdx = Idx + 1;
	if (InnerIdx < Spec::NumRanges)
	{
		return FMemberBindType(Spec::Ranges[InnerIdx]);
	}
	return InnermostBindType<typename Spec::InnermostType>;
}

// Bind types of inner ranges and the innermost type, i.e. FRangeMemberBinding::InnerTypes
// @pre Spec::NumRanges > 0
template<class Spec>
inline constexpr auto InnerBindTypes = []<uint8... Is>(TIntegerSequence<uint8, Is...>)
{
	return std::array<FMemberBindType, sizeof...(Is)>{ GetInnerBindType<Spec>(Is)... };
}(TMakeIntegerSequence<uint8, Spec::NumRanges>{});

// TIn<T> or TInRange<T, N> parameter type of Serializer::Load() for custom and synthetic members
template<class Spec>
using InTypeOf = std::conditional_t<(Spec::NumRanges > 0),	TInRange<typename Spec::InnermostType, Spec::NumRanges>,
															TIn<typename Spec::InnermostType>>;

// TOut<T> or TOutRange<T, N> parameter type of Serializer::Save() for custom and synthetic members
template<class Spec>
using OutTypeOf = std::conditional_t<(Spec::NumRanges > 0),	TOutRange<typename Spec::InnermostType, Spec::NumRanges>,
															TOut<typename Spec::InnermostType>>;

template<typename SuperT, typename Runtime>
constexpr bool IsSuperMember(TSuperMember<SuperT, Runtime>)	{ return true; }
constexpr bool IsSuperMember(FAnyMember)					{ return false; }

} // namespace Private

////////////////////////////////////////////////////////////////////////////////////////////////

// Base of memberwise bindings
//
// Indexes member names and inner struct / enum ids, specifies the struct declaration and visits named members
//
// Members are identified by TMemberIndex<I>, their index among all members including any super
template <class Serializer>
struct TMemberwiseBase
{
	using Ids = Serializer::FRuntime::Ids;

	template<uint16 I>
	using TMemberAt = typename Serializer::template TMemberAt<I>;
	template<uint16 I>
	using TSpecAt = typename TMemberAt<I>::Spec_;

	static constexpr uint16 NumMembers = Serializer::kMemberCount;	// Including any super
	static constexpr bool bHasSuper = requires { requires Private::IsSuperMember(TMemberAt<0>{}); }; // False if there are no members
	static constexpr uint16 NumNamed = NumMembers - bHasSuper;		// Members except any super

	// Index into InnerIds of each member's inner id, InnerIdIndices[NumMembers] is the number of ids
	static constexpr auto InnerIdIndices = []<uint16... Is>(TIntegerSequence<uint16, Is...>)
	{
		uint16 Count = 0;
		return std::array<uint16, NumMembers + 1>{ 0, (Count += TSpecAt<Is>::bInnermostStaticId)... };
	}(MakeMemberIndexSequence<NumMembers>{});
	static constexpr uint16 NumInnerIds = InnerIdIndices[NumMembers];

	UE_NO_UNIQUE_ADDRESS std::array<FMemberId, NumNamed>	MemberIds;
	// FNoId if there are no inner ids, some standard libraries can't construct std::array<T, 0> unless T is default constructible
	UE_NO_UNIQUE_ADDRESS std::conditional_t<NumInnerIds == 0, FNoId, std::array<FInnerId, NumInnerIds>>	InnerIds;

	// FInnerId lacks a default constructor, make dummy ids that InitSuper() and InitMember() overwrite
	static constexpr auto MakeDummyInnerIds = []<uint16... Is>(TIntegerSequence<uint16, Is...>)
	{
		if constexpr (sizeof...(Is) == 0)
		{
			return NoId;
		}
		else
		{
			return std::array<FInnerId, sizeof...(Is)>{ ((void)Is, FInnerId(FStructId()))... };
		}
	};

	TMemberwiseBase(TCustomSpecifier<Ids, NumNamed>& Spec)
	: InnerIds(MakeDummyInnerIds(MakeMemberIndexSequence<NumInnerIds>{}))
	{
		if constexpr (bHasSuper)
		{
			InitSuper(Spec);
		}

		ForEachNamedMember([&](auto, auto Idx) { InitMember(Idx, Spec); });
	}

	// Call Func(Member{}, TMemberIndex<I>{}) for all named members, i.e. all members except any super
	template <typename Fn>
	FORCEINLINE static constexpr void ForEachNamedMember(Fn&& Func)
	{
		[&]<uint16... Is>(TIntegerSequence<uint16, Is...>)
		{
			(Func(TMemberAt<Is + bHasSuper>{}, TMemberIndex<Is + bHasSuper>{}), ...);
		}(MakeMemberIndexSequence<NumNamed>{});
	}

	// Call Func(Member{}, TMemberIndex<I>{}) -> bool for each named member until one returns true
	template <typename Fn>
	FORCEINLINE static constexpr bool AnyNamedMember(Fn&& Func)
	{
		return [&]<uint16... Is>(TIntegerSequence<uint16, Is...>)
		{
			return (Func(TMemberAt<Is + bHasSuper>{}, TMemberIndex<Is + bHasSuper>{}) || ...);
		}(MakeMemberIndexSequence<NumNamed>{});
	}

	// The super is member 0 and its id is inner id 0
	void InitSuper(TCustomSpecifier<Ids, NumNamed>& Spec)
	{
		// Baselines and schema-bound supers share the address of the derived instance
		using FOwner = typename Serializer::this_t;
		using FSuperSpec = TSpecAt<0>;
		using FSuper = typename FSuperSpec::InnermostType;
		const FOwner* FakeOwner = reinterpret_cast<const FOwner*>(static_cast<UPTRINT>(0x10000));
		checkf(static_cast<const void*>(static_cast<const FSuper*>(FakeOwner)) == FakeOwner, TEXT("Super must be located at offset 0"));

		FMemberSpec SuperSpec = FSuperSpec::template Materialize<Ids>(/* out */ InnerIds[0]);
		Spec.Super = ToOptionalDeclId(FMemberSpecView(SuperSpec).InnermostId);
	}

	template<uint16 I>
	void InitMember(TMemberIndex<I>, TCustomSpecifier<Ids, NumNamed>& Spec)
	{
		using M = TMemberAt<I>;
		static_assert(!Private::IsSuperMember(M{}), "Super must be the first member");

		FMemberId& Name = MemberIds[I - bHasSuper];
		FMemberSpec& MemberSpec = Spec.Members[I - bHasSuper];
		Name = Ids::IndexMember(M::Name_);

		if constexpr (M::Spec_::bInnermostStaticId)
		{
			FInnerId& InnerId = InnerIds[InnerIdIndices[I]];
			if constexpr (StaticArray<typename M::Spec_::InnermostType>)
			{
				// C-arrays, TStaticArray and std::array are schema-bound on demand as structs
				// with numeral member names, shared with ctti-bound members via BindMember()
				using FArray = typename M::Spec_::InnermostType;
				InnerId = BindMember<FArray, typename Serializer::FRuntime>(/* offset */ 0, /* out */ MemberSpec).InnermostId.Get();
			}

			if constexpr (!StaticArray<typename M::Spec_::InnermostType> || M::Spec_::NumRanges > 0)
			{
				MemberSpec = M::Spec_::template Materialize<Ids>(/* out */ InnerId);
			}

			if constexpr (M::Spec_::bInnermostStaticStruct)
			{
				// Custom-bind inner struct on demand, like ctti-bound members do in BindMember(), e.g. TEnumAsByte or TPair
				using FRuntime = typename Serializer::FRuntime;
				using FInner = typename M::Spec_::InnermostType;
				using FCustom = typename FRuntime::template CustomBindings<FInner>::Type;
				if constexpr (!std::is_void_v<FCustom> && !TExternallyBound<FInner, FRuntime>::value)
				{
					if (FRuntime::GetCustoms().FindStruct(InnerId.AsStructBindId()) == nullptr)
					{
						const FSplitStructId Bound = BindCustomStructOnce<FInner, FCustom, FRuntime>();
						check(Bound.BindId == InnerId.AsStructBindId());
					}
				}

				// Only needed for inner structs that might get type-erased / lowered
				FDeclId DeclId = FMemberSpecView(MemberSpec).InnermostId.Get().AsStructDeclId();
				Spec.RegisterInnerStruct(FSplitStructId(InnerId.AsStructBindId(), DeclId), MakeArrayView(&Name, 1));
			}
		}
		else
		{
			MemberSpec = M::Spec_::Materialize();
		}
	}

	inline FBindId GetSuperId() const requires (bHasSuper)
	{
		return InnerIds[0].AsStructBindId();
	}

	// @pre Member I isn't super
	template<uint16 I>
	inline FMemberId GetName(TMemberIndex<I>) const
	{
		return MemberIds[I - bHasSuper];
	}

	template<uint16 I>
	inline FOptionalInnerId GetOptionalInnerId(TMemberIndex<I>) const
	{
		if constexpr (TSpecAt<I>::bInnermostStaticId)
		{
			return InnerIds[InnerIdIndices[I]];
		}
		return NoId;
	}

	template<uint16 I>
	inline FInnerId GetInnerId(TMemberIndex<I>) const requires (TSpecAt<I>::bInnermostStaticId)
	{
		return InnerIds[InnerIdIndices[I]];
	}

	// Dynamic struct members get no innermost id, caller must set the runtime id
	template<uint16 I>
	inline FDeepMemberType MakeDeepType(TMemberIndex<I> Idx) const
	{
		static constexpr uint8 NumRanges = TSpecAt<I>::NumRanges;
		const FMemberType* Types = Private::BuiltTypes<TSpecAt<I>>.data();
		return {.Type				= Types[0],
				.InnerRangeType		= Types[NumRanges ? 1 : 0],
				.NumInnerRanges		= NumRanges,
				.InnermostId		= GetOptionalInnerId(Idx),
				.NestedRangeTypes	= NumRanges > 1 ? Types + 1 : nullptr };
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

namespace Private
{

// Call a prepare hook that returns the state, or that returns nothing and leaves the state default-constructed
template<class State, class Fn>
inline State CallPrepare(Fn&& Hook)
{
	if constexpr (std::is_void_v<decltype(Hook())>)
	{
		Hook();
		return State{};
	}
	else
	{
		static_assert(std::is_same_v<decltype(Hook()), State>, "PrepareSave / PrepareLoad must return the save / load state or void");
		return Hook();
	}
}

inline bool TrackDiff(bool bDiff, const FBindContext&, FMemberBindType, FOptionalMemberId, FDiffMetadata, const void*, const void*)
{
	return bDiff;
}

inline bool TrackDiff(bool bDiff, FDiffContext& Ctx, FMemberBindType Type, FOptionalMemberId Name, FDiffMetadata Meta, const void* A, const void* B)
{
	if (bDiff)
	{
		Ctx.AddDiff({Type, Name, Meta, A, B, Ctx.LastSibling});
	}
	return bDiff;
}

template<class Serializer>
inline constexpr auto MemberMetadata = []<uint16... Is>(TIntegerSequence<uint16, Is...>)
{
	return std::array{ Serializer::template TMemberAt<Is + TMemberwiseBase<Serializer>::bHasSuper>::Metadata_... };
}(MakeMemberIndexSequence<TMemberwiseBase<Serializer>::NumNamed>{});

template<class Serializer>
consteval bool HasNonDefaultMetadata()
{
	if constexpr (TMemberwiseBase<Serializer>::NumNamed > 0)
	{
		for (const auto& Value : MemberMetadata<Serializer>)
		{
			if (Value != std::decay_t<decltype(Value)>{})
			{
				return true;
			}
		}
	}
	return false;
}

template<class Serializer>
FMemberMetadataSpec GetMemberMetadata()
{
	if constexpr (HasNonDefaultMetadata<Serializer>())
	{
		return MakeMemberMetadata(MakeConstArrayView(MemberMetadata<Serializer>.data(), static_cast<int32>(MemberMetadata<Serializer>.size())));
	}
	else
	{
		return {};
	}
}

} // namespace Private

////////////////////////////////////////////////////////////////////////////////////////////////

struct FMemberwiseSaver
{
	FMemberBuilder&		Dst;
	FOutMember			Out;
};

// Serializer::ConstructDefault if it exists, otherwise nullptr
template<class Serializer>
inline constexpr auto ConstructDefaultFn = []
{
	if constexpr (requires (void* Dst) { Serializer::ConstructDefault(Dst); })
	{
		return &Serializer::ConstructDefault;
	}
	else
	{
		return nullptr;
	}
}();

// Saves, loads and diffs a struct member by member as specified by Serializer
//
// Serializer lists the members as tag types, usually via macros, and provides
//  * static Save / Load / Diff overloads for each custom and synthetic member
//  * optional static PrepareSave / FinishSave / PrepareLoad / FinishLoad hooks
//  * optional static ConstructDefault(void*) for types that lack a default constructor
//
// Regular members and supers are saved, loaded and diffed via their existing bindings
//
// Named members are passed around as (Member, Idx), a tag instance that selects the regular or special
// overload and its TMemberIndex<I>. Any super is handled separately, before the named members.
template<class Serializer>
struct TMemberwiseBinding : TMemberwiseBase<Serializer>, ICustomBinding
{
	using FBase = TMemberwiseBase<Serializer>;
	using SerializerType = Serializer;
	using T = Serializer::this_t;
	using Type = T;
	using Runtime = Serializer::FRuntime;
	using Ids = Runtime::Ids;
	using FSaveScope = Serializer::FSaveScope;
	using FLoadScope = Serializer::FLoadScope;
	using FDiffScope = Serializer::FDiffScope;
	using FSaveState = decltype(FSaveScope::State);
	using FLoadState = decltype(FLoadScope::State);
	using FBase::FBase;

	template<uint16 I>
	using TMemberAt = typename Serializer::template TMemberAt<I>;

	// A hook with the wrong parameter would otherwise silently never be called
	static_assert(!requires { &Serializer::PrepareSave; } || requires (const T& Src, const FSaveContext& Ctx) { Serializer::PrepareSave(Src, Ctx); }, "PrepareSave must take (const T&, const FSaveContext&)");
	static_assert(!requires { &Serializer::FinishSave; } || requires (FSaveScope& Op) { Serializer::FinishSave(Op); }, "FinishSave must take FSaveScope&");
	static_assert(!requires { &Serializer::PrepareLoad; } || requires (T& Dst) { Serializer::PrepareLoad(Dst); }, "PrepareLoad must take T&");
	static_assert(!requires { &Serializer::FinishLoad; } || requires (FLoadScope& Op) { Serializer::FinishLoad(Op); }, "FinishLoad must take FLoadScope&");

	// Call optional Serializer::PrepareSave / PrepareLoad. The state it may return need not be copyable or movable.
	inline static FSaveState PrepareSave(const T& Src, const FSaveContext& Ctx)
	{
		if constexpr (requires { Serializer::PrepareSave(Src, Ctx); })
		{
			return Private::CallPrepare<FSaveState>([&] { return Serializer::PrepareSave(Src, Ctx); });
		}
		else
		{
			return {};
		}
	}

	inline static FLoadState PrepareLoad(T& Dst)
	{
		if constexpr (requires { Serializer::PrepareLoad(Dst); })
		{
			return Private::CallPrepare<FLoadState>([&] { return Serializer::PrepareLoad(Dst); });
		}
		else
		{
			return {};
		}
	}

	inline static void FinishSave(FSaveScope& Op)	{ if constexpr (requires { Serializer::FinishSave(Op); })	Serializer::FinishSave(Op); }
	inline static void FinishLoad(FLoadScope& Op)	{ if constexpr (requires { Serializer::FinishLoad(Op); })	Serializer::FinishLoad(Op); }

	// Make the scope that Serializer::Save() and FinishSave() get, calls PrepareSave()
	inline static FSaveScope MakeSaveScope(const void* Src, FBaseline Baseline, const FSaveContext& Ctx)
	{
		const T& Instance = *static_cast<const T*>(Src);
		return {Instance, static_cast<const T*>(Baseline.Get()), Ctx, PrepareSave(Instance, Ctx)};
	}

	// Construct Dst if needed and make the scope that Serializer::Load() and FinishLoad() get, calls PrepareLoad()
	inline static FLoadScope MakeLoadScope(void* Dst, ECustomLoadMethod Method)
	{
		if (Method == ECustomLoadMethod::Construct)
		{
			Construct(Dst);
		}
		T& Instance = *static_cast<T*>(Dst);
		return {Instance, PrepareLoad(Instance)};
	}

	// Get const or mutable range or struct member as the type it's saved as
	template<class MemberType, class ActualType>
	inline static auto& CastMember(ActualType& Member)
	{
		static_assert(std::is_same_v<MemberType, std::remove_const_t<ActualType>> || std::is_base_of_v<MemberType, ActualType>, "Ranges and structs can only be retyped as one of their base classes");
		return static_cast<std::conditional_t<std::is_const_v<ActualType>, const MemberType, MemberType>&>(Member);
	}

	// Get T or const T instance as its super struct
	// @pre bHasSuper
	template<class InstanceT>
	inline static auto* AsSuper(InstanceT& Instance)
	{
		using FSuperStruct = typename TMemberAt<0>::Spec_::InnermostType;
		return &CastMember<FSuperStruct>(Instance);
	}

	template<uint16 I, class MemberType, class RuntimeT>
	inline FRangeMemberBinding MakeRangeBinding(TRegularMember<MemberType, RuntimeT>, TMemberIndex<I> Idx) const
	{
		using Spec = typename TMemberAt<I>::Spec_;
		return {	Private::InnerBindTypes<Spec>.data(),
					GetRangeBindings<RangeBind<MemberType>, Ids, Spec::NumRanges>().GetData(),
					Spec::NumRanges,
					this->GetOptionalInnerId(Idx),
					/* offset */ 0 };
	}

	//////////////////////////////////////////// Save ////////////////////////////////////////////

	// Save a named member, supers are saved by the derived bindings that support them
	template<class M, uint16 I>
	inline void SaveMember(M Member, TMemberIndex<I> Idx, FMemberwiseSaver& Saver, FSaveScope& Op) const
	{
		using Spec = typename M::Spec_;

		// Reset state left behind by the previous member
		FOutMember& Out = Saver.Out;
		Out.Result = {};
		Out.Base = FBaseline(nullptr);
		Out.Id = FBindId{};
		if constexpr (Spec::bInnermostStaticStruct)
		{
			Out.Id = this->GetInnerId(Idx).AsStructBindId();
		}

		SaveValue(Member, Idx, Saver, Op);

		FDeepMemberType DeepType = this->MakeDeepType(Idx);
		if constexpr (Spec::bInnermostDynamicStruct)
		{
			DeepType.InnermostId = ToOptionalInner(FOptionalStructId(Out.Id));
		}

		Saver.Dst.Add(this->GetName(Idx), FTypedValue{DeepType, Out.Consume()});
	}

	// Save custom member with a member pointer or synthetic member without one
	template<uint16 I, class SpecOrInnermost>
	inline void SaveValue(TSpecialMember<SpecOrInnermost>, TMemberIndex<I>, FMemberwiseSaver& Saver, FSaveScope& Op) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;
		using OutType = Private::OutTypeOf<Spec>;
		if constexpr (requires { M::Pointer_; })
		{
			using Innermost = typename Spec::InnermostType;
			if constexpr (Spec::NumRanges == 0 && Spec::bInnermostStaticStruct && std::is_same_v<std::remove_cv_t<std::remove_reference_t<decltype(Op.Src.*M::Pointer_)>>, Innermost>)
			{
				// A struct member that is saved as its own type can be delta-saved from the same member of the baseline
				if (Op.Base)
				{
					Saver.Out.Base = FBaseline(&(Op.Base->*M::Pointer_));
				}
			}
			Serializer::Save(M{}, OutType(Saver.Out), Op.Src.*M::Pointer_, Op);
		}
		else
		{
			Serializer::Save(M{}, OutType(Saver.Out), Op);
		}
	}

	// Save plain or retyped member via member pointer and existing leaf / range / struct bindings, similar to NessSaveMember.h
	template<uint16 I, class MemberType, class RuntimeT>
	inline void SaveValue(TRegularMember<MemberType, RuntimeT> Member, TMemberIndex<I> Idx, FMemberwiseSaver& Saver, FSaveScope& Op) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;

		FOutMember& Out = Saver.Out;
		const T& Src = Op.Src;

		if constexpr (LeafType<MemberType>)
		{
			// Cast by value so integers can be retyped as enums and vice versa
			Out.Assign({.Leaf = ValueCast(static_cast<MemberType>(Src.*M::Pointer_))});
		}
		else if constexpr (Spec::NumRanges > 0)
		{
			const MemberType& Range = CastMember<MemberType>(Src.*M::Pointer_);
			const void* BaseRange = Op.Base ? &CastMember<MemberType>(Op.Base->*M::Pointer_) : nullptr;
			Out.Assign({.Range = SaveRangeDelta(&Range, BaseRange, MakeRangeBinding(Member, Idx), Out.Ctx)});
		}
		else
		{
			const MemberType& Struct = CastMember<MemberType>(Src.*M::Pointer_);
			// Delta-save from the same member of the baseline, or from the context default of the member type if there is none.
			// Mirrors schema-bound struct members, see SaveStructMember() in NessSave.cpp.
			const void* MemberBase = nullptr;
			if (Op.Base)
			{
				MemberBase = &CastMember<MemberType>(Op.Base->*M::Pointer_);
			}
			else if (Out.Ctx.Defaults)
			{
				MemberBase = Out.Ctx.Defaults->Find(Out.Id);
			}
			Out.Assign({.Struct = FOutMemberBase(Out).SaveStructDelta(&Struct, FBaseline(MemberBase))});
		}
	}

	// Whether a plain or retyped struct member equals the context default of its type
	//
	// Mirrors how sparse schema-bound structs without baseline omit such members, see SaveStructMember() in NessSave.cpp
	template<uint16 I, class MemberType, class RuntimeT>
	inline bool EqualsContextDefault(TRegularMember<MemberType, RuntimeT>, TMemberIndex<I> Idx, FSaveScope& Op, const FSaveContext& Ctx) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;
		if constexpr (Spec::NumRanges == 0 && Spec::bInnermostStaticStruct)
		{
			if (Ctx.Defaults)
			{
				const FBindId Id = this->GetInnerId(Idx).AsStructBindId();
				if (const void* Default = Ctx.Defaults->Find(Id))
				{
					const MemberType& Struct = CastMember<MemberType>(Op.Src.*M::Pointer_);
					return !DiffStructs(&Struct, Default, Id, static_cast<const FBindContext&>(Ctx));
				}
			}
		}
		return false;
	}

	// Custom and synthetic members decide themselves what they are saved as a delta from, if anything, see TOut
	template<uint16 I, class SpecOrInnermost>
	inline bool EqualsContextDefault(TSpecialMember<SpecOrInnermost>, TMemberIndex<I>, FSaveScope&, const FSaveContext&) const
	{
		return false;
	}

	//////////////////////////////////////////// Load ////////////////////////////////////////////

	static void Construct(void* Dst)
	{
		if constexpr (ConstructDefaultFn<Serializer> != nullptr)
		{
			ConstructDefaultFn<Serializer>(Dst);
		}
		else if constexpr (std::is_default_constructible_v<T>)
		{
			::new (Dst) T();
		}
		else
		{
			static_assert(std::is_default_constructible_v<T>, "Add a static Serializer::ConstructDefault(void*), e.g. via UE_NESS_CONSTRUCT_DEFAULT_WITH, to load new instances of memberwise-bound types that lack a default constructor");
		}
	}

	virtual void InitCustom(void* Dst) const override
	{
		Construct(Dst);
	}

	// Load custom member with a member pointer or synthetic member without one
	template<uint16 I, class SpecOrInnermost>
	inline void LoadMember(TSpecialMember<SpecOrInnermost>, TMemberIndex<I>, FMemberLoader& Src, FLoadScope& Op) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;
		using InType = Private::InTypeOf<Spec>;

		auto GrabIn = [&Src]() -> InType
		{
			if constexpr (Spec::NumRanges > 0)
			{
				return InType(Src.GrabRange());
			}
			else if constexpr (LeafType<typename Spec::InnermostType>)
			{
				return InType(Src.GrabLeaf());
			}
			else
			{
				return InType(Src.GrabStruct());
			}
		};

		if constexpr (requires { M::Pointer_; })
		{
			Serializer::Load(M{}, Op.Dst.*M::Pointer_, GrabIn(), Op);
		}
		else
		{
			Serializer::Load(M{}, GrabIn(), Op);
		}
	}

	// Load a named member if it is the next saved member, for bindings that don't save all members
	template<class M, uint16 I>
	inline void TryLoadMember(M Member, TMemberIndex<I> Idx, FMemberLoader& Src, FLoadScope& Op) const
	{
		if (Src.HasMore() && Src.PeekNameUnchecked() == this->GetName(Idx))
		{
			LoadMember(Member, Idx, Src, Op);
		}
	}

	// Load plain or retyped member via member pointer and existing leaf / range / struct bindings
	template<uint16 I, class MemberType, class RuntimeT>
	inline void LoadMember(TRegularMember<MemberType, RuntimeT> Member, TMemberIndex<I> Idx, FMemberLoader& Src, FLoadScope& Op) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;

		if constexpr (LeafType<MemberType>)
		{
			// Cast by value so integers can be retyped as enums and vice versa
			auto& Value = Op.Dst.*M::Pointer_;
			Value = static_cast<std::remove_reference_t<decltype(Value)>>(Src.GrabLeaf().template As<MemberType>());
		}
		else if constexpr (Spec::NumRanges > 0)
		{
			MemberType& Range = CastMember<MemberType>(Op.Dst.*M::Pointer_);
			LoadRange(&Range, Src.GrabRange(), MakeArrayView(MakeRangeBinding(Member, Idx).RangeBindings, Spec::NumRanges), EUniItem::Retain);
		}
		else
		{
			MemberType& Struct = CastMember<MemberType>(Op.Dst.*M::Pointer_);
			LoadStruct(&Struct, Src.GrabStruct());
		}
	}

	//////////////////////////////////////////// Diff ////////////////////////////////////////////

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override
	{
		FDiffContext Untracked{Ctx};
		return DiffMembers(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx, Untracked);
	}

	virtual bool DiffCustom(const void* A, const void* B, FDiffContext& Ctx) const override
	{
		return DiffMembers(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx, Ctx);
	}

	// @param ContextType	const FBindContext to stop at first diff or FDiffContext to track diffs
	// @param ScopeCtx		Passed to Diff() of custom and synthetic members, same as Ctx when tracking
	template<class ContextType>
	bool DiffMembers(const T& A, const T& B, ContextType& Ctx, FDiffContext& ScopeCtx) const
	{
		FDiffScope Op{A, B, ScopeCtx};
		bool bDiff = false;

		// Super diff belongs to outer chain of sibling diff nodes
		if constexpr (FBase::bHasSuper)
		{
			bDiff = DiffSuper(Op, Ctx);
			if (bDiff && StopOnFirstDiff(Ctx))
			{
				return true;
			}
		}

		Private::FDiffSiblingScope SiblingScope(Ctx);
		const bool bStopOnFirst = StopOnFirstDiff(Ctx);
		this->AnyNamedMember([&](auto Member, auto Idx)
		{
			const bool bMemberDiff = this->DiffMember(Member, Idx, Op, Ctx);
			bDiff |= bMemberDiff;
			return bMemberDiff && bStopOnFirst;
		});

		return bDiff;
	}

	// @pre bHasSuper
	template<class ContextType>
	inline bool DiffSuper(FDiffScope& Op, ContextType& Ctx) const
	{
		const FBindId Id = this->GetSuperId();
		const auto* A = AsSuper(Op.A);
		const auto* B = AsSuper(Op.B);
		return Private::TrackDiff(DiffMemberStructs(A, B, Id, Ctx), Ctx, SuperStructBindType, NoId, {.Struct = Id}, A, B);
	}

	// Diff custom member with a member pointer or synthetic member without one
	//
	// Diffs of ranges and dynamic structs aren't tracked since they lack the range binding / static id a diff node needs
	template<uint16 I, class SpecOrInnermost, class ContextType>
	inline bool DiffMember(TSpecialMember<SpecOrInnermost>, TMemberIndex<I> Idx, FDiffScope& Op, ContextType& Ctx) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;

		// Synthetic members lack an address, their tracked diffs only tell which member differs
		const void* A = nullptr;
		const void* B = nullptr;
		bool bDiff;
		if constexpr (requires { M::Pointer_; })
		{
			A = &(Op.A.*M::Pointer_);
			B = &(Op.B.*M::Pointer_);
			bDiff = Serializer::Diff(M{}, Op.A.*M::Pointer_, Op.B.*M::Pointer_, Op);
		}
		else
		{
			bDiff = Serializer::Diff(M{}, Op);
		}

		if constexpr (Spec::NumRanges > 0 || Spec::bInnermostDynamicStruct)
		{
			return bDiff;
		}
		else if constexpr (LeafType<typename Spec::InnermostType>)
		{
			FOptionalEnumId Enum = ToOptionalEnum(this->GetOptionalInnerId(Idx));
			return Private::TrackDiff(bDiff, Ctx, Private::InnermostBindType<typename Spec::InnermostType>, this->GetName(Idx), {.Leaf = Enum}, A, B);
		}
		else
		{
			FBindId Id = this->GetInnerId(Idx).AsStructBindId();
			return Private::TrackDiff(bDiff, Ctx, DefaultStructBindType, this->GetName(Idx), {.Struct = Id}, A, B);
		}
	}

	// Diff plain or retyped member via member pointer and existing leaf / range / struct bindings
	template<uint16 I, class MemberType, class RuntimeT, class ContextType>
	inline bool DiffMember(TRegularMember<MemberType, RuntimeT> Member, TMemberIndex<I> Idx, FDiffScope& Op, ContextType& Ctx) const
	{
		using M = TMemberAt<I>;
		using Spec = typename M::Spec_;
		const FMemberId Name = this->GetName(Idx);

		if constexpr (LeafType<MemberType>)
		{
			const auto& A = Op.A.*M::Pointer_;
			const auto& B = Op.B.*M::Pointer_;
			bool bDiff;
			if constexpr (Arithmetic<std::remove_cv_t<std::remove_reference_t<decltype(A)>>>)
			{
				bDiff = DiffLeaves(A, B);
			}
			else
			{
				bDiff = A != B;
			}
			FOptionalEnumId Enum = ToOptionalEnum(this->GetOptionalInnerId(Idx));
			return Private::TrackDiff(bDiff, Ctx, Private::InnermostBindType<MemberType>, Name, {.Leaf = Enum}, &A, &B);
		}
		else if constexpr (Spec::NumRanges > 0)
		{
			const MemberType* A = &CastMember<MemberType>(Op.A.*M::Pointer_);
			const MemberType* B = &CastMember<MemberType>(Op.B.*M::Pointer_);
			const FRangeMemberBinding Range = MakeRangeBinding(Member, Idx);
			const FRangeBinding Binding = Range.RangeBindings[0];

			bool bDiff;
			if (Binding.IsLeafBinding())
			{
				bDiff = Binding.AsLeafBinding().DiffLeaves(A, B);
			}
			else if constexpr (Spec::NumRanges > 1)
			{
				bDiff = DiffRanges(A, B, Binding.AsItemBinding(), GetInnerRange(Range), Ctx);
			}
			else if constexpr (LeafType<typename Spec::InnermostType>)
			{
				bDiff = DiffRanges(A, B, Binding.AsItemBinding(), ReflectLeaf<typename Spec::InnermostType>);
			}
			else
			{
				bDiff = DiffRanges(A, B, Binding.AsItemBinding(), Range.InnermostId.Get().AsStructBindId(), Ctx);
			}
			return Private::TrackDiff(bDiff, Ctx, FMemberBindType(Spec::Ranges[0]), Name, {.Range = Binding}, A, B);
		}
		else
		{
			const MemberType* A = &CastMember<MemberType>(Op.A.*M::Pointer_);
			const MemberType* B = &CastMember<MemberType>(Op.B.*M::Pointer_);
			const FBindId Id = this->GetInnerId(Idx).AsStructBindId();
			return Private::TrackDiff(DiffMemberStructs(A, B, Id, Ctx), Ctx, DefaultStructBindType, Name, {.Struct = Id}, A, B);
		}
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Always saves and loads all members, can't have a super
template<class Serializer>
struct TDenseMemberwiseBinding final : TMemberwiseBinding<Serializer>
{
	using Super = TMemberwiseBinding<Serializer>;
	using T = typename Super::T;
	using Super::Super;

	static_assert(!Super::bHasSuper, "Dense structs can't have a super, use TSparseMemberwiseBinding");
	static constexpr EMemberPresence Occupancy = EMemberPresence::RequireAll;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		FMemberwiseSaver Saver {Dst, {Ctx}};
		typename Super::FSaveScope Op = Super::MakeSaveScope(Src, Base, Ctx);
		this->ForEachNamedMember([&](auto Member, auto Idx) { this->SaveMember(Member, Idx, Saver, Op); });
		Super::FinishSave(Op);
	}

	// All members were saved in order, so load them without checking which member is next
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		typename Super::FLoadScope Op = Super::MakeLoadScope(Dst, Method);

		FMemberLoader Members(Src);
		this->ForEachNamedMember([&](auto Member, auto Idx)
		{
			checkSlow(Members.PeekName() == this->GetName(Idx));
			this->LoadMember(Member, Idx, Members, Op);
		});
		checkSlow(!Members.HasMore());

		Super::FinishLoad(Op);
	}
};

// Only saves members that differ from the baseline. Sparse structs must register a default instance, which is
// the baseline when no other is given. Saves all members if the context lacks defaults. Supports super.
//
// Members that aren't saved keep their constructed or previous value when loading,
// so load into an instance that equals the baseline that was used when saving.
template<class Serializer>
struct TSparseMemberwiseBinding final : TMemberwiseBinding<Serializer>
{
	using Super = TMemberwiseBinding<Serializer>;
	using T = typename Super::T;
	using FSaveScope = typename Super::FSaveScope;
	using Super::Super;

	static constexpr EMemberPresence Occupancy = EMemberPresence::AllowSparse;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		FMemberwiseSaver Saver {Dst, {Ctx}};
		FSaveScope Op = Super::MakeSaveScope(Src, Base, Ctx);

		// Super is saved like sparse schema-bound structs save theirs, i.e. as a delta from the super baseline,
		// which can be another instance than the baseline, and omitted if it equals it
		if constexpr (Super::bHasSuper)
		{
			SaveSuperDeltaIfDiff(Dst, Super::AsSuper(Op.Src), Base.Super(), this->GetSuperId(), Ctx);
		}

		if (Op.Base)
		{
			// Only save members that differ from the baseline
			FDiffContext Untracked{static_cast<const FBindContext&>(Ctx)};
			typename Super::FDiffScope DiffOp{Op.Src, *Op.Base, Untracked};
			this->ForEachNamedMember([&](auto Member, auto Idx)
			{
				// Diff as const FBindContext to stop at first diff without tracking
				if (this->DiffMember(Member, Idx, DiffOp, static_cast<const FBindContext&>(DiffOp.Ctx)))
				{
					this->SaveMember(Member, Idx, Saver, Op);
				}
			});
		}
		else
		{
			// No baseline, save all members
			this->ForEachNamedMember([&](auto Member, auto Idx)
			{
				this->SaveMember(Member, Idx, Saver, Op);
			});
		}

		Super::FinishSave(Op);
	}

	// Members that weren't saved are left as is, i.e. as constructed or as before the load
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		typename Super::FLoadScope Op = Super::MakeLoadScope(Dst, Method);

		FMemberLoader Members(Src);
		if constexpr (Super::bHasSuper)
		{
			TryLoadSuper(Super::AsSuper(Op.Dst), /* in-out */ Members);
		}

		this->ForEachNamedMember([&](auto Member, auto Idx) { this->TryLoadMember(Member, Idx, Members, Op); });
		checkSlow(!Members.HasMore());

		Super::FinishLoad(Op);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////
// Extend reflected schema-bound members with extra memberwise-bound members, see TInterlacedMemberwiseBinding

// Offsets that place a section before / after all schema-bound members
inline constexpr int64 PlaceFirst = MIN_int64;
inline constexpr int64 PlaceLast = MAX_int64;

// How a named member is placed among schema-bound members
struct FMemberPlacement
{
	bool	bHasOffset = false;		// Has a member pointer or an explicit M::Offset_
	int64	Offset = 0;
	int64	Size = 0;				// 0 for empty and explicitly placed members
};

template<class M>
consteval FMemberPlacement GetMemberPlacement()
{
	FMemberPlacement Out;
	if constexpr (requires { M::Offset_; })
	{
		Out.bHasOffset = true;
		Out.Offset = M::Offset_;
		if constexpr (requires { M::Size_; })
		{
			Out.Size = M::Size_;
		}
	}
	return Out;
}

template<class Serializer>
inline constexpr auto MemberPlacements = []<uint16... Is>(TIntegerSequence<uint16, Is...>)
{
	return std::array<FMemberPlacement, sizeof...(Is)>{ GetMemberPlacement<typename Serializer::template TMemberAt<Is>>()... };
}(MakeMemberIndexSequence<Serializer::kMemberCount>{});

// Consecutive memberwise-bound members that are saved together in between schema-bound members
struct FInterlacedSection
{
	int64	Offset;			// Placed before the first schema-bound member at this or a higher offset
	uint16	NumMembers;
};

template<uint16 N>
struct TInterlacedLayout
{
	uint16									NumSections = 0;
	std::array<FInterlacedSection, N>		Sections = {};		// The first NumSections are valid
	std::array<uint16, N>					SectionOf = {};		// Section index of each member
	std::array<bool, N>						bStartsSection = {};	// Whether each member is the first of its section
};

// Group members into sections, see TInterlacedMemberwiseBinding
template<std::size_t N>
consteval TInterlacedLayout<static_cast<uint16>(N)> MakeInterlacedLayout(const std::array<FMemberPlacement, N>& Members)
{
	TInterlacedLayout<static_cast<uint16>(N)> Out;

	// Trailing members without offset are placed last
	SIZE_T TrailingIdx = N;
	for (; TrailingIdx > 0 && !Members[TrailingIdx - 1].bHasOffset; --TrailingIdx) {}

	bool bPrevHasOffset = false; // Whether PrevOffset and PrevSize are set
	int64 PrevOffset = 0;
	int64 PrevSize = 0;
	if constexpr (N > 0) // Serializers can lack members and only have hooks
	{
		for (SIZE_T Idx = 0; Idx < N; ++Idx)
		{
			const FMemberPlacement Member = Members[Idx];
			bool bStart = false;
			int64 Offset = PlaceFirst;
			if (Idx >= TrailingIdx)
			{
				bStart = Idx == TrailingIdx;
				Offset = PlaceLast;
			}
			else if (Member.bHasOffset)
			{
				// Share section unless a schema-bound member might lie in between
				bStart = !(bPrevHasOffset && Member.Offset >= PrevOffset && Member.Offset <= PrevOffset + PrevSize);
				Offset = Member.Offset;
				bPrevHasOffset = true;
				PrevOffset = Member.Offset;
				PrevSize = Member.Size;
			}
			else
			{
				// Leading members without offset are placed first, others join the preceding member
				bStart = Idx == 0;
			}

			if (bStart)
			{
				Out.Sections[Out.NumSections++] = {Offset, 0};
			}
			Out.bStartsSection[Idx] = bStart;
			Out.SectionOf[Idx] = static_cast<uint16>(Out.NumSections - 1);
			++Out.Sections[Out.NumSections - 1].NumMembers;
		}
	}

	return Out;
}

// A member listed after one with a higher offset can't be placed at its own offset
template<std::size_t N>
consteval bool HasRisingOffsets(const std::array<FMemberPlacement, N>& Members)
{
	int64 PrevOffset = PlaceFirst;
	for (const FMemberPlacement& Member : Members)
	{
		if (Member.bHasOffset)
		{
			if (Member.Offset < PrevOffset)
			{
				return false;
			}
			PrevOffset = Member.Offset;
		}
	}
	return true;
}

// Own members of an interlaced binding in member order
struct FInterlacedMembers
{
	TConstArrayView<FMemberId>				Names;
	TConstArrayView<FMemberSpec>			Specs;
	TConstArrayView<FInnerStruct>			LoweredInners;
	TConstArrayView<FInterlacedSection>		Sections;
	FMemberMetadataSpec						Metadata;
};

// Declare a sparse struct that interlaces sections of own members with the named members of a schema binding
//
// @param OutSchemaEnds	Number of schema-bound named members that precede each section
// @param OutLoweredInners	Lowered inner structs of all named members in declared order
[[nodiscard]] UE_API FStructDeclarationPtr DeclareInterlaced(
	const FSchemaBinding& Schema, const FStructDeclaration& SchemaDecl, const FInterlacedMembers& Own,
	TArrayView<uint16> OutSchemaEnds, InnerStructArray& OutLoweredInners, FDebugIds Debug);

// Save named schema-bound members until It.GetNamedIndex() reaches End, like sparse schema-bound structs save their members
UE_API void SaveSchemaMembers(FMemberBuilder& Out, const void* Struct, FBaseline Base, /* in-out */ FNamedMemberVisitor& It, uint16 End, const FSaveContext& Ctx);

// Load saved members into named schema-bound members until It.GetNamedIndex() reaches End or Src is exhausted
//
// Saved members must be a subset of the bound members in the same order, bound members that weren't saved are skipped
UE_API void LoadSchemaMembers(void* Struct, /* in-out */ FMemberLoader& Src, /* in-out */ FNamedMemberVisitor& It, uint16 End);

// Extends the schema binding of a reflected struct or class with members that it lacks
//
// Replaces the schema binding, which must exist, and saves the same super and members plus the members of Serializer.
// Like TSparseMemberwiseBinding and sparse schema bindings it only saves members that differ from the baseline.
//
// Members are saved in the order of Serializer and in the order of the schema binding. Consecutive Serializer members form
// sections that are interlaced with the schema-bound members by offset. Offsets only decide where a section goes,
// its members and the sections themselves always keep the order of Serializer. Members with an offset must
// for now be listed in rising or equal offset order, which is checked statically.
//
//  * A member with an offset joins the section of the preceding member if no schema-bound member can lie in between
//    them, i.e. if PrevOffset <= Offset <= PrevOffset + PrevSize. It starts a new section otherwise.
//  * A member without offset, i.e. a synthetic or bitfield member that lacks an explicit M::Offset_, is placed last if only
//    such members follow it. It otherwise joins the section of the preceding member and is placed first if there is none.
//  * A section is saved right before the first schema-bound member, that no earlier section precedes,
//    whose offset is at least the offset of the first member of the section.
//
// Members without offset are placed relative to the members listed around them. Code that compiles out some
// members in some builds must make sure that this doesn't change how the remaining members are placed,
// since data saved by one build is loaded by the other. Members with an offset keep their order regardless.
template<class Serializer>
struct TInterlacedMemberwiseBinding final : TMemberwiseBinding<Serializer>
{
	using Super = TMemberwiseBinding<Serializer>;
	using T = typename Super::T;
	using FSaveScope = typename Super::FSaveScope;
	using Super::Super;

	static constexpr EMemberPresence Occupancy = EMemberPresence::AllowSparse;
	static constexpr auto Layout = MakeInterlacedLayout(MemberPlacements<Serializer>);
	static constexpr uint16 NumSections = Layout.NumSections;

	static_assert(!Super::bHasSuper, "Interlaced bindings use the super of the schema binding they extend");
	static_assert(HasRisingOffsets(MemberPlacements<Serializer>),
		"Members with an offset must be listed in rising or equal offset order, including synthetic and bitfield members placed at an offset");

	const FSchemaBinding*				Schema = nullptr;	// Binding that this extends and replaces
	TConstArrayView<FMemberId>			SchemaNames;		// Named members of Schema
	FOptionalBindId						SuperId;
	std::array<uint16, NumSections>		SchemaEnds = {};	// Number of schema-bound named members that precede each section

	// Interlace with the schema binding that this extends. Must be called once, before this is bound.
	//
	// @param OutLoweredInners	Lowered inner structs of all named members in declared order
	[[nodiscard]] FStructDeclarationPtr Interlace(
		const FSchemaBinding& InSchema, const FStructDeclaration& SchemaDecl, const TCustomSpecifier<typename Super::Ids, Super::NumNamed>& Spec,
		InnerStructArray& OutLoweredInners, FDebugIds Debug)
	{
		Schema = &InSchema;
		SchemaNames = SchemaDecl.GetMemberOrder();
		if (InSchema.HasSuper())
		{
			SuperId = FMemberVisitor(InSchema).GrabSuper();
		}

		const FInterlacedMembers Own = {	MakeArrayView(this->MemberIds.data(), Super::NumNamed),
											MakeArrayView(Spec.Members.data(), Super::NumNamed),
											Spec.LoweredInners,
											MakeArrayView(Layout.Sections.data(), NumSections),
											Private::GetMemberMetadata<Serializer>() };
		return DeclareInterlaced(InSchema, SchemaDecl, Own, MakeArrayView(SchemaEnds.data(), NumSections), /* out */ OutLoweredInners, Debug);
	}

	// Number of schema-bound named members that precede Serializer member I if it's the first of its section
	template<uint16 I>
	inline TOptional<uint16> GetSchemaEnd(TMemberIndex<I>) const
	{
		if constexpr (Layout.bStartsSection[I])
		{
			return SchemaEnds[Layout.SectionOf[I]];
		}
		return NullOpt;
	}

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		FMemberwiseSaver Saver {Dst, {Ctx}};
		FSaveScope Op = Super::MakeSaveScope(Src, Base, Ctx);

		// Super is saved like sparse schema-bound structs save theirs, see TSparseMemberwiseBinding
		if (SuperId)
		{
			SaveSuperDeltaIfDiff(Dst, Src, Base.Super(), SuperId.Get(), Ctx);
		}

		FNamedMemberVisitor SchemaIt(*Schema, SchemaNames);
		auto SavePrecedingSchemaMembers = [&](auto Idx)
		{
			if (TOptional<uint16> End = GetSchemaEnd(Idx))
			{
				SaveSchemaMembers(Dst, Src, Base, /* in-out */ SchemaIt, End.GetValue(), Ctx);
			}
		};

		if (Op.Base)
		{
			// Only save members that differ from the baseline
			FDiffContext Untracked{static_cast<const FBindContext&>(Ctx)};
			typename Super::FDiffScope DiffOp{Op.Src, *Op.Base, Untracked};
			this->ForEachNamedMember([&](auto Member, auto Idx)
			{
				SavePrecedingSchemaMembers(Idx);

				// Diff as const FBindContext to stop at first diff without tracking
				if (this->DiffMember(Member, Idx, DiffOp, static_cast<const FBindContext&>(DiffOp.Ctx)))
				{
					this->SaveMember(Member, Idx, Saver, Op);
				}
			});
		}
		else
		{
			// Save all members except structs that equal their context default
			this->ForEachNamedMember([&](auto Member, auto Idx)
			{
				SavePrecedingSchemaMembers(Idx);

				if (!this->EqualsContextDefault(Member, Idx, Op, Ctx))
				{
					this->SaveMember(Member, Idx, Saver, Op);
				}
			});
		}

		SaveSchemaMembers(Dst, Src, Base, /* in-out */ SchemaIt, SchemaIt.NumNamed(), Ctx);

		Super::FinishSave(Op);
	}

	// Members that weren't saved are left as is, i.e. as constructed or as before the load
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		typename Super::FLoadScope Op = Super::MakeLoadScope(Dst, Method);

		FMemberLoader Members(Src);
		TryLoadSuper(Dst, /* in-out */ Members);

		FNamedMemberVisitor SchemaIt(*Schema, SchemaNames);
		this->ForEachNamedMember([&](auto Member, auto Idx)
		{
			if (TOptional<uint16> End = GetSchemaEnd(Idx))
			{
				LoadSchemaMembers(Dst, /* in-out */ Members, /* in-out */ SchemaIt, End.GetValue());
			}

			this->TryLoadMember(Member, Idx, Members, Op);
		});
		LoadSchemaMembers(Dst, /* in-out */ Members, /* in-out */ SchemaIt, SchemaIt.NumNamed());
		checkSlow(!Members.HasMore());

		Super::FinishLoad(Op);
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override
	{
		FDiffContext Untracked{Ctx};
		return DiffInterlaced(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx, Untracked);
	}

	virtual bool DiffCustom(const void* A, const void* B, FDiffContext& Ctx) const override
	{
		return DiffInterlaced(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx, Ctx);
	}

	// @param ContextType	const FBindContext to stop at first diff or FDiffContext to track diffs
	// @param ScopeCtx		Passed to Diff() of custom and synthetic members, same as Ctx when tracking
	template<class ContextType>
	bool DiffInterlaced(const T& A, const T& B, ContextType& Ctx, FDiffContext& ScopeCtx) const
	{
		typename Super::FDiffScope Op{A, B, ScopeCtx};
		bool bDiff = false;

		// Super diff belongs to outer chain of sibling diff nodes
		if (SuperId)
		{
			const FBindId Id = SuperId.Get();
			bDiff = Private::TrackDiff(DiffMemberStructs(&A, &B, Id, Ctx), Ctx, SuperStructBindType, NoId, {.Struct = Id}, &A, &B);
			if (bDiff && StopOnFirstDiff(Ctx))
			{
				return true;
			}
		}

		Private::FDiffSiblingScope SiblingScope(Ctx);
		FNamedMemberVisitor SchemaIt(*Schema, SchemaNames);

		// @return Whether to stop diffing
		auto Note = [&](bool bMemberDiff)
		{
			bDiff |= bMemberDiff;
			return bMemberDiff && StopOnFirstDiff(Ctx);
		};
		const bool bStopped = this->AnyNamedMember([&](auto Member, auto Idx)
		{
			if (TOptional<uint16> End = GetSchemaEnd(Idx))
			{
				if (Note(DiffSchemaMembers(&A, &B, /* in-out */ SchemaIt, End.GetValue(), Ctx)))
				{
					return true;
				}
			}
			return Note(this->DiffMember(Member, Idx, Op, Ctx));
		});

		return bStopped || Note(DiffSchemaMembers(&A, &B, /* in-out */ SchemaIt, SchemaIt.NumNamed(), Ctx)) || bDiff;
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Bind the default instance of T, which sparse T instances are delta-saved from when no other baseline is given,
// e.g. as struct members without an enclosing baseline or as range items
//
// The instance is made by ConstructFn if given and otherwise default-constructed.
//
// This function should only be called once per type.
// A kept instance is destroyed statically, i.e. at exit or when its module is unloaded, like the bindings themselves
//
// @param ConstructFn	Optional void(*)(void*) that constructs an instance in place
template<class T, class Runtime, auto ConstructFn>
void BindDefaultInstance(FBindId Id)
{
	if constexpr (ConstructFn == nullptr && (TIsZeroConstructType<T>::Value || std::is_trivially_default_constructible_v<T>))
	{
		Runtime::EditDefaults()->template BindZeroes<T>(Id);
	}
	else
	{
		static_assert(ConstructFn != nullptr || std::is_default_constructible_v<T>, "Non-default constructible types need a custom construction function, see UE_NESS_CONSTRUCT_DEFAULT_WITH");

		// Zero-initialized static storage, so padding and members that a constructor leaves uninitialized are zero
		static TTypeCompatibleBytes<T> Storage;
		if constexpr (ConstructFn != nullptr)
		{
			ConstructFn(&Storage);
		}
		else
		{
			Storage.EmplaceUnchecked();
		}

		T* Instance = &Storage.GetUnchecked();
		if (FMemory::MemIsZero(Instance, sizeof(T)))
		{
			Storage.DestroyUnchecked();
			Runtime::EditDefaults()->template BindZeroes<T>(Id);
		}
		else
		{
			static const struct FDestroyer { ~FDestroyer() { Storage.DestroyUnchecked(); } } Destroyer;
			Runtime::EditDefaults()->BindStatic(Id, Instance);
		}
	}
}

// Construct, declare and bind a TDenseMemberwiseBinding or TSparseMemberwiseBinding
//
// Binds under Serializer::IndexAlternateId() if it exists, which must then not bind a default instance
// since BindDefaultInstance() is called once per type
template<class Binding, class Runtime, bool bBindDefault>
FBindId BindMemberwise(TOptional<Binding>& Out)
{
	using Ids = typename Runtime::Ids;
	using Serializer = typename Binding::SerializerType;
	static_assert(!bBindDefault || !HasAlternateId<Serializer>);

	TCustomSpecifier<Ids, Binding::NumNamed> Spec(Runtime::GetPredeclarations());
	Binding& Instance = Out.Emplace(Spec);

	const FSplitStructId Id = IndexBindingId<Ids, typename Binding::Type, Serializer>();
	const FStructSpec Decl = {	Id.DeclId,
								Spec.Super,
								Spec.Version,
								Binding::Occupancy,
								MakeArrayView(Instance.MemberIds.data(), Binding::NumNamed),
								MakeArrayView(Spec.Members.data(), Binding::NumNamed),
								Private::GetMemberMetadata<Serializer>() };
	Runtime::GetCustoms().BindStruct(Id.BindId, Instance, Decl, Spec.LoweredInners);

	if constexpr (bBindDefault)
	{
		BindDefaultInstance<typename Binding::Type, Runtime, ConstructDefaultFn<Serializer>>(Id.BindId);
	}

	return Id.BindId;
}

// Construct, declare and bind a TInterlacedMemberwiseBinding that extends and replaces the schema binding of its type
//
// Never binds a default instance since schema-bound types already have one
template<class Binding, class Runtime>
FBindId BindInterlaced(TOptional<Binding>& Out)
{
	using Ids = typename Runtime::Ids;
	using Serializer = typename Binding::SerializerType;

	TCustomSpecifier<Ids, Binding::NumNamed> Spec(Runtime::GetPredeclarations());
	Binding& Instance = Out.Emplace(Spec);

	const FSplitStructId Id = IndexStruct<Ids, typename Binding::Type>();
	const FDebugIds Debug(Ids::GetIndexer());
	const FStructDeclaration* SchemaDecl = nullptr;
	const FSchemaBinding* Schema = Runtime::GetSchemas().FindStruct(Id.BindId, /* out */ SchemaDecl);
	checkf(Schema, TEXT("'%s' must be schema-bound before an interlaced binding can extend it. "
		"Its reflected type isn't registered yet or its static registration was bound too early."), *Debug.Print(Id.BindId));

	InnerStructArray LoweredInners;
	FStructDeclarationPtr Decl = Instance.Interlace(*Schema, *SchemaDecl, Spec, /* out */ LoweredInners, Debug);
	Runtime::GetCustoms().BindStruct(Id.BindId, Instance, MoveTemp(Decl), LoweredInners);

	return Id.BindId;
}

// Construct, declare and bind a custom binding
template<class Binding, class Runtime>
FBindId BindNamedCustomStruct(TOptional<TCustomBinding<typename Binding::Type, Binding>>& Out)
{
	using Ids = typename Runtime::Ids;

	const FSplitStructId Id = IndexBindingId<Ids, typename Binding::Type, Binding>();
	TCustomSpecifier<Ids, TCustomBinding<typename Binding::Type, Binding>::N> Spec(Runtime::GetPredeclarations());
	BindCustomStruct<Runtime>(Id, Out.Emplace(Spec), Spec);
	return Id.BindId;
}

} // namespace Ness
#undef UE_API
