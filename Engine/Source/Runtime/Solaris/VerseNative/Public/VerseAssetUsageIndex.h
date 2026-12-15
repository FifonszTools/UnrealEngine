// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/BitArray.h"
#include "Misc/UEOps.h"
#include "Templates/TypeHash.h"

#include <type_traits>

namespace UE::VersePackage
{

UE_OPS_NAMESPACE_VISIBLE()

/**
 * An index into one of a package's asset-usage tables, typed by the table: an index into one table cannot be passed
 * where another's is expected, nor subscript a container of another's (TIndexedArray, TIndexedBitArray).
 *
 * Made only explicitly, and read back as an integer only by the table's own storage. Default-constructed it is
 * INDEX_NONE, which is what a lookup that finds nothing returns.
 */
template <typename TableTag>
class TAssetUsageIndex
{
public:
	constexpr TAssetUsageIndex() = default;

	constexpr explicit TAssetUsageIndex(int32 InIndex)
		: Index(InIndex)
	{
	}

	constexpr bool IsValid() const
	{
		return Index != INDEX_NONE;
	}

	/** The position in the table's storage. For that storage and for containers indexed the same way, not for callers. */
	constexpr int32 AsInteger() const
	{
		return Index;
	}

	constexpr bool UEOpEquals(TAssetUsageIndex Other) const
	{
		return Index == Other.Index;
	}

	/** Index order, which is how edge lists are sorted. */
	constexpr bool UEOpLessThan(TAssetUsageIndex Other) const
	{
		return Index < Other.Index;
	}

	friend uint32 GetTypeHash(TAssetUsageIndex Value)
	{
		return ::GetTypeHash(Value.Index);
	}

private:
	int32 Index = INDEX_NONE;
};

/** Index of a package's soft object paths, which are distinct and in lexical order. */
using FSoftObjectPathIndex = TAssetUsageIndex<struct FSoftObjectPathTableTag>;

/** Index of a package's imports: the definitions of other packages that its code references. */
using FAssetUsageImportIndex = TAssetUsageIndex<struct FAssetUsageImportTableTag>;

/** Index of a package's usage nodes: its own pathable definitions. */
using FAssetUsageNodeIndex = TAssetUsageIndex<struct FAssetUsageNodeTableTag>;

/** Every index of a table of Num elements, ascending: for (FAssetUsageNodeIndex Node : TIndexRange<...>(Num)). */
template <typename IndexType>
class TIndexRange
{
public:
	explicit TIndexRange(int32 InNum)
		: Num(InNum)
	{
	}

	class FIterator
	{
	public:
		explicit FIterator(int32 InIndex)
			: Index(InIndex)
		{
		}

		IndexType operator*() const
		{
			return IndexType(Index);
		}

		FIterator& operator++()
		{
			++Index;
			return *this;
		}

		bool operator!=(const FIterator& Other) const
		{
			return Index != Other.Index;
		}

	private:
		int32 Index;
	};

	FIterator begin() const
	{
		return FIterator(0);
	}

	FIterator end() const
	{
		return FIterator(Num);
	}

private:
	int32 Num;
};

/** A value per index of one table: a TArray that only that table's index type can subscript. */
template <typename IndexType, typename ValueType>
class TIndexedArray
{
public:
	TIndexedArray() = default;

	/** Num default-constructed values, one per index of a table of Num elements. */
	explicit TIndexedArray(int32 Num)
	{
		Values.SetNum(Num);
	}

	int32 Num() const
	{
		return Values.Num();
	}

	/** Appends a value, returning its index: for building a table, not for a value per index of an existing one. */
	template <typename ArgType>
	IndexType Add(ArgType&& Value)
	{
		return IndexType(Values.Add(Forward<ArgType>(Value)));
	}

	ValueType& operator[](IndexType Index)
	{
		return Values[Index.AsInteger()];
	}

	const ValueType& operator[](IndexType Index) const
	{
		return Values[Index.AsInteger()];
	}

private:
	TArray<ValueType> Values;
};

/** A bit per index of one table: a TBitArray that only that table's index type can subscript. */
template <typename IndexType>
class TIndexedBitArray
{
public:
	TIndexedBitArray() = default;

	/** Num bits, one per index of a table of Num elements, all bValue. */
	TIndexedBitArray(bool bValue, int32 Num)
		: Bits(bValue, Num)
	{
	}

	int32 Num() const
	{
		return Bits.Num();
	}

	int32 CountSetBits() const
	{
		return Bits.CountSetBits();
	}

	FBitReference operator[](IndexType Index)
	{
		return Bits[Index.AsInteger()];
	}

	bool operator[](IndexType Index) const
	{
		return Bits[Index.AsInteger()];
	}

	/** The indices whose bits are set, ascending: for (FAssetUsageNodeIndex TrueIndex : TrueAndFalseBits.GetSetIndices()). */
	class FSetIndices
	{
	public:
		struct FEnd
		{
		};

		class FIterator
		{
		public:
			explicit FIterator(const TBitArray<>& Bits)
				: It(Bits)
			{
			}

			IndexType operator*() const
			{
				return IndexType(It.GetIndex());
			}

			FIterator& operator++()
			{
				++It;
				return *this;
			}

			bool operator!=(FEnd) const
			{
				return static_cast<bool>(It);
			}

		private:
			TConstSetBitIterator<> It;
		};

		explicit FSetIndices(const TBitArray<>& InBits)
			: Bits(InBits)
		{
		}

		FIterator begin() const
		{
			return FIterator(Bits);
		}

		FEnd end() const
		{
			return FEnd();
		}

	private:
		const TBitArray<>& Bits;
	};

	/** Not to be held across a change in the number of bits. */
	FSetIndices GetSetIndices() const
	{
		return FSetIndices(Bits);
	}

private:
	TBitArray<> Bits;
};

namespace Private
{
	// What the types are for, checked where they are defined.
	static_assert(!CConvertibleTo<int32, FAssetUsageNodeIndex>, "An index is only made explicitly.");
	static_assert(!std::is_convertible_v<FAssetUsageNodeIndex, int32>, "An index is only read back explicitly.");
	static_assert(!std::is_constructible_v<FAssetUsageNodeIndex, FAssetUsageImportIndex>, "One table's index is not another's.");
}

} // namespace UE::VersePackage
