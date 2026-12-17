// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBind.h"
#include "NessBindTraits.h"
#include "NessCtti.h"
#include "NessIndexCpp.h"
#include "NessInitCpp.h"
#include "NessSpecify.h"
#include "NessTypename.h"
#include "Containers/StaticArray.h"
#include "Containers/StringView.h"

namespace Ness
{

struct FResidentEnum;
struct FResidentStruct;
struct FUnloadableEnum;
struct FUnloadableStruct;

// Linked lists of enums and structs that registered themselves during static init, see NessRegister.h
//
// Each runtime exposes one via Runtime::GetStaticRegistrations() and consumes it after static module init to declare and bind them
//
// Instances must be constinit, nodes link themselves during static init and a later dynamic initialization would drop them
//
// Switch to std::atomic if linked nodes are consumed concurrently with loading modules
struct FStaticRegistrations
{
	FResidentEnum*				ResidentEnums = nullptr;
	FResidentStruct*			ResidentStructs = nullptr;
	FUnloadableEnum*			UnloadableEnums = nullptr;
	FUnloadableStruct*			UnloadableStructs = nullptr;
};

////////////////////////////////////////////////////////////////////////////////////////////////

template<typename CustomBinding>
consteval EMemberPresence GetOccupancyOf()
{
	if constexpr (requires { CustomBinding::Occupancy; })
	{
		return CustomBinding::Occupancy;
	}
	else
	{
		return TOccupancyOf<typename CustomBinding::Type>::Value;
	}
}

// Workaround for clang requiring the definition, make it dependent on any other type
template<typename>
struct TDependent
{
	using Baseline = FBaseline;
	using StructLoadView = FStructLoadView;
};

// Adapts static Save / Load / Diff in a hand-written CustomBinding of T to ICustomBinding virtuals
template<class T, typename CustomBinding>
struct TCustomBinding : CustomBinding
{
	using CustomBinding::CustomBinding;

	static constexpr uint32 N = sizeof(CustomBinding::MemberIds) / sizeof(CustomBinding::MemberIds[0]);
	static constexpr bool bFastLoad = requires(FMemcpyLoadPlan& O) { CustomBinding::Plan(O); };
	static_assert(!bFastLoad || GetOccupancyOf<CustomBinding>() == EMemberPresence::RequireAll, "Only structs that always save all members can load via memcpy");

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, TDependent<T>::Baseline Base, const FSaveContext& Ctx) const override
	{
		const void* Default = Base.Get();
		CustomBinding::Save(Dst, *static_cast<const T*>(Src), static_cast<const T*>(Default), Ctx);
	}

	virtual void LoadCustom(void* Dst, TDependent<T>::StructLoadView Src, ECustomLoadMethod Method) const override
	{
		if constexpr (bFastLoad)
		{
			unimplemented();
		}
		else
		{
			CustomBinding::Load(*static_cast<T*>(Dst), Src, Method);
		}
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override
	{
		return CustomBinding::Diff(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx);
	}

	virtual bool DiffCustom(const void* A, const void* B, FDiffContext& Ctx) const override
	{
		return CustomBinding::Diff(*static_cast<const T*>(A), *static_cast<const T*>(B), Ctx);
	}

	virtual void PlanCustom(FMemcpyLoadPlan& Out) const override
	{
		if constexpr (bFastLoad)
		{
			CustomBinding::Plan(Out);
		}
	}
};

// Declare and bind a custom binding that was constructed with Init. The caller drops it, if ever.
template<class Runtime, class BindingType>
void BindCustomStruct(FSplitStructId Both, BindingType& Binding, const TCustomSpecifier<typename Runtime::Ids, BindingType::N>& Init)
{
	static constexpr uint32 N = BindingType::N;
	checkf(N > 0 && Binding.MemberIds[N - 1] != FMemberId{},
		TEXT("Invalid members in custom binding for '%s' (Num=%u)"),
		*FDebugIds(Runtime::Ids::GetIndexer()).Print(Both.BindId), N);
	FStructSpec Decl = { Both.DeclId, Init.Super, Init.Version, GetOccupancyOf<BindingType>(), Binding.MemberIds, MakeArrayView(Init.Members.data(), N) };
	Runtime::GetCustoms().BindStruct(Both.BindId, Binding, Decl, Init.LoweredInners);
}

// A binding or serializer that binds its type under another id than the name of the type, e.g. as a choice of a TChoiceBinding
template<class BindingType>
concept HasAlternateId = requires { BindingType::IndexAlternateId(); };

// Id that BindingType binds T under
template<class Ids, class T, class BindingType>
FSplitStructId IndexBindingId()
{
	if constexpr (HasAlternateId<BindingType>)
	{
		return BindingType::IndexAlternateId();
	}
	else
	{
		return IndexStruct<Ids, T>();
	}
}

// Scoped custom binding for native type
template<class T, class Runtime, typename CustomBinding = CustomBind<T>>
struct TScopedStructBinding : FSplitStructId, TCustomBinding<T, CustomBinding>
{
	using Ids = typename Runtime::Ids;
	static constexpr uint32 N = TCustomBinding<T, CustomBinding>::N;

	explicit TScopedStructBinding()	: TScopedStructBinding(IndexBindingId<Ids, T, CustomBinding>()) {}
	explicit TScopedStructBinding(FSplitStructId Both) : TScopedStructBinding(Both, TCustomSpecifier<Ids, N>(Runtime::GetPredeclarations())) {}
	
	TScopedStructBinding(FSplitStructId Both, TCustomSpecifier<Ids, N>&& Init)
	: FSplitStructId(Both)
	, TCustomBinding<T, CustomBinding>(/* out */ Init)
	{
		BindCustomStruct<Runtime>(Both, *this, Init);
	}

	~TScopedStructBinding()
	{
		Runtime::GetCustoms().DropStruct(BindId);
	}
};

// Specialization for schemabound structs
template<class T, class Runtime>
struct TScopedStructBinding<T, Runtime, void> : FSplitStructId
{
	using Ids = typename Runtime::Ids;

	explicit TScopedStructBinding() : TScopedStructBinding(IndexStruct<Ids, T>()) {}
	explicit TScopedStructBinding(FSplitStructId Both)
	: FSplitStructId(Both)
	{
		if constexpr (StaticArray<T>)
		{
			BindNativeArray<T, Runtime>(/* out */ Runtime::GetSchemas(), Both);
		}
		else
		{
			BindNativeStruct<CttiOf<T>, Runtime>(/* out */ Runtime::GetSchemas(), Both, TOccupancyOf<T>::Value);
		}
	}

	~TScopedStructBinding()
	{
		Runtime::GetSchemas().DropStruct(BindId);
	}
};

template<Enumeration Enum, EEnumMode Mode, class Runtime>
struct TScopedEnumDeclaration
{
	using Ids = typename Runtime::Ids;

	FEnumId Id;
	TScopedEnumDeclaration() : Id(DeclareNativeEnum<Enum, Mode, Ids>(Runtime::GetEnums(), LeafWidth<sizeof(Enum)>)) {}
	~TScopedEnumDeclaration() { Runtime::GetEnums().Drop(Id); }
};

template<class Struct, typename CustomBinding, class Runtime>
FSplitStructId BindCustomStructOnce()
{
	static TScopedStructBinding<Struct, Runtime, CustomBinding> Instance;
	return Instance;
}

////////////////////////////////////////////////////////////////////////////////////////////////

inline constexpr FMemberBindType DefaultStructBindType = FMemberBindType(FStructType{EMemberKind::Struct, /* IsDynamic */ 0, /* IsSuper */ 0});
inline constexpr FMemberBindType SuperStructBindType = FMemberBindType(FStructType{EMemberKind::Struct, /* IsDynamic */ 0, /* IsSuper */ 1});

inline FMemberBindType BindInnerStruct(FOptionalInnerId& OutBindId, FMemberSpec& OutSpec, FSplitStructId Both)
{
	OutBindId = FInnerId(Both.BindId);
	OutSpec = FMemberSpec(Both.DeclId);
	return DefaultStructBindType;
}

inline FMemberBindType BindInnerLeaf(FOptionalInnerId& OutId, FMemberSpec& OutSpec, FUnpackedLeafType Leaf, FOptionalEnumId Id)
{
	OutId = ToOptionalInner(Id);
	OutSpec = FMemberSpec(Leaf, Id);
	return FMemberBindType(Leaf);
}

template<typename Struct, class Ids>
FMemberBindType GetInnermostBindType(FOptionalInnerId& OutBindId, FMemberSpec& OutSpec)
{
	return BindInnerStruct(OutBindId, OutSpec, GetStructId<Ids, Struct>());
}

template<Arithmetic Type, class Ids>
FMemberBindType GetInnermostBindType(FOptionalInnerId& OutId, FMemberSpec& OutSpec)
{
	return BindInnerLeaf(OutId, OutSpec, ReflectArithmetic<Type>, NoId);
}

template<EnumLeaf Enum, class Ids>
FMemberBindType GetInnermostBindType(FOptionalInnerId& OutId, FMemberSpec& OutSpec)
{
	return BindInnerLeaf(OutId, OutSpec, ReflectEnum<Enum>, GetEnumId<Ids, Enum>());
}

template<typename Type, class Runtime>
FMemberBindType BindInnermostType(FOptionalInnerId& OutId, FMemberSpec& OutSpec)
{
	using Ids = typename Runtime::Ids;
	if constexpr (LeafType<Type>)
	{
		return GetInnermostBindType<Type, Ids>(OutId, OutSpec);
	}
	else if constexpr (StaticArray<Type>)
	{
		static TScopedStructBinding<Type, Runtime, void> ArrayBinding;
		return BindInnerStruct(OutId, OutSpec, ArrayBinding);
	}
	else
	{
		using CustomBinding = typename Runtime::template CustomBindings<Type>::Type;
		if constexpr (std::is_void_v<CustomBinding>)
		{
			return GetInnermostBindType<Type, Ids>(OutId, OutSpec);
		}
		else if constexpr (TExternallyBound<Type, Runtime>::value)
		{
			const FSplitStructId Both = GetStructId<Ids, Type>();
			check(Runtime::GetCustoms().FindStruct(Both.BindId) != nullptr);
			return BindInnerStruct(OutId, OutSpec, Both);
		}
		else
		{
			return BindInnerStruct(OutId, OutSpec, BindCustomStructOnce<Type, CustomBinding, Runtime>());
		}
	}
}

template<typename RangeBinding>
constexpr uint32 CountRangeBindings()
{
	using InnerBinding = RangeBind<typename RangeBinding::ItemType>;
	return 1 + CountRangeBindings<InnerBinding>();
}

template<>
constexpr uint32 CountRangeBindings<void>()
{
	return 0;
}

template<typename RangeBinding, uint32 NestLevel>
struct TInnermostType
{
	using InnerType = typename RangeBinding::ItemType;
	using Type = TInnermostType<RangeBind<InnerType>, NestLevel - 1>::Type;
};

template<typename RangeBinding>
struct TInnermostType<RangeBinding, 1>
{
	using Type = typename RangeBinding::ItemType;
};

template<class RangeBinding>	inline constexpr bool bIsUniRangeBinding = false;
template<class UniBinding>		inline constexpr bool bIsUniRangeBinding<TUniRangeBinding<UniBinding>> = true;

template<typename RangeBinding, typename Ids, uint32 N>
TConstArrayView<FRangeBinding> GetRangeBindings() requires (N > 0)
{
	static_assert(RangeSizeOf(typename RangeBinding::SizeType{}) != ESizeType::Uni || bIsUniRangeBinding<RangeBinding>,
		"Uni ranges must be bound via TUniRangeBinding, loading relies on it to retain their item");

#pragma pack(push, 8)
	struct FOnce
	{
		FOnce(FAnsiStringView RangeBindName)
		: Instance(Ids::IndexTypename(RangeBindName))
		, Binding(Instance, RangeSizeOf(typename RangeBinding::SizeType{}))
		{}
		RangeBinding Instance;
		FRangeBinding Binding;
	};
#pragma pack(pop)

	if constexpr (N == 1)
	{
		alignas(alignof(RangeBinding)) static FOnce Static(ToAnsiView(RangeBinding::RangeBindName));
		return MakeArrayView(&Static.Binding, N);
	}
	else
	{
		using InnerType = typename RangeBinding::ItemType;
		using InnerRangeBinding = RangeBind<InnerType>;

		struct FNestedOnce : FOnce
		{
			FNestedOnce()
			: FOnce(ToAnsiView(InnerRangeBinding::RangeBindName))
			{
				FMemory::Memcpy(NestedBindings, GetRangeBindings<InnerRangeBinding, Ids,  N - 1>().GetData(), sizeof(NestedBindings));
			}
			
			uint8 NestedBindings[sizeof(FRangeBinding) * (N - 1)] = {};
		};
		static_assert(std::is_trivially_destructible_v<FRangeBinding>);
		static_assert(offsetof(FNestedOnce, Binding) + sizeof(FRangeBinding) == offsetof(FNestedOnce, NestedBindings));	

		alignas(alignof(RangeBinding)) static FNestedOnce Static;
		return MakeArrayView(&Static.Binding, N);
	}
}

template<LeafType Type, class Runtime>
FMemberBinding BindMember(int64 Offset, FMemberSpec& OutSpec)
{
	FMemberBinding Out(Offset);
	Out.InnermostType = BindInnermostType<Type, Runtime>(Out.InnermostId, OutSpec);
	return Out;
}

template<StaticArray Array, class Runtime>
FMemberBinding BindMember(int64 Offset, FMemberSpec& OutSpec)
{
	FMemberBinding Out(Offset);
	Out.InnermostType = BindInnermostType<Array, Runtime>(Out.InnermostId, OutSpec);
	return Out;
}

template<typename Type, class Runtime>
FMemberBinding BindMember(int64 Offset, FMemberSpec& OutSpec)
{
	using Ids = typename Runtime::Ids;
	using CustomBinding = typename Runtime::template CustomBindings<Type>::Type;
	using RangeBinding = RangeBind<Type>;

	FMemberBinding Out(Offset);
	if constexpr (!std::is_void_v<CustomBinding>)
	{
		Out.InnermostType = BindInnermostType<Type, Runtime>(Out.InnermostId, OutSpec);
	}
	else if constexpr (!std::is_void_v<RangeBinding>)
	{
		constexpr uint32 NumRangeBindings = CountRangeBindings<RangeBinding>();
		using InnermostType = typename TInnermostType<RangeBinding, NumRangeBindings>::Type;

		Out.RangeBindings = GetRangeBindings<RangeBinding, Ids, NumRangeBindings>();
		Out.InnermostType = BindInnermostType<InnermostType, Runtime>(Out.InnermostId, OutSpec);

		for (FRangeBinding Range : Out.RangeBindings)
		{
			OutSpec.RangeWrap(Range.GetSizeType());
		}
	}
	else
	{
		Out.InnermostType = BindInnermostType<Type, Runtime>(Out.InnermostId, OutSpec);
	}
	
	return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////

template<Enumeration Enum, EEnumMode Mode, class Ids>
FEnumId DeclareNativeEnum(FEnumDeclarations& Out, ELeafWidth Width)
{
	using Ctti = CttiOf<Enum>;
	// Never sign extend negative enum constant values of width B8, B16 and B32
	using UnsignedUnderlyingType = std::make_unsigned_t<std::underlying_type_t<typename Ctti::Type>>;

	FType Type = IndexEnumName<Ids, Enum>();
	FEnumId Id = Ids::IndexEnum(Type);
	FEnumerator Enumerators[Ctti::NumEnumerators];
	for (FEnumerator& Enumerator : Enumerators)
	{
		Enumerator.Name = Ids::IndexName(ToAnsiView(Ctti::Names[&Enumerator - Enumerators]));
		Enumerator.Constant = static_cast<uint64>(static_cast<UnsignedUnderlyingType>(Ctti::Constants[&Enumerator - Enumerators]));
	}
	Out.Declare(Id, Type, Mode, Width, Enumerators, EEnumAliases::Fail);

	return Id;
}

////////////////////////////////////////////////////////////////////////////////////////////////

inline FDeclId GetDeclId(FDualStructId Id) { return Id; }
inline FDeclId GetDeclId(FSplitStructId Id) { return Id.DeclId; }

template<class Ctti, class Runtime>
void BindNativeStruct(FSchemaBindings& Out, FSplitStructId Both, EMemberPresence Occupancy)
{
	using Ids = Runtime::Ids;
	using SuperType = typename Ctti::Super;
	FOptionalDeclId SuperId;
	if constexpr (!std::is_void_v<SuperType>)
	{
		SuperId = GetDeclId(GetStructId<Ids, SuperType>());
	}

	if constexpr (Ctti::NumVars) // Temp workaround til MakeArrayView handles zero-sized arrays
	{
		FMemberId MemberNames[Ctti::NumVars];
		FMemberSpec MemberTypes[Ctti::NumVars];
		FMemberBinding MemberBindings[Ctti::NumVars];
		ForEachVar<Ctti>([&]<class Var>()
		{
			MemberNames[Var::Index] = Ids::IndexMember(Var::Name);
			FMemberSpec& OutSpec = MemberTypes[Var::Index];
			MemberBindings[Var::Index] = BindMember<typename Var::Type, Runtime>(Var::Offset, OutSpec);
		});
	
		const FStructSpec Spec = { Both.DeclId, SuperId, /* no CTTI version yet */ 0, Occupancy, MemberNames, MemberTypes };
		Out.BindStruct(Both.BindId, MemberBindings, Spec);
	}
	else
	{
		const FStructSpec Spec = { Both.DeclId, SuperId, /* no CTTI version yet */ 0, Occupancy, {}, {} };
		Out.BindStruct(Both.BindId, {}, Spec);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////

template<StaticArray Array, class Runtime>
void BindNativeArray(FSchemaBindings& Out, FSplitStructId Both)
{
	using Binding = StaticArrayBind<Array>;
	using T = typename Binding::ElementType;
	static constexpr uint64 N = Binding::Extent;
	static_assert(N);
	static_assert(N <= 0xFFFF, "Binding large static array as single range member not implemented yet");

	// Make N identical specs and bindings
	using Alloc = std::conditional_t<(N>256), FDefaultAllocator, TFixedAllocator<N>>;
	TArray<FMemberSpec, Alloc> MemberSpecs;	
	TArray<FMemberBinding, Alloc> MemberBindings;
	FMemberSpec ElementSpec;
	FMemberBinding ElementBinding = BindMember<T, Runtime>(/* offset */ 0, ElementSpec);
	MemberSpecs.Init(ElementSpec, N);
	MemberBindings.Init(ElementBinding, N);
	
	// Space out bindings, TStaticArray elements with explicit alignment are padded
	static_assert(sizeof(Array) % N == 0);
	for (int32 I = 1; I < N; ++I)
	{
		MemberBindings[I].Offset = I * (sizeof(Array) / N);
	}
	
	// IndexNumerals after BindMember since the returned range isn't stable
	const FStructSpec Spec = { Both.DeclId, NoId, 0, EMemberPresence::AllowSparse, Runtime::Ids::IndexNumerals(N), MemberSpecs };
	Out.BindStruct(Both.BindId, MemberBindings, Spec);
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FAuxMember
{
	FMemberId			Name;
	FMemberBinding		Binding;
	FMemberSpec			Spec;
};

template<class Ctti, class Runtime>
TStaticArray<FAuxMember, Ctti::NumVars> BindAuxMembers()
{
	static_assert(std::is_void_v<typename Ctti::Super>, "Inheritance support unimplemented");

	TStaticArray<FAuxMember, Ctti::NumVars> Out;
	ForEachVar<Ctti>([&]<class Var>()
	{
		FAuxMember& Aux = Out[Var::Index];
		Aux.Name = Runtime::Ids::IndexMember(Var::Name);
		Aux.Binding = BindMember<typename Var::Type, Runtime>(Var::Offset, /* out */ Aux.Spec);
	});
	return Out;
}

} // namespace Ness
