// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessSpecify.h"
#include "NessSplitTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include <array>

namespace Ness
{

class FPredeclarations;

// Works around C++'s lack of templated nullary constructors
template<class Ids>
struct TInit {};

using InnerStructArray = TArray<FInnerStruct, TInlineAllocator<8>>;

// @see TCustomInit
struct FCustomInit
{
	UE_NONCOPYABLE(FCustomInit);
	explicit FCustomInit(FPredeclarations& InPredeclarations) : Predeclarations(InPredeclarations) {}

	InnerStructArray				LoweredInners;
	FPredeclarations&				Predeclarations;

	// Only needed for inner structs that might get type-erased/lowered
	void RegisterInnerStruct(FSplitStructId InnerId, TConstArrayView<FMemberId> Names)
	{
		if (InnerId.IsLowered())
		{
			for (FMemberId Name : Names)
			{
				LoweredInners.Add({Name, InnerId.BindId});
			}
		}
	}
};

// Helps custom binding constructors create ids and register types that might get type-erased 
template<class Ids>
struct TCustomInit : FCustomInit, TInit<Ids>
{
	using FCustomInit::FCustomInit;
};

// Constructor API for static custom bindings to create ids, register type-erased inner structs
// and specify member types, inheritance and version 
template<class Ids, uint32 N>
struct TCustomSpecifier : TCustomInit<Ids>
{
	using TCustomInit<Ids>::TCustomInit;

	FOptionalDeclId					Super;
	uint16							Version = 0;
	std::array<FMemberSpec, N>		Members;

	template <typename... Ts>
    void SetMembers(Ts&&... Specs) requires (N == sizeof...(Specs))
    {
		FMemberSpec* It = Members.data();
		((*It++ = FMemberSpec(Forward<Ts>(Specs))), ...);
    }

	void FillMembers(FMemberSpec Same)
	{
		for (FMemberSpec& Member : Members)
		{
			Member = Same;
		}
	}
};

} // namespace Ness