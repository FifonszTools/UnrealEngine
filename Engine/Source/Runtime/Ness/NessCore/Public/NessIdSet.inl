// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessIdSet.h"
#include "Async/UniqueLock.h"

namespace Ness
{

template <typename T>
TIndexData<T>::~TIndexData()
{
	static_assert(!std::is_trivially_destructible_v<T>);

	for (uint32 Index = 0, N = Num(); Index < N; ++Index)
	{
		DestructItem(&At(Index));
	}
}

template <typename T>
uint32 TIndexData<T>::Add(const T& Value)
{
	uint32 Index = Count.load(std::memory_order_relaxed);
	T* Dest = static_cast<T*>(Reserve(Index, sizeof(T), alignof(T)));
	new (Dest) T(Value);
	Count.store(Index + 1, std::memory_order_release);
	return Index;
}

//////////////////////////////////////////////////////////////////////////

inline void FIndexTable::Insert(uint32 Hash, uint32 Index)
{
	uint32 Mask = NumSlots - 1;
	uint32 Slot = Hash & Mask;
	while (Slots[Slot].load(std::memory_order_relaxed) != EmptySlot)
	{
		Slot = (Slot + 1) & Mask;
	}
	Slots[Slot].store(Index, std::memory_order_release);
}

//////////////////////////////////////////////////////////////////////////

template <typename T>
TIdSet<T>::~TIdSet()
{
	FIndexTable::FreeChain(Table.load(std::memory_order_relaxed));
}

template <typename T>
uint32 TIdSet<T>::Find(const T& Value) const
{
	uint32 Hash = HashOf(Value);
	const FIndexTable* Current = Table.load(std::memory_order_acquire);
	return Current ? Probe(*Current, Hash, Value) : None;
}

template <typename T>
uint32 TIdSet<T>::FindOrAdd(const T& Value)
{
	uint32 Hash = HashOf(Value);

	if (const FIndexTable* Current = Table.load(std::memory_order_acquire))
	{
		if (uint32 Found = Probe(*Current, Hash, Value); Found != None)
		{
			return Found;
		}
	}

	::UE::TUniqueLock Lock(WriteLock);

	// Someone else might have added the value
	FIndexTable* Current = Table.load(std::memory_order_relaxed);
	if (Current)
	{
		if (uint32 Found = Probe(*Current, Hash, Value); Found != None)
		{
			return Found;
		}
	}

	uint32 Index = Values.Add(Value);
	if (!Current || (Index + 1) * 2 > Current->NumSlots)
	{
		Current = Grow(Current, Index);
	}

	Current->Insert(Hash, Index);
	return Index;
}

template <typename T>
void TIdSet<T>::Trim()
{
	if (FIndexTable* Current = Table.load(std::memory_order_relaxed))
	{
		FIndexTable::FreeChain(Current->Retired);
		Current->Retired = nullptr;
	}
}

template <typename T>
uint32 TIdSet<T>::Probe(const FIndexTable& Current, uint32 Hash, const T& Value) const
{
	uint32 Mask = Current.NumSlots - 1;
	for (uint32 Slot = Hash & Mask;; Slot = (Slot + 1) & Mask)
	{
		uint32 Index = Current.Slots[Slot].load(std::memory_order_acquire);
		if (Index == None || Values.At(Index) == Value)
		{
			return Index;
		}
	}
}

template <typename T>
FIndexTable* TIdSet<T>::Grow(FIndexTable* Retiree, uint32 Num)
{
	FIndexTable* New = FIndexTable::Allocate(Retiree, Num);

	for (uint32 Index = 0; Index < Num; ++Index)
	{
		New->Insert(HashOf(Values.At(Index)), Index);
	}

	Table.store(New, std::memory_order_release);
	return New;
}

} // namespace Ness
