// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseNessBindings.h"
#include "VerseRuntimeType.h"

namespace Ness::UE
{

// IDs for the Verse runtime type descriptors (::UE::Verse::FRuntimeType)
struct FVerseRuntimeTypeIds
{
	using EKind = ::UE::Verse::FRuntimeType::EKind;

	explicit FVerseRuntimeTypeIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names);

	// Type kinds with type parameters. Their descriptors are saved as one named struct each, whose
	// members carry the parameters. The other kinds are irreducible and saved as an enumerator.
	static constexpr EKind FirstParametricKind = EKind::Option;
	static constexpr EKind LastParametricKind = EKind::Enumeration;
	static constexpr uint32 NumParametricKinds = static_cast<uint32>(LastParametricKind) - static_cast<uint32>(FirstParametricKind) + 1;

	// Saved in place of a kind for a null value, which has no type
	static constexpr EKind NullKind = static_cast<EKind>(0xFF);

	FEnumId			KindEnum;						// FRuntimeType::EKind and NullKind
	FDualStructId	Parametric[NumParametricKinds];	// Indexed by ParametricIndex()

	// A descriptor is saved under one of two member names, as an enumerator or as a dynamic struct
	FMemberId		Kind;		// Alternative to Type
	FMemberId		KeyKind;	// Alternative to Key
	FMemberId		ValueKind;	// Alternative to Value

	static constexpr bool IsParametric(EKind InKind)
	{
		return InKind >= FirstParametricKind && InKind <= LastParametricKind;
	}

	static constexpr uint32 ParametricIndex(EKind InKind)
	{
		return static_cast<uint32>(InKind) - static_cast<uint32>(FirstParametricKind);
	}

	// The named struct id that the descriptor of a parametric type kind is saved as
	FDualStructId DescriptorId(EKind InKind) const
	{
		check(IsParametric(InKind));
		return Parametric[ParametricIndex(InKind)];
	}
};

// IDs for the members and wrapper structs that dynamic values are saved with
struct FVerseValueWrapperIds
{
	explicit FVerseValueWrapperIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names);

	FDualStructId Items;			// { Items: [<item>] } - array and map payloads
	FDualStructId MapPair;			// { Key: <payload>, Value: <payload> }

	// Sole member of a value whose kind is saved as a leaf
	FMemberId Logic;
	FMemberId Float;
	FMemberId Char8;
	FMemberId Char32;
	FMemberId Int64;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Saves a ::UE::Verse::FRuntimeType* of a parametric kind as one struct per kind: the saved struct
// id - a stable schema name - identifies the kind, and the members carry the kind's parameters.
// Option, reference, array, map and tuple kinds save nested descriptors, and struct/enum kinds save
// a UScriptStruct/UEnum reference. A nested descriptor is either an enumerator, for an irreducible
// kind, or another such struct. Loading resolves descriptors back through the interning
// FRuntimeTypeX::Get() factories, which create types on demand, so no type needs to exist before load.
struct FRuntimeTypeKindBinding final : ICustomBinding
{
	FRuntimeTypeKindBinding(::UE::Verse::FRuntimeType::EKind InKind, const FVerseRuntimeTypeIds& InTypeIds) : Kind(InKind), TypeIds(InTypeIds) {}

	const ::UE::Verse::FRuntimeType::EKind Kind;
	const FVerseRuntimeTypeIds& TypeIds;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override;
};

// Composite value payloads (array elements, option values, tuple elements, map pairs) save as
// wrapper structs - the payload type at every depth is fully determined by the outermost value's
// descriptor, so wrappers carry no Type member. One stateless instance is registered under every
// wrapper id only to publish that wrapper's declaration, which FDynamicallyTypedValueBinding
// fetches back from the registry to build and walk the structs directly since raw payload memory
// carries no type info to dispatch a binding on, so no method here is ever invoked.
struct FValueWrapperBinding final : ICustomBinding
{
	virtual void SaveCustom(FMemberBuilder&, const void*, FBaseline, const FSaveContext&) const override	{ unimplemented(); }
	virtual void LoadCustom(void*, FStructLoadView, ECustomLoadMethod) const override						{ unimplemented(); }
	virtual bool DiffCustom(const void*, const void*, const FBindContext&) const override					{ unimplemented(); return false; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FVerseRuntimeTypeBindingScope
{
	const FVerseRuntimeTypeIds& TypeIds;
	const FVerseValueWrapperIds& WrapperIds;

	// Registered under every wrapper id, see FValueWrapperBinding.
	FValueWrapperBinding WrapperBinding;

	// One binding per parametric type kind, registered at that kind's descriptor struct id
	TArray<FRuntimeTypeKindBinding, TFixedAllocator<FVerseRuntimeTypeIds::NumParametricKinds>> KindBindings;

	FDynamicallyTypedValueBinding DynamicallyTypedValueBinding{TypeIds, WrapperIds};

	FVerseRuntimeTypeBindingScope(const FVerseRuntimeTypeIds& InTypeIds, const FVerseValueWrapperIds& InWrapperIds);
	~FVerseRuntimeTypeBindingScope();
};

} // namespace Ness::UE
