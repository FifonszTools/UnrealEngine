// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite.

#pragma once

#include "Algo/Reverse.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "HAL/Thread.h"
#include "Mass/CommandBuffer.h"
#include "Mass/CommandBufferPool.h"
#include "Mass/Commands.h"
#include "Mass/EntityManager.h"
#include "Mass/TestableEnsures.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"
#include "Templates/UniquePtr.h"
#include "Tests/WarnFilterScope.h"

#include <atomic>

// the number of buffers a pool holds, its contention misses and the lock scope that forces a miss are declared only with WITH_MASSENTITY_DEBUG
#if WITH_MASSENTITY_DEBUG

//-----------------------------------------------------------------------------
// Model-based test of the command buffer pools: of UE::Mass::FCommandBufferPool, driven through FScopedCommandBuffer handles,
// and of UE::Mass::FAccumulatingCommandBufferPool, driven through Acquire, AddToPendingMerge and DrainTo.
// FCommandBufferPoolModel states, in plain containers of buffer and command numbers, which buffers each pool holds and in what order,
// the recycling cap, the buffers handed over and not yet drained, and the commands every buffer and drain target holds.
// FCommandBufferPoolDriver applies a seeded random sequence of operations to one pool of each kind, to two drain targets
// and to the models, on one thread, and reports the first operation after which the pools disagree with the model on
// - the buffer an acquisition hands out: a new object, or the pooled object the model names, told by its address,
//   and that it comes empty
// - the number of buffers each pool holds, and the contention misses of the pool the handles use
// - which of the buffers handed back by the operation still exist
// - the number of acquired buffers a drain reports as not handed over, read from the warning its testable ensure logs
// - the order in which a flush of a drain target runs the commands, and whether each target has commands pending
// The driver keeps a second model that always follows the reference rules and decides by that one alone what to do next,
// so every variant generates the sequence Reference does.
// A run of Reference also keeps one model per known-bad variant and counts the operations after which that model
// expects something else than the reference model does, which is what the coverage of a variant is.
// Such a model is given the state of the reference model again after each of them.
//
// The rules the model states, for both pools:
// - an acquisition takes the buffer handed back last, and a new one when the pool holds none
// - a buffer handed back is kept while the pool holds fewer buffers than its cap and destroyed otherwise
// for the pool the handles use:
// - its cap is 64 buffers
// - an acquisition made while the pool lock is held elsewhere takes a new buffer, leaves the pool as it is and counts as a contention miss
// and for the accumulating pool:
// - a buffer handed over is not in the pool, and so not acquired again, before a drain
// - a drain moves the commands of the buffers handed over since the last drain into the target, in ascending order of their sort keys,
//   buffers of one key in the order of their hand-over; a hand-over without a key has the key MAX_int32, like one that names it
// - the drain then hands the buffers back in that same order, after raising the cap to the number of buffers the pool holds plus
//   the number handed back, but not above 1024
// - a drain of no buffer changes nothing
// - a buffer counts as acquired from its acquisition to its hand-over, whether or not something else still refers to it then,
//   and a drain reports the number of buffers that count as acquired when it is not zero
// The commands are all of one type with the operation None, so a flush of a target runs the ones pushed to the target itself first,
// then the ones moved into it, in the order they were moved.
//
// The lock is held by a second thread that does nothing else, and the acquisitions wait until it says it holds the lock,
// so no result depends on timing. A run in a process without multithreading reports that as a mismatch.
// The thread gives the lock up after LockHolderTimeoutSeconds, and an acquisition made after that is reported as a mismatch,
// so that an acquisition that waits for the lock fails the test instead of hanging it.
//
// Not covered:
// - that the cap of the accumulating pool starts at 64 and never shrinks: every drain raises it to fit its buffers
//   up to the ceiling, and nothing else hands a buffer back to that pool, so only the ceiling is observable
// - the cap of a pool the handles use after anything raised it: only a drain raises a cap
// - the number of live handles of a pool, which nothing but the ensure of the pool's destructor reads
// - contention on the accumulating pool, whose lock is not reachable
// - buffers handed back with commands, null, or while still referenced elsewhere, a buffer handed over twice, a pool destroyed with
//   handles alive or with buffers acquired or not drained, drains that overlap: caller errors by the pools' documentation
// - acquisition, hand-over, drain and release from several threads, AutoRTFM transactions
// - the thread a recycled buffer is bound to when it is acquired on another thread than the one that used it last
// - the order of commands of different types and operations within one buffer, see MassCommandFlushModel.inl
// - the processing queue's sort keys and which thread hands over first, see MassProcessingQueueModel.inl
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::CommandBufferPoolModel
{

static_assert(!NO_LOGGING, "The number of acquired buffers a drain reports is only observable through the log.");

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 600;
constexpr int32 NumTargets = 2;
constexpr int32 InitialCap = 64;
constexpr int32 CapCeiling = 1024;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range runs an episode that exceeds
 * the cap of the accumulating pool.
 * One step of a run, rolled in [FirstCeilingEpisodeStep, LastCeilingEpisodeStep], does not roll: it runs the episode that exceeds the cap ceiling.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndOpenHandles = 15;
constexpr int32 StepRollEndOpenHandlesContended = 19;
constexpr int32 StepRollEndCloseHandles = 32;
constexpr int32 StepRollEndPushToBuffer = 44;
constexpr int32 StepRollEndAcquire = 58;
constexpr int32 StepRollEndHandOver = 70;
constexpr int32 StepRollEndDrain = 82;
constexpr int32 StepRollEndPushToTarget = 86;
constexpr int32 StepRollEndFlushTarget = 97;
constexpr int32 FirstCeilingEpisodeStep = NumStepsPerSeed * 6 / 10;
constexpr int32 LastCeilingEpisodeStep = NumStepsPerSeed * 8 / 10;

/**
 * A step that opens handles, acquires buffers, closes handles or hands buffers over rolls how many: out of 100,
 * this many rolls give a number in [MinLargeBurstSize, MaxLargeBurstSize], the others one in [1, MaxSmallBurstSize].
 */
constexpr int32 LargeBurstOdds = 35;
constexpr int32 MaxSmallBurstSize = 3;
constexpr int32 MinLargeBurstSize = 8;
constexpr int32 MaxLargeBurstSize = 40;
/** A step that opens handles while the pool lock is held opens up to this many. */
constexpr int32 MaxContendedBurstSize = 3;
/**
 * How long the thread that holds the pool lock waits to take the lock, and then to be told to give it up.
 * The acquisitions of a step take far less, unless one of them waits for the lock.
 */
constexpr double LockHolderTimeoutSeconds = 5.0;
/** Out of 100 steps that close handles, this many close every open handle instead of rolling how many. */
constexpr int32 CloseAllHandlesOdds = 15;
/** Out of 100 steps that hand buffers over, this many hand over every acquired buffer instead of rolling how many. */
constexpr int32 HandOverAllOdds = 30;
/** Out of 100 steps that drain, this many hand over every acquired buffer first, so that the drain has nothing to report. */
constexpr int32 HandOverAllBeforeDrainOdds = 60;
/** Out of 100 buffers handed out, this many are pushed a command right away. Rolled for every handle opened and every buffer acquired. */
constexpr int32 PushOnAcquireOdds = 40;
/** A step that pushes commands pushes up to this many, to one buffer. */
constexpr int32 MaxCommandsPerPushStep = 3;
/** Out of 100 hand-overs, this many name no sort key. Rolled for every hand-over. */
constexpr int32 DefaultSortKeyOdds = 30;
/** The sort keys the other hand-overs choose from: few, so that buffers share keys, the extremes included. */
constexpr int32 SortKeys[] = { MIN_int32, -1, 0, 1, 2, MAX_int32 };
/**
 * Out of 100 hand-overs, this many are made while a second reference to the buffer exists, which is dropped before the next drain.
 * Rolled for every hand-over.
 */
constexpr int32 AliasedHandOverOdds = 25;
/**
 * An episode acquires buffers until the cap of the accumulating pool, or its ceiling, is exceeded by a number rolled in [1, MaxCapExcess],
 * hands over all but a number rolled in the same range, drains, hands over the rest and drains again.
 * The episode that exceeds the ceiling rolls an excess of at least 2 and holds back fewer buffers than that,
 * so that its first drain is given more buffers than the ceiling and its second finds the pool full.
 */
constexpr int32 MaxCapExcess = 24;

enum class EOpKind : uint8
{
	/** Constructs a FScopedCommandBuffer on the handle pool. */
	OpenHandle,
	/** Moves the commands of a handle's buffer into a target and destroys the handle. */
	CloseHandle,
	/** Pushes a command to the buffer of a handle or to an acquired buffer. */
	PushToBuffer,
	/** FAccumulatingCommandBufferPool::Acquire. */
	Acquire,
	/** FAccumulatingCommandBufferPool::AddToPendingMerge. */
	HandOver,
	/** FAccumulatingCommandBufferPool::DrainTo a target. */
	Drain,
	/** Pushes a command to a target. */
	PushToTarget,
	/** Hands a target to FMassEntityManager::FlushCommands. */
	FlushTarget,
};

/** One operation on the pools, in the terms the model and the driver share. */
struct FOp
{
	EOpKind Kind = EOpKind::OpenHandle;
	/** CloseHandle, PushToBuffer, HandOver: the buffer, by the number the reference model gave it when it was first handed out. */
	int32 BufferId = INDEX_NONE;
	/** CloseHandle, Drain, PushToTarget, FlushTarget. */
	int32 TargetIndex = INDEX_NONE;
	/** PushToBuffer, PushToTarget. */
	int32 CommandId = INDEX_NONE;
	/** HandOver. */
	int32 SortKey = MAX_int32;
	/** HandOver: whether the call names no sort key. */
	bool bDefaultSortKey = false;
	/** OpenHandle: whether the pool lock is held elsewhere. */
	bool bContended = false;
};

/** What the driver compares after an operation. */
struct FObservation
{
	/** OpenHandle, Acquire: the buffer handed out. A new buffer gets the next number. */
	int32 AcquiredBufferId = INDEX_NONE;
	bool bAcquiredRecycled = false;
	/** CloseHandle, Drain: the buffers handed back that the pool did not keep, sorted. */
	TArray<int32> DestroyedBufferIds;
	/** Drain: the number of acquired buffers reported as not handed over, 0 when the drain reports nothing. */
	int32 NumOutstandingReported = 0;
	/** FlushTarget: the commands in the order they run. */
	TArray<int32> RunCommandIds;
	int32 NumPooledByHandlePool = 0;
	int32 NumPooledByAccumulatingPool = 0;
	int32 NumContentionMisses = 0;
	bool bTargetHasPendingCommands[NumTargets] = {};

	bool operator==(const FObservation&) const = default;
};

/** The start of the mismatch each kind of comparison reports. */
constexpr const TCHAR* AcquiredBufferMismatch = TEXT("acquired buffer:");
constexpr const TCHAR* HandedBackBufferMismatch = TEXT("handed-back buffer:");
constexpr const TCHAR* BufferStateMismatch = TEXT("buffer state:");
constexpr const TCHAR* PooledBuffersMismatch = TEXT("pooled buffers:");
constexpr const TCHAR* ContentionMissesMismatch = TEXT("contention misses:");
constexpr const TCHAR* DrainReportMismatch = TEXT("drain report:");
constexpr const TCHAR* RunOrderMismatch = TEXT("run order:");
constexpr const TCHAR* PendingCommandsMismatch = TEXT("pending commands:");
constexpr const TCHAR* LockHolderMismatch = TEXT("lock holder:");

/** The start of the warning a drain logs for acquired buffers that were not handed over, which the number of those buffers follows. */
constexpr const TCHAR* OutstandingReportStart = TEXT("Draining an accumulating command buffer pool while ");

enum class ECommandBufferPoolModelVariant : uint8
{
	Reference,
	/** Known-bad: the handle pool keeps one buffer more than its cap. */
	HandlePoolKeepsOneMore,
	/** Known-bad: the handle pool keeps one buffer less than its cap. */
	HandlePoolKeepsOneLess,
	/** Known-bad: an acquisition takes the buffer that has been in the pool longest. */
	OldestBufferAcquiredFirst,
	/** Known-bad: an acquisition made while the pool lock is held elsewhere takes a pooled buffer. */
	ContendedAcquisitionRecycles,
	/** Known-bad: an acquisition made while the pool lock is held elsewhere is not counted as a contention miss. */
	ContentionMissNotCounted,
	/** Known-bad: a drain moves the commands of the buffers in the order of their hand-over. */
	MergedInHandOverOrder,
	/** Known-bad: a drain moves the commands of buffers of one key in the reverse order of their hand-over. */
	MergedTiesReversed,
	/** Known-bad: a drain moves the commands of the buffers handed over without a key first. */
	MergedDefaultKeyFirst,
	/** Known-bad: a drain moves the commands of the buffers handed over without a key after those handed over with the key MAX_int32. */
	MergedDefaultKeyAfterLargestKey,
	/** Known-bad: a drain hands the buffers back in the order of their hand-over. */
	RecycledInHandOverOrder,
	/** Known-bad: a drain does not raise the cap. */
	CapNotRaised,
	/** Known-bad: a drain raises the cap to the number of buffers it hands back, whatever the pool holds. */
	CapRaisedToBatchAlone,
	/** Known-bad: the cap ceiling is one buffer higher. */
	CeilingOneMore,
	/** Known-bad: the cap ceiling is one buffer lower. */
	CeilingOneLess,
	/** Known-bad: a buffer is in the pool from its hand-over on. */
	RecycledAtHandOver,
	/** Known-bad: a buffer counts as acquired until the drain that follows its hand-over. */
	AcquiredUntilDrained,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(ECommandBufferPoolModelVariant::MAX);

struct FKnownBadVariant
{
	ECommandBufferPoolModelVariant Variant;
	const TCHAR* Description;
	/** The start of the mismatch reported by the kind of comparison that has to report the variant. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ECommandBufferPoolModelVariant::HandlePoolKeepsOneMore, TEXT("keeping one buffer more in the handle pool"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::HandlePoolKeepsOneLess, TEXT("keeping one buffer less in the handle pool"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::OldestBufferAcquiredFirst, TEXT("handing out the oldest pooled buffer first"), AcquiredBufferMismatch },
	{ ECommandBufferPoolModelVariant::ContendedAcquisitionRecycles, TEXT("handing out a pooled buffer while the pool lock is held elsewhere")
		, AcquiredBufferMismatch },
	{ ECommandBufferPoolModelVariant::ContentionMissNotCounted, TEXT("not counting a contention miss"), ContentionMissesMismatch },
	{ ECommandBufferPoolModelVariant::MergedInHandOverOrder, TEXT("merging in hand-over order"), RunOrderMismatch },
	{ ECommandBufferPoolModelVariant::MergedTiesReversed, TEXT("merging buffers of one key in reverse hand-over order"), RunOrderMismatch },
	{ ECommandBufferPoolModelVariant::MergedDefaultKeyFirst, TEXT("merging the buffers handed over without a key first"), RunOrderMismatch },
	{ ECommandBufferPoolModelVariant::MergedDefaultKeyAfterLargestKey
		, TEXT("merging the buffers handed over without a key after those of the key MAX_int32"), RunOrderMismatch },
	{ ECommandBufferPoolModelVariant::RecycledInHandOverOrder, TEXT("handing drained buffers back in hand-over order"), AcquiredBufferMismatch },
	{ ECommandBufferPoolModelVariant::CapNotRaised, TEXT("not raising the cap"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::CapRaisedToBatchAlone, TEXT("raising the cap to the drained buffers alone"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::CeilingOneMore, TEXT("with a cap ceiling one buffer higher"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::CeilingOneLess, TEXT("with a cap ceiling one buffer lower"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::RecycledAtHandOver, TEXT("putting a buffer in the pool at its hand-over"), PooledBuffersMismatch },
	{ ECommandBufferPoolModelVariant::AcquiredUntilDrained, TEXT("counting a buffer as acquired until it is drained"), DrainReportMismatch },
};
constexpr bool AreKnownBadVariantsInEnumOrder()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(KnownBadVariants); ++Index)
	{
		if (static_cast<int32>(KnownBadVariants[Index].Variant) != Index + 1)
		{
			return false;
		}
	}
	return true;
}
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == NumVariants - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FCommandBufferPoolModel
{
	/** A buffer handed over and not yet drained. */
	struct FPendingMergeEntry
	{
		int32 BufferId = INDEX_NONE;
		int32 SortKey = MAX_int32;
		bool bDefaultSortKey = false;
	};

	struct FTarget
	{
		/** Commands pushed to the target itself since its last flush, in push order. */
		TArray<int32> OwnCommandIds;
		/** Commands moved into the target since its last flush, in the order they were moved. */
		TArray<int32> AppendedCommandIds;
	};

	/** Everything a model knows, without the variant, so that a model can be given the state of another. */
	struct FState
	{
		/** The buffers the handle pool holds, the one handed back last at the end. */
		TArray<int32> HandlePool;
		int32 NumContentionMisses = 0;
		/** The buffers the accumulating pool holds, the one handed back last at the end. */
		TArray<int32> RecyclingPool;
		int32 RecyclingCap = InitialCap;
		/** In hand-over order. */
		TArray<FPendingMergeEntry> PendingMerge;
		/** Buffers that count as acquired from the accumulating pool. */
		int32 NumOutstanding = 0;
		/** The commands of every buffer that is handed out or handed over and holds any, in push order. */
		TMap<int32, TArray<int32>> BufferCommandIds;
		FTarget Targets[NumTargets];
		int32 NextBufferId = 0;
	};

	FState State;
	const ECommandBufferPoolModelVariant Variant = ECommandBufferPoolModelVariant::Reference;

	explicit FCommandBufferPoolModel(const ECommandBufferPoolModelVariant InVariant)
		: Variant(InVariant)
	{
	}

	FObservation Apply(const FOp& Op)
	{
		FObservation Observation;
		switch (Op.Kind)
		{
		case EOpKind::OpenHandle:
			OpenHandle(Op.bContended, Observation);
			break;
		case EOpKind::CloseHandle:
			MoveCommands(Op.TargetIndex, Op.BufferId);
			HandBack(State.HandlePool, GetHandlePoolCap(), Op.BufferId, Observation);
			break;
		case EOpKind::PushToBuffer:
			State.BufferCommandIds.FindOrAdd(Op.BufferId).Add(Op.CommandId);
			break;
		case EOpKind::Acquire:
			TakeFromPool(State.RecyclingPool, Observation);
			++State.NumOutstanding;
			break;
		case EOpKind::HandOver:
			HandOver(Op);
			break;
		case EOpKind::Drain:
			Drain(Op.TargetIndex, Observation);
			break;
		case EOpKind::PushToTarget:
			State.Targets[Op.TargetIndex].OwnCommandIds.Add(Op.CommandId);
			break;
		case EOpKind::FlushTarget:
		{
			FTarget& Target = State.Targets[Op.TargetIndex];
			Observation.RunCommandIds = MoveTemp(Target.OwnCommandIds);
			Observation.RunCommandIds.Append(Target.AppendedCommandIds);
			Target = FTarget();
			break;
		}
		default:
			checkNoEntry();
			break;
		}

		Observation.NumPooledByHandlePool = State.HandlePool.Num();
		Observation.NumPooledByAccumulatingPool = State.RecyclingPool.Num();
		Observation.NumContentionMisses = State.NumContentionMisses;
		for (int32 TargetIndex = 0; TargetIndex < NumTargets; ++TargetIndex)
		{
			const FTarget& Target = State.Targets[TargetIndex];
			Observation.bTargetHasPendingCommands[TargetIndex] = Target.OwnCommandIds.Num() + Target.AppendedCommandIds.Num() > 0;
		}
		return Observation;
	}

private:
	int32 GetHandlePoolCap() const
	{
		switch (Variant)
		{
		case ECommandBufferPoolModelVariant::HandlePoolKeepsOneMore: return InitialCap + 1;
		case ECommandBufferPoolModelVariant::HandlePoolKeepsOneLess: return InitialCap - 1;
		default: return InitialCap;
		}
	}

	int32 GetCapCeiling() const
	{
		switch (Variant)
		{
		case ECommandBufferPoolModelVariant::CeilingOneMore: return CapCeiling + 1;
		case ECommandBufferPoolModelVariant::CeilingOneLess: return CapCeiling - 1;
		default: return CapCeiling;
		}
	}

	void TakeFromPool(TArray<int32>& Pool, FObservation& Observation)
	{
		if (Pool.IsEmpty())
		{
			Observation.AcquiredBufferId = State.NextBufferId++;
			return;
		}
		Observation.bAcquiredRecycled = true;
		if (Variant == ECommandBufferPoolModelVariant::OldestBufferAcquiredFirst)
		{
			Observation.AcquiredBufferId = Pool[0];
			Pool.RemoveAt(0);
		}
		else
		{
			Observation.AcquiredBufferId = Pool.Pop(EAllowShrinking::No);
		}
	}

	void OpenHandle(const bool bContended, FObservation& Observation)
	{
		if (bContended)
		{
			State.NumContentionMisses += Variant == ECommandBufferPoolModelVariant::ContentionMissNotCounted ? 0 : 1;
			if (Variant != ECommandBufferPoolModelVariant::ContendedAcquisitionRecycles)
			{
				Observation.AcquiredBufferId = State.NextBufferId++;
				return;
			}
		}
		TakeFromPool(State.HandlePool, Observation);
	}

	static void HandBack(TArray<int32>& Pool, const int32 Cap, const int32 BufferId, FObservation& Observation)
	{
		if (Pool.Num() < Cap)
		{
			Pool.Add(BufferId);
		}
		else
		{
			Observation.DestroyedBufferIds.Add(BufferId);
		}
	}

	void HandOver(const FOp& Op)
	{
		State.PendingMerge.Add({ Op.BufferId, Op.SortKey, Op.bDefaultSortKey });
		State.NumOutstanding -= Variant == ECommandBufferPoolModelVariant::AcquiredUntilDrained ? 0 : 1;
		if (Variant == ECommandBufferPoolModelVariant::RecycledAtHandOver)
		{
			State.RecyclingPool.Add(Op.BufferId);
		}
	}

	void Drain(const int32 TargetIndex, FObservation& Observation)
	{
		Observation.NumOutstandingReported = State.NumOutstanding;

		const TArray<FPendingMergeEntry> HandedOver = MoveTemp(State.PendingMerge);
		State.PendingMerge.Reset();
		State.NumOutstanding -= Variant == ECommandBufferPoolModelVariant::AcquiredUntilDrained ? HandedOver.Num() : 0;

		for (const FPendingMergeEntry& Entry : GetMergeOrder(HandedOver))
		{
			MoveCommands(TargetIndex, Entry.BufferId);
		}

		const int32 NumHandedBack = HandedOver.Num();
		if (NumHandedBack > 0 && Variant != ECommandBufferPoolModelVariant::CapNotRaised)
		{
			const int32 NumToFit = NumHandedBack
				+ (Variant == ECommandBufferPoolModelVariant::CapRaisedToBatchAlone ? 0 : State.RecyclingPool.Num());
			State.RecyclingCap = FMath::Max(State.RecyclingCap, FMath::Min(NumToFit, GetCapCeiling()));
		}
		if (Variant != ECommandBufferPoolModelVariant::RecycledAtHandOver)
		{
			const bool bInHandOverOrder = Variant == ECommandBufferPoolModelVariant::RecycledInHandOverOrder;
			for (const FPendingMergeEntry& Entry : bInHandOverOrder ? HandedOver : GetSortedByKey(HandedOver))
			{
				HandBack(State.RecyclingPool, State.RecyclingCap, Entry.BufferId, Observation);
			}
		}
		Observation.DestroyedBufferIds.Sort();
	}

	/** @return Entries in ascending order of their keys, entries of one key in the order given. */
	static TArray<FPendingMergeEntry> GetSortedByKey(TArray<FPendingMergeEntry> Entries)
	{
		Entries.StableSort([](const FPendingMergeEntry& A, const FPendingMergeEntry& B)
			{
				return A.SortKey < B.SortKey;
			});
		return Entries;
	}

	/** @return The buffers handed over, in the order a drain moves their commands into the target. */
	TArray<FPendingMergeEntry> GetMergeOrder(TArray<FPendingMergeEntry> HandedOver) const
	{
		switch (Variant)
		{
		case ECommandBufferPoolModelVariant::MergedInHandOverOrder:
			return HandedOver;
		case ECommandBufferPoolModelVariant::MergedTiesReversed:
			Algo::Reverse(HandedOver);
			return GetSortedByKey(MoveTemp(HandedOver));
		case ECommandBufferPoolModelVariant::MergedDefaultKeyFirst:
			HandedOver.StableSort([](const FPendingMergeEntry& A, const FPendingMergeEntry& B)
				{
					return A.bDefaultSortKey != B.bDefaultSortKey ? A.bDefaultSortKey : A.SortKey < B.SortKey;
				});
			return HandedOver;
		case ECommandBufferPoolModelVariant::MergedDefaultKeyAfterLargestKey:
			HandedOver.StableSort([](const FPendingMergeEntry& A, const FPendingMergeEntry& B)
				{
					return A.SortKey < B.SortKey || (A.SortKey == B.SortKey && !A.bDefaultSortKey && B.bDefaultSortKey);
				});
			return HandedOver;
		default:
			return GetSortedByKey(MoveTemp(HandedOver));
		}
	}

	void MoveCommands(const int32 TargetIndex, const int32 BufferId)
	{
		TArray<int32> CommandIds;
		if (State.BufferCommandIds.RemoveAndCopyValue(BufferId, CommandIds))
		{
			State.Targets[TargetIndex].AppendedCommandIds.Append(CommandIds);
		}
	}
};

/** What the operations of a run reached, each counted once the pools agreed with the model on the operation. */
struct FCoverage
{
	/** Per variant, operations after which a model of the variant expects something else than the reference model. A run of Reference counts them. */
	int32 NumOpsToldApart[NumVariants] = {};
	/** Commands run by a flush that were pushed to a buffer the pool had handed out before. */
	int32 NumCommandsRunFromRecycledBuffers = 0;
	/** Drains with no buffer handed over. */
	int32 NumDrainsOfNothing = 0;
	/** Drains that reported acquired buffers. */
	int32 NumDrainsReportingOutstanding = 0;
	/** Drains of more buffers than the cap ceiling. */
	int32 NumDrainsOfMoreThanCeiling = 0;
	/** Drains of buffers into a pool that held as many buffers as the cap ceiling. */
	int32 NumDrainsIntoFullPool = 0;
	/** Drains of which the pool kept some buffers and destroyed others. */
	int32 NumDrainsKeptInPart = 0;
	/** Buffers a drain kept in the pool that were handed over while a second reference to them existed. */
	int32 NumAliasedHandOversRecycled = 0;
};

struct FCommandBufferPoolRunResult
{
	/** Empty when the pools agreed with the model on every operation. */
	FString Mismatch;
	/** That of the steps, without what the run does after the last of them. */
	FCoverage Coverage;
};

/** Something the operation sequence of a seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	const TCHAR* Description;
	bool (*IsReached)(const FCommandBufferPoolRunResult&);
};
/** What the sequence of every seed has to reach: each description completes "Seed <N> ...". */
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	// or the control test passes by luck
	{ TEXT("has an operation after which the model of each known-bad variant expects something else than the reference model")
		, [](const FCommandBufferPoolRunResult& Result)
			{
				for (const FKnownBadVariant& KnownBadVariant : KnownBadVariants)
				{
					if (Result.Coverage.NumOpsToldApart[static_cast<int32>(KnownBadVariant.Variant)] == 0)
					{
						return false;
					}
				}
				return true;
			} },
	{ TEXT("runs commands pushed to a buffer a pool had handed out before")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumCommandsRunFromRecycledBuffers > 0; } },
	{ TEXT("drains with no buffer handed over")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumDrainsOfNothing > 0; } },
	{ TEXT("drains while buffers are acquired")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumDrainsReportingOutstanding > 0; } },
	{ TEXT("drains more buffers than the cap ceiling")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumDrainsOfMoreThanCeiling > 0; } },
	{ TEXT("drains buffers into a pool that holds as many buffers as the cap ceiling")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumDrainsIntoFullPool > 0; } },
	{ TEXT("drains buffers of which the pool keeps some and destroys others")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumDrainsKeptInPart > 0; } },
	{ TEXT("has a drain keep a buffer that was handed over while a second reference to it existed")
		, [](const FCommandBufferPoolRunResult& Result) { return Result.Coverage.NumAliasedHandOversRecycled > 0; } },
};

/** The trace of the flush in progress. The commands reach it through this pointer since their instance is default constructed by the buffer. */
static TArray<int32>* ActiveTrace = nullptr;

/** Records the numbers it was pushed with, in push order, when it runs. */
struct FTraceCommand : FMassBatchedCommand
{
	FTraceCommand()
		: FMassBatchedCommand(EMassCommandOperationType::None)
	{
	}

	void Add(const int32 CommandId)
	{
		CommandIds.Add(CommandId);
		bHasWork = true;
	}

	virtual void Run(FMassEntityManager& EntityManager) override
	{
		check(ActiveTrace);
		ActiveTrace->Append(CommandIds);
	}

	virtual void Reset() override
	{
		CommandIds.Reset();
		FMassBatchedCommand::Reset();
	}

	virtual SIZE_T GetAllocatedSize() const override
	{
		return CommandIds.GetAllocatedSize();
	}

#if CSV_PROFILER_STATS || WITH_MASSENTITY_DEBUG
	virtual int32 GetNumOperationsStat() const override
	{
		return CommandIds.Num();
	}
#endif // CSV_PROFILER_STATS || WITH_MASSENTITY_DEBUG

	TArray<int32> CommandIds;
};

/** Applies one seeded operation sequence to a pool of each kind and to the models. */
struct FCommandBufferPoolDriver
{
	/** @param ManagerOwner The owner of the entity manager the driver creates to flush the targets on. */
	FCommandBufferPoolDriver(const TNotNull<UObject*> ManagerOwner, const int32 InSeed, const ECommandBufferPoolModelVariant InVariant)
		: EntityManager(MakeShared<FMassEntityManager>(ManagerOwner))
		, ReferenceModel(ECommandBufferPoolModelVariant::Reference)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
		FMassEntityManagerStorageInitParams InitializationParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InitializationParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		EntityManager->Initialize(InitializationParams);
		EntityManager->PostInitialize();

		for (TSharedPtr<FMassCommandBuffer>& Target : Targets)
		{
			Target = MakeShared<FMassCommandBuffer>();
		}

		if (InVariant != ECommandBufferPoolModelVariant::Reference)
		{
			ModelUnderTest.Emplace(InVariant);
		}
		else
		{
			for (const FKnownBadVariant& KnownBadVariant : KnownBadVariants)
			{
				KnownBadModels.Emplace(KnownBadVariant.Variant);
			}
		}
	}

	~FCommandBufferPoolDriver()
	{
		EntityManager->Deinitialize();
	}

	FCommandBufferPoolRunResult Run()
	{
		TGuardValue TraceGuard(ActiveTrace, &Trace);

		if (EntityManager->Defer().HasPendingCommands())
		{
			Fail(TEXT("a new entity manager has pending commands, a flush of a target would run them"));
		}
		if (!FPlatformProcess::SupportsMultithreading())
		{
			Fail(TEXT("the process does not support multithreading, without which nothing can hold the pool lock during an acquisition"));
		}

		const int32 CeilingEpisodeStep = RandomStream.RandRange(FirstCeilingEpisodeStep, LastCeilingEpisodeStep);
		for (StepIndex = 0; StepIndex < NumStepsPerSeed && !HasFailed(); ++StepIndex)
		{
			if (StepIndex == CeilingEpisodeStep)
			{
				ExceedCap(true);
			}
			else
			{
				Step();
			}
		}
		Result.Coverage = Coverage;
		bRunningFinalChecks = !HasFailed();

		ReturnEverything();
		TakeEverythingPooled();
		ReturnEverything();

		CleanUp();
		return Result;
	}

private:
	struct FExpectation
	{
		/** What the model under test expects. */
		FObservation Expected;
		/** What the reference model expects. */
		FObservation Reference;
	};

	struct FHandle
	{
		TUniquePtr<FCommandBufferPool::FScopedCommandBuffer> Handle;
		int32 BufferId = INDEX_NONE;
		bool bRecycled = false;
	};

	struct FAcquiredBuffer
	{
		TSharedPtr<FMassCommandBuffer> Buffer;
		int32 BufferId = INDEX_NONE;
		bool bRecycled = false;
	};

	struct FHandedOverBuffer
	{
		int32 BufferId = INDEX_NONE;
		bool bAliased = false;
	};

	/** A buffer that exists: a weak pointer keeps its address from being given to another buffer. */
	struct FTrackedBuffer
	{
		TWeakPtr<FMassCommandBuffer> Buffer;
		const FMassCommandBuffer* Address = nullptr;
	};

	/**
	 * Holds the lock of a pool on a second thread until it is destroyed, or for LockHolderTimeoutSeconds when that is sooner.
	 * The constructor returns once the lock is held, or once the thread has had that long to take it.
	 */
	struct FPoolLockHolder
	{
		explicit FPoolLockHolder(FCommandBufferPool& Pool)
			: Thread(TEXT("MassCommandBufferPoolModelLockHolder"), [this, &Pool]()
				{
					const FCommandBufferPool::FDebugPoolLockScope LockScope(Pool);
					LockHeldEvent->Trigger();
					if (!ReleaseLockEvent->Wait(FTimespan::FromSeconds(LockHolderTimeoutSeconds)))
					{
						bGaveLockUp = true;
					}
				})
		{
			bLockTaken = LockHeldEvent->Wait(FTimespan::FromSeconds(LockHolderTimeoutSeconds));
		}

		~FPoolLockHolder()
		{
			ReleaseLockEvent->Trigger();
			Thread.Join();
		}

		/** @return Whether the pool lock is held for certain: false once the thread did not take it in time or gave it up. */
		bool IsHoldingLock() const
		{
			return bLockTaken && !bGaveLockUp;
		}

	private:
		FEventRef LockHeldEvent{ EEventMode::ManualReset };
		FEventRef ReleaseLockEvent{ EEventMode::ManualReset };
		/** Set by the thread before it releases the lock, so an acquisition that waited for the lock reads it set. */
		std::atomic<bool> bGaveLockUp = false;
		bool bLockTaken = false;
		FThread Thread;
	};

	/**
	 * Reads the number of acquired buffers a drain on this thread reports from the warning it logs, and keeps that warning out of the log output.
	 * The warning is read on the thread that logs it, before the call that logs it returns.
	 */
	struct FOutstandingReportCapture
	{
		FOutstandingReportCapture()
			: ThreadId(FPlatformTLS::GetCurrentThreadId())
			, PreviousVerbosity(LogMassTestableEnsures.GetVerbosity())
		{
			// the low-level tests run with the category below Warning, which drops the report before anything can read it
			if (PreviousVerbosity < ELogVerbosity::Warning)
			{
				LogMassTestableEnsures.SetVerbosity(ELogVerbosity::Warning);
			}
			Filter.Emplace([this](const TCHAR* Message, const ELogVerbosity::Type Verbosity, const FName& Category)
				{
					// a warning another thread logs is not about the driver's pool
					if (Category != LogMassTestableEnsures.GetCategoryName() || FPlatformTLS::GetCurrentThreadId() != ThreadId)
					{
						return false;
					}
					const TCHAR* Report = FCString::Strstr(Message, OutstandingReportStart);
					if (Report == nullptr)
					{
						return false;
					}
					NumReported = FCString::Atoi(Report + FCString::Strlen(OutstandingReportStart));
					return true;
				});
		}

		~FOutstandingReportCapture()
		{
			Filter.Reset();
			LogMassTestableEnsures.SetVerbosity(PreviousVerbosity);
		}

		/** @return The number reported since the last call, 0 when nothing was reported. */
		int32 TakeNumReported()
		{
			const int32 NumTaken = NumReported;
			NumReported = 0;
			return NumTaken;
		}

	private:
		TOptional<FWarnFilterScope> Filter;
		/** The thread the capture was made on, the only one whose warnings it reads and keeps out of the log output. */
		const uint32 ThreadId;
		int32 NumReported = 0;
		const ELogVerbosity::Type PreviousVerbosity;
	};

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	void Fail(const FString& Description)
	{
		if (!HasFailed())
		{
			Result.Mismatch = bRunningFinalChecks
				? FString::Printf(TEXT("seed %d, after the last step: %s"), Seed, *Description)
				: FString::Printf(TEXT("seed %d, step %d: %s"), Seed, StepIndex, *Description);
		}
	}

	int32 RollBurstSize()
	{
		return RandomStream.RandRange(0, 99) < LargeBurstOdds
			? RandomStream.RandRange(MinLargeBurstSize, MaxLargeBurstSize)
			: RandomStream.RandRange(1, MaxSmallBurstSize);
	}

	int32 RollTargetIndex()
	{
		return RandomStream.RandRange(0, NumTargets - 1);
	}

	void Step()
	{
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (Roll < StepRollEndOpenHandles)
		{
			OpenHandles(RollBurstSize(), false);
		}
		else if (Roll < StepRollEndOpenHandlesContended)
		{
			OpenHandles(RandomStream.RandRange(1, MaxContendedBurstSize), true);
		}
		else if (Roll < StepRollEndCloseHandles)
		{
			const bool bAll = RandomStream.RandRange(0, 99) < CloseAllHandlesOdds;
			const int32 NumToClose = bAll ? Handles.Num() : FMath::Min(RollBurstSize(), Handles.Num());
			for (int32 Index = 0; Index < NumToClose && !HasFailed(); ++Index)
			{
				const int32 TargetIndex = RollTargetIndex();
				const int32 HandleIndex = RandomStream.RandRange(0, Handles.Num() - 1);
				CloseHandle(HandleIndex, TargetIndex);
			}
		}
		else if (Roll < StepRollEndPushToBuffer)
		{
			const int32 NumBuffers = Handles.Num() + AcquiredBuffers.Num();
			if (NumBuffers > 0)
			{
				const int32 BufferIndex = RandomStream.RandRange(0, NumBuffers - 1);
				const int32 NumCommands = RandomStream.RandRange(1, MaxCommandsPerPushStep);
				for (int32 Index = 0; Index < NumCommands; ++Index)
				{
					PushToBuffer(BufferIndex);
				}
			}
		}
		else if (Roll < StepRollEndAcquire)
		{
			const int32 NumToAcquire = RollBurstSize();
			for (int32 Index = 0; Index < NumToAcquire && !HasFailed(); ++Index)
			{
				Acquire();
			}
		}
		else if (Roll < StepRollEndHandOver)
		{
			const bool bAll = RandomStream.RandRange(0, 99) < HandOverAllOdds;
			HandOverAllBut(bAll ? 0 : FMath::Max(AcquiredBuffers.Num() - RollBurstSize(), 0));
		}
		else if (Roll < StepRollEndDrain)
		{
			if (RandomStream.RandRange(0, 99) < HandOverAllBeforeDrainOdds)
			{
				HandOverAllBut(0);
			}
			Drain(RollTargetIndex());
		}
		else if (Roll < StepRollEndPushToTarget)
		{
			PushToTarget(RollTargetIndex());
		}
		else if (Roll < StepRollEndFlushTarget)
		{
			FlushTarget(RollTargetIndex());
		}
		else
		{
			ExceedCap(false);
		}
	}

	/** @param bCeiling Whether the episode exceeds the cap ceiling, or the cap the reference model has now. */
	void ExceedCap(const bool bCeiling)
	{
		const int32 Excess = RandomStream.RandRange(bCeiling ? 2 : 1, MaxCapExcess);
		const int32 NumHeldBack = RandomStream.RandRange(1, bCeiling ? Excess - 1 : MaxCapExcess);
		const int32 NumBuffers = (bCeiling ? CapCeiling : ReferenceModel.State.RecyclingCap) + Excess;
		while (AcquiredBuffers.Num() + HandedOverBuffers.Num() < NumBuffers && !HasFailed())
		{
			Acquire();
		}
		HandOverAllBut(NumHeldBack);
		Drain(RollTargetIndex());
		HandOverAllBut(0);
		Drain(RollTargetIndex());
	}

	/** Hands back every buffer that is out, by the operations the steps use, and flushes the targets. */
	void ReturnEverything()
	{
		HandOverAllBut(0);
		Drain(RollTargetIndex());
		while (Handles.Num() > 0 && !HasFailed())
		{
			CloseHandle(Handles.Num() - 1, RollTargetIndex());
		}
		for (int32 TargetIndex = 0; TargetIndex < NumTargets; ++TargetIndex)
		{
			FlushTarget(TargetIndex);
		}
	}

	/** Acquires every buffer the pools hold, which compares the whole of what they hold with the model. */
	void TakeEverythingPooled()
	{
		const int32 NumPooledByAccumulatingPool = ReferenceModel.State.RecyclingPool.Num();
		for (int32 Index = 0; Index < NumPooledByAccumulatingPool && !HasFailed(); ++Index)
		{
			Acquire();
		}
		const int32 NumPooledByHandlePool = ReferenceModel.State.HandlePool.Num();
		for (int32 Index = 0; Index < NumPooledByHandlePool && !HasFailed(); ++Index)
		{
			OpenHandle(nullptr);
		}
	}

	/**
	 * Leaves the pools and the targets as their destructors expect them, whatever the run did, without any comparison:
	 * a pool destroyed with buffers out and a buffer destroyed with commands report through an ensure.
	 */
	void CleanUp()
	{
		TransientAliases.Reset();
		for (FAcquiredBuffer& AcquiredBuffer : AcquiredBuffers)
		{
			AccumulatingPool.AddToPendingMerge(MoveTemp(AcquiredBuffer.Buffer));
		}
		AcquiredBuffers.Reset();
		{
			const UE::Mass::Test::FInProgressTestScope ReportByWarning;
			AccumulatingPool.DrainTo(*Targets[0]);
		}
		for (const FHandle& Handle : Handles)
		{
			Targets[0]->MoveAppend(*Handle.Handle->GetCommandBuffer());
		}
		Handles.Reset();
		for (const TSharedPtr<FMassCommandBuffer>& Target : Targets)
		{
			Target->CancelCommands();
		}
	}

	FExpectation Expect(const FOp& Op)
	{
		FExpectation Expectation;
		Expectation.Reference = ReferenceModel.Apply(Op);
		Expectation.Expected = ModelUnderTest.IsSet() ? ModelUnderTest->Apply(Op) : Expectation.Reference;
		return Expectation;
	}

	/** Compares what every operation can change last, and counts the operation for the known-bad variants it tells apart. */
	void Conclude(const FOp& Op, const FExpectation& Expectation)
	{
		for (int32 TargetIndex = 0; TargetIndex < NumTargets; ++TargetIndex)
		{
			const bool bExpectedPending = Expectation.Expected.bTargetHasPendingCommands[TargetIndex];
			if (Targets[TargetIndex]->HasPendingCommands() != bExpectedPending)
			{
				Fail(FString::Printf(TEXT("%s expected HasPendingCommands of target %d to be %d")
					, PendingCommandsMismatch, TargetIndex, bExpectedPending));
			}
		}

		for (FCommandBufferPoolModel& KnownBadModel : KnownBadModels)
		{
			if (KnownBadModel.Apply(Op) != Expectation.Reference)
			{
				Coverage.NumOpsToldApart[static_cast<int32>(KnownBadModel.Variant)] += HasFailed() ? 0 : 1;
				KnownBadModel.State = ReferenceModel.State;
			}
		}
	}

	void ComparePooledBuffers(const FObservation& Expected)
	{
		if (HandlePool.DebugGetPooledBufferCount() != Expected.NumPooledByHandlePool)
		{
			Fail(FString::Printf(TEXT("%s expected the handle pool to hold %d, it holds %d")
				, PooledBuffersMismatch, Expected.NumPooledByHandlePool, HandlePool.DebugGetPooledBufferCount()));
		}
		if (AccumulatingPool.DebugGetPooledBufferCount() != Expected.NumPooledByAccumulatingPool)
		{
			Fail(FString::Printf(TEXT("%s expected the accumulating pool to hold %d, it holds %d")
				, PooledBuffersMismatch, Expected.NumPooledByAccumulatingPool, AccumulatingPool.DebugGetPooledBufferCount()));
		}
		if (HandlePool.DebugGetContentionMissCount() != Expected.NumContentionMisses)
		{
			Fail(FString::Printf(TEXT("%s expected %d, got %d")
				, ContentionMissesMismatch, Expected.NumContentionMisses, HandlePool.DebugGetContentionMissCount()));
		}
	}

	static FString DescribeAcquired(const bool bRecycled, const int32 BufferId)
	{
		return bRecycled ? FString::Printf(TEXT("the pooled buffer %d"), BufferId) : FString(TEXT("a new buffer"));
	}

	/** @return The number of the buffer, INDEX_NONE for one the reference model has no number for. */
	int32 CompareAcquired(const FExpectation& Expectation, const TSharedPtr<FMassCommandBuffer>& Buffer)
	{
		const int32* KnownBufferId = BufferIdsByAddress.Find(Buffer.Get());
		const FObservation& Expected = Expectation.Expected;
		const bool bAsExpected = Expected.bAcquiredRecycled
			? (KnownBufferId != nullptr && *KnownBufferId == Expected.AcquiredBufferId)
			: KnownBufferId == nullptr;
		if (!bAsExpected)
		{
			Fail(FString::Printf(TEXT("%s expected to acquire %s, got %s"), AcquiredBufferMismatch
				, *DescribeAcquired(Expected.bAcquiredRecycled, Expected.AcquiredBufferId)
				, *DescribeAcquired(KnownBufferId != nullptr, KnownBufferId != nullptr ? *KnownBufferId : INDEX_NONE)));
		}
		if (Buffer->HasPendingCommands())
		{
			Fail(FString::Printf(TEXT("%s expected the acquired buffer without commands"), BufferStateMismatch));
		}

		if (KnownBufferId != nullptr)
		{
			return *KnownBufferId;
		}
		if (Expectation.Reference.bAcquiredRecycled)
		{
			Fail(FString::Printf(TEXT("%s got a new buffer where the reference model expects the pooled buffer %d")
				, AcquiredBufferMismatch, Expectation.Reference.AcquiredBufferId));
			return INDEX_NONE;
		}
		const int32 BufferId = Expectation.Reference.AcquiredBufferId;
		TrackedBuffers.Add(BufferId, { Buffer, Buffer.Get() });
		BufferIdsByAddress.Add(Buffer.Get(), BufferId);
		return BufferId;
	}

	/**
	 * Compares whether a buffer that was handed back still exists, and forgets it when it does not.
	 * @return Whether the buffer exists.
	 */
	bool CompareHandedBack(const FObservation& Expected, const int32 BufferId)
	{
		const FTrackedBuffer TrackedBuffer = TrackedBuffers.FindChecked(BufferId);
		const bool bExists = TrackedBuffer.Buffer.IsValid();
		const bool bExpectedToExist = !Expected.DestroyedBufferIds.Contains(BufferId);
		if (bExists != bExpectedToExist)
		{
			Fail(FString::Printf(TEXT("%s expected buffer %d to be %s once handed back"), HandedBackBufferMismatch, BufferId
				, bExpectedToExist ? TEXT("kept") : TEXT("destroyed")));
		}
		if (!bExists)
		{
			BufferIdsByAddress.Remove(TrackedBuffer.Address);
			TrackedBuffers.Remove(BufferId);
		}
		return bExists;
	}

	void OpenHandles(const int32 NumToOpen, const bool bContended)
	{
		TOptional<FPoolLockHolder> LockHolder;
		if (bContended)
		{
			LockHolder.Emplace(HandlePool);
		}
		for (int32 Index = 0; Index < NumToOpen && !HasFailed(); ++Index)
		{
			OpenHandle(LockHolder.GetPtrOrNull());
		}
	}

	/** @param LockHolder What holds the pool lock during the acquisition, null for an acquisition with the lock free. */
	void OpenHandle(const FPoolLockHolder* LockHolder)
	{
		FOp Op;
		Op.Kind = EOpKind::OpenHandle;
		Op.bContended = LockHolder != nullptr;
		const FExpectation Expectation = Expect(Op);

		FHandle& Handle = Handles.AddDefaulted_GetRef();
		Handle.Handle = MakeUnique<FCommandBufferPool::FScopedCommandBuffer>(HandlePool);
		if (LockHolder != nullptr && !LockHolder->IsHoldingLock())
		{
			Fail(FString::Printf(TEXT("%s the pool lock was not held for the whole acquisition, the thread that holds it waits %.0f seconds")
				TEXT(" to take it and as long to be told to give it up"), LockHolderMismatch, LockHolderTimeoutSeconds));
		}
		Handle.BufferId = CompareAcquired(Expectation, Handle.Handle->GetCommandBuffer());
		Handle.bRecycled = Expectation.Reference.bAcquiredRecycled;
		ComparePooledBuffers(Expectation.Expected);
		Conclude(Op, Expectation);

		if (RandomStream.RandRange(0, 99) < PushOnAcquireOdds)
		{
			PushToBuffer(Handles.Num() - 1);
		}
	}

	void CloseHandle(const int32 HandleIndex, const int32 TargetIndex)
	{
		FOp Op;
		Op.Kind = EOpKind::CloseHandle;
		Op.BufferId = Handles[HandleIndex].BufferId;
		Op.TargetIndex = TargetIndex;
		const FExpectation Expectation = Expect(Op);

		Targets[TargetIndex]->MoveAppend(*Handles[HandleIndex].Handle->GetCommandBuffer());
		Handles.RemoveAtSwap(HandleIndex);
		ComparePooledBuffers(Expectation.Expected);
		CompareHandedBack(Expectation.Expected, Op.BufferId);
		Conclude(Op, Expectation);
	}

	/** @param BufferIndex Below the number of handles a handle, otherwise an acquired buffer. */
	void PushToBuffer(const int32 BufferIndex)
	{
		if (HasFailed())
		{
			return;
		}
		const bool bHandle = BufferIndex < Handles.Num();
		const int32 AcquiredIndex = BufferIndex - Handles.Num();

		FOp Op;
		Op.Kind = EOpKind::PushToBuffer;
		Op.BufferId = bHandle ? Handles[BufferIndex].BufferId : AcquiredBuffers[AcquiredIndex].BufferId;
		Op.CommandId = NextCommandId++;
		const FExpectation Expectation = Expect(Op);

		FMassCommandBuffer& Buffer = bHandle ? *Handles[BufferIndex].Handle->GetCommandBuffer() : *AcquiredBuffers[AcquiredIndex].Buffer;
		Buffer.PushCommand<FTraceCommand>(Op.CommandId);
		if (bHandle ? Handles[BufferIndex].bRecycled : AcquiredBuffers[AcquiredIndex].bRecycled)
		{
			CommandIdsInRecycledBuffers.Add(Op.CommandId);
		}
		ComparePooledBuffers(Expectation.Expected);
		Conclude(Op, Expectation);
	}

	void Acquire()
	{
		FOp Op;
		Op.Kind = EOpKind::Acquire;
		const FExpectation Expectation = Expect(Op);

		FAcquiredBuffer& AcquiredBuffer = AcquiredBuffers.AddDefaulted_GetRef();
		AcquiredBuffer.Buffer = AccumulatingPool.Acquire();
		AcquiredBuffer.BufferId = CompareAcquired(Expectation, AcquiredBuffer.Buffer);
		AcquiredBuffer.bRecycled = Expectation.Reference.bAcquiredRecycled;
		ComparePooledBuffers(Expectation.Expected);
		Conclude(Op, Expectation);

		if (RandomStream.RandRange(0, 99) < PushOnAcquireOdds)
		{
			PushToBuffer(Handles.Num() + AcquiredBuffers.Num() - 1);
		}
	}

	void HandOverAllBut(const int32 NumToKeep)
	{
		while (AcquiredBuffers.Num() > NumToKeep && !HasFailed())
		{
			HandOver(RandomStream.RandRange(0, AcquiredBuffers.Num() - 1));
		}
	}

	void HandOver(const int32 AcquiredIndex)
	{
		FOp Op;
		Op.Kind = EOpKind::HandOver;
		Op.BufferId = AcquiredBuffers[AcquiredIndex].BufferId;
		Op.bDefaultSortKey = RandomStream.RandRange(0, 99) < DefaultSortKeyOdds;
		Op.SortKey = Op.bDefaultSortKey ? MAX_int32 : SortKeys[RandomStream.RandRange(0, UE_ARRAY_COUNT(SortKeys) - 1)];
		const bool bAliased = RandomStream.RandRange(0, 99) < AliasedHandOverOdds;
		const FExpectation Expectation = Expect(Op);

		TSharedPtr<FMassCommandBuffer> Buffer = MoveTemp(AcquiredBuffers[AcquiredIndex].Buffer);
		AcquiredBuffers.RemoveAtSwap(AcquiredIndex);
		if (bAliased)
		{
			TransientAliases.Add(Buffer);
		}
		if (Op.bDefaultSortKey)
		{
			AccumulatingPool.AddToPendingMerge(MoveTemp(Buffer));
		}
		else
		{
			AccumulatingPool.AddToPendingMerge(MoveTemp(Buffer), Op.SortKey);
		}
		HandedOverBuffers.Add({ Op.BufferId, bAliased });
		ComparePooledBuffers(Expectation.Expected);
		Conclude(Op, Expectation);
	}

	void Drain(const int32 TargetIndex)
	{
		if (HasFailed())
		{
			return;
		}
		const int32 NumPooledBefore = ReferenceModel.State.RecyclingPool.Num();
		const int32 NumHandedOver = HandedOverBuffers.Num();

		FOp Op;
		Op.Kind = EOpKind::Drain;
		Op.TargetIndex = TargetIndex;
		const FExpectation Expectation = Expect(Op);

		TransientAliases.Reset();
		{
			const UE::Mass::Test::FInProgressTestScope ReportByWarning;
			AccumulatingPool.DrainTo(*Targets[TargetIndex]);
		}
		ComparePooledBuffers(Expectation.Expected);

		const int32 NumReported = OutstandingReportCapture.TakeNumReported();
		if (NumReported != Expectation.Expected.NumOutstandingReported)
		{
			Fail(FString::Printf(TEXT("%s expected the drain to report %d acquired buffers, it reported %d")
				, DrainReportMismatch, Expectation.Expected.NumOutstandingReported, NumReported));
		}

		int32 NumAliasedKept = 0;
		for (const FHandedOverBuffer& HandedOverBuffer : HandedOverBuffers)
		{
			CompareHandedBack(Expectation.Expected, HandedOverBuffer.BufferId);
			const bool bKeptByReference = !Expectation.Reference.DestroyedBufferIds.Contains(HandedOverBuffer.BufferId);
			NumAliasedKept += (bKeptByReference && HandedOverBuffer.bAliased) ? 1 : 0;
		}
		HandedOverBuffers.Reset();
		Conclude(Op, Expectation);

		if (!HasFailed())
		{
			const int32 NumDestroyed = Expectation.Reference.DestroyedBufferIds.Num();
			Coverage.NumDrainsOfNothing += NumHandedOver == 0 ? 1 : 0;
			Coverage.NumDrainsReportingOutstanding += Expectation.Reference.NumOutstandingReported > 0 ? 1 : 0;
			Coverage.NumDrainsOfMoreThanCeiling += NumHandedOver > CapCeiling ? 1 : 0;
			Coverage.NumDrainsIntoFullPool += (NumHandedOver > 0 && NumPooledBefore == CapCeiling) ? 1 : 0;
			Coverage.NumDrainsKeptInPart += (NumDestroyed > 0 && NumDestroyed < NumHandedOver) ? 1 : 0;
			Coverage.NumAliasedHandOversRecycled += NumAliasedKept;
		}
	}

	void PushToTarget(const int32 TargetIndex)
	{
		FOp Op;
		Op.Kind = EOpKind::PushToTarget;
		Op.TargetIndex = TargetIndex;
		Op.CommandId = NextCommandId++;
		const FExpectation Expectation = Expect(Op);

		Targets[TargetIndex]->PushCommand<FTraceCommand>(Op.CommandId);
		ComparePooledBuffers(Expectation.Expected);
		Conclude(Op, Expectation);
	}

	void FlushTarget(const int32 TargetIndex)
	{
		if (HasFailed())
		{
			return;
		}
		FOp Op;
		Op.Kind = EOpKind::FlushTarget;
		Op.TargetIndex = TargetIndex;
		const FExpectation Expectation = Expect(Op);

		Trace.Reset();
		EntityManager->FlushCommands(Targets[TargetIndex]);
		ComparePooledBuffers(Expectation.Expected);

		const TArray<int32>& ExpectedTrace = Expectation.Expected.RunCommandIds;
		if (Trace != ExpectedTrace)
		{
			int32 FirstDifference = 0;
			while (FirstDifference < Trace.Num() && FirstDifference < ExpectedTrace.Num() && Trace[FirstDifference] == ExpectedTrace[FirstDifference])
			{
				++FirstDifference;
			}
			const auto DescribeAt = [FirstDifference](const TArray<int32>& InTrace)
				{
					return InTrace.IsValidIndex(FirstDifference) ? FString::Printf(TEXT("command %d"), InTrace[FirstDifference])
						: FString(TEXT("nothing"));
				};
			Fail(FString::Printf(TEXT("%s the flush of target %d differs at position %d: expected %s, got %s (expected %d runs, got %d)")
				, RunOrderMismatch, TargetIndex, FirstDifference, *DescribeAt(ExpectedTrace), *DescribeAt(Trace), ExpectedTrace.Num(), Trace.Num()));
		}
		Conclude(Op, Expectation);
		if (!HasFailed())
		{
			for (const int32 CommandId : Trace)
			{
				Coverage.NumCommandsRunFromRecycledBuffers += CommandIdsInRecycledBuffers.Remove(CommandId);
			}
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	FCommandBufferPool HandlePool;
	FAccumulatingCommandBufferPool AccumulatingPool;
	TSharedPtr<FMassCommandBuffer> Targets[NumTargets];
	/** Open handles on HandlePool. */
	TArray<FHandle> Handles;
	/** Buffers acquired from AccumulatingPool and not handed over. */
	TArray<FAcquiredBuffer> AcquiredBuffers;
	/** Buffers handed over to AccumulatingPool since its last drain, in hand-over order. */
	TArray<FHandedOverBuffer> HandedOverBuffers;
	/** Second references to buffers handed over since the last drain. */
	TArray<TSharedPtr<FMassCommandBuffer>> TransientAliases;
	/** Every buffer that exists, by the number the reference model gave it. */
	TMap<int32, FTrackedBuffer> TrackedBuffers;
	TMap<const FMassCommandBuffer*, int32> BufferIdsByAddress;
	/** Commands not run yet that were pushed to a buffer a pool had handed out before. */
	TSet<int32> CommandIdsInRecycledBuffers;
	FOutstandingReportCapture OutstandingReportCapture;
	FCommandBufferPoolModel ReferenceModel;
	/** Set in a run of a known-bad variant. A run of Reference compares with ReferenceModel. */
	TOptional<FCommandBufferPoolModel> ModelUnderTest;
	/** One model per known-bad variant in a run of Reference, none otherwise. */
	TArray<FCommandBufferPoolModel> KnownBadModels;
	FRandomStream RandomStream;
	/** Commands in the order the flush in progress ran them. */
	TArray<int32> Trace;
	FCoverage Coverage;
	FCommandBufferPoolRunResult Result;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 NextCommandId = 0;
	/** Set once every step ran without a mismatch, what fails after that is not a step. */
	bool bRunningFinalChecks = false;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::CommandBufferPoolModel

#endif // WITH_MASSENTITY_DEBUG
