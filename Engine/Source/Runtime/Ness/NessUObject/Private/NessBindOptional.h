// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBindContainerHelper.h"

class FProperty;

namespace Ness::UE
{

// Non-intrusive optionals store a bool after the value that tells if it's set

inline const void* GetBoolOptionalItem(const void* Range, uint32 ItemSize)
{
	const uint8 bSet = static_cast<const uint8*>(Range)[ItemSize];
	checkf(bSet <= uint8(true), TEXT("Non-intrusive TOptional::bIsSet should be true or false, but byte at offset %d was %d"), ItemSize, bSet);
	return bSet ? Range : nullptr;
}

inline void SetBoolOptional(void* Range, uint32 ItemSize, bool bSet)
{
	static_cast<uint8*>(Range)[ItemSize] = bSet ? 1 : 0;
}

// Make a set optional that holds a zeroed item
inline void* RecreateBoolOptionalItem(void* Range, uint32 ItemSize)
{
	FMemory::Memzero(Range, ItemSize);
	SetBoolOptional(Range, ItemSize, true);
	return Range;
}

// Optional of a value that is zero-constructed and has no destructor
template<uint32 ItemSize>
struct TTrivialOptionalBinding : IItemRangeBinding
{
	TTrivialOptionalBinding();

	static constexpr uint32	GetItemSize()						{ return ItemSize; }
	static const void*		GetItem(const void* Range)			{ return GetBoolOptionalItem(Range, ItemSize); }
	static void				ResetItem(void* Range)				{ SetBoolOptional(Range, ItemSize, false); }
	static void*			RecreateItem(void* Range, bool&)	{ return RecreateBoolOptionalItem(Range, ItemSize); }
};

class FOptionalBindings
{
	TUniRangeBinding<TTrivialOptionalBinding<1>> Trivial1;
	TUniRangeBinding<TTrivialOptionalBinding<2>> Trivial2;
	TUniRangeBinding<TTrivialOptionalBinding<4>> Trivial4;
	TUniRangeBinding<TTrivialOptionalBinding<8>> Trivial8;
	TUniRangeBinding<TTrivialOptionalBinding<12>> Trivial12;
	TUniRangeBinding<TTrivialOptionalBinding<16>> Trivial16;
	TUniRangeBinding<TTrivialOptionalBinding<24>> Trivial24;
	TUniRangeBinding<TTrivialOptionalBinding<32>> Trivial32;

	// Cached bindings shared per value shape, released when the last bound property unbinds
	using FBindingMap = TMap<FParameterBinding, TUniquePtr<FRefCountedItemRangeBinding>>;
	FBindingMap	Bindings;
	// Kept apart since the value shape doesn't tell if the value has an intrusive unset state
	FBindingMap	IntrusiveBindings;

	FBindingMap& GetBindings(const FProperty* Inner);
	IItemRangeBinding* BindNew(FProperty* Inner, bool& bOutAllocated);

public:
	~FOptionalBindings();

	FRangeBinding Bind(FProperty* Inner, FMemberBinding Key);
	void Unbind(FRangeMemberBinding Member, FProperty* Inner);
};

} // namespace Ness::UE
