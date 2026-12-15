// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Async/SharedMutex.h"
#include "Math/UnrealMathUtility.h"

#include <atomic>

#define UE_API NESSCORE_API

namespace Ness
{

class FIndexDataBase
{
	UE_NONCOPYABLE(FIndexDataBase);

protected:
	enum : uint32
	{
		FirstShift	= 6,
		MaxPages	= 32 - FirstShift,
	};
	static_assert(FirstShift > 0 && FirstShift < 32);

							FIndexDataBase() = default;
	UE_API					~FIndexDataBase();
	UE_API void*			Reserve(uint32 Index, SIZE_T ItemSize, uint32 ItemAlignment);
	UE_API void*			Address(uint32 Index, SIZE_T ItemSize) const;

	std::atomic<void*>		Pages[MaxPages] = {};
	std::atomic<uint32>		Count = 0;
};

template<class T>
class TIndexData : public FIndexDataBase
{
public:
							TIndexData() = default;
							~TIndexData() requires std::is_trivially_destructible_v<T> = default;
							~TIndexData();
	uint32					Num() const									{ return Count.load(std::memory_order_acquire); }
	/** @pre Index < Num() */
	T&						At(uint32 Index) const						{ checkSlow(Index < Num()); return *Address(Index); }
	uint32					Add(const T& Value);

private:
	T*						Address(uint32 Index) const					{ return static_cast<T*>(FIndexDataBase::Address(Index, sizeof(T))); }
};

struct FIndexTable
{
	static constexpr uint32		EmptySlot = ~0u;

	FIndexTable*				Retired;
	uint32						NumSlots;
	std::atomic<uint32>			Slots[0];

	static UE_API FIndexTable*	Allocate(FIndexTable* Retiree, uint32 Num);
	static UE_API void			FreeChain(FIndexTable* Table);
	void						Insert(uint32 Hash, uint32 Index);
};
static_assert(std::atomic<uint32>::is_always_lock_free);

//////////////////////////////////////////////////////////////////////////

template<class T>
class TIdSet
{
public:
	enum : uint32 { None = FIndexTable::EmptySlot };

							TIdSet() = default;
							~TIdSet();
	uint32					Find(const T& Value) const;
	uint32					FindOrAdd(const T& Value);
	/** @pre Id < Num() */
	const T&				Resolve(uint32 Id) const			{ return Values.At(Id); }
	uint32					Num() const							{ return Values.Num(); }
	bool					Contains(const T& Value) const		{ return Find(Value) != None; }
	void					Trim();

private:
	static uint32			HashOf(const T& Value)				{ return GetTypeHash(Value); }
	uint32					Probe(const FIndexTable& Table, uint32 Hash, const T& Value) const;
	FIndexTable*			Grow(FIndexTable* Retiree, uint32 Num);

	TIndexData<T>			Values;
	std::atomic<FIndexTable*> Table = nullptr;
	::UE::FSharedMutex		WriteLock;

private:
	UE_NONCOPYABLE(TIdSet);
};

} // namespace Ness

#undef UE_API
