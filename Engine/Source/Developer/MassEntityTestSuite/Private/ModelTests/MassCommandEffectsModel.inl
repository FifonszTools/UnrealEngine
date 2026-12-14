// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityManager.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// Model-based test of what one flush of deferred commands does to the entities the commands name.
// FCommandEffectsModel states, per entity, whether it is valid, which of three elements it has, and which values its fragments may hold.
// FCommandEffectsDriver pushes a seeded random batch of commands to the entity manager's deferred buffer, flushes it,
// applies the same batch to the model, and reports the first flush after which the two disagree.
//
// The rules the model states:
// - the commands of a flush take effect by operation group, whatever the order they were pushed in:
//   build, then add, then tag swaps, then value writes, then removals and destruction
// - a command naming an entity that is not valid when its group runs does nothing, and repeated names of one entity in one command fold into one
// - an added fragment holds its default constructed value
// - an add of an element the entity has, and a removal of one it lacks, change nothing and keep the fragment's value
// - a tag swap removes the old tag and adds the new one, whether or not the entity had the old one
// - a fragment instance command adds the fragment to an entity that lacks it
// - deferred functions of one operation group run in the order they were pushed, so the last value written by one stays
// - an entity built and destroyed by one flush is not valid after it
//
// Pinned as current behaviour, not as contract:
// - command types of one operation group run in the order of FMassBatchedCommand::GetCommandIndex,
//   which decides between two swaps of the same tags in opposite directions, and between a fragment instance command and a deferred function
// - that index is given out on a type's first use by the module that uses it, so the driver reads it at run time and two modules can differ
//
// Left open, the current choice is arbitrary:
// - of several fragment instance commands naming one entity in one flush, the model accepts whichever value stays
//
// Not covered: observers and what they are told, commands pushed while flushing, appended and foreign buffers,
// flushes while processing, reserved entities that no command of the flush builds, an entity named by two build commands,
// fragment instance commands naming an entity that is not valid, synchronous changes between the push and the flush,
// shared fragments, archetype groups, sparse elements, batched pushes, commands run from more than one thread.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::CommandEffectsModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumFlushesPerSeed = 200;
/** A flush that starts with this many valid entities creates and reserves none, so a few more than this can be valid. */
constexpr int32 MaxValidEntities = 24;
/** A flush that starts with fewer valid entities than this always creates one. */
constexpr int32 MinValidEntities = 4;
/** The chance, in percent, that a flush with room for it creates an entity. */
constexpr int32 CreateEntityPercent = 40;
/** The chance, in percent, that a command which may name a stale handle does. */
constexpr int32 StaleHandlePercent = 12;
/** The chance, in percent, that a command repeats the type and entity of an earlier command of its flush. */
constexpr int32 RepeatCommandPercent = 20;
constexpr int32 MaxReservedEntitiesPerFlush = 3;
constexpr int32 MaxCommandsPerFlush = 20;
/** The handles of destroyed entities the driver keeps to name in later commands. */
constexpr int32 MaxStaleHandles = 8;

enum class ECommandType : uint8
{
	/** Create group: builds a reserved entity with an Int fragment of the command's value. */
	Build,
	AddFloat,
	AddTagA,
	AddTagB,
	SwapTagAToB,
	SwapTagBToA,
	/** Set group: a fragment instance command carrying an Int fragment of the command's value. */
	SetIntInstance,
	/** Set group: a fragment instance command carrying a Float fragment of the command's value. */
	SetFloatInstance,
	/** Set group: a deferred function that writes the command's value to the Int fragment of an active entity. */
	SetIntFunction,
	RemoveFloat,
	RemoveTagA,
	RemoveTagB,
	Destroy,
	MAX
};

struct FCommand
{
	ECommandType Type = ECommandType::MAX;
	FMassEntityHandle Entity;
	int32 Value = 0;
};

/** The part of the run order that the operation groups leave open. */
struct FCommandTypeOrder
{
	bool bSwapTagAToBRunsFirst = false;
	bool bIntInstancesRunBeforeFunctions = false;
};

enum class ECommandEffectsModelVariant : uint8
{
	Reference,
	/** Known-bad: removals take effect before adds. */
	RemovalsRunBeforeAdds,
	/** Known-bad: the value an entity is built with replaces the values written to it by the same flush. */
	BuildValueReplacesWrites,
	/** Known-bad: of the deferred functions writing to one entity, the first one's value stays. */
	FirstFunctionValueStays,
	/** Known-bad: a tag swap does nothing to an entity that lacks the old tag. */
	SwapNeedsOldTag,
	/** Known-bad: a fragment instance command does nothing to an entity that lacks the fragment. */
	InstancesNeedFragment,
	/** Known-bad: an entity built by a flush is not destroyed by it. */
	BuiltEntitySurvivesDestroy,
	/** Known-bad: an add of a fragment the entity has resets the fragment's value. */
	AddResetsPresentFragment,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(ECommandEffectsModelVariant::MAX);

struct FKnownBadVariant
{
	ECommandEffectsModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ ECommandEffectsModelVariant::RemovalsRunBeforeAdds, TEXT("whose removals run before adds"), TEXT("expected the entity to have") },
	{ ECommandEffectsModelVariant::BuildValueReplacesWrites, TEXT("whose build value replaces later writes"), TEXT("expected Int value") },
	{ ECommandEffectsModelVariant::FirstFunctionValueStays, TEXT("keeping the first deferred function's value"), TEXT("expected Int value") },
	{ ECommandEffectsModelVariant::SwapNeedsOldTag, TEXT("whose tag swap needs the old tag"), TEXT("expected the entity to have tag") },
	{ ECommandEffectsModelVariant::InstancesNeedFragment, TEXT("whose fragment instance command needs the fragment")
		, TEXT("expected the entity to have a Float fragment") },
	{ ECommandEffectsModelVariant::BuiltEntitySurvivesDestroy, TEXT("whose built entity survives the flush's destroy")
		, TEXT("expected the entity to be valid and built") },
	{ ECommandEffectsModelVariant::AddResetsPresentFragment, TEXT("whose add resets a fragment the entity has"), TEXT("expected Float value") },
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

struct FCommandEffectsModel
{
	enum class EEntityState : uint8
	{
		Reserved,
		Valid,
		Destroyed
	};

	using FValues = TArray<int32, TInlineAllocator<4>>;

	struct FEntity
	{
		EEntityState State = EEntityState::Reserved;
		bool bHasFloat = false;
		bool bHasTagA = false;
		bool bHasTagB = false;
		/** The values the Int fragment may hold, one unless the model leaves the choice open. */
		FValues IntValues;
		/** The values the Float fragment may hold while bHasFloat. */
		FValues FloatValues;
	};

	/** What the generated sequence exercised. */
	struct FCoverage
	{
		/** Entities a flush leaves in a state that a known-bad variant gets wrong in a way the comparison reports, per variant. */
		int32 NumEntitiesVariantGetsWrong[NumVariants] = {};
		/** Entities a flush leaves in a state that the comparison would report had the two tag swaps run in the other order. */
		int32 NumEntitiesShowingSwapOrder = 0;
		/** Same, for the order of the Int fragment instance command and the deferred functions. */
		int32 NumEntitiesShowingIntWriteOrder = 0;
		int32 NumCommandsNamingStaleHandles = 0;
		/** Entities valid after a flush in which the model accepts several Int values for them. */
		int32 NumEntitiesWithSeveralInstanceValues = 0;
	};

	TMap<FMassEntityHandle, FEntity> Entities;
	FCoverage Coverage;

	static int32 GetDefaultFloatValue()
	{
		return static_cast<int32>(FTestFragment_Float().Value);
	}

	static bool IsDisjoint(const FValues& A, const FValues& B)
	{
		for (const int32 Value : A)
		{
			if (B.Contains(Value))
			{
				return false;
			}
		}
		return true;
	}

	/** @return whether a manager that agrees with A is reported when compared with B. */
	static bool IsReportedDifference(const FEntity& A, const FEntity& B)
	{
		if (A.State != B.State)
		{
			return true;
		}
		if (A.State != EEntityState::Valid)
		{
			return false;
		}
		return A.bHasFloat != B.bHasFloat || A.bHasTagA != B.bHasTagA || A.bHasTagB != B.bHasTagB
			|| IsDisjoint(A.IntValues, B.IntValues) || (A.bHasFloat && IsDisjoint(A.FloatValues, B.FloatValues));
	}

	/** Applies the commands of one flush that name Handle to Entity. */
	static void ApplyFlush(const FMassEntityHandle Handle, FEntity& Entity, const TConstArrayView<FCommand> Commands
		, const FCommandTypeOrder& Order, const ECommandEffectsModelVariant Variant, FCoverage* Coverage)
	{
		bool bHasCommand[static_cast<int32>(ECommandType::MAX)] = {};
		FValues IntInstanceValues;
		FValues IntFunctionValues;
		FValues FloatInstanceValues;
		int32 BuildValue = 0;
		for (const FCommand& Command : Commands)
		{
			if (Command.Entity != Handle)
			{
				continue;
			}
			bHasCommand[static_cast<int32>(Command.Type)] = true;
			switch (Command.Type)
			{
			case ECommandType::Build:
				BuildValue = Command.Value;
				break;
			case ECommandType::SetIntInstance:
				IntInstanceValues.Add(Command.Value);
				break;
			case ECommandType::SetIntFunction:
				IntFunctionValues.Add(Command.Value);
				break;
			case ECommandType::SetFloatInstance:
				FloatInstanceValues.Add(Command.Value);
				break;
			default:
				break;
			}
		}
		const auto Has = [&bHasCommand](const ECommandType Type)
		{
			return bHasCommand[static_cast<int32>(Type)];
		};

		const bool bBuilt = Has(ECommandType::Build);
		if (bBuilt)
		{
			check(Entity.State == EEntityState::Reserved);
			Entity.State = EEntityState::Valid;
			Entity.IntValues = { BuildValue };
		}
		if (Entity.State != EEntityState::Valid)
		{
			return;
		}

		const auto ApplyRemovals = [&Entity, &Has]()
		{
			if (Has(ECommandType::RemoveFloat))
			{
				Entity.bHasFloat = false;
				Entity.FloatValues.Reset();
			}
			Entity.bHasTagA = Entity.bHasTagA && !Has(ECommandType::RemoveTagA);
			Entity.bHasTagB = Entity.bHasTagB && !Has(ECommandType::RemoveTagB);
		};
		if (Variant == ECommandEffectsModelVariant::RemovalsRunBeforeAdds)
		{
			ApplyRemovals();
		}

		if (Has(ECommandType::AddFloat) && (!Entity.bHasFloat || Variant == ECommandEffectsModelVariant::AddResetsPresentFragment))
		{
			Entity.bHasFloat = true;
			Entity.FloatValues = { GetDefaultFloatValue() };
		}
		Entity.bHasTagA = Entity.bHasTagA || Has(ECommandType::AddTagA);
		Entity.bHasTagB = Entity.bHasTagB || Has(ECommandType::AddTagB);

		const auto ApplySwap = [Variant](bool& bHasOldTag, bool& bHasNewTag)
		{
			if (bHasOldTag || Variant != ECommandEffectsModelVariant::SwapNeedsOldTag)
			{
				bHasOldTag = false;
				bHasNewTag = true;
			}
		};
		if (Has(ECommandType::SwapTagAToB) && Order.bSwapTagAToBRunsFirst)
		{
			ApplySwap(Entity.bHasTagA, Entity.bHasTagB);
		}
		if (Has(ECommandType::SwapTagBToA))
		{
			ApplySwap(Entity.bHasTagB, Entity.bHasTagA);
		}
		if (Has(ECommandType::SwapTagAToB) && !Order.bSwapTagAToBRunsFirst)
		{
			ApplySwap(Entity.bHasTagA, Entity.bHasTagB);
		}

		const auto ApplyIntFunctions = [&Entity, &IntFunctionValues, Variant]()
		{
			if (IntFunctionValues.Num() > 0)
			{
				const bool bFirstValueStays = Variant == ECommandEffectsModelVariant::FirstFunctionValueStays;
				Entity.IntValues = { bFirstValueStays ? IntFunctionValues[0] : IntFunctionValues.Last() };
			}
		};
		if (!Order.bIntInstancesRunBeforeFunctions)
		{
			ApplyIntFunctions();
		}
		if (IntInstanceValues.Num() > 0)
		{
			Entity.IntValues = IntInstanceValues;
		}
		if (Order.bIntInstancesRunBeforeFunctions)
		{
			ApplyIntFunctions();
		}
		if (FloatInstanceValues.Num() > 0 && (Entity.bHasFloat || Variant != ECommandEffectsModelVariant::InstancesNeedFragment))
		{
			Entity.bHasFloat = true;
			Entity.FloatValues = FloatInstanceValues;
		}
		if (bBuilt && Variant == ECommandEffectsModelVariant::BuildValueReplacesWrites)
		{
			Entity.IntValues = { BuildValue };
		}
		if (Variant != ECommandEffectsModelVariant::RemovalsRunBeforeAdds)
		{
			ApplyRemovals();
		}
		if (Has(ECommandType::Destroy) && !(bBuilt && Variant == ECommandEffectsModelVariant::BuiltEntitySurvivesDestroy))
		{
			Entity = FEntity();
			Entity.State = EEntityState::Destroyed;
		}
		if (Coverage != nullptr && Entity.State == EEntityState::Valid)
		{
			Coverage->NumEntitiesWithSeveralInstanceValues += Entity.IntValues.Num() > 1 ? 1 : 0;
		}
	}
};

struct FCommandEffectsRunResult
{
	/** Empty when the entity manager agreed with the model after every flush. */
	FString Mismatch;
	FCommandEffectsModel::FCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FCommandEffectsRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("runs a flush whose result shows the order of the two tag swaps")
		, [](const FCommandEffectsRunResult& Result) { return Result.Coverage.NumEntitiesShowingSwapOrder > 0; } },
	{ TEXT("runs a flush whose result shows the order of the instance command and the functions")
		, [](const FCommandEffectsRunResult& Result) { return Result.Coverage.NumEntitiesShowingIntWriteOrder > 0; } },
	{ TEXT("pushes commands naming destroyed entities")
		, [](const FCommandEffectsRunResult& Result) { return Result.Coverage.NumCommandsNamingStaleHandles > 0; } },
	{ TEXT("names an entity in several Int fragment instance commands of one flush")
		, [](const FCommandEffectsRunResult& Result) { return Result.Coverage.NumEntitiesWithSeveralInstanceValues > 0; } },
};

/** Applies one seeded sequence of command batches to an entity manager and to the model. */
struct FCommandEffectsDriver
{
	using EEntityState = FCommandEffectsModel::EEntityState;
	using FIntInstancesCommand = FMassCommandAddFragmentInstances<FTestFragment_Int>;
	/** Bits of an index into Archetypes. */
	static constexpr int32 FloatBit = 1;
	static constexpr int32 TagABit = 2;
	static constexpr int32 TagBBit = 4;
	static constexpr int32 NumCompositions = 8;

	FCommandEffectsDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const int32 InSeed, const ECommandEffectsModelVariant InVariant)
		: EntityManager(InEntityManager)
		, RandomStream(InSeed)
		, Variant(InVariant)
		, Seed(InSeed)
	{
		for (int32 CompositionIndex = 0; CompositionIndex < NumCompositions; ++CompositionIndex)
		{
			TArray<const UScriptStruct*, TInlineAllocator<4>> ElementTypes = { FTestFragment_Int::StaticStruct() };
			if (CompositionIndex & FloatBit)
			{
				ElementTypes.Add(FTestFragment_Float::StaticStruct());
			}
			if (CompositionIndex & TagABit)
			{
				ElementTypes.Add(FTestTag_A::StaticStruct());
			}
			if (CompositionIndex & TagBBit)
			{
				ElementTypes.Add(FTestTag_B::StaticStruct());
			}
			Archetypes[CompositionIndex] = EntityManager->CreateArchetype(ElementTypes);
		}

		using FSwapTagAToB = FMassCommandSwapTags<FTestTag_A, FTestTag_B>;
		using FSwapTagBToA = FMassCommandSwapTags<FTestTag_B, FTestTag_A>;
		Order.bSwapTagAToBRunsFirst = FMassBatchedCommand::GetCommandIndex<FSwapTagAToB>() < FMassBatchedCommand::GetCommandIndex<FSwapTagBToA>();
		Order.bIntInstancesRunBeforeFunctions = FMassBatchedCommand::GetCommandIndex<FIntInstancesCommand>()
			< FMassBatchedCommand::GetCommandIndex<FMassDeferredSetCommand>();
	}

	FCommandEffectsRunResult Run()
	{
		for (StepIndex = 0; StepIndex < NumFlushesPerSeed && Result.Mismatch.IsEmpty(); ++StepIndex)
		{
			Step();
		}
		Result.Coverage = Model.Coverage;

		// leaves the entity manager without the commands and entities of this run, for the next run on it
		EntityManager->Defer().CancelCommands();
		// after a run that stopped on a mismatch the model can hold reserved entities, which the call releases, and stale handles, which it skips
		TArray<FMassEntityHandle> Handles;
		Model.Entities.GenerateKeyArray(Handles);
		EntityManager->BatchDestroyEntities(Handles);
		return Result;
	}

private:
	/** Never 0 and never repeated, so that any two writes differ, and differ from a default constructed fragment. */
	int32 MakeValue()
	{
		return ++LastValue;
	}

	void Step()
	{
		TArray<FMassEntityHandle> Targets;
		for (const TPair<FMassEntityHandle, FCommandEffectsModel::FEntity>& Pair : Model.Entities)
		{
			Targets.Add(Pair.Key);
		}

		if (Targets.Num() < MaxValidEntities && (Targets.Num() < MinValidEntities || RandomStream.RandRange(0, 99) < CreateEntityPercent))
		{
			const FMassEntityHandle Handle = EntityManager->CreateEntity(Archetypes[0]);
			FCommandEffectsModel::FEntity& Entity = Model.Entities.Add(Handle);
			Entity.State = EEntityState::Valid;
			Entity.IntValues = { MakeValue() };
			EntityManager->GetFragmentDataChecked<FTestFragment_Int>(Handle).Value = Entity.IntValues[0];
			Targets.Add(Handle);
		}

		TArray<FCommand> Commands;
		const int32 NumToReserve = Targets.Num() < MaxValidEntities ? RandomStream.RandRange(0, MaxReservedEntitiesPerFlush) : 0;
		for (int32 ReservedIndex = 0; ReservedIndex < NumToReserve; ++ReservedIndex)
		{
			const FMassEntityHandle Handle = EntityManager->ReserveEntity();
			Model.Entities.Add(Handle);
			Targets.Add(Handle);
			Commands.Add({ ECommandType::Build, Handle, MakeValue() });
		}

		const int32 NumCommands = RandomStream.RandRange(1, MaxCommandsPerFlush);
		for (int32 CommandIndex = 0; CommandIndex < NumCommands; ++CommandIndex)
		{
			FCommand Command;
			Command.Type = static_cast<ECommandType>(RandomStream.RandRange(static_cast<int32>(ECommandType::Build) + 1
				, static_cast<int32>(ECommandType::MAX) - 1));
			Command.Value = MakeValue();
			// a fragment instance command logs a warning for a handle that is not valid
			const bool bMayNameStaleHandle = Command.Type != ECommandType::SetIntInstance && Command.Type != ECommandType::SetFloatInstance;
			if (bMayNameStaleHandle && StaleHandles.Num() > 0 && RandomStream.RandRange(0, 99) < StaleHandlePercent)
			{
				Command.Entity = StaleHandles[RandomStream.RandRange(0, StaleHandles.Num() - 1)];
			}
			else
			{
				Command.Entity = Targets[RandomStream.RandRange(0, Targets.Num() - 1)];
			}
			// repeats of one command type on one entity are what the order inside a group shows in
			const FCommand& Earlier = Commands.Num() > 0 ? Commands[RandomStream.RandRange(0, Commands.Num() - 1)] : Command;
			if (Earlier.Type != ECommandType::Build && RandomStream.RandRange(0, 99) < RepeatCommandPercent)
			{
				Command.Type = Earlier.Type;
				Command.Entity = Earlier.Entity;
			}
			Model.Coverage.NumCommandsNamingStaleHandles += StaleHandles.Contains(Command.Entity) ? 1 : 0;
			Commands.Add(Command);
		}
		for (int32 CommandIndex = 0; CommandIndex < Commands.Num(); ++CommandIndex)
		{
			Commands.Swap(CommandIndex, RandomStream.RandRange(CommandIndex, Commands.Num() - 1));
		}

		for (const FCommand& Command : Commands)
		{
			Push(Command);
		}
		EntityManager->FlushCommands();

		for (TPair<FMassEntityHandle, FCommandEffectsModel::FEntity>& Pair : Model.Entities)
		{
			const FCommandEffectsModel::FEntity EntityBefore = Pair.Value;
			FCommandEffectsModel::ApplyFlush(Pair.Key, Pair.Value, Commands, Order, Variant, &Model.Coverage);
			if (Variant != ECommandEffectsModelVariant::Reference)
			{
				continue;
			}
			for (int32 VariantIndex = 0; VariantIndex < NumVariants; ++VariantIndex)
			{
				FCommandEffectsModel::FEntity EntityOfVariant = EntityBefore;
				FCommandEffectsModel::ApplyFlush(Pair.Key, EntityOfVariant, Commands, Order, static_cast<ECommandEffectsModelVariant>(VariantIndex)
					, nullptr);
				const bool bReported = FCommandEffectsModel::IsReportedDifference(Pair.Value, EntityOfVariant);
				Model.Coverage.NumEntitiesVariantGetsWrong[VariantIndex] += bReported ? 1 : 0;
			}

			FCommandTypeOrder SwapsFlipped = Order;
			SwapsFlipped.bSwapTagAToBRunsFirst = !Order.bSwapTagAToBRunsFirst;
			FCommandEffectsModel::FEntity EntityOfOtherOrder = EntityBefore;
			FCommandEffectsModel::ApplyFlush(Pair.Key, EntityOfOtherOrder, Commands, SwapsFlipped, Variant, nullptr);
			Model.Coverage.NumEntitiesShowingSwapOrder += FCommandEffectsModel::IsReportedDifference(Pair.Value, EntityOfOtherOrder) ? 1 : 0;

			FCommandTypeOrder IntWritesFlipped = Order;
			IntWritesFlipped.bIntInstancesRunBeforeFunctions = !Order.bIntInstancesRunBeforeFunctions;
			EntityOfOtherOrder = EntityBefore;
			FCommandEffectsModel::ApplyFlush(Pair.Key, EntityOfOtherOrder, Commands, IntWritesFlipped, Variant, nullptr);
			Model.Coverage.NumEntitiesShowingIntWriteOrder += FCommandEffectsModel::IsReportedDifference(Pair.Value, EntityOfOtherOrder) ? 1 : 0;
		}

		Compare();
	}

	void Push(const FCommand& Command)
	{
		FMassCommandBuffer& Buffer = EntityManager->Defer();
		switch (Command.Type)
		{
		case ECommandType::Build:
			Buffer.PushCommand<FMassCommandBuildEntity<FTestFragment_Int>>(Command.Entity, FTestFragment_Int(Command.Value));
			break;
		case ECommandType::AddFloat:
			Buffer.AddFragment<FTestFragment_Float>(Command.Entity);
			break;
		case ECommandType::AddTagA:
			Buffer.AddTag<FTestTag_A>(Command.Entity);
			break;
		case ECommandType::AddTagB:
			Buffer.AddTag<FTestTag_B>(Command.Entity);
			break;
		case ECommandType::SwapTagAToB:
			Buffer.SwapTags<FTestTag_A, FTestTag_B>(Command.Entity);
			break;
		case ECommandType::SwapTagBToA:
			Buffer.SwapTags<FTestTag_B, FTestTag_A>(Command.Entity);
			break;
		case ECommandType::SetIntInstance:
			Buffer.PushCommand<FIntInstancesCommand>(Command.Entity, FTestFragment_Int(Command.Value));
			break;
		case ECommandType::SetFloatInstance:
			Buffer.PushCommand<FMassCommandAddFragmentInstances<FTestFragment_Float>>(Command.Entity
				, FTestFragment_Float(static_cast<float>(Command.Value)));
			break;
		case ECommandType::SetIntFunction:
			Buffer.PushCommand<FMassDeferredSetCommand>([Entity = Command.Entity, Value = Command.Value](FMassEntityManager& Manager)
				{
					// an active entity without the fragment is for Compare to report
					FTestFragment_Int* Fragment = Manager.IsEntityActive(Entity) ? Manager.GetFragmentDataPtr<FTestFragment_Int>(Entity) : nullptr;
					if (Fragment)
					{
						Fragment->Value = Value;
					}
				});
			break;
		case ECommandType::RemoveFloat:
			Buffer.RemoveFragment<FTestFragment_Float>(Command.Entity);
			break;
		case ECommandType::RemoveTagA:
			Buffer.RemoveTag<FTestTag_A>(Command.Entity);
			break;
		case ECommandType::RemoveTagB:
			Buffer.RemoveTag<FTestTag_B>(Command.Entity);
			break;
		case ECommandType::Destroy:
			Buffer.DestroyEntity(Command.Entity);
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	bool CompareElement(const FMassEntityHandle Handle, const UScriptStruct* ElementType, const TCHAR* ElementName, const bool bExpected)
	{
		if (EntityManager->DoesEntityHaveElement(Handle, ElementType) != bExpected)
		{
			Fail(Handle, FString::Printf(TEXT("expected the entity to have %s: %d"), ElementName, bExpected));
			return false;
		}
		return true;
	}

	static FString DescribeValues(const FCommandEffectsModel::FValues& Values)
	{
		return FString::JoinBy(Values, TEXT(" or "), [](const int32 Value) -> FString
			{
				return FString::FromInt(Value);
			});
	}

	void Compare()
	{
		if (EntityManager->Defer().HasPendingCommands() || EntityManager->IsFlushingCommands())
		{
			Fail(FMassEntityHandle(), TEXT("commands are pending after the flush"));
			return;
		}

		for (auto It = Model.Entities.CreateIterator(); It; ++It)
		{
			const FMassEntityHandle Handle = It.Key();
			FCommandEffectsModel::FEntity& Entity = It.Value();
			const bool bExpectValid = Entity.State == EEntityState::Valid;
			if (EntityManager->IsEntityValid(Handle) != bExpectValid || EntityManager->IsEntityActive(Handle) != bExpectValid)
			{
				Fail(Handle, FString::Printf(TEXT("expected the entity to be valid and built: %d"), bExpectValid));
				return;
			}
			if (!bExpectValid)
			{
				if (StaleHandles.Num() == MaxStaleHandles)
				{
					StaleHandles.RemoveAt(0, EAllowShrinking::No);
				}
				StaleHandles.Add(Handle);
				It.RemoveCurrent();
				continue;
			}

			if (!CompareElement(Handle, FTestFragment_Float::StaticStruct(), TEXT("a Float fragment"), Entity.bHasFloat)
				|| !CompareElement(Handle, FTestTag_A::StaticStruct(), TEXT("tag A"), Entity.bHasTagA)
				|| !CompareElement(Handle, FTestTag_B::StaticStruct(), TEXT("tag B"), Entity.bHasTagB))
			{
				return;
			}

			const int32 CompositionIndex = (Entity.bHasFloat ? FloatBit : 0) | (Entity.bHasTagA ? TagABit : 0) | (Entity.bHasTagB ? TagBBit : 0);
			if (EntityManager->GetArchetypeForEntity(Handle) != Archetypes[CompositionIndex])
			{
				Fail(Handle, TEXT("the entity is not in the archetype of the elements the model gives it"));
				return;
			}

			const FTestFragment_Int* IntFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(Handle);
			if (IntFragment == nullptr || !Entity.IntValues.Contains(IntFragment->Value))
			{
				Fail(Handle, FString::Printf(TEXT("expected Int value %s, got %d"), *DescribeValues(Entity.IntValues)
					, IntFragment ? IntFragment->Value : 0));
				return;
			}
			// where the model leaves the choice open it goes on with the value the entity manager chose
			Entity.IntValues = { IntFragment->Value };

			if (Entity.bHasFloat)
			{
				const float ActualFloatValue = EntityManager->GetFragmentDataChecked<FTestFragment_Float>(Handle).Value;
				const int32 FloatValue = static_cast<int32>(ActualFloatValue);
				if (!Entity.FloatValues.Contains(FloatValue) || static_cast<float>(FloatValue) != ActualFloatValue)
				{
					Fail(Handle, FString::Printf(TEXT("expected Float value %s, got %f"), *DescribeValues(Entity.FloatValues), ActualFloatValue));
					return;
				}
				Entity.FloatValues = { FloatValue };
			}
		}
		for (const FMassEntityHandle Handle : StaleHandles)
		{
			if (EntityManager->IsEntityValid(Handle))
			{
				Fail(Handle, TEXT("expected the handle of a destroyed or released entity to stay invalid"));
				return;
			}
		}
	}

	void Fail(const FMassEntityHandle Handle, const FString& Description)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, flush %d, entity %s: %s"), Seed, StepIndex, *Handle.DebugGetDescription(), *Description);
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	/** The archetype of an Int fragment and each subset of the Float fragment and the two tags. */
	FMassArchetypeHandle Archetypes[NumCompositions];
	FCommandTypeOrder Order;
	FCommandEffectsModel Model;
	FRandomStream RandomStream;
	/** Handles of entities destroyed by earlier flushes. */
	TArray<FMassEntityHandle> StaleHandles;
	FCommandEffectsRunResult Result;
	const ECommandEffectsModelVariant Variant = ECommandEffectsModelVariant::Reference;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastValue = 0;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::CommandEffectsModel
