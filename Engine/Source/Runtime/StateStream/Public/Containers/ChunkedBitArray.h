// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "HAL/PlatformMath.h"
#include "Misc/AssertionMacros.h"
#include "Pow2ChunkedArray.h"

#include <atomic>

namespace UE::StateStream::Private
{

/** A word of bits and its index */
struct FIndexedBitWord
{
	int32 WordIndex = 0;
	uint64 WordBits = 0;
};

/** One bit of a word that several threads raise bits in and one thread takes whole: what they leave that thread to do, by
 *  index. Unbound, raising it does nothing. */
struct FSharedWordBit
{
	/** Raises the bit. Any thread: one load when it is raised already. */
	FORCEINLINE void RaiseWordBit() const
	{
		if (BitWord && (BitWord->load(std::memory_order_relaxed) & BitMask) == 0)
		{
			BitWord->fetch_or(BitMask, std::memory_order_relaxed);
		}
	}

	std::atomic<uint64>* BitWord = nullptr;
	uint64 BitMask = 0;
};

/** Grow-safe, pointer-stable bitset. Words never move, so lock-free readers stay valid while the owner grows
 *  it; the caller serializes growth (PadToNum, ClearAllBits). SetWordBit and ClearWordBit are atomic per word; the
 *  *SingleWriter functions use plain stores, for a bitset with one writer. A per-word summary lets iteration skip
 *  empty words. ClearWordBit leaves it set to avoid a set/clear race, so it can over-report but never skips a set bit;
 *  the single-writer clears and ClearAllBits reset it. */
class FChunkedBitArray
{
public:
	static constexpr int32 BitsPerWordLog2 = 6;
	static constexpr int32 BitsPerWord = 1 << BitsPerWordLog2; // 64

	FChunkedBitArray() = default;

	// Deep copy (FPow2ChunkedArray owns heap and is not shallow-copyable). Copy is used to relocate in
	// TArray<FChunkedBitArray> and to snapshot masks.
	FChunkedBitArray(const FChunkedBitArray& Other) { CopyFrom(Other); }
	FChunkedBitArray& operator=(const FChunkedBitArray& Other)
	{
		if (this != &Other)
		{
			CopyFrom(Other);
		}
		return *this;
	}

	/** Number of published words. */
	FORCEINLINE int32 GetNumWords() const
	{
		return NumWords.load();
	}

	/** Bit capacity (word-granular). */
	FORCEINLINE int32 Num() const { return GetNumWords() << BitsPerWordLog2; }

	/** Bytes allocated for the words and their summary */
	uint64 GetAllocatedSize() const { return Words.GetAllocatedSize() + Summary.GetAllocatedSize(); }

	/** The 64 bits of a word, 0 past the published words: a walk visiting a word reads another array's bits for it at once */
	FORCEINLINE uint64 GetWordBits(const int32 WordIndex) const { return WordAt(WordIndex); }

	/** Exact number of set bits. */
	int32 NumSetBits() const
	{
		return SetCount.load();
	}

	bool IsEmpty() const { return NumSetBits() == 0; }
	FORCEINLINE bool IsValidIndex(int32 Index) const { return Index >= 0 && Index < Num(); }

	/** Grow so bit InNumBits-1 is addressable. Single-threaded; caller serializes growth. */
	void PadToNum(int32 InNumBits);

	/** Atomically set a bit. The word must already be allocated (call PadToNum first). */
	FORCEINLINE void SetWordBit(int32 Index);

	/** Atomically set several bits of one word, as one update. The word must already be allocated. */
	FORCEINLINE void SetWordBits(int32 WordIndex, uint64 Bits);

	/** Atomically clear a bit. The word must already be allocated. */
	FORCEINLINE void ClearWordBit(int32 Index);

	/** The single-writer functions below use plain stores instead of locked read-modify-writes, for a bitset with
	 *  a single writer whose readers run after its writes. The words must already be allocated. */

	/** SetWordBit for a single writer */
	FORCEINLINE void SetWordBitSingleWriter(int32 Index)
	{
		OrWordSingleWriter(Index >> BitsPerWordLog2, 1ULL << (Index & (BitsPerWord - 1)));
	}

	/** this |= Other, visiting only the words Other's summary marks, so a sparse Other costs its own size. Single
	 *  writer; this must already cover Other's set bits. */
	void OrSetWordsSingleWriter(const FChunkedBitArray& Other);

	/** OR Bits into one word. Single writer. */
	FORCEINLINE void OrWordSingleWriter(int32 WordIndex, uint64 Bits);

	/** Clear Bits from one word, and the word's summary bit when it empties. Single writer. */
	FORCEINLINE void ClearWordBitsSingleWriter(int32 WordIndex, uint64 Bits);

	/** Sets (bSetBits) or clears bits of a single-writer array through a word held aside, written back when a bit of another
	 *  word comes: runs of mostly ascending indices cost one memory update per word instead of one per bit. The array reads
	 *  the batched bits only after FlushPendingBits (or destruction). Clearing skips the bits past the end: they are clear. */
	template<bool bSetBits>
	class TBatchedBitWriter
	{
	public:
		explicit TBatchedBitWriter(FChunkedBitArray& InOwner)
			: OwnerBits(InOwner)
		{
		}

		/** Writes the pending bits back */
		~TBatchedBitWriter()
		{
			FlushPendingBits();
		}

		/** Set a bit, held aside with the others of its word */
		FORCEINLINE void SetWordBit(const int32 Index)
		{
			static_assert(bSetBits, "A clearer clears bits");
			AddPendingBit(Index);
		}

		/** Clear a bit, held aside with the others of its word */
		FORCEINLINE void ClearWordBit(const int32 Index)
		{
			static_assert(!bSetBits, "A setter sets bits");
			AddPendingBit(Index);
		}

		/** Write the pending bits back */
		FORCEINLINE void FlushPendingBits()
		{
			if constexpr (bSetBits)
			{
				if (PendingBits != 0)
				{
					OwnerBits.OrWordSingleWriter(PendingIndex, PendingBits);
				}
			}
			else if (PendingBits != 0 && PendingIndex < OwnerBits.GetNumWords())
			{
				OwnerBits.ClearWordBitsSingleWriter(PendingIndex, PendingBits);
			}
			PendingBits = 0;
		}

	private:
		FORCEINLINE void AddPendingBit(const int32 Index)
		{
			const int32 WordIndex = Index >> BitsPerWordLog2;
			if (WordIndex != PendingIndex)
			{
				FlushPendingBits();
				PendingIndex = WordIndex;
			}
			PendingBits |= 1ULL << (Index & (BitsPerWord - 1));
		}

		/** The array written */
		FChunkedBitArray& OwnerBits;

		/** The word held aside, and its bits to set or clear */
		int32 PendingIndex = INDEX_NONE;
		uint64 PendingBits = 0;
	};
	using FBatchedBitSetter = TBatchedBitWriter<true>;
	using FBatchedBitClearer = TBatchedBitWriter<false>;

	/** Lock-free membership read. Index must be < Num(). */
	FORCEINLINE bool operator[](int32 Index) const
	{
		const int32 WordIndex = Index >> BitsPerWordLog2;
		const uint64 BitMask = 1ULL << (Index & (BitsPerWord - 1));
		return (WordAt(WordIndex) & BitMask) != 0;
	}

	/** Bounds-checked lock-free membership read. */
	FORCEINLINE bool IsSet(int32 Index) const { return IsValidIndex(Index) && (*this)[Index]; }

	/** Zero every bit but keep the allocated capacity (single-threaded - for per-frame reuse). */
	void ClearAllBits();

	/** Every bit and the memory let go of (single-threaded, no reader meanwhile) */
	void EmptyAllBits()
	{
		Words.Reset();
		Summary.Reset();
		NumWords = 0;
		NumSummaryWords = 0;
		SetCount = 0;
	}

	// The combine ops below are single-threaded scratch operations: they mutate *this word-by-word
	// (non-atomic) and are meant for a thread-local accumulator. Reading a shared operand (Other) is
	// safe while its owner is excluded from growth (e.g. under the caller's read lock).

	/** Copy Other's contents into *this (grows to Other's size, zeroes any tail). */
	void CopyFrom(const FChunkedBitArray& Other);

	/** In-place this &= Other. Word-wise; skips empty summary blocks in *this (AND only clears bits). */
	void CombineWithBitwiseAND(const FChunkedBitArray& Other);

	/** In-place this |= Other (grows *this to cover Other). */
	void CombineWithBitwiseOR(const FChunkedBitArray& Other);

	// The intersections below never write, so any number of threads, or a callback re-entering them, may run
	// them on the same operands, as long as no operand grows meanwhile.

	/** Number of bits set in both *this and Other */
	int32 NumSetBitsInAnd(const FChunkedBitArray& Other) const;

	/** Call Function(int32 WordIndex, uint64 Bits) for every non-zero word of the intersection, in word order. Read-only:
	 *  a walk reads other arrays' bits once per word (see GetWordBits). */
	template<typename FunctionType>
	void ForEachSetWordInAnd(const FChunkedBitArray& First, const FChunkedBitArray* Second, const FunctionType& Function) const;

	/** Call Function(int32 WordIndex, uint64 Bits) for every non-zero word, in word order. Read-only, like ForEachSetWordInAnd. */
	template<typename FunctionType>
	void ForEachSetWord(const FunctionType& Function) const;

private:
	/** Words a run walked a chunk lookup at a time holds: the chunks hold 16, 16, 32, 64... words, so a run aligned on its
	 *  size stays in one */
	static constexpr int32 WordRunSize = 16;

	/** Lock-free read of word W (0 for an unpublished/out-of-range word). */
	FORCEINLINE uint64 WordAt(int32 WordIndex) const
	{
		return (WordIndex >= 0 && WordIndex < GetNumWords()) ? Words[static_cast<uint32>(WordIndex)].load(std::memory_order_relaxed) : 0ULL;
	}

	/** Lock-free read of summary word S. */
	uint64 SummaryAt(int32 SummaryIndex) const
	{
		const int32 Num = NumSummaryWords.load();
		return (SummaryIndex >= 0 && SummaryIndex < Num) ? Summary[static_cast<uint32>(SummaryIndex)].load(std::memory_order_relaxed) : 0ULL;
	}

	FPow2ChunkedArray<std::atomic<uint64>> Words;
	FPow2ChunkedArray<std::atomic<uint64>> Summary; // 1 bit per word; conservative: may mark an empty word, never misses one
	std::atomic<int32> NumWords = 0;
	std::atomic<int32> NumSummaryWords = 0;
	std::atomic<int32> SetCount = 0;
};

inline void FChunkedBitArray::PadToNum(int32 InNumBits)
{
	const int32 NeededWords = (InNumBits + BitsPerWord - 1) >> BitsPerWordLog2;
	if (NeededWords > NumWords.load(std::memory_order_relaxed))
	{
		// Construct the summary, then the words, before publishing NumWords: a writer that sees the new
		// NumWords may SetWordBit a fresh word, which also writes that word's summary bit.
		const int32 NeededSummaryWords = (NeededWords + BitsPerWord - 1) >> BitsPerWordLog2;
		Summary.GrowToNumConstructed(static_cast<uint32>(NeededSummaryWords), 0ULL);
		NumSummaryWords.store(NeededSummaryWords);

		Words.GrowToNumConstructed(static_cast<uint32>(NeededWords), 0ULL);
		NumWords.store(NeededWords);
	}
}

inline void FChunkedBitArray::SetWordBit(int32 Index)
{
	SetWordBits(Index >> BitsPerWordLog2, 1ULL << (Index & (BitsPerWord - 1)));
}

inline void FChunkedBitArray::SetWordBits(int32 WordIndex, uint64 Bits)
{
	checkSlow(WordIndex < NumWords.load(std::memory_order_relaxed));
	const uint64 Prior = Words[static_cast<uint32>(WordIndex)].fetch_or(Bits);
	const uint64 AddedBits = Bits & ~Prior;
	if (AddedBits != 0)
	{
		SetCount.fetch_add(static_cast<int32>(FPlatformMath::CountBits64(AddedBits)));
		if (Prior == 0)
		{
			Summary[static_cast<uint32>(WordIndex >> BitsPerWordLog2)].fetch_or(1ULL << (WordIndex & (BitsPerWord - 1)));
		}
	}
}

inline void FChunkedBitArray::ClearWordBit(int32 Index)
{
	const int32 WordIndex = Index >> BitsPerWordLog2;
	checkSlow(WordIndex < NumWords.load(std::memory_order_relaxed));
	const uint64 BitMask = 1ULL << (Index & (BitsPerWord - 1));

	const uint64 Prior = Words[static_cast<uint32>(WordIndex)].fetch_and(~BitMask);

	if ((Prior & BitMask) != 0)
	{
		SetCount.fetch_sub(1);
		// Summary is intentionally left set: clearing it here would race a concurrent SetWordBit to another
		// bit in the same word. A stale summary bit only costs a wasted word scan during iteration.
	}
}

inline void FChunkedBitArray::OrWordSingleWriter(int32 WordIndex, uint64 Bits)
{
	checkSlow(WordIndex < NumWords.load(std::memory_order_relaxed));
	std::atomic<uint64>& Word = Words[static_cast<uint32>(WordIndex)];
	const uint64 Prior = Word.load(std::memory_order_relaxed);
	const uint64 AddedBits = Bits & ~Prior;
	if (AddedBits != 0)
	{
		Word.store(Prior | AddedBits, std::memory_order_relaxed);
		SetCount.store(SetCount.load(std::memory_order_relaxed) + static_cast<int32>(FPlatformMath::CountBits64(AddedBits)), std::memory_order_relaxed);
		if (Prior == 0)
		{
			std::atomic<uint64>& SummaryWord = Summary[static_cast<uint32>(WordIndex >> BitsPerWordLog2)];
			SummaryWord.store(SummaryWord.load(std::memory_order_relaxed) | (1ULL << (WordIndex & (BitsPerWord - 1))), std::memory_order_relaxed);
		}
	}
}

inline void FChunkedBitArray::ClearWordBitsSingleWriter(int32 WordIndex, uint64 Bits)
{
	checkSlow(WordIndex < NumWords.load(std::memory_order_relaxed));
	std::atomic<uint64>& Word = Words[static_cast<uint32>(WordIndex)];
	const uint64 Prior = Word.load(std::memory_order_relaxed);
	const uint64 ClearedBits = Bits & Prior;
	if (ClearedBits != 0)
	{
		Word.store(Prior & ~ClearedBits, std::memory_order_relaxed);
		SetCount.store(SetCount.load(std::memory_order_relaxed) - static_cast<int32>(FPlatformMath::CountBits64(ClearedBits)), std::memory_order_relaxed);
		if (Prior == ClearedBits)
		{
			std::atomic<uint64>& SummaryWord = Summary[static_cast<uint32>(WordIndex >> BitsPerWordLog2)];
			SummaryWord.store(SummaryWord.load(std::memory_order_relaxed) & ~(1ULL << (WordIndex & (BitsPerWord - 1))), std::memory_order_relaxed);
		}
	}
}

inline void FChunkedBitArray::OrSetWordsSingleWriter(const FChunkedBitArray& Other)
{
	if (Other.SetCount.load(std::memory_order_relaxed) == 0)
	{
		return;
	}
	int32 NumAddedBits = 0;
	const int32 OtherNumSummaryWords = Other.NumSummaryWords.load(std::memory_order_relaxed);
	for (int32 SummaryIndex = 0; SummaryIndex < OtherNumSummaryWords; ++SummaryIndex)
	{
		const uint64 OtherSummaryBits = Other.Summary[static_cast<uint32>(SummaryIndex)].load(std::memory_order_relaxed);
		uint64 NewWordsSummary = 0;

		// Runs of WordRunSize words sit in one chunk of both arrays: each run looks its chunks up once
		for (int32 RunStart = 0; RunStart < BitsPerWord; RunStart += WordRunSize)
		{
			uint64 RunBits = (OtherSummaryBits >> RunStart) & ((1ULL << WordRunSize) - 1);
			if (RunBits == 0)
			{
				continue;
			}
			const uint32 FirstWordIndex = static_cast<uint32>((SummaryIndex << BitsPerWordLog2) + RunStart);
			const std::atomic<uint64>* OtherRunWords = Other.Words.GetPtr(FirstWordIndex);
			std::atomic<uint64>* RunWords = Words.GetPtr(FirstWordIndex);
			for (; RunBits != 0; RunBits &= RunBits - 1)
			{
				const int32 RunIndex = static_cast<int32>(FPlatformMath::CountTrailingZeros64(RunBits));
				const uint64 OtherBits = OtherRunWords[RunIndex].load(std::memory_order_relaxed);
				checkSlow(OtherBits == 0 || int32(FirstWordIndex) + RunIndex < NumWords.load(std::memory_order_relaxed));
				const uint64 Prior = OtherBits != 0 ? RunWords[RunIndex].load(std::memory_order_relaxed) : ~0ULL;
				const uint64 AddedBits = OtherBits & ~Prior;
				if (AddedBits != 0)
				{
					RunWords[RunIndex].store(Prior | AddedBits, std::memory_order_relaxed);
					NumAddedBits += static_cast<int32>(FPlatformMath::CountBits64(AddedBits));
					NewWordsSummary |= Prior == 0 ? (1ULL << (RunStart + RunIndex)) : 0;
				}
			}
		}
		if (NewWordsSummary != 0)
		{
			std::atomic<uint64>& SummaryWord = Summary[static_cast<uint32>(SummaryIndex)];
			SummaryWord.store(SummaryWord.load(std::memory_order_relaxed) | NewWordsSummary, std::memory_order_relaxed);
		}
	}
	SetCount.store(SetCount.load(std::memory_order_relaxed) + NumAddedBits, std::memory_order_relaxed);
}

inline void FChunkedBitArray::ClearAllBits()
{
	// The summary never misses a non-empty word, so only the words it marks need clearing: a sparse set costs its
	// own size, not the array's. Stale summary bits left by an empty set only over-report, which is allowed.
	if (SetCount.load(std::memory_order_relaxed) == 0)
	{
		return;
	}
	const int32 LocalNumSummaryWords = NumSummaryWords.load(std::memory_order_relaxed);
	for (int32 SummaryIndex = 0; SummaryIndex < LocalNumSummaryWords; ++SummaryIndex)
	{
		std::atomic<uint64>& SummaryWord = Summary[static_cast<uint32>(SummaryIndex)];
		const uint64 SummaryBits = SummaryWord.load(std::memory_order_relaxed);
		// A run of WordRunSize words sits in one chunk: each run looks its chunk up once
		for (int32 RunStart = 0; SummaryBits != 0 && RunStart < BitsPerWord; RunStart += WordRunSize)
		{
			uint64 RunBits = (SummaryBits >> RunStart) & ((1ULL << WordRunSize) - 1);
			if (RunBits == 0)
			{
				continue;
			}
			std::atomic<uint64>* RunWords = Words.GetPtr(static_cast<uint32>((SummaryIndex << BitsPerWordLog2) + RunStart));
			for (; RunBits != 0; RunBits &= RunBits - 1)
			{
				RunWords[FPlatformMath::CountTrailingZeros64(RunBits)].store(0ULL, std::memory_order_relaxed);
			}
		}
		SummaryWord.store(0ULL, std::memory_order_relaxed);
	}
	SetCount.store(0);
}

inline void FChunkedBitArray::CopyFrom(const FChunkedBitArray& Other)
{
	if (&Other == this)
	{
		return;
	}
	ClearAllBits();
	CombineWithBitwiseOR(Other);
}

inline void FChunkedBitArray::CombineWithBitwiseAND(const FChunkedBitArray& Other)
{
	int32 Count = 0;
	const int32 LocalNumSummaryWords = NumSummaryWords.load(std::memory_order_relaxed);
	for (int32 SummaryWord = 0; SummaryWord < LocalNumSummaryWords; ++SummaryWord)
	{
		uint64 SummaryBits = Summary[static_cast<uint32>(SummaryWord)].load(std::memory_order_relaxed);
		uint64 NewSummaryBits = 0;
		while (SummaryBits != 0)
		{
			const int32 Bit = static_cast<int32>(FPlatformMath::CountTrailingZeros64(SummaryBits));
			SummaryBits &= SummaryBits - 1;

			const int32 Word = (SummaryWord << BitsPerWordLog2) + Bit;
			std::atomic<uint64>& MaskedWord = Words[static_cast<uint32>(Word)];
			const uint64 Result = MaskedWord.load(std::memory_order_relaxed) & Other.WordAt(Word);
			MaskedWord.store(Result, std::memory_order_relaxed);
			if (Result != 0)
			{
				NewSummaryBits |= 1ULL << Bit;
				Count += static_cast<int32>(FPlatformMath::CountBits64(Result));
			}
		}
		Summary[static_cast<uint32>(SummaryWord)].store(NewSummaryBits, std::memory_order_relaxed);
	}
	SetCount.store(Count);
}

inline int32 FChunkedBitArray::NumSetBitsInAnd(const FChunkedBitArray& Other) const
{
	int32 Count = 0;
	ForEachSetWordInAnd(Other, nullptr, [&Count](int32, uint64 Bits)
	{
		Count += static_cast<int32>(FPlatformMath::CountBits64(Bits));
	});
	return Count;
}

template<typename FunctionType>
void FChunkedBitArray::ForEachSetWordInAnd(const FChunkedBitArray& First, const FChunkedBitArray* Second, const FunctionType& Function) const
{
	int32 NumCommonWords = FPlatformMath::Min(GetNumWords(), First.GetNumWords());
	if (Second)
	{
		NumCommonWords = FPlatformMath::Min(NumCommonWords, Second->GetNumWords());
	}

	// Only this side's summary is walked: it is conservative, so it may visit an empty word but never skips a set one
	for (int32 SummaryIndex = 0; (SummaryIndex << BitsPerWordLog2) < NumCommonWords; ++SummaryIndex)
	{
		uint64 SummaryBits = SummaryAt(SummaryIndex);
		while (SummaryBits != 0)
		{
			const int32 WordIndex = (SummaryIndex << BitsPerWordLog2) + static_cast<int32>(FPlatformMath::CountTrailingZeros64(SummaryBits));
			SummaryBits &= SummaryBits - 1;
			if (WordIndex >= NumCommonWords)
			{
				break;
			}

			uint64 Bits = WordAt(WordIndex) & First.WordAt(WordIndex);
			if (Second)
			{
				Bits &= Second->WordAt(WordIndex);
			}
			if (Bits != 0)
			{
				Function(WordIndex, Bits);
			}
		}
	}
}

inline void FChunkedBitArray::CombineWithBitwiseOR(const FChunkedBitArray& Other)
{
	PadToNum(Other.Num());
	OrSetWordsSingleWriter(Other);
}

template<typename FunctionType>
void FChunkedBitArray::ForEachSetWord(const FunctionType& Function) const
{
	ForEachSetWordInAnd(*this, nullptr, Function);
}

}
