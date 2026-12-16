// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Tasks/Task.h"
#include "Templates/MemoryOps.h"
#include "RenderGraphBuilder.h"
#include "SceneRenderingAllocator.h"
#include "RenderUtils.h"
#include "Async/InheritedContext.h"
#include "Async/Mutex.h"
#include "HAL/PlatformProcess.h"
#include "Misc/GeneratedTypeName.h"
#include "Misc/SourceLocation.h"

#include <atomic>
#include <tuple>

#define SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC 0

// This define enables full validation, which includes checks that are too costly to run in shipping builds.
// Notably, access outside views (i.e., using the [] operator directly on the data arrays).
#define SCENE_DATA_VALIDATE_ACCESS_CONTEXT (DO_CHECK)

#define SCENE_DATA_FORCEINLINE FORCEINLINE
// Swap for debugging
// #define SCENE_DATA_FORCEINLINE FORCENOINLINE

// General TODO:
// * Make sure things are protected & friends as needed.

namespace SceneData
{

class FDependencyManager;
class FLifetimeDomain;
class FBaseDataManager;
class FBaseAccessContext;


enum class EProcessingStage
{
	// outside, there is no copy-on-write and all reads and writes trivially go to the backing storage.
	// Dirty tracking is active but since CoW is not, writes will trigger a warning if CoW is enabled for the given array.
	None,
	// In the PreUpdate stage the scene has not yet been modified, but, deleted items have been marked as such.
	PreUpdate,
	// In the update stage, allocations have been updated and copy-on-write is active for all requesting data arrays. It is possible to read the previous values of items if they exist.
	Update,
	// In this stage, read only access is not verified against the root access context, which means that any task can perform read access without triggering a check and without tracking dependencies.
	ReadOnlyUntracked,
	MAX
};

/**
 */
struct FTaskAccessRights
{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	explicit FTaskAccessRights(int32 NumResources)
	{
		EnabledReaders.SetNum(NumResources, false);
		EnabledWriters.SetNum(NumResources, false);
	}

	TBitArray<TInlineAllocator<8>> EnabledReaders;
	TBitArray<TInlineAllocator<8>> EnabledWriters;
	// Where the FParameters was declared and what the task was named at dispatch, for validation messages.
	const char* DeclarationFile = "";
	uint32 DeclarationLine = 0;
	const TCHAR* TaskDebugName = nullptr;
#else
	explicit FTaskAccessRights(int32 /*NumResources*/) {}
#endif
};

/**
 */
class FBaseAccessContext
{
public:
	enum class ESyncMode
	{
		ValidateOnly,
		SyncAndValidate,
	};

	RENDERCORE_API explicit FBaseAccessContext(FDependencyManager& InDependencyManager);

	RENDERCORE_API explicit FBaseAccessContext(FDependencyManager& InDependencyManager, FTaskAccessRights& InAccessRights);

	FBaseAccessContext(const FBaseAccessContext&) = delete;
	void operator=(const FBaseAccessContext&) = delete;
	FBaseAccessContext(FBaseAccessContext&&) = default;

	SCENE_DATA_FORCEINLINE bool IsRoot() const { return ContextId == 1u; }

	RENDERCORE_API void BeginReadAccess(int32 ResourceId, ESyncMode SyncMode = ESyncMode::SyncAndValidate);
	SCENE_DATA_FORCEINLINE void EndReadAccess(int32 /*ResourceId*/) {}
	
	RENDERCORE_API void BeginWriteAccess(int32 ResourceId, ESyncMode SyncMode = ESyncMode::SyncAndValidate);
	SCENE_DATA_FORCEINLINE void EndWriteAccess(int32 /*ResourceId*/) {}

	uint32           GetContextId()       const { return ContextId; }

	struct FReadScope
	{
		// Copying scopes is not allowed since it would end the same access twice.
		FReadScope(const FReadScope&) = delete;
		FReadScope& operator=(const FReadScope&) = delete;
		FReadScope& operator=(FReadScope&&) = delete;

		SCENE_DATA_FORCEINLINE FReadScope(FReadScope&& Other)
		{
			Swap(Context, Other.Context);
			Swap(ResourceId, Other.ResourceId);
		}

		/** Inactive scope: guards no resource, so construction and destruction are both no-ops. Backs empty views. */
		FReadScope() = default;

		SCENE_DATA_FORCEINLINE explicit FReadScope(FBaseAccessContext& InContext, int32 InResourceId, ESyncMode SyncMode = ESyncMode::SyncAndValidate)
			: Context(&InContext)
			, ResourceId(InResourceId)
		{
			Context->BeginReadAccess(ResourceId, SyncMode);
		}
		~FReadScope()
		{
			if (Context != nullptr)
			{
				Context->EndReadAccess(ResourceId);
			}
		}

		FBaseAccessContext* Context = nullptr;
		int32 ResourceId = INDEX_NONE;
	};

	struct FWriteScope
	{
		SCENE_DATA_FORCEINLINE explicit FWriteScope(FBaseAccessContext& InContext, int32 InResourceId, ESyncMode SyncMode = ESyncMode::SyncAndValidate)
			: Context(InContext)
			, ResourceId(InResourceId)
		{
			Context.BeginWriteAccess(ResourceId, SyncMode);
		}
		~FWriteScope()
		{
			Context.EndWriteAccess(ResourceId);
		}

		FBaseAccessContext& Context;
		int32 ResourceId;
	};


	FDependencyManager& DependencyManager;
	FTaskAccessRights* AccessRights = nullptr;
	uint32 ContextId = 1u;

	/** True for FDataManagerAccessContext, which the data managers downcast to for the processing stage. */
	SCENE_DATA_FORCEINLINE bool IsDataManagerContext() const { return bIsDataManagerContext; }

protected:
	friend FDependencyManager;

	bool bIsDataManagerContext = false;
};

enum class EAccessContextValidationMode
{
	// Allows off-RenderThread access to root context to pass silently
	AllowInvalidRootAccess,
	// Validate that an access context for the current thread is correctly set up.
	RequireValidContext,
};

/**
 * Access context specialization for one data manager: adds that manager's processing stage as of task launch.
 * FBaseDataManager::GetProcessingStage checks that a context handed to it belongs to that manager.
 */
class FDataManagerAccessContext : public FBaseAccessContext
{
public:
	FDataManagerAccessContext(FDependencyManager& InDependencyManager, FTaskAccessRights& InAccessRights, const FBaseDataManager& InManager, EProcessingStage InProcessingStage)
		: FBaseAccessContext(InDependencyManager, InAccessRights)
		, Manager(InManager)
		, ProcessingStage(InProcessingStage)
	{
		// Note: this ad hoc RTTI will be removed in a follow up CL
		bIsDataManagerContext = true;
	}

	const FBaseDataManager& Manager;
	const EProcessingStage ProcessingStage;
};

template <typename AllocatorType = FDefaultAllocator>
struct TChunkBitMask
{
	static constexpr int32  BitsPerWord     = 64;
	static constexpr int32  Log2BitsPerWord = 6;
	static constexpr uint64 BitInWordMask   = BitsPerWord - 1;
	static_assert((1 << Log2BitsPerWord) == BitsPerWord, "Log2BitsPerWord must match BitsPerWord");

	static constexpr int32  WordIndex(int32 Bit)  { return Bit >> Log2BitsPerWord; }
	static constexpr int32  BitInWord(int32 Bit)  { return Bit & (int32)BitInWordMask; }
	static constexpr uint64 BitMaskFor(int32 Bit) { return 1ULL << BitInWord(Bit); }

	TChunkBitMask() = default;
	TChunkBitMask(const TChunkBitMask&) = default;
	TChunkBitMask& operator=(const TChunkBitMask&) = default;

	/** Hand-written moves: the source's NumBits must be reset to stay consistent with its emptied Words. */
	TChunkBitMask(TChunkBitMask&& Other)
		: Words(MoveTemp(Other.Words))
		, NumBits(Other.NumBits)
	{
		Other.NumBits = 0;
	}
	TChunkBitMask& operator=(TChunkBitMask&& Other)
	{
		Words = MoveTemp(Other.Words);
		NumBits = Other.NumBits;
		Other.NumBits = 0;
		return *this;
	}

	TArray<uint64, AllocatorType> Words;
	int32 NumBits = 0;

	int32 NumChunks() const { return Words.Num(); }
	int32 Num() const       { return NumBits; }
	bool  IsEmpty() const   { return NumBits == 0; }

	bool IsValidIndex(int32 Bit) const { return Bit >= 0 && Bit < NumBits; }

	bool operator[](int32 Bit) const
	{
		check(IsValidIndex(Bit));
		//return (Words[WordIndex(Bit)] & BitMaskFor(Bit)) != 0ULL;
		return ((Words[WordIndex(Bit)] >> BitInWord(Bit)) & 1ULL) != 0ULL;	// Workaround for incorrect codegen when this gets inlined into FGPUOcclusionPacket::OcclusionCullPrimitive
	}

	uint64 GetChunkWord(int32 ChunkIndex) const
	{
		return Words.IsValidIndex(ChunkIndex) ? Words[ChunkIndex] : 0ULL;
	}

	void SetBit(int32 Bit)
	{
		check(IsValidIndex(Bit));
		Words[WordIndex(Bit)] |= BitMaskFor(Bit);
	}

	void ClearBit(int32 Bit)
	{
		check(IsValidIndex(Bit));
		Words[WordIndex(Bit)] &= ~BitMaskFor(Bit);
	}

	void Add(bool bValue, int32 Count = 1)
	{
		PadToNum(NumBits + Count, bValue);
	}

	void PadToNum(int32 InNumBits, bool bValue)
	{
		if (InNumBits <= NumBits)
		{
			return;
		}
		const int32 NewNumWords = FMath::DivideAndRoundUp(InNumBits, BitsPerWord);
		const int32 OldNumWords = Words.Num();
		if (NewNumWords > OldNumWords)
		{
			Words.SetNumZeroed(NewNumWords);
		}
		if (bValue)
		{
			for (int32 Bit = NumBits; Bit < InNumBits; ++Bit)
			{
				Words[WordIndex(Bit)] |= BitMaskFor(Bit);
			}
		}
		NumBits = InNumBits;
	}

	void SetNum(int32 InNumBits, bool bValue)
	{
		const int32 OldNumBits = NumBits;
		if (InNumBits < OldNumBits)
		{
			const int32 NewNumWords = FMath::DivideAndRoundUp(InNumBits, BitsPerWord);
			if (NewNumWords < Words.Num())
			{
				Words.SetNum(NewNumWords);
			}
			// Mask off any tail bits within the now-last word that fall past InNumBits.
			if (NewNumWords > 0)
			{
				const int32 BitsInLastWord = InNumBits - (NewNumWords - 1) * BitsPerWord;
				if (BitsInLastWord < BitsPerWord)
				{
					const uint64 KeepMask = (1ULL << BitsInLastWord) - 1ULL;
					Words[NewNumWords - 1] &= KeepMask;
				}
			}
			NumBits = InNumBits;
		}
		else if (InNumBits > OldNumBits)
		{
			PadToNum(InNumBits, bValue);
		}
	}

	void Reset(int32 Slack = 0)
	{
		Words.Reset(FMath::DivideAndRoundUp(Slack, BitsPerWord));
		NumBits = 0;
	}

	int32 FindFrom(bool bValue, int32 Start, int32 End = MAX_int32) const
	{
		const int32 ClampedEnd = FMath::Min(End, NumBits);
		if (Start >= ClampedEnd)
		{
			return INDEX_NONE;
		}
		int32 ChunkIndex = WordIndex(Start);
		const int32 EndChunk = FMath::DivideAndRoundUp(ClampedEnd, BitsPerWord);
		const uint64 Invert = bValue ? 0ULL : ~0ULL;

		// First (partial) word: mask out bits below Start.
		uint64 Word = (Words[ChunkIndex] ^ Invert) & (~0ULL << BitInWord(Start));
		while (true)
		{
			if (Word != 0ULL)
			{
				const int32 Bit = ChunkIndex * BitsPerWord + (int32)FMath::CountTrailingZeros64(Word);
				return Bit < ClampedEnd ? Bit : INDEX_NONE;
			}
			++ChunkIndex;
			if (ChunkIndex >= EndChunk)
			{
				return INDEX_NONE;
			}
			Word = Words[ChunkIndex] ^ Invert;
		}
	}

	int32 FindLastSetBit() const
	{
		for (int32 ChunkIndex = Words.Num() - 1; ChunkIndex >= 0; --ChunkIndex)
		{
			const uint64 Word = Words[ChunkIndex];
			if (Word != 0ULL)
			{
				const int32 BitOffset = BitsPerWord - 1 - (int32)FMath::CountLeadingZeros64(Word);
				return ChunkIndex * BitsPerWord + BitOffset;
			}
		}
		return INDEX_NONE;
	}

	int32 FindAndSetFirstZeroBit(int32 StartBit = 0)
	{
		if (StartBit >= NumBits)
		{
			return INDEX_NONE;
		}
		int32 ChunkIndex = WordIndex(StartBit);
		const int32 EndChunk = FMath::DivideAndRoundUp(NumBits, BitsPerWord);

		uint64 Inverted = ~Words[ChunkIndex] & (~0ULL << BitInWord(StartBit));
		while (true)
		{
			if (Inverted != 0ULL)
			{
				const int32 Bit = ChunkIndex * BitsPerWord + (int32)FMath::CountTrailingZeros64(Inverted);
				if (Bit >= NumBits)
				{
					return INDEX_NONE;
				}
				Words[ChunkIndex] |= BitMaskFor(Bit);
				return Bit;
			}
			++ChunkIndex;
			if (ChunkIndex >= EndChunk)
			{
				return INDEX_NONE;
			}
			Inverted = ~Words[ChunkIndex];
		}
	}

	int32 CountSetBits() const
	{
		int32 Total = 0;
		for (uint64 Word : Words)
		{
			Total += (int32)FMath::CountBits64(Word);
		}
		return Total;
	}

	SIZE_T GetAllocatedSize() const { return Words.GetAllocatedSize(); }

	struct FSetBitIterator
	{
		const TChunkBitMask* Mask;
		int32  ChunkIndex   = 0;
		uint64 CurrentBits  = 0ULL;
		int32  CachedIndex  = INDEX_NONE;

		explicit FSetBitIterator(const TChunkBitMask& InMask, bool bIsEnd = false)
			: Mask(&InMask)
		{
			if (!bIsEnd)
			{
				Advance();
			}
		}

		explicit operator bool() const { return CachedIndex != INDEX_NONE; }

		int32 GetIndex() const { return CachedIndex; }

		FSetBitIterator& operator++()
		{
			Advance();
			return *this;
		}

	private:
		void Advance()
		{
			while (true)
			{
				if (CurrentBits != 0ULL)
				{
					const int32 BitOffset = (int32)FMath::CountTrailingZeros64(CurrentBits);
					CurrentBits &= CurrentBits - 1ULL;
					const int32 Bit = (ChunkIndex - 1) * BitsPerWord + BitOffset;
					if (Bit < Mask->NumBits)
					{
						CachedIndex = Bit;
						return;
					}
					continue;
				}
				if (ChunkIndex >= Mask->Words.Num())
				{
					CachedIndex = INDEX_NONE;
					return;
				}
				CurrentBits = Mask->Words[ChunkIndex];
				++ChunkIndex;
			}
		}
	};
};

using FChunkBitMask = TChunkBitMask<>;

/**
 * Hierarchical dirty mask bit vector that uses 64-bit words to match the chunk size.
 * The hierarchy is summary mask (one bit per 64-bit word of Bits) allowing iteration to skip empty words efficiently.
 * The key differences to a general bit vector is that it
 *  1. only allows setting individual bits (bulk removal via ClearBits),
 *  2. always starts out false,
  * 3. and keeps track of the number of set bits.
 */
template <typename AllocatorType = FDefaultAllocator>
class THierarchicalDirtyMask
{
public:
	THierarchicalDirtyMask() = default;
	THierarchicalDirtyMask(const THierarchicalDirtyMask&) = default;
	THierarchicalDirtyMask& operator=(const THierarchicalDirtyMask&) = default;

	/** The source's Count must be reset to stay consistent with its emptied masks. */
	THierarchicalDirtyMask(THierarchicalDirtyMask&& Other)
		: Bits(MoveTemp(Other.Bits))
		, ChunkSummary(MoveTemp(Other.ChunkSummary))
		, Count(Other.Count)
		, bParallelMarking(Other.bParallelMarking)
	{
		Other.Count = 0;
		Other.bParallelMarking = false;
	}
	THierarchicalDirtyMask& operator=(THierarchicalDirtyMask&& Other)
	{
		Bits = MoveTemp(Other.Bits);
		ChunkSummary = MoveTemp(Other.ChunkSummary);
		Count = Other.Count;
		bParallelMarking = Other.bParallelMarking;
		Other.Count = 0;
		Other.bParallelMarking = false;
		return *this;
	}

	/** Note: not allowed while in parallel mode */
	bool  IsEmpty() const     { CheckNotParallelMarking(); return Count == 0; }

	/** Note: not allowed while in parallel mode */
	int32 GetCount() const    { CheckNotParallelMarking(); return Count; }

	bool IsValidIndex(int32 Bit) const { return Bits.IsValidIndex(Bit); }
	bool operator[](int32 Bit) const   { return Bits[Bit]; }

	/** Grows to hold InNumBits, keeping the summary sized in lockstep. Must cover any bit passed to SetBit. */
	void PadToNum(int32 InNumBits)
	{
		Bits.PadToNum(InNumBits, false);
		ChunkSummary.PadToNum(FMath::DivideAndRoundUp(InNumBits, FChunkBitMask::BitsPerWord), false);
	}

	void SetBit(int32 Bit)
	{
		check(!bParallelMarking);
		if (!Bits[Bit])
		{
			Bits.SetBit(Bit);
			ChunkSummary.SetBit(FChunkBitMask::WordIndex(Bit));
			++Count;
		}
	}

	/**
	 * Marking for per-chunk-exclusive parallel workers: only the worker's own Bits word is updated, which is safe by construction when using SceneData::ParallelFor.
	 * Requires BeginParallelMarking as summary and count are rebuilt by EndParallelMarking.
	 */
	void SetBitParallel(int32 Bit)
	{
		check(bParallelMarking);
		Bits.SetBit(Bit);
	}

	/** ORs a whole word into one chunk, keeping the summary and count exact. PadToNum must already cover the chunk. */
	void SetChunkWord(int32 ChunkIndex, uint64 Word)
	{
		check(!bParallelMarking);
		uint64& DestWord = Bits.Words[ChunkIndex];
		const uint64 AddedBits = Word & ~DestWord;
		if (AddedBits != 0ULL)
		{
			DestWord |= AddedBits;
			ChunkSummary.SetBit(ChunkIndex);
			Count += (int32)FPlatformMath::CountBits64(AddedBits);
		}
	}

	/** Whole-word variant of SetBitParallel, for a worker marking many ids of its own chunk at once. */
	void SetChunkWordParallel(int32 ChunkIndex, uint64 Word)
	{
		check(bParallelMarking);
		Bits.Words[ChunkIndex] |= Word;
	}

	/**
	 * Clears every bit that is set in Other, keeping the summary and count exact.
	 * Not allowed during parallel marking (for either this or Other).
	 */
	void ClearBits(const THierarchicalDirtyMask& Other)
	{
		// Bulk operation not allowed in parallel-marking mode.
		CheckNotParallelMarking();
		Other.CheckNotParallelMarking();
		if (IsEmpty() || Other.IsEmpty())
		{
			return;
		}
		for (typename TChunkBitMask<AllocatorType>::FSetBitIterator SummaryIt(Other.ChunkSummary); SummaryIt; ++SummaryIt)
		{
			const int32 ChunkIndex = SummaryIt.GetIndex();
			if (ChunkIndex >= Bits.NumChunks())
			{
				break;
			}
			uint64& DestWord = Bits.Words[ChunkIndex];
			const uint64 RemovedBits = DestWord & Other.Bits.GetChunkWord(ChunkIndex);
			if (RemovedBits != 0ULL)
			{
				DestWord &= ~RemovedBits;
				Count -= (int32)FPlatformMath::CountBits64(RemovedBits);
				if (DestWord == 0ULL)
				{
					ChunkSummary.ClearBit(ChunkIndex);
				}
			}
		}
	}

	/** Clears every bit that is not set in Keep, keeping the summary and count exact. Not allowed during parallel marking. */
	template <typename KeepAllocatorType>
	void ClearBitsNotIn(const TChunkBitMask<KeepAllocatorType>& Keep)
	{
		CheckNotParallelMarking();
		if (IsEmpty())
		{
			return;
		}
		// The iterator loads a whole summary word before visiting its bits, so clearing the visited bit is safe.
		for (typename TChunkBitMask<AllocatorType>::FSetBitIterator SummaryIt(ChunkSummary); SummaryIt; ++SummaryIt)
		{
			const int32 ChunkIndex = SummaryIt.GetIndex();
			uint64& DestWord = Bits.Words[ChunkIndex];
			const uint64 RemovedBits = DestWord & ~Keep.GetChunkWord(ChunkIndex);
			if (RemovedBits != 0ULL)
			{
				DestWord &= ~RemovedBits;
				Count -= (int32)FPlatformMath::CountBits64(RemovedBits);
				if (DestWord == 0ULL)
				{
					ChunkSummary.ClearBit(ChunkIndex);
				}
			}
		}
	}

	/**
	 * Switches to bits-only marking so per-chunk-exclusive parallel workers can SetBit concurrently.
	 * Every read that depends on the summary or count (IsEmpty, GetCount, GetChunkSummary, iteration) is invalid until EndParallelMarking runs.
	 */
	void BeginParallelMarking()
	{
		check(!IsParallelMarking());
		bParallelMarking = true;
	}

	bool IsParallelMarking() const { return bParallelMarking; }

	/** Serial. Ends bits-only marking, rebuilding the summary mask and count from the bits. */
	void EndParallelMarking()
	{
		check(IsParallelMarking());
		int32 NewCount = 0;
		for (int32 ChunkIndex = 0; ChunkIndex < Bits.NumChunks(); ++ChunkIndex)
		{
			const uint64 Word = Bits.Words[ChunkIndex];
			if (Word != 0ULL)
			{
				ChunkSummary.SetBit(ChunkIndex);
				NewCount += (int32)FPlatformMath::CountBits64(Word);
			}
			else
			{
				// Just validate: Bits can only be SET while parallel marking, so a zero word can never have its summary bit set.
				check(!ChunkSummary[ChunkIndex]);
			}
		}
		Count = NewCount;
		bParallelMarking = false;
	}

	void Reset(int32 SlackBits = 0)
	{
		Bits.Reset(SlackBits);
		ChunkSummary.Reset(FMath::DivideAndRoundUp(SlackBits, FChunkBitMask::BitsPerWord));
		Count = 0;
		bParallelMarking = false;
	}

	SIZE_T GetAllocatedSize() const { return Bits.GetAllocatedSize() + ChunkSummary.GetAllocatedSize(); }

	/**
	 * Set-bit iterator walking the chunk summary to find non-empty words, so the scan cost follows
	 * the number of set-bit words rather than the bit range. Supports ranged-for via the bIsEnd sentinel.
	 */
	struct FSetBitIterator
	{
		explicit FSetBitIterator(const THierarchicalDirtyMask& InTracked UE_LIFETIMEBOUND, bool bIsEnd = false)
			: Tracked(InTracked)
			, SummaryIt(InTracked.ChunkSummary, /*bIsEnd*/ bIsEnd || InTracked.IsEmpty())
		{
#if DO_CHECK
			CountAtStart = InTracked.Count;
#endif
			if (!bIsEnd && !InTracked.IsEmpty())
			{
				Advance();
			}
		}

#if DO_CHECK
		~FSetBitIterator()
		{
			checkf(CountAtStart == Tracked.Count, TEXT("The THierarchicalDirtyMask was modified during iteration (number of set bits changed), this is not legal as the iterator caches words."));
		}
#endif

		int32 GetIndex() const { return CurrentBitIndex; }
		int32 operator*() const { return CurrentBitIndex; }
		explicit operator bool() const { return CurrentBitIndex != INDEX_NONE; }
		bool operator!=(const FSetBitIterator& Other) const { return CurrentBitIndex != Other.CurrentBitIndex; }

		FSetBitIterator& operator++()
		{
			Advance();
			return *this;
		}

	private:
		void Advance()
		{
			while (true)
			{
				if (CurrentBits != 0ULL)
				{
					const int32 Bit = WordIndex * FChunkBitMask::BitsPerWord + (int32)FMath::CountTrailingZeros64(CurrentBits);
					CurrentBits &= CurrentBits - 1ULL;
					if (Bit < Tracked.Bits.Num())
					{
						CurrentBitIndex = Bit;
						return;
					}
					continue;
				}

				if (!SummaryIt)
				{
					CurrentBitIndex = INDEX_NONE;
					return;
				}
				WordIndex = SummaryIt.GetIndex();
				++SummaryIt;
				CurrentBits = Tracked.Bits.GetChunkWord(WordIndex);
			}
		}

		const THierarchicalDirtyMask& Tracked;
		typename TChunkBitMask<AllocatorType>::FSetBitIterator SummaryIt;
		int32  WordIndex = 0;
		uint64 CurrentBits = 0ULL;
		int32  CurrentBitIndex = INDEX_NONE;
#if DO_CHECK
		int32 CountAtStart = 0;
#endif
	};

	FSetBitIterator begin() const { return FSetBitIterator(*this); }
	FSetBitIterator end() const { return FSetBitIterator(*this, /*bIsEnd*/ true); }

	const TChunkBitMask<AllocatorType>& GetBits() const { return Bits; }
	const TChunkBitMask<AllocatorType>& GetChunkSummary() const 
	{ 
		CheckNotParallelMarking(); 
		return ChunkSummary; 
	}

private:
	void CheckNotParallelMarking() const
	{
		checkf(!bParallelMarking, TEXT("The dirty-mask summary/count are invalid while parallel marking is active - EndParallelMarking must run at a serial point before this read."));
	}

	TChunkBitMask<AllocatorType> Bits;
	TChunkBitMask<AllocatorType> ChunkSummary;
	int32 Count = 0;
	/** True between BeginParallelMarking and EndParallelMarking: During this windows, Bits is kept up to date, ChunkSummary/Count are not. */
	bool bParallelMarking = false;
};
using FHierarchicalDirtyMask = THierarchicalDirtyMask<>;

class FIdAllocator
{
public:
	// Chunks of 64 is probably good enough
	static constexpr int32 ChunkSize = 64;
	static_assert(ChunkSize == FChunkBitMask::BitsPerWord, "FIdAllocator::ChunkSize must equal FChunkBitMask::BitsPerWord so chunk indices map 1:1 to mask words");

	// A TypeId is an integer that must form a semi-compact range, all allocations of a given TypeId are grouped together in chunks of ChunkSize
	// Thus, a consecutive range of IDs modulo ChunkSize are always guaranteed to share type ID.
	int32 Allocate(int32 TypeId)
	{
		if (bShouldConsolidate)
		{
			Consolidate();
		}

		TypeAllocators.PadToNum(TypeId + 1, FTypeAllocator{});
		FTypeAllocator& TypeAlloc = TypeAllocators[TypeId];

		int32 ResultId = INDEX_NONE;
		for(FTypeAllocator::FChunkInfo& ChunkInfo : TypeAlloc.ChunkInfos)
		{
			// There's space in the current chunk
			if (int32(ChunkInfo.Count) < ChunkSize)
			{
				int32 ChunkStartOffset = int32(ChunkInfo.Index) * ChunkSize;
				ResultId = AllocatedIdMask.FindAndSetFirstZeroBit(ChunkStartOffset);
				++ChunkInfo.Count;
				++NumAllocatedIds;
				check(ResultId <  ChunkStartOffset + int32(ChunkInfo.Count));
				return ResultId;
			}
		}

		// No chunk found, allocate a new one.
		int32 LocalChunkIndex = TypeAlloc.ChunkInfos.Num();
		FTypeAllocator::FChunkInfo& ChunkInfo = TypeAlloc.ChunkInfos.Emplace_GetRef(AllocateChunkIndex(TypeId, LocalChunkIndex), 1u);
		ResultId = int32(ChunkInfo.Index) * ChunkSize;
		// Mark as allocated
		check(!AllocatedIdMask[ResultId]);
		AllocatedIdMask.SetBit(ResultId);
		++NumAllocatedIds;

		//check(TypeAlloc.ChunkInfos.Num() == TypeAlloc.AllocatedIdMask.Num() / ChunkSize);
		return ResultId;
	}

	void Free(int32 Id)
	{
		// 1. figure out type (or do we require that as parameter?)
		int32 ChunkIndex = Id / ChunkSize;
		FAllocateChunkInfo AllocateChunkInfo = AllocatedChunkInfo[ChunkIndex];
		FTypeAllocator& TypeAlloc = TypeAllocators[AllocateChunkInfo.TypeId];

		check(TypeAlloc.ChunkInfos[AllocateChunkInfo.LocalChunkIndex].Index == ChunkIndex);
		check(TypeAlloc.ChunkInfos[AllocateChunkInfo.LocalChunkIndex].Count > 0u);
		TypeAlloc.ChunkInfos[AllocateChunkInfo.LocalChunkIndex].Count -= 1;

		check(AllocatedIdMask[Id]);
		AllocatedIdMask.ClearBit(Id);
		--NumAllocatedIds;

		// auto-consolidate next time an allocation is done
		bShouldConsolidate = true;
	}

	int32 GetTypeId(int32 Id)
	{
		int32 ChunkIndex = Id / ChunkSize;
		return AllocatedChunkInfo[ChunkIndex].TypeId;
	}

	void Consolidate()
	{
		for (FTypeAllocator& TypeAllocator : TypeAllocators)
		{
			// Free chunks that have become entirely empty, returning their global slot so
			// GetMaxAllocatedIdChunked() can shrink and AllocateChunkIndex() can reuse them.
			for (int32 LocalIndex = TypeAllocator.ChunkInfos.Num() - 1; LocalIndex >= 0; --LocalIndex)
			{
				if (TypeAllocator.ChunkInfos[LocalIndex].Count == 0)
				{
					FreeChunk(int32(TypeAllocator.ChunkInfos[LocalIndex].Index));
					TypeAllocator.ChunkInfos.RemoveAtSwap(LocalIndex, EAllowShrinking::No);
				}
			}
			// Maintain sorted invariant (RemoveAtSwap may disrupt ordering).
			TypeAllocator.ChunkInfos.Sort();
			// RemoveAtSwap + Sort can change every surviving entry's position in ChunkInfos.
			// Re-write AllocatedChunkInfo[global].LocalChunkIndex so that Free() can still
			// find the right ChunkInfos entry via AllocatedChunkInfo[Id/ChunkSize].
			for (int32 NewLocalIndex = 0; NewLocalIndex < TypeAllocator.ChunkInfos.Num(); ++NewLocalIndex)
			{
				int32 GlobalChunkIndex = int32(TypeAllocator.ChunkInfos[NewLocalIndex].Index);
				AllocatedChunkInfo[GlobalChunkIndex].LocalChunkIndex = NewLocalIndex;
			}
		}

		bShouldConsolidate = false;
	}

	int32 AllocateChunkIndex(int32 TypeId, int32 LocalChunkIndex)
	{
		int32 ChunkIndex = AllocatedChunkMask.FindAndSetFirstZeroBit();
		if (ChunkIndex == INDEX_NONE)
		{
			ChunkIndex = AllocatedChunkMask.Num();
			AllocatedChunkMask.Add(true);
			AllocatedChunkInfo.Emplace(TypeId, LocalChunkIndex);
			AllocatedIdMask.Add(false, ChunkSize);
		}
		else
		{
			check(AllocatedChunkInfo[ChunkIndex].TypeId == INDEX_NONE);
			AllocatedChunkInfo[ChunkIndex] = FAllocateChunkInfo { TypeId, LocalChunkIndex };
		}
		return ChunkIndex;
	}

	void FreeChunk(int32 ChunkIndex)
	{
		AllocatedChunkMask.ClearBit(ChunkIndex);
		AllocatedChunkInfo[ChunkIndex] = FAllocateChunkInfo{};
	}

	/** Deferred mode: reserves a pending id. The committed state (AllocatedIdMask, AllocatedChunkMask, NumAllocatedIds) changes only in CommitDeferred. */
	int32 Reserve(int32 TypeId, FChunkBitMask& Pending, FChunkBitMask& PendingChunks)
	{
		check(!bShouldConsolidate);

		TypeAllocators.PadToNum(TypeId + 1, FTypeAllocator{});
		FTypeAllocator& TypeAlloc = TypeAllocators[TypeId];

		for (FTypeAllocator::FChunkInfo& ChunkInfo : TypeAlloc.ChunkInfos)
		{
			const int32 ChunkIndex = int32(ChunkInfo.Index);
			const uint64 Occupied = AllocatedIdMask.GetChunkWord(ChunkIndex) | Pending.GetChunkWord(ChunkIndex) | HoleMask.GetChunkWord(ChunkIndex);
			if (int32(ChunkInfo.Count) < ChunkSize && int32(ChunkInfo.Count) == int32(FMath::CountBits64(Occupied)))
			{
				const int32 ResultId = ChunkIndex * ChunkSize + int32(FMath::CountTrailingZeros64(~Occupied));
				++ChunkInfo.Count;
				SetPendingBit(ResultId, Pending, PendingChunks);
				return ResultId;
			}
		}

		const int32 LocalChunkIndex = TypeAlloc.ChunkInfos.Num();
		int32 ChunkIndex = INDEX_NONE;
		for (int32 CandidateIndex = 0; CandidateIndex < AllocatedChunkInfo.Num(); ++CandidateIndex)
		{
			// Only Consolidate unclaims a chunk, and only once its commit left it without committed or pending ids.
			if (AllocatedChunkInfo[CandidateIndex].TypeId == INDEX_NONE)
			{
				check(!(AllocatedChunkMask.IsValidIndex(CandidateIndex) && AllocatedChunkMask[CandidateIndex]));
				check(!(PendingChunks.IsValidIndex(CandidateIndex) && PendingChunks[CandidateIndex]));
				ChunkIndex = CandidateIndex;
				break;
			}
		}
		if (ChunkIndex == INDEX_NONE)
		{
			ChunkIndex = AllocatedChunkInfo.Emplace(TypeId, LocalChunkIndex);
		}
		else
		{
			AllocatedChunkInfo[ChunkIndex] = FAllocateChunkInfo { TypeId, LocalChunkIndex };
		}
		TypeAlloc.ChunkInfos.Emplace(ChunkIndex, 1u);

		const int32 ResultId = ChunkIndex * ChunkSize;
		SetPendingBit(ResultId, Pending, PendingChunks);
		return ResultId;
	}

	/** Deferred mode: frees a live id (committed xor pending). A committed id becomes pending delete; a reserved one becomes a hole, still counted until the commit. */
	void ReleaseDeferred(int32 Id, FChunkBitMask& Pending, FChunkBitMask& PendingChunks)
	{
		const bool bCommitted = AllocatedIdMask.IsValidIndex(Id) && AllocatedIdMask[Id];
		if (bCommitted)
		{
			SetPendingBit(Id, Pending, PendingChunks);
		}
		else
		{
			Pending.ClearBit(Id);
			HoleMask.PadToNum(Align(Id + 1, ChunkSize), false);
			HoleMask.SetBit(Id);
			SetPendingChunkBit(Id / ChunkSize, PendingChunks);
		}
	}

	/**
	 * Deferred mode: commits the pending state of every chunk in PendingChunks.
	 * Reservations become committed and are added to Added, the ids in Deleted (a subset of the committed-and-freed ids) are returned, holes are released and frees made after Deleted was captured stay pending.
	 * Chunks left empty are freed by the next Consolidate.
	 */
	void CommitDeferred(FChunkBitMask& Pending, FChunkBitMask& PendingChunks, const FHierarchicalDirtyMask& Deleted, FHierarchicalDirtyMask& Added)
	{
		const int32 NumChunks = AllocatedChunkInfo.Num();
		AllocatedChunkMask.PadToNum(NumChunks, false);
		AllocatedIdMask.PadToNum(NumChunks * ChunkSize, false);

		const FChunkBitMask& DeletedBits = Deleted.GetBits();
#if DO_CHECK
		int32 NumDeleted = 0;
#endif
		for (FChunkBitMask::FSetBitIterator ChunkIt(PendingChunks); ChunkIt; ++ChunkIt)
		{
			const int32 ChunkIndex = ChunkIt.GetIndex();
			check(Pending.Words.IsValidIndex(ChunkIndex));
			const uint64 CommittedWord = AllocatedIdMask.Words[ChunkIndex];
			const uint64 PendingWord = Pending.Words[ChunkIndex];
			const uint64 DeletedWord = DeletedBits.GetChunkWord(ChunkIndex);
			check((DeletedWord & ~(CommittedWord & PendingWord)) == 0ULL);

			const uint64 AddedWord = PendingWord & ~CommittedWord;
			const uint64 NewCommittedWord = (CommittedWord & ~DeletedWord) | AddedWord;
			const uint64 NewPendingWord = PendingWord & CommittedWord & ~DeletedWord;
			AllocatedIdMask.Words[ChunkIndex] = NewCommittedWord;
			Pending.Words[ChunkIndex] = NewPendingWord;
			if (HoleMask.Words.IsValidIndex(ChunkIndex))
			{
				HoleMask.Words[ChunkIndex] = 0ULL;
			}
			if (AddedWord != 0ULL)
			{
				Added.PadToNum(NumChunks * ChunkSize);
				Added.SetChunkWord(ChunkIndex, AddedWord);
			}
#if DO_CHECK
			NumDeleted += int32(FMath::CountBits64(DeletedWord));
#endif
			NumAllocatedIds += int32(FMath::CountBits64(AddedWord)) - int32(FMath::CountBits64(DeletedWord));

			const FAllocateChunkInfo& ChunkOwner = AllocatedChunkInfo[ChunkIndex];
			FTypeAllocator::FChunkInfo& ChunkInfo = TypeAllocators[ChunkOwner.TypeId].ChunkInfos[ChunkOwner.LocalChunkIndex];
			check(int32(ChunkInfo.Index) == ChunkIndex);
			ChunkInfo.Count = uint32(FMath::CountBits64(NewCommittedWord));
			if (NewCommittedWord != 0ULL)
			{
				AllocatedChunkMask.SetBit(ChunkIndex);
			}
			else
			{
				bShouldConsolidate = true;
			}

			// The iterator has already loaded this chunk's summary word, so clearing its bit here is safe.
			if (NewPendingWord == 0ULL)
			{
				PendingChunks.ClearBit(ChunkIndex);
			}
		}
#if DO_CHECK
		checkf(NumDeleted == Deleted.GetCount(), TEXT("Deferred deletes outside the pending chunks."));
#endif
	}

	static void SetPendingChunkBit(int32 ChunkIndex, FChunkBitMask& PendingChunks)
	{
		PendingChunks.PadToNum(ChunkIndex + 1, false);
		PendingChunks.SetBit(ChunkIndex);
	}

	static void SetPendingBit(int32 Id, FChunkBitMask& Pending, FChunkBitMask& PendingChunks)
	{
		Pending.PadToNum(Align(Id + 1, ChunkSize), false);
		Pending.SetBit(Id);
		SetPendingChunkBit(Id / ChunkSize, PendingChunks);
	}

	int32 GetMaxAllocatedIdChunked() const
	{
		//
		int32 LastUsedChunk = AllocatedChunkMask.FindLastSetBit();
		static_assert(INDEX_NONE == -1, "We assume INDEX_NONE is -1 such that we can use that value to set the sizes directly");
		return (LastUsedChunk + 1) * ChunkSize;
	}

	/** Number of currently allocated (live) ids, NOT the size of the id domain - see GetMaxAllocatedIdChunked for that. */
	int32 GetNumAllocatedIds() const
	{
		return NumAllocatedIds;
	}

	FChunkBitMask AllocatedChunkMask;

	struct FAllocateChunkInfo
	{
		int32 TypeId = INDEX_NONE;
		int32 LocalChunkIndex = INDEX_NONE;
	};
	TArray<FAllocateChunkInfo> AllocatedChunkInfo;

	struct FTypeAllocator
	{
		struct FChunkInfo
		{
			bool operator <(const FChunkInfo& B) const { return Index < B.Index; }
			uint32 Index : 24;
			uint32 Count : 8;
		};
		TArray<FChunkInfo> ChunkInfos;
	};

	SIZE_T GetAllocatedSize() const 
	{
		return AllocatedIdMask.GetAllocatedSize() + HoleMask.GetAllocatedSize() + TypeAllocators.GetAllocatedSize();
	}


	FChunkBitMask AllocatedIdMask;
	/** Deferred mode: ids reserved and freed since the last commit, still counted in their chunk; not reusable until the commit, which destructs their Immediate elements. */
	FChunkBitMask HoleMask;

	int32 NumAllocatedIds = 0;
	bool bShouldConsolidate = false;
	TArray<FTypeAllocator> TypeAllocators;
};

class FBaseDataManager;

/** When Allocate and Free take effect, see TDataManager. */
enum class EAllocationMode : uint8
{
	/** Allocate and Free only between UnlockAllocations and LockAllocations; the id's data exists at once. */
	Windowed,
	/**
	 * Allocate and Free at any time.
	 * The allocator state is a tracked resource: the render thread syncs with tasks that declared it (FParameters::Allocations, ReadAllocations), and a task must declare it, also to read it (IsValidIndex, IsLiveIndex, id views).
	 * Allocate, Free and the commit also write every Immediate array of the manager.
	 * The committed ids (IsValidIndex, views, the other arrays) change only at LockAllocations.
	 * A reserved id is committed and marked added at the next LockAllocations.
	 * A freed committed id is marked deleted at the next BeginPreUpdate and returned at the LockAllocations after it; a reserved id freed before any commit is released at the next LockAllocations.
	 * An id is live (IsLiveIndex) from Allocate to Free, see EMapping::Immediate.
	 */
	Deferred,
};

/** What happens to marks made after LockDirty, see TBaseDataArray::LockDirty. */
enum class EDirtyLockMode : uint8
{
	/** Marks after locking assert at the call site, but are kept (same as swap), this is used to detect unexpected cases where a process wants the full modification state before processing. */
	LockForUpdate,
	/** Marks after locking will be visible next frame, current frame mask is constant from here. */
	LockAndAccumulate,
};

class FBaseDataArray
{
public:
	FBaseDataArray(FBaseDataManager& InManager, const TCHAR* InDataTypeName);
	UE_NONCOPYABLE(FBaseDataArray);

	/** Returns the resource ID to the lifetime domain; render thread, outside any sync scope (see FDependencyManager::FreeResourceId). */
	virtual ~FBaseDataArray();

	virtual void UpdateAllocations(int32 Num, const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask) = 0;

	/** Merges any pending CoW writes back into committed storage. No-op by default. */
	virtual void CommitCoWWrites() {}

	virtual SIZE_T GetAllocatedSize() const = 0;

	int32 GetRegistrationId() const { return RegistrationId; }

	const TCHAR* GetDataTypeName() const { return DataTypeName; }

	/** Dependency-tracking resource ID, in the owning dependency manager's ID space. */
	int32 GetResourceId() const { return ResourceId; }

	FBaseDataManager& GetManager() const { return Manager; }

protected:
	friend FBaseDataManager;
	template <typename InDataTraitsType> 
	friend class TDataManager;

	FBaseDataManager& Manager;
	int32 RegistrationId = INDEX_NONE;
	int32 ResourceId = INDEX_NONE;
	const TCHAR* DataTypeName = TEXT("");

#if SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC
private:
	// Layout: bits 48..63 = writer ctx, 32..47 = single-reader ctx, 16..31 = writer depth,
	// 0..15 = reader depth. All four fields are 16-bit.
	static constexpr uint64 WriterShift      = 48;
	static constexpr uint64 ReaderCtxShift   = 32;
	static constexpr uint64 WriterCountShift = 16;
	static constexpr uint64 CtxMask          = 0xFFFFull;
	static constexpr uint64 CountMask        = 0xFFFFull;

	static uint32 UnpackWriter(uint64 S)        { return uint32((S >> WriterShift)      & CtxMask); }
	static uint32 UnpackReaderContext(uint64 S) { return uint32((S >> ReaderCtxShift)   & CtxMask); }
	static uint32 UnpackWriterCount(uint64 S)   { return uint32((S >> WriterCountShift) & CountMask); }
	static uint32 UnpackReaderCount(uint64 S)   { return uint32(S & CountMask); }

	static uint64 Pack(uint32 W, uint32 RC, uint32 WC, uint32 R)
	{
		return (uint64(W  & CtxMask)   << WriterShift)
			 | (uint64(RC & CtxMask)   << ReaderCtxShift)
			 | (uint64(WC & CountMask) << WriterCountShift)
			 | uint64(R & CountMask);
	}

	mutable std::atomic<uint64> AccessState{0};

	// Atomically read-modify-write AccessState. The transform receives the unpacked current
	// state and must return the desired packed state. It may be invoked repeatedly under
	// contention, so it must be pure (no externally visible side effects beyond the assertions
	// it embeds). ReaderId tracks "the shared id of all current readers, or 0 if the readers
	// have mixed ids" — install on the 0 -> 1 transition, keep across N -> N+1 when the new
	// reader matches, clear when mixed. Promotion (BeginWrite while readers exist) is allowed
	// only when all current readers share the writer's context.
	template <typename TransformFunc>
	void TransitionState(TransformFunc&& Transform) const;

public:
	RENDERCORE_API void BeginRead(uint32 DebugId) const;
	RENDERCORE_API void EndRead(uint32 DebugId) const;
	RENDERCORE_API void BeginWrite(uint32 DebugId);
	RENDERCORE_API void EndWrite(uint32 DebugId);
#else // !SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC
public:
	SCENE_DATA_FORCEINLINE void BeginRead(uint32 /*DebugId*/) const {}
	SCENE_DATA_FORCEINLINE void EndRead(uint32 /*DebugId*/) const {}
	SCENE_DATA_FORCEINLINE void BeginWrite(uint32 /*DebugId*/) {}
	SCENE_DATA_FORCEINLINE void EndWrite(uint32 /*DebugId*/) {}
#endif // SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC
};

#if SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC
RENDERCORE_API uint16& GetDebugIdRef();
RENDERCORE_API uint16  GetEffectiveDebugId();
RENDERCORE_API UE::FInheritedContextExtension& GetDebugIdExtension();
#else
FORCEINLINE uint16 GetEffectiveDebugId() { return 0; }
#endif

/**
 * The per-task access-rights container installed in TLS by FTaskAccessScope: one typed access context per
 * participating data manager, the base context, and whether these rights are entered by several concurrent
 * workers (parallel access) rather than one task body.
 */
class FExternalAccessContextContainer
{
public:
	static constexpr int32 MaxManagerTypes = 8;

	void Set(uint32 TypeIndex, FBaseAccessContext* Context)
	{
		check(Entries[TypeIndex] == nullptr);
		Entries[TypeIndex] = Context;
	}

	template <typename ManagerType>
	FBaseAccessContext* Get() const
	{
		return Entries[ManagerType::GetManagerTypeIndex()];
	}

	void SetBase(FBaseAccessContext* Context)
	{
		check(BaseEntry == nullptr);
		BaseEntry = Context;
	}

	FBaseAccessContext* GetBase() const { return BaseEntry; }

	RENDERCORE_API static uint32 AllocateManagerTypeIndex(const TCHAR* ManagerTypeName);

	/**
	 * True when these rights are handed to several concurrent workers rather than to one task body
	 * (CaptureParallelTaskAccess). Immutable once captured; nested captures inherit it by copy.
	 */
	bool bParallelAccess = false;

private:
	TStaticArray<FBaseAccessContext*, MaxManagerTypes> Entries = {};
	FBaseAccessContext* BaseEntry = nullptr;
};

RENDERCORE_API const FExternalAccessContextContainer*& GetExternalAccessContextsRef();

#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
/**
 * True while the calling thread runs a body that shares its access rights with other workers running
 * concurrently (see SceneData::ParallelFor) - a property of the rights container currently entered.
 * Anything that mutates state shared by the whole declared access - outside a write view created with
 * EWriteViewFlags::ParallelAccess - is unsafe from such a body even though the access itself is declared,
 * and the write paths check against it.
 */
SCENE_DATA_FORCEINLINE bool IsParallelAccess()
{
	const FExternalAccessContextContainer* Contexts = GetExternalAccessContextsRef();
	return Contexts && Contexts->bParallelAccess;
}
#else
SCENE_DATA_FORCEINLINE bool IsParallelAccess() { return false; }
#endif
class FBaseDataManager
{
public:
	class FBaseDirtyState;
	explicit FBaseDataManager(FLifetimeDomain& InLifetimeDomain, EAllocationMode InAllocationMode = EAllocationMode::Windowed)
		: LifetimeDomain(InLifetimeDomain)
		, AllocationMode(InAllocationMode)
	{
	}
	FBaseDataManager(const FBaseDataManager&) = delete;
	FBaseDataManager(FBaseDataManager&& Other) = delete;
	void operator=(FBaseDataManager&& Other) = delete;
	virtual ~FBaseDataManager() = default;

	int32 AllocateInternal(int32 TypeId, FBaseDirtyState& DirtyState)
	{
		check(!bLocked);

		int32 Result = IdAllocator.Allocate(TypeId);
		DirtyState.MarkAdded(Result);
		return Result;
	}

	void FreeInternal(int32 Index, FBaseDirtyState& DirtyState)
	{
		check(!bLocked);
		DirtyState.MarkDeleted(Index);
		IdAllocator.Free(Index);
	}

	bool AreAllocationsLocked() const { return bLocked; }

protected:
	void LockAllocationsInternal(const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask)
	{
		check(CurrentProcessingStage == EProcessingStage::Update);
		IdAllocator.Consolidate();

		int32 NumSlots = IdAllocator.GetMaxAllocatedIdChunked();
		for (FBaseDataArray* DataArray : DataArrays)
		{
			// Some data arrays are not allocated.
			if (DataArray)
			{
				DataArray->UpdateAllocations(NumSlots, DeletedMask, AddedMask);
			}
		}
	}

public:

	int32 GetMaxId() const
	{
		check(bLocked);
		return IdAllocator.GetMaxAllocatedIdChunked();
	}

	int32 Num() const
	{
		return IdAllocator.GetNumAllocatedIds();
	}

	/** Returns the allocator's per-ID allocation bit mask (one bit per slot, true = allocated).
	 *  Used by TDataArray<Direct> to find live elements without a separate ValidMask. */
	const FChunkBitMask& GetAllocatedIdMask() const { return IdAllocator.AllocatedIdMask; }

	/** Returns the allocator's per-chunk allocation bit mask (one bit per 64-id chunk). */
	const FChunkBitMask& GetAllocatedChunkMask() const { return IdAllocator.AllocatedChunkMask; }

	class FBaseDirtyState
	{
	public:
		FBaseDirtyState(const FBaseDataManager* InOwner) : Owner(InOwner) {}

		/** Per-member dirty-lock state: EDirtyLockMode plus the unlocked default. */
		enum class ELockState : uint8
		{
			Unlocked,
			Locked,
			Swapped,
		};

		void MarkDirty(int32 MemberId, int32 ElementIndex)
		{
			checkf(!IsParallelAccess(), TEXT("Marking %s dirty from a parallel body through the serial path - parallel bodies mark through a view created with EWriteViewFlags::ParallelAccess."), Owner->DataArrays[MemberId]->GetDataTypeName());
			FHierarchicalDirtyMask& Mask = ResolveMaskForMarking(MemberId);
			Mask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());
			Mask.SetBit(ElementIndex);
		}

		/** Sizes the per-member state ahead of the first LockAllocations, for arrays the commit marks before LockAllocations sizes it. Construction time only. */
		void EnsureMemberCount(int32 NumMembers)
		{
			DirtyMasks.SetNum(FMath::Max(DirtyMasks.Num(), NumMembers));
			NextDirtyMasks.SetNum(FMath::Max(NextDirtyMasks.Num(), NumMembers));
			LockStates.SetNum(FMath::Max(LockStates.Num(), NumMembers));
		}

		/** Parallel marking: BeginParallelMarking pre-sized the mask and switched it to bits-only mode (checked), so there is no PadToNum here. */
		void MarkDirtyParallel(int32 MemberId, int32 ElementIndex)
		{
			ResolveMaskForMarking(MemberId).SetBitParallel(ElementIndex);
		}

		/** ElementMask: sparse storage passes its valid mask, so that only constructed elements are marked. */
		void MarkAllDirty(int32 MemberId, const FChunkBitMask* ElementMask = nullptr)
		{
			FHierarchicalDirtyMask& Mask = ResolveMaskForMarking(MemberId);
			Mask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());

			const FChunkBitMask& AllocatedMask = Owner->GetAllocatedIdMask();
			for (FChunkBitMask::FSetBitIterator ChunkIt(Owner->IdAllocator.AllocatedChunkMask); ChunkIt; ++ChunkIt)
			{
				const int32 ChunkIndex = ChunkIt.GetIndex();
				const uint64 Word = AllocatedMask.GetChunkWord(ChunkIndex) & (ElementMask ? ElementMask->GetChunkWord(ChunkIndex) : ~0ULL);
				if (Word != 0ULL)
				{
					Mask.SetChunkWord(ChunkIndex, Word);
				}
			}
		}

		/** Deferred commit: marks the elements of added ids dirty, in the next update if the member's marks are locked. */
		void MarkAddedElementsDirty(int32 MemberId, const FChunkBitMask& ElementMask)
		{
			if (AddedMask.IsEmpty())
			{
				return;
			}
			FHierarchicalDirtyMask& Mask = GetLockState(MemberId) == ELockState::Unlocked ? DirtyMasks[MemberId] : NextDirtyMasks[MemberId];
			Mask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());
			const FChunkBitMask& AddedBits = AddedMask.GetBits();
			for (FChunkBitMask::FSetBitIterator ChunkIt(AddedMask.GetChunkSummary()); ChunkIt; ++ChunkIt)
			{
				const int32 ChunkIndex = ChunkIt.GetIndex();
				const uint64 Word = AddedBits.GetChunkWord(ChunkIndex) & ElementMask.GetChunkWord(ChunkIndex);
				if (Word != 0ULL)
				{
					Mask.SetChunkWord(ChunkIndex, Word);
				}
			}
		}

		/**
		 * Prepares a member's dirty mask for marking from per-chunk-exclusive parallel workers: pre-sizes
		 * it so marking never reallocates, and switches it to bits-only marking. The summary/count stay
		 * stale until EndParallelMarking - zero further cost if nothing ever reads the mask.
		 */
		void BeginParallelMarking(int32 MemberId)
		{
			FHierarchicalDirtyMask& Mask = ResolveMaskForMarking(MemberId);
			Mask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());
			Mask.BeginParallelMarking();
		}

		/**
		 * Serial. Rebuilds the summary/count of a member's dirty marks after parallel marking, for
		 * consumers that read them (filters, iteration, IsEmpty). Covers the accumulate-mode mask too.
		 */
		void EndParallelMarking(int32 MemberId)
		{
			if (DirtyMasks.IsValidIndex(MemberId) && DirtyMasks[MemberId].IsParallelMarking())
			{
				DirtyMasks[MemberId].EndParallelMarking();
			}
			if (NextDirtyMasks.IsValidIndex(MemberId) && NextDirtyMasks[MemberId].IsParallelMarking())
			{
				NextDirtyMasks[MemberId].EndParallelMarking();
			}
		}

		bool IsParallelMarking(int32 MemberId) const
		{
			return (DirtyMasks.IsValidIndex(MemberId) && DirtyMasks[MemberId].IsParallelMarking())
				|| (NextDirtyMasks.IsValidIndex(MemberId) && NextDirtyMasks[MemberId].IsParallelMarking());
		}

		void SetDirtyLocked(int32 MemberId, EDirtyLockMode Mode)
		{
			check(LockStates[MemberId] == ELockState::Unlocked);
			LockStates[MemberId] = Mode == EDirtyLockMode::LockAndAccumulate ? ELockState::Swapped : ELockState::Locked;
		}

		ELockState GetLockState(int32 MemberId) const
		{
			return LockStates.IsValidIndex(MemberId) ? LockStates[MemberId] : ELockState::Unlocked;
		}

		/** Clears dirty marks, for bulk element teardown (see TDataArrayImpl::Reset). */
		void ResetMemberDirty(int32 MemberId)
		{
			checkf(GetLockState(MemberId) == ELockState::Unlocked, TEXT("Cannot reset a member's dirty marks after they have been locked for the update."));
			if (DirtyMasks.IsValidIndex(MemberId))
			{
				DirtyMasks[MemberId].Reset();
			}
			if (NextDirtyMasks.IsValidIndex(MemberId))
			{
				NextDirtyMasks[MemberId].Reset();
			}
		}

		/**
		 * Deferred commit, Immediate members: drops the marks at ids the commit left uncommitted, i.e. released holes and returned ids, so a mark never outlives its element.
		 * Covers the accumulate-mode mask, which ClearDeletedMarks leaves alone.
		 */
		void ClearUncommittedMarks(int32 MemberId, const FChunkBitMask& CommittedMask)
		{
			DirtyMasks[MemberId].ClearBitsNotIn(CommittedMask);
			NextDirtyMasks[MemberId].ClearBitsNotIn(CommittedMask);
		}

		/** Removes this update's deleted IDs from every member's dirty marks; dead IDs stay visible only in the deleted mask. */
		void ClearDeletedMarks()
		{
			if (DeletedMask.IsEmpty())
			{
				return;
			}
			for (FHierarchicalDirtyMask& Mask : DirtyMasks)
			{
				Mask.ClearBits(DeletedMask);
			}
		}

		bool IsDirty(int32 MemberId, int32 ElementIndex) const
		{
			return DirtyMasks.IsValidIndex(MemberId)
				&& DirtyMasks[MemberId].IsValidIndex(ElementIndex)
				&& DirtyMasks[MemberId][ElementIndex];
		}

		bool AreAnyDirty(int32 MemberId) const
		{
			return DirtyMasks.IsValidIndex(MemberId) 
				&& !DirtyMasks[MemberId].IsEmpty();
		}

		void MarkDeleted(int32 ElementIndex)
		{
			DeletedMask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());
			DeletedMask.SetBit(ElementIndex);
		}

		void MarkAdded(int32 ElementIndex)
		{
			AddedMask.PadToNum(Owner->IdAllocator.GetMaxAllocatedIdChunked());
			AddedMask.SetBit(ElementIndex);
		}

		void Reset()
		{
			DeletedMask.Reset();
			AddedMask.Reset();
			for (int32 MaskIndex = 0; MaskIndex < DirtyMasks.Num(); ++MaskIndex)
			{
				DirtyMasks[MaskIndex].Reset();
				// IsEmpty checks for staleness: a mask still stale at end of update is a leaked ParallelAccess view or a missed manual resummarize.
				if (NextDirtyMasks.IsValidIndex(MaskIndex) && !NextDirtyMasks[MaskIndex].IsEmpty())
				{
					// Any dirty marks done after locking becomes visible at this point.
					// The swap lets us retain both allocations for reuse.
					Swap(DirtyMasks[MaskIndex], NextDirtyMasks[MaskIndex]);
				}
			}
			for (ELockState& LockState : LockStates)
			{
				LockState = ELockState::Unlocked;
			}
		}

		void LockAllocations(int32 NumMembers)
		{
			DirtyMasks.SetNum(NumMembers);
			NextDirtyMasks.SetNum(NumMembers);
			LockStates.SetNum(NumMembers);
			
			ClearDeletedMarks();
		}

		FHierarchicalDirtyMask DeletedMask;
		FHierarchicalDirtyMask AddedMask;
		TArray<FHierarchicalDirtyMask> DirtyMasks;
		/** Marks made after LockDirty are stored here, while reads see the DirtyMasks still. Becomes DirtyMasks at Reset. */
		TArray<FHierarchicalDirtyMask> NextDirtyMasks;
		TArray<ELockState> LockStates;
		const FBaseDataManager* Owner = nullptr;

	private:
		FHierarchicalDirtyMask& ResolveMaskForMarking(int32 MemberId)
		{
			const ELockState LockState = GetLockState(MemberId);
			if (LockState != ELockState::Unlocked)
			{
				checkf(LockState != ELockState::Locked, TEXT("The dirty marks for %s are locked for the rest of this update."), Owner->DataArrays[MemberId]->GetDataTypeName());
				return NextDirtyMasks[MemberId];
			}
			return DirtyMasks[MemberId];
		}
	};

	EAllocationMode GetAllocationMode() const { return AllocationMode; }

protected:
	friend class FParameters;
	template <typename DataType, typename StorageType, typename ManagerType> friend struct TDataArrayImpl;

	/** Deferred mode: the tracked resource covering the allocator state (committed ids, PendingMask, PendingChunks, chunk infos). */
	int32 GetAllocationResourceId() const { return AllocationResourceId; }
	int32 GetDirtyStateResourceId() const { return DirtyStateResourceId; }

	/** Construction time only. */
	void RegisterImmediateArray(FBaseDataArray& Array)
	{
		ImmediateArrays.Add(&Array);
	}

	/** Write access to the allocator state: the allocation resource and every Immediate array, so their accesses order against the write. */
	struct FAllocatorWriteScope
	{
		FAllocatorWriteScope(const FBaseDataManager& InManager, FBaseAccessContext& InContext)
			: Manager(InManager)
			, Context(InContext)
		{
			Context.BeginWriteAccess(Manager.AllocationResourceId);
			for (const FBaseDataArray* Array : Manager.ImmediateArrays)
			{
				Context.BeginWriteAccess(Array->GetResourceId());
			}
		}

		~FAllocatorWriteScope()
		{
			for (const FBaseDataArray* Array : Manager.ImmediateArrays)
			{
				Context.EndWriteAccess(Array->GetResourceId());
			}
			Context.EndWriteAccess(Manager.AllocationResourceId);
		}

		UE_NONCOPYABLE(FAllocatorWriteScope);

		const FBaseDataManager& Manager;
		FBaseAccessContext& Context;
	};

	/** Deferred mode: reservations or frees are waiting for the next update. Caller holds read access to the allocation resource. */
	bool HasDeferredAllocationsInternal() const
	{
		return PendingChunks.FindFrom(true, 0) != INDEX_NONE;
	}

	/** Deferred mode: Index is allocated and not freed (committed xor pending). Unvalidated; caller holds access to the allocation resource or to an Immediate array (see TDataManager::IsLiveIndex). */
	SCENE_DATA_FORCEINLINE bool IsLiveIndexInternal(int32 Index) const
	{
		const bool bCommitted = IdAllocator.AllocatedIdMask.IsValidIndex(Index) && IdAllocator.AllocatedIdMask[Index];
		const bool bPending = PendingMask.IsValidIndex(Index) && PendingMask[Index];
		return bCommitted != bPending;
	}

	SCENE_DATA_FORCEINLINE void CheckLiveIndexInternal(int32 Index) const
	{
		checkf(IsLiveIndexInternal(Index), TEXT("Accessing id %d of %s, which is not allocated or was freed."), Index, DebugTypeName);
	}

	/** BeginPreUpdate, deferred mode: the committed ids freed so far are marked deleted, to be returned at the next LockAllocations. */
	void CaptureDeferredDeletes(FBaseDirtyState& DirtyState)
	{
		checkf(DirtyState.DeletedMask.IsEmpty(), TEXT("%s: deletes marked outside the deferred commit."), DebugTypeName);
		bool bPadded = false;
		for (FChunkBitMask::FSetBitIterator ChunkIt(PendingChunks); ChunkIt; ++ChunkIt)
		{
			const int32 ChunkIndex = ChunkIt.GetIndex();
			const uint64 FreedWord = IdAllocator.AllocatedIdMask.GetChunkWord(ChunkIndex) & PendingMask.GetChunkWord(ChunkIndex);
			if (FreedWord != 0ULL)
			{
				if (!bPadded)
				{
					DirtyState.DeletedMask.PadToNum(IdAllocator.GetMaxAllocatedIdChunked());
					bPadded = true;
				}
				DirtyState.DeletedMask.SetChunkWord(ChunkIndex, FreedWord);
			}
		}
	}

public:
	int32 RegisterDataArray(FBaseDataArray* Array)
	{
		int32 RegistrationId = DataArrays.Num();
		DataArrays.Emplace(Array);
		return RegistrationId;
	}

	int32 GetMaxRegistrationId() const
	{
		return DataArrays.Num();
	}

	// CommitAllCoWWrites lives on TDataManager — it needs the access-context type and DirtyState,
	// neither of which is visible at the base.

	/** */
	EProcessingStage CurrentProcessingStage = EProcessingStage::None;


	/** Debug toggle: when true, the data array specializations dump a callstack on every write
	 *  taken outside the update window (CurrentProcessingStage == None).  Useful for finding
	 *  unexpected writers; left off in production builds. */
	RENDERCORE_API static bool bLogOutsideUpdateWrites;

	/** Debug toggle: when true, the dependency manager dumps a callstack each time the root
	 *  context blocks waiting on a pending task (e.g. an in-flight writer that the render thread
	 *  is forced to serialize with). Useful for finding RT stalls; left off in production. */
	RENDERCORE_API static bool bLogRootContextWaits;

	SIZE_T GetAllocatedSize() const
	{
		SIZE_T Total = IdAllocator.GetAllocatedSize() + PendingMask.GetAllocatedSize() + PendingChunks.GetAllocatedSize();
		for (FBaseDataArray* Array : DataArrays)
		{
			Total += Array->GetAllocatedSize();
		}
		return Total;
	}

	TConstArrayView<FBaseDataArray*> GetDataArrays() const { return DataArrays; }

	FLifetimeDomain& GetLifetimeDomain() const { return LifetimeDomain; }

	FDependencyManager& GetDependencyManager() const;

	FBaseAccessContext& GetRootAccessContext() const;

	/** Concrete manager type name for validation messages, set by TDataManager. */
	const TCHAR* GetDebugTypeName() const { return DebugTypeName; }

	/**
	 * The processing stage governing an access through the given context: the launch-time stage for a task context,
	 * the live stage for root (render thread) access.
	 */
	EProcessingStage GetProcessingStage(const FBaseAccessContext& AccessContext, EAccessContextValidationMode AccessContextValidationMode) const
	{
		if (AccessContext.IsRoot())
		{
			// Off-RT call to root context (only path that leads to this function), suppress checks to allow legacy tasks to access data unsafely.
			if (AccessContextValidationMode == EAccessContextValidationMode::AllowInvalidRootAccess && !IsInRenderingThread())
			{
				return EProcessingStage::None;
			}

			check(IsInRenderingThread());
			return CurrentProcessingStage;
		}
		// Task contexts for a data manager are FDataManagerAccessContext created for that manager (Detail::PrepareChildAccessContexts);
		// an explicit-context view API call can hand over the wrong one, which these checks catch.
		checkf(AccessContext.IsDataManagerContext(), TEXT("Accessing %s through a task context that is not a data-manager context (e.g. the base context TResources use)."), DebugTypeName);
		const FDataManagerAccessContext& ManagerContext = static_cast<const FDataManagerAccessContext&>(AccessContext);
		checkf(&ManagerContext.Manager == this, TEXT("Accessing %s through the task context of another data manager (%s)."), DebugTypeName, ManagerContext.Manager.DebugTypeName);
		return ManagerContext.ProcessingStage;
	}

protected:
	/** Transitions CurrentProcessingStage. */
	void SetProcessingStage(EProcessingStage NewStage);

	FLifetimeDomain& LifetimeDomain;
	/** The committed ids, which the data arrays are sized and iterated by. */
	FIdAllocator IdAllocator;
	TArray<FBaseDataArray*> DataArrays;
	bool bLocked = true;
	const TCHAR* DebugTypeName = TEXT("");

	EAllocationMode AllocationMode = EAllocationMode::Windowed;
	/** Deferred mode only: orders access to the allocator state (committed and pending), Allocate/Free and the commit. */
	int32 AllocationResourceId = INDEX_NONE;
	/** Orders the render thread's dirty-state writes (BeginPreUpdate on) after EndUpdate's reset. */
	int32 DirtyStateResourceId = INDEX_NONE;
	/** Deferred mode only: the Immediate arrays, which Allocate, Free and the commit write as well (they read the pending state). */
	TArray<FBaseDataArray*, TInlineAllocator<4>> ImmediateArrays;
	/** Deferred mode: one bit per id that flips at the next commit (reserved, or committed and freed). */
	FChunkBitMask PendingMask;
	/** Deferred mode: one bit per chunk touched by a deferred op since the last commit, or holding a pending bit. Conservative. */
	FChunkBitMask PendingChunks;
};

template <typename ManagerType>
struct TBaseDataArray : public FBaseDataArray
{
public:
	using FDataManager = ManagerType;

	TBaseDataArray(FDataManager& InDataManager, const TCHAR* DataTypeName)
	:	FBaseDataArray(InDataManager, DataTypeName)
	,	DataManager(InDataManager) {}


	/**
	 * Marking dirty is a write on this array's resource and follows the same rules as the per-element data
	 * accessors (Set/GetWriteReference): not synchronized, but validated (when checks are enabled) - in a task
	 * it must be covered by a declared Write, and on the root context it is render-thread only and must not
	 * race outstanding tasks (in particular the EndUpdate task that retires the dirty state). To synchronize,
	 * take a write view (preferred, one scope per marking loop) or perform an explicit Wait.
	 */
	void MarkDirty(typename FDataManager::FId Id)
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FWriteScope Scope(DataManager.ResolveAccessContext(), GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		MarkDirtyInternal(Id);
	}

	/** 
	 * Marks every allocated ID dirty, for the cases where a global input invalidates all elements at once 
	 * Being a bulk-operation it automatically syncs if performed on the render thread.
	 */
	void MarkAllDirty()
	{
		FBaseAccessContext::FWriteScope Scope(DataManager.ResolveAccessContext(), GetResourceId());
		MarkAllDirtyInternal();
	}

	bool IsDirty(FDataManager::FId Id) const
	{
		return IsValidId(Id) && DataManager.IsDirty(GetRegistrationId(), Id);
	}

	bool IsValidId(FDataManager::FId Id) const
	{
		return DataManager.IsValidIndex(Id, *this);
	}

	bool AreAnyDirty() const
	{
		return DataManager.AreAnyDirty(GetRegistrationId());
	}

	/**
	 * Closes this array's dirty marks to further marking for the rest of the update. They can still be read, but new marks will not be visible.
	 * There are two modes:
	 *  EDirtyLockMode::LockForUpdate (default) - triggers a check if any marks are done after the lock, and before EndUpdate(), this should be used to detect unexpected writes.
	 *  EDirtyLockMode::LockAndAccumulate - Permits writing after the lock, which then writes into a new dirty state. These marks will not be visible until _after_ EndUpdate()
	 */
	void LockDirty(EDirtyLockMode Mode = EDirtyLockMode::LockForUpdate)
	{
		// Locking needs to validate and sync wrt writers only, as readers are unaffected (the read mask stays in place).
		FBaseAccessContext::FReadScope Scope(DataManager.ResolveAccessContext(), GetResourceId());
		DataManager.LockDirty(GetRegistrationId(), Mode);
	}

	/**
	 * Enable Copy-on-write for this data array, such that values from before modification can be accessed (via GetPreviousValue).
	 * Off by default, The toggle is one-way and stays enabled for the lifetime of the data array.
	 * Must only be called during registration phase, e.g., ISceneExtension::InitExtension.
	 */
	void EnableCopyOnWrite()
	{
		checkf(!DataManager.GetLifetimeDomain().IsRegistrationFinalized(), TEXT("EnableCopyOnWrite must be called before the lifetime domain's FinalizeRegistration, e.g. from ISceneExtension::InitExtension."));
		bEnableCopyOnWrite = true;
	}

	bool IsCopyOnWriteEnabled() const { return bEnableCopyOnWrite; }

	FDataManager& DataManager;
	bool bEnableCopyOnWrite = false;

	/** Everything a write view must set up front so that per-chunk-exclusive workers can then use it concurrently. */
	void BeginParallelAccessInternal()
	{
		DataManager.DirtyState.BeginParallelMarking(GetRegistrationId());
	}

	/**
	 * Called from the flagged write view's destructor: rebuilds the dirty-mark summary/count after
	 * parallel-access writes (EWriteViewFlags::ParallelAccess).
	 */
	void EndParallelAccessInternal()
	{
		DataManager.DirtyState.EndParallelMarking(GetRegistrationId());
	}

	/** True while parallel-write state is unhealed: a still-open ParallelAccess write view or a missed resummarize. */
	bool IsParallelAccessActive() const
	{
		return DataManager.DirtyState.IsParallelMarking(GetRegistrationId());
	}

protected:
	/** Raw mark for callers already inside an access scope (write views, scoped per-element accessors). */
	void MarkDirtyInternal(typename FDataManager::FId Id)
	{
		DataManager.MarkDirty(GetRegistrationId(), Id);
	}

	/** As MarkDirtyInternal, from per-chunk-exclusive parallel workers; the mask must be in parallel-marking mode (checked). */
	void MarkDirtyInternalParallel(typename FDataManager::FId Id)
	{
		DataManager.MarkDirtyParallel(GetRegistrationId(), Id);
	}

	void MarkAllDirtyInternal()
	{
		DataManager.MarkAllDirty(GetRegistrationId());
	}
};

enum class EMapping
{
	Direct,
	Sparse,
	DirtyFlag, // Implies no actual data storage.
	/**
	 * Sparse elements living from Allocate to Free on a deferred-mode manager, uncommitted ids included.
	 * Tracked under a resource of their own, which Allocate, Free and the commit write as well, so access is ordered with them; declaring the array covers its liveness checks (Contains, element access), not the manager's allocator queries.
	 * The first write constructs an element; after Free, accessing the id is an error, Contains is false and iteration skips it; the element is destructed at the LockAllocations that returns the id.
	 * No copy-on-write or parallel access.
	 * Id views and filters yield committed ids, which include ids freed since the last commit: guard element access with Contains.
	 * Num() and GetValidMask() count the elements of freed ids too, until the commit destructs them.
	 * Only committed ids are marked dirty: every element of an id a commit adds is dirty in that update, whenever it was written (the next one if its marks are locked), and dirty marks at ids the commit returns are cleared there.
	 */
	Immediate,
	NUM
};

/** Optional behaviors for write views. */
enum class EWriteViewFlags : uint8
{
	None = 0,

	/**
	 * The view will be accessed by concurrently running workers (e.g. a SceneData::ParallelFor body), each owning whole id-allocator chunks. 
	 * Prepares the array for that at view construction by presizing anything that might otherwise need to grow lazily (dirty mask, sparse chunk tables).
	 * Also marks the data structures to defer building summary data (that would otherwise require atomics).
	 * When a view created with this flag goes out of scope, the summary data is rebuilt.
	 */
	ParallelAccess = 1 << 0,
};
ENUM_CLASS_FLAGS(EWriteViewFlags);

/**
 * Read/write array view, will mark elements dirty on access so never use for read-only purposes!
 * Delegates all dirty-marking and element lookup to the owning array's own methods.
 */
template <typename ArrayType>
class TDataArrayWriteView : public FBaseAccessContext::FWriteScope
{
public:
	using FData = typename ArrayType::FData;
	using FId   = typename ArrayType::FDataManager::FId;
	using FAccessContext   = typename ArrayType::FDataManager::FAccessContext;

	explicit TDataArrayWriteView(ArrayType& InArray, FAccessContext& InAccessContext, EWriteViewFlags InFlags = EWriteViewFlags::None)
		: FBaseAccessContext::FWriteScope(InAccessContext, InArray.GetResourceId())
		, Array(InArray)
		, ProcessingStage(InArray.DataManager.GetProcessingStage(InAccessContext, EAccessContextValidationMode::RequireValidContext))
		, DebugIdCached(SceneData::GetEffectiveDebugId())
		, bParallelAccess(EnumHasAnyFlags(InFlags, EWriteViewFlags::ParallelAccess))
	{
		// Views are created by the thread owning the access and lent to workers; a view constructed inside a
		// parallel body would open/close its write scope concurrently with its siblings.
		checkf(!IsParallelAccess(), TEXT("Write views cannot be created inside a parallel body - create the view outside and capture it."));
		Array.BeginWrite(DebugIdCached);
		if (bParallelAccess)
		{
			Array.BeginParallelAccessInternal();
		}
	}

	~TDataArrayWriteView()
	{
		if (bParallelAccess)
		{
			// The view's close is the natural serial point in every context (task body or root), bounding the
			// stale window to the view's lifetime. Any parallel loop over the view has completed by now: the
			// workers borrow the view by reference, so it must outlive them.
			Array.EndParallelAccessInternal();
		}
		Array.EndWrite(DebugIdCached);
	}

	SCENE_DATA_FORCEINLINE bool IsValidId(FId Id) const { return Array.IsValidId(Id); }

	SCENE_DATA_FORCEINLINE bool Contains(FId Id) const { return Array.Contains(Id); }

	/**
	 * Note: Access through write view marks the element dirty.
	 * For Sparse arrays this also default-constructs the element if absent (get-or-add semantics).
	 * Element arrays return FData&; the bit-backed bool array returns an assignable proxy.
	 */
	SCENE_DATA_FORCEINLINE decltype(auto) operator[](FId Id)
	{
		// Deliberately one-directional: a parallel body requires a flagged view, but a flagged view is also legal from the serial owner.
		checkf(bParallelAccess || !IsParallelAccess(), TEXT("Writing %s from a parallel body through a view created without EWriteViewFlags::ParallelAccess."), Array.GetDataTypeName());
		// One predictable branch here; a view whose flag becomes a compile-time property later calls one instantiation directly.
		if (bParallelAccess)
		{
			return Array.template GetWriteReferenceInternal<true>(Id, ProcessingStage);
		}
		return Array.template GetWriteReferenceInternal<false>(Id, ProcessingStage);
	}

	/**
	 * Marks an element dirty without writing it.
	 */
	SCENE_DATA_FORCEINLINE void MarkDirty(FId Id)
	{
		checkf(bParallelAccess || !IsParallelAccess(), TEXT("Marking %s from a parallel body through a view created without EWriteViewFlags::ParallelAccess."), Array.GetDataTypeName());
		if (bParallelAccess)
		{
			Array.MarkDirtyInternalParallel(Id);
		}
		else
		{
			Array.MarkDirtyInternal(Id);
		}
	}

	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask() const { return Array.GetValidMask(); }

	struct FIterator
	{
		TDataArrayWriteView& View;
		int32 CurrentIndex;

		SCENE_DATA_FORCEINLINE FIterator(TDataArrayWriteView& InView, int32 InIndex)
		: View(InView)
		, CurrentIndex(InIndex)
		{}

		SCENE_DATA_FORCEINLINE bool operator!=(const FIterator& Other) const { return CurrentIndex != Other.CurrentIndex; }

		SCENE_DATA_FORCEINLINE decltype(auto) operator*() { return View[FId{CurrentIndex}]; }

		SCENE_DATA_FORCEINLINE FIterator& operator++()
		{
			CurrentIndex = View.FindNextElement(CurrentIndex + 1);
			return *this;
		}
	};

	SCENE_DATA_FORCEINLINE FIterator begin() { return FIterator(*this, FindNextElement(0)); }
	SCENE_DATA_FORCEINLINE FIterator end()   { return FIterator(*this, INDEX_NONE); }

private:
	SCENE_DATA_FORCEINLINE int32 FindNextElement(int32 Start) const
	{
		if constexpr (ArrayType::SceneDataMapping == EMapping::Immediate)
		{
			return Array.FindNextLive(Start);
		}
		else
		{
			return GetValidMask().FindFrom(true, Start);
		}
	}

	ArrayType& Array;
	EProcessingStage ProcessingStage;
	uint16 DebugIdCached;
	bool bParallelAccess;
};


/**
 * Read-only array view. Delegates all element lookup to the owning array's own methods.
 *
 * A default-constructed view is empty: it references no array and opens no access scope.
 * This exists for callers whose source array is only conditionally present - typically one living on an optional scene extension.
 *
 * An empty view reports IsValid() == false, answers IsValidId()/Contains() with false, and iterates as an empty range.
 * Indexing one (operator[], GetPreviousValue) or asking for its valid mask is not allowed - guard with IsValid(), 
 * or with whatever condition decided the array was absent.
 */
template <typename ArrayType>
class TDataArrayReadView : public FBaseAccessContext::FReadScope
{
public:
	using FData = typename ArrayType::FData;
	using FId   = typename ArrayType::FDataManager::FId;
	using FAccessContext   = typename ArrayType::FDataManager::FAccessContext;

	/** Constructs an empty view. */
	TDataArrayReadView() = default;

	/** Moving leaves the source empty, so only the destination ends the read. Declaring this deletes the copy. */
	SCENE_DATA_FORCEINLINE TDataArrayReadView(TDataArrayReadView&& Other)
		: FBaseAccessContext::FReadScope(MoveTemp(Other))
		, Array(Other.Array)
		, ProcessingStage(Other.ProcessingStage)
		, DebugIdCached(Other.DebugIdCached)
	{
		Other.Array = nullptr;
	}

	SCENE_DATA_FORCEINLINE explicit TDataArrayReadView(const ArrayType& InArray, FAccessContext& InAccessContext)
		: FBaseAccessContext::FReadScope(InAccessContext, InArray.GetResourceId())
		, Array(&InArray)
		, ProcessingStage(InArray.DataManager.GetProcessingStage(InAccessContext, EAccessContextValidationMode::AllowInvalidRootAccess))
		, DebugIdCached(SceneData::GetEffectiveDebugId())
	{
		// Unhealed parallel-write state here means a ParallelAccess write view is still open (workers may
		// still be writing - a race) or its heal was skipped: either way a scoping bug, not a data bug.
		checkf(!InArray.IsParallelAccessActive(), TEXT("Creating a read view on %s with unhealed parallel-write state."), InArray.GetDataTypeName());
		Array->BeginRead(DebugIdCached);
	}

	SCENE_DATA_FORCEINLINE ~TDataArrayReadView()
	{
		if (IsValid())
		{
			Array->EndRead(DebugIdCached);
		}
	}

	SCENE_DATA_FORCEINLINE bool IsValid() const { return Array != nullptr; }

	SCENE_DATA_FORCEINLINE bool IsValidId(FId Id) const { return IsValid() && Array->IsValidId(Id); }

	SCENE_DATA_FORCEINLINE bool Contains(FId Id) const { return IsValid() && Array->Contains(Id); }

	/**
	 */
	SCENE_DATA_FORCEINLINE const FData& operator[](FId Id) const
	{
		check(IsValid());
		return Array->GetReadReferenceInternal(Id, ProcessingStage);
	}

	SCENE_DATA_FORCEINLINE const FData& GetPreviousValue(FId Id) const
	{
		check(IsValid());
		check(Array->IsCopyOnWriteEnabled());
		return Array->GetPrevReadReferenceInternal(Id, ProcessingStage);
	}

	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask() const
	{
		check(IsValid());
		return Array->GetValidMask();
	}

	struct FIterator
	{
		const TDataArrayReadView& View;
		int32 CurrentIndex;

		SCENE_DATA_FORCEINLINE FIterator(const TDataArrayReadView& InView, int32 InIndex)
		: View(InView)
		, CurrentIndex(InIndex)
		{}

		SCENE_DATA_FORCEINLINE bool operator!=(const FIterator& Other) const { return CurrentIndex != Other.CurrentIndex; }

		SCENE_DATA_FORCEINLINE const FData& operator*() const { return View[FId{CurrentIndex}]; }

		SCENE_DATA_FORCEINLINE FIterator& operator++()
		{
			CurrentIndex = View.FindNextElement(CurrentIndex + 1);
			return *this;
		}
	};

	SCENE_DATA_FORCEINLINE FIterator begin() const { return FIterator(*this, IsValid() ? FindNextElement(0) : INDEX_NONE); }
	SCENE_DATA_FORCEINLINE FIterator end()   const { return FIterator(*this, INDEX_NONE); }

private:
	SCENE_DATA_FORCEINLINE int32 FindNextElement(int32 Start) const
	{
		if constexpr (ArrayType::SceneDataMapping == EMapping::Immediate)
		{
			check(IsValid());
			return Array->FindNextLive(Start);
		}
		else
		{
			return GetValidMask().FindFrom(true, Start);
		}
	}

	const ArrayType* Array = nullptr;
	EProcessingStage ProcessingStage = EProcessingStage::MAX;
	uint16 DebugIdCached = 0;
};

/**
 * Base template, can't be instantiated because of pure virtual, specialized below for specific EMapping mappings.
 */
template <typename DataType, EMapping InSceneDataMapping, typename ManagerType>
struct TDataArray : public TBaseDataArray<ManagerType>
{
};

/**
 * Default chunk-allocator policy: routes through FMemory. Used for long-lived (multi-frame)
 * `Live` storage in TDenseStorage/TSparseStorage.
 */
struct FDefaultChunkAllocator
{
	static void* Malloc(SIZE_T Size, uint32 Alignment)      { return FMemory::Malloc(Size, Alignment); }
	static void  Free  (void* Ptr,  SIZE_T /*Size*/)        { FMemory::Free(Ptr); }
};

/**
 * Transient chunk-allocator policy: routes through the scene-rendering linear arena.
 * Memory is ref-counted per 64 KB block (see SceneRenderingAllocator.h) — `Free` decrements the
 * block's allocation count and reclaims the block when it hits zero. Used for `CopyOnWriteData`
 * snapshots, which only live during the Update window and are released in CommitCoWWrites.
 */
struct FSceneRenderingChunkAllocator
{
	static void* Malloc(SIZE_T Size, uint32 Alignment) { return FSceneRenderingAllocator::Malloc(Size, Alignment); }
	static void  Free(void* Ptr, SIZE_T /*Size*/)      { FSceneRenderingAllocator::Free(Ptr); }
};

/**
 * Chunk-pointer array providing raw-memory backing for the Direct and Sparse TDataArray
 * specializations.  ChunkSize is an explicit power-of-two template parameter; index decomposition
 * uses shift and mask for O(1) random access.
 *
 * The ChunkAllocatorType policy decides where chunk memory comes from — FDefaultChunkAllocator
 * (heap-backed) for long-lived storage, FSceneRenderingChunkAllocator for transient CoW snapshots.
 *
 * Lifetime split:
 *   - TChunkedStorage owns chunk *memory*: allocates chunks (EnsureChunkAllocated), frees them
 *     in ResizeChunks and its destructor, and reports its allocation footprint.
 *   - The caller owns element *lifetime* — it must destruct any constructed elements before
 *     the containing chunk is freed (via ResizeChunks shrink or TChunkedStorage destruction).
 *
 * Noncopyable: copying would alias chunk pointers and double-free on destruction. Move-only.
 */
template <typename DataType, int32 InChunkSize, bool bInLazyAlloc, typename ChunkAllocatorType = FDefaultChunkAllocator>
struct TChunkedStorage
{
	// If bLazyAlloc is true the chunks are initially nullptr, otherwise they are always allocated.
	static constexpr bool bLazyAlloc = bInLazyAlloc;
	static constexpr int32  ChunkSize  = InChunkSize;
	static_assert(ChunkSize > 0 && (ChunkSize & (ChunkSize - 1)) == 0, "TChunkedStorage ChunkSize must be a power of two");
	static constexpr uint32 ChunkShift = FGenericPlatformMath::FloorLog2((uint32)ChunkSize);
	static constexpr int32  ChunkMask  = ChunkSize - 1;
	static constexpr SIZE_T ChunkBytes = SIZE_T(ChunkSize) * sizeof(DataType);

	TChunkedStorage() = default;
	TChunkedStorage(const TChunkedStorage&) = delete;
	TChunkedStorage& operator=(const TChunkedStorage&) = delete;
	TChunkedStorage(TChunkedStorage&&) = default;
	TChunkedStorage& operator=(TChunkedStorage&&) = default;

	~TChunkedStorage()
	{
		for (DataType* Chunk : Chunks)
		{
			ChunkAllocatorType::Free(Chunk, ChunkBytes);
		}
	}

	SCENE_DATA_FORCEINLINE DataType& ElementAt(int32 Index)             { return Chunks[Index >> ChunkShift][Index & ChunkMask]; }
	SCENE_DATA_FORCEINLINE const DataType& ElementAt(int32 Index) const { return Chunks[Index >> ChunkShift][Index & ChunkMask]; }

	SCENE_DATA_FORCEINLINE void EnsureChunkAllocated(int32 ChunkIndex)
	{
		Chunks.PadToNum(ChunkIndex + 1, nullptr);
		if (Chunks[ChunkIndex] == nullptr)
		{
			Chunks[ChunkIndex] = static_cast<DataType*>(ChunkAllocatorType::Malloc(ChunkBytes, alignof(DataType)));
		}
	}

	SCENE_DATA_FORCEINLINE void EnsureAllocated(int32 ItemIndex)
	{
		EnsureChunkAllocated(ItemIndex >> ChunkShift);
	}

	/**
	 * Pre-sizes the chunk-pointer array (entries null, chunk blocks still lazy) so EnsureAllocated never grows
	 * it. Required before parallel first-touch: with the table in place, a worker's EnsureAllocated only touches
	 * its own chunk's pointer slot, which is worker-exclusive when work is distributed in whole chunks.
	 */
	void PreAllocateChunkTable(int32 NumElements)
	{
		Chunks.PadToNum(FMath::DivideAndRoundUp(NumElements, ChunkSize), nullptr);
	}

	/** Shrink-or-grow the chunk-pointer array. Surplus chunks are freed (caller must have
	 *  destructed any constructed elements within them first). New entries are nullptr-initialized;
	 *  caller allocates them lazily via EnsureChunkAllocated. */
	void SetNum(int32 NewNum, EAllowShrinking AllowShrinking = EAllowShrinking::No)
	{
		// TODO: AllowShrinking
		int32 NewNumChunks = FMath::DivideAndRoundUp(NewNum, ChunkSize);
		for (int32 ChunkIndex = NewNumChunks; ChunkIndex < Chunks.Num(); ++ChunkIndex)
		{
			ChunkAllocatorType::Free(Chunks[ChunkIndex], ChunkBytes);
		}
		int32 OldNumChunks = Chunks.Num();
		Chunks.SetNumZeroed(NewNumChunks, AllowShrinking);

		// Allocate the new chunks if not lazy
		if (!bLazyAlloc)
		{
			for (int32 ChunkIndex = OldNumChunks; ChunkIndex < Chunks.Num(); ++ChunkIndex)
			{
				check(Chunks[ChunkIndex] == nullptr);
				EnsureChunkAllocated(ChunkIndex);
			}
		}
	}

	SIZE_T GetAllocatedSize() const
	{
		SIZE_T Total = 0;
		for (const DataType* Chunk : Chunks)
		{
			Total += Chunk != nullptr ? ChunkBytes : 0;
		}

		return Total;
	}

	/** One raw-memory block per chunk; nullptr means "not allocated". Element lifetime is caller-managed. */
	TArray<DataType*> Chunks;
};


/**
 * Dense live-storage delegate: every allocated slot has a constructed element. UpdateAllocations
 * destructs deleted items in DeletedMask and default-constructs added items in AddedMask; chunks
 * are managed eagerly by the underlying TChunkedStorage (Sparse=false).
 */
template <typename DataType>
struct TDenseStorage
{
	static constexpr EMapping     Mapping   = EMapping::Direct;
	/** Storage chunk size: largest power of two fitting within ~128 KB worth of elements. */
	static constexpr int32        ChunkSize = (int32)(1u << FGenericPlatformMath::FloorLog2(131072u / (uint32)sizeof(DataType)));
	static_assert(ChunkSize >= FIdAllocator::ChunkSize && (ChunkSize % FIdAllocator::ChunkSize) == 0,
		"Dense storage chunk size must be a multiple of FIdAllocator::ChunkSize so every CoW chunk lies within one storage chunk");

	SCENE_DATA_FORCEINLINE DataType&       ElementAt(int32 Index)       { return Chunks.ElementAt(Index); }
	SCENE_DATA_FORCEINLINE const DataType& ElementAt(int32 Index) const { return Chunks.ElementAt(Index); }

	SCENE_DATA_FORCEINLINE void EnsureAllocated(int32 /*Index*/) {}                                   // SetNum covers every slot
	SCENE_DATA_FORCEINLINE bool IsConstructedAt(int32 /*Index*/) const { return true; }               // every allocated slot is alive
	SCENE_DATA_FORCEINLINE void MarkConstructedIfNeeded(int32 /*Index*/) {}                           // ditto — already constructed

	// Eager storage has no lazily-grown state; parallel first-touch needs no preparation.
	void BeginParallelAccess(int32 /*MaxNum*/) {}
	void EndParallelAccess() {}
	bool IsParallelAccessActive() const { return false; }

	SCENE_DATA_FORCEINLINE int32 Num() const { return NumElems; }

	template <typename FBaseDataManagerType>
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask(const FBaseDataManagerType& Mgr) const { return Mgr.GetAllocatedIdMask(); }

	void UpdateAllocations(int32 NewNum, const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask)
	{
		// TODO: Make sure the whole loop is optimized out for trivially destructible things - maybe add templated helper or guard around the whole thing.
		for (FChunkBitMask::FSetBitIterator It(DeletedMask); It; ++It)
		{
			DestructItem(&Chunks.ElementAt(It.GetIndex()));
		}

		Chunks.SetNum(NewNum);
		NumElems = NewNum;

		// Default-construct newly-added elements.
		// TODO:
		//  1. Make sure the whole loop is optimized out for trivially constructible things.
		//  2. efficiency problem: double constructing items that are added - how do we fix this?
		for (FChunkBitMask::FSetBitIterator It(AddedMask); It; ++It)
		{
			DefaultConstructItems<DataType>(&Chunks.ElementAt(It.GetIndex()), 1);
		}
	}

	SIZE_T GetAllocatedSize() const { return Chunks.GetAllocatedSize(); }

	TChunkedStorage<DataType, ChunkSize, /*bLazyAlloc=*/false> Chunks;
	int32                                                     NumElems = 0;
};


/**
 * Sparse live-storage delegate: only explicitly-set slots have constructed elements. Per-slot
 * ValidMask tracks constructedness; chunks are allocated lazily on first write and reclaimed in
 * UpdateAllocations when they become empty.
 */
template <typename DataType, bool bInImmediate = false>
struct TSparseStorage
{
	static constexpr bool     bImmediate = bInImmediate;
	static constexpr EMapping Mapping    = bImmediate ? EMapping::Immediate : EMapping::Sparse;
	static constexpr int32    ChunkSize  = FIdAllocator::ChunkSize;

	SCENE_DATA_FORCEINLINE DataType&       ElementAt(int32 Index)       { return Chunks.ElementAt(Index); }
	SCENE_DATA_FORCEINLINE const DataType& ElementAt(int32 Index) const { return Chunks.ElementAt(Index); }

	SCENE_DATA_FORCEINLINE void EnsureAllocated(int32 Index) { Chunks.EnsureAllocated(Index); }
	SCENE_DATA_FORCEINLINE bool IsConstructedAt(int32 Index) const { return ValidMask.IsValidIndex(Index) && ValidMask[Index]; }

	SCENE_DATA_FORCEINLINE void MarkConstructedIfNeeded(int32 Index)
	{
		if (!IsConstructedAt(Index))
		{
			DefaultConstructItems<DataType>(&Chunks.ElementAt(Index), 1);
			ValidMask.PadToNum(Index + 1, false);
			ValidMask.SetBit(Index);

			if (bParallelAccess)
			{
				return;
			}
			const int32 ChunkIndex = Index / FChunkBitMask::BitsPerWord;
			ValidChunkSummary.PadToNum(ChunkIndex + 1, false);
			ValidChunkSummary.SetBit(ChunkIndex);
		}
	}

	/**
	 * Prepares for per-chunk-exclusive parallel write access: pre-sizes the chunk table and masks so nothing grows from a worker.
	 * Valid-summary is rebuilt in EndParallelAccess.
	 */
	void BeginParallelAccess(int32 MaxNum)
	{
		Chunks.PreAllocateChunkTable(MaxNum);
		ValidMask.PadToNum(MaxNum, false);
		ValidChunkSummary.PadToNum(FMath::DivideAndRoundUp(MaxNum, FChunkBitMask::BitsPerWord), false);
		bParallelAccess = true;
	}

	/** Rebuilds the valid-summary bits deferred during parallel access (set-only: bits are cleared only in UpdateAllocations). */
	void EndParallelAccess()
	{
		if (!bParallelAccess)
		{
			return;
		}
		for (int32 ChunkIndex = 0; ChunkIndex < ValidMask.NumChunks(); ++ChunkIndex)
		{
			if (ValidMask.GetChunkWord(ChunkIndex) != 0ULL)
			{
				ValidChunkSummary.SetBit(ChunkIndex);
			}
		}
		bParallelAccess = false;
	}

	bool IsParallelAccessActive() const { return bParallelAccess; }

	SCENE_DATA_FORCEINLINE int32 Num() const
	{
		// TODO: make efficient
		return ValidMask.CountSetBits();
	}

	template <typename FBaseDataManagerType>
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask(const FBaseDataManagerType& /*Mgr*/) const { return ValidMask; }

	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidChunkSummary() const
	{
		checkf(!bParallelAccess, TEXT("The valid-chunk summary is stale after parallel access - the flagged write view must close (EndParallelAccess) before it is read."));
		return ValidChunkSummary;
	}

	/**
	 * Immediate, at the deferred commit: destructs the elements whose ids are not committed, i.e. returned or released holes.
	 * The commit leaves pending only frees of committed ids, so every element left is at a committed id.
	 */
	void DestructUncommitted(const FChunkBitMask& CommittedMask)
	{
		static_assert(bImmediate);
		check(!bParallelAccess);
		for (FChunkBitMask::FSetBitIterator ChunkIt(ValidChunkSummary); ChunkIt; ++ChunkIt)
		{
			const int32 ChunkIndex = ChunkIt.GetIndex();
			uint64 KillWord = ValidMask.GetChunkWord(ChunkIndex) & ~CommittedMask.GetChunkWord(ChunkIndex);
			if (KillWord == 0ULL)
			{
				continue;
			}
			ValidMask.Words[ChunkIndex] &= ~KillWord;
			while (KillWord != 0ULL)
			{
				const int32 Index = ChunkIndex * ChunkSize + int32(FMath::CountTrailingZeros64(KillWord));
				KillWord &= KillWord - 1ULL;
				DestructItem(&Chunks.ElementAt(Index));
			}
		}
	}

	void UpdateAllocations(int32 NewNum, const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask)
	{
		check(!bParallelAccess);

		if constexpr (!bImmediate)
		{
			check(DeletedMask.IsEmpty() || DeletedMask.Num() == ValidMask.Num());

			// Destruct freed elements in Storage.
			for (FChunkBitMask::FSetBitIterator It(DeletedMask); It; ++It)
			{
				const int32 Index = It.GetIndex();
				if (ValidMask.IsValidIndex(Index) && ValidMask[Index])
				{
					DestructItem(&Chunks.ElementAt(Index));
					ValidMask.ClearBit(Index);
				}
			}
		}

		// Verify no live elements remain in surplus chunks, then resize Storage chunk-pointer array.
		{
			const int32 LastSetBit = ValidMask.FindLastSetBit();
			check(LastSetBit == INDEX_NONE || LastSetBit < NewNum);
		}

		Chunks.SetNum(NewNum);
		ValidMask.SetNum(NewNum, false);
		ValidChunkSummary.SetNum(FMath::DivideAndRoundUp(NewNum, FChunkBitMask::BitsPerWord), false);

		// Free any chunks within the retained range that are now entirely empty.
		// TODO: maybe make more efficient by tracking chunks that are empty for all and pass in.
		for (int32 ChunkIndex = 0; ChunkIndex < Chunks.Chunks.Num(); ++ChunkIndex)
		{
			if (Chunks.Chunks[ChunkIndex] != nullptr)
			{
				const bool bChunkEmpty = ValidMask.GetChunkWord(ChunkIndex) == 0ULL;
				if (bChunkEmpty)
				{
					FMemory::Free(Chunks.Chunks[ChunkIndex]);
					Chunks.Chunks[ChunkIndex] = nullptr;
					check(ValidChunkSummary.IsValidIndex(ChunkIndex));
					ValidChunkSummary.ClearBit(ChunkIndex);
				}
			}
		}

#if DO_CHECK
		// The summary is exact at the end of an update: bits only get set between updates (construction),
		// and this function is the only clearer, so summary bit set <=> chunk word non-zero holds here.
		for (int32 ChunkIndex = 0; ChunkIndex < ValidMask.NumChunks(); ++ChunkIndex)
		{
			const bool bSummarySet = ValidChunkSummary.IsValidIndex(ChunkIndex) && ValidChunkSummary[ChunkIndex];
			check(bSummarySet == (ValidMask.GetChunkWord(ChunkIndex) != 0ULL));
		}
#endif
	}

	/** Destructs every constructed element and releases all chunks; the ID slot range is unchanged. */
	void ResetAllConstructed()
	{
		for (FChunkBitMask::FSetBitIterator It(ValidMask); It; ++It)
		{
			DestructItem(&Chunks.ElementAt(It.GetIndex()));
		}

		for (int32 ChunkIndex = 0; ChunkIndex < Chunks.Chunks.Num(); ++ChunkIndex)
		{
			if (Chunks.Chunks[ChunkIndex] != nullptr)
			{
				FMemory::Free(Chunks.Chunks[ChunkIndex]);
				Chunks.Chunks[ChunkIndex] = nullptr;
			}
		}

		const int32 NumSlots = ValidMask.Num();
		ValidMask.Reset(NumSlots);
		ValidMask.PadToNum(NumSlots, false);

		const int32 NumSummaryBits = ValidChunkSummary.Num();
		ValidChunkSummary.Reset(NumSummaryBits);
		ValidChunkSummary.PadToNum(NumSummaryBits, false);
	}

	SIZE_T GetAllocatedSize() const { return Chunks.GetAllocatedSize() + ValidMask.GetAllocatedSize() + ValidChunkSummary.GetAllocatedSize(); }

	TChunkedStorage<DataType, ChunkSize, /*bLazyAlloc=*/true> Chunks;
	/** One bit per ID slot; true when the element at that slot is constructed in Storage. */
	FChunkBitMask                                            ValidMask;
	/** One bit per ValidMask chunk word; true when any bit in that word is set. Lets filters narrow the chunk scan on existence terms. */
	FChunkBitMask                                            ValidChunkSummary;
	/** True between BeginParallelAccess and EndParallelAccess: ValidMask is exact, its summary is not. */
	bool                                                     bParallelAccess = false;
};


/**
 * Unified TDataArray body shared by both Direct and Sparse mappings. The StorageType delegate
 * (TDenseStorage or TSparseStorage) handles all dense-vs-sparse mechanics (chunk allocation,
 * per-element validity tracking, eager-vs-lazy construction, chunk freeing on shrink). This
 * class owns the CoW shadow plus the view / iteration scaffolding common to both.
 */
template <typename DataType, typename StorageType, typename ManagerType>
struct TDataArrayImpl : public TBaseDataArray<ManagerType>
{
	using FDataManager = ManagerType;
	using FData        = DataType;
	static constexpr EMapping SceneDataMapping = StorageType::Mapping;
	/** CoW dirty granularity (matches FIdAllocator chunk size). */
	static constexpr int32 ChunkSize = FIdAllocator::ChunkSize;
	using FId = typename FDataManager::FId;
	using FAccessContext = typename FDataManager::FAccessContext;

	static constexpr bool bImmediate = SceneDataMapping == EMapping::Immediate;

	explicit TDataArrayImpl(ManagerType& InDataManager)
		: TBaseDataArray<ManagerType>(InDataManager, GetGeneratedTypeName<DataType>())
	{
		if constexpr (bImmediate)
		{
			checkf(InDataManager.GetAllocationMode() == EAllocationMode::Deferred, TEXT("Immediate-mapped array %s on %s, which is not in deferred allocation mode."), this->GetDataTypeName(), InDataManager.GetDebugTypeName());
			InDataManager.DirtyState.EnsureMemberCount(GetRegistrationId() + 1);
			InDataManager.RegisterImmediateArray(*this);
		}
	}

	using TBaseDataArray<ManagerType>::DataManager;
	using TBaseDataArray<ManagerType>::GetRegistrationId;
	using TBaseDataArray<ManagerType>::IsValidId;
	using TBaseDataArray<ManagerType>::bEnableCopyOnWrite;

	~TDataArrayImpl()
	{
		DestructAllCoWSnapshots();
		for (FChunkBitMask::FSetBitIterator It(GetValidMask()); It; ++It)
		{
			DestructItem(&Live.ElementAt(It.GetIndex()));
		}
	}

	/** Returns true iff the slot for this Id holds a constructed live element. For Dense this is
	 *  always true for any allocated Id; for Sparse it reflects the per-slot validity mask. */
	SCENE_DATA_FORCEINLINE bool Contains(FId Id) const
	{
		if constexpr (bImmediate)
		{
			// The pending state is written only under this array's resource as well, so declaring the array covers the liveness read.
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
			FBaseAccessContext::FReadScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
			return DataManager.IsLiveIndexInternal(Id.GetIndex()) && Live.IsConstructedAt(Id.GetIndex());
		}
		else
		{
			return Live.IsConstructedAt(ToIndex(Id));
		}
	}

	/**
	 * Marks an element dirty without writing it, for the cases where the value is unchanged but a consumer still needs to reconsider the element.
	 * The element must exist: consumers filtering on Dirty(Array) index the array directly,
	 * so for sparse mapping a dirty-but-unconstructed slot turns into a read of a slot that was never built.
	 * Writing through GetWriteReference/GetWriteView constructs the slot first, so only bare marks can reach that state.
	 */
	SCENE_DATA_FORCEINLINE void MarkDirty(FId Id)
	{
		checkf(Contains(Id), TEXT("Marking %s dirty at an Id that holds no constructed element."), this->GetDataTypeName());
		if constexpr (bImmediate)
		{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
			FBaseAccessContext::FWriteScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
			MarkDirtyInternal(Id);
		}
		else
		{
			TBaseDataArray<ManagerType>::MarkDirty(Id);
		}
	}

	void EnableCopyOnWrite()
	{
		static_assert(!bImmediate, "Immediate-mapped arrays have no copy-on-write: uncommitted ids have no previous value.");
		TBaseDataArray<ManagerType>::EnableCopyOnWrite();
	}

	/**
	 * Get pointer to one id-allocator chunk (FIdAllocator::ChunkSize consecutive elements), 
	 * Returns null when the chunk is outside the allocated range.
	 * Read-only access with the same synchronization caveats as operator[].
	 */
	SCENE_DATA_FORCEINLINE const DataType* GetIdChunkData(int32 IdChunkIndex) const
	{
		static_assert(SceneDataMapping == EMapping::Direct, "Id-chunk block access requires dense storage");
		const int32 FirstIndex = IdChunkIndex * FIdAllocator::ChunkSize;
		if (FirstIndex < 0 || FirstIndex >= DataManager.GetMaxId())
		{
			return nullptr;
		}
		return &Live.ElementAt(FirstIndex);
	}

	/**
	 * Read-only access, not synchronized but validated (when checks are enabled).
	 *  - On RenderThread the user must therefore explicitly sync before using the data array.
	 *  - For access in other threads, validation against the access context is performed.
	 *  - Prefer to use GetReadView() and bulk processing.
	 */
	SCENE_DATA_FORCEINLINE const DataType& operator[](FId Id) const
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FReadScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		return GetReadReferenceInternal(Id, EProcessingStage::None);
	}

	/**
	 * Previous (pre-modification) value of a CoW-enabled element, falling through to the current value
	 * when no snapshot exists. Same validate-only semantics as operator[].
	 */
	SCENE_DATA_FORCEINLINE const DataType& GetPreviousValue(FId Id) const
	{
		FBaseAccessContext& AccessContext = DataManager.ResolveAccessContext();
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FReadScope Scope(AccessContext, this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		check(bEnableCopyOnWrite);
		return GetPrevReadReferenceInternal(Id, DataManager.GetProcessingStage(AccessContext, EAccessContextValidationMode::RequireValidContext));
	}

	/**
	 * Get a read view of the data array. This is the preferred method for accessing data.
	 * Validated and (on RenderThread) synchronized access.
	 */
	SCENE_DATA_FORCEINLINE TDataArrayReadView<TDataArrayImpl> GetReadView(FAccessContext& AccessContext) const
	{
		return TDataArrayReadView<TDataArrayImpl>(*this, AccessContext);
	}
	SCENE_DATA_FORCEINLINE TDataArrayReadView<TDataArrayImpl> GetReadView() const { return GetReadView(DataManager.ResolveAccessContext()); }

	/**
	 * Pre-size sparse chunk table, valid mask + summary and the CoW shadow. The sparse valid summary is deferred (rebuilt in EndParallelAccessInternal).
	 */
	void BeginParallelAccessInternal()
	{
		checkf(!bImmediate, TEXT("Parallel access to the immediate-mapped array %s is not supported."), this->GetDataTypeName());
		TBaseDataArray<ManagerType>::BeginParallelAccessInternal();
		Live.BeginParallelAccess(DataManager.GetMaxId());
		if (bEnableCopyOnWrite)
		{
			CopyOnWriteData.PreAllocateChunkTable(DataManager.GetMaxId());
			CopyOnWriteMask.PadToNum(DataManager.GetMaxId(), false);
		}
	}

	void EndParallelAccessInternal()
	{
		TBaseDataArray<ManagerType>::EndParallelAccessInternal();
		Live.EndParallelAccess();
	}

	bool IsParallelAccessActive() const
	{
		return TBaseDataArray<ManagerType>::IsParallelAccessActive() || Live.IsParallelAccessActive();
	}

	/**
	 * Get write view (marks elements dirty on access). This is the preferred method for accessing data.
	 * Validated and (on RenderThread) synchronized access.
	 */
	SCENE_DATA_FORCEINLINE TDataArrayWriteView<TDataArrayImpl> GetWriteView(FAccessContext& AccessContext, EWriteViewFlags Flags = EWriteViewFlags::None)
	{
		return TDataArrayWriteView<TDataArrayImpl>(*this, AccessContext, Flags);
	}
	SCENE_DATA_FORCEINLINE TDataArrayWriteView<TDataArrayImpl> GetWriteView(EWriteViewFlags Flags = EWriteViewFlags::None) { return GetWriteView(DataManager.ResolveAccessContext(), Flags); }

	/**
	 * Get writable reference & mark dirty, not synchronized but validated (when checks are enabled).
	 *  - On RenderThread the user must therefore explicitly sync before using the data array.
	 *  - For access in other threads, validation against the access context is performed.
	 * Prefer bulk processing using GetWriteView().
	 */
	SCENE_DATA_FORCEINLINE DataType& GetWriteReference(FId Id)
	{
		checkf(!IsParallelAccess(), TEXT("Writing %s from a parallel body outside a view - only access through a view created with EWriteViewFlags::ParallelAccess is allowed there."), this->GetDataTypeName());
		FBaseAccessContext& AccessContext = DataManager.ResolveAccessContext();
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FWriteScope Scope(AccessContext, this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		// Context stage: CoW is active through this path during the (launch-time) update window, same as through write views.
		return GetWriteReferenceInternal</*bParallelAccess*/ false>(Id, DataManager.GetProcessingStage(AccessContext, EAccessContextValidationMode::RequireValidContext));
	}

	/**
	 * Shorthand for GetWriteReference(Id) = Value.
	 * Prefer bulk processing using GetWriteView().
	 */
	SCENE_DATA_FORCEINLINE void Set(FId Id, const DataType& Value)
	{
		GetWriteReference(Id) = Value;
	}

	SCENE_DATA_FORCEINLINE int32 Num() const { return Live.Num(); }

	/** 
	 */
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask() const { return Live.GetValidMask(DataManager); }

	/** One bit per valid-mask chunk word; see TSparseStorage::ValidChunkSummary. */
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidChunkSummary() const
	{
		static_assert(SceneDataMapping == EMapping::Sparse || bImmediate, "The valid-mask chunk summary only exists for sparse storage");
		return Live.GetValidChunkSummary();
	}

	/**
	 * Marks every element dirty, for the cases where a global input invalidates all elements at once.
	 * Sparse storage marks only constructed elements, see MarkDirty.
	 * Being a bulk-operation it automatically syncs if performed on the render thread.
	 */
	void MarkAllDirty()
	{
		if constexpr (SceneDataMapping == EMapping::Direct)
		{
			TBaseDataArray<ManagerType>::MarkAllDirty();
		}
		else
		{
			FBaseAccessContext::FWriteScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId());
			DataManager.DirtyState.MarkAllDirty(GetRegistrationId(), &GetValidMask());
		}
	}

	/**
	 * Destructs all elements and releases the storage.
	 * Also clears any existing dirty marks to maintain the invariant that only existing elements can be dirty.
	 * Being a bulk-operation it automatically syncs if performed on the render thread.
	 */
	void Reset()
	{
		static_assert(SceneDataMapping == EMapping::Sparse, "Reset requires sparse storage: dense elements live and die with their IDs");
		checkf(!bEnableCopyOnWrite, TEXT("Reset of the CoW-enabled array %s is not supported (the snapshots would outlive their elements)."), this->GetDataTypeName());
		FBaseAccessContext::FWriteScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId());
		Live.ResetAllConstructed();
		DataManager.DirtyState.ResetMemberDirty(GetRegistrationId());
	}

	struct FIterator
	{
		const TDataArrayImpl& Array;
		int32 CurrentIndex;

		SCENE_DATA_FORCEINLINE FIterator(const TDataArrayImpl& InArray, int32 InIndex)
		: Array(InArray)
		, CurrentIndex(InIndex)
		{}

		SCENE_DATA_FORCEINLINE bool operator!=(const FIterator& Other) const { return CurrentIndex != Other.CurrentIndex; }
		SCENE_DATA_FORCEINLINE const DataType& operator*() const { return Array[FId{CurrentIndex}]; }
		SCENE_DATA_FORCEINLINE FIterator& operator++()
		{
			if constexpr (bImmediate)
			{
				CurrentIndex = Array.FindNextLive(CurrentIndex + 1);
			}
			else
			{
				CurrentIndex = Array.GetValidMask().FindFrom(true, CurrentIndex + 1);
			}
			return *this;
		}
	};

	SCENE_DATA_FORCEINLINE FIterator begin() const
	{
		if constexpr (bImmediate)
		{
			return FIterator(*this, FindNextLive(0));
		}
		else
		{
			return FIterator(*this, GetValidMask().FindFrom(true, 0));
		}
	}
	SCENE_DATA_FORCEINLINE FIterator end()   const { return FIterator(*this, INDEX_NONE); }

protected:
	template <typename> friend class TDataArrayReadView;
	template <typename> friend class TDataArrayWriteView;

	/** Immediate: the next constructed element from Start whose id is live; freed ones remain constructed until the commit. */
	int32 FindNextLive(int32 Start) const
	{
		static_assert(bImmediate);
		const FChunkBitMask& ValidMask = GetValidMask();
		int32 Index = ValidMask.FindFrom(true, Start);
		while (Index != INDEX_NONE && !DataManager.IsLiveIndexInternal(Index))
		{
			Index = ValidMask.FindFrom(true, Index + 1);
		}
		return Index;
	}

	/** Immediate: any live id (allocated, not freed); otherwise a committed one. */
	SCENE_DATA_FORCEINLINE int32 ToIndex(FId Id) const
	{
		if constexpr (bImmediate)
		{
			check(Id.IsValid());
			DataManager.CheckLiveIndexInternal(Id.GetIndex());
			return Id.GetIndex();
		}
		else
		{
			return DataManager.IdToIndex(Id);
		}
	}

	SCENE_DATA_FORCEINLINE const DataType& GetReadReferenceInternal(FId Id, EProcessingStage ProcessingStage) const
	{
		// TODO: ProcessingStage?
		const int32 Index = ToIndex(Id);
		check(Live.IsConstructedAt(Index));
		return Live.ElementAt(Index);
	}

	/**
	 */
	SCENE_DATA_FORCEINLINE const DataType& GetPrevReadReferenceInternal(FId Id, EProcessingStage ProcessingStage) const
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		ensure(ProcessingStage == EProcessingStage::Update);
#endif
		const int32 Index = DataManager.IdToIndex(Id);
		if (CopyOnWriteMask.IsValidIndex(Index) && CopyOnWriteMask[Index])
		{
			return CopyOnWriteData.ElementAt(Index);
		}
		return Live.ElementAt(Index);
	}

	/** The parallel-ness is a template parameter so callers that know it statically compile a branch-free path. */
	template <bool bParallelAccess>
	SCENE_DATA_FORCEINLINE DataType& GetWriteReferenceInternal(FId Id, EProcessingStage ProcessingStage)
	{
		if constexpr (bImmediate)
		{
			const int32 Index = ToIndex(Id);
			Live.EnsureAllocated(Index);
			Live.MarkConstructedIfNeeded(Index);
			MarkDirtyInternal(Id);
			return Live.ElementAt(Index);
		}
		else
		{
			const int32 Index = DataManager.IdToIndex(Id);
			Live.EnsureAllocated(Index);                // no-op for dense; allocates chunk for sparse
			DataType& Elem = Live.ElementAt(Index);

			// An item has a previous value iff it's already constructed AND was not just-added in this cycle.
			// Dense: IsConstructedAt is always true once the slot is allocated, so the predicate reduces to !bWasAdded.
			// Sparse: IsConstructedAt reflects ValidMask, so a not-yet-Set just-added slot correctly skips CoW.
			const bool bWasAdded =
				DataManager.DirtyState.AddedMask.IsValidIndex(Index) &&
				DataManager.DirtyState.AddedMask[Index];
			const bool bHasPreviousValue = Live.IsConstructedAt(Index) && !bWasAdded;

			if (ProcessingStage != EProcessingStage::None && bEnableCopyOnWrite && bHasPreviousValue)
			{
				// Prevent writes that trigger CoW during the locked phase
				check(DataManager.AreAllocationsLocked());
				CopyOnWrite(Index, MoveTemp(Elem));
			}

			if (UNLIKELY(SceneData::FBaseDataManager::bLogOutsideUpdateWrites) && ProcessingStage == EProcessingStage::None)
			{
				FDebug::DumpStackTraceToLog(TEXT("TDataArray: write outside update window"), ELogVerbosity::Warning);
			}

			Live.MarkConstructedIfNeeded(Index);        // no-op for dense; lazy default-construct + valid-flag for sparse
			if constexpr (bParallelAccess)
			{
				MarkDirtyInternalParallel(Id);
			}
			else
			{
				MarkDirtyInternal(Id);
			}
			return Elem;
		}
	}

	/** Raw mark for callers already inside an access scope; keeps the constructed-element contract of MarkDirty. */
	SCENE_DATA_FORCEINLINE void MarkDirtyInternal(FId Id)
	{
		checkf(Contains(Id), TEXT("Marking %s dirty at an Id that holds no constructed element."), this->GetDataTypeName());
		if constexpr (bImmediate)
		{
			// An uncommitted id is marked by the commit that adds it, see UpdateAllocations.
			const FChunkBitMask& CommittedMask = DataManager.GetAllocatedIdMask();
			if (CommittedMask.IsValidIndex(Id.GetIndex()) && CommittedMask[Id.GetIndex()])
			{
				DataManager.DirtyState.MarkDirty(GetRegistrationId(), Id.GetIndex());
			}
		}
		else
		{
			TBaseDataArray<ManagerType>::MarkDirtyInternal(Id);
		}
	}

	/** As MarkDirtyInternal, from per-chunk-exclusive parallel workers. The mask must be in parallel-marking mode (checked). */
	SCENE_DATA_FORCEINLINE void MarkDirtyInternalParallel(FId Id)
	{
		checkf(Contains(Id), TEXT("Marking %s dirty at an Id that holds no constructed element."), this->GetDataTypeName());
		TBaseDataArray<ManagerType>::MarkDirtyInternalParallel(Id);
	}

	/** */
	SCENE_DATA_FORCEINLINE void CopyOnWrite(int32 Index, DataType&& Elem)
	{
		check(bEnableCopyOnWrite);

		// Already done
		if (CopyOnWriteMask.IsValidIndex(Index) && CopyOnWriteMask[Index])
		{
			return;
		}

		CopyOnWriteData.EnsureAllocated(Index);
		MoveConstructItems<DataType>(&CopyOnWriteData.ElementAt(Index), &Elem, 1);
		CopyOnWriteMask.PadToNum(DataManager.GetMaxId(), false);
		CopyOnWriteMask[Index] = true;
	}

	/** */
	void DestructAllCoWSnapshots()
	{
		// TODO: Make sure the whole loop is optimized out for trivially destructible things - maybe add templated helper or guard around the whole thing.
		for (TConstSetBitIterator<SceneRenderingBitArrayAllocator> It(CopyOnWriteMask); It; ++It)
		{
			DestructItem(&CopyOnWriteData.ElementAt(It.GetIndex()));
		}
	}

	virtual void UpdateAllocations(int32 NewNum, const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask) override
	{
		// CoW state must be empty at update entry: CommitCoWWrites retires snapshots at the end of
		// the previous update window, and writes outside that window (stage == None) skip CoW.
		check(CopyOnWriteMask.IsEmpty());

		if constexpr (bImmediate)
		{
			Live.DestructUncommitted(DataManager.GetAllocatedIdMask());
		}
		Live.UpdateAllocations(NewNum, DeletedMask, AddedMask);
		if constexpr (bImmediate)
		{
			DataManager.DirtyState.MarkAddedElementsDirty(GetRegistrationId(), Live.GetValidMask(DataManager));
		}
	}

	virtual void CommitCoWWrites() override
	{
		// Live storage already contains the new values; destruct the old-data snapshot and reset.
		DestructAllCoWSnapshots();
		CopyOnWriteData.SetNum(0);
		CopyOnWriteMask.Reset();
	}

	virtual SIZE_T GetAllocatedSize() const override
	{
		return Live.GetAllocatedSize() + CopyOnWriteData.GetAllocatedSize() + CopyOnWriteMask.GetAllocatedSize();
	}

	StorageType Live;
	TChunkedStorage<DataType, ChunkSize, /*bLazyAlloc=*/true, FSceneRenderingChunkAllocator> CopyOnWriteData;
	TBitArray<SceneRenderingBitArrayAllocator>  CopyOnWriteMask;
};


/**
 * Specialization for direct mapping. Thin wrapper over the unified TDataArrayImpl with the dense
 * storage delegate; behavior lives on the impl.
 */
template <typename DataType, typename ManagerType>
struct TDataArray<DataType, EMapping::Direct, ManagerType>
    : public TDataArrayImpl<DataType, TDenseStorage<DataType>, ManagerType>
{
	using Base = TDataArrayImpl<DataType, TDenseStorage<DataType>, ManagerType>;
	using Base::Base;
};

/**
 * Specialization for DirtyFlag mapping & no actual data, only used to create side-effects, doesn't store any data whatever.
 */
template <typename ManagerType>
struct TDataArray<void, EMapping::DirtyFlag, ManagerType> : public TBaseDataArray<ManagerType>
{
	static constexpr EMapping SceneDataMapping = EMapping::DirtyFlag;
	using FId = typename ManagerType::FId;
	using TBaseDataArray<ManagerType>::MarkDirty;
	using TBaseDataArray<ManagerType>::MarkAllDirty;

	// The name is only used in diagnostics; pass one where telling these apart matters (e.g. the dirty-lock assert).
	explicit TDataArray(ManagerType& InDataManager, const TCHAR* InDataTypeName = TEXT("DirtyFlag"))
		: TBaseDataArray<ManagerType>(InDataManager, InDataTypeName)
	{}

	/**
	 * Write view for bulk marking: one write scope (and one root synchronization) for a whole marking loop,
	 * instead of a scope per MarkDirty call. Same access rules as data write views, including
	 * EWriteViewFlags::ParallelAccess.
	 */
	class FWriteView : public FBaseAccessContext::FWriteScope
	{
	public:
		SCENE_DATA_FORCEINLINE explicit FWriteView(TDataArray& InArray, typename ManagerType::FAccessContext& InAccessContext, EWriteViewFlags InFlags = EWriteViewFlags::None)
			: FBaseAccessContext::FWriteScope(InAccessContext, InArray.GetResourceId())
			, Array(InArray)
			, bParallelAccess(EnumHasAnyFlags(InFlags, EWriteViewFlags::ParallelAccess))
		{
			checkf(!IsParallelAccess(), TEXT("Write views cannot be created inside a parallel body - create the view outside and capture it."));
			if (bParallelAccess)
			{
				Array.BeginParallelAccessInternal();
			}
		}

		SCENE_DATA_FORCEINLINE ~FWriteView()
		{
			if (bParallelAccess)
			{
				Array.EndParallelAccessInternal();
			}
		}

		/** */
		SCENE_DATA_FORCEINLINE void MarkDirty(FId Id)
		{
			checkf(bParallelAccess || !IsParallelAccess(), TEXT("Marking %s from a parallel body through a view created without EWriteViewFlags::ParallelAccess."), Array.GetDataTypeName());
			if (bParallelAccess)
			{
				Array.MarkDirtyInternalParallel(Id);
			}
			else
			{
				Array.MarkDirtyInternal(Id);
			}
		}
		/** Whole-set marking touches every mask word and can never run from a parallel body. */
		SCENE_DATA_FORCEINLINE void MarkAllDirty()
		{
			checkf(!IsParallelAccess(), TEXT("MarkAllDirty on %s from a parallel body."), Array.GetDataTypeName());
			Array.MarkAllDirtyInternal();
		}
		SCENE_DATA_FORCEINLINE bool IsValidId(FId Id) const { return Array.IsValidId(Id); }
		SCENE_DATA_FORCEINLINE bool IsDirty(FId Id) const { return Array.IsDirty(Id); }

	private:
		TDataArray& Array;
		bool bParallelAccess;
	};

	FWriteView GetWriteView(EWriteViewFlags Flags = EWriteViewFlags::None)
	{
		return FWriteView(*this, this->DataManager.ResolveAccessContext(), Flags);
	}

protected:
	virtual void UpdateAllocations(int32 /*Num*/, const FChunkBitMask& /*DeletedMask*/, const FChunkBitMask& /*AddedMask*/) override { }

	virtual SIZE_T GetAllocatedSize() const override
	{
		return (SIZE_T)0;
	}
};

/**
 * Specialization for sparse mapping. Thin wrapper over the unified TDataArrayImpl with the sparse
 * storage delegate; behavior lives on the impl.
 */
template <typename DataType, typename ManagerType>
struct TDataArray<DataType, EMapping::Sparse, ManagerType>
    : public TDataArrayImpl<DataType, TSparseStorage<DataType>, ManagerType>
{
	using Base = TDataArrayImpl<DataType, TSparseStorage<DataType>, ManagerType>;
	using Base::Base;
};

/** Specialization for immediate mapping, see EMapping::Immediate. */
template <typename DataType, typename ManagerType>
struct TDataArray<DataType, EMapping::Immediate, ManagerType>
    : public TDataArrayImpl<DataType, TSparseStorage<DataType, /*bImmediate*/ true>, ManagerType>
{
	using Base = TDataArrayImpl<DataType, TSparseStorage<DataType, /*bImmediate*/ true>, ManagerType>;
	using Base::Base;
};

/**
 * Specialization for bool stored data: bit-array backing. 
 * Writes mark dirty only on value change. 
 * No CoW support.
 */
template <typename ManagerType>
struct TDataArray<bool, EMapping::Direct, ManagerType> : public TBaseDataArray<ManagerType>
{
	using FDataManager = ManagerType;
	using FData = bool;
	static constexpr EMapping SceneDataMapping = EMapping::Direct;
	using FId = typename FDataManager::FId;
	using FAccessContext = typename FDataManager::FAccessContext;

	using TBaseDataArray<ManagerType>::DataManager;
	using TBaseDataArray<ManagerType>::MarkDirty;
	using TBaseDataArray<ManagerType>::IsValidId;

	// The write view reaches the protected dirty-marking on TBaseDataArray through this type (see TDataArrayImpl).
	template <typename> friend class TDataArrayWriteView;

	explicit TDataArray(ManagerType& InDataManager)
		: TBaseDataArray<ManagerType>(InDataManager, TEXT("bool"))
	{
	}

	SCENE_DATA_FORCEINLINE bool operator[](FId Id) const
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FReadScope Scope(DataManager.ResolveAccessContext(), this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		return Bits[DataManager.IdToIndex(Id)];
	}

	SCENE_DATA_FORCEINLINE bool Contains(FId Id) const { return IsValidId(Id); }

	SCENE_DATA_FORCEINLINE void Set(FId Id, bool bValue)
	{
		checkf(!IsParallelAccess(), TEXT("Writing %s from a parallel body outside a view - only access through a view created with EWriteViewFlags::ParallelAccess is allowed there."), this->GetDataTypeName());
		FAccessContext& AccessContext = DataManager.ResolveAccessContext();
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		FBaseAccessContext::FWriteScope Scope(AccessContext, this->GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
		SetInternal(Id, bValue, DataManager.GetProcessingStage(AccessContext, EAccessContextValidationMode::RequireValidContext), /*bInParallelAccess*/ false);
	}

	/** Assignable element handle handed out by write views - a bit array cannot return bool&. */
	struct FWriteReference
	{
		TDataArray& Array;
		FId Id;
		EProcessingStage ProcessingStage;
		bool bParallelAccess;

		SCENE_DATA_FORCEINLINE operator bool() const
		{
			return Array.Bits[Array.DataManager.IdToIndex(Id)];
		}

		SCENE_DATA_FORCEINLINE FWriteReference& operator=(bool bValue)
		{
			Array.SetInternal(Id, bValue, ProcessingStage, bParallelAccess);
			return *this;
		}
	};

	/** Write-view backend; the view's scope already validated the access, so this only writes. */
	template <bool bParallelAccess>
	SCENE_DATA_FORCEINLINE FWriteReference GetWriteReferenceInternal(FId Id, EProcessingStage ProcessingStage)
	{
		return FWriteReference{ *this, Id, ProcessingStage, bParallelAccess };
	}

	SCENE_DATA_FORCEINLINE TDataArrayWriteView<TDataArray> GetWriteView(FAccessContext& AccessContext, EWriteViewFlags Flags = EWriteViewFlags::None)
	{
		return TDataArrayWriteView<TDataArray>(*this, AccessContext, Flags);
	}
	SCENE_DATA_FORCEINLINE TDataArrayWriteView<TDataArray> GetWriteView(EWriteViewFlags Flags = EWriteViewFlags::None) { return GetWriteView(DataManager.ResolveAccessContext(), Flags); }

	SCENE_DATA_FORCEINLINE int32 Num() const { return Bits.Num(); }

	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetValidMask() const { return DataManager.GetAllocatedIdMask(); }

	/** Raw value bits for bulk iteration over true-valued elements; bit index == IdToIndex(Id). */
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetStoredBits() const { return Bits; }

	/** Per-chunk summary of the value bits: bit C set => Bits.Words[C] may be non-zero (no false negatives). */
	SCENE_DATA_FORCEINLINE const FChunkBitMask& GetChunkSummary() const
	{
		checkf(!bParallelAccess, TEXT("The value-chunk summary is stale after parallel writes - the ParallelAccess write view must close before it is read."));
		return ChunkSummary;
	}

	/** True if any element currently stores true. Exact: verifies summary hits against the value words. */
	SCENE_DATA_FORCEINLINE bool AnyValueSet() const
	{
		for (FChunkBitMask::FSetBitIterator It(GetChunkSummary()); It; ++It)
		{
			if (Bits.GetChunkWord(It.GetIndex()) != 0ULL)
			{
				return true;
			}
		}
		return false;
	}

	/** Shadows TBaseDataArray's version: besides the dirty mask, the value bits/summary must be pre-sized and the summary switched to deferred maintenance. */
	void BeginParallelAccessInternal()
	{
		TBaseDataArray<ManagerType>::BeginParallelAccessInternal();
		const int32 MaxNum = DataManager.GetMaxId();
		Bits.PadToNum(MaxNum, false);
		ChunkSummary.PadToNum(FMath::DivideAndRoundUp(MaxNum, FChunkBitMask::BitsPerWord), false);
		bParallelAccess = true;
	}

	void EndParallelAccessInternal()
	{
		TBaseDataArray<ManagerType>::EndParallelAccessInternal();
		if (bParallelAccess)
		{
			// Full rebuild: parallel writes may both set and clear, so this also retires any false positives.
			for (int32 ChunkIndex = 0; ChunkIndex < ChunkSummary.Num(); ++ChunkIndex)
			{
				if (Bits.GetChunkWord(ChunkIndex) != 0ULL)
				{
					ChunkSummary.SetBit(ChunkIndex);
				}
				else
				{
					ChunkSummary.ClearBit(ChunkIndex);
				}
			}
			bSummaryHasFalsePositives = false;
			bParallelAccess = false;
		}
	}

	bool IsParallelAccessActive() const
	{
		return TBaseDataArray<ManagerType>::IsParallelAccessActive() || bParallelAccess;
	}

protected:
	SCENE_DATA_FORCEINLINE void SetInternal(FId Id, bool bValue, EProcessingStage ProcessingStage, bool bInParallelAccess)
	{
		// Access mode must match the array's mode: parallel writes only through a ParallelAccess view
		// (which staled the summary), serial writes only while no such view is open.
		check(bInParallelAccess == bParallelAccess);
		const int32 Index = DataManager.IdToIndex(Id);
		if (Bits[Index] != bValue)
		{
			if (UNLIKELY(FBaseDataManager::bLogOutsideUpdateWrites) && ProcessingStage == EProcessingStage::None)
			{
				FDebug::DumpStackTraceToLog(TEXT("TDataArray<bool>: write outside update window"), ELogVerbosity::Warning);
			}

			if (bInParallelAccess)
			{
				// Parallel mode: only the worker-exclusive value word and dirty-mask word are touched;
				// the summary and false-positive state come out exact at view close.
				if (bValue)
				{
					Bits.SetBit(Index);
				}
				else
				{
					Bits.ClearBit(Index);
				}
				TBaseDataArray<ManagerType>::MarkDirtyInternalParallel(Id);
				return;
			}

			if (bValue)
			{
				Bits.SetBit(Index);
				// Set-side is on the fly: the summary must never have false negatives.
				ChunkSummary.SetBit(FChunkBitMask::WordIndex(Index));
			}
			else
			{
				// Clear-side is deferred: false positives are healed in UpdateAllocations.
				Bits.ClearBit(Index);
				bSummaryHasFalsePositives = true;
			}
			TBaseDataArray<ManagerType>::MarkDirtyInternal(Id);
		}
	}

	virtual void UpdateAllocations(int32 NewNum, const FChunkBitMask& DeletedMask, const FChunkBitMask& AddedMask) override
	{
		check(!bParallelAccess);
		const int32 OldNum = Bits.Num();

		// Reset freed and (re)added slots to the default (false) so stale values never leak into reused IDs.
		for (FChunkBitMask::FSetBitIterator It(DeletedMask); It; ++It)
		{
			Bits.ClearBit(It.GetIndex());
		}

		Bits.SetNum(NewNum, false);

		for (FChunkBitMask::FSetBitIterator It(AddedMask); It; ++It)
		{
			Bits.ClearBit(It.GetIndex());
		}

		// Summary sized in lockstep with Bits (an under-sized summary would read as false negatives).
		ChunkSummary.SetNum(Bits.NumChunks(), false);

		// Recompute only when bits were cleared; growth and set-side writes keep the summary exact.
		if (bSummaryHasFalsePositives || !DeletedMask.IsEmpty() || NewNum < OldNum)
		{
			for (int32 ChunkIndex = 0; ChunkIndex < ChunkSummary.Num(); ++ChunkIndex)
			{
				if (Bits.GetChunkWord(ChunkIndex) != 0ULL)
				{
					ChunkSummary.SetBit(ChunkIndex);
				}
				else
				{
					ChunkSummary.ClearBit(ChunkIndex);
				}
			}
		}
		bSummaryHasFalsePositives = false;
	}

	virtual SIZE_T GetAllocatedSize() const override
	{
		return Bits.GetAllocatedSize() + ChunkSummary.GetAllocatedSize();
	}

	FChunkBitMask Bits;
	FChunkBitMask ChunkSummary;
	bool bSummaryHasFalsePositives = false;
	/** True while a ParallelAccess write view is open: Bits are exact, the summary is not. */
	bool bParallelAccess = false;
};

class FParameters;
template <typename DataType> class TResource;


enum class EAccessFlags : uint32
{
	// ExternalRead = 1u << 0,
	Dependency			= 1u << 1,
	Default				= Dependency,
	None				= 0u,
	RecordAsReadEvent	= 1u << 2,
	// TODO: can implement later, trigger wait when the resource is accessed (requires thread safety, for sub-tasks that share context) 
	// WaitOnRead	 = 0u, // Absence of "Dependency"
};
ENUM_CLASS_FLAGS(EAccessFlags);


struct FOptionalTaskArgs
{
	TArray<UE::Tasks::FTask> Prerequisites = TArray<UE::Tasks::FTask>();
	UE::Tasks::ETaskPriority Priority = UE::Tasks::ETaskPriority::Default;
	bool bCondition = true;
	UE::Tasks::FPipe* Pipe = nullptr;
	/** Names the launched task (traces) and identifies it in access-validation messages. */
	const TCHAR* DebugName = nullptr;
};

/**
 * Pushes a per-thread debug id used by the data-array race detector. The InheritedContext
 * extension propagates the value to any task / ParallelFor launched while the scope is alive.
 *
 *  - Push manually around ParallelFor sites: workers share the launching thread's effective id.
 *  - Used internally by the task wrapper to install the per-task ContextId for the body.
 */
struct FDebugIdScope
{
	UE_NONCOPYABLE(FDebugIdScope);

#if SCENE_DATA_DEBUG_ACCESS_RACES_DYNAMIC
	SCENE_DATA_FORCEINLINE explicit FDebugIdScope(uint16 NewId) : PrevId(GetDebugIdRef())
	{
		GetDebugIdRef() = NewId;
	}

	SCENE_DATA_FORCEINLINE FDebugIdScope() : FDebugIdScope(GetEffectiveDebugId()) {}

	SCENE_DATA_FORCEINLINE ~FDebugIdScope() { GetDebugIdRef() = PrevId; }
private:
	uint16 PrevId;
#else
	SCENE_DATA_FORCEINLINE explicit FDebugIdScope(uint16 /*NewId*/) { }
#endif
};

/**
 * A task's access rights and race-detector identity as an explicit, copyable value. Holds the rights
 * container BY VALUE: while an FTaskAccessScope is open the TLS points into the handle, so the handle must
 * outlive any scope entered from it - capturing it by value into the task/worker lambda whose body enters
 * the scope guarantees that.
 */
struct FTaskAccessHandle
{
	FExternalAccessContextContainer Contexts;
	uint16 DebugId = 0;
};

SCENE_DATA_FORCEINLINE FTaskAccessHandle CaptureTaskAccess()
{
	const FExternalAccessContextContainer* Current = GetExternalAccessContextsRef();
	return FTaskAccessHandle{ Current ? *Current : FExternalAccessContextContainer{}, GetEffectiveDebugId() };
}

/** As CaptureTaskAccess, for rights that will be entered by several workers at the same time. */
SCENE_DATA_FORCEINLINE FTaskAccessHandle CaptureParallelTaskAccess()
{
	FTaskAccessHandle Handle = CaptureTaskAccess();
	Handle.Contexts.bParallelAccess = true;
	return Handle;
}

/** Grants the calling scope the access rights and race-detector identity captured in the handle. */
struct FTaskAccessScope
{
	UE_NONCOPYABLE(FTaskAccessScope);

	SCENE_DATA_FORCEINLINE explicit FTaskAccessScope(const FTaskAccessHandle& Handle UE_LIFETIMEBOUND)
		: DebugScope(Handle.DebugId)
		, PrevContexts(GetExternalAccessContextsRef())
	{
		GetExternalAccessContextsRef() = &Handle.Contexts;
	}

	SCENE_DATA_FORCEINLINE ~FTaskAccessScope()
	{
		GetExternalAccessContextsRef() = PrevContexts;
	}

private:
	FDebugIdScope DebugScope;
	const FExternalAccessContextContainer* PrevContexts;
};


class FSyncScope;

class FDependencyManager
{
public:
	enum class EWaitState
	{
		None,
		Read,
		Write,
	};

	struct FParameter
	{
		int32 ResourceId = INDEX_NONE;
		EAccessFlags AccessFlags = EAccessFlags::Default;
	};


	struct FResourceState
	{
		int32 LastReadEventId      = INDEX_NONE;
		int32 LastWriteEventId     = INDEX_NONE;
		EWaitState WaitState       = EWaitState::None;
	};

	struct FResourceEvent
	{
		int32 TaskId          = INDEX_NONE;
		int32 PreviousEventId = INDEX_NONE;
		bool  bReadEvent      = true;
	};

	FDependencyManager() = default;
	RENDERCORE_API ~FDependencyManager();

	FDependencyManager(const FDependencyManager&) = delete;
	void operator=(const FDependencyManager&) = delete;

	/**
	 * Asserts that nothing is in flight or registered.
	 */
	RENDERCORE_API void CheckIdle() const;

	RENDERCORE_API bool WaitForResoureRead(int32 ResourceId);
	RENDERCORE_API bool WaitForResoureWrite(int32 ResourceId);

#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	/**
	 * Peek variants of the waits, for parallel bodies that must never synchronize: true if the corresponding
	 * WaitForResoure* would actually block on a still-running task. Read-only - safe from workers while the
	 * launching thread is blocked in the parallel loop (nothing mutates the tracking state meanwhile).
	 */
	RENDERCORE_API bool IsWaitRequiredForRead(int32 ResourceId) const;
	RENDERCORE_API bool IsWaitRequiredForWrite(int32 ResourceId) const;
#endif

	RENDERCORE_API void ProcessDependencies(
		FBaseAccessContext& ChildDepCtx,
		TArray<UE::Tasks::FTask>& Prerequisites,
		int32 TaskId,
		TConstArrayView<FParameter> ReadDeps,
		TConstArrayView<FParameter> WriteDeps,
		bool bIsRunningAsync);

	int32 GetNextTaskId() const { return Tasks.Num(); }

	bool IsInSyncScope() const { return CurrentSyncScope != nullptr; }

	/** The process-wide synchronization domain every lifetime domain attaches to. */
	RENDERCORE_API static FDependencyManager& GetGlobal();

	/**
	 * Reserves the lowest free resource ID, from any thread. The tracking arrays catch up on the render thread when
	 * tasks are next scheduled, which is also the earliest the scheduler can learn of the resource.
	 * The names are kept for validation messages.
	 */
	RENDERCORE_API int32 AllocateResourceId(const TCHAR* OwnerTypeName, const TCHAR* DataTypeName, int32 SlotInOwner);

	/** 
	 * Releases an ID for reuse. 
	 * Allowed from render thread with no sync scope open, so no tracked task or recorded event can refer to it. 
	 */
	RENDERCORE_API void FreeResourceId(int32 ResourceId);

	/** High-water mark of the ID space, the size of the access-rights masks of newly launched tasks. */
	int32 GetNumResourceIds() const { return NumResourceIds.load(std::memory_order_relaxed); }

#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	/** Per-resource naming for validation messages, filled at resource-ID allocation time. */
	struct FResourceDebugInfo
	{
		const TCHAR* OwnerTypeName = TEXT("");
		const TCHAR* DataTypeName = TEXT("");
		// RegistrationId within the owning manager; disambiguates same-typed arrays. INDEX_NONE for TResource.
		int32 SlotInOwner = INDEX_NONE;
	};

	RENDERCORE_API FString GetResourceDebugString(int32 ResourceId) const;
	RENDERCORE_API FString BuildAccessViolationMessage(int32 ResourceId, bool bWriteAccess, const FTaskAccessRights& AccessRights) const;
#endif

	/**
	 * Records a the task handle for a tracked task, for which the ID is allocated by calling GetNextTaskId in PrepareChildAccessContexts.
	 * These must always line up 1:1. Not intended for general use, all common use cases should go via the SceneData::Add*Task API.
	 * Outside a scope the task has run inline and the tracking state is reset instead of recorded.
	 */
	RENDERCORE_API void OnTaskLaunched(int32 TaskId, const UE::Tasks::FTask& Task);

	/** Test-only override: launch processing tasks asynchronously even without a threaded renderer (BlankProgram). */
	RENDERCORE_API static bool bForceParallelTasks;

	/** */
	FSceneRenderingBulkObjectAllocator ChildContextStorage;

	/** Root context for this synchronization domain (untracked accesses resolve to this outside tasks). */
	FBaseAccessContext RootContext{*this};

private:
	friend class FBaseAccessContext;
	friend class FSyncScope;

	void WaitAndClear(const FResourceEvent& Event);
	void ResetTrackingState();

	TArray<FResourceEvent>   ResourceEvents;
	TArray<FResourceState>   ResourceHeadState;
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	TArray<FResourceDebugInfo> ResourceDebugInfos;
#endif
	TArray<UE::Tasks::FTask> Tasks;
	uint32                   CurrentContextId = 1u;

	/** Guards AllocatedResourceIds and ResourceDebugInfos, the only state touched off the render thread. */
	mutable UE::FMutex       ResourceIdLock;
	TBitArray<>              AllocatedResourceIds;
	std::atomic<int32>       NumResourceIds{ 0 };
	FSyncScope*              CurrentSyncScope = nullptr;
	/**
	 * Suppress checks caused by accessing the root context via non-RT, this allows arbitrary tasks to unsafely access the data for legacy purposes.
	 * TODO: Remove this when things are converted.
	 */
	static bool bSuppressRootContextValidation;

	// TODO: validate outstanding contexts, std::atomic<int32>       ActiveContextCount = 0;
};

/**
 * Bounds what the tasks launched inside it may reference (the graph builder, the scene renderer, arena-owned access contexts).
 * Closing the scope waits for every task launched while it was the innermost open scope. 
 * Without an open scope the launch helpers run tasks inline, so nothing asynchronous exists outside one; closing the outermost scope resets the dependency manager's tracking state.
 * Render thread only. 
 * Scopes nest.
 */
class FSyncScope
{
public:
	RENDERCORE_API explicit FSyncScope(FDependencyManager& InDependencyManager);
	RENDERCORE_API ~FSyncScope();
	UE_NONCOPYABLE(FSyncScope);

private:
	friend class FDependencyManager;

	FDependencyManager& DependencyManager;
	FSyncScope* Outer = nullptr;
	/** Tasks launched in the scope are the manager's task list from here on. The outermost scope waits the whole list regardless. */
	int32 FirstTaskIndex = 0;
};

/**
 * The resources sharing lifetime (e.g., those in a Scene) register here.
 * This allows common state to be tracked for all resources in the various managers in a Scene.
 */
class FLifetimeDomain
{
public:
	explicit FLifetimeDomain(FDependencyManager& InDependencyManager)
		: DependencyManager(InDependencyManager)
	{
	}

	~FLifetimeDomain()
	{
#if DO_CHECK
		checkf(ResourceIds.IsEmpty(), TEXT("%d SceneData resources outlive their lifetime domain."), ResourceIds.Num());
#endif
	}

	UE_NONCOPYABLE(FLifetimeDomain);

	/** Allocates the resource's ID; the registrant owns it and returns it through UnregisterResource. */
	int32 RegisterResource(const TCHAR* OwnerTypeName, const TCHAR* DataTypeName, int32 SlotInOwner)
	{
		checkf(!bRegistrationFinalized, TEXT("Registering a SceneData resource after the lifetime domain's FinalizeRegistration; all resources must be registered during setup."));
		const int32 ResourceId = DependencyManager.AllocateResourceId(OwnerTypeName, DataTypeName, SlotInOwner);
#if DO_CHECK
		ResourceIds.Add(ResourceId);
#endif
		return ResourceId;
	}

	/** Releases the resource's ID; render thread, outside any sync scope (see FDependencyManager::FreeResourceId). */
	void UnregisterResource(int32 ResourceId)
	{
#if DO_CHECK
		checkf(ResourceIds.RemoveSingleSwap(ResourceId, EAllowShrinking::No) == 1, TEXT("Resource %d was not registered with this lifetime domain."), ResourceId);
#endif
		DependencyManager.FreeResourceId(ResourceId);
	}

	void FinalizeRegistration()
	{
		check(!bRegistrationFinalized);
		bRegistrationFinalized = true;
	}

	bool IsRegistrationFinalized() const { return bRegistrationFinalized; }

	FDependencyManager& GetDependencyManager() const { return DependencyManager; }
	FBaseAccessContext& GetRootAccessContext() const { return DependencyManager.RootContext; }

private:
	FDependencyManager& DependencyManager;
#if DO_CHECK
	TArray<int32> ResourceIds;
#endif
	bool bRegistrationFinalized = false;
};

/**
 */
inline FDependencyManager& FBaseDataManager::GetDependencyManager() const
{
	return LifetimeDomain.GetDependencyManager();
}

inline FBaseAccessContext& FBaseDataManager::GetRootAccessContext() const
{
	return LifetimeDomain.GetRootAccessContext();
}

inline void FBaseDataManager::SetProcessingStage(EProcessingStage NewStage)
{
	CurrentProcessingStage = NewStage;
}

inline FBaseDataArray::FBaseDataArray(FBaseDataManager& InManager, const TCHAR* InDataTypeName)
	: Manager(InManager)
	, RegistrationId(InManager.RegisterDataArray(this))
	, ResourceId(InManager.GetLifetimeDomain().RegisterResource(InManager.GetDebugTypeName(), InDataTypeName, RegistrationId))
	, DataTypeName(InDataTypeName)
{
}

inline FBaseDataArray::~FBaseDataArray()
{
	Manager.GetLifetimeDomain().UnregisterResource(ResourceId);
}

/**
 * An owned resource ID without data, with the rules of any resource: registered during setup, released on the render thread outside any sync scope.
 * A TResource constructed from it uses its ID, so the resource can live for less than the handle, e.g. between two points inside a sync scope: destroying it frees no ID.
 * At most one TResource is bound to a handle at a time.
 */
class FResourceHandle
{
public:
	FResourceHandle(FLifetimeDomain& InLifetimeDomain, const TCHAR* OwnerTypeName, const TCHAR* DataTypeName)
		: LifetimeDomain(InLifetimeDomain)
		, ResourceId(InLifetimeDomain.RegisterResource(OwnerTypeName, DataTypeName, INDEX_NONE))
	{
	}

	~FResourceHandle()
	{
#if DO_CHECK
		checkf(!bBound, TEXT("A SceneData resource handle is destroyed while a resource is bound to it."));
#endif
		LifetimeDomain.UnregisterResource(ResourceId);
	}

	UE_NONCOPYABLE(FResourceHandle);

	int32 GetResourceId() const { return ResourceId; }
	FLifetimeDomain& GetLifetimeDomain() const { return LifetimeDomain; }

private:
	template <typename DataType> friend class TResource;

	void Bind()
	{
#if DO_CHECK
		checkf(!bBound, TEXT("A SceneData resource handle is bound to a second resource while the first is alive."));
		bBound = true;
#endif
	}

	void Unbind()
	{
#if DO_CHECK
		check(bBound);
		bBound = false;
#endif
	}

	FLifetimeDomain& LifetimeDomain;
	int32 ResourceId = INDEX_NONE;
#if DO_CHECK
	bool bBound = false;
#endif
};

/**
 * Declares an arbitrary piece of data a tracked resource, registered with a lifetime domain. 
 * Reads and writes go through RAII views that are thin reference wrappers with the same validation and root-context sync semantics as the data-array views.
 */
template <typename DataType>
class TResource
{
public:
	explicit TResource(FLifetimeDomain& InLifetimeDomain)
		: LifetimeDomain(InLifetimeDomain)
		, ResourceId(InLifetimeDomain.RegisterResource(TEXT("TResource"), GetGeneratedTypeName<DataType>(), INDEX_NONE))
	{
	}

	template <typename... ArgTypes>
	explicit TResource(FLifetimeDomain& InLifetimeDomain, ArgTypes&&... Args)
		: Data(Forward<ArgTypes>(Args)...)
		, LifetimeDomain(InLifetimeDomain)
		, ResourceId(InLifetimeDomain.RegisterResource(TEXT("TResource"), GetGeneratedTypeName<DataType>(), INDEX_NONE))
	{
	}

	/** Uses the handle's ID, registering none; the handle must outlive the resource. */
	template <typename... ArgTypes>
	explicit TResource(FResourceHandle& InHandle, ArgTypes&&... Args)
		: Data(Forward<ArgTypes>(Args)...)
		, LifetimeDomain(InHandle.GetLifetimeDomain())
		, ResourceId(InHandle.GetResourceId())
		, Handle(&InHandle)
	{
		InHandle.Bind();
	}

	/**
	 * Returns the resource ID to the domain; render thread, outside any sync scope (see FDependencyManager::FreeResourceId).
	 * A resource bound to a handle frees no ID, so it may be destroyed inside a sync scope; it first waits for the tasks that declared it, so none outlives its data.
	 */
	~TResource()
	{
		if (Handle != nullptr)
		{
			check(IsInRenderingThread());
			LifetimeDomain.GetDependencyManager().WaitForResoureWrite(ResourceId);
			Handle->Unbind();
			return;
		}
		LifetimeDomain.UnregisterResource(ResourceId);
	}

	UE_NONCOPYABLE(TResource);

	class FReadView : private FBaseAccessContext::FReadScope
	{
	public:
		SCENE_DATA_FORCEINLINE explicit FReadView(const TResource& InResource, FBaseAccessContext& InAccessContext)
			: FBaseAccessContext::FReadScope(InAccessContext, InResource.GetResourceId())
			, Resource(InResource)
		{
		}

		SCENE_DATA_FORCEINLINE const DataType& Get() const { return Resource.Data; }
		SCENE_DATA_FORCEINLINE const DataType& operator*() const { return Resource.Data; }
		SCENE_DATA_FORCEINLINE const DataType* operator->() const { return &Resource.Data; }

	private:
		const TResource& Resource;
	};

	class FWriteView : private FBaseAccessContext::FWriteScope
	{
	public:
		SCENE_DATA_FORCEINLINE explicit FWriteView(TResource& InResource, FBaseAccessContext& InAccessContext)
			: FBaseAccessContext::FWriteScope(InAccessContext, InResource.GetResourceId())
			, Resource(InResource)
		{
		}

		SCENE_DATA_FORCEINLINE DataType& Get() const { return Resource.Data; }
		SCENE_DATA_FORCEINLINE DataType& operator*() const { return Resource.Data; }
		SCENE_DATA_FORCEINLINE DataType* operator->() const { return &Resource.Data; }

	private:
		TResource& Resource;
	};

	SCENE_DATA_FORCEINLINE FReadView GetReadView(FBaseAccessContext& AccessContext) const
	{
		return FReadView(*this, AccessContext);
	}

	SCENE_DATA_FORCEINLINE FReadView GetReadView() const
	{
		return FReadView(*this, ResolveAccessContext());
	}

	SCENE_DATA_FORCEINLINE FWriteView GetWriteView(FBaseAccessContext& AccessContext)
	{
		return FWriteView(*this, AccessContext);
	}

	SCENE_DATA_FORCEINLINE FWriteView GetWriteView()
	{
		return FWriteView(*this, ResolveAccessContext());
	}

	int32 GetResourceId() const { return ResourceId; }
	FDependencyManager& GetDependencyManager() const { return LifetimeDomain.GetDependencyManager(); }

private:
	SCENE_DATA_FORCEINLINE FBaseAccessContext& ResolveAccessContext() const
	{
		if (const FExternalAccessContextContainer* Contexts = GetExternalAccessContextsRef())
		{
			if (FBaseAccessContext* AccessContext = Contexts->GetBase())
			{
				return *AccessContext;
			}
		}
		return LifetimeDomain.GetRootAccessContext();
	}

	DataType Data;
	FLifetimeDomain& LifetimeDomain;
	int32 ResourceId = INDEX_NONE;
	FResourceHandle* Handle = nullptr;
};


template <typename InIdType>
class TDataManager : public FBaseDataManager
{
public:
	using FId = InIdType;

	// useful alias for derived class - a derived impl
	using FDataManager = TDataManager<FId>;

	// Helper type aliases
	template <typename DataType>
	using TDataArrayDirect = SceneData::TDataArray<DataType, SceneData::EMapping::Direct, FDataManager>;
	template <typename DataType, SceneData::EMapping Mapping>
	using TDataArray = SceneData::TDataArray<DataType, Mapping, FDataManager>;
	// Dirty flag array, specialized storage type that doesn't actually have any corresponding data
	using FDataArrayDirty = SceneData::TDataArray<void, SceneData::EMapping::DirtyFlag, FDataManager>;
	// Sparse array: only a subset of IDs carry data; elements are constructed lazily on first write.
	template <typename DataType>
	using TDataArraySparse = SceneData::TDataArray<DataType, SceneData::EMapping::Sparse, FDataManager>;
	// Deferred allocation mode only: elements live from Allocate to Free, see EMapping::Immediate.
	template <typename DataType>
	using TDataArrayImmediate = SceneData::TDataArray<DataType, SceneData::EMapping::Immediate, FDataManager>;
	// Defined as what GetReadView/GetWriteView actually return so specializations resolve too: the general
	// arrays inherit the views from TDataArrayImpl, while e.g. TDataArray<bool> provides its own view type.
	template <typename DataType>
	using TReadViewSparse = decltype(DeclVal<const TDataArraySparse<DataType>>().GetReadView());
	template <typename DataType>
	using TReadViewDirect = decltype(DeclVal<const TDataArrayDirect<DataType>>().GetReadView());
	template <typename DataType>
	using TWriteViewSparse = decltype(DeclVal<TDataArraySparse<DataType>>().GetWriteView());
	template <typename DataType>
	using TWriteViewDirect = decltype(DeclVal<TDataArrayDirect<DataType>>().GetWriteView());

	using FAccessContext = FBaseAccessContext;
	using FParameters    = SceneData::FParameters;

	/** Stable slot index shared by FParameters::ManagerSlots and FExternalAccessContextContainer::Entries. */
	static uint32 GetManagerTypeIndex()
	{
		static uint32 CachedIndex = TNumericLimits<uint32>::Max();
		if (CachedIndex == TNumericLimits<uint32>::Max())
		{
			CachedIndex = FExternalAccessContextContainer::AllocateManagerTypeIndex(GetGeneratedTypeName<TDataManager>());
		}
		return CachedIndex;
	}

	/**
	 * The access context for this manager: inside a task, the per-manager child context (slot keyed by
	 * this manager's type, carrying the launch-time processing stage); otherwise the domain root.
	 */
	SCENE_DATA_FORCEINLINE FBaseAccessContext& ResolveAccessContext() const
	{
		if (const FExternalAccessContextContainer* Contexts = GetExternalAccessContextsRef())
		{
			if (FBaseAccessContext* AccessContext = Contexts->Get<TDataManager>())
			{
				return *AccessContext;
			}
		}
		return GetRootAccessContext();
	}

	/** The processing stage governing access from the calling context, see GetProcessingStage. */
	EProcessingStage ResolveProcessingStage() const
	{
		return GetProcessingStage(ResolveAccessContext(), EAccessContextValidationMode::RequireValidContext);
	}

	/** Element access: ordered against the commit by the array's own declaration, so the committed-state read is not validated separately. */
	int32 IdToIndex(FId Id) const
	{
		check(IsValidIndexInternal(Id));
		return Id.GetIndex();
	}

	explicit TDataManager(FLifetimeDomain& InLifetimeDomain, EAllocationMode InAllocationMode = EAllocationMode::Windowed)
		: FBaseDataManager(InLifetimeDomain, InAllocationMode)
		, DirtyState(this)
	{
		DebugTypeName = GetGeneratedTypeName<TDataManager>();
		DirtyStateResourceId = InLifetimeDomain.RegisterResource(DebugTypeName, TEXT("DirtyState"), INDEX_NONE);
		if (AllocationMode == EAllocationMode::Deferred)
		{
			AllocationResourceId = InLifetimeDomain.RegisterResource(DebugTypeName, TEXT("DeferredAllocations"), INDEX_NONE);
		}
	}

	~TDataManager()
	{
		LifetimeDomain.UnregisterResource(DirtyStateResourceId);
		if (AllocationResourceId != INDEX_NONE)
		{
			LifetimeDomain.UnregisterResource(AllocationResourceId);
		}
	}

	/** Deferred mode: reservations or frees are waiting for the next update. Render thread (syncs), or a task that declared ReadAllocations or Allocations. */
	bool HasDeferredAllocations() const
	{
		check(AllocationMode == EAllocationMode::Deferred);
		return ReadPendingState([this]() { return HasDeferredAllocationsInternal(); });
	}

	/**
	 */
	void BeginPreUpdate()
	{
		check(CurrentProcessingStage == EProcessingStage::None || CurrentProcessingStage == EProcessingStage::ReadOnlyUntracked);
		// The dirty state is written from here on; a nested sync scope does not wait for the previous update's reset.
		FBaseAccessContext::FWriteScope DirtyStateScope(ResolveAccessContext(), DirtyStateResourceId);
		SetProcessingStage(EProcessingStage::PreUpdate);
		if (AllocationMode == EAllocationMode::Deferred)
		{
			FBaseAccessContext::FWriteScope Scope(ResolveAccessContext(), AllocationResourceId);
			CaptureDeferredDeletes(DirtyState);
		}
	}

	/**
	 */
	void EndPreUpdate()
	{
		check(CurrentProcessingStage == EProcessingStage::PreUpdate);
		SetProcessingStage(EProcessingStage::Update);
	}

	/**
	 */
	void EndUpdate();

	/**
	 * Transition to read only stage, after which all read only access is untracked and write access is not permitted.
	 */
	void BeginReadOnlyUntracked();

	/** */
	FParameters MakeParameters(UE::FSourceLocation DeclarationSite = UE::FSourceLocation::Current());

	/** The id is committed. Deferred mode: render thread, or a task that declared ReadAllocations or Allocations (validated). */
	bool IsValidIndex(FId Id) const
	{
		ValidateAllocatorRead(EAllocatorRead::Committed);
		return IsValidIndexInternal(Id);
	}

	/**
	 * IsValidIndex asked through one of the manager's data arrays (IsValidId, IsDirty, Contains).
	 * Deferred mode: a task that declared the array may ask without declaring the allocations, as it may access the array's elements.
	 * The committed ids change only in LockAllocations, with every array held for write since UnlockAllocations.
	 */
	bool IsValidIndex(FId Id, [[maybe_unused]] const FBaseDataArray& Array) const
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		if (AllocationMode == EAllocationMode::Deferred)
		{
			ValidateDeferredArrayIdRead(Array.GetResourceId());
		}
#endif
		return IsValidIndexInternal(Id);
	}

	/** Deferred mode: the id is allocated and not freed. Render thread (syncs), or a task that declared ReadAllocations or Allocations (validated). */
	SCENE_DATA_FORCEINLINE bool IsLiveIndex(FId Id) const
	{
		if (AllocationMode == EAllocationMode::Deferred)
		{
			return ReadPendingState([this, Id]() { return IsLiveIndexInternal(Id.GetIndex()); });
		}
		return IsLiveIndexInternal(Id.GetIndex());
	}

	/** Number of committed ids. Deferred mode: as IsValidIndex. */
	int32 Num() const
	{
		ValidateAllocatorRead(EAllocatorRead::Committed);
		return FBaseDataManager::Num();
	}

	/**
	 * Windowed mode: allocation window only.
	 * Deferred mode: any time, on the render thread (waits for the tasks using the allocator state or an Immediate array) or in a task that declared Allocations; the id has data from the next LockAllocations.
	 */
	FId Allocate(int32 TypeId)
	{
		if (AllocationMode == EAllocationMode::Deferred)
		{
			checkf(!IsParallelAccess(), TEXT("Allocate on %s from a parallel body; the allocator state is shared by the whole declared access."), DebugTypeName);
			FAllocatorWriteScope Scope(*this, ResolveAccessContext());
			return FId(IdAllocator.Reserve(TypeId, PendingMask, PendingChunks));
		}
		return FId(AllocateInternal(TypeId, DirtyState));
	}

	/** Windowed mode: allocation window only, after MarkDeleted. Deferred mode: as Allocate; takes effect at the next update. */
	void Free(FId Id)
	{
		check(Id.IsValid());
		if (AllocationMode == EAllocationMode::Deferred)
		{
			checkf(!IsParallelAccess(), TEXT("Free on %s from a parallel body; the allocator state is shared by the whole declared access."), DebugTypeName);
			FAllocatorWriteScope Scope(*this, ResolveAccessContext());
			CheckLiveIndexInternal(Id.GetIndex());
			IdAllocator.ReleaseDeferred(Id.GetIndex(), PendingMask, PendingChunks);
			return;
		}
		// Make sure we're not deleting something that was not marked for delete.
		check(DirtyState.IsDeleted(Id));
		FreeInternal(Id.GetIndex(), DirtyState);
	}

	struct FFilter
	{
		// TODO: negation, more complex epressions??? Count generalize to predicate, but no way to optimize that (well, can be done but difficult for users to reason about perhaps)

		FFilter& Any(const TBaseDataArray<FDataManager>& Array)
		{
			return *this;
		}

		/** Existence term for sparse and Immediate arrays: only ids with a constructed element. Immediate: freed ids keep their element until the commit, see EMapping::Immediate. */
		template <typename DataType, EMapping Mapping>
		requires (Mapping == EMapping::Sparse || Mapping == EMapping::Immediate)
		FFilter& Any(const TDataArray<DataType, Mapping>& Array)
		{
			AnyItems.Emplace(FItem{ &Array.GetValidMask(), &Array.GetValidChunkSummary() });
			return *this;
		}

		/**
		 * Union-term for a stand-alone mask, indexed like the manager's ids (a shorter mask reads as zero past its end).
		 * TODO: FItem is FDefaultAllocator-typed, so masks on other allocators (SceneRenderingAllocator) cannot be passed yet.
		 * TODO: The mask should be typed on the FId type of the manager.
		 */
		FFilter& Any(const FHierarchicalDirtyMask& Mask)
		{
			if (!Mask.IsEmpty())
			{
				AnyItems.Emplace(FItem{ &Mask.GetBits(), &Mask.GetChunkSummary() });
			}
			else
			{
				// Signal that we asked for this but there weren't any
				AnyItems.Emplace(FItem{});
			}
			return *this;
		}

		/**
		 * Value-filter term for bool arrays: only IDs whose stored value is true. The chunk summary
		 * participates in the hierarchical scan (unlike the no-op generic dense overload above).
		 */
		FFilter& Any(const TDataArray<bool, EMapping::Direct>& Array)
		{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
			FBaseAccessContext::FReadScope Scope(Array.DataManager.ResolveAccessContext(), Array.GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
			AnyItems.Emplace(FItem{ &Array.GetStoredBits(), &Array.GetChunkSummary() });
			return *this;
		}

		/** All-side variant of the bool value-filter term: the stored value must be true (ANDed with the other terms). */
		FFilter& All(const TDataArray<bool, EMapping::Direct>& Array)
		{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
			FBaseAccessContext::FReadScope Scope(Array.DataManager.ResolveAccessContext(), Array.GetResourceId(), FBaseAccessContext::ESyncMode::ValidateOnly);
#endif
			AllItems.Emplace(FItem{ &Array.GetStoredBits(), &Array.GetChunkSummary() });
			return *this;
		}

		/** Existence term for sparse and Immediate arrays: only IDs with an allocated element (ANDed with the other terms). */
		template <typename DataType, EMapping Mapping>
		requires (Mapping == EMapping::Sparse || Mapping == EMapping::Immediate)
		FFilter& All(const TDataArray<DataType, Mapping>& Array)
		{
			AllItems.Emplace(FItem{ &Array.GetValidMask(), &Array.GetValidChunkSummary() });
			return *this;
		}

		FFilter& Dirty(const TBaseDataArray<FDataManager>& Array)
		{
			// Only valid in the update stage (launch-time stage for async task bodies)
			check(Array.DataManager.ResolveProcessingStage() == EProcessingStage::Update);

			const auto& DirtyMasks = Array.DataManager.DirtyState.DirtyMasks;
			if (!DirtyMasks.IsEmpty() && !DirtyMasks[Array.GetRegistrationId()].IsEmpty())
			{
				const FHierarchicalDirtyMask& Tracked = DirtyMasks[Array.GetRegistrationId()];
				AnyItems.Emplace(FItem{ &Tracked.GetBits(), &Tracked.GetChunkSummary() });
			}
			else
			{
				// Signal that we asked for this but there weren't any
				AnyItems.Emplace(FItem{});
			}
			return *this;
		}

		FFilter& IncludeAdded()
		{
			bIncludeAdded = true;
			return *this;
		}

		FFilter& IncludeDeleted()
		{
			bIncludeDeleted = true;
			return *this;
		}

		FFilter& OnlyDeleted()
		{
			bOnlyDeleted = true;
			return *this;
		}

		// Reset everything
		void IncludeEverything() { *this = FFilter{}; }

	public:
		struct FItem
		{
			const FChunkBitMask* Mask = nullptr;
			const FChunkBitMask* ChunkSummary = nullptr;
		};

		bool IsIncludeAdded() const { return bIncludeAdded; }
		bool IsIncludeDeleted() const { return bIncludeDeleted; }
		bool IsOnlyDeleted() const { return bOnlyDeleted; }
		const TArray<FItem, TInlineAllocator<32>>& GetAllItems() const { return AllItems; }
		const TArray<FItem, TInlineAllocator<8>>& GetAnyItems() const { return AnyItems; }

	protected:
		bool bIncludeAdded = false;
		bool bIncludeDeleted = false;
		bool bOnlyDeleted = false;

		// These flags must all be met (logical AND).
		TArray<FItem, TInlineAllocator<32>> AllItems;
		// One of these must be met (logical OR)
		TArray<FItem, TInlineAllocator<8>> AnyItems;
	};

	struct TFilteredIdView
	{
		using FIdType = FId;

		const TDataManager& SceneData;

		const FChunkBitMask* AllocatedMask = nullptr;
		// These flags must all be met.
		TArray<const FChunkBitMask*, TInlineAllocator<8>> All;
		// One of these must be met
		TArray<const FChunkBitMask*, TInlineAllocator<8>> Any;
		TChunkBitMask<SceneRenderingAllocator> IterChunkMask;
		bool bIsEmptySet = false;

		/**
		 * The ids of one chunk that pass the filter, as a bit mask (bit N is the id ChunkIndex * FIdAllocator::ChunkSize + N).
		 * IterChunkMask only proves that each term has some set bit in the chunk, so this still has to sample every
		 * term - and can come back empty for a chunk IterChunkMask kept.
		 */
		SCENE_DATA_FORCEINLINE uint64 GetChunkWord(int32 ChunkIndex) const
		{
			uint64 Word = AllocatedMask->GetChunkWord(ChunkIndex);
			for (const FChunkBitMask* Mask : All)
			{
				Word &= Mask->GetChunkWord(ChunkIndex);
			}
			if (!Any.IsEmpty())
			{
				uint64 AnyWord = 0ULL;
				for (const FChunkBitMask* Mask : Any)
				{
					AnyWord |= Mask->GetChunkWord(ChunkIndex);
				}
				Word &= AnyWord;
			}
			return Word;
		}

		/**
		 * True iff iterating this view would yield at least one id.
		 */
		bool AreAnyValid() const
		{
			if (bIsEmptySet)
			{
				return false;
			}
			const FIterator FirstValid(*this);
			return static_cast<bool>(FirstValid);
		}

		/**
		 * Upper bound on the number of IDs this view will yield. Counted in units of 64 items.
		 */
		int32 GetUpperBoundCount() const
		{
			if (bIsEmptySet)
			{
				return 0;
			}
			const int32 RawUpper = IterChunkMask.CountSetBits() * FChunkBitMask::BitsPerWord;
			return AllocatedMask ? FMath::Min(RawUpper, AllocatedMask->Num()) : RawUpper;
		}

		// Note: Do not capture a reference to the Filter: It is commonly a temporary built inline in a range-based for, which is destroyed before the loop body runs.
		TFilteredIdView(const FFilter& Filter, const TDataManager& InSceneData)
			: SceneData(InSceneData)
		{
			SceneData.ValidateAllocatorRead(EAllocatorRead::Committed);
			AllocatedMask = &SceneData.IdAllocator.AllocatedIdMask;
			const int32 NumChunks = AllocatedMask->NumChunks();

			// Local-only chunk-summary pointers. Used to compose IterChunkMask without touching
			// the main masks. Live only for the duration of this constructor.
			TArray<const FChunkBitMask*, TInlineAllocator<8>> AllSummaries;
			TArray<const FChunkBitMask*, TInlineAllocator<8>> AnySummaries;

			// AllocatedMask is an implicit All-term of every view, and the allocator's chunk mask is its chunk summary (see FIdAllocator::AllocatedChunkMask).
			AllSummaries.Add(&SceneData.IdAllocator.AllocatedChunkMask);

			bool bHasAnyTerm      = false;
			bool bAnyHasUntracked = false;

			auto AddTrackedToAny = [&](const FHierarchicalDirtyMask& Tracked)
			{
				Any.Add(&Tracked.GetBits());
				AnySummaries.Add(&Tracked.GetChunkSummary());
				bHasAnyTerm = true;
			};

			if (Filter.IsIncludeAdded() && !SceneData.DirtyState.AddedMask.IsEmpty())
			{
				check(SceneData.ResolveProcessingStage() == EProcessingStage::Update);
				AddTrackedToAny(SceneData.DirtyState.AddedMask);
			}
			if (Filter.IsIncludeDeleted() && !SceneData.DirtyState.DeletedMask.IsEmpty())
			{
				check(SceneData.ResolveProcessingStage() == EProcessingStage::PreUpdate);
				AddTrackedToAny(SceneData.DirtyState.DeletedMask);
			}
			check(!(Filter.IsOnlyDeleted() && Filter.IsIncludeDeleted()));
			if (Filter.IsOnlyDeleted())
			{
				check(SceneData.ResolveProcessingStage() == EProcessingStage::PreUpdate);
				if (SceneData.DirtyState.DeletedMask.IsEmpty())
				{
					// An empty AND term empties the whole set; it must not silently drop out and widen it.
					bIsEmptySet = true;
				}
				else
				{
					All.Add(&SceneData.DirtyState.DeletedMask.GetBits());
					AllSummaries.Add(&SceneData.DirtyState.DeletedMask.GetChunkSummary());
				}
			}

			for (const typename FFilter::FItem& Item : Filter.GetAnyItems())
			{
				if (Item.Mask)
				{
					Any.Add(Item.Mask);
					bHasAnyTerm = true;
					if (Item.ChunkSummary)
					{
						AnySummaries.Add(Item.ChunkSummary);
					}
					else
					{
						// Untracked term: cannot narrow IterChunkMask against this Any.
						bAnyHasUntracked = true;
					}
				}
			}

			for (const typename FFilter::FItem& Item : Filter.GetAllItems())
			{
				if (Item.Mask)
				{
					All.Add(Item.Mask);
					if (Item.ChunkSummary)
					{
						AllSummaries.Add(Item.ChunkSummary);
					}
				}
			}

			// None of what was asked for has any changes
			bIsEmptySet = bIsEmptySet
				|| (!bHasAnyTerm && (!Filter.GetAnyItems().IsEmpty() || Filter.IsIncludeAdded() || Filter.IsIncludeDeleted()))
				|| (All.IsEmpty() && !Filter.GetAllItems().IsEmpty());

			if (!bIsEmptySet && NumChunks > 0)
			{
				// Start IterChunkMask = all chunks in [0, NumChunks) set.
				IterChunkMask.SetNum(NumChunks, false);
				const int32 NumIterWords = IterChunkMask.NumChunks();
				for (int32 WordIndex = 0; WordIndex < NumIterWords; ++WordIndex)
				{
					IterChunkMask.Words[WordIndex] = ~0ULL;
				}
				// Tail-mask the last word so we don't iterate phantom chunks past NumChunks.
				const int32 BitsInLastWord = NumChunks - (NumIterWords - 1) * FChunkBitMask::BitsPerWord;
				if (BitsInLastWord < FChunkBitMask::BitsPerWord)
				{
					IterChunkMask.Words[NumIterWords - 1] = (1ULL << BitsInLastWord) - 1ULL;
				}

				// AND in each All-side summary: term must have a set chunk for that chunk to survive.
				for (const FChunkBitMask* Summary : AllSummaries)
				{
					const int32 SharedWords = FMath::Min(NumIterWords, Summary->NumChunks());
					for (int32 WordIndex = 0; WordIndex < SharedWords; ++WordIndex)
					{
						IterChunkMask.Words[WordIndex] &= Summary->Words[WordIndex];
					}
					// Words past the summary's range contribute zero to an AND.
					for (int32 WordIndex = SharedWords; WordIndex < NumIterWords; ++WordIndex)
					{
						IterChunkMask.Words[WordIndex] = 0ULL;
					}
				}

				// AND in OR-of-Any-summaries. Skip when an untracked Any term is present —
				// we have no summary for it and must not narrow against the OR.
				if (bHasAnyTerm && !bAnyHasUntracked)
				{
					for (int32 WordIndex = 0; WordIndex < NumIterWords; ++WordIndex)
					{
						uint64 AnyWord = 0ULL;
						for (const FChunkBitMask* Summary : AnySummaries)
						{
							AnyWord |= Summary->GetChunkWord(WordIndex);
						}
						IterChunkMask.Words[WordIndex] &= AnyWord;
					}
				}
			}
		}

		struct FIterator
		{
			const TFilteredIdView& View;
			int32  ChunkIndex   = 0;
			uint64 CurrentBits  = 0ULL;
			TChunkBitMask<SceneRenderingAllocator>::FSetBitIterator SummaryIt;

			SCENE_DATA_FORCEINLINE FIterator(const TFilteredIdView& InView, bool bIsTheEnd = false)
				: View(InView)
				, SummaryIt(InView.IterChunkMask, /*bIsEnd*/ bIsTheEnd || InView.bIsEmptySet)
			{
				if (bIsTheEnd || InView.bIsEmptySet)
				{
					ChunkIndex  = InView.IterChunkMask.NumChunks() * FChunkBitMask::BitsPerWord;
					CurrentBits = 0ULL;
				}
				else
				{
					AdvanceToNextNonEmptyChunk();
				}
			}

			SCENE_DATA_FORCEINLINE bool operator==(const FIterator& Other) const
			{
				return ChunkIndex == Other.ChunkIndex && CurrentBits == Other.CurrentBits;
			}

			SCENE_DATA_FORCEINLINE bool operator!=(const FIterator& Other) const { return !(*this == Other); }

			SCENE_DATA_FORCEINLINE FId operator*() const
			{
				return FId{ ChunkIndex * FChunkBitMask::BitsPerWord + (int32)FMath::CountTrailingZeros64(CurrentBits) };
			}

			SCENE_DATA_FORCEINLINE explicit operator bool() const { return CurrentBits != 0ULL; }

			SCENE_DATA_FORCEINLINE void operator++()
			{
				CurrentBits &= CurrentBits - 1ULL;
				if (CurrentBits == 0ULL)
				{
					AdvanceToNextNonEmptyChunk();
				}
			}

			SCENE_DATA_FORCEINLINE void AdvanceToNextNonEmptyChunk()
			{
				while (true)
				{
					if (!SummaryIt)
					{
						ChunkIndex  = View.IterChunkMask.NumChunks() * FChunkBitMask::BitsPerWord;
						CurrentBits = 0ULL;
						return;
					}
					ChunkIndex = SummaryIt.GetIndex();
					++SummaryIt;

					// Inner verification: All-side AND + AllocatedMask + (Any-side OR if present).
					// IterChunkMask proves at least one term in each set is non-zero here, but
					// untracked masks (no summary) and AllocatedMask still need to be sampled.
					const uint64 Word = View.GetChunkWord(ChunkIndex);
					if (Word != 0ULL)
					{
						CurrentBits = Word;
						return;
					}
				}
			}
		};

		/** Enables range-based for loops, DO NOT USE DIRECTLY. */
		UE_FORCEINLINE_HINT FIterator begin() const { return FIterator(*this); }
		UE_FORCEINLINE_HINT FIterator end()   const { return FIterator(*this, true); }
	};

	FFilter MakeFilter() const { return FFilter{}; }

	TFilteredIdView GetIdView(const FFilter& Filter = FFilter{}) const
	{
		return TFilteredIdView{ Filter, *this };
	}

	void MarkDirty(int32 MemberId, FId ElementId)
	{
		check(ElementId.IsValid());
		DirtyState.MarkDirty(MemberId, IdToIndex(ElementId));
	}

	void MarkDirtyParallel(int32 MemberId, FId ElementId)
	{
		check(ElementId.IsValid());
		DirtyState.MarkDirtyParallel(MemberId, IdToIndex(ElementId));
	}

	void MarkAllDirty(int32 MemberId)
	{
		DirtyState.MarkAllDirty(MemberId);
	}

	void LockDirty(int32 MemberId, EDirtyLockMode Mode)
	{
		DirtyState.SetDirtyLocked(MemberId, Mode);
	}

	bool IsDirty(int32 MemberId, FId ElementId) const
	{
		check(ElementId.IsValid());
		return DirtyState.IsDirty(MemberId, IdToIndex(ElementId));
	}

	bool AreAnyDirty(int32 MemberId) const
	{
		return DirtyState.AreAnyDirty(MemberId);
	}

	class FDirtyState : public FBaseDirtyState
	{
	public:
		using FBaseDirtyState::FBaseDirtyState;
		using FBaseDirtyState::Reset;

		bool IsAdded(FId ElementId) const
		{
			check(ElementId.IsValid());
			return AddedMask.IsValidIndex(ElementId.GetIndex()) && AddedMask[ElementId.GetIndex()];
		}

		bool IsDeleted(FId ElementId) const
		{
			check(ElementId.IsValid());
			return DeletedMask.IsValidIndex(ElementId.GetIndex()) && DeletedMask[ElementId.GetIndex()];
		}

		void MarkDeleted(FId ElementId)
		{
			check(ElementId.IsValid());
			FBaseDirtyState::MarkDeleted(ElementId.GetIndex());
		}
	};
	FDirtyState DirtyState;

	void UnlockAllocations()
	{
		check(bLocked);
		bLocked = false;

		FAccessContext& AccessContext = ResolveAccessContext();

		const uint16 DebugId = SceneData::GetEffectiveDebugId();
		for (FBaseDataArray* Array : DataArrays)
		{
			AccessContext.BeginWriteAccess(Array->GetResourceId());
			Array->BeginWrite(DebugId);
		}
	}

	void LockAllocations()
	{
		// TODO: change the bLocked into a stage?
		check(!bLocked);
		bLocked = true;

		FAccessContext& AccessContext = ResolveAccessContext();
		const uint16 DebugId = SceneData::GetEffectiveDebugId();
		for (FBaseDataArray* Array : DataArrays)
		{
			Array->EndWrite(DebugId);
			AccessContext.EndWriteAccess(Array->GetResourceId());
		}
		if (AllocationMode == EAllocationMode::Deferred)
		{
			// Held across the array updates too: the immediate-mapped ones read the pending state.
			FAllocatorWriteScope Scope(*this, AccessContext);
			IdAllocator.CommitDeferred(PendingMask, PendingChunks, DirtyState.DeletedMask, DirtyState.AddedMask);
			LockAllocationsInternal(DirtyState.DeletedMask.GetBits(), DirtyState.AddedMask.GetBits());
			DirtyState.LockAllocations(DataArrays.Num());
			for (const FBaseDataArray* Array : ImmediateArrays)
			{
				DirtyState.ClearUncommittedMarks(Array->GetRegistrationId(), IdAllocator.AllocatedIdMask);
			}
		}
		else
		{
			LockAllocationsInternal(DirtyState.DeletedMask.GetBits(), DirtyState.AddedMask.GetBits());
			DirtyState.LockAllocations(DataArrays.Num());
		}
	}

private:
	/** As IsValidIndex, unvalidated. */
	bool IsValidIndexInternal(FId Id) const
	{
		return Id.IsValid() && IdAllocator.AllocatedIdMask.IsValidIndex(Id.GetIndex()) && IdAllocator.AllocatedIdMask[Id.GetIndex()];
	}

	enum class EAllocatorRead : uint8
	{
		/** The committed ids: in deferred mode written by the render thread's LockAllocations alone. */
		Committed,
		/** The pending state too, which Allocate and Free also write from declared tasks. */
		Pending,
	};

	/**
	 * Validation builds, deferred mode: in a task, the allocation resource must be declared (ReadAllocations or Allocations).
	 * On the render thread, committed-state reads need no sync; pending-state reads must not race a declared writer.
	 */
	SCENE_DATA_FORCEINLINE void ValidateAllocatorRead([[maybe_unused]] EAllocatorRead Read) const
	{
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		if (AllocationMode == EAllocationMode::Deferred)
		{
			ValidateDeferredAllocatorRead(Read);
		}
#endif
	}

	/** Pending-state read: syncs on the render thread's root context, validates elsewhere. */
	template <typename ReadFunctionType>
	SCENE_DATA_FORCEINLINE bool ReadPendingState(ReadFunctionType&& ReadFunction) const
	{
		FBaseAccessContext& AccessContext = ResolveAccessContext();
		if (AccessContext.IsRoot() && IsInRenderingThread())
		{
			FBaseAccessContext::FReadScope Scope(AccessContext, AllocationResourceId);
			return ReadFunction();
		}
		ValidateAllocatorRead(EAllocatorRead::Pending);
		return ReadFunction();
	}

#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	FORCENOINLINE void ValidateDeferredAllocatorRead(EAllocatorRead Read) const
	{
		FBaseAccessContext& AccessContext = ResolveAccessContext();
		if (AccessContext.IsRoot())
		{
			if (!IsInRenderingThread() && !IsParallelAccess())
			{
				ensureMsgf(false, TEXT("SceneData: allocator state of %s read from a task that declares no access to it; declare FParameters::ReadAllocations."), DebugTypeName);
				return;
			}
			if (Read == EAllocatorRead::Committed)
			{
				return;
			}
		}
		FBaseAccessContext::FReadScope Scope(AccessContext, AllocationResourceId, FBaseAccessContext::ESyncMode::ValidateOnly);
	}

	/** As ValidateDeferredAllocatorRead for the committed ids, except that a task may have declared the array instead of the allocations. */
	FORCENOINLINE void ValidateDeferredArrayIdRead(int32 ArrayResourceId) const
	{
		FBaseAccessContext& AccessContext = ResolveAccessContext();
		if (!AccessContext.IsRoot())
		{
			const FTaskAccessRights& AccessRights = *AccessContext.AccessRights;
			if (!AccessRights.EnabledReaders[AllocationResourceId] && !AccessRights.EnabledWriters[AllocationResourceId])
			{
				FBaseAccessContext::FReadScope Scope(AccessContext, ArrayResourceId, FBaseAccessContext::ESyncMode::ValidateOnly);
				return;
			}
		}
		ValidateDeferredAllocatorRead(EAllocatorRead::Committed);
	}
#endif
};

/**
 * Unified task parameters for a single synchronization domain. Dependencies from data arrays, whole
 * data managers, and standalone TResources can be mixed, but they must all share one dependency
 * manager.
 */
class FParameters
{
public:
	explicit FParameters(FDependencyManager& InDependencyManager, UE::FSourceLocation InDeclarationSite = UE::FSourceLocation::Current())
		: DependencyManager(InDependencyManager)
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		, DeclarationFile(InDeclarationSite.GetFileName())
		, DeclarationLine(InDeclarationSite.GetLine())
#endif
	{
	}

	template <typename ArrayType>
	requires std::is_base_of_v<FBaseDataArray, ArrayType>
	FParameters& Read(const ArrayType& DataArray, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataArray.GetManager().GetDependencyManager());
		ReadDependencies.Emplace(DataArray.GetResourceId(), Flags);
		AddManager<typename ArrayType::FDataManager>(DataArray.DataManager);
		return *this;
	}

	template <typename ArrayType>
	requires std::is_base_of_v<FBaseDataArray, ArrayType>
	FParameters& Write(ArrayType& DataArray, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataArray.GetManager().GetDependencyManager());
		const ELockState LockState = DataArray.DataManager.DirtyState.GetLockState(DataArray.GetRegistrationId());
		checkf(LockState != ELockState::Locked, TEXT("Declaring write access to %s, whose dirty marks are locked for the rest of this update."), DataArray.GetDataTypeName());
		WriteDependencies.Emplace(DataArray.GetResourceId(), Flags);
		AddManager<typename ArrayType::FDataManager>(DataArray.DataManager);
		return *this;
	}

	template <typename ManagerType>
	FParameters& Write(TDataArray<void, EMapping::DirtyFlag, ManagerType>& DataArray, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataArray.GetManager().GetDependencyManager());
		const ELockState LockState = DataArray.DataManager.DirtyState.GetLockState(DataArray.GetRegistrationId());
		checkf(LockState != ELockState::Locked, TEXT("Declaring write access to %s, whose dirty marks are locked for the rest of this update."), DataArray.GetDataTypeName());
		// If the dirty mask is swapped we record this as a Read event to avoid waits vs other Reads (that are allowed to read the now-constant mask in parallel).
		// TODO: This causes false dependencies with Writes as they will synchronize all Reads (including this one, which is correct but also includes any independent read to the swapped mask).
		//       In the future, this may be resolved by tracking the dependencies under different resource IDs.
		// Note: RecordAsReadEvent does not change that this will wait on all previous events, just how it looks to subsequents.
		if (LockState == ELockState::Swapped)
		{
			Flags |= EAccessFlags::RecordAsReadEvent;
		}
		WriteDependencies.Emplace(DataArray.GetResourceId(), Flags);
		AddManager<ManagerType>(DataArray.DataManager);
		return *this;
	}

	/** Declares read access to EVERY data array in the manager. This makes the task an implicit dependent of all writers; prefer declaring the specific arrays the task reads. */
	template <typename ManagerType>
	requires std::is_base_of_v<FBaseDataManager, ManagerType>
	FParameters& ReadAll(ManagerType& DataManager, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataManager.GetDependencyManager());
		for (const FBaseDataArray* DataArray : DataManager.GetDataArrays())
		{
			ReadDependencies.Emplace(DataArray->GetResourceId(), Flags);
		}
		if (DataManager.GetAllocationMode() == EAllocationMode::Deferred)
		{
			ReadDependencies.Emplace(DataManager.GetAllocationResourceId(), Flags);
		}
		AddManager<ManagerType>(DataManager);
		return *this;
	}

	/**
	 * Declares write access to EVERY data array in the manager, its dirty state, and in deferred allocation mode its Allocations - a full barrier against all other access to them.
	 * Intended for manager-lifecycle work (e.g. EndUpdate); prefer declaring the specific arrays the task writes.
	 */
	template <typename ManagerType>
	requires std::is_base_of_v<FBaseDataManager, ManagerType>
	FParameters& WriteAll(ManagerType& DataManager, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataManager.GetDependencyManager());
		for (const FBaseDataArray* DataArray : DataManager.GetDataArrays())
		{
			WriteDependencies.Emplace(DataArray->GetResourceId(), Flags);
		}
		// Always a write event: nothing reads this resource, and a read-recorded reset would grow the event chain BeginPreUpdate walks.
		WriteDependencies.Emplace(DataManager.GetDirtyStateResourceId(), Flags & ~EAccessFlags::RecordAsReadEvent);
		if (DataManager.GetAllocationMode() == EAllocationMode::Deferred)
		{
			WriteDependencies.Emplace(DataManager.GetAllocationResourceId(), Flags);
		}
		AddManager<ManagerType>(DataManager);
		return *this;
	}

	/**
	 * Declares Allocate and Free on a manager in deferred allocation mode (its reservations and queued frees).
	 * They write the pending state, which every Immediate array of the manager reads, so this declares writing those arrays too.
	 */
	template <typename ManagerType>
	requires std::is_base_of_v<FBaseDataManager, ManagerType>
	FParameters& Allocations(ManagerType& DataManager, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataManager.GetDependencyManager());
		checkf(DataManager.GetAllocationMode() == EAllocationMode::Deferred, TEXT("Declaring allocations of %s, which is not in deferred allocation mode."), DataManager.GetDebugTypeName());
		WriteDependencies.Emplace(DataManager.GetAllocationResourceId(), Flags);
		for (const FBaseDataArray* Array : DataManager.ImmediateArrays)
		{
			WriteDependencies.Emplace(Array->GetResourceId(), Flags);
		}
		AddManager<ManagerType>(DataManager);
		return *this;
	}

	/**
	 * Declares reading the allocator state of a manager in deferred allocation mode: IsValidIndex, IsLiveIndex, id views and filters.
	 * Orders the task after the Allocate, Free and commit before it, and those after it.
	 * Implied by Allocations, WriteAll and ReadAll; not by access to an Immediate array, which covers only that array's own liveness checks.
	 */
	template <typename ManagerType>
	requires std::is_base_of_v<FBaseDataManager, ManagerType>
	FParameters& ReadAllocations(ManagerType& DataManager, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(DataManager.GetDependencyManager());
		checkf(DataManager.GetAllocationMode() == EAllocationMode::Deferred, TEXT("Declaring allocator reads of %s, which is not in deferred allocation mode."), DataManager.GetDebugTypeName());
		ReadDependencies.Emplace(DataManager.GetAllocationResourceId(), Flags);
		AddManager<ManagerType>(DataManager);
		return *this;
	}

	template <typename DataType>
	FParameters& Read(const TResource<DataType>& Resource, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(Resource.GetDependencyManager());
		ReadDependencies.Emplace(Resource.GetResourceId(), Flags);
		return *this;
	}

	template <typename DataType>
	FParameters& Write(TResource<DataType>& Resource, EAccessFlags Flags = EAccessFlags::Default)
	{
		CheckSameDomain(Resource.GetDependencyManager());
		WriteDependencies.Emplace(Resource.GetResourceId(), Flags);
		return *this;
	}

	FDependencyManager& DependencyManager;
	TArray<FDependencyManager::FParameter, TInlineAllocator<8>> ReadDependencies;
	TArray<FDependencyManager::FParameter, TInlineAllocator<8>> WriteDependencies;
	/** Participating data managers, slotted by manager-type index — 1:1 with FExternalAccessContextContainer::Entries. */
	TStaticArray<FBaseDataManager*, FExternalAccessContextContainer::MaxManagerTypes> ManagerSlots = {};
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
	/** Call site of the FParameters declaration, carried into the task access rights for validation messages. */
	const char* DeclarationFile = "";
	uint32 DeclarationLine = 0;
#endif

private:
	using ELockState = FBaseDataManager::FBaseDirtyState::ELockState;

	void CheckSameDomain(const FDependencyManager& InDependencyManager) const
	{
		checkf(&DependencyManager == &InDependencyManager, TEXT("FParameters spans multiple dependency managers; a task targets exactly one synchronization domain."));
	}

	template <typename ManagerType>
	void AddManager(FBaseDataManager& Manager)
	{
		const uint32 TypeIndex = ManagerType::GetManagerTypeIndex();
		checkf(ManagerSlots[TypeIndex] == nullptr || ManagerSlots[TypeIndex] == &Manager, TEXT("Two data managers of the same type cannot participate in one task."));
		ManagerSlots[TypeIndex] = &Manager;
	}
};

namespace Detail
{
	/**
	 * Asynchronous tasks are bounded by the enclosing FSyncScope, so without one the task runs inline instead: nothing
	 * can then be pending outside a scope in any build. Wanting async without a scope is a missing scope; reported once.
	 */
	inline bool ShouldRunAsync(const FDependencyManager& DependencyManager, bool bWantsAsync, const TCHAR* TaskDebugName)
	{
		// Without multithreading (-nothreading) nothing runs async, so subsystems that are only safe from one thread (e.g. IoDispatcher issue) are not called concurrently.
		if (!bWantsAsync || !FPlatformProcess::SupportsMultithreading())
		{
			return false;
		}
		const bool bInScope = DependencyManager.IsInSyncScope();
		ensureMsgf(bInScope, TEXT("SceneData: task '%s' launched outside an FSyncScope runs inline; open a scope around the render-thread work that launches it."), TaskDebugName ? TaskDebugName : TEXT("<unnamed>"));
		return bInScope;
	}

	/** */
	inline FBaseAccessContext* PrepareChildAccessContexts(FParameters& Params, bool bIsRunningAsync, TArray<UE::Tasks::FTask>& Prerequisites, FExternalAccessContextContainer& Contexts, const TCHAR* TaskDebugName, int32& OutTaskId)
	{
		FDependencyManager& Dep = Params.DependencyManager;
		OutTaskId = Dep.GetNextTaskId();

		FTaskAccessRights* AccessRights = Dep.ChildContextStorage.Create<FTaskAccessRights>(Dep.GetNumResourceIds());
#if SCENE_DATA_VALIDATE_ACCESS_CONTEXT
		AccessRights->DeclarationFile = Params.DeclarationFile;
		AccessRights->DeclarationLine = Params.DeclarationLine;
		AccessRights->TaskDebugName = TaskDebugName;
#endif
		FBaseAccessContext* BaseContext = Dep.ChildContextStorage.Create<FBaseAccessContext>(Dep, *AccessRights);
		Contexts.SetBase(BaseContext);
		Dep.ProcessDependencies(*BaseContext, Prerequisites, OutTaskId, Params.ReadDependencies, Params.WriteDependencies, bIsRunningAsync);

		for (uint32 TypeIndex = 0; TypeIndex < (uint32)FExternalAccessContextContainer::MaxManagerTypes; ++TypeIndex)
		{
			if (FBaseDataManager* Manager = Params.ManagerSlots[TypeIndex])
			{
				Contexts.Set(TypeIndex, Dep.ChildContextStorage.Create<FDataManagerAccessContext>(Dep, *AccessRights, *Manager, Manager->CurrentProcessingStage));
			}
		}

		return BaseContext;
	}

	/**
	 * Waits for the prerequisites of a task running inline on the launching thread. A prerequisite only that thread completes
	 * later (e.g. an event it triggers afterwards) never resolves, so a wait longer than r.SceneData.InlineWaitTimeout is reported.
	 */
	RENDERCORE_API void WaitForInlinePrerequisites(const TArray<UE::Tasks::FTask>& Prerequisites, const TCHAR* TaskDebugName);

	/** */
	template <typename WrapperType>
	inline auto LaunchOrRun(WrapperType&& Wrapper, bool bIsRunningAsync, TArray<UE::Tasks::FTask>&& Prerequisites, const FOptionalTaskArgs& OptArgs)
	{
		using FResult = std::invoke_result_t<WrapperType>;
		UE::Tasks::TTask<FResult> Task;
		if (!bIsRunningAsync)
		{
			WaitForInlinePrerequisites(Prerequisites, OptArgs.DebugName);
			if constexpr (std::is_void_v<FResult>)
			{
				Wrapper();
			}
			else
			{
				Task = UE::Tasks::MakeCompletedTask<FResult>(Wrapper());
			}
		}
		else
		{
			// TODO: support launching through pipe if needed.
			check(OptArgs.Pipe == nullptr);
			Task = UE::Tasks::Launch(OptArgs.DebugName ? OptArgs.DebugName : TEXT("FDependencyManager::Task"), MoveTemp(Wrapper), MoveTemp(Prerequisites), OptArgs.Priority);
		}
		return Task;
	}

	/**
	 * Creates the child access contexts a task body needs and returns the handle its wrapper must enter, so that
	 * the task sees the declared read/write rights. Prerequisites may be extended with the accesses waited on.
	 */
	inline FTaskAccessHandle PrepareTaskAccess(FParameters& Params, bool bIsRunningAsync, TArray<UE::Tasks::FTask>& Prerequisites, const TCHAR* DebugName, int32& OutTaskId)
	{
		// The container lives in the handle (and thus in the task lambda that captures it). Only the access contexts it points to are arena-owned.
		FTaskAccessHandle Handle;
		FBaseAccessContext* BaseContext = PrepareChildAccessContexts(Params, bIsRunningAsync, Prerequisites, Handle.Contexts, DebugName, OutTaskId);
		Handle.DebugId = (uint16)(BaseContext->GetContextId() & 0xFFFFu);
		return Handle;
	}

	template <typename TaskLambdaType>
	inline auto AddProcessingTaskImpl(FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda, FParameters& Params)
	{
		using FResult = std::invoke_result_t<TaskLambdaType>;

		TArray<UE::Tasks::FTask> Prerequisites = MoveTemp(OptArgs.Prerequisites);
		const bool bIsRunningAsync = ShouldRunAsync(Params.DependencyManager, (ShouldUseParallelRendererTasks() || FDependencyManager::bForceParallelTasks) && OptArgs.bCondition, OptArgs.DebugName);
		int32 TaskId = INDEX_NONE;
		const FTaskAccessHandle AccessHandle = PrepareTaskAccess(Params, bIsRunningAsync, Prerequisites, OptArgs.DebugName, TaskId);

		// Unlike the RDG setup tasks, this one is launched directly and so has to tag itself.
		auto Wrapper = [InnerLambda = MoveTemp(TaskLambda), AccessHandle]() mutable -> FResult
		{
			FTaskTagScope TaskTagScope(ETaskTag::EParallelRenderingThread);
			FTaskAccessScope AccessScope(AccessHandle);
			return InnerLambda();
		};

		auto Task = LaunchOrRun(MoveTemp(Wrapper), bIsRunningAsync, MoveTemp(Prerequisites), OptArgs);
		Params.DependencyManager.OnTaskLaunched(TaskId, Task);
		return Task;
	}

	template <typename TaskLambdaType>
	inline UE::Tasks::FTask AddSetupTaskImpl(FRDGBuilder& GraphBuilder, FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda, FParameters& Params)
	{
		TArray<UE::Tasks::FTask> Prerequisites = MoveTemp(OptArgs.Prerequisites);
		const bool bIsRunningAsync = ShouldRunAsync(Params.DependencyManager, OptArgs.bCondition, OptArgs.DebugName);
		int32 TaskId = INDEX_NONE;
		const FTaskAccessHandle AccessHandle = PrepareTaskAccess(Params, bIsRunningAsync, Prerequisites, OptArgs.DebugName, TaskId);

		auto Wrapper = [InnerLambda = MoveTemp(TaskLambda), AccessHandle]() mutable
		{
			FTaskAccessScope AccessScope(AccessHandle);
			InnerLambda();
		};

		UE::Tasks::FTask Task = GraphBuilder.AddSetupTask(MoveTemp(Wrapper), OptArgs.Pipe, MoveTemp(Prerequisites), OptArgs.Priority, bIsRunningAsync);
		Params.DependencyManager.OnTaskLaunched(TaskId, Task);
		return Task;
	}

	template <typename TaskLambdaType>
	inline UE::Tasks::FTask AddCommandListSetupTaskImpl(FRDGBuilder& GraphBuilder, FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda, FParameters& Params)
	{
		TArray<UE::Tasks::FTask> Prerequisites = MoveTemp(OptArgs.Prerequisites);
		const bool bIsRunningAsync = ShouldRunAsync(Params.DependencyManager, OptArgs.bCondition, OptArgs.DebugName);
		int32 TaskId = INDEX_NONE;
		const FTaskAccessHandle AccessHandle = PrepareTaskAccess(Params, bIsRunningAsync, Prerequisites, OptArgs.DebugName, TaskId);

		// RDG hands the body an FRHICommandList&, which also binds a body declared to take the base type.
		auto Wrapper = [InnerLambda = MoveTemp(TaskLambda), AccessHandle](FRHICommandList& RHICmdList) mutable
		{
			FTaskAccessScope AccessScope(AccessHandle);
			InnerLambda(RHICmdList);
		};

		UE::Tasks::FTask Task = GraphBuilder.AddCommandListSetupTask(MoveTemp(Wrapper), OptArgs.Pipe, MoveTemp(Prerequisites), OptArgs.Priority, bIsRunningAsync);
		Params.DependencyManager.OnTaskLaunched(TaskId, Task);
		return Task;
	}
}

/**
 * Declares the data accesses of task(s) launched outside the SceneData task wrappers (e.g. an externally-owned
 * task graph). Extends Prerequisites with the pending accesses the tasks must be ordered after; the caller must
 * launch the task(s) gated on them. The returned handle grants the declared rights to any task body that enters
 * it via FTaskAccessScope (and can be propagated to nested tasks with CaptureTaskAccess).
 * AccessCompleteEvent marks the end of all access under the handle: later writers (and the enclosing FSyncScope)
 * wait on it, so it must complete only after every task using the handle has finished. 
 * Must be called inside a Sync Scope.
 */
inline FTaskAccessHandle DeclareExternalTaskAccess(FParameters& Params, bool bIsRunningAsync, TArray<UE::Tasks::FTask>& Prerequisites, const UE::Tasks::FTask& AccessCompleteEvent, const TCHAR* DebugName)
{
	// The caller launches the task, so it cannot be forced inline like the wrappers' tasks; it must be inside a scope.
	checkf(Params.DependencyManager.IsInSyncScope(), TEXT("SceneData: DeclareExternalTaskAccess('%s') outside an FSyncScope; the externally launched tasks would not be waited."), DebugName ? DebugName : TEXT("<unnamed>"));
	int32 TaskId = INDEX_NONE;
	FTaskAccessHandle AccessHandle = Detail::PrepareTaskAccess(Params, bIsRunningAsync, Prerequisites, DebugName, TaskId);
	Params.DependencyManager.OnTaskLaunched(TaskId, AccessCompleteEvent);
	return AccessHandle;
}

/**
 * Launches the body as a tracked task ordered by the declared accesses.
 * Async tasks must be launched inside a FSyncScope.
 */
template <typename TaskLambdaType>
inline auto AddProcessingTask(FParameters& Params, FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda)
{
	return Detail::AddProcessingTaskImpl(MoveTemp(OptArgs), MoveTemp(TaskLambda), Params);
}

template <typename TaskLambdaType>
inline auto AddProcessingTask(FParameters& Params, TaskLambdaType&& TaskLambda)
{
	return AddProcessingTask(Params, FOptionalTaskArgs{}, MoveTemp(TaskLambda));
}

template <typename TaskLambdaType>
inline UE::Tasks::FTask AddSetupTask(FRDGBuilder& GraphBuilder, FParameters& Params, FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda)
{
	return Detail::AddSetupTaskImpl(GraphBuilder, MoveTemp(OptArgs), MoveTemp(TaskLambda), Params);
}

template <typename TaskLambdaType>
inline UE::Tasks::FTask AddSetupTask(FRDGBuilder& GraphBuilder, FParameters& Params, TaskLambdaType&& TaskLambda)
{
	return AddSetupTask(GraphBuilder, Params, FOptionalTaskArgs{}, MoveTemp(TaskLambda));
}

/** As AddSetupTask, for a body that needs a command list; it is passed an FRHICommandList&. */
template <typename TaskLambdaType>
inline UE::Tasks::FTask AddCommandListSetupTask(FRDGBuilder& GraphBuilder, FParameters& Params, FOptionalTaskArgs&& OptArgs, TaskLambdaType&& TaskLambda)
{
	return Detail::AddCommandListSetupTaskImpl(GraphBuilder, MoveTemp(OptArgs), MoveTemp(TaskLambda), Params);
}

template <typename TaskLambdaType>
inline UE::Tasks::FTask AddCommandListSetupTask(FRDGBuilder& GraphBuilder, FParameters& Params, TaskLambdaType&& TaskLambda)
{
	return AddCommandListSetupTask(GraphBuilder, Params, FOptionalTaskArgs{}, MoveTemp(TaskLambda));
}

/** 
 * Synchronizes the render thread with every pending task touching the declared resources.
 * Safe to use in contexts that may be called outside sync scopes.
 */
inline void Wait(FParameters& Params)
{
	Detail::AddProcessingTaskImpl({ .bCondition = false }, [](){}, Params);
}

inline void Wait(FParameters&& Params)
{
	Wait(Params);
}

/**
 * Runs Body(FIdType) for each set bit of one id-allocator chunk word - e.g. a mask handed to a
 * ParallelFor::ForEachChunk body (SceneData/ParallelFor.h) or a TFilteredIdView::GetChunkWord result.
 */
template <typename FIdType, typename FunctionType>
SCENE_DATA_FORCEINLINE void ForEachIdInChunk(int32 ChunkIndex, uint64 ChunkMask, FunctionType&& Body)
{
	const int32 FirstIdInChunk = ChunkIndex * FIdAllocator::ChunkSize;
	while (ChunkMask != 0ULL)
	{
		const int32 BitIndex = (int32)FMath::CountTrailingZeros64(ChunkMask);
		ChunkMask &= ChunkMask - 1ULL;
		Body(FIdType{ FirstIdInChunk + BitIndex });
	}
}

template <typename InDataTraitsType>
inline FParameters TDataManager<InDataTraitsType>::MakeParameters(UE::FSourceLocation DeclarationSite)
{
	return FParameters(GetDependencyManager(), MoveTemp(DeclarationSite));
}

template <typename InDataTraitsType>
inline void TDataManager<InDataTraitsType>::EndUpdate()
{
	check(CurrentProcessingStage == EProcessingStage::Update);

	// Add a write dep for all arrays, this protects the CoW data: we don't need a full write barrier we just need a barrier vs the preceeding tasks that are possibly using it, but we don't need subsequent tasks to see this as a write (because they are not allowed to use CoW data, it is disabled in EProcessingStage::None)
	// The dirty state reset is a full write on DirtyStateResourceId (see WriteAll), which BeginPreUpdate waits for.
	auto Params = MakeParameters().WriteAll(*this, EAccessFlags::RecordAsReadEvent | EAccessFlags::Dependency);
	AddProcessingTask(Params, [this]()
	{
		FBaseAccessContext& AccessContext = ResolveAccessContext();
		for (FBaseDataArray* Array : DataArrays)
		{
			FBaseAccessContext::FWriteScope Scope(AccessContext, Array->GetResourceId());
			Array->CommitCoWWrites();
		}
		FBaseAccessContext::FWriteScope Scope(AccessContext, DirtyStateResourceId);
		DirtyState.Reset();
	});
	SetProcessingStage(EProcessingStage::None);
}

template <typename InDataTraitsType>
inline void TDataManager<InDataTraitsType>::BeginReadOnlyUntracked()
{
	// Deferred Allocate and Free may run at any time and write the pending state that untracked Immediate-array reads use.
	checkf(AllocationMode != EAllocationMode::Deferred, TEXT("%s: a deferred-allocation manager cannot enter ReadOnlyUntracked."), DebugTypeName);
	// Add a write dep for all arrays to enforce a barrier.
	auto Params = MakeParameters().WriteAll(*this);
	AddProcessingTask(Params, [this]()
	{
	});
	SetProcessingStage(EProcessingStage::ReadOnlyUntracked);
}

};
