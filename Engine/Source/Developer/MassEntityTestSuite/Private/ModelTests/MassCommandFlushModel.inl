// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite.

#include "Delegates/IntegerSequence.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityManager.h"
#include "MassLogging.h"
#include "Math/RandomStream.h"
#include "Misc/Optional.h"

//-----------------------------------------------------------------------------
// Model-based test of deferred command scheduling: which pushed command runs in which flush, and in what order.
// FCommandFlushModel states the scheduling rules in plain containers.
// FCommandFlushDriver applies a seeded random sequence of pushes, appends, cancels and flushes to a real entity manager
// and to the model, and reports the first step on which the order of FMassBatchedCommand::Run calls,
// or the pending state of a buffer, disagrees.
//
// The rules the model states:
// - every entry added to a command of a buffer that is flushed, directly or after any chain of MoveAppend, runs exactly once
// - a push that adds no entry counts as pending and runs nothing
// - within one buffer flush commands run grouped by operation type: Create, Add, ChangeComposition, Set, Remove and Destroy together, None
// - commands pushed to Defer() while a flush runs go to the other manager buffer and run in a later iteration of the same FlushCommands call
// - FlushCommands flushes at most MaxFlushIterations buffers, whatever is pushed during the last one stays pending
// - a flush requested from inside a command's Run runs nothing
// - a cancelled buffer runs nothing
//
// Order inside an operation group is implementation behaviour pinned on purpose, not contract:
// the reused per-type instances by FMassBatchedCommand::GetCommandIndex, then the appended instances in append order.
// The command type index is assigned on a type's first use in the process, so the model reads it from the real code.
// The test's command types keep their indices for the rest of the process: a command type first used after it gets a higher index,
// and a buffer that pushes such a type holds, and sorts on flush, that many more instance slots.
//
// Not covered: what a command does to entities, observers reacting to it, observer locks taken by the flush
// (mass.commands.LockObserversDuringFlushing), pushes into a buffer that is being flushed, the executors' merge order,
// flushes requested off the game thread, during processing or on a manager that is not initialized, the module unload flush.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::CommandFlushModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 600;
constexpr int32 NumForeignBuffers = 3;
/** The budget FMassEntityManager::FlushCommands passes to FlushCommandsImpl. */
constexpr int32 MaxFlushIterations = 5;
/**
 * Only a command pushed outside a flush appends a foreign buffer, and nothing refills a foreign buffer during a flush,
 * so the buffer pending when a flush runs out of iterations holds chain links, which have work.
 */
static_assert(NumForeignBuffers < MaxFlushIterations);
/** Long enough for a chain of reactions to outlast MaxFlushIterations. */
constexpr int32 MaxReactionChainLength = 7;

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range flushes a foreign buffer.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndPush = 42;
constexpr int32 StepRollEndPushUnique = 54;
constexpr int32 StepRollEndAppendForeignToForeign = 64;
constexpr int32 StepRollEndAppendForeignToDefer = 72;
constexpr int32 StepRollEndCancelForeign = 76;
constexpr int32 StepRollEndFlushDefer = 90;
/** One unique command in this many is pushed without work. */
constexpr int32 WorklessUniquePushPeriod = 5;
/** The same for the reaction of a command, the rest of the range is a command that does not react. */
constexpr int32 ReactionRollEndPushToDefer = 15;
constexpr int32 ReactionRollEndNestedFlush = 22;
constexpr int32 ReactionRollEndFlushForeign = 30;

constexpr EMassCommandOperationType Operations[] = {
	EMassCommandOperationType::None,
	EMassCommandOperationType::Create,
	EMassCommandOperationType::Add,
	EMassCommandOperationType::Remove,
	EMassCommandOperationType::ChangeComposition,
	EMassCommandOperationType::Set,
	EMassCommandOperationType::Destroy,
};
constexpr int32 NumOperations = UE_ARRAY_COUNT(Operations);
/** Two command types per operation, so that one group can hold reused instances of different types. */
constexpr int32 NumTypesPerOperation = 2;
constexpr int32 NumTypesPerGeneration = NumOperations * NumTypesPerOperation;
/** A chain link's command type within its generation comes from a multiplicative hash of its id, without the low bits the shift drops. */
constexpr uint32 LinkIdHashMultiplier = 2654435761u;
constexpr int32 LinkIdHashShift = 8;
/**
 * Every seed owns a generation of command types and uses them first in an order derived from the seed.
 * That gives each seed a different relation between type index order and operation order.
 */
constexpr int32 NumGenerations = UE_ARRAY_COUNT(Seeds);
constexpr int32 NumTraceCommandTypes = NumGenerations * NumTypesPerGeneration;

constexpr EMassCommandOperationType GetOperationOfType(const int32 TypeIndex)
{
	return Operations[(TypeIndex % NumTypesPerGeneration) / NumTypesPerOperation];
}

enum class EReactionKind : uint8
{
	None,
	/** Pushes one command to Defer(), which itself reacts with a chain one shorter. */
	PushToDefer,
	/** Calls FMassEntityManager::FlushCommands(). */
	NestedFlush,
	/** Hands a foreign buffer to FMassEntityManager::FlushCommands(Buffer). */
	FlushForeign,
};

/** What a command does to the entity manager when it runs. */
struct FReaction
{
	EReactionKind Kind = EReactionKind::None;
	/** PushToDefer: number of commands still to be pushed by the chain, this push included. */
	int32 ChainLength = 0;
	/** FlushForeign: which foreign buffer is handed over. */
	int32 ForeignIndex = INDEX_NONE;
};

struct FTraceEntry
{
	int32 Id = INDEX_NONE;
	FReaction Reaction;
};

/** The command a PushToDefer reaction of command ParentId pushes. The driver reserves the Ids of a whole chain when it pushes the head. */
struct FChainLink
{
	int32 Id = INDEX_NONE;
	int32 TypeIndex = INDEX_NONE;
	FReaction Reaction;

	FChainLink(const int32 Generation, const int32 ParentId, const FReaction& ParentReaction)
		: Id(ParentId + 1)
		, TypeIndex(Generation * NumTypesPerGeneration
			+ static_cast<int32>((static_cast<uint32>(Id) * LinkIdHashMultiplier) >> LinkIdHashShift) % NumTypesPerGeneration)
	{
		if (ParentReaction.ChainLength > 1)
		{
			Reaction.Kind = EReactionKind::PushToDefer;
			Reaction.ChainLength = ParentReaction.ChainLength - 1;
		}
	}
};

/** Receives every entry a trace command runs. */
struct IRunSink
{
	virtual ~IRunSink() = default;
	virtual void OnRun(const FTraceEntry& Entry, FMassEntityManager& EntityManager) = 0;
	/** A trace command with no entry was run. */
	virtual void OnWorklessRun() = 0;
};

/** The sink of the run in progress. The commands reach it through this pointer since a reused instance is default constructed by the buffer. */
static IRunSink* ActiveRunSink = nullptr;

struct FTraceCommandBase : FMassBatchedCommand
{
	explicit FTraceCommandBase(const EMassCommandOperationType InOperationType)
		: FMassBatchedCommand(InOperationType)
	{
	}

	void Add(const int32 Id, const FReaction& Reaction)
	{
		Entries.Add({ Id, Reaction });
		bHasWork = true;
	}

	virtual void Run(FMassEntityManager& EntityManager) override
	{
		check(ActiveRunSink);
		if (Entries.IsEmpty())
		{
			ActiveRunSink->OnWorklessRun();
		}
		for (const FTraceEntry& Entry : Entries)
		{
			ActiveRunSink->OnRun(Entry, EntityManager);
		}
	}

	virtual void Reset() override
	{
		Entries.Reset();
		FMassBatchedCommand::Reset();
	}

	virtual SIZE_T GetAllocatedSize() const override
	{
		return Entries.GetAllocatedSize();
	}

#if CSV_PROFILER_STATS || WITH_MASSENTITY_DEBUG
	virtual int32 GetNumOperationsStat() const override
	{
		return Entries.Num();
	}
#endif // CSV_PROFILER_STATS || WITH_MASSENTITY_DEBUG

	TArray<FTraceEntry> Entries;
};

/** Pushed with PushCommand: one reused instance per type and buffer. */
template<int32 TypeIndex>
struct TTraceCommand : FTraceCommandBase
{
	TTraceCommand()
		: FTraceCommandBase(GetOperationOfType(TypeIndex))
	{
	}
};

/** Pushed with PushUniqueCommand: one instance per push. */
struct FUniqueTraceCommand : FTraceCommandBase
{
	using FTraceCommandBase::FTraceCommandBase;
};

/** Runtime access to the TTraceCommand instantiations. */
struct FTraceCommandType
{
	void (*Push)(FMassCommandBuffer& Buffer, const int32 Id, const FReaction& Reaction) = nullptr;
	/** The index FMassCommandBuffer files the type's reused instance under. Assigns it when called first for the type. */
	uint32 (*GetCommandIndex)() = nullptr;
};

template<int32 TypeIndex>
static void PushTraceCommand(FMassCommandBuffer& Buffer, const int32 Id, const FReaction& Reaction)
{
	Buffer.PushCommand<TTraceCommand<TypeIndex>>(Id, Reaction);
}

template<int32 TypeIndex>
static uint32 GetTraceCommandIndex()
{
	return FMassBatchedCommand::GetCommandIndex<TTraceCommand<TypeIndex>>();
}

template<typename TSequence>
struct TTraceCommandTypes;

/** A plain array, so that no function takes one argument per type. */
template<int32... TypeIndices>
struct TTraceCommandTypes<TIntegerSequence<int32, TypeIndices...>>
{
	static inline const FTraceCommandType Types[] = {
		FTraceCommandType{ &PushTraceCommand<TypeIndices>, &GetTraceCommandIndex<TypeIndices> }... };
};

static const FTraceCommandType& GetTraceCommandType(const int32 TypeIndex)
{
	return TTraceCommandTypes<TMakeIntegerSequence<int32, NumTraceCommandTypes>>::Types[TypeIndex];
}

enum class ECommandFlushModelVariant : uint8
{
	Reference,
	/** Known-bad: within a group the appended instances run before the reused ones. */
	AppendedBeforeReused,
	/** Known-bad: within a group the reused instances run in the order of their first push to the buffer. */
	ReusedInPushOrder,
	/** Known-bad: Remove runs between Add and ChangeComposition. */
	RemoveBeforeChangeComposition,
	/** Known-bad: FlushCommands flushes one buffer more before giving up. */
	OneMoreIteration,
	/** Known-bad: a push that adds no work does not make its buffer pending. Only the pending state comparison can tell. */
	WorklessPushNotCounted,
	MAX
};

struct FKnownBadVariant
{
	ECommandFlushModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ECommandFlushModelVariant::AppendedBeforeReused, TEXT("running appended instances before reused ones"), TEXT("run order differs") },
	{ ECommandFlushModelVariant::ReusedInPushOrder, TEXT("running reused instances in push order"), TEXT("run order differs") },
	{ ECommandFlushModelVariant::RemoveBeforeChangeComposition, TEXT("running Remove before ChangeComposition"), TEXT("run order differs") },
	{ ECommandFlushModelVariant::OneMoreIteration, TEXT("flushing one buffer more"), TEXT("run order differs") },
	{ ECommandFlushModelVariant::WorklessPushNotCounted, TEXT("not counting a push without work"), TEXT("expected HasPendingCommands") },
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
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == static_cast<int32>(ECommandFlushModelVariant::MAX) - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

struct FCommandFlushModel
{
	struct FInstance
	{
		EMassCommandOperationType Operation = EMassCommandOperationType::None;
		TArray<FTraceEntry> Entries;
	};

	struct FReusedInstance : FInstance
	{
		uint32 CommandIndex = 0;
	};

	struct FBuffer
	{
		/** Instances with work filled by PushCommand, in the order of their first push since the buffer was last emptied. */
		TArray<FReusedInstance> Reused;
		/** Instances from PushUniqueCommand and MoveAppend, in append order. An instance without entries has no work. */
		TArray<FInstance> Appended;
		/** Pushes since the buffer was last emptied. A push that adds no work counts. */
		int32 NumPushes = 0;

		bool HasPendingCommands() const
		{
			return NumPushes > 0;
		}

		void Empty()
		{
			Reused.Reset();
			Appended.Reset();
			NumPushes = 0;
		}
	};

	/** What the generated sequence exercised, so that a test can tell a run that covered a rule from one that did not reach it. */
	struct FCoverage
	{
		/** Buffer flushes in which one group held a reused and an appended instance. */
		int32 NumMixedGroupFlushes = 0;
		/** Buffer flushes in which one group held reused instances whose push order differs from their command index order. */
		int32 NumReorderedGroupFlushes = 0;
		/** Buffer flushes that held a Remove command and a ChangeComposition or Set command. */
		int32 NumRemoveWithChangeCompositionOrSetFlushes = 0;
		/** Buffer flushes with pending pushes of which none had work. */
		int32 NumWorklessFlushes = 0;
		/** Pushes that added no work to a buffer with nothing pending. */
		int32 NumWorklessPushesToIdleBuffer = 0;
		/** FlushCommands calls that gave up with work left to run. */
		int32 NumBudgetExhaustionsWithWorkLeft = 0;
		/** Flushes requested from inside a command while Defer() held work. */
		int32 NumNestedFlushRequestsWithWorkPending = 0;
		/** Foreign buffers with pending commands handed to FlushCommands from inside a command. */
		int32 NumForeignAppendsWhileFlushing = 0;
		int32 NumCommandsPushedWhileFlushing = 0;
	};

	FBuffer ManagerBuffers[2];
	FBuffer ForeignBuffers[NumForeignBuffers];
	int32 OpenedBufferIndex = 0;
	bool bIsFlushing = false;
	/** Set by FlushCommands when it gave up with commands pending. */
	bool bLastFlushExhaustedBudget = false;
	/** Ids in the order the commands are expected to run. */
	TArray<int32> Trace;
	FCoverage Coverage;
	const int32 Generation = 0;
	const ECommandFlushModelVariant Variant = ECommandFlushModelVariant::Reference;

	FCommandFlushModel(const int32 InGeneration, const ECommandFlushModelVariant InVariant)
		: Generation(InGeneration)
		, Variant(InVariant)
	{
	}

	FBuffer& Defer()
	{
		return ManagerBuffers[OpenedBufferIndex];
	}

	void Push(FBuffer& Buffer, const int32 TypeIndex, const int32 Id, const FReaction& Reaction)
	{
		const uint32 CommandIndex = GetTraceCommandType(TypeIndex).GetCommandIndex();
		FReusedInstance* Instance = Buffer.Reused.FindByPredicate([CommandIndex](const FReusedInstance& Candidate)
			{
				return Candidate.CommandIndex == CommandIndex;
			});
		if (Instance == nullptr)
		{
			Instance = &Buffer.Reused.AddDefaulted_GetRef();
			Instance->CommandIndex = CommandIndex;
			Instance->Operation = GetOperationOfType(TypeIndex);
		}
		Instance->Entries.Add({ Id, Reaction });
		++Buffer.NumPushes;
	}

	void PushUnique(FBuffer& Buffer, const EMassCommandOperationType Operation, const TOptional<FTraceEntry>& Entry)
	{
		FInstance& Instance = Buffer.Appended.AddDefaulted_GetRef();
		Instance.Operation = Operation;
		bool bCountPush = true;
		if (Entry.IsSet())
		{
			Instance.Entries.Add(Entry.GetValue());
		}
		else
		{
			Coverage.NumWorklessPushesToIdleBuffer += Buffer.HasPendingCommands() ? 0 : 1;
			bCountPush = Variant != ECommandFlushModelVariant::WorklessPushNotCounted;
		}
		Buffer.NumPushes += bCountPush ? 1 : 0;
	}

	void MoveAppend(FBuffer& Target, FBuffer& Source)
	{
		if (Source.HasPendingCommands())
		{
			for (const FReusedInstance* Instance : GetReusedInVisitOrder(Source))
			{
				Target.Appended.Add(*Instance);
			}
			Target.Appended.Append(MoveTemp(Source.Appended));
			Target.NumPushes += Source.NumPushes;
			Source.Empty();
		}
	}

	void FlushCommands()
	{
		bLastFlushExhaustedBudget = false;
		if (bIsFlushing)
		{
			Coverage.NumNestedFlushRequestsWithWorkPending += HasWork(Defer()) ? 1 : 0;
			return;
		}
		TGuardValue FlushingGuard(bIsFlushing, true);

		const int32 MaxIterations = MaxFlushIterations + (Variant == ECommandFlushModelVariant::OneMoreIteration ? 1 : 0);
		int32 IterationCount = 0;
		do
		{
			FBuffer& BufferToFlush = Defer();
			OpenedBufferIndex = 1 - OpenedBufferIndex;
			FlushBuffer(BufferToFlush);
		} while (Defer().HasPendingCommands() && ++IterationCount < MaxIterations);

		if (IterationCount >= MaxIterations)
		{
			bLastFlushExhaustedBudget = true;
			Coverage.NumBudgetExhaustionsWithWorkLeft += HasWork(Defer()) ? 1 : 0;
		}
	}

	void FlushCommands(FBuffer& ForeignBuffer)
	{
		if (ForeignBuffer.HasPendingCommands())
		{
			Coverage.NumForeignAppendsWhileFlushing += bIsFlushing ? 1 : 0;
			MoveAppend(Defer(), ForeignBuffer);
		}
		FlushCommands();
	}

	bool HasAnythingPending() const
	{
		return ManagerBuffers[0].HasPendingCommands() || ManagerBuffers[1].HasPendingCommands();
	}

private:
	static bool HasWork(const FBuffer& Buffer)
	{
		return Buffer.Reused.Num() > 0 || Buffer.Appended.ContainsByPredicate([](const FInstance& Instance)
			{
				return Instance.Entries.Num() > 0;
			});
	}

	int32 GetGroupOrder(const EMassCommandOperationType Operation) const
	{
		const bool bRemoveEarly = Variant == ECommandFlushModelVariant::RemoveBeforeChangeComposition;
		switch (Operation)
		{
		case EMassCommandOperationType::Create: return 0;
		case EMassCommandOperationType::Add: return 1;
		case EMassCommandOperationType::ChangeComposition: return 3;
		case EMassCommandOperationType::Set: return 4;
		case EMassCommandOperationType::Remove: return bRemoveEarly ? 2 : 5;
		case EMassCommandOperationType::Destroy: return 5;
		case EMassCommandOperationType::None: return 6;
		default: checkNoEntry(); return 6;
		}
	}

	/** @return the buffer's reused instances in the order a flush or a MoveAppend out of the buffer visits them. */
	TArray<const FReusedInstance*> GetReusedInVisitOrder(const FBuffer& Buffer) const
	{
		TArray<const FReusedInstance*> Result;
		Result.Reserve(Buffer.Reused.Num());
		for (const FReusedInstance& Instance : Buffer.Reused)
		{
			Result.Add(&Instance);
		}
		if (Variant != ECommandFlushModelVariant::ReusedInPushOrder)
		{
			Result.StableSort([](const FReusedInstance& A, const FReusedInstance& B)
				{
					return A.CommandIndex < B.CommandIndex;
				});
		}
		return Result;
	}

	void FlushBuffer(FBuffer& Buffer)
	{
		if (!Buffer.HasPendingCommands())
		{
			return;
		}

		TArray<const FInstance*> Order;
		const TArray<const FReusedInstance*> Reused = GetReusedInVisitOrder(Buffer);
		const auto AddAppended = [&Buffer, &Order]()
			{
				for (const FInstance& Instance : Buffer.Appended)
				{
					if (Instance.Entries.Num() > 0)
					{
						Order.Add(&Instance);
					}
				}
			};
		if (Variant == ECommandFlushModelVariant::AppendedBeforeReused)
		{
			AddAppended();
			Order.Append(Reused);
		}
		else
		{
			Order.Append(Reused);
			AddAppended();
		}
		Order.StableSort([this](const FInstance& A, const FInstance& B)
			{
				return GetGroupOrder(A.Operation) < GetGroupOrder(B.Operation);
			});

		RecordCoverage(Buffer, Order.Num());

		// a reaction only touches the opened manager buffer and the foreign buffers, never the buffer being flushed
		for (const FInstance* Instance : Order)
		{
			for (const FTraceEntry& Entry : Instance->Entries)
			{
				Trace.Add(Entry.Id);
				React(Entry);
			}
		}
		Buffer.Empty();
	}

	void React(const FTraceEntry& Entry)
	{
		switch (Entry.Reaction.Kind)
		{
		case EReactionKind::PushToDefer:
		{
			const FChainLink Link(Generation, Entry.Id, Entry.Reaction);
			Push(Defer(), Link.TypeIndex, Link.Id, Link.Reaction);
			++Coverage.NumCommandsPushedWhileFlushing;
			break;
		}
		case EReactionKind::NestedFlush:
			FlushCommands();
			break;
		case EReactionKind::FlushForeign:
			FlushCommands(ForeignBuffers[Entry.Reaction.ForeignIndex]);
			break;
		default:
			break;
		}
	}

	void RecordCoverage(const FBuffer& Buffer, const int32 NumInstancesWithWork)
	{
		Coverage.NumWorklessFlushes += NumInstancesWithWork == 0 ? 1 : 0;

		bool bMixedGroup = false;
		bool bReorderedGroup = false;
		bool bRemove = false;
		bool bChangeCompositionOrSet = false;
		const auto NoteOperation = [&bRemove, &bChangeCompositionOrSet](const EMassCommandOperationType Operation)
			{
				bRemove |= Operation == EMassCommandOperationType::Remove;
				bChangeCompositionOrSet |= Operation == EMassCommandOperationType::ChangeComposition
					|| Operation == EMassCommandOperationType::Set;
			};
		for (int32 ReusedIndex = 0; ReusedIndex < Buffer.Reused.Num(); ++ReusedIndex)
		{
			const FReusedInstance& Instance = Buffer.Reused[ReusedIndex];
			const int32 GroupOrder = GetGroupOrder(Instance.Operation);
			NoteOperation(Instance.Operation);
			bMixedGroup |= Buffer.Appended.ContainsByPredicate([this, GroupOrder](const FInstance& Appended)
				{
					return Appended.Entries.Num() > 0 && GetGroupOrder(Appended.Operation) == GroupOrder;
				});
			for (int32 EarlierIndex = 0; EarlierIndex < ReusedIndex; ++EarlierIndex)
			{
				const FReusedInstance& Earlier = Buffer.Reused[EarlierIndex];
				bReorderedGroup |= GetGroupOrder(Earlier.Operation) == GroupOrder && Earlier.CommandIndex > Instance.CommandIndex;
			}
		}
		for (const FInstance& Instance : Buffer.Appended)
		{
			if (Instance.Entries.Num() > 0)
			{
				NoteOperation(Instance.Operation);
			}
		}
		Coverage.NumMixedGroupFlushes += bMixedGroup ? 1 : 0;
		Coverage.NumReorderedGroupFlushes += bReorderedGroup ? 1 : 0;
		Coverage.NumRemoveWithChangeCompositionOrSetFlushes += (bRemove && bChangeCompositionOrSet) ? 1 : 0;
	}
};

struct FCommandFlushRunResult
{
	/** Empty when the entity manager agreed with the model on every step. */
	FString Mismatch;
	FCommandFlushModel::FCoverage Coverage;
	int32 NumCommandsRun = 0;
	int32 NumCancelledBuffers = 0;
};

/** Something the operation sequences have to reach, so that the tests cannot pass without exercising what they are there for. */
struct FCoverageCheck
{
	const TCHAR* Description;
	bool (*IsReached)(const FCommandFlushRunResult&);
};
/**
 * What the sequence of every seed has to reach: each description completes "Seed <N> ...".
 * Every seed has to reach what each known-bad model of the control test gets wrong, or that test passes by luck.
 */
constexpr FCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("runs commands")
		, [](const FCommandFlushRunResult& Result) { return Result.NumCommandsRun > 0; } },
	{ TEXT("flushes a group holding reused and appended instances")
		, [](const FCommandFlushRunResult& Result) { return Result.Coverage.NumMixedGroupFlushes > 0; } },
	{ TEXT("flushes a group whose reused instances were pushed against their command index order")
		, [](const FCommandFlushRunResult& Result) { return Result.Coverage.NumReorderedGroupFlushes > 0; } },
	{ TEXT("flushes Remove together with ChangeComposition or Set")
		, [](const FCommandFlushRunResult& Result) { return Result.Coverage.NumRemoveWithChangeCompositionOrSetFlushes > 0; } },
	{ TEXT("exhausts the flush budget with work left to run")
		, [](const FCommandFlushRunResult& Result) { return Result.Coverage.NumBudgetExhaustionsWithWorkLeft > 0; } },
	{ TEXT("pushes a command without work to a buffer with nothing pending")
		, [](const FCommandFlushRunResult& Result) { return Result.Coverage.NumWorklessPushesToIdleBuffer > 0; } },
};
/** What the sequences of all seeds together have to reach, checked on the sum AddToTotal builds: each description completes "The sequences ...". */
constexpr FCoverageCheck AllSeedsCoverageChecks[] = {
	{ TEXT("request a flush from inside a command while Defer() holds work")
		, [](const FCommandFlushRunResult& Total) { return Total.Coverage.NumNestedFlushRequestsWithWorkPending > 0; } },
	{ TEXT("flush a buffer whose pending pushes added no work")
		, [](const FCommandFlushRunResult& Total) { return Total.Coverage.NumWorklessFlushes > 0; } },
	{ TEXT("hand a foreign buffer with pending commands to FlushCommands from inside a command")
		, [](const FCommandFlushRunResult& Total) { return Total.Coverage.NumForeignAppendsWhileFlushing > 0; } },
	{ TEXT("push commands while flushing")
		, [](const FCommandFlushRunResult& Total) { return Total.Coverage.NumCommandsPushedWhileFlushing > 0; } },
	{ TEXT("cancel buffers with pending commands")
		, [](const FCommandFlushRunResult& Total) { return Total.NumCancelledBuffers > 0; } },
};

/** Adds to Total what AllSeedsCoverageChecks reads from the run of one seed. */
static void AddToTotal(FCommandFlushRunResult& Total, const FCommandFlushRunResult& Result)
{
	Total.Coverage.NumNestedFlushRequestsWithWorkPending += Result.Coverage.NumNestedFlushRequestsWithWorkPending;
	Total.Coverage.NumWorklessFlushes += Result.Coverage.NumWorklessFlushes;
	Total.Coverage.NumForeignAppendsWhileFlushing += Result.Coverage.NumForeignAppendsWhileFlushing;
	Total.Coverage.NumCommandsPushedWhileFlushing += Result.Coverage.NumCommandsPushedWhileFlushing;
	Total.NumCancelledBuffers += Result.NumCancelledBuffers;
}

/** Applies one seeded operation sequence to an entity manager and to the model. */
struct FCommandFlushDriver : IRunSink
{
	FCommandFlushDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const int32 InSeedIndex, const ECommandFlushModelVariant InVariant)
		: EntityManager(InEntityManager)
		, Model(InSeedIndex, InVariant)
		, RandomStream(Seeds[InSeedIndex])
		, Seed(Seeds[InSeedIndex])
		, Generation(InSeedIndex)
	{
		for (TSharedPtr<FMassCommandBuffer>& Buffer : ForeignBuffers)
		{
			Buffer = MakeShared<FMassCommandBuffer>();
		}
	}

	FCommandFlushRunResult Run()
	{
		TGuardValue SinkGuard(ActiveRunSink, static_cast<IRunSink*>(this));

		if (EntityManager->Defer().HasPendingCommands() || EntityManager->IsFlushingCommands())
		{
			Fail(TEXT("the entity manager has pending commands or is flushing before the first step"));
			return Result;
		}

		AssignCommandIndices();

		for (StepIndex = 0; StepIndex < NumStepsPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
			CompareState();
		}
		bRunningFinalDrain = Result.Mismatch.IsEmpty();

		// nothing may stay pending: a buffer destroyed with pending commands reports through an ensure
		for (int32 ForeignIndex = 0; ForeignIndex < NumForeignBuffers; ++ForeignIndex)
		{
			Cancel(ForeignIndex);
		}
		CompareState();
		for (int32 DrainIndex = 0; Model.HasAnythingPending() && Result.Mismatch.IsEmpty(); ++DrainIndex)
		{
			if (DrainIndex == MaxReactionChainLength + 1)
			{
				Fail(TEXT("the model still has pending commands after the final drain"));
				break;
			}
			FlushCommands();
			CompareState();
		}
		if (!Result.Mismatch.IsEmpty())
		{
			// the model no longer says which of these flushes exhausts the budget
			const FExpectedBudgetError ExpectedBudgetError;
			for (int32 DrainIndex = 0; DrainIndex <= MaxReactionChainLength + 1; ++DrainIndex)
			{
				EntityManager->FlushCommands();
			}
			if (EntityManager->Defer().HasPendingCommands())
			{
				// the next run on this entity manager would report them as its own
				EntityManager->Defer().CancelCommands();
				Result.Mismatch += TEXT("; commands still pending after the cleanup flushes were cancelled");
			}
		}

		Result.Coverage = Model.Coverage;
		return Result;
	}

	//~ Begin IRunSink
	virtual void OnWorklessRun() override
	{
		Fail(TEXT("a flush ran a command that has no work"));
	}

	virtual void OnRun(const FTraceEntry& Entry, FMassEntityManager& InEntityManager) override
	{
		Trace.Add(Entry.Id);
		++Result.NumCommandsRun;

		switch (Entry.Reaction.Kind)
		{
		case EReactionKind::PushToDefer:
		{
			const FChainLink Link(Generation, Entry.Id, Entry.Reaction);
			GetTraceCommandType(Link.TypeIndex).Push(InEntityManager.Defer(), Link.Id, Link.Reaction);
			break;
		}
		case EReactionKind::NestedFlush:
			InEntityManager.FlushCommands();
			break;
		case EReactionKind::FlushForeign:
			InEntityManager.FlushCommands(ForeignBuffers[Entry.Reaction.ForeignIndex]);
			break;
		default:
			break;
		}
	}
	//~ End IRunSink

private:
	/**
	 * Makes the generation's command types draw their command indices in an order derived from the seed.
	 * Only the first call per process and generation has an effect.
	 */
	void AssignCommandIndices() const
	{
		FRandomStream ShuffleStream(Seed);
		TArray<int32> TypeIndices;
		TypeIndices.Reserve(NumTypesPerGeneration);
		for (int32 TypeIndex = 0; TypeIndex < NumTypesPerGeneration; ++TypeIndex)
		{
			TypeIndices.Add(Generation * NumTypesPerGeneration + TypeIndex);
		}
		for (int32 Index = TypeIndices.Num() - 1; Index > 0; --Index)
		{
			TypeIndices.Swap(Index, ShuffleStream.RandRange(0, Index));
		}
		for (const int32 TypeIndex : TypeIndices)
		{
			GetTraceCommandType(TypeIndex).GetCommandIndex();
		}
	}

	FReaction MakeRandomReaction()
	{
		FReaction Reaction;
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (Roll < ReactionRollEndPushToDefer)
		{
			Reaction.Kind = EReactionKind::PushToDefer;
			Reaction.ChainLength = RandomStream.RandRange(1, MaxReactionChainLength);
		}
		else if (Roll < ReactionRollEndNestedFlush)
		{
			Reaction.Kind = EReactionKind::NestedFlush;
		}
		else if (Roll < ReactionRollEndFlushForeign)
		{
			Reaction.Kind = EReactionKind::FlushForeign;
			Reaction.ForeignIndex = RandomStream.RandRange(0, NumForeignBuffers - 1);
		}
		return Reaction;
	}

	/** Reserves the Ids of a command and of every command its reaction chain pushes. */
	int32 AllocateIds(const FReaction& Reaction)
	{
		const int32 Id = NextId;
		NextId += 1 + Reaction.ChainLength;
		return Id;
	}

	/** @param BufferIndex a foreign buffer index, or NumForeignBuffers for Defer(). */
	FMassCommandBuffer& GetBuffer(const int32 BufferIndex) const
	{
		return BufferIndex < NumForeignBuffers ? *ForeignBuffers[BufferIndex] : EntityManager->Defer();
	}

	FCommandFlushModel::FBuffer& GetModelBuffer(const int32 BufferIndex)
	{
		return BufferIndex < NumForeignBuffers ? Model.ForeignBuffers[BufferIndex] : Model.Defer();
	}

	void Step()
	{
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (Roll < StepRollEndPush)
		{
			const int32 BufferIndex = RandomStream.RandRange(0, NumForeignBuffers);
			const int32 TypeIndex = Generation * NumTypesPerGeneration + RandomStream.RandRange(0, NumTypesPerGeneration - 1);
			const FReaction Reaction = MakeRandomReaction();
			const int32 Id = AllocateIds(Reaction);
			Model.Push(GetModelBuffer(BufferIndex), TypeIndex, Id, Reaction);
			GetTraceCommandType(TypeIndex).Push(GetBuffer(BufferIndex), Id, Reaction);
		}
		else if (Roll < StepRollEndPushUnique)
		{
			const int32 BufferIndex = RandomStream.RandRange(0, NumForeignBuffers);
			const EMassCommandOperationType Operation = Operations[RandomStream.RandRange(0, NumOperations - 1)];
			TOptional<FTraceEntry> Entry;
			TUniquePtr<FUniqueTraceCommand> Command = MakeUnique<FUniqueTraceCommand>(Operation);
			// a push that adds no work leaves the buffer with a pending push and nothing to run for it
			if (RandomStream.RandRange(0, WorklessUniquePushPeriod - 1) != 0)
			{
				const FReaction Reaction = MakeRandomReaction();
				Entry = FTraceEntry{ AllocateIds(Reaction), Reaction };
				Command->Add(Entry->Id, Entry->Reaction);
			}
			Model.PushUnique(GetModelBuffer(BufferIndex), Operation, Entry);
			GetBuffer(BufferIndex).PushUniqueCommand(MoveTemp(Command));
		}
		else if (Roll < StepRollEndAppendForeignToForeign)
		{
			const int32 TargetIndex = RandomStream.RandRange(0, NumForeignBuffers - 1);
			const int32 SourceIndex = (TargetIndex + RandomStream.RandRange(1, NumForeignBuffers - 1)) % NumForeignBuffers;
			Model.MoveAppend(Model.ForeignBuffers[TargetIndex], Model.ForeignBuffers[SourceIndex]);
			ForeignBuffers[TargetIndex]->MoveAppend(*ForeignBuffers[SourceIndex]);
		}
		else if (Roll < StepRollEndAppendForeignToDefer)
		{
			const int32 SourceIndex = RandomStream.RandRange(0, NumForeignBuffers - 1);
			Model.MoveAppend(Model.Defer(), Model.ForeignBuffers[SourceIndex]);
			EntityManager->AppendCommands(ForeignBuffers[SourceIndex]);
		}
		else if (Roll < StepRollEndCancelForeign)
		{
			const int32 ForeignIndex = RandomStream.RandRange(0, NumForeignBuffers - 1);
			Result.NumCancelledBuffers += Model.ForeignBuffers[ForeignIndex].HasPendingCommands() ? 1 : 0;
			Cancel(ForeignIndex);
		}
		else if (Roll < StepRollEndFlushDefer)
		{
			FlushCommands();
		}
		else
		{
			const int32 ForeignIndex = RandomStream.RandRange(0, NumForeignBuffers - 1);
			Model.FlushCommands(Model.ForeignBuffers[ForeignIndex]);
			FlushReal([this, ForeignIndex]()
				{
					EntityManager->FlushCommands(ForeignBuffers[ForeignIndex]);
				});
		}
	}

	void Cancel(const int32 ForeignIndex)
	{
		Model.ForeignBuffers[ForeignIndex].Empty();
		ForeignBuffers[ForeignIndex]->CancelCommands();
	}

	void FlushCommands()
	{
		Model.FlushCommands();
		FlushReal([this]()
			{
				EntityManager->FlushCommands();
			});
	}

	/**
	 * Silences the error FlushCommandsImpl reports an exhausted budget with, which the sequence causes on purpose.
	 * Every other LogMass message below Fatal is silenced with it for as long as an instance lives.
	 */
#if !NO_LOGGING
	struct FExpectedBudgetError
	{
		FLogScopedVerbosityOverride Override{ &LogMass, ELogVerbosity::Fatal };
	};
#else
	struct FExpectedBudgetError
	{
		FExpectedBudgetError()
		{
		}
	};
#endif // !NO_LOGGING

	/**
	 * The model has flushed already, so the reference model knows whether the entity manager is about to exhaust its budget.
	 * A known-bad model does not, so every flush of its run is silenced.
	 */
	template<typename TFlush>
	void FlushReal(TFlush&& Flush)
	{
		TOptional<FExpectedBudgetError> ExpectedBudgetError;
		if (Model.bLastFlushExhaustedBudget || Model.Variant != ECommandFlushModelVariant::Reference)
		{
			ExpectedBudgetError.Emplace();
		}
		Flush();
	}

	void CompareState()
	{
		if (!Result.Mismatch.IsEmpty())
		{
			return;
		}

		if (Trace != Model.Trace)
		{
			int32 FirstDifference = 0;
			while (FirstDifference < Trace.Num() && FirstDifference < Model.Trace.Num() && Trace[FirstDifference] == Model.Trace[FirstDifference])
			{
				++FirstDifference;
			}
			const auto DescribeAt = [FirstDifference](const TArray<int32>& InTrace)
				{
					return InTrace.IsValidIndex(FirstDifference) ? FString::Printf(TEXT("command %d"), InTrace[FirstDifference])
						: FString(TEXT("nothing"));
				};
			Fail(FString::Printf(TEXT("run order differs at position %d: expected %s, got %s (expected %d runs, got %d)")
				, FirstDifference, *DescribeAt(Model.Trace), *DescribeAt(Trace), Model.Trace.Num(), Trace.Num()));
			return;
		}
		Trace.Reset();
		Model.Trace.Reset();

		for (int32 BufferIndex = 0; BufferIndex <= NumForeignBuffers; ++BufferIndex)
		{
			const bool bExpectedPending = GetModelBuffer(BufferIndex).HasPendingCommands();
			if (GetBuffer(BufferIndex).HasPendingCommands() != bExpectedPending)
			{
				const FString BufferName = BufferIndex < NumForeignBuffers ? FString::Printf(TEXT("foreign buffer %d"), BufferIndex)
					: FString(TEXT("Defer()"));
				Fail(FString::Printf(TEXT("%s: expected HasPendingCommands to be %d"), *BufferName, bExpectedPending));
				return;
			}
		}
		if (EntityManager->IsFlushingCommands())
		{
			Fail(TEXT("the entity manager reports a flush in progress between steps"));
		}
	}

	void Fail(const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = bRunningFinalDrain
				? FString::Printf(TEXT("seed %d, final drain after the last step: %s"), Seed, *Description)
				: FString::Printf(TEXT("seed %d, step %d: %s"), Seed, StepIndex, *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	TSharedPtr<FMassCommandBuffer> ForeignBuffers[NumForeignBuffers];
	FCommandFlushModel Model;
	FRandomStream RandomStream;
	/** Ids in the order the commands ran. */
	TArray<int32> Trace;
	FCommandFlushRunResult Result;
	const int32 Seed = 0;
	const int32 Generation = 0;
	int32 StepIndex = 0;
	int32 NextId = 0;
	/** Set once every step ran without a mismatch, what fails after that is not a step. */
	bool bRunningFinalDrain = false;
};

static TArray<int32> GetSeedIndicesToRun()
{
	TArray<int32> SeedIndices;
	for (int32 SeedIndex = 0; SeedIndex < UE_ARRAY_COUNT(Seeds); ++SeedIndex)
	{
		if (Seeds[SeedIndex] == SingleSeedToRun)
		{
			return { SeedIndex };
		}
		SeedIndices.Add(SeedIndex);
	}
	return SingleSeedToRun != 0 ? TArray<int32>() : SeedIndices;
}

} // namespace UE::Mass::ModelTests::CommandFlushModel
