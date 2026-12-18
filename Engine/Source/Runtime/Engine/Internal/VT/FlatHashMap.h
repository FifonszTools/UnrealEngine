// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/HashTable.h"
#include "HAL/PlatformMisc.h"
#include "Math/UnrealMathUtility.h"
#include <type_traits>

/**
 * Key functions for TFlatHashMap with an integer key.
 * InEmptyKey marks an empty slot and must never be added.
 */
template <typename InKeyType, InKeyType InEmptyKey>
struct TFlatHashMapIntegerKeyFuncs
{
	using KeyType = InKeyType;

	static constexpr KeyType GetEmptyKey()
	{
		return InEmptyKey;
	}

	static uint32 GetKeyHash(KeyType InKey)
	{
		if constexpr (sizeof(KeyType) > 4)
		{
			return (uint32)MurmurFinalize64((uint64)InKey);
		}
		else
		{
			return MurmurFinalize32((uint32)InKey);
		}
	}
};

/**
 * A 64 bit key stored as two 32 bit halves, so a slot with a 32 bit value packs into 12 bytes instead of 16.
 */
struct FFlatHashMapKey64
{
	uint32 Low = 0u;
	uint32 High = 0u;

	FFlatHashMapKey64() = default;
	explicit FFlatHashMapKey64(uint64 InValue) : Low((uint32)InValue), High((uint32)(InValue >> 32)) {}

	uint64 Get() const { return ((uint64)High << 32) | Low; }
	bool operator==(FFlatHashMapKey64 const& InOther) const { return Low == InOther.Low && High == InOther.High; }
	bool operator!=(FFlatHashMapKey64 const& InOther) const { return !(*this == InOther); }
};

/** Key functions for FFlatHashMapKey64. Zero is the empty key. */
struct FFlatHashMapKey64Funcs
{
	using KeyType = FFlatHashMapKey64;

	static FFlatHashMapKey64 GetEmptyKey()
	{
		return FFlatHashMapKey64();
	}

	static uint32 GetKeyHash(FFlatHashMapKey64 const& InKey)
	{
		return (uint32)MurmurFinalize64(InKey.Get());
	}
};

/**
 * A hash map from a small packed key to a small value, with each key and its value stored together in one flat array of slots.
 * A lookup that hits usually reads one cache line, where a chained hash (FHashTable) or a split layout (TRobinHoodHashMap) reads two or more.
 *
 * Open addressing with linear probing. A key sits in its home slot (hash & mask) or in a later one, with no empty slot in between.
 * Lookup walks forward from the home slot to the key or to the first empty slot. Remove uses backward shift deletion, so there are no tombstones.
 * The table is kept at most three quarters full, so every walk ends on an empty slot.
 *
 * Keys and values must be trivially copyable. Duplicate keys are not allowed. Not thread safe.
 */
template <typename InKeyType, typename InValueType, typename InKeyFuncs = TFlatHashMapIntegerKeyFuncs<InKeyType, (InKeyType)~0ull>>
class TFlatHashMap
{
public:
	using KeyType = InKeyType;
	using ValueType = InValueType;
	using KeyFuncs = InKeyFuncs;

	static_assert(std::is_trivially_copyable_v<KeyType> && std::is_trivially_copyable_v<ValueType>, "TFlatHashMap stores keys and values by copy");

	/** Smallest number of slots, also the number of slots before the first Add. */
	static constexpr uint32 MinNumSlots = 16u;

	TFlatHashMap()
	{
		Rebuild(MinNumSlots, false);
	}

	/** Removes every key and sizes the table so that InExpectedNum keys fit without growing. */
	void Reset(uint32 InExpectedNum)
	{
		Rebuild(GetNumSlotsFor(InExpectedNum), false);
		MinSlotsToKeep = (uint32)Slots.Num();
	}

	/** Returns the value for InKey, or null if it is not in the map. */
	ValueType const* Find(KeyType const& InKey) const
	{
		checkSlow(InKey != KeyFuncs::GetEmptyKey());
		FSlot const* RESTRICT SlotData = Slots.GetData();
		for (uint32 SlotIndex = KeyFuncs::GetKeyHash(InKey) & SlotMask; ; SlotIndex = (SlotIndex + 1u) & SlotMask)
		{
			FSlot const& Slot = SlotData[SlotIndex];
			if (Slot.Key == InKey)
			{
				return &Slot.Value;
			}
			if (Slot.Key == KeyFuncs::GetEmptyKey())
			{
				return nullptr;
			}
		}
	}

	/** Starts loading the cache line a Find for InKey reads first, without waiting for it. */
	void Prefetch(KeyType const& InKey) const
	{
		FPlatformMisc::Prefetch(Slots.GetData() + (KeyFuncs::GetKeyHash(InKey) & SlotMask));
	}

	/** Adds a key that is not in the map yet. Doubles the table first if it would be more than three quarters full. */
	void Add(const KeyType InKey, const ValueType InValue)
	{
		check(InKey != KeyFuncs::GetEmptyKey());
		checkSlow(Find(InKey) == nullptr);
		if ((NumKeys + 1u) * 4u > (SlotMask + 1u) * 3u)
		{
			Rebuild((SlotMask + 1u) * 2u, true);
		}
		InsertNew(InKey, InValue);
		++NumKeys;
	}

	/** Removes a key. Returns false if it was not in the map. */
	bool Remove(KeyType const& InKey)
	{
		check(InKey != KeyFuncs::GetEmptyKey());
		uint32 HoleIndex = KeyFuncs::GetKeyHash(InKey) & SlotMask;
		while (Slots[HoleIndex].Key != InKey)
		{
			if (Slots[HoleIndex].Key == KeyFuncs::GetEmptyKey())
			{
				return false;
			}
			HoleIndex = (HoleIndex + 1u) & SlotMask;
		}

		// Backward shift deletion. A later key of the same run moves into the hole when the hole is not before its home slot,
		// and its old slot becomes the hole. This keeps every key reachable from its home slot without a gap.
		for (uint32 SlotIndex = (HoleIndex + 1u) & SlotMask; Slots[SlotIndex].Key != KeyFuncs::GetEmptyKey(); SlotIndex = (SlotIndex + 1u) & SlotMask)
		{
			const uint32 HomeIndex = KeyFuncs::GetKeyHash(Slots[SlotIndex].Key) & SlotMask;
			const uint32 DistanceFromHome = (SlotIndex - HomeIndex) & SlotMask;
			const uint32 DistanceFromHole = (SlotIndex - HoleIndex) & SlotMask;
			if (DistanceFromHome >= DistanceFromHole)
			{
				Slots[HoleIndex] = Slots[SlotIndex];
				HoleIndex = SlotIndex;
			}
		}
		Slots[HoleIndex] = FSlot();
		--NumKeys;
		return true;
	}

	/** Halves the table while it is less than an eighth full, down to the size given to Reset. Call at a quiet point, not after every Remove. */
	void Shrink()
	{
		uint32 NumSlots = SlotMask + 1u;
		while (NumSlots > MinSlotsToKeep && NumKeys * 8u < NumSlots)
		{
			NumSlots /= 2u;
		}
		if (NumSlots != SlotMask + 1u)
		{
			Rebuild(NumSlots, true);
		}
	}

	uint32 Num() const
	{
		return NumKeys;
	}

	uint32 GetNumSlots() const
	{
		return SlotMask + 1u;
	}

	SIZE_T GetAllocatedSize() const
	{
		return Slots.GetAllocatedSize();
	}

private:
	struct FSlot
	{
		KeyType Key = KeyFuncs::GetEmptyKey();
		ValueType Value{};
	};

	static uint32 GetNumSlotsFor(uint32 InNumKeys)
	{
		return FMath::Max(MinNumSlots, FMath::RoundUpToPowerOfTwo(InNumKeys + InNumKeys / 3u + 1u));
	}

	void InsertNew(KeyType const& InKey, ValueType const& InValue)
	{
		uint32 SlotIndex = KeyFuncs::GetKeyHash(InKey) & SlotMask;
		while (Slots[SlotIndex].Key != KeyFuncs::GetEmptyKey())
		{
			SlotIndex = (SlotIndex + 1u) & SlotMask;
		}
		Slots[SlotIndex].Key = InKey;
		Slots[SlotIndex].Value = InValue;
	}

	void Rebuild(uint32 InNumSlots, bool bInKeepKeys)
	{
		check(FMath::IsPowerOfTwo(InNumSlots));
		TArray<FSlot> OldSlots = MoveTemp(Slots);
		Slots.Init(FSlot(), InNumSlots);
		SlotMask = InNumSlots - 1u;
		if (!bInKeepKeys)
		{
			NumKeys = 0u;
			return;
		}
		for (FSlot const& OldSlot : OldSlots)
		{
			if (OldSlot.Key != KeyFuncs::GetEmptyKey())
			{
				InsertNew(OldSlot.Key, OldSlot.Value);
			}
		}
	}

	TArray<FSlot> Slots;
	uint32 SlotMask = 0u;
	uint32 NumKeys = 0u;
	uint32 MinSlotsToKeep = MinNumSlots;
};
