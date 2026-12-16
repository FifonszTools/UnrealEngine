// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Pointer, array and string types for data that is packed into one allocation and read in place, see PackedData.h.
// Each holds an address while a value is built. The packer rewrites it as the distance from the pointer to its
// target, so packed data can be read wherever its bytes are.

#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"
#include "Misc/AssertionMacros.h"
#include "Templates/MemoryOps.h"
#include "Templates/UnrealTemplate.h"

#include <type_traits>

/** Where an offset pointer points: an address, or once packed the distance from this object. Zero is null in both. */
class FOffsetPtrBits
{
public:
	bool IsPacked() const { return (Bits & PackedBit) != 0; }

	const void* Resolve() const
	{
		if (IsPacked())
		{
			// The distance is in the low 62 bits, signed
			const int64 Distance = static_cast<int64>(Bits << 2) >> 2;
			return reinterpret_cast<const uint8*>(this) + Distance;
		}
		return reinterpret_cast<const void*>(static_cast<UPTRINT>(Bits));
	}

	void SetAddress(const void* Address)
	{
		Bits = static_cast<uint64>(reinterpret_cast<UPTRINT>(Address));
		check(!IsPacked());
	}

	/** Target is at this object's address plus Distance, which is not zero. */
	void SetPackedDistance(int64 Distance)
	{
		check(Distance != 0);
		Bits = (static_cast<uint64>(Distance) & DistanceMask) | PackedBit;
	}

private:
	// No address has this bit
	static constexpr uint64 PackedBit = 1ull << 63;
	static constexpr uint64 DistanceMask = (1ull << 62) - 1;

	uint64 Bits = 0;
};

/**
 * Owns one T until it is packed. A packed pointer cannot change and frees nothing.
 * A copy of a packed pointer is an ordinary pointer with its own T.
 */
template <typename T>
class TOffsetPtr
{
public:
	TOffsetPtr() = default;

	TOffsetPtr(const TOffsetPtr& Other)
	{
		if (Other)
		{
			Emplace(*Other);
		}
	}

	TOffsetPtr(TOffsetPtr&& Other)
	{
		if (Other.IsPacked())
		{
			Emplace(*Other);
		}
		else
		{
			Bits = Other.Bits;
			Other.Bits = FOffsetPtrBits();
		}
	}

	~TOffsetPtr() { Reset(); }

	TOffsetPtr& operator=(const TOffsetPtr& Other)
	{
		if (this != &Other)
		{
			Reset();
			new (this) TOffsetPtr(Other);
		}
		return *this;
	}

	TOffsetPtr& operator=(TOffsetPtr&& Other)
	{
		if (this != &Other)
		{
			Reset();
			new (this) TOffsetPtr(MoveTemp(Other));
		}
		return *this;
	}

	/** A new T in place of the one it has. */
	template <typename... TArgs>
	T& Emplace(TArgs&&... Args)
	{
		Reset();
		T* Target = new (FMemory::Malloc(sizeof(T), alignof(T))) T(Forward<TArgs>(Args)...);
		Bits.SetAddress(Target);
		return *Target;
	}

	/** Null, and no memory. */
	void Reset()
	{
		if (!IsPacked())
		{
			if (T* Target = Get())
			{
				DestructItem(Target);
				FMemory::Free(Target);
			}
		}
		Bits = FOffsetPtrBits();
	}

	const T* Get() const { return static_cast<const T*>(Bits.Resolve()); }
	T* Get() { return const_cast<T*>(static_cast<const T*>(Bits.Resolve())); }
	const T* operator->() const { return Get(); }
	T* operator->() { return Get(); }
	const T& operator*() const { return *Get(); }
	T& operator*() { return *Get(); }
	explicit operator bool() const { return Get() != nullptr; }

	bool IsPacked() const { return Bits.IsPacked(); }

	/** Both null, or equal values. */
	bool operator==(const TOffsetPtr& Other) const
	{
		const T* Target = Get();
		const T* OtherTarget = Other.Get();
		return (Target == nullptr || OtherTarget == nullptr) ? Target == OtherTarget : *Target == *OtherTarget;
	}

private:
	FOffsetPtrBits Bits;
};

/**
 * A pointer to a T that it does not own. Rare: what it points at is owned by a TOffsetPtr or a TOffsetArray of the
 * same value, or is in the value itself. Packing asserts if it points anywhere else.
 * A copy of a packed pointer holds the address, so it is good for as long as the packed data it was copied from.
 */
template <typename T>
class TOffsetPtrRef
{
public:
	TOffsetPtrRef() = default;
	TOffsetPtrRef(T* Target) { Bits.SetAddress(Target); }
	TOffsetPtrRef(const TOffsetPtrRef& Other) { Bits.SetAddress(Other.Get()); }

	TOffsetPtrRef& operator=(const TOffsetPtrRef& Other)
	{
		Bits.SetAddress(Other.Get());
		return *this;
	}

	T* Get() const { return const_cast<T*>(static_cast<const T*>(Bits.Resolve())); }
	T* operator->() const { return Get(); }
	T& operator*() const { return *Get(); }
	explicit operator bool() const { return Get() != nullptr; }

	bool IsPacked() const { return Bits.IsPacked(); }

	/** The same target. */
	bool operator==(const TOffsetPtrRef& Other) const { return Get() == Other.Get(); }

private:
	FOffsetPtrBits Bits;
};

/** What every TOffsetArray is made of, for the packer. */
struct FOffsetArrayHeader
{
	FOffsetPtrBits Data;
	int32 Num = 0;
	int32 Max = 0;
};

/**
 * An array that owns its items until it is packed. A packed array cannot change and frees nothing.
 * A copy of a packed array is an ordinary array with its own items.
 */
template <typename T>
class TOffsetArray
{
public:
	TOffsetArray() = default;

	TOffsetArray(const TOffsetArray& Other) { Append(Other.GetData(), Other.Num()); }

	TOffsetArray(TOffsetArray&& Other)
	{
		if (Other.IsPacked())
		{
			Append(Other.GetData(), Other.Num());
		}
		else
		{
			Header = Other.Header;
			Other.Header = FOffsetArrayHeader();
		}
	}

	TOffsetArray(TConstArrayView<T> Items) { Append(Items.GetData(), Items.Num()); }

	~TOffsetArray() { Free(); }

	TOffsetArray& operator=(const TOffsetArray& Other)
	{
		if (this != &Other)
		{
			Free();
			Append(Other.GetData(), Other.Num());
		}
		return *this;
	}

	TOffsetArray& operator=(TOffsetArray&& Other)
	{
		if (this != &Other)
		{
			Free();
			new (this) TOffsetArray(MoveTemp(Other));
		}
		return *this;
	}

	int32 Num() const { return Header.Num; }
	bool IsEmpty() const { return Header.Num == 0; }
	bool IsPacked() const { return Header.Data.IsPacked(); }

	const T* GetData() const { return static_cast<const T*>(Header.Data.Resolve()); }
	T* GetData() { return const_cast<T*>(static_cast<const T*>(Header.Data.Resolve())); }

	const T& operator[](int32 Index) const
	{
		check(Index >= 0 && Index < Header.Num);
		return GetData()[Index];
	}

	T& operator[](int32 Index)
	{
		check(Index >= 0 && Index < Header.Num);
		return GetData()[Index];
	}

	const T* begin() const { return GetData(); }
	const T* end() const { return GetData() + Header.Num; }
	T* begin() { return GetData(); }
	T* end() { return GetData() + Header.Num; }

	operator TConstArrayView<T>() const { return TConstArrayView<T>(GetData(), Header.Num); }

	void Reserve(int32 NewMax)
	{
		check(!IsPacked());
		if (NewMax > Header.Max)
		{
			// Items are moved as bytes, as by TArray
			Header.Data.SetAddress(FMemory::Realloc(GetData(), static_cast<SIZE_T>(NewMax) * sizeof(T), alignof(T)));
			Header.Max = NewMax;
		}
	}

	template <typename... TArgs>
	T& Emplace(TArgs&&... Args)
	{
		if (Header.Num == Header.Max)
		{
			Reserve(Header.Max == 0 ? 4 : Header.Max * 2);
		}
		return *new (GetData() + Header.Num++) T(Forward<TArgs>(Args)...);
	}

	T& Add(const T& Item) { return Emplace(Item); }
	T& Add(T&& Item) { return Emplace(MoveTemp(Item)); }

	void Append(const T* Items, int32 Count)
	{
		if (Count > 0)
		{
			Reserve(Header.Num + Count);
			ConstructItems<T>(GetData() + Header.Num, Items, Count);
			Header.Num += Count;
		}
	}

	/** No items and no memory. */
	void Empty()
	{
		Free();
	}

	bool operator==(const TOffsetArray& Other) const
	{
		if (Header.Num != Other.Header.Num)
		{
			return false;
		}
		for (int32 Index = 0; Index < Header.Num; ++Index)
		{
			if (!(GetData()[Index] == Other.GetData()[Index]))
			{
				return false;
			}
		}
		return true;
	}

private:
	void Free()
	{
		if (!IsPacked())
		{
			DestructItems(GetData(), Header.Num);
			FMemory::Free(GetData());
		}
		Header = FOffsetArrayHeader();
	}

	FOffsetArrayHeader Header;
};

/** UTF-8 text with no terminator. */
struct FOffsetString
{
	FOffsetString() = default;

	FOffsetString(FUtf8StringView InText)
	{
		Text.Append(InText.GetData(), InText.Len());
	}

	FUtf8StringView ToView() const { return FUtf8StringView(Text.GetData(), Text.Num()); }

	bool operator==(const FOffsetString& Other) const { return Text == Other.Text; }

	TOffsetArray<UTF8CHAR> Text;
};

static_assert(sizeof(TOffsetPtr<int32>) == sizeof(FOffsetPtrBits) && sizeof(FOffsetPtrBits) == 8);
static_assert(sizeof(TOffsetPtrRef<int32>) == sizeof(FOffsetPtrBits));
static_assert(sizeof(TOffsetArray<int32>) == sizeof(FOffsetArrayHeader) && sizeof(FOffsetArrayHeader) == 16);
static_assert(sizeof(FOffsetString) == sizeof(FOffsetArrayHeader));

template <typename T>
inline constexpr bool TIsOffsetPtr = false;

template <typename T>
inline constexpr bool TIsOffsetPtr<TOffsetPtr<T>> = true;

template <typename T>
inline constexpr bool TIsOffsetPtrRef = false;

template <typename T>
inline constexpr bool TIsOffsetPtrRef<TOffsetPtrRef<T>> = true;

template <typename T>
inline constexpr bool TIsOffsetArray = false;

template <typename T>
inline constexpr bool TIsOffsetArray<TOffsetArray<T>> = true;

/** The T of a TOffsetPtr<T>, a TOffsetPtrRef<T> or a TOffsetArray<T>. */
template <typename T>
struct TOffsetTarget;

template <typename T>
struct TOffsetTarget<TOffsetPtr<T>>
{
	using Type = T;
};

template <typename T>
struct TOffsetTarget<TOffsetPtrRef<T>>
{
	using Type = T;
};

template <typename T>
struct TOffsetTarget<TOffsetArray<T>>
{
	using Type = T;
};
