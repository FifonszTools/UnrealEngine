// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#pragma once

#include "Async/Fundamental/Scheduler.h"
#include "Async/ManualResetEvent.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTLS.h"
#include "HAL/Thread.h"
#include "Mass/EntityManager.h"
#include "Mass/ProcessingContext.h"
#include "Mass/ProcessingQueue.h"
#include "Math/RandomStream.h"
#include "Misc/MonotonicTime.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Templates/UniquePtr.h"

#include <atomic>
#include <tuple>

// FProcessingQueue::DebugHasGlobalContention is the only way to read the queue's contention matrix,
// and it is declared only with WITH_MASSENTITY_DEBUG
#if WITH_MASSENTITY_DEBUG

//-----------------------------------------------------------------------------
// Model-based test of UE::Mass::FProcessingQueue.
// FProcessingQueueModel states, for a set of processors described by what they declare,
// which of their contenders may never be active at the same time and what every execution of the set has to look like.
// TProcessingQueueDriver rolls seeded random sets of processors over seeded random archetypes, hands each set to a real queue,
// compares the queue's contention matrix with the model, executes the queue and compares what the processors recorded with the model.
// It reports the first comparison that fails.
//
// A processor has one contender for its execute function, active while the function runs outside of its queries,
// and one per query it owns, active while that query's chunks are processed.
// The rules the model states, for contenders of two different processors:
// - an execute function is taken to read the mutable shared fragments the processor's queries declare, to write the ones they declare ReadWrite,
//   and to create the entity compositions the processor declares; it is taken to touch no subsystem and no fragment.
//   A query's chunks are taken to do what the query declares
// - with bAggregateRequirements every contender of the processor is taken to do what any of them declares
// - two contenders exclude each other if one writes a subsystem or a mutable shared fragment type the other reads or writes,
//   whatever the archetypes involved
// - two contenders that can create entities of the same composition exclude each other
// - a contender that can create entities of a composition excludes the chunks of every query that matches that composition
// - the chunks of two queries exclude each other if one writes a fragment type through entity handles and the other reads or writes it
//   in any way, or if one writes a fragment type in its chunks and the other reads it through entity handles
// - a query that writes a fragment or chunk fragment type in its chunks and one that reads or writes it there exclude each other
//   on a chunk both process, and nowhere else
// - an optional requirement is access, an excluded element is not, and reading never excludes reading
// The properties the model states for every execution, whether it blocks the caller, runs inline or leaves the workers to a cleanup task:
// - every active processor runs once, an inactive one does not run
// - a processor starts after every processor it is ordered after has finished, through inactive processors too;
//   a name in ExecuteBefore or ExecuteAfter stands for every processor in the group of that name and every processor of the class of that name
// - two contenders that exclude each other are never active at the same time,
//   and two queries in conflict on a chunk never process that chunk at the same time
// - a processor one of whose queries is forced to the game thread, or writes a shared fragment type that is game-thread-only,
//   runs its execute function and the chunks of its queries on the thread that executes the queue;
//   so does every processor of an execution that runs inline
// - a query visits every entity of every archetype that matches it once, and no other entity
// - when the execution does not block, the processors bound to the calling thread and everything they are ordered after
//   have finished when the call returns
// - an execution finishes, whatever the size of the scheduler's worker pool, and the queue holds no reservation once it has
//
// Pinned as current behaviour, not as contract:
// - an execute function is taken to touch no fragment, with bAggregateRequirements too
// Not compared: the thread that runs the chunks a query processes through ParallelForEachEntityChunk.
// FProcessingQueue::SetRunInline documents that they go to worker tasks in an execution that runs inline too.
//
// Not covered, and avoided by the driver because the queue's behaviour there differs from the rules above:
// - entity creation requirements of a processor with bAggregateRequirements, which the queue does not aggregate:
//   a composition one query declares is not taken to be created by the processor's other contenders,
//   and one the processor declares reaches its queries as a write through entity handles of the composition's elements,
//   which excludes no query that matches the composition without touching one of them in its chunks
// - queries run through ParallelForEachEntityChunk by a processor bound to the game thread:
//   the queue hands a chunk of such a query that had to wait for another to a worker task,
//   and asserts there, in builds with DO_GUARD_SLOW, that it is on the game thread
// Not executed, only compared with the matrix: processors whose queries require subsystems,
// since a query whose subsystems cannot be resolved processes no chunk and the test program has none to resolve.
// Not covered at all: requirements and the game thread flag declared on the processor itself,
// which the test processors of the two suites do not both expose,
// the ThreadSafeWrite trait of a subsystem, which the rules above and the queue both ignore,
// requirements with EMassFragmentPresence::Any, sparse elements, queries over entity collections, grouped queries,
// processors added to a queue that has executed, dependency cycles, the order in which processors that are not ordered run,
// the order commands are flushed in, mass.ForceInlineProcessorExecution on, with which a run fails before its first scenario,
// mass.ProcessingQueue.CriticalPathMainThreadOnly,
// processors that change entities or the processor list while they run, processors that defer commands, processors without a query,
// builds without MASS_DO_PARALLEL beyond what they share with inline runs.
// The queue has no accessor for the chunk conflicts it found nor for the processors it bound to the game thread:
// both are compared through the executions alone.
//
// That an execution finishes is not compared with anything, only watched: FExecutionWatchdog ends the process with a fatal error
// that names the seed, the scenario, the mode and the worker pool of an execution that takes longer than ExecutionTimeoutSeconds.
// It reports nothing while a debugger is attached.
// Whether a queue that can stall does stall depends on the schedule and on how many workers the scheduler has,
// so the pool is a dimension of the runs.
// The MassTests program runs the seeds on worker pools as small as the scheduler allows, which is where a processor waiting for a reservation
// takes a share of the pool that matters; the automation tests run on the pool of the platform alone,
// because the scheduler's workers cannot be restarted with the priorities and affinities the engine gave them.
// A queue whose async runner leaves a processor's reservation to the processor's task has to keep the runner from launching a task
// for a processor that one it has launched excludes, or the task is launched for nothing:
// RunRunnerGateControl shows that on an execution written by hand.
// It does not tell such a queue from one whose runner takes the reservation when it claims, which launches the same tasks.
// A task that finds its processor excluded once it runs returns the processor to the queue.
// What excludes it is a processor the main-thread runner claimed meanwhile, one back from its queries,
// or one that entered a query whose chunks contend with the task's processor. No schedule can be relied on to produce that order,
// so RunReturnedClaimControl holds the task where the queue lets a test hold it, until a processor that excludes the task's has started.
// A processor bound to the game thread can execute a queue of another entity manager, whose Run can then be entered on the game thread
// in the middle of the outer queue's main-thread runner, while the outer queue's Run goes on elsewhere:
// RunNestedQueueControl executes that, written by hand, and checks what ran and what the two queues left behind.
// Not covered: a Run entered in the middle of another queue's Run. It takes a queue executed by a processor that is not bound to the game thread.
// The entity manager rejects that on a worker thread, and on the game thread the inner Run is in the middle of the outer Run
// only when the outer Run executes the processor's task there.
// When the main-thread runner executes such a processor instead, the execution has the shape of RunNestedQueueControl.
// Neither covered: several queues executing at once, tasks of other systems taking the workers.
//
// Whether two contenders overlapped is read from one atomic counter both stamp at the start and at the end of their work,
// so an overlap that is reported did happen; one that did not happen in a run is not reported, whatever the queue would allow.
// That an overlap is a violation rests on where the stamps are: each one is made while its contender holds its reservation.
// An execute function stamps once it runs, which is after its processor took its reservation, and around each call that runs a query,
// which releases and takes back its reservation inside the call, and a chunk callback stamps inside the callback.
// Each known-bad variant is therefore a model that is wrong about something every execution shows or that the matrix shows.
// What the overlap, thread and return comparisons catch of a queue depends on the schedule;
// that they report what they are there for is shown by ExecutionCheckControls, on executions written by hand.
//
// Assumptions: a test processor's queries are registered in the order EntityQuery, SecondQuery,
// and its requirements are added after it was initialized, so that the queue alone binds it to the game thread.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ProcessingQueueModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
/** Scenarios alternate between one that declares subsystems and is only compared with the matrix, and one that is executed too. */
constexpr int32 NumScenariosPerSeed = 24;
constexpr int32 MinProcessorsPerScenario = 5;
constexpr int32 MaxProcessorsPerScenario = 9;
constexpr int32 MaxQueriesPerProcessor = 2;
constexpr int32 NumArchetypes = 6;
constexpr int32 MinEntitiesPerArchetype = 8;
constexpr int32 MaxEntitiesPerArchetype = 40;
/** The smallest chunk an archetype can have, so that the entities of an archetype take several chunks. */
constexpr int32 ChunkMemorySize = 1024;
/**
 * Yields a processor makes between the two stamps of each stretch of work.
 * They widen the window in which a missing exclusion shows; no verdict depends on them.
 */
constexpr int32 NumYieldsPerStretch = 2;
/** What an execution is given before FExecutionWatchdog reports it as stalled. An execution takes milliseconds. */
constexpr double ExecutionTimeoutSeconds = 60.;
/** How long RunRunnerGateControl waits for a processor to start, and how long the processor it holds waits to be let go. */
constexpr double GateControlPatienceSeconds = ExecutionTimeoutSeconds / 4;
/** What RunRunnerGateControl gives the async runner to launch a task it should not, before it looks at what was launched. */
constexpr float GateControlSettleSeconds = 0.05f;
/** Executions RunNestedQueueControl makes: whether the game thread or a worker executes the inner queue's Run depends on the schedule. */
constexpr int32 NumNestedQueueExecutions = 32;

/**
 * The chances, in percent, of what a scenario rolls.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 RequirementPercent = 45;
constexpr int32 OptionalPercent = 30;
constexpr int32 WritePercent = 45;
constexpr int32 IndirectRequirementPercent = 12;
constexpr int32 SubsystemRequirementPercent = 30;
constexpr int32 CreationPercent = 25;
constexpr int32 ForcedToGameThreadPercent = 6;
constexpr int32 ParallelQueryPercent = 40;
constexpr int32 SecondQueryPercent = 40;
constexpr int32 AggregateRequirementsPercent = 35;
constexpr int32 InactivePercent = 12;
constexpr int32 SharedGroupPercent = 25;
constexpr int32 OrderedPercent = 60;
/** The share of executed scenarios whose first three processors of the ranking are ordered in a chain through an inactive one. */
constexpr int32 ChainThroughInactivePercent = 50;

/** One bit per element type the driver uses. */
using FElementMask = uint16;
constexpr FElementMask FloatMask = 1 << 0;
constexpr FElementMask IntMask = 1 << 1;
constexpr FElementMask BoolMask = 1 << 2;
constexpr FElementMask LargeMask = 1 << 3;
constexpr FElementMask TagAMask = 1 << 4;
constexpr FElementMask TagBMask = 1 << 5;
constexpr FElementMask ChunkIntMask = 1 << 6;
constexpr FElementMask SharedFloatMask = 1 << 7;
/** FTestSharedFragment_Int, which is game-thread-only. */
constexpr FElementMask SharedIntMask = 1 << 8;
constexpr FElementMask ConstSharedIntMask = 1 << 9;
constexpr int32 NumElements = 10;

constexpr FElementMask FragmentsMask = FloatMask | IntMask | BoolMask | LargeMask;
constexpr FElementMask TagsMask = TagAMask | TagBMask;
constexpr FElementMask SharedFragmentsMask = SharedFloatMask | SharedIntMask;
/** The elements a chunk callback reaches in the chunk it processes. */
constexpr FElementMask ChunkLocalMask = FragmentsMask | ChunkIntMask | ConstSharedIntMask;
/** The mutable shared fragment types whose writers are bound to the game thread. */
constexpr FElementMask GameThreadOnlyMask = SharedIntMask;

/** One bit per subsystem type of the suite the driver uses. */
using FSubsystemMask = uint8;
constexpr int32 NumSubsystems = 2;

inline const UScriptStruct* GetElementType(const FElementMask Element)
{
	switch (Element)
	{
	case FloatMask: return FTestFragment_Float::StaticStruct();
	case IntMask: return FTestFragment_Int::StaticStruct();
	case BoolMask: return FTestFragment_Bool::StaticStruct();
	case LargeMask: return FTestFragment_Large::StaticStruct();
	case TagAMask: return FTestTag_A::StaticStruct();
	case TagBMask: return FTestTag_B::StaticStruct();
	case ChunkIntMask: return FTestChunkFragment_Int::StaticStruct();
	case SharedFloatMask: return FTestSharedFragment_Float::StaticStruct();
	case SharedIntMask: return FTestSharedFragment_Int::StaticStruct();
	case ConstSharedIntMask: return FTestConstSharedFragment_Int::StaticStruct();
	default: return nullptr;
	}
}

inline FMassElementBitSet MakeComposition(const FElementMask Elements)
{
	FMassElementBitSet Composition;
	for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		const FElementMask Element = static_cast<FElementMask>(1 << ElementIndex);
		if (Elements & Element)
		{
			Composition.Add(TNotNull<const UScriptStruct*>(GetElementType(Element)));
		}
	}
	return Composition;
}

/** What a query declares. */
struct FQuerySpec
{
	/** Elements required with EMassFragmentPresence::All, Optional and None; no element is in two of them. */
	FElementMask RequiredAll = 0;
	FElementMask Optional = 0;
	FElementMask RequiredNone = 0;
	/**
	 * The elements of RequiredAll and Optional declared with EMassFragmentAccess::ReadWrite.
	 * The others that are not tags are declared ReadOnly.
	 */
	FElementMask ReadWrite = 0;
	/** Fragments declared with AddIndirectFragmentRequirement, each in one of the two. */
	FElementMask IndirectReadOnly = 0;
	FElementMask IndirectReadWrite = 0;
	/** Each subsystem in one of the two at most. */
	FSubsystemMask SubsystemsReadOnly = 0;
	FSubsystemMask SubsystemsReadWrite = 0;
	/** The compositions declared with AddCreatedArchetype. */
	TArray<FElementMask, TInlineAllocator<2>> Created;
	/** Declared with ForceGameThreadExecution. */
	bool bForcedToGameThread = false;
	/** The processor runs the query with ParallelForEachEntityChunk. */
	bool bParallel = false;
};

/** A name in ExecuteBefore or ExecuteAfter. */
struct FOrderName
{
	/** Whether Index is that of a processor class, and not that of a group. */
	bool bClass = false;
	int32 Index = INDEX_NONE;
};

/** What a processor declares. */
struct FProcessorSpec
{
	/** One or two. */
	TArray<FQuerySpec, TInlineAllocator<MaxQueriesPerProcessor>> Queries;
	/** The compositions declared in the processor's own entity creation requirements. */
	TArray<FElementMask, TInlineAllocator<2>> Created;
	bool bAggregateRequirements = false;
	bool bActive = true;
	/** The group the processor is in; several processors can be in one. */
	int32 Group = INDEX_NONE;
	TArray<FOrderName, TInlineAllocator<2>> ExecuteBefore;
	TArray<FOrderName, TInlineAllocator<2>> ExecuteAfter;
	/** Whether the execute function runs the queries last to first. */
	bool bQueriesRunInReverse = false;

	/** The processors with one query are of one class, the ones with two of another. */
	int32 GetClass() const
	{
		return Queries.Num() - 1;
	}
};

struct FScenario
{
	TArray<FProcessorSpec> Processors;
	/** Whether the driver executes the queue, and not only compares its matrix. */
	bool bExecuted = false;
};

/** A processor's execute function, or the chunk processing of one of its queries. */
struct FContender
{
	int32 Processor = INDEX_NONE;
	/** INDEX_NONE for the execute function. */
	int32 Query = INDEX_NONE;

	bool IsExecuteFunction() const
	{
		return Query == INDEX_NONE;
	}
};

enum class EExecutionMode : uint8
{
	/** Execute(), with the runner task. */
	Blocking,
	/** Execute() after SetRunInline(true). */
	BlockingInline,
	/** Execute_GetEventRef() with EBlockMainThread::No, then a wait for the returned event. */
	NonBlocking,
	MAX
};

/** @return the mode as the driver's messages name it */
inline const TCHAR* GetExecutionModeName(const EExecutionMode Mode)
{
	switch (Mode)
	{
	case EExecutionMode::Blocking:
		return TEXT("blocking");
	case EExecutionMode::BlockingInline:
		return TEXT("inline");
	case EExecutionMode::NonBlocking:
		return TEXT("non-blocking");
	default:
		checkf(false, TEXT("EExecutionMode %d has no name"), static_cast<int32>(Mode));
		return TEXT("unnamed");
	}
}

enum class EProcessingQueueModelVariant : uint8
{
	Reference,
	/** Known-bad: a subsystem's writer excludes its other writers and not its readers. */
	SubsystemReadersNotExcluded,
	/** Known-bad: readers of one mutable shared fragment type exclude each other. */
	SharedFragmentReadersExclusive,
	/** Known-bad: a mutable shared fragment's writer excludes nothing. */
	SharedFragmentWritersNotExclusive,
	/** Known-bad: an execute function is not taken to touch the shared fragments its processor's queries declare. */
	ExecuteFunctionWithoutSharedFragments,
	/** Known-bad: bAggregateRequirements changes nothing. */
	AggregationIgnored,
	/** Known-bad: creating entities of a composition does not exclude the queries that match it. */
	CreationDoesNotExcludeMatchingQueries,
	/** Known-bad: two contenders that create entities of one composition do not exclude each other. */
	CreatorsOfOneCompositionNotExclusive,
	/** Known-bad: a write through entity handles does not exclude the chunks that read or write the fragment type. */
	IndirectWriteDoesNotExcludeChunkAccess,
	/** Known-bad: a write in chunks does not exclude a read of the fragment type through entity handles. */
	ChunkWriteDoesNotExcludeIndirectRead,
	/** Known-bad: a write in chunks excludes the readers of the fragment type whatever the chunk. */
	ChunkConflictExclusiveEverywhere,
	/** Known-bad: an optional requirement is not access. */
	OptionalRequirementIsNotAccess,
	/** Known-bad: a processor finishes before the processors it is ordered after start. */
	OrderReversed,
	/** Known-bad: an inactive processor runs. */
	InactiveProcessorsRun,
	/** Known-bad: a query visits only the entities that have its optional elements too. */
	OptionalElementsRequiredToMatch,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(EProcessingQueueModelVariant::MAX);

struct FKnownBadVariant
{
	EProcessingQueueModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
/** In the mismatch of a pair of contenders the model takes to exclude each other and the queue's matrix does not. */
constexpr const TCHAR* ModelSaysExclusive = TEXT("the model says exclusive");
/** In the mismatch of a pair of contenders the queue's matrix marks exclusive and the model does not. */
constexpr const TCHAR* ModelSaysConcurrent = TEXT("the model says concurrent");
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EProcessingQueueModelVariant::SubsystemReadersNotExcluded, TEXT("whose subsystem writers do not exclude readers"), ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::SharedFragmentReadersExclusive, TEXT("whose shared fragment readers exclude each other"), ModelSaysExclusive },
	{ EProcessingQueueModelVariant::SharedFragmentWritersNotExclusive, TEXT("whose shared fragment writers exclude nothing"), ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::ExecuteFunctionWithoutSharedFragments, TEXT("whose execute functions touch no shared fragment")
		, ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::AggregationIgnored, TEXT("that ignores bAggregateRequirements"), ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::CreationDoesNotExcludeMatchingQueries, TEXT("whose entity creation does not exclude matching queries")
		, ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::CreatorsOfOneCompositionNotExclusive, TEXT("whose creators of one composition run concurrently")
		, ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::IndirectWriteDoesNotExcludeChunkAccess, TEXT("whose indirect writes do not exclude chunk access")
		, ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::ChunkWriteDoesNotExcludeIndirectRead, TEXT("whose chunk writes do not exclude indirect reads")
		, ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::ChunkConflictExclusiveEverywhere, TEXT("whose chunk writes exclude readers of any chunk"), ModelSaysExclusive },
	{ EProcessingQueueModelVariant::OptionalRequirementIsNotAccess, TEXT("whose optional requirements are not access"), ModelSaysConcurrent },
	{ EProcessingQueueModelVariant::OrderReversed, TEXT("that reverses the execution order"), TEXT("started before") },
	{ EProcessingQueueModelVariant::InactiveProcessorsRun, TEXT("whose inactive processors run"), TEXT("the model says it runs") },
	{ EProcessingQueueModelVariant::OptionalElementsRequiredToMatch, TEXT("whose queries need their optional elements to match")
		, TEXT("was visited") },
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

/** What a set of processors has to make of a queue, from what the processors declare. */
struct FProcessingQueueModel
{
	/** What a contender is taken to touch and to create. */
	struct FAccess
	{
		FElementMask ChunkReads = 0;
		FElementMask ChunkWrites = 0;
		FElementMask SharedReads = 0;
		FElementMask SharedWrites = 0;
		FElementMask IndirectReads = 0;
		FElementMask IndirectWrites = 0;
		FSubsystemMask SubsystemReads = 0;
		FSubsystemMask SubsystemWrites = 0;
		TArray<FElementMask, TInlineAllocator<4>> Created;

		void Add(const FAccess& Other)
		{
			ChunkReads |= Other.ChunkReads;
			ChunkWrites |= Other.ChunkWrites;
			SharedReads |= Other.SharedReads;
			SharedWrites |= Other.SharedWrites;
			IndirectReads |= Other.IndirectReads;
			IndirectWrites |= Other.IndirectWrites;
			SubsystemReads |= Other.SubsystemReads;
			SubsystemWrites |= Other.SubsystemWrites;
			for (const FElementMask Composition : Other.Created)
			{
				Created.AddUnique(Composition);
			}
		}
	};

	EProcessingQueueModelVariant Variant = EProcessingQueueModelVariant::Reference;

	/** @return whether the two contenders, of different processors, may never be active at the same time, whatever the chunks involved */
	bool AreExclusive(const FScenario& Scenario, const FContender A, const FContender B) const
	{
		check(A.Processor != B.Processor);
		const FAccess AccessOfA = GetAccess(Scenario.Processors[A.Processor], A.Query);
		const FAccess AccessOfB = GetAccess(Scenario.Processors[B.Processor], B.Query);

		const bool bReadersExcluded = Variant != EProcessingQueueModelVariant::SubsystemReadersNotExcluded;
		const FSubsystemMask WrittenAndRead = (AccessOfA.SubsystemWrites & AccessOfB.SubsystemReads)
			| (AccessOfB.SubsystemWrites & AccessOfA.SubsystemReads);
		if ((AccessOfA.SubsystemWrites & AccessOfB.SubsystemWrites) != 0 || (bReadersExcluded && WrittenAndRead != 0))
		{
			return true;
		}
		if (Variant != EProcessingQueueModelVariant::SharedFragmentWritersNotExclusive
			&& ((AccessOfA.SharedWrites & AccessOfB.SharedReads) | (AccessOfB.SharedWrites & AccessOfA.SharedReads)) != 0)
		{
			return true;
		}
		if (Variant == EProcessingQueueModelVariant::SharedFragmentReadersExclusive && (AccessOfA.SharedReads & AccessOfB.SharedReads) != 0)
		{
			return true;
		}

		if (Variant != EProcessingQueueModelVariant::CreatorsOfOneCompositionNotExclusive)
		{
			for (const FElementMask Composition : AccessOfA.Created)
			{
				if (AccessOfB.Created.Contains(Composition))
				{
					return true;
				}
			}
		}
		if (Variant != EProcessingQueueModelVariant::CreationDoesNotExcludeMatchingQueries
			&& (CreatesWhatQueryMatches(AccessOfA, Scenario, B) || CreatesWhatQueryMatches(AccessOfB, Scenario, A)))
		{
			return true;
		}
		if (A.IsExecuteFunction() || B.IsExecuteFunction())
		{
			return false;
		}

		FElementMask ExcludedByIndirectWriteOfA = AccessOfB.IndirectReads;
		FElementMask ExcludedByIndirectWriteOfB = AccessOfA.IndirectReads;
		if (Variant != EProcessingQueueModelVariant::IndirectWriteDoesNotExcludeChunkAccess)
		{
			ExcludedByIndirectWriteOfA |= AccessOfB.ChunkReads;
			ExcludedByIndirectWriteOfB |= AccessOfA.ChunkReads;
		}
		if (((AccessOfA.IndirectWrites & ExcludedByIndirectWriteOfA) | (AccessOfB.IndirectWrites & ExcludedByIndirectWriteOfB)) != 0)
		{
			return true;
		}
		if (Variant != EProcessingQueueModelVariant::ChunkWriteDoesNotExcludeIndirectRead
			&& ((AccessOfA.ChunkWrites & AccessOfB.IndirectReads) | (AccessOfB.ChunkWrites & AccessOfA.IndirectReads)) != 0)
		{
			return true;
		}
		return Variant == EProcessingQueueModelVariant::ChunkConflictExclusiveEverywhere && AreInConflictOnSharedChunks(Scenario, A, B);
	}

	/** @return whether the two queries, of different processors, may never process one chunk at the same time */
	bool AreInConflictOnSharedChunks(const FScenario& Scenario, const FContender A, const FContender B) const
	{
		check(A.Processor != B.Processor && !A.IsExecuteFunction() && !B.IsExecuteFunction());
		const FAccess AccessOfA = GetAccess(Scenario.Processors[A.Processor], A.Query);
		const FAccess AccessOfB = GetAccess(Scenario.Processors[B.Processor], B.Query);
		return ((AccessOfA.ChunkWrites & AccessOfB.ChunkReads) | (AccessOfB.ChunkWrites & AccessOfA.ChunkReads)) != 0;
	}

	/** @return whether the query finds the entities of the composition */
	static bool DoesMatch(const FQuerySpec& Query, const FElementMask Composition)
	{
		return (Composition & Query.RequiredAll) == Query.RequiredAll && (Composition & Query.RequiredNone) == 0;
	}

	/** @return whether the query visits the entities of the composition when its processor runs */
	bool DoesVisit(const FQuerySpec& Query, const FElementMask Composition) const
	{
		const FElementMask Needed = Variant == EProcessingQueueModelVariant::OptionalElementsRequiredToMatch ? Query.Optional : FElementMask(0);
		return DoesMatch(Query, Composition) && (Composition & Needed) == Needed;
	}

	bool DoesRun(const FProcessorSpec& Processor) const
	{
		return Processor.bActive || Variant == EProcessingQueueModelVariant::InactiveProcessorsRun;
	}

	/** @return whether the processor's execute function, and the chunks of the queries it does not run in parallel, run on the executing thread */
	static bool IsBoundToGameThread(const FProcessorSpec& Processor)
	{
		for (const FQuerySpec& Query : Processor.Queries)
		{
			if (Query.bForcedToGameThread || (Query.ReadWrite & GameThreadOnlyMask) != 0)
			{
				return true;
			}
		}
		return false;
	}

	/** @return per processor, one bit per processor it starts after: the ones named for it, and the ones those start after */
	TArray<uint32> GetProcessorsStartedAfter(const FScenario& Scenario) const
	{
		const int32 NumProcessors = Scenario.Processors.Num();
		TArray<uint32> StartsAfter;
		StartsAfter.SetNumZeroed(NumProcessors);
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			const FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			for (const FOrderName& Name : Processor.ExecuteAfter)
			{
				StartsAfter[ProcessorIndex] |= GetProcessorsNamed(Scenario, Name) & ~(1u << ProcessorIndex);
			}
			for (const FOrderName& Name : Processor.ExecuteBefore)
			{
				const uint32 Named = GetProcessorsNamed(Scenario, Name);
				for (int32 OtherIndex = 0; OtherIndex < NumProcessors; ++OtherIndex)
				{
					if (OtherIndex != ProcessorIndex && (Named & (1u << OtherIndex)) != 0)
					{
						StartsAfter[OtherIndex] |= 1u << ProcessorIndex;
					}
				}
			}
		}
		// transitive closure: a processor starts after everything the processors it starts after start after
		for (int32 MiddleIndex = 0; MiddleIndex < NumProcessors; ++MiddleIndex)
		{
			for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
			{
				if ((StartsAfter[ProcessorIndex] & (1u << MiddleIndex)) != 0)
				{
					StartsAfter[ProcessorIndex] |= StartsAfter[MiddleIndex];
				}
			}
		}
		return StartsAfter;
	}

	/** @return one bit per processor the name stands for */
	static uint32 GetProcessorsNamed(const FScenario& Scenario, const FOrderName& Name)
	{
		uint32 Named = 0;
		for (int32 ProcessorIndex = 0; ProcessorIndex < Scenario.Processors.Num(); ++ProcessorIndex)
		{
			const FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			if (Name.Index == (Name.bClass ? Processor.GetClass() : Processor.Group))
			{
				Named |= 1u << ProcessorIndex;
			}
		}
		return Named;
	}

private:
	FAccess GetAccessOfQuery(const FQuerySpec& Query) const
	{
		const bool bOptionalIsAccess = Variant != EProcessingQueueModelVariant::OptionalRequirementIsNotAccess;
		const FElementMask Declared = (Query.RequiredAll | (bOptionalIsAccess ? Query.Optional : FElementMask(0))) & ~TagsMask;
		const FElementMask Written = Declared & Query.ReadWrite;

		FAccess Access;
		Access.ChunkReads = Declared & ChunkLocalMask;
		Access.ChunkWrites = Written & ChunkLocalMask;
		Access.SharedReads = Declared & SharedFragmentsMask;
		Access.SharedWrites = Written & SharedFragmentsMask;
		Access.IndirectWrites = Query.IndirectReadWrite;
		Access.IndirectReads = Query.IndirectReadOnly | Query.IndirectReadWrite;
		Access.SubsystemWrites = Query.SubsystemsReadWrite;
		Access.SubsystemReads = Query.SubsystemsReadOnly | Query.SubsystemsReadWrite;
		Access.Created = Query.Created;
		return Access;
	}

	/** @param QueryIndex INDEX_NONE for the execute function */
	FAccess GetAccess(const FProcessorSpec& Processor, const int32 QueryIndex) const
	{
		FAccess OfExecuteFunction;
		OfExecuteFunction.Created = Processor.Created;
		FAccess OfAllQueries;
		for (const FQuerySpec& Query : Processor.Queries)
		{
			const FAccess OfQuery = GetAccessOfQuery(Query);
			OfAllQueries.Add(OfQuery);
			if (Variant != EProcessingQueueModelVariant::ExecuteFunctionWithoutSharedFragments)
			{
				OfExecuteFunction.SharedReads |= OfQuery.SharedReads;
				OfExecuteFunction.SharedWrites |= OfQuery.SharedWrites;
			}
		}

		FAccess Access = QueryIndex == INDEX_NONE ? OfExecuteFunction : GetAccessOfQuery(Processor.Queries[QueryIndex]);
		if (Processor.bAggregateRequirements && Variant != EProcessingQueueModelVariant::AggregationIgnored)
		{
			Access.Add(OfExecuteFunction);
			Access.Add(OfAllQueries);
			if (QueryIndex == INDEX_NONE)
			{
				// pinned: an execute function is taken to touch no fragment
				Access.ChunkReads = 0;
				Access.ChunkWrites = 0;
				Access.IndirectReads = 0;
				Access.IndirectWrites = 0;
			}
		}
		return Access;
	}

	/** @return whether Access creates a composition the contender's query matches; false for an execute function */
	static bool CreatesWhatQueryMatches(const FAccess& Access, const FScenario& Scenario, const FContender Contender)
	{
		if (Contender.IsExecuteFunction())
		{
			return false;
		}
		const FQuerySpec& Query = Scenario.Processors[Contender.Processor].Queries[Contender.Query];
		for (const FElementMask Composition : Access.Created)
		{
			if (DoesMatch(Query, Composition))
			{
				return true;
			}
		}
		return false;
	}
};

struct FProcessingQueueCoverage
{
	/**
	 * Per variant: the comparisons a model of that variant expects something else of than the reference model.
	 * Pairs of contenders for a variant the matrix shows, and for the others what the variant gets wrong of an execution:
	 * ordered pairs of processors that run, inactive processors, entities a query visits.
	 */
	int32 NumComparisonsVariantGetsWrong[NumVariants] = {};
	/**
	 * Pairs of contenders of executed scenarios that the model takes to exclude each other,
	 * both of processors that run with neither ordered after the other and not both bound to the game thread, and each with work to do.
	 */
	int32 NumExclusiveExecuteFunctions = 0;
	int32 NumExclusiveChunksAndExecuteFunction = 0;
	int32 NumExclusiveChunks = 0;
	/** Pairs of contenders like the ones above that can be active together. */
	int32 NumConcurrentContenders = 0;
	/**
	 * Pairs of queries of executed scenarios that are in conflict on the chunks of an archetype both match,
	 * that can otherwise be active together and whose processors run with neither ordered after the other.
	 */
	int32 NumConflictsOnSharedChunks = 0;
	/** Pairs of processors that run, one ordered after the other only through processors that are inactive. */
	int32 NumOrdersThroughInactiveProcessors = 0;
	/**
	 * Order names of processors that run in an executed scenario,
	 * that stand for a processor class with a processor that runs, and for a group with several processors that run.
	 */
	int32 NumOrderNamesOfClass = 0;
	int32 NumOrderNamesOfSharedGroup = 0;
	/** Processors that run in an executed scenario and are bound to the game thread by a write of a game-thread-only shared fragment alone. */
	int32 NumBoundToGameThreadBySharedFragment = 0;
	/** Processors that run in an executed scenario, are not bound to the game thread and have one that is ordered after them. */
	int32 NumOnGameThreadCriticalPath = 0;
	/** Queries of processors that run in an executed scenario, are run in parallel and match an archetype. */
	int32 NumParallelQueriesWithChunks = 0;
	/** Queries that processed several chunks of one archetype in one execution. */
	int32 NumQueriesOverSeveralChunks = 0;
	/** Processors with two queries that run them last to first in an executed scenario. */
	int32 NumProcessorsRunningQueriesInReverse = 0;
};

/** What the executions happened to do: depends on the schedule, so it is there for a debugging session and never asserted. */
struct FProcessingQueueObservations
{
	/** Pairs of stretches of work of two processors that were active at the same time. */
	int64 NumOverlapsOfConcurrentContenders = 0;
	/** Executions of a processor's execute function on another thread than the one that executed the queue. */
	int32 NumExecuteFunctionsOffExecutingThread = 0;
	int32 NumExecutions = 0;
};

struct FProcessingQueueRunResult
{
	/** The first comparison that failed; empty if none did. */
	FString Mismatch;
	FProcessingQueueCoverage Coverage;
	FProcessingQueueObservations Observations;
};

/** Something the scenarios of every seed have to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FProcessingQueueRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("executes execute functions that exclude each other")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumExclusiveExecuteFunctions > 0; } },
	{ TEXT("executes a query whose chunks exclude an execute function")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumExclusiveChunksAndExecuteFunction > 0; } },
	{ TEXT("executes queries whose chunks exclude each other")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumExclusiveChunks > 0; } },
	{ TEXT("executes contenders that can be active together")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumConcurrentContenders > 0; } },
	{ TEXT("executes queries in conflict on the chunks of an archetype both match")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumConflictsOnSharedChunks > 0; } },
	{ TEXT("orders a processor after another through an inactive one alone")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumOrdersThroughInactiveProcessors > 0; } },
	{ TEXT("orders a processor by a class name")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumOrderNamesOfClass > 0; } },
	{ TEXT("orders a processor by the name of a group of several")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumOrderNamesOfSharedGroup > 0; } },
	{ TEXT("binds a processor to the game thread by a shared fragment write alone")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumBoundToGameThreadBySharedFragment > 0; } },
	{ TEXT("orders a processor bound to the game thread after one that is not")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumOnGameThreadCriticalPath > 0; } },
	{ TEXT("runs a query in parallel over an archetype it matches")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumParallelQueriesWithChunks > 0; } },
	{ TEXT("runs a query over several chunks of one archetype")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumQueriesOverSeveralChunks > 0; } },
	{ TEXT("runs the queries of a processor last to first")
		, [](const FProcessingQueueRunResult& Result) { return Result.Coverage.NumProcessorsRunningQueriesInReverse > 0; } },
};

enum class EEventKind : uint8
{
	ExecuteBegin,
	/** The execute function is about to run a query. */
	QueryBegin,
	/** The query the execute function ran has returned. */
	QueryEnd,
	ExecuteEnd,
	ChunkBegin,
	ChunkEnd,
};

struct FEvent
{
	EEventKind Kind = EEventKind::ExecuteBegin;
	int8 Query = INDEX_NONE;
	int16 Processor = INDEX_NONE;
	/** Chunk events: the index of the handle of the chunk's first entity, which names the chunk while no entity moves. */
	int32 FirstEntityIndex = INDEX_NONE;
	uint32 ThreadId = 0;
};

/**
 * What the processors of one execution did, in the order they did it.
 * The position of an event is its time: the counter that hands out positions is the only clock,
 * so an event recorded after another one returned has the higher position.
 * A slot is written by the one thread that drew its position, and read once the execution and its tasks are done.
 */
struct FExecutionRecorder
{
	void Reset(const int32 Capacity, const int32 InNumVisitCounters)
	{
		Events.Reset();
		Events.SetNum(Capacity);
		NumRecorded.store(0);
		NumVisitsOfUnknownEntities.store(0);
		if (InNumVisitCounters != NumVisitCounters)
		{
			NumVisitCounters = InNumVisitCounters;
			Visits = MakeUnique<std::atomic<int32>[]>(NumVisitCounters);
		}
		for (int32 CounterIndex = 0; CounterIndex < NumVisitCounters; ++CounterIndex)
		{
			Visits[CounterIndex].store(0, std::memory_order_relaxed);
		}
	}

	void Record(const EEventKind Kind, const int32 Processor, const int32 Query, const int32 FirstEntityIndex = INDEX_NONE)
	{
		RecordOnThread(Kind, Processor, Query, FirstEntityIndex, FPlatformTLS::GetCurrentThreadId());
	}

	void RecordOnThread(const EEventKind Kind, const int32 Processor, const int32 Query, const int32 FirstEntityIndex, const uint32 ThreadId)
	{
		const int32 Position = NumRecorded.fetch_add(1);
		if (Position < Events.Num())
		{
			FEvent& Event = Events[Position];
			Event.Kind = Kind;
			Event.Query = static_cast<int8>(Query);
			Event.Processor = static_cast<int16>(Processor);
			Event.FirstEntityIndex = FirstEntityIndex;
			Event.ThreadId = ThreadId;
		}
	}

	TArray<FEvent> Events;
	std::atomic<int32> NumRecorded{ 0 };
	/** Per query of the scenario and per entity of the driver: the times a chunk callback of the query was given the entity. */
	TUniquePtr<std::atomic<int32>[]> Visits;
	int32 NumVisitCounters = 0;
	std::atomic<int32> NumVisitsOfUnknownEntities{ 0 };
};

/**
 * Ends the process with a fatal error that names the execution it was armed for, if it is not disarmed within ExecutionTimeoutSeconds.
 * A queue that stalls has its threads blocked for good, the one that executes it included, so no test of that thread can report it.
 */
class FExecutionWatchdog
{
public:
	FExecutionWatchdog()
		: Thread(TEXT("MassProcessingQueueModelWatchdog"), [this]() { Watch(); })
	{
	}

	~FExecutionWatchdog()
	{
		Stop.Notify();
		Thread.Join();
	}

	/** @param InExecution names the execution in the fatal error */
	void Arm(FString&& InExecution)
	{
		FScopeLock Lock(&CriticalSection);
		Execution = MoveTemp(InExecution);
		Deadline = UE::FMonotonicTimePoint::Now() + UE::FMonotonicTimeSpan::FromSeconds(ExecutionTimeoutSeconds);
	}

	void Disarm()
	{
		FScopeLock Lock(&CriticalSection);
		Execution.Reset();
	}

private:
	void Watch()
	{
		const UE::FMonotonicTimeSpan Timeout = UE::FMonotonicTimeSpan::FromSeconds(ExecutionTimeoutSeconds);
		UE::FMonotonicTimePoint NextCheck = UE::FMonotonicTimePoint::Now() + Timeout;
		while (!Stop.WaitUntil(NextCheck))
		{
			FScopeLock Lock(&CriticalSection);
			const UE::FMonotonicTimePoint Now = UE::FMonotonicTimePoint::Now();
			const bool bArmed = !Execution.IsEmpty();
			// a thread held in a debugger is not a stalled queue
			if (bArmed && Now >= Deadline && !FPlatformMisc::IsDebuggerPresent())
			{
				LowLevelFatalError(TEXT("The processing queue did not finish an execution in %.0f seconds: %s"), ExecutionTimeoutSeconds, *Execution);
			}
			// Arm does not wake this thread: an execution armed from here on has its deadline no earlier than Now + Timeout
			NextCheck = bArmed && Deadline > Now ? Deadline : Now + Timeout;
		}
	}

	FCriticalSection CriticalSection;
	/** Empty while disarmed. */
	FString Execution;
	/** When the armed execution is reported. Read only while armed. */
	UE::FMonotonicTimePoint Deadline;
	UE::FManualResetEvent Stop;
	/** Last, so that it starts once the members it reads are constructed. */
	FThread Thread;
};

/** The part of the driver that does not depend on the suite's types: the scenarios, the model and the checks of an execution. */
struct FProcessingQueueDriverBase
{
	FProcessingQueueDriverBase(const TSharedRef<FMassEntityManager>& InEntityManager, const int32 InSeed, const EProcessingQueueModelVariant Variant)
		: EntityManager(InEntityManager)
		, Stream(InSeed)
		, Seed(InSeed)
	{
		Model.Variant = Variant;
		CreateEntities();
	}

protected:
	/** A stretch of work between two events of one execution. */
	struct FStretch
	{
		int32 Begin = INDEX_NONE;
		int32 End = INDEX_NONE;
		/** Chunk callbacks only. */
		int32 FirstEntityIndex = INDEX_NONE;

		bool Overlaps(const FStretch& Other) const
		{
			return Begin < Other.End && Other.Begin < End;
		}
	};

	bool Roll(const int32 Percent)
	{
		return Stream.RandRange(0, 99) < Percent;
	}

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	/** Keeps the first failure. */
	void Fail(const FString& What)
	{
		if (!HasFailed())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, scenario %d: %s"), Seed, ScenarioIndex, *What);
		}
	}

	static FString Describe(const FContender Contender)
	{
		return Contender.IsExecuteFunction() ? FString::Printf(TEXT("the execute function of processor %d"), Contender.Processor)
			: FString::Printf(TEXT("the chunks of query %d of processor %d"), Contender.Query, Contender.Processor);
	}

	/** @return a composition with a fragment at least, so that every archetype has an element a query can require */
	FElementMask RollComposition()
	{
		FElementMask Composition = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Composition |= Roll(50) ? static_cast<FElementMask>(1 << ElementIndex) : FElementMask(0);
		}
		if ((Composition & FragmentsMask) == 0)
		{
			Composition |= static_cast<FElementMask>(1 << Stream.RandRange(0, 3));
		}
		return Composition;
	}

	void CreateEntities()
	{
		FMassArchetypeCreationParams CreationParams;
		CreationParams.ChunkMemorySize = ChunkMemorySize;
		// one value of each shared fragment type, so that chunks of several archetypes reference the same value
		const FSharedStruct SharedFloat = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Float>(1.f);
		const FSharedStruct SharedInt = EntityManager->GetOrCreateSharedFragment<FTestSharedFragment_Int>(1);
		const FConstSharedStruct ConstSharedInt = EntityManager->GetOrCreateConstSharedFragment<FTestConstSharedFragment_Int>(1);

		while (Compositions.Num() < NumArchetypes)
		{
			const FElementMask Composition = RollComposition();
			if (Compositions.Contains(Composition))
			{
				continue;
			}
			Compositions.Add(Composition);

			FMassArchetypeSharedFragmentValues SharedValues;
			if (Composition & SharedFloatMask)
			{
				SharedValues.Add(SharedFloat);
			}
			if (Composition & SharedIntMask)
			{
				SharedValues.Add(SharedInt);
			}
			if (Composition & ConstSharedIntMask)
			{
				SharedValues.Add(ConstSharedInt);
			}
			SharedValues.Sort();

			// created with the shared fragment types, since the archetype that entity creation derives for shared fragment values
			// from one that lacks the types does not take that archetype's chunk size
			const FMassArchetypeHandle Archetype = EntityManager->CreateArchetype(MakeComposition(Composition), CreationParams);
			TArray<FMassEntityHandle> Created;
			EntityManager->BatchCreateEntities(Archetype, SharedValues, Stream.RandRange(MinEntitiesPerArchetype, MaxEntitiesPerArchetype), Created);
			for (const FMassEntityHandle Handle : Created)
			{
				EntityOrdinals.Add(Handle.Index, Entities.Num());
				Entities.Add(Handle);
				EntityCompositions.Add(Composition);
			}
		}
	}

	void DestroyEntities()
	{
		EntityManager->BatchDestroyEntities(Entities);
		for (const FMassEntityHandle Handle : Entities)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("entity %s is left after the cleanup destroyed every entity"), *Handle.DebugGetDescription()));
			}
		}
	}

	/** @return a composition entities are declared to be created with: mostly one of a few the archetypes have, so that creators meet */
	FElementMask RollCreatedComposition()
	{
		return Roll(75) ? Compositions[Stream.RandRange(0, 1)] : RollComposition();
	}

	FQuerySpec RollQuery(const bool bWithSubsystems, const bool bCanCreate)
	{
		FQuerySpec Query;
		// most requirements agree with one archetype, so that most queries match one
		const FElementMask Anchor = Compositions[Stream.RandRange(0, NumArchetypes - 1)];
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const FElementMask Element = static_cast<FElementMask>(1 << ElementIndex);
			if (!Roll(RequirementPercent))
			{
				continue;
			}
			const bool bInAnchor = (Anchor & Element) != 0;
			if (Element & TagsMask)
			{
				(bInAnchor ? Query.RequiredAll : Query.RequiredNone) |= Element;
				continue;
			}
			if (!bInAnchor && Roll(50))
			{
				Query.RequiredNone |= Element;
				continue;
			}
			(bInAnchor && !Roll(OptionalPercent) ? Query.RequiredAll : Query.Optional) |= Element;
			// a const shared fragment cannot be declared ReadWrite
			if (Element != ConstSharedIntMask && Roll(WritePercent))
			{
				Query.ReadWrite |= Element;
			}
		}
		if (Query.RequiredAll == 0)
		{
			// a query needs a positive requirement: with optional ones alone it would match by any of them
			const FElementMask AnchorFragments = Anchor & FragmentsMask;
			const FElementMask Fragment = AnchorFragments & static_cast<FElementMask>(~AnchorFragments + 1);
			Query.RequiredAll |= Fragment;
			Query.Optional &= ~Fragment;
		}

		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const FElementMask Element = static_cast<FElementMask>(1 << ElementIndex);
			if ((Element & FragmentsMask) != 0 && Roll(IndirectRequirementPercent))
			{
				(Roll(50) ? Query.IndirectReadWrite : Query.IndirectReadOnly) |= Element;
			}
		}
		for (int32 SubsystemIndex = 0; bWithSubsystems && SubsystemIndex < NumSubsystems; ++SubsystemIndex)
		{
			if (Roll(SubsystemRequirementPercent))
			{
				(Roll(50) ? Query.SubsystemsReadWrite : Query.SubsystemsReadOnly) |= static_cast<FSubsystemMask>(1 << SubsystemIndex);
			}
		}
		if (bCanCreate && Roll(CreationPercent))
		{
			Query.Created.Add(RollCreatedComposition());
		}
		Query.bForcedToGameThread = Roll(ForcedToGameThreadPercent);
		// ParallelForEachEntityChunk runs a query that writes a shared fragment like ForEachEntityChunk does
		Query.bParallel = (Query.ReadWrite & SharedFragmentsMask) == 0 && Roll(ParallelQueryPercent);
		return Query;
	}

	FScenario RollScenario(const bool bExecuted)
	{
		FScenario Scenario;
		Scenario.bExecuted = bExecuted;
		const int32 NumProcessors = Stream.RandRange(MinProcessorsPerScenario, MaxProcessorsPerScenario);
		Scenario.Processors.SetNum(NumProcessors);

		// the processors are ordered along a random ranking, so that the names they are given make no cycle
		TArray<int32> Rank;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			Rank.Add(ProcessorIndex);
		}
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			Rank.Swap(ProcessorIndex, Stream.RandRange(ProcessorIndex, NumProcessors - 1));
		}

		// the first three of the ranking can make a chain through the second, which is inactive
		static_assert(MinProcessorsPerScenario >= 3);
		const bool bChained = bExecuted && Roll(ChainThroughInactivePercent);
		int32 Chain[3] = {};
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			if (Rank[ProcessorIndex] < 3)
			{
				Chain[Rank[ProcessorIndex]] = ProcessorIndex;
			}
		}
		auto IsInChain = [bChained, &Chain](const int32 ProcessorIndex)
			{
				return bChained && (ProcessorIndex == Chain[0] || ProcessorIndex == Chain[1] || ProcessorIndex == Chain[2]);
			};

		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			Processor.bAggregateRequirements = Roll(AggregateRequirementsPercent);
			// the queue does not aggregate entity creation requirements, see "Not covered" at the top of the file:
			// a processor with bAggregateRequirements declares none
			const bool bCanCreate = !Processor.bAggregateRequirements;
			const int32 NumQueries = Roll(SecondQueryPercent) ? 2 : 1;
			for (int32 QueryIndex = 0; QueryIndex < NumQueries; ++QueryIndex)
			{
				Processor.Queries.Add(RollQuery(/*bWithSubsystems=*/!bExecuted, bCanCreate));
			}
			if (bCanCreate && Roll(CreationPercent))
			{
				Processor.Created.Add(RollCreatedComposition());
			}
			Processor.bActive = !Roll(InactivePercent);
			Processor.bQueriesRunInReverse = Roll(50);
			// a processor of the chain keeps a group to itself, so that the chain's names stand for nothing else
			const int32 GroupMate = ProcessorIndex > 0 && Roll(SharedGroupPercent) ? Stream.RandRange(0, ProcessorIndex - 1) : ProcessorIndex;
			Processor.Group = IsInChain(ProcessorIndex) || IsInChain(GroupMate) ? ProcessorIndex : Scenario.Processors[GroupMate].Group;
		}
		if (bChained)
		{
			Scenario.Processors[Chain[0]].bActive = true;
			Scenario.Processors[Chain[1]].bActive = false;
			Scenario.Processors[Chain[2]].bActive = true;
			Scenario.Processors[Chain[1]].ExecuteAfter.Add(FOrderName{ false, Scenario.Processors[Chain[0]].Group });
			Scenario.Processors[Chain[2]].ExecuteAfter.Add(FOrderName{ false, Scenario.Processors[Chain[1]].Group });
			// half of the chains end in a processor bound to the game thread, which puts the first on the path to it
			Scenario.Processors[Chain[2]].Queries[0].bForcedToGameThread |= Roll(50);
		}
		for (FProcessorSpec& Processor : Scenario.Processors)
		{
			// the queue runs every chunk of a query run in parallel in a worker task, and for a processor bound to the game thread
			// a chunk that had to wait for another asserts there that it is on the game thread: such a processor runs no query in parallel
			for (FQuerySpec& Query : Processor.Queries)
			{
				Query.bParallel &= !FProcessingQueueModel::IsBoundToGameThread(Processor);
			}
		}

		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			if (!Roll(OrderedPercent))
			{
				continue;
			}
			// the first and the last of the ranking can be ordered against a whole class
			const bool bAtEndOfRanking = Rank[ProcessorIndex] == 0 || Rank[ProcessorIndex] == NumProcessors - 1;
			FOrderName Name;
			Name.bClass = Roll(bAtEndOfRanking ? 50 : 10);
			Name.Index = Name.bClass ? Stream.RandRange(0, MaxQueriesPerProcessor - 1)
				: Scenario.Processors[Stream.RandRange(0, NumProcessors - 1)].Group;

			const uint32 Named = FProcessingQueueModel::GetProcessorsNamed(Scenario, Name) & ~(1u << ProcessorIndex);
			int32 NumRankedBefore = 0;
			int32 NumRankedAfter = 0;
			int32 NumNamedThatRun = 0;
			for (int32 OtherIndex = 0; OtherIndex < NumProcessors; ++OtherIndex)
			{
				if ((Named & (1u << OtherIndex)) != 0)
				{
					++(Rank[OtherIndex] < Rank[ProcessorIndex] ? NumRankedBefore : NumRankedAfter);
					NumNamedThatRun += Scenario.Processors[OtherIndex].bActive ? 1 : 0;
				}
			}
			// a name that stands for processors on both sides of this one in the ranking would make a cycle
			if ((NumRankedBefore == 0) == (NumRankedAfter == 0))
			{
				continue;
			}
			(NumRankedAfter == 0 ? Scenario.Processors[ProcessorIndex].ExecuteAfter : Scenario.Processors[ProcessorIndex].ExecuteBefore).Add(Name);
			// the order of two processors is compared when both run
			if (bExecuted && Model.Variant == EProcessingQueueModelVariant::Reference && Scenario.Processors[ProcessorIndex].bActive)
			{
				Result.Coverage.NumOrderNamesOfClass += Name.bClass && NumNamedThatRun > 0 ? 1 : 0;
				Result.Coverage.NumOrderNamesOfSharedGroup += !Name.bClass && NumNamedThatRun > 1 ? 1 : 0;
			}
		}
		return Scenario;
	}

	/** Calls Function with every pair of contenders of two different processors, each pair once. */
	template<typename TFunction>
	static void ForEachContenderPair(const FScenario& Scenario, TFunction&& Function)
	{
		for (int32 IndexOfA = 0; IndexOfA < Scenario.Processors.Num(); ++IndexOfA)
		{
			for (int32 IndexOfB = IndexOfA + 1; IndexOfB < Scenario.Processors.Num(); ++IndexOfB)
			{
				for (int32 QueryOfA = INDEX_NONE; QueryOfA < Scenario.Processors[IndexOfA].Queries.Num(); ++QueryOfA)
				{
					for (int32 QueryOfB = INDEX_NONE; QueryOfB < Scenario.Processors[IndexOfB].Queries.Num(); ++QueryOfB)
					{
						Function(FContender{ IndexOfA, QueryOfA }, FContender{ IndexOfB, QueryOfB });
					}
				}
			}
		}
	}

	/** @return whether an entity of the driver has a composition both queries match */
	bool MatchOneArchetype(const FQuerySpec& QueryOfA, const FQuerySpec& QueryOfB) const
	{
		for (const FElementMask Composition : Compositions)
		{
			if (FProcessingQueueModel::DoesMatch(QueryOfA, Composition) && FProcessingQueueModel::DoesMatch(QueryOfB, Composition))
			{
				return true;
			}
		}
		return false;
	}

	/** @return whether the contender is an execute function, or a query that matches an archetype of the driver */
	bool HasWork(const FScenario& Scenario, const FContender Contender) const
	{
		if (Contender.IsExecuteFunction())
		{
			return true;
		}
		const FQuerySpec& Query = Scenario.Processors[Contender.Processor].Queries[Contender.Query];
		return Compositions.ContainsByPredicate([&Query](const FElementMask Composition)
			{
				return FProcessingQueueModel::DoesMatch(Query, Composition);
			});
	}

	/** What the scenario reaches, whatever the schedule of its executions; called for the reference variant. */
	void RecordCoverage(const FScenario& Scenario)
	{
		FProcessingQueueCoverage& Coverage = Result.Coverage;
		const int32 NumProcessors = Scenario.Processors.Num();
		const TArray<uint32> StartsAfter = Model.GetProcessorsStartedAfter(Scenario);

		ForEachContenderPair(Scenario, [this, &Scenario, &Coverage, &StartsAfter](const FContender A, const FContender B)
			{
				const bool bExclusive = Model.AreExclusive(Scenario, A, B);
				for (const FKnownBadVariant& KnownBad : KnownBadVariants)
				{
					FProcessingQueueModel ModelOfVariant;
					ModelOfVariant.Variant = KnownBad.Variant;
					Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(KnownBad.Variant)]
						+= ModelOfVariant.AreExclusive(Scenario, A, B) != bExclusive ? 1 : 0;
				}

				const FProcessorSpec& ProcessorOfA = Scenario.Processors[A.Processor];
				const FProcessorSpec& ProcessorOfB = Scenario.Processors[B.Processor];
				if (!Scenario.bExecuted || !ProcessorOfA.bActive || !ProcessorOfB.bActive)
				{
					return;
				}
				const bool bOrdered = ((StartsAfter[A.Processor] >> B.Processor) & 1) != 0 || ((StartsAfter[B.Processor] >> A.Processor) & 1) != 0;
				// a pair that is ordered, one of whose queries has no chunk to process, or that is bound to one thread
				// cannot overlap whatever the queue does
				const bool bOnOneThread = FProcessingQueueModel::IsBoundToGameThread(ProcessorOfA)
					&& FProcessingQueueModel::IsBoundToGameThread(ProcessorOfB);
				if (bOrdered || bOnOneThread || !HasWork(Scenario, A) || !HasWork(Scenario, B))
				{
					return;
				}
				if (bExclusive)
				{
					const int32 NumExecuteFunctions = (A.IsExecuteFunction() ? 1 : 0) + (B.IsExecuteFunction() ? 1 : 0);
					++(NumExecuteFunctions == 2 ? Coverage.NumExclusiveExecuteFunctions
						: NumExecuteFunctions == 1 ? Coverage.NumExclusiveChunksAndExecuteFunction : Coverage.NumExclusiveChunks);
				}
				else
				{
					++Coverage.NumConcurrentContenders;
					if (!A.IsExecuteFunction() && !B.IsExecuteFunction() && Model.AreInConflictOnSharedChunks(Scenario, A, B)
						&& MatchOneArchetype(ProcessorOfA.Queries[A.Query], ProcessorOfB.Queries[B.Query]))
					{
						++Coverage.NumConflictsOnSharedChunks;
					}
				}
			});

		if (!Scenario.bExecuted)
		{
			return;
		}

		// the order that holds without the inactive processors: the direct edges between active processors, closed over active processors
		TArray<uint32> StartsAfterActiveOnly;
		{
			FScenario WithoutInactive = Scenario;
			uint32 Inactive = 0;
			for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
			{
				if (!Scenario.Processors[ProcessorIndex].bActive)
				{
					Inactive |= 1u << ProcessorIndex;
					// a group and a class no processor is in
					WithoutInactive.Processors[ProcessorIndex].Group = INDEX_NONE;
					WithoutInactive.Processors[ProcessorIndex].Queries.SetNum(MaxQueriesPerProcessor + 1);
					WithoutInactive.Processors[ProcessorIndex].ExecuteBefore.Reset();
					WithoutInactive.Processors[ProcessorIndex].ExecuteAfter.Reset();
				}
			}
			StartsAfterActiveOnly = Model.GetProcessorsStartedAfter(WithoutInactive);
		}

		uint32 BoundToGameThread = 0;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			const FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			BoundToGameThread |= Processor.bActive && FProcessingQueueModel::IsBoundToGameThread(Processor) ? 1u << ProcessorIndex : 0;
		}
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			const FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			if (!Processor.bActive)
			{
				++Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(EProcessingQueueModelVariant::InactiveProcessorsRun)];
				continue;
			}
			bool bForced = false;
			for (const FQuerySpec& Query : Processor.Queries)
			{
				bForced |= Query.bForcedToGameThread;
				bool bMatchesAnArchetype = false;
				for (int32 EntityIndex = 0; EntityIndex < Entities.Num(); ++EntityIndex)
				{
					const bool bMatches = FProcessingQueueModel::DoesMatch(Query, EntityCompositions[EntityIndex]);
					bMatchesAnArchetype |= bMatches;
					Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(EProcessingQueueModelVariant::OptionalElementsRequiredToMatch)]
						+= bMatches && (EntityCompositions[EntityIndex] & Query.Optional) != Query.Optional ? 1 : 0;
				}
				Coverage.NumParallelQueriesWithChunks += Query.bParallel && bMatchesAnArchetype ? 1 : 0;
			}
			const bool bBound = ((BoundToGameThread >> ProcessorIndex) & 1) != 0;
			Coverage.NumBoundToGameThreadBySharedFragment += bBound && !bForced ? 1 : 0;
			Coverage.NumProcessorsRunningQueriesInReverse += Processor.Queries.Num() > 1 && Processor.bQueriesRunInReverse ? 1 : 0;

			bool bOnCriticalPath = false;
			for (int32 OtherIndex = 0; OtherIndex < NumProcessors; ++OtherIndex)
			{
				if (!Scenario.Processors[OtherIndex].bActive || ((StartsAfter[OtherIndex] >> ProcessorIndex) & 1) == 0)
				{
					continue;
				}
				++Coverage.NumComparisonsVariantGetsWrong[static_cast<int32>(EProcessingQueueModelVariant::OrderReversed)];
				Coverage.NumOrdersThroughInactiveProcessors += ((StartsAfterActiveOnly[OtherIndex] >> ProcessorIndex) & 1) == 0 ? 1 : 0;
				bOnCriticalPath |= ((BoundToGameThread >> OtherIndex) & 1) != 0;
			}
			Coverage.NumOnGameThreadCriticalPath += bOnCriticalPath && !bBound ? 1 : 0;
		}
	}

	/** @return the position, among the queries of the scenario, of a processor's first query */
	static TArray<int32> GetFirstQueryOrdinals(const FScenario& Scenario)
	{
		TArray<int32> FirstQueryOrdinals;
		int32 NumQueries = 0;
		for (const FProcessorSpec& Processor : Scenario.Processors)
		{
			FirstQueryOrdinals.Add(NumQueries);
			NumQueries += Processor.Queries.Num();
		}
		FirstQueryOrdinals.Add(NumQueries);
		return FirstQueryOrdinals;
	}

	void PrepareRecorder(const FScenario& Scenario)
	{
		FirstQueryOrdinals = GetFirstQueryOrdinals(Scenario);
		const int32 NumQueries = FirstQueryOrdinals.Last();
		// a chunk has an entity at least, and a query is given a chunk once
		const int32 MaxEvents = 2 * Scenario.Processors.Num() * (1 + MaxQueriesPerProcessor) + 2 * NumQueries * Entities.Num();
		Recorder.Reset(MaxEvents, NumQueries * Entities.Num());
	}

	/** Called by a processor's execute function between two of its events. */
	static void Stall()
	{
		for (int32 YieldIndex = 0; YieldIndex < NumYieldsPerStretch; ++YieldIndex)
		{
			FPlatformProcess::YieldThread();
		}
	}

	/** The chunk callback of every query: runs on any thread, several at a time. */
	void OnChunk(const int32 ProcessorIndex, const int32 QueryIndex, const FMassExecutionContext& Context)
	{
		const TConstArrayView<FMassEntityHandle> ChunkEntities = Context.GetEntities();
		const int32 FirstEntityIndex = ChunkEntities.Num() > 0 ? ChunkEntities[0].Index : INDEX_NONE;
		Recorder.Record(EEventKind::ChunkBegin, ProcessorIndex, QueryIndex, FirstEntityIndex);
		const int32 FirstCounter = (FirstQueryOrdinals[ProcessorIndex] + QueryIndex) * Entities.Num();
		for (const FMassEntityHandle Handle : ChunkEntities)
		{
			// the map is not changed while a queue executes
			if (const int32* Ordinal = EntityOrdinals.Find(Handle.Index))
			{
				Recorder.Visits[FirstCounter + *Ordinal].fetch_add(1, std::memory_order_relaxed);
			}
			else
			{
				Recorder.NumVisitsOfUnknownEntities.fetch_add(1, std::memory_order_relaxed);
			}
		}
		Stall();
		Recorder.Record(EEventKind::ChunkEnd, ProcessorIndex, QueryIndex, FirstEntityIndex);
	}

	/**
	 * Compares what the processors recorded in one execution with the model.
	 * @param ExecutingThreadId the thread that executed the queue
	 * @param NumEventsAtReturn the events recorded when the executing call returned
	 */
	void CheckExecution(const FScenario& Scenario, const EExecutionMode Mode, const uint32 ExecutingThreadId, const int32 NumEventsAtReturn)
	{
		struct FProcessorRun
		{
			int32 NumBegins = 0;
			int32 NumEnds = 0;
			int32 Begin = INDEX_NONE;
			int32 End = INDEX_NONE;
			/** The execute function, outside of the processor's queries. */
			TArray<FStretch, TInlineAllocator<MaxQueriesPerProcessor + 1>> Stretches;
			int32 OpenStretch = INDEX_NONE;
		};

		const int32 NumProcessors = Scenario.Processors.Num();
		const int32 NumQueries = FirstQueryOrdinals.Last();
		const int32 NumEvents = Recorder.NumRecorded.load();
		const TCHAR* const ModeName = GetExecutionModeName(Mode);
		auto FailExecution = [this, ModeName](const FString& What)
			{
				Fail(FString::Printf(TEXT("%s execution: %s"), ModeName, *What));
			};

		if (NumEvents > Recorder.Events.Num())
		{
			FailExecution(FString::Printf(TEXT("%d events were recorded, more than every processor and chunk running once makes"), NumEvents));
			return;
		}
		if (Recorder.NumVisitsOfUnknownEntities.load() > 0)
		{
			FailExecution(TEXT("a query was given an entity the driver did not create"));
			return;
		}

		TArray<FProcessorRun> Runs;
		Runs.SetNum(NumProcessors);
		/** Per query of the scenario: its chunk callbacks. */
		TArray<TArray<FStretch>> ChunkStretches;
		ChunkStretches.SetNum(NumQueries);
		FString ThreadMismatch;
		bool bMalformed = false;
		for (int32 Position = 0; Position < NumEvents; ++Position)
		{
			const FEvent& Event = Recorder.Events[Position];
			const FProcessorSpec& Processor = Scenario.Processors[Event.Processor];
			FProcessorRun& Run = Runs[Event.Processor];
			const bool bIsChunkEvent = Event.Kind == EEventKind::ChunkBegin || Event.Kind == EEventKind::ChunkEnd;
			const bool bRunsOnExecutingThread = (Mode == EExecutionMode::BlockingInline || FProcessingQueueModel::IsBoundToGameThread(Processor))
				&& !(bIsChunkEvent && Processor.Queries[Event.Query].bParallel);
			if (bRunsOnExecutingThread && Event.ThreadId != ExecutingThreadId && ThreadMismatch.IsEmpty())
			{
				ThreadMismatch = FString::Printf(TEXT("%s ran on another thread than the one executing the queue, the model says on that thread")
					, *Describe(FContender{ Event.Processor, bIsChunkEvent ? Event.Query : INDEX_NONE }));
			}
			if (Mode != EExecutionMode::BlockingInline && Event.Kind == EEventKind::ExecuteBegin && Event.ThreadId != ExecutingThreadId)
			{
				++Result.Observations.NumExecuteFunctionsOffExecutingThread;
			}

			switch (Event.Kind)
			{
			case EEventKind::ExecuteBegin:
			case EEventKind::QueryEnd:
				if (Event.Kind == EEventKind::ExecuteBegin)
				{
					++Run.NumBegins;
					Run.Begin = Position;
				}
				bMalformed |= Run.OpenStretch != INDEX_NONE;
				Run.OpenStretch = Position;
				break;
			case EEventKind::ExecuteEnd:
			case EEventKind::QueryBegin:
				if (Event.Kind == EEventKind::ExecuteEnd)
				{
					++Run.NumEnds;
					Run.End = Position;
				}
				bMalformed |= Run.OpenStretch == INDEX_NONE;
				Run.Stretches.Add(FStretch{ Run.OpenStretch, Position });
				Run.OpenStretch = INDEX_NONE;
				break;
			case EEventKind::ChunkBegin:
				ChunkStretches[FirstQueryOrdinals[Event.Processor] + Event.Query].Add(FStretch{ Position, INDEX_NONE, Event.FirstEntityIndex });
				break;
			case EEventKind::ChunkEnd:
			{
				FStretch* Open = ChunkStretches[FirstQueryOrdinals[Event.Processor] + Event.Query].FindByPredicate([&Event](const FStretch& Stretch)
					{
						return Stretch.End == INDEX_NONE && Stretch.FirstEntityIndex == Event.FirstEntityIndex;
					});
				bMalformed |= Open == nullptr;
				if (Open)
				{
					Open->End = Position;
				}
				break;
			}
			}
		}
		for (const FProcessorRun& Run : Runs)
		{
			bMalformed |= Run.OpenStretch != INDEX_NONE;
		}
		for (const TArray<FStretch>& Stretches : ChunkStretches)
		{
			for (const FStretch& Stretch : Stretches)
			{
				bMalformed |= Stretch.End == INDEX_NONE;
			}
		}

		// how often each processor ran comes first: a processor that ran twice makes events that do not pair up
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			const bool bRuns = Model.DoesRun(Scenario.Processors[ProcessorIndex]);
			if (Runs[ProcessorIndex].NumBegins != (bRuns ? 1 : 0) || Runs[ProcessorIndex].NumEnds != (bRuns ? 1 : 0))
			{
				FailExecution(FString::Printf(TEXT("processor %d began %d times and ended %d times, the model says it %s"), ProcessorIndex
					, Runs[ProcessorIndex].NumBegins, Runs[ProcessorIndex].NumEnds, bRuns ? TEXT("runs once") : TEXT("does not run")));
				return;
			}
		}
		if (bMalformed)
		{
			FailExecution(TEXT("the recorded events do not pair up"));
			return;
		}

		const TArray<uint32> StartsAfter = Model.GetProcessorsStartedAfter(Scenario);
		const bool bReversed = Model.Variant == EProcessingQueueModelVariant::OrderReversed;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			for (int32 EarlierIndex = 0; EarlierIndex < NumProcessors; ++EarlierIndex)
			{
				const bool bOrdered = ((StartsAfter[ProcessorIndex] >> EarlierIndex) & 1) != 0;
				if (!bOrdered || Runs[ProcessorIndex].NumBegins == 0 || Runs[EarlierIndex].NumBegins == 0)
				{
					continue;
				}
				const int32 First = bReversed ? ProcessorIndex : EarlierIndex;
				const int32 Second = bReversed ? EarlierIndex : ProcessorIndex;
				if (Runs[Second].Begin < Runs[First].End)
				{
					FailExecution(FString::Printf(TEXT("processor %d started before processor %d finished, the model says after"), Second, First));
					return;
				}
			}
		}

		if (!ThreadMismatch.IsEmpty())
		{
			FailExecution(ThreadMismatch);
			return;
		}

		if (Mode == EExecutionMode::NonBlocking)
		{
			for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
			{
				// an inactive processor holds back the return like one that runs
				if (!FProcessingQueueModel::IsBoundToGameThread(Scenario.Processors[ProcessorIndex]))
				{
					continue;
				}
				for (int32 NeededIndex = 0; NeededIndex < NumProcessors; ++NeededIndex)
				{
					const bool bNeeded = NeededIndex == ProcessorIndex || ((StartsAfter[ProcessorIndex] >> NeededIndex) & 1) != 0;
					if (bNeeded && Runs[NeededIndex].NumBegins > 0 && Runs[NeededIndex].End >= NumEventsAtReturn)
					{
						FailExecution(FString::Printf(TEXT("processor %d had not finished when the call returned, the model says it has:")
							TEXT(" processor %d is bound to the calling thread"), NeededIndex, ProcessorIndex));
						return;
					}
				}
			}
		}

		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			const FProcessorSpec& Processor = Scenario.Processors[ProcessorIndex];
			for (int32 QueryIndex = 0; QueryIndex < Processor.Queries.Num(); ++QueryIndex)
			{
				const int32 QueryOrdinal = FirstQueryOrdinals[ProcessorIndex] + QueryIndex;
				for (int32 EntityIndex = 0; EntityIndex < Entities.Num(); ++EntityIndex)
				{
					const int32 NumVisits = Recorder.Visits[QueryOrdinal * Entities.Num() + EntityIndex].load(std::memory_order_relaxed);
					const bool bVisits = Model.DoesRun(Processor) && Model.DoesVisit(Processor.Queries[QueryIndex], EntityCompositions[EntityIndex]);
					const int32 NumExpected = bVisits ? 1 : 0;
					if (NumVisits != NumExpected)
					{
						FailExecution(FString::Printf(TEXT("entity %s of composition 0x%x was visited %d times by query %d of processor %d,")
							TEXT(" the model says %d"), *Entities[EntityIndex].DebugGetDescription(), EntityCompositions[EntityIndex], NumVisits
							, QueryIndex, ProcessorIndex, NumExpected));
						return;
					}
				}

				// chunks of one archetype: the compositions of the driver's archetypes differ
				TMap<FElementMask, int32> NumChunksPerComposition;
				for (const FStretch& Stretch : ChunkStretches[QueryOrdinal])
				{
					const int32* Ordinal = EntityOrdinals.Find(Stretch.FirstEntityIndex);
					if (Ordinal && ++NumChunksPerComposition.FindOrAdd(EntityCompositions[*Ordinal]) == 2 && Mode == EExecutionMode::Blocking
						&& Model.Variant == EProcessingQueueModelVariant::Reference)
					{
						++Result.Coverage.NumQueriesOverSeveralChunks;
					}
				}
			}
		}

		using FStretches = TConstArrayView<FStretch>;
		auto FindOverlap = [](const FStretches StretchesOfA, const FStretches StretchesOfB, const bool bOnOneChunk) -> bool
			{
				for (const FStretch& StretchOfA : StretchesOfA)
				{
					for (const FStretch& StretchOfB : StretchesOfB)
					{
						if (StretchOfA.Overlaps(StretchOfB) && (!bOnOneChunk || StretchOfA.FirstEntityIndex == StretchOfB.FirstEntityIndex))
						{
							return true;
						}
					}
				}
				return false;
			};
		auto GetStretches = [this, &Runs, &ChunkStretches](const FContender Contender) -> TConstArrayView<FStretch>
			{
				return Contender.IsExecuteFunction() ? TConstArrayView<FStretch>(Runs[Contender.Processor].Stretches)
					: TConstArrayView<FStretch>(ChunkStretches[FirstQueryOrdinals[Contender.Processor] + Contender.Query]);
			};
		ForEachContenderPair(Scenario, [&](const FContender A, const FContender B)
			{
				if (HasFailed())
				{
					return;
				}
				const TConstArrayView<FStretch> StretchesOfA = GetStretches(A);
				const TConstArrayView<FStretch> StretchesOfB = GetStretches(B);
				if (Model.AreExclusive(Scenario, A, B))
				{
					if (FindOverlap(StretchesOfA, StretchesOfB, /*bOnOneChunk=*/false))
					{
						FailExecution(FString::Printf(TEXT("%s and %s overlap, the model says they exclude each other"), *Describe(A), *Describe(B)));
					}
					return;
				}
				if (!A.IsExecuteFunction() && !B.IsExecuteFunction() && Model.AreInConflictOnSharedChunks(Scenario, A, B)
					&& FindOverlap(StretchesOfA, StretchesOfB, /*bOnOneChunk=*/true))
				{
					FailExecution(FString::Printf(TEXT("%s and %s overlap on one chunk, the model says they exclude each other there"), *Describe(A)
						, *Describe(B)));
					return;
				}
				for (const FStretch& StretchOfA : StretchesOfA)
				{
					for (const FStretch& StretchOfB : StretchesOfB)
					{
						Result.Observations.NumOverlapsOfConcurrentContenders += StretchOfA.Overlaps(StretchOfB) ? 1 : 0;
					}
				}
			});
		++Result.Observations.NumExecutions;
	}

	TSharedRef<FMassEntityManager> EntityManager;
	FProcessingQueueModel Model;
	FRandomStream Stream;
	const int32 Seed;
	int32 ScenarioIndex = 0;
	FProcessingQueueRunResult Result;

	/** The compositions of the driver's archetypes, which all differ. */
	TArray<FElementMask> Compositions;
	TArray<FMassEntityHandle> Entities;
	/** Per entity of Entities. */
	TArray<FElementMask> EntityCompositions;
	/** The position in Entities of the entity with the given handle index. */
	TMap<int32, int32> EntityOrdinals;

	FExecutionRecorder Recorder;
	/** Per processor of the scenario being executed, and one past the last: see GetFirstQueryOrdinals(). */
	TArray<int32> FirstQueryOrdinals;
};

enum class EExecutionCheckControl : uint8
{
	/** One processor after the other, the second bound to the calling thread and finished when a call that does not block returns. */
	Sequential,
	/** Two queries in conflict on a chunk process different chunks at the same time. */
	ConflictOnDifferentChunks,
	/** Two queries in conflict on a chunk process one chunk at the same time. */
	ConflictOnOneChunk,
	/** Two execute functions that exclude each other run at the same time, before either ran its query. */
	ExclusiveExecuteFunctionsOverlap,
	/** Two execute functions that exclude each other run at the same time, one of them after it ran its query. */
	ExclusiveExecuteFunctionsOverlapAfterQuery,
	/** Two queries that exclude each other process chunks at the same time. */
	ExclusiveChunksOverlap,
	/** The execute function of a processor bound to the executing thread runs on another one. */
	BoundOffThread,
	/** A chunk of a processor bound to the executing thread runs on another one. */
	BoundChunkOffThread,
	/** An execute function runs on another thread in an execution that runs inline. */
	InlineExecuteFunctionOffThread,
	/** A chunk of a query that is not run in parallel runs on another thread in an execution that runs inline. */
	InlineChunkOffThread,
	/** A processor bound to the calling thread ends after a call that does not block returned. */
	BoundUnfinishedAtReturn,
	/** A processor that one bound to the calling thread is ordered after ends after a call that does not block returned. */
	AncestorUnfinishedAtReturn,
	MAX
};

/** An execution written by hand, and what FProcessingQueueDriverBase::CheckExecution has to make of it. */
struct FExecutionCheckControl
{
	EExecutionCheckControl Control;
	/** Completes "An execution ...". */
	const TCHAR* Description;
	/** Part of the mismatch only the comparison under control produces; nullptr for an execution that has to pass. */
	const TCHAR* ExpectedMismatch;
};
constexpr FExecutionCheckControl ExecutionCheckControls[] = {
	{ EExecutionCheckControl::Sequential, TEXT("of one processor after the other"), nullptr },
	{ EExecutionCheckControl::ConflictOnDifferentChunks, TEXT("of queries in conflict on a chunk that overlap on different chunks"), nullptr },
	{ EExecutionCheckControl::ConflictOnOneChunk, TEXT("of queries in conflict on a chunk that overlap on one chunk"), TEXT("overlap on one chunk") },
	{ EExecutionCheckControl::ExclusiveExecuteFunctionsOverlap, TEXT("of exclusive execute functions that overlap before their queries")
		, TEXT("the execute function of processor 0 and the execute function of processor 1 overlap, the model says they exclude each other") },
	{ EExecutionCheckControl::ExclusiveExecuteFunctionsOverlapAfterQuery, TEXT("of exclusive execute functions that overlap after a query")
		, TEXT("the execute function of processor 0 and the execute function of processor 1 overlap, the model says they exclude each other") },
	{ EExecutionCheckControl::ExclusiveChunksOverlap, TEXT("of exclusive queries whose chunks overlap")
		, TEXT("the chunks of query 0 of processor 0 and the chunks of query 0 of processor 1 overlap, the model says they exclude each other") },
	{ EExecutionCheckControl::BoundOffThread, TEXT("of a bound processor on another thread")
		, TEXT("the execute function of processor 1 ran on another thread") },
	{ EExecutionCheckControl::BoundChunkOffThread, TEXT("of a bound processor with a chunk on another thread")
		, TEXT("the chunks of query 0 of processor 1 ran on another thread") },
	{ EExecutionCheckControl::InlineExecuteFunctionOffThread, TEXT("that runs inline with an execute function on another thread")
		, TEXT("the execute function of processor 0 ran on another thread") },
	{ EExecutionCheckControl::InlineChunkOffThread, TEXT("that runs inline with a chunk on another thread")
		, TEXT("the chunks of query 0 of processor 0 ran on another thread") },
	{ EExecutionCheckControl::BoundUnfinishedAtReturn, TEXT("whose call returns before a bound processor ended")
		, TEXT("processor 1 had not finished when the call returned") },
	{ EExecutionCheckControl::AncestorUnfinishedAtReturn, TEXT("whose call returns before a processor that a bound one is ordered after ended")
		, TEXT("processor 0 had not finished when the call returned") },
};
constexpr bool AreExecutionCheckControlsInEnumOrder()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(ExecutionCheckControls); ++Index)
	{
		if (static_cast<int32>(ExecutionCheckControls[Index].Control) != Index)
		{
			return false;
		}
	}
	return true;
}
static_assert(UE_ARRAY_COUNT(ExecutionCheckControls) == static_cast<int32>(EExecutionCheckControl::MAX) && AreExecutionCheckControlsInEnumOrder()
	, "Every execution check control has a row, in the order of the enum.");

/**
 * Hands FProcessingQueueDriverBase::CheckExecution executions written by hand, of two processors with one query each that no queue ran.
 * The comparisons under control read nothing but the recorded events, the scenario and the model.
 */
struct FExecutionCheckControlDriver : FProcessingQueueDriverBase
{
	using FProcessingQueueDriverBase::FProcessingQueueDriverBase;

	/** @return what CheckExecution reports of the execution; empty if nothing */
	FString Run(const EExecutionCheckControl Control)
	{
		const bool bChunkConflict = Control == EExecutionCheckControl::ConflictOnDifferentChunks
			|| Control == EExecutionCheckControl::ConflictOnOneChunk;
		const bool bExclusive = Control == EExecutionCheckControl::ExclusiveExecuteFunctionsOverlap
			|| Control == EExecutionCheckControl::ExclusiveExecuteFunctionsOverlapAfterQuery
			|| Control == EExecutionCheckControl::ExclusiveChunksOverlap;
		const bool bSecondIsBound = Control == EExecutionCheckControl::Sequential || Control == EExecutionCheckControl::BoundOffThread
			|| Control == EExecutionCheckControl::BoundChunkOffThread || Control == EExecutionCheckControl::BoundUnfinishedAtReturn
			|| Control == EExecutionCheckControl::AncestorUnfinishedAtReturn;
		const bool bInline = Control == EExecutionCheckControl::InlineExecuteFunctionOffThread
			|| Control == EExecutionCheckControl::InlineChunkOffThread;

		FScenario Scenario;
		Scenario.bExecuted = true;
		Scenario.Processors.SetNum(2);
		for (int32 ProcessorIndex = 0; ProcessorIndex < 2; ++ProcessorIndex)
		{
			Scenario.Processors[ProcessorIndex].Group = ProcessorIndex;
			Scenario.Processors[ProcessorIndex].Queries.AddDefaulted();
		}
		// the queries require nothing, so in the model both match every archetype;
		// the first writes what the second reads: a fragment for a conflict on a chunk, a shared fragment for an exclusion
		const FElementMask Common = bChunkConflict ? FloatMask : bExclusive ? SharedFloatMask : FElementMask(0);
		Scenario.Processors[0].Queries[0].Optional = Common;
		Scenario.Processors[0].Queries[0].ReadWrite = Common;
		Scenario.Processors[1].Queries[0].Optional = Common;
		Scenario.Processors[1].Queries[0].bForcedToGameThread = bSecondIsBound;
		if (Control == EExecutionCheckControl::AncestorUnfinishedAtReturn)
		{
			Scenario.Processors[1].ExecuteAfter.Add(FOrderName{ false, Scenario.Processors[0].Group });
		}

		PrepareRecorder(Scenario);
		for (int32 CounterIndex = 0; CounterIndex < 2 * Entities.Num(); ++CounterIndex)
		{
			Recorder.Visits[CounterIndex].store(1, std::memory_order_relaxed);
		}

		constexpr uint32 ExecutingThreadId = 1;
		constexpr uint32 OtherThreadId = 2;
		const int32 ChunkOfFirst = Entities[0].Index;
		const int32 ChunkOfSecond = Control == EExecutionCheckControl::ConflictOnOneChunk ? ChunkOfFirst : Entities.Last().Index;
		// per processor
		const uint32 ExecuteFunctionThreadIds[2] = {
			Control == EExecutionCheckControl::InlineExecuteFunctionOffThread ? OtherThreadId : ExecutingThreadId,
			Control == EExecutionCheckControl::BoundOffThread ? OtherThreadId : ExecutingThreadId };
		const uint32 ChunkThreadIds[2] = {
			Control == EExecutionCheckControl::InlineChunkOffThread ? OtherThreadId : ExecutingThreadId,
			Control == EExecutionCheckControl::BoundChunkOffThread ? OtherThreadId : ExecutingThreadId };

		/** The parts of a processor's run, in the order it goes through them. */
		enum class EPart : uint8
		{
			Begin,
			EnterQuery,
			EnterChunk,
			LeaveChunk,
			LeaveQuery,
			End,
		};
		auto Record = [this, ChunkOfFirst, ChunkOfSecond, &ExecuteFunctionThreadIds, &ChunkThreadIds](const int32 ProcessorIndex, const EPart Part)
			{
				const int32 Chunk = ProcessorIndex == 0 ? ChunkOfFirst : ChunkOfSecond;
				const uint32 ExecuteThreadId = ExecuteFunctionThreadIds[ProcessorIndex];
				const uint32 ChunkThreadId = ChunkThreadIds[ProcessorIndex];
				switch (Part)
				{
				case EPart::Begin: Recorder.RecordOnThread(EEventKind::ExecuteBegin, ProcessorIndex, INDEX_NONE, INDEX_NONE, ExecuteThreadId); break;
				case EPart::EnterQuery: Recorder.RecordOnThread(EEventKind::QueryBegin, ProcessorIndex, 0, INDEX_NONE, ExecuteThreadId); break;
				case EPart::EnterChunk: Recorder.RecordOnThread(EEventKind::ChunkBegin, ProcessorIndex, 0, Chunk, ChunkThreadId); break;
				case EPart::LeaveChunk: Recorder.RecordOnThread(EEventKind::ChunkEnd, ProcessorIndex, 0, Chunk, ChunkThreadId); break;
				case EPart::LeaveQuery: Recorder.RecordOnThread(EEventKind::QueryEnd, ProcessorIndex, 0, INDEX_NONE, ExecuteThreadId); break;
				case EPart::End: Recorder.RecordOnThread(EEventKind::ExecuteEnd, ProcessorIndex, INDEX_NONE, INDEX_NONE, ExecuteThreadId); break;
				}
			};

		if (Control == EExecutionCheckControl::ExclusiveExecuteFunctionsOverlap)
		{
			// the second begins while the first is in its execute function, and enters its query once the first has ended
			Record(0, EPart::Begin);
			Record(1, EPart::Begin);
			for (const EPart Part : { EPart::EnterQuery, EPart::EnterChunk, EPart::LeaveChunk, EPart::LeaveQuery, EPart::End })
			{
				Record(0, Part);
			}
			for (const EPart Part : { EPart::EnterQuery, EPart::EnterChunk, EPart::LeaveChunk, EPart::LeaveQuery, EPart::End })
			{
				Record(1, Part);
			}
		}
		else if (Control == EExecutionCheckControl::ExclusiveExecuteFunctionsOverlapAfterQuery)
		{
			// the second begins once the first has left its query, and enters its own once the first has ended
			for (const EPart Part : { EPart::Begin, EPart::EnterQuery, EPart::EnterChunk, EPart::LeaveChunk, EPart::LeaveQuery })
			{
				Record(0, Part);
			}
			Record(1, EPart::Begin);
			Record(0, EPart::End);
			for (const EPart Part : { EPart::EnterQuery, EPart::EnterChunk, EPart::LeaveChunk, EPart::LeaveQuery, EPart::End })
			{
				Record(1, Part);
			}
		}
		else if (bChunkConflict || Control == EExecutionCheckControl::ExclusiveChunksOverlap)
		{
			// the execute functions run one after the other, the chunk of the second is processed within that of the first
			Record(0, EPart::Begin);
			Record(0, EPart::EnterQuery);
			Record(1, EPart::Begin);
			Record(1, EPart::EnterQuery);
			Record(0, EPart::EnterChunk);
			Record(1, EPart::EnterChunk);
			Record(1, EPart::LeaveChunk);
			Record(0, EPart::LeaveChunk);
			Record(0, EPart::LeaveQuery);
			Record(0, EPart::End);
			Record(1, EPart::LeaveQuery);
			Record(1, EPart::End);
		}
		else
		{
			for (int32 ProcessorIndex = 0; ProcessorIndex < 2; ++ProcessorIndex)
			{
				for (const EPart Part : { EPart::Begin, EPart::EnterQuery, EPart::EnterChunk, EPart::LeaveChunk, EPart::LeaveQuery, EPart::End })
				{
					Record(ProcessorIndex, Part);
				}
			}
		}

		const int32 NumEvents = Recorder.NumRecorded.load();
		// a call that returns early does so right before the end of the processor the control is about: each recorded as many events
		const int32 NumEventsAtReturn = Control == EExecutionCheckControl::BoundUnfinishedAtReturn ? NumEvents - 1
			: Control == EExecutionCheckControl::AncestorUnfinishedAtReturn ? NumEvents / 2 - 1 : NumEvents;
		const EExecutionMode Mode = bInline ? EExecutionMode::BlockingInline
			: bSecondIsBound ? EExecutionMode::NonBlocking : EExecutionMode::Blocking;
		CheckExecution(Scenario, Mode, ExecutingThreadId, NumEventsAtReturn);
		DestroyEntities();
		return Result.Mismatch;
	}
};

/** @return what the comparisons of an execution report of the control's execution; empty if nothing */
inline FString RunExecutionCheckControl(const TSharedPtr<FMassEntityManager>& EntityManager, const EExecutionCheckControl Control)
{
	return FExecutionCheckControlDriver(EntityManager.ToSharedRef(), Seeds[0], EProcessingQueueModelVariant::Reference).Run(Control);
}


/**
 * FProcessingQueueDriverBase over processors and subsystems of a suite.
 * @param TSuite names the suite's types: FProcessorBase, the test processor base class; FOneQueryProcessor and FTwoQueryProcessor,
 *	classes derived from it that own the EntityQuery member alone and a SecondQuery member too; FSubsystems, a tuple of NumSubsystems subsystem
 *	classes with a Mass system wrapper, none of them game-thread-only or safe to write concurrently
 */
template<typename TSuite>
struct TProcessingQueueDriver : FProcessingQueueDriverBase
{
	using FProcessingQueueDriverBase::FProcessingQueueDriverBase;

	FProcessingQueueRunResult Run()
	{
		// with it on the queue takes two queries in conflict on a chunk to exclude each other everywhere
		const TCHAR* const ForceInlineName = TEXT("mass.ForceInlineProcessorExecution");
		const IConsoleVariable* const ForceInline = IConsoleManager::Get().FindConsoleVariable(ForceInlineName, /*bTrackFrequentCalls=*/false);
		if (ForceInline == nullptr || ForceInline->GetBool())
		{
			Fail(FString::Printf(TEXT("the console variable %s is not off, which the model assumes"), ForceInlineName));
		}

		const uint32 ExecutingThreadId = FPlatformTLS::GetCurrentThreadId();
		for (ScenarioIndex = 0; ScenarioIndex < NumScenariosPerSeed && !HasFailed(); ++ScenarioIndex)
		{
			const FScenario Scenario = RollScenario(/*bExecuted=*/ScenarioIndex % 2 == 1);

			TArray<UMassProcessor*> Processors;
			for (int32 ProcessorIndex = 0; ProcessorIndex < Scenario.Processors.Num(); ++ProcessorIndex)
			{
				Processors.Add(MakeProcessor(Scenario, ProcessorIndex));
			}
			UE::Mass::FProcessingQueue Queue;
			Queue.SetProcessors(Processors);

			CompareContention(Scenario, Queue, Processors);
			if (Model.Variant == EProcessingQueueModelVariant::Reference)
			{
				RecordCoverage(Scenario);
			}
			for (int32 Mode = 0; Scenario.bExecuted && Mode < static_cast<int32>(EExecutionMode::MAX) && !HasFailed(); ++Mode)
			{
				Execute(Scenario, Queue, static_cast<EExecutionMode>(Mode), ExecutingThreadId);
			}
		}
		DestroyEntities();
		return Result;
	}

	/**
	 * Adds processors whose execute functions exclude each other, each in a group of its own named after its index.
	 * @param Composition What every one of them declares to create entities with, which is what makes them exclude each other.
	 */
	static void AddMutuallyExclusiveProcessors(FScenario& Scenario, const int32 NumProcessors, const FElementMask Composition)
	{
		for (int32 AddedIndex = 0; AddedIndex < NumProcessors; ++AddedIndex)
		{
			FProcessorSpec& Spec = Scenario.Processors.AddDefaulted_GetRef();
			Spec.Queries.AddDefaulted_GetRef().RequiredAll = FloatMask;
			Spec.Created.Add(Composition);
			Spec.Group = Scenario.Processors.Num() - 1;
		}
	}

	/**
	 * An execution written by hand: two processors whose execute functions exclude each other, and an inactive third
	 * that excludes both and is ordered after them. None is bound to the game thread, so the async runner alone claims them.
	 * The processor that starts first holds its execute function until the caller has looked at what the runner launched.
	 * Needs task workers: without them the calling thread executes every processor and nothing is launched.
	 * @return what is wrong about what the runner launched meanwhile or about what the execution left behind; empty if nothing is
	 */
#if MASS_DO_PARALLEL
	FString RunRunnerGateControl()
	{
		if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
		{
			Fail(TEXT("the runner gate control was run without task workers"));
			DestroyEntities();
			return Result.Mismatch;
		}
		constexpr int32 NumRunning = 2;
		FScenario Scenario;
		Scenario.bExecuted = true;
		AddMutuallyExclusiveProcessors(Scenario, NumRunning + 1, Compositions[0]);
		FProcessorSpec& Inactive = Scenario.Processors[NumRunning];
		Inactive.bActive = false;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumRunning; ++ProcessorIndex)
		{
			Inactive.ExecuteAfter.Add({ /*bClass=*/false, ProcessorIndex });
		}

		std::atomic<int32> NumStarted{ 0 };
		std::atomic<bool> bHeldToTheEnd{ false };
		UE::FManualResetEvent FirstStarted;
		UE::FManualResetEvent LetGo;
		const UE::FMonotonicTimeSpan Patience = UE::FMonotonicTimeSpan::FromSeconds(GateControlPatienceSeconds);

		TArray<UMassProcessor*> Processors;
		for (int32 ProcessorIndex = 0; ProcessorIndex <= NumRunning; ++ProcessorIndex)
		{
			FProcessorBase* Processor = static_cast<FProcessorBase*>(MakeProcessor(Scenario, ProcessorIndex));
			Processor->ExecutionFunction = [&NumStarted, &bHeldToTheEnd, &FirstStarted, &LetGo, Patience](FMassEntityManager&, FMassExecutionContext&)
				{
					if (NumStarted.fetch_add(1) == 0)
					{
						FirstStarted.Notify();
						bHeldToTheEnd.store(LetGo.WaitFor(Patience));
					}
				};
			Processors.Add(Processor);
		}
		UE::Mass::FProcessingQueue Queue;
		Queue.SetProcessors(Processors);

		// a runner that executes the first processor itself launches nothing meanwhile, whatever it would have launched
		IConsoleVariable* const RunnerHelps = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.ProcessingQueue.RunnerHelpsWhenStalled"));
		const bool bRunnerHelped = RunnerHelps != nullptr && RunnerHelps->GetBool();
		if (RunnerHelps != nullptr)
		{
			RunnerHelps->SetWithCurrentPriority(false);
		}
		if (RunnerHelps == nullptr || RunnerHelps->GetBool())
		{
			Fail(TEXT("the console variable mass.ProcessingQueue.RunnerHelpsWhenStalled could not be turned off"));
		}
		ON_SCOPE_EXIT
		{
			if (RunnerHelps != nullptr)
			{
				RunnerHelps->SetWithCurrentPriority(bRunnerHelped);
			}
		};

		Watchdog.Arm(FString::Printf(TEXT("the runner gate control, %u task workers"), LowLevelTasks::FScheduler::Get().GetNumWorkers()));
		const FGraphEventRef Done = Queue.Execute_GetEventRef(FMassProcessingContext(EntityManager, /*DeltaSeconds=*/0.f)
			, ENamedThreads::GameThread, UE::Mass::EBlockMainThread::No);
		if (!FirstStarted.WaitFor(Patience))
		{
			Fail(TEXT("no processor started"));
		}
		else
		{
			// the time a runner that launches the excluded processor needs to get to it; one that does not passes whatever the timing
			FPlatformProcess::Sleep(GateControlSettleSeconds);
			const int32 NumStartedWhileHeld = NumStarted.load();
			const int32 NumLaunchedWhileHeld = Queue.DebugGetNumProcessorTasksLaunched();
			if (NumStartedWhileHeld != 1)
			{
				Fail(FString::Printf(TEXT("%d execute functions that exclude each other started"), NumStartedWhileHeld));
			}
			else if (NumLaunchedWhileHeld != 1)
			{
				Fail(FString::Printf(TEXT("the async runner launched %d processor tasks while the one running excluded every other processor")
					, NumLaunchedWhileHeld));
			}
		}
		LetGo.Notify();
		FTaskGraphInterface::Get().WaitUntilTaskCompletes(Done);
		Watchdog.Disarm();

		if (!bHeldToTheEnd.load())
		{
			Fail(TEXT("the processor that started first was not let go of in time"));
		}
		if (NumStarted.load() != NumRunning)
		{
			Fail(FString::Printf(TEXT("%d of %d active processors ran"), NumStarted.load(), NumRunning));
		}
		// one task per processor only because no task returns its processor here:
		// nothing is bound to the game thread and no processor has run a query
		if (Queue.DebugGetNumProcessorTasksLaunched() != Processors.Num())
		{
			Fail(FString::Printf(TEXT("the async runner launched %d processor tasks for %d processors"), Queue.DebugGetNumProcessorTasksLaunched()
				, Processors.Num()));
		}
		// the task of the inactive processor releases the reservation it took without executing the processor
		if (Queue.DebugHoldsAnyReservation())
		{
			Fail(TEXT("the queue holds a reservation after the execution"));
		}
		DestroyEntities();
		return Result.Mismatch;
	}

	/**
	 * An execution written by hand: a processor of the outer queue that is bound to the game thread executes, from its execute function
	 * and blocking, an inner queue of two processors whose execute functions exclude each other.
	 * The outer queue's Run has two more processors, which exclude each other, to launch tasks for meanwhile.
	 * The game thread waits for the inner queue's Run and can execute it itself, in the middle of the outer queue's main-thread runner;
	 * whether it did is not observed.
	 * The executing processor is bound to the game thread because the entity manager supports executing a queue there alone.
	 * The inner queue has an entity manager of its own: a blocking execution waits for its entity manager to be out of processing,
	 * which the outer queue's is until the execution ends.
	 * Needs task workers: without them no runner launches a task.
	 * @return what is wrong about what ran or about what the two queues left behind; empty if nothing is
	 */
	FString RunNestedQueueControl()
	{
		if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
		{
			Fail(TEXT("the nested queue control was run without task workers"));
			DestroyEntities();
			return Result.Mismatch;
		}
		constexpr int32 NumInner = 2;
		const TSharedRef<FMassEntityManager> InnerEntityManager = MakeShared<FMassEntityManager>(EntityManager->GetOwner());
		FMassEntityManagerStorageInitParams InnerStorageParams;
#if WITH_MASS_CONCURRENT_RESERVE
		InnerStorageParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
#else
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		InnerStorageParams.Emplace<FMassEntityManager_InitParams_SingleThreaded>();
PRAGMA_ENABLE_DEPRECATION_WARNINGS
#endif // WITH_MASS_CONCURRENT_RESERVE
		InnerEntityManager->Initialize(InnerStorageParams);
		ON_SCOPE_EXIT
		{
			InnerEntityManager->Deinitialize();
		};
		TProcessingQueueDriver InnerDriver(InnerEntityManager, Seed, EProcessingQueueModelVariant::Reference);

		std::atomic<int32> NumInnerRuns{ 0 };
		std::atomic<int32> NumInnerActive{ 0 };
		std::atomic<bool> bInnerOverlapped{ false };
		FScenario InnerScenario;
		InnerScenario.bExecuted = true;
		AddMutuallyExclusiveProcessors(InnerScenario, NumInner, InnerDriver.Compositions[0]);
		TArray<UMassProcessor*> InnerProcessors;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumInner; ++ProcessorIndex)
		{
			FProcessorBase* Processor = static_cast<FProcessorBase*>(InnerDriver.MakeProcessor(InnerScenario, ProcessorIndex));
			Processor->ExecutionFunction = [&NumInnerRuns, &NumInnerActive, &bInnerOverlapped](FMassEntityManager&, FMassExecutionContext&)
				{
					if (NumInnerActive.fetch_add(1) != 0)
					{
						bInnerOverlapped.store(true);
					}
					for (int32 YieldIndex = 0; YieldIndex < NumYieldsPerStretch; ++YieldIndex)
					{
						FPlatformProcess::YieldThread();
					}
					NumInnerActive.fetch_sub(1);
					NumInnerRuns.fetch_add(1);
				};
			InnerProcessors.Add(Processor);
		}
		UE::Mass::FProcessingQueue InnerQueue;
		InnerQueue.SetProcessors(InnerProcessors);

		constexpr int32 NumOuterBystanders = 2;
		constexpr int32 NumOuter = 1 + NumOuterBystanders;
		constexpr int32 ExecutorIndex = 0;
		std::atomic<int32> NumOuterRuns{ 0 };
		std::atomic<int32> NumExecutorRunsOffGameThread{ 0 };
		FScenario OuterScenario;
		OuterScenario.bExecuted = true;
		// the executor excludes nothing, so the bystanders can run while it executes the inner queue
		FQuerySpec& ExecutorQuery = OuterScenario.Processors.AddDefaulted_GetRef().Queries.AddDefaulted_GetRef();
		ExecutorQuery.RequiredAll = FloatMask;
		ExecutorQuery.bForcedToGameThread = true;
		OuterScenario.Processors[ExecutorIndex].Group = ExecutorIndex;
		AddMutuallyExclusiveProcessors(OuterScenario, NumOuterBystanders, Compositions[0]);
		TArray<UMassProcessor*> OuterProcessors;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumOuter; ++ProcessorIndex)
		{
			FProcessorBase* Processor = static_cast<FProcessorBase*>(MakeProcessor(OuterScenario, ProcessorIndex));
			if (ProcessorIndex == ExecutorIndex)
			{
				Processor->ExecutionFunction = [&InnerQueue, &InnerEntityManager, &NumOuterRuns, &NumExecutorRunsOffGameThread]
					(FMassEntityManager&, FMassExecutionContext&)
					{
						NumExecutorRunsOffGameThread.fetch_add(IsInGameThread() ? 0 : 1);
						InnerQueue.Execute(FMassProcessingContext(InnerEntityManager, /*DeltaSeconds=*/0.f), ENamedThreads::GameThread);
						NumOuterRuns.fetch_add(1);
					};
			}
			else
			{
				Processor->ExecutionFunction = [&NumOuterRuns](FMassEntityManager&, FMassExecutionContext&)
					{
						NumOuterRuns.fetch_add(1);
					};
			}
			OuterProcessors.Add(Processor);
		}
		UE::Mass::FProcessingQueue Queue;
		Queue.SetProcessors(OuterProcessors);

		Watchdog.Arm(FString::Printf(TEXT("the nested queue control, %u task workers"), LowLevelTasks::FScheduler::Get().GetNumWorkers()));
		for (int32 ExecutionIndex = 0; ExecutionIndex < NumNestedQueueExecutions; ++ExecutionIndex)
		{
			Queue.Execute(FMassProcessingContext(EntityManager, /*DeltaSeconds=*/0.f), ENamedThreads::GameThread);
		}
		Watchdog.Disarm();

		if (NumOuterRuns.load() != NumNestedQueueExecutions * NumOuter)
		{
			Fail(FString::Printf(TEXT("the %d outer processors ran %d times in %d executions")
				, NumOuter, NumOuterRuns.load(), NumNestedQueueExecutions));
		}
		if (NumExecutorRunsOffGameThread.load() != 0)
		{
			Fail(FString::Printf(TEXT("the processor bound to the game thread ran off it %d times"), NumExecutorRunsOffGameThread.load()));
		}
		if (NumInnerRuns.load() != NumNestedQueueExecutions * NumInner)
		{
			Fail(FString::Printf(TEXT("the %d inner processors ran %d times in %d executions")
				, NumInner, NumInnerRuns.load(), NumNestedQueueExecutions));
		}
		if (bInnerOverlapped.load())
		{
			Fail(TEXT("the execute functions of the inner queue, which exclude each other, overlapped"));
		}
		if (Queue.DebugHoldsAnyReservation() || InnerQueue.DebugHoldsAnyReservation())
		{
			Fail(TEXT("a queue holds a reservation after the nested executions"));
		}
		InnerDriver.DestroyEntities();
		if (InnerDriver.HasFailed())
		{
			Fail(FString::Printf(TEXT("the inner driver reports: %s"), *InnerDriver.Result.Mismatch));
		}
		DestroyEntities();
		return Result.Mismatch;
	}

	/**
	 * An execution written by hand: two processors bound to the game thread, the second ordered after the first,
	 * and a third the async runner launches a task for, whose execute function excludes the second's.
	 * The task is held before it takes its reservation until the second processor has started, which the main-thread runner claims meanwhile:
	 * the first processor does not return before the task is held, and excludes nothing.
	 * The second processor does not return before the task has returned the third to the queue.
	 * Needs task workers: without them no runner launches a task.
	 * @return what is wrong about what the task did, about what ran or about what the execution left behind; empty if nothing is
	 */
	FString RunReturnedClaimControl()
	{
		if (LowLevelTasks::FScheduler::Get().GetNumWorkers() == 0)
		{
			Fail(TEXT("the returned claim control was run without task workers"));
			DestroyEntities();
			return Result.Mismatch;
		}
		constexpr int32 TaskIndex = 0;
		constexpr int32 PreemptorIndex = 1;
		constexpr int32 OpenerIndex = 2;
		constexpr int32 NumProcessors = 3;
		FScenario Scenario;
		Scenario.bExecuted = true;
		AddMutuallyExclusiveProcessors(Scenario, 2, Compositions[0]);
		Scenario.Processors[PreemptorIndex].Queries[0].bForcedToGameThread = true;
		Scenario.Processors[PreemptorIndex].ExecuteAfter.Add({ /*bClass=*/false, OpenerIndex });
		// the opener excludes nothing, so the runner can launch the task while the opener runs
		FQuerySpec& OpenerQuery = Scenario.Processors.AddDefaulted_GetRef().Queries.AddDefaulted_GetRef();
		OpenerQuery.RequiredAll = FloatMask;
		OpenerQuery.bForcedToGameThread = true;
		Scenario.Processors[OpenerIndex].Group = OpenerIndex;

		std::atomic<int32> NumRuns[NumProcessors] = {};
		std::atomic<int32> NumRunsOffGameThread{ 0 };
		std::atomic<bool> bTaskHeld{ false };
		std::atomic<bool> bPreemptorStarted{ false };
		std::atomic<bool> bTaskSeenHeld{ false };
		std::atomic<bool> bPreemptorSeenStarted{ false };
		std::atomic<bool> bClaimSeenReturned{ false };
		std::atomic<int32> NumTaskTries{ 0 };
		const UE::FMonotonicTimeSpan Patience = UE::FMonotonicTimeSpan::FromSeconds(GateControlPatienceSeconds);
		// yields rather than a wait that could park the thread: a parked worker makes the scheduler start another
		const auto YieldUntil = [Patience](const TFunctionRef<bool()> IsDone)
			{
				const UE::FMonotonicTimePoint GiveUpTime = UE::FMonotonicTimePoint::Now() + Patience;
				bool bDone = IsDone();
				while (!bDone && UE::FMonotonicTimePoint::Now() < GiveUpTime)
				{
					FPlatformProcess::YieldThread();
					bDone = IsDone();
				}
				return bDone;
			};

		UE::Mass::FProcessingQueue Queue;
		TArray<UMassProcessor*> Processors;
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			FProcessorBase* Processor = static_cast<FProcessorBase*>(MakeProcessor(Scenario, ProcessorIndex));
			if (ProcessorIndex == OpenerIndex)
			{
				Processor->ExecutionFunction = [&NumRuns, &NumRunsOffGameThread, &bTaskHeld, &bTaskSeenHeld, &YieldUntil]
					(FMassEntityManager&, FMassExecutionContext&)
					{
						NumRunsOffGameThread.fetch_add(IsInGameThread() ? 0 : 1);
						bTaskSeenHeld.store(YieldUntil([&bTaskHeld]() { return bTaskHeld.load(); }));
						NumRuns[OpenerIndex].fetch_add(1);
					};
			}
			else if (ProcessorIndex == PreemptorIndex)
			{
				Processor->ExecutionFunction = [&NumRuns, &NumRunsOffGameThread, &bPreemptorStarted, &bClaimSeenReturned, &YieldUntil, &Queue]
					(FMassEntityManager&, FMassExecutionContext&)
					{
						NumRunsOffGameThread.fetch_add(IsInGameThread() ? 0 : 1);
						bPreemptorStarted.store(true);
						bClaimSeenReturned.store(YieldUntil([&Queue]() { return Queue.DebugGetNumTaskClaimsReturned() > 0; }));
						NumRuns[PreemptorIndex].fetch_add(1);
					};
			}
			else
			{
				Processor->ExecutionFunction = [&NumRuns](FMassEntityManager&, FMassExecutionContext&)
					{
						NumRuns[TaskIndex].fetch_add(1);
					};
			}
			Processors.Add(Processor);
		}
		Queue.SetProcessors(Processors);
		// only the first try is held
		Queue.DebugSetOnTaskAboutToReserve([&NumTaskTries, &bTaskHeld, &bPreemptorStarted, &bPreemptorSeenStarted, &YieldUntil](const UMassProcessor&)
			{
				if (NumTaskTries.fetch_add(1) == 0)
				{
					bTaskHeld.store(true);
					bPreemptorSeenStarted.store(YieldUntil([&bPreemptorStarted]() { return bPreemptorStarted.load(); }));
				}
			});

		Watchdog.Arm(FString::Printf(TEXT("the returned claim control, %u task workers"), LowLevelTasks::FScheduler::Get().GetNumWorkers()));
		Queue.Execute(FMassProcessingContext(EntityManager, /*DeltaSeconds=*/0.f), ENamedThreads::GameThread);
		Watchdog.Disarm();

		if (!bTaskSeenHeld.load())
		{
			Fail(TEXT("the async runner launched no task while the first game-thread processor ran"));
		}
		else if (!bPreemptorSeenStarted.load())
		{
			Fail(TEXT("the main-thread runner did not claim the processor that excludes the held task's"));
		}
		else if (!bClaimSeenReturned.load())
		{
			Fail(TEXT("the task that found its processor excluded did not return it to the queue"));
		}
		else if (Queue.DebugGetNumTaskClaimsReturned() != 1)
		{
			Fail(FString::Printf(TEXT("%d claims were returned instead of one"), Queue.DebugGetNumTaskClaimsReturned()));
		}
		for (int32 ProcessorIndex = 0; ProcessorIndex < NumProcessors; ++ProcessorIndex)
		{
			if (NumRuns[ProcessorIndex].load() != 1)
			{
				Fail(FString::Printf(TEXT("processor %d ran %d times"), ProcessorIndex, NumRuns[ProcessorIndex].load()));
			}
		}
		if (NumRunsOffGameThread.load() != 0)
		{
			Fail(FString::Printf(TEXT("processors bound to the game thread ran off it %d times"), NumRunsOffGameThread.load()));
		}
		if (Queue.DebugHoldsAnyReservation())
		{
			Fail(TEXT("the queue holds a reservation after the execution"));
		}
		DestroyEntities();
		return Result.Mismatch;
	}
#endif // MASS_DO_PARALLEL

private:
	using FProcessorBase = typename TSuite::FProcessorBase;

	static FName GetGroupName(const int32 Group)
	{
		return FName(TEXT("ProcessingQueueModelGroup"), Group + 1);
	}

	static FName GetOrderName(const FOrderName& Name)
	{
		if (!Name.bClass)
		{
			return GetGroupName(Name.Index);
		}
		return Name.Index == 0 ? TSuite::FOneQueryProcessor::StaticClass()->GetFName() : TSuite::FTwoQueryProcessor::StaticClass()->GetFName();
	}

	template<int32 SubsystemIndex>
	static void AddSubsystemRequirement(FMassEntityQuery& Query, const FQuerySpec& Spec)
	{
		using FSubsystem = std::tuple_element_t<SubsystemIndex, typename TSuite::FSubsystems>;
		const FSubsystemMask Subsystem = static_cast<FSubsystemMask>(1 << SubsystemIndex);
		if ((Spec.SubsystemsReadOnly | Spec.SubsystemsReadWrite) & Subsystem)
		{
			Query.template AddSubsystemRequirement<FSubsystem>((Spec.SubsystemsReadWrite & Subsystem) ? EMassFragmentAccess::ReadWrite
				: EMassFragmentAccess::ReadOnly);
		}
	}

	static void ConfigureQuery(FMassEntityQuery& Query, const FQuerySpec& Spec)
	{
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const FElementMask Element = static_cast<FElementMask>(1 << ElementIndex);
			if (((Spec.RequiredAll | Spec.Optional | Spec.RequiredNone) & Element) == 0)
			{
				continue;
			}
			const EMassFragmentPresence Presence = (Spec.RequiredAll & Element) ? EMassFragmentPresence::All
				: (Spec.Optional & Element) ? EMassFragmentPresence::Optional : EMassFragmentPresence::None;
			const EMassFragmentAccess Access = (Spec.RequiredNone & Element) ? EMassFragmentAccess::None
				: (Spec.ReadWrite & Element) ? EMassFragmentAccess::ReadWrite : EMassFragmentAccess::ReadOnly;
			switch (Element)
			{
			case TagAMask:
			case TagBMask:
				Query.AddTagRequirement(*GetElementType(Element), Presence);
				break;
			case ChunkIntMask:
				Query.AddChunkRequirement<FTestChunkFragment_Int>(Access, Presence);
				break;
			case SharedFloatMask:
				Query.AddSharedRequirement<FTestSharedFragment_Float>(Access, Presence);
				break;
			case SharedIntMask:
				Query.AddSharedRequirement<FTestSharedFragment_Int>(Access, Presence);
				break;
			case ConstSharedIntMask:
				Query.AddConstSharedRequirement<FTestConstSharedFragment_Int>(Presence);
				break;
			default:
				Query.AddRequirement(GetElementType(Element), Access, Presence);
				break;
			}
		}
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const FElementMask Element = static_cast<FElementMask>(1 << ElementIndex);
			if ((Spec.IndirectReadOnly | Spec.IndirectReadWrite) & Element)
			{
				Query.AddIndirectFragmentRequirement(TNotNull<const UScriptStruct*>(GetElementType(Element))
					, (Spec.IndirectReadWrite & Element) ? EMassFragmentAccess::ReadWrite : EMassFragmentAccess::ReadOnly);
			}
		}
		static_assert(NumSubsystems == 2 && std::tuple_size_v<typename TSuite::FSubsystems> == NumSubsystems);
		AddSubsystemRequirement<0>(Query, Spec);
		AddSubsystemRequirement<1>(Query, Spec);
		for (const FElementMask Composition : Spec.Created)
		{
			Query.AddCreatedArchetype(MakeComposition(Composition));
		}
		if (Spec.bForcedToGameThread)
		{
			Query.ForceGameThreadExecution();
		}
	}

	UMassProcessor* MakeProcessor(const FScenario& Scenario, const int32 ProcessorIndex)
	{
		const FProcessorSpec& Spec = Scenario.Processors[ProcessorIndex];
		FProcessorBase* Processor = nullptr;
		TArray<FMassEntityQuery*, TInlineAllocator<MaxQueriesPerProcessor>> Queries;
		if (Spec.Queries.Num() == 1)
		{
			typename TSuite::FOneQueryProcessor* OneQueryProcessor = NewTestProcessor<typename TSuite::FOneQueryProcessor>(EntityManager);
			Queries = { &OneQueryProcessor->EntityQuery };
			Processor = OneQueryProcessor;
		}
		else
		{
			typename TSuite::FTwoQueryProcessor* TwoQueryProcessor = NewTestProcessor<typename TSuite::FTwoQueryProcessor>(EntityManager);
			Queries = { &TwoQueryProcessor->EntityQuery, &TwoQueryProcessor->SecondQuery };
			Processor = TwoQueryProcessor;
		}

		// every processor of a scenario is an instance of one of two classes
		Processor->SetShouldAllowMultipleInstances(true);
		Processor->SetAggregateRequirements(Spec.bAggregateRequirements);
		for (int32 QueryIndex = 0; QueryIndex < Queries.Num(); ++QueryIndex)
		{
			ConfigureQuery(*Queries[QueryIndex], Spec.Queries[QueryIndex]);
		}
		for (const FElementMask Composition : Spec.Created)
		{
			Processor->GetEntityCreationRequirements().AddCreatedArchetype(MakeComposition(Composition));
		}
		FMassProcessorExecutionOrder& Order = Processor->GetMutableExecutionOrder();
		Order.ExecuteInGroup = GetGroupName(Spec.Group);
		for (const FOrderName& Name : Spec.ExecuteBefore)
		{
			Order.ExecuteBefore.Add(GetOrderName(Name));
		}
		for (const FOrderName& Name : Spec.ExecuteAfter)
		{
			Order.ExecuteAfter.Add(GetOrderName(Name));
		}
		if (!Spec.bActive)
		{
			Processor->MakeInactive();
		}

		TArray<bool, TInlineAllocator<MaxQueriesPerProcessor>> RunInParallel;
		for (const FQuerySpec& Query : Spec.Queries)
		{
			RunInParallel.Add(Query.bParallel);
		}
		// the driver outlives the queue the processor is executed by
		Processor->ExecutionFunction = [this, ProcessorIndex, Queries, RunInParallel, bInReverse = Spec.bQueriesRunInReverse]
			(FMassEntityManager&, FMassExecutionContext& Context)
			{
				Recorder.Record(EEventKind::ExecuteBegin, ProcessorIndex, INDEX_NONE);
				Stall();
				for (int32 Step = 0; Step < Queries.Num(); ++Step)
				{
					const int32 QueryIndex = bInReverse ? Queries.Num() - 1 - Step : Step;
					const FMassExecuteFunction ChunkFunction = [this, ProcessorIndex, QueryIndex](FMassExecutionContext& ChunkContext)
						{
							OnChunk(ProcessorIndex, QueryIndex, ChunkContext);
						};
					Recorder.Record(EEventKind::QueryBegin, ProcessorIndex, QueryIndex);
					if (RunInParallel[QueryIndex])
					{
						Queries[QueryIndex]->ParallelForEachEntityChunk(Context, ChunkFunction, FMassEntityQuery::EParallelExecutionFlags::Force);
					}
					else
					{
						Queries[QueryIndex]->ForEachEntityChunk(Context, ChunkFunction);
					}
					Recorder.Record(EEventKind::QueryEnd, ProcessorIndex, QueryIndex);
					Stall();
				}
				Recorder.Record(EEventKind::ExecuteEnd, ProcessorIndex, INDEX_NONE);
			};
		return Processor;
	}

	void CompareContention(const FScenario& Scenario, const UE::Mass::FProcessingQueue& Queue, const TConstArrayView<UMassProcessor*> Processors)
	{
		ForEachContenderPair(Scenario, [this, &Scenario, &Queue, Processors](const FContender A, const FContender B)
			{
				if (HasFailed())
				{
					return;
				}
				const bool bExclusiveInModel = Model.AreExclusive(Scenario, A, B);
				const bool bExclusiveInQueue = Queue.DebugHasGlobalContention(Processors[A.Processor], A.Query, Processors[B.Processor], B.Query);
				const bool bExclusiveInQueueReversed = Queue.DebugHasGlobalContention(Processors[B.Processor], B.Query, Processors[A.Processor]
					, A.Query);
				if (bExclusiveInQueue != bExclusiveInQueueReversed)
				{
					Fail(FString::Printf(TEXT("the queue marks %s exclusive with %s one way around and not the other"), *Describe(A), *Describe(B)));
				}
				else if (bExclusiveInModel != bExclusiveInQueue)
				{
					Fail(FString::Printf(TEXT("%s and %s: %s, the queue says %s"), *Describe(A), *Describe(B)
						, bExclusiveInModel ? ModelSaysExclusive : ModelSaysConcurrent, bExclusiveInQueue ? TEXT("exclusive") : TEXT("concurrent")));
				}
			});
	}

	void Execute(const FScenario& Scenario, UE::Mass::FProcessingQueue& Queue, const EExecutionMode Mode, const uint32 ExecutingThreadId)
	{
		PrepareRecorder(Scenario);
		Queue.SetRunInline(Mode == EExecutionMode::BlockingInline);
		const TCHAR* const ModeName = GetExecutionModeName(Mode);
		Watchdog.Arm(FString::Printf(TEXT("seed %d, scenario %d, %s, %u task workers"), Seed, ScenarioIndex, ModeName
			, LowLevelTasks::FScheduler::Get().GetNumWorkers()));
		int32 NumEventsAtReturn = 0;
		if (Mode == EExecutionMode::NonBlocking)
		{
			const FGraphEventRef Done = Queue.Execute_GetEventRef(FMassProcessingContext(EntityManager, /*DeltaSeconds=*/0.f)
				, ENamedThreads::GameThread, UE::Mass::EBlockMainThread::No);
			NumEventsAtReturn = Recorder.NumRecorded.load();
			FTaskGraphInterface::Get().WaitUntilTaskCompletes(Done);
		}
		else
		{
			Queue.Execute(FMassProcessingContext(EntityManager, /*DeltaSeconds=*/0.f), ENamedThreads::GameThread);
			NumEventsAtReturn = Recorder.NumRecorded.load();
		}
		Watchdog.Disarm();
		if (Queue.DebugHoldsAnyReservation())
		{
			Fail(FString::Printf(TEXT("the queue holds a reservation after a %s execution"), ModeName));
		}
		CheckExecution(Scenario, Mode, ExecutingThreadId, NumEventsAtReturn);
	}

	FExecutionWatchdog Watchdog;
};

/**
 * Runs the scenarios of one seed against queues of the suite's test processors.
 * @return the first mismatch, and what the scenarios reached, which is counted for the Reference variant only
 */
template<typename TSuite>
FProcessingQueueRunResult RunDriver(const TSharedPtr<FMassEntityManager>& EntityManager, const int32 Seed, const EProcessingQueueModelVariant Variant)
{
	return TProcessingQueueDriver<TSuite>(EntityManager.ToSharedRef(), Seed, Variant).Run();
}

#if MASS_DO_PARALLEL
/** @return what TProcessingQueueDriver::RunRunnerGateControl reports; empty if nothing */
template<typename TSuite>
FString RunRunnerGateControl(const TSharedPtr<FMassEntityManager>& EntityManager)
{
	return TProcessingQueueDriver<TSuite>(EntityManager.ToSharedRef(), Seeds[0], EProcessingQueueModelVariant::Reference).RunRunnerGateControl();
}

/** @return what TProcessingQueueDriver::RunNestedQueueControl reports; empty if nothing */
template<typename TSuite>
FString RunNestedQueueControl(const TSharedPtr<FMassEntityManager>& EntityManager)
{
	return TProcessingQueueDriver<TSuite>(EntityManager.ToSharedRef(), Seeds[0], EProcessingQueueModelVariant::Reference).RunNestedQueueControl();
}

/** @return what TProcessingQueueDriver::RunReturnedClaimControl reports; empty if nothing */
template<typename TSuite>
FString RunReturnedClaimControl(const TSharedPtr<FMassEntityManager>& EntityManager)
{
	return TProcessingQueueDriver<TSuite>(EntityManager.ToSharedRef(), Seeds[0], EProcessingQueueModelVariant::Reference).RunReturnedClaimControl();
}
#endif // MASS_DO_PARALLEL

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::ProcessingQueueModel

#endif // WITH_MASSENTITY_DEBUG
