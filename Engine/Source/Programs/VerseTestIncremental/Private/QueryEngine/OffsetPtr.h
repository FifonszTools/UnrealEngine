// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Pointer, array and string types for data that is packed into one allocation and read in place, see PackedData.h.
// Each holds an address while a value is built. The packer rewrites it as the distance from the pointer to its
// target, so packed data can be read wherever its bytes are.

#include "Algo/Sort.h"
#include "Algo/StableSort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/MemoryOps.h"
#include "Templates/UnrealTemplate.h"
#include "Traits/IsContiguousContainer.h"

#include "uLang/Common/Text/UTF8String.h"

#include <initializer_list>
#include <type_traits>
#include <utility>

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
			// Not `= FOffsetPtrBits()`, see TOffsetArray::ResetHeader
			Other.Bits.SetAddress(nullptr);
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
		// Not `= FOffsetPtrBits()`, see TOffsetArray::ResetHeader
		Bits.SetAddress(nullptr);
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
class TOffsetRef
{
public:
	TOffsetRef() = default;
	TOffsetRef(T* Target) { Bits.SetAddress(Target); }
	TOffsetRef(const TOffsetRef& Other) { Bits.SetAddress(Other.Get()); }

	TOffsetRef& operator=(const TOffsetRef& Other)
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
	bool operator==(const TOffsetRef& Other) const { return Get() == Other.Get(); }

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
 * The functions it has are those of TArray, with the same meaning.
 */
template <typename T>
class TOffsetArray
{
public:
	using ElementType = T;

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
			Other.ResetHeader();
		}
	}

	/** A copy of each item of a TArray, an array view or a TOffsetArray of another item type. */
	template <typename TRange>
		requires (!std::is_same_v<std::decay_t<TRange>, TOffsetArray> && requires(const TRange& Range) { Range.GetData(); Range.Num(); } && std::is_constructible_v<T, decltype(*std::declval<const TRange&>().GetData())>)
	TOffsetArray(const TRange& Items)
	{
		Append(Items);
	}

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

	TOffsetArray& operator=(std::initializer_list<T> Items)
	{
		Free();
		Append(Items.begin(), static_cast<int32>(Items.size()));
		return *this;
	}

	template <typename TRange>
		requires (!std::is_same_v<std::decay_t<TRange>, TOffsetArray> && requires(const TRange& Range) { Range.GetData(); Range.Num(); } && std::is_constructible_v<T, decltype(*std::declval<const TRange&>().GetData())>)
	TOffsetArray& operator=(const TRange& Items)
	{
		Free();
		Append(Items);
		return *this;
	}

	int32 Num() const { return Header.Num; }
	bool IsEmpty() const { return Header.Num == 0; }
	bool IsPacked() const { return Header.Data.IsPacked(); }
	bool IsValidIndex(int32 Index) const { return Index >= 0 && Index < Header.Num; }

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

	const T& Last(int32 IndexFromTheEnd = 0) const { return (*this)[Header.Num - IndexFromTheEnd - 1]; }
	T& Last(int32 IndexFromTheEnd = 0) { return (*this)[Header.Num - IndexFromTheEnd - 1]; }

	const T* begin() const { return GetData(); }
	const T* end() const { return GetData() + Header.Num; }
	T* begin() { return GetData(); }
	T* end() { return GetData() + Header.Num; }

	operator TConstArrayView<T>() const { return TConstArrayView<T>(GetData(), Header.Num); }

	/** A TArray with a copy of each item. */
	TArray<T> ToArray() const { return TArray<T>(GetData(), Header.Num); }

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
	int32 Emplace(TArgs&&... Args)
	{
		const int32 Index = AddUninitialized();
		new (GetData() + Index) T(Forward<TArgs>(Args)...);
		return Index;
	}

	int32 Add(const T& Item)
	{
		CheckNotOwnItem(&Item);
		return Emplace(Item);
	}

	int32 Add(T&& Item)
	{
		CheckNotOwnItem(&Item);
		return Emplace(MoveTemp(Item));
	}

	int32 AddUninitialized(int32 Count = 1)
	{
		check(!IsPacked() && Count >= 0);
		const int32 Index = Header.Num;
		if (Header.Num + Count > Header.Max)
		{
			Reserve(FMath::Max(Header.Num + Count, Header.Max == 0 ? 4 : Header.Max * 2));
		}
		Header.Num += Count;
		return Index;
	}

	int32 AddDefaulted(int32 Count = 1)
	{
		const int32 Index = AddUninitialized(Count);
		DefaultConstructItems<T>(GetData() + Index, Count);
		return Index;
	}

	T& AddDefaulted_GetRef()
	{
		const int32 Index = AddDefaulted();
		return GetData()[Index];
	}

	/** The index of the item, which is added if the array has no equal one. */
	int32 AddUnique(const T& Item)
	{
		const int32 Index = IndexOfByKey(Item);
		return Index != INDEX_NONE ? Index : Add(Item);
	}

	void Append(const T* Items, int32 Count)
	{
		if (Count > 0)
		{
			const int32 Index = AddUninitialized(Count);
			ConstructItems<T>(GetData() + Index, Items, Count);
		}
	}

	void Append(std::initializer_list<T> Items) { Append(Items.begin(), static_cast<int32>(Items.size())); }

	/** A copy of each item of a TArray, an array view or a TOffsetArray, of this item type or of one an item is made from. */
	template <typename TRange>
		requires (requires(const TRange& Range) { Range.GetData(); Range.Num(); } && std::is_constructible_v<T, decltype(*std::declval<const TRange&>().GetData())>)
	void Append(const TRange& Items)
	{
		const int32 Count = static_cast<int32>(Items.Num());
		if (Count > 0)
		{
			check(static_cast<const void*>(Items.GetData()) != static_cast<const void*>(GetData()));
			const int32 Index = AddUninitialized(Count);
			const auto* Source = Items.GetData();
			T* Dest = GetData() + Index;
			for (int32 ItemIndex = 0; ItemIndex < Count; ++ItemIndex)
			{
				new (Dest + ItemIndex) T(Source[ItemIndex]);
			}
		}
	}

	void InsertDefaulted(int32 Index, int32 Count = 1)
	{
		InsertUninitialized(Index, Count);
		DefaultConstructItems<T>(GetData() + Index, Count);
	}

	void RemoveAt(int32 Index, int32 Count = 1)
	{
		check(!IsPacked() && Count >= 0 && Index >= 0 && Index + Count <= Header.Num);
		DestructItems(GetData() + Index, Count);
		FMemory::Memmove(static_cast<void*>(GetData() + Index), GetData() + Index + Count, static_cast<SIZE_T>(Header.Num - Index - Count) * sizeof(T));
		Header.Num -= Count;
	}

	template <typename TPredicate>
	int32 RemoveAll(TPredicate&& Predicate)
	{
		check(!IsPacked());
		T* Items = GetData();
		int32 NumKept = 0;
		for (int32 Index = 0; Index < Header.Num; ++Index)
		{
			if (Predicate(Items[Index]))
			{
				DestructItem(Items + Index);
			}
			else
			{
				if (NumKept != Index)
				{
					FMemory::Memcpy(static_cast<void*>(Items + NumKept), Items + Index, sizeof(T));
				}
				++NumKept;
			}
		}
		const int32 NumRemoved = Header.Num - NumKept;
		Header.Num = NumKept;
		return NumRemoved;
	}

	/** No items and no memory. */
	void Empty()
	{
		Free();
	}

	void SetNum(int32 NewNum)
	{
		if (NewNum > Header.Num)
		{
			AddDefaulted(NewNum - Header.Num);
		}
		else if (NewNum < Header.Num)
		{
			RemoveAt(NewNum, Header.Num - NewNum);
		}
	}

	/** The index of the first item equal to Item, INDEX_NONE if there is none. */
	template <typename TKey>
	int32 IndexOfByKey(const TKey& Key) const
	{
		const T* Items = GetData();
		for (int32 Index = 0; Index < Header.Num; ++Index)
		{
			if (Items[Index] == Key)
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	template <typename TPredicate>
	int32 IndexOfByPredicate(TPredicate&& Predicate) const
	{
		const T* Items = GetData();
		for (int32 Index = 0; Index < Header.Num; ++Index)
		{
			if (Predicate(Items[Index]))
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	template <typename TPredicate>
	const T* FindByPredicate(TPredicate&& Predicate) const
	{
		const int32 Index = IndexOfByPredicate(Predicate);
		return Index != INDEX_NONE ? GetData() + Index : nullptr;
	}

	template <typename TPredicate>
	T* FindByPredicate(TPredicate&& Predicate)
	{
		const int32 Index = IndexOfByPredicate(Predicate);
		return Index != INDEX_NONE ? GetData() + Index : nullptr;
	}

	template <typename TKey>
	bool Contains(const TKey& Key) const { return IndexOfByKey(Key) != INDEX_NONE; }

	template <typename TPredicate>
	bool ContainsByPredicate(TPredicate&& Predicate) const { return IndexOfByPredicate(Predicate) != INDEX_NONE; }

	template <typename TPredicate>
	void Sort(TPredicate&& Predicate)
	{
		check(!IsPacked());
		Algo::Sort(TArrayView<T>(GetData(), Header.Num), Predicate);
	}

	template <typename TPredicate>
	void StableSort(TPredicate&& Predicate)
	{
		check(!IsPacked());
		Algo::StableSort(TArrayView<T>(GetData(), Header.Num), Predicate);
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
		ResetHeader();
	}

	// Member by member: after `Header = FOffsetArrayHeader()` and a call that is not inlined, code from MSVC 14.50
	// reads the address as still null. MSVC 14.52 does not.
	// TODO: assign a whole header again once the build is on a later toolchain
	void ResetHeader()
	{
		Header.Data.SetAddress(nullptr);
		Header.Num = 0;
		Header.Max = 0;
	}

	// An item of the array cannot be added to it: adding may move the items
	void CheckNotOwnItem(const T* Item) const
	{
		check(Item < GetData() || Item >= GetData() + Header.Max);
	}

	void InsertUninitialized(int32 Index, int32 Count)
	{
		check(Index >= 0 && Index <= Header.Num);
		const int32 NumAfter = Header.Num - Index;
		AddUninitialized(Count);
		FMemory::Memmove(static_cast<void*>(GetData() + Index + Count), GetData() + Index, static_cast<SIZE_T>(NumAfter) * sizeof(T));
	}

	FOffsetArrayHeader Header;
};

template <typename T>
struct TIsContiguousContainer<TOffsetArray<T>>
{
	static constexpr bool Value = true;
};

/**
 * UTF-8 text. What it holds ends with a terminator that is not of the text, so that it reads as a C string where it is.
 * The functions it has are those of uLang::CUTF8String, with the same meaning: it is one wherever a CUTF8String is taken.
 */
struct FOffsetString
{
	FOffsetString() = default;

	FOffsetString(FUtf8StringView InText) { Set(InText.GetData(), InText.Len()); }
	FOffsetString(const uLang::CUTF8StringView& InText) { Set(reinterpret_cast<const UTF8CHAR*>(InText.Data()), InText.ByteLen()); }
	FOffsetString(const uLang::CUTF8String& InText) : FOffsetString(InText.ToStringView()) {}
	FOffsetString(const char* NullTerminatedText) : FOffsetString(uLang::CUTF8StringView(NullTerminatedText)) {}

	/** The text with no terminator. */
	FUtf8StringView ToView() const { return FUtf8StringView(Text.GetData(), ByteLen()); }

	uLang::CUTF8StringView ToStringView() const
	{
		const uLang::UTF8Char* Begin = reinterpret_cast<const uLang::UTF8Char*>(Text.GetData());
		return uLang::CUTF8StringView(Begin, Begin + ByteLen());
	}

	operator uLang::CUTF8String() const { return uLang::CUTF8String(ToStringView()); }

	int32 ByteLen() const { return Text.IsEmpty() ? 0 : Text.Num() - 1; }
	bool IsEmpty() const { return Text.IsEmpty(); }
	bool IsFilled() const { return !Text.IsEmpty(); }
	const char* AsCString() const { return Text.IsEmpty() ? "" : reinterpret_cast<const char*>(Text.GetData()); }

	bool operator==(const FOffsetString& Other) const { return ToStringView() == Other.ToStringView(); }
	bool operator==(const uLang::CUTF8String& Other) const { return ToStringView() == Other.ToStringView(); }
	bool operator==(const char* NullTerminatedText) const { return ToStringView() == uLang::CUTF8StringView(NullTerminatedText); }

	bool operator<(const FOffsetString& Other) const { return ToStringView() < Other.ToStringView(); }
	bool operator<(const uLang::CUTF8String& Other) const { return ToStringView() < Other.ToStringView(); }

	// With the terminator, or no items if the text is empty
	TOffsetArray<UTF8CHAR> Text;

private:
	void Set(const UTF8CHAR* Chars, int32 Len)
	{
		if (Len > 0)
		{
			Text.Reserve(Len + 1);
			Text.Append(Chars, Len);
			Text.Add(UTF8CHAR(0));
		}
	}
};

static_assert(sizeof(TOffsetPtr<int32>) == sizeof(FOffsetPtrBits) && sizeof(FOffsetPtrBits) == 8);
static_assert(sizeof(TOffsetRef<int32>) == sizeof(FOffsetPtrBits));
static_assert(sizeof(TOffsetArray<int32>) == sizeof(FOffsetArrayHeader) && sizeof(FOffsetArrayHeader) == 16);
static_assert(sizeof(FOffsetString) == sizeof(FOffsetArrayHeader));

template <typename T>
inline constexpr bool TIsOffsetPtr = false;

template <typename T>
inline constexpr bool TIsOffsetPtr<TOffsetPtr<T>> = true;

template <typename T>
inline constexpr bool TIsOffsetRef = false;

template <typename T>
inline constexpr bool TIsOffsetRef<TOffsetRef<T>> = true;

template <typename T>
inline constexpr bool TIsOffsetArray = false;

template <typename T>
inline constexpr bool TIsOffsetArray<TOffsetArray<T>> = true;

/** The T of a TOffsetPtr<T>, a TOffsetRef<T> or a TOffsetArray<T>. */
template <typename T>
struct TOffsetTarget;

template <typename T>
struct TOffsetTarget<TOffsetPtr<T>>
{
	using Type = T;
};

template <typename T>
struct TOffsetTarget<TOffsetRef<T>>
{
	using Type = T;
};

template <typename T>
struct TOffsetTarget<TOffsetArray<T>>
{
	using Type = T;
};
