// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's headers of test types and NewTestProcessor.

#pragma once

#include "Algo/Reverse.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "MassObserverNotificationsModel.inl"
#include "Misc/ScopedCVar.h"
#include "Templates/UnrealTemplate.h"

#include <type_traits>

//-----------------------------------------------------------------------------
// Model-based test of observer notifications raised by deferred commands when the entity manager flushes them.
// FObserverFlushModel states, per flush, which observer is notified of which operation, in what order, over which entities,
// what those entities hold at that moment, and which of the commands the observers pushed have run.
// FObserverFlushDriver pushes a seeded random batch of commands to Defer() and flushes it, step after step, on a real entity manager
// and on the model, and reports the first flush at which the two disagree.
// The model works on the state of an FObserverNotificationsModel and notifies through it;
// the driver is FObserverNotificationsDriver with the operations it rolls pushed as commands, and with entities of its own to pick from.
//
// The rules the model states, for FlushCommands called on the game thread, outside of processing, with no observer lock held
// and with mass.commands.LockObserversDuringFlushing off, which is its default and which the driver sets for the length of a run:
// - the commands of a flush run grouped by operation, whatever order they were pushed in: first the ones that build entities,
//   and the ones that add fragment instances after the ones that add elements
// - every push to one command type is part of one call: the call notifies at most once per observed operation and archetype
//   its entities are in when it runs, and an entity pushed more than once is in the notification once.
//   The driver's entities have no sparse elements and no archetype groups, so an archetype is a composition here
// - a command finds the entities as the commands before it left them: it notifies of what it adds to or removes from them then,
//   and passes over the entities an earlier command of the flush destroyed
// - the entities a command builds are announced by that command, before any later command runs,
//   to the CreateEntity observers of their elements and with the values they are built with
// - within a call an add is notified after the change, with the value of an added fragment instance set,
//   and a removal and a destruction before it
// - the commands the observers push during the flush have run when FlushCommands returns: they run in its second round
//
// Pinned as current behaviour, not as contract:
// - the rest of the order of the groups: that the commands that swap tags run between the ones that add elements
//   and the ones that add fragment instances, and that the ones that remove and the ones that destroy run last, as one group
// - the order of the commands inside one group, which is that of FMassBatchedCommand::GetCommandIndex and which the model reads from the real code;
//   with it which of a removal from and the destruction of one entity runs first, and so whether the removal is notified.
//   The index is given to a command type by its first FMassBatchedCommand::GetCommandIndex call.
//   The driver makes that call for every command type of this file, in the order of CommandTypes, before it pushes any,
//   and pushes no other type, so the indices follow CommandTypes in any process:
//   there the command that destroys is between the ones that remove, and every seed has to reach both orders
// - the order in which a call notifies for the archetypes of its entities: that of the first push of an entity of each,
//   and the reverse of it for the command that adds fragment instances
// - that the commands the observers push, which reach the buffer as one appended command per notifying call,
//   run in the order the notifications pushed them
// - everything ObserverNotificationsModel pins
//
// Not covered, and avoided by the driver because the entity manager's behaviour there is an open defect:
// - several fragment instances of one type pushed for one entity to the command that adds fragment instances in one flush,
//   of which the entity keeps an unspecified one: a step pushes one at most per entity to that command
// Not covered at all: mass.commands.LockObserversDuringFlushing on, flushes made while an observer lock or a creation context is held,
// observers that push commands that change entities and with them flushes that take more than two rounds,
// commands pushed with PushUniqueCommand, entity commands appended from other buffers, commands that run a function,
// commands pushed for an entity destroyed before the flush or for a reserved entity that no command of the flush builds,
// registration changes made during a flush,
// and everything ObserverNotificationsModel leaves out other than notifications raised by flushed commands.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ObserverFlushModel
{

namespace Base = UE::Mass::ModelTests::ObserverNotificationsModel;

using Base::EObserverNotificationsModelVariant;
using Base::EOperationKind;
using Base::FElementMask;
using Base::FEntityGroup;
using Base::FloatMask;
using Base::FObserverFactory;
using Base::FObserverFunction;
using Base::FObserverNotificationsDriver;
using Base::FObserverNotificationsModel;
using Base::FOperation;
using Base::FOperationRollBands;
using Base::GetSeedsToRun;
using Base::IntMask;
using Base::MaxBatchSize;
using Base::MaxLiveEntities;
/** Shared with ObserverNotificationsModel: set there, it makes the tests of both models run that seed alone. */
using Base::SingleSeedToRun;
using Base::TagAMask;
using Base::TagBMask;

constexpr int32 NumStepsPerSeed = 600;
/** A step rolls between one and this many times before it flushes. */
constexpr int32 MaxRollsPerStep = 6;
/**
 * The chance, in percent, that a roll pushes the push before it once more.
 * An entity pushed twice to one command, and a second fragment instance for one entity, are too rare without it for every seed to roll one.
 */
constexpr int32 RepeatPushPercent = 12;

/**
 * The bands of the roll FObserverNotificationsDriver::RollOperation makes.
 * An entity operation is pushed as a command, a registration change is made at once, and the rest of the range pushes nothing.
 * They are not those of ObserverNotificationsModel: the coverage every seed has to reach depends on these shares.
 */
constexpr FOperationRollBands OperationRollBands = { .EndCreate = 7, .EndBatchCreate = 12, .EndDestroy = 18, .EndBatchDestroy = 22
	, .EndAddElement = 38, .EndAddFloatInstance = 50, .EndRemoveElement = 64, .EndSwapTags = 72, .EndBatchChangeTags = 82
	, .EndRegister = 89, .EndUnregister = 93 };

/** One push of a command to the buffer. */
struct FPush
{
	/** The row of CommandTypes. */
	int32 CommandType = INDEX_NONE;
	TArray<FMassEntityHandle> Entities;
	/** A command that carries fragment instances, per entity of Entities: the value of the Float fragment, 0 if the command has none. */
	TArray<int32> FloatValues;
};

/** A command type the driver pushes, and what the model says a command of it does. */
struct FCommandType
{
	/** The operation the command declares, which decides the group it runs in. */
	EMassCommandOperationType Operation;
	/** The elements the command adds; the composition of the entities, for a command that builds them. */
	FElementMask Added;
	FElementMask Removed;
	void (*Push)(FMassCommandBuffer& Buffer, const FPush& Push);
	/**
	 * The index FMassCommandBuffer files the type's instance under.
	 * Assigns it when called first for the type.
	 */
	uint32 (*GetCommandIndex)();
};

/**
 * A command of MassCore as a type of this file.
 * FMassBatchedCommand::GetCommandIndex gives a type its index when the process first calls it for that type,
 * so code outside this file cannot take the index of these types, and the driver's constructor fixes their relative order.
 */
template<typename TCommand>
struct TFlushModelCommand : TCommand
{
};

template<typename TCommand>
uint32 GetCommandIndexOf()
{
	return FMassBatchedCommand::GetCommandIndex<TCommand>();
}

template<typename TCommand>
void PushEntities(FMassCommandBuffer& Buffer, const FPush& Push)
{
	const TConstArrayView<FMassEntityHandle> Entities = Push.Entities;
	Buffer.PushCommand<TFlushModelCommand<TCommand>>(Entities);
}

template<typename TElement>
TElement MakeInstance(const int32 FloatValue)
{
	if constexpr (std::is_same_v<TElement, FTestFragment_Float>)
	{
		return TElement(static_cast<float>(FloatValue));
	}
	else
	{
		return TElement();
	}
}

template<template<typename...> typename TCommand, typename... TElements>
void PushInstances(FMassCommandBuffer& Buffer, const FPush& Push)
{
	for (int32 Index = 0; Index < Push.Entities.Num(); ++Index)
	{
		Buffer.PushCommand<TFlushModelCommand<TCommand<TElements...>>>(Push.Entities[Index], MakeInstance<TElements>(Push.FloatValues[Index])...);
	}
}

template<typename TCommand>
constexpr FCommandType MakeEntityCommandType(const EMassCommandOperationType Operation, const FElementMask Added, const FElementMask Removed)
{
	return { Operation, Added, Removed, &PushEntities<TCommand>, &GetCommandIndexOf<TFlushModelCommand<TCommand>> };
}

template<template<typename...> typename TCommand, typename... TElements>
constexpr FCommandType MakeInstanceCommandType(const EMassCommandOperationType Operation, const FElementMask Added)
{
	return { Operation, Added, 0, &PushInstances<TCommand, TElements...>, &GetCommandIndexOf<TFlushModelCommand<TCommand<TElements...>>> };
}

inline constexpr FCommandType CommandTypes[] = {
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int>(EMassCommandOperationType::Create, IntMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestFragment_Float>(EMassCommandOperationType::Create
		, IntMask | FloatMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestTag_A>(EMassCommandOperationType::Create, IntMask | TagAMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestFragment_Float, FTestTag_A>(EMassCommandOperationType::Create
		, IntMask | FloatMask | TagAMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestTag_B>(EMassCommandOperationType::Create, IntMask | TagBMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestFragment_Float, FTestTag_B>(EMassCommandOperationType::Create
		, IntMask | FloatMask | TagBMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestTag_A, FTestTag_B>(EMassCommandOperationType::Create
		, IntMask | TagAMask | TagBMask),
	MakeInstanceCommandType<FMassCommandBuildEntity, FTestFragment_Int, FTestFragment_Float, FTestTag_A, FTestTag_B>(
		EMassCommandOperationType::Create, IntMask | FloatMask | TagAMask | TagBMask),
	MakeEntityCommandType<FMassCommandAddElements<FTestFragment_Float>>(EMassCommandOperationType::Add, FloatMask, 0),
	MakeEntityCommandType<FMassCommandAddElements<FTestTag_A>>(EMassCommandOperationType::Add, TagAMask, 0),
	MakeEntityCommandType<FMassCommandAddElements<FTestTag_B>>(EMassCommandOperationType::Add, TagBMask, 0),
	MakeEntityCommandType<FMassCommandAddElements<FTestTag_A, FTestTag_B>>(EMassCommandOperationType::Add, TagAMask | TagBMask, 0),
	MakeEntityCommandType<FMassCommandSwapTags<FTestTag_A, FTestTag_B>>(EMassCommandOperationType::ChangeComposition, TagBMask, TagAMask),
	MakeEntityCommandType<FMassCommandSwapTags<FTestTag_B, FTestTag_A>>(EMassCommandOperationType::ChangeComposition, TagAMask, TagBMask),
	MakeInstanceCommandType<FMassCommandAddFragmentInstances, FTestFragment_Float>(EMassCommandOperationType::Set, FloatMask),
	MakeEntityCommandType<FMassCommandRemoveElements<FTestFragment_Float>>(EMassCommandOperationType::Remove, 0, FloatMask),
	MakeEntityCommandType<FMassCommandRemoveElements<FTestTag_A>>(EMassCommandOperationType::Remove, 0, TagAMask),
	MakeEntityCommandType<FMassCommandDestroyEntities>(EMassCommandOperationType::Destroy, 0, 0),
	MakeEntityCommandType<FMassCommandRemoveElements<FTestTag_B>>(EMassCommandOperationType::Remove, 0, TagBMask),
	MakeEntityCommandType<FMassCommandRemoveElements<FTestTag_A, FTestTag_B>>(EMassCommandOperationType::Remove, 0, TagAMask | TagBMask),
};
constexpr int32 NumCommandTypes = UE_ARRAY_COUNT(CommandTypes);

/** @return the row of CommandTypes of the command with the given operation and elements, INDEX_NONE if the driver has none */
constexpr int32 FindCommandType(const EMassCommandOperationType Operation, const FElementMask Added, const FElementMask Removed)
{
	for (int32 Index = 0; Index < NumCommandTypes; ++Index)
	{
		if (CommandTypes[Index].Operation == Operation && CommandTypes[Index].Added == Added && CommandTypes[Index].Removed == Removed)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

/** @return the position, within one flush, of the group the commands of an operation run in */
constexpr int32 GetGroupOrder(const EMassCommandOperationType Operation)
{
	switch (Operation)
	{
	case EMassCommandOperationType::Create: return 0;
	case EMassCommandOperationType::Add: return 1;
	case EMassCommandOperationType::ChangeComposition: return 2;
	case EMassCommandOperationType::Set: return 3;
	case EMassCommandOperationType::Remove:
	case EMassCommandOperationType::Destroy: return 4;
	default: return 5;
	}
}

enum class EObserverFlushModelVariant : uint8
{
	Reference,
	/** Known-bad: the observers are notified as if the commands had run in the order their types were first pushed in. */
	NotifiedAsIfRunInPushOrder,
	/** Known-bad: the observers are notified as if the commands of one group had run in the order their types were first pushed in. */
	NotifiedAsIfGroupRunInPushOrder,
	/** Known-bad: every push is a call of its own. */
	OneCallPerPush,
	/** Known-bad: an entity pushed twice to one command is in the notification twice. */
	DuplicatePushNotifiedTwice,
	/** Known-bad: a call notifies for the compositions of its entities in the reverse of the order they were first pushed in. */
	CompositionsNotifiedInReversePushOrder,
	/** Known-bad: the command that adds fragment instances notifies for the compositions of its entities in the order they were first pushed in. */
	InstanceCompositionsNotifiedInPushOrder,
	/** Known-bad: the entities a command builds are announced after the last command of the flush. */
	CreationNotifiedAfterOtherCommands,
	/** Known-bad: a removal is notified after the change. */
	RemovalNotifiedAfterTheChange,
	/** Known-bad: the values entities are built with are written after the entities are announced. */
	BuiltValuesWrittenAfterNotification,
	/** Known-bad: the value of an added fragment instance is written after the notification. */
	InstanceValueWrittenAfterNotification,
	/** Known-bad: the commands the observers push during a flush stay pending when it returns. */
	ObserverCommandsLeftPending,
	/** Known-bad: the entities a flush destroys are alive when it returns. */
	DestroyedEntitiesLeftAlive,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(EObserverFlushModelVariant::MAX);

struct FKnownBadVariant
{
	EObserverFlushModelVariant Variant;
	const TCHAR* Description;
	/**
	 * Part of the mismatch only the comparisons that have to report the variant produce.
	 * "notification" is in the mismatch of the three comparisons of what the observers were told: the notifications themselves,
	 * the elements the entities hold when notified and their Float value when notified.
	 * It is given for a variant that moves notifications, which their order shows or what the entities hold when notified.
	 */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EObserverFlushModelVariant::NotifiedAsIfRunInPushOrder, TEXT("notifying as if the commands ran in push order"), TEXT("notification") },
	{ EObserverFlushModelVariant::NotifiedAsIfGroupRunInPushOrder, TEXT("notifying as if the commands of a group ran in push order")
		, TEXT("notification") },
	{ EObserverFlushModelVariant::OneCallPerPush, TEXT("whose pushes are calls of their own"), TEXT("notifications differ") },
	{ EObserverFlushModelVariant::DuplicatePushNotifiedTwice, TEXT("notifying twice of an entity pushed twice"), TEXT("notifications differ") },
	{ EObserverFlushModelVariant::CompositionsNotifiedInReversePushOrder, TEXT("whose call notifies for compositions in reverse push order")
		, TEXT("notifications differ") },
	{ EObserverFlushModelVariant::InstanceCompositionsNotifiedInPushOrder
		, TEXT("whose fragment instances are notified for compositions in push order"), TEXT("notifications differ") },
	{ EObserverFlushModelVariant::CreationNotifiedAfterOtherCommands, TEXT("announcing built entities after the last command")
		, TEXT("notification") },
	{ EObserverFlushModelVariant::RemovalNotifiedAfterTheChange, TEXT("notifying a removal after the change"), TEXT("elements when notified") },
	{ EObserverFlushModelVariant::BuiltValuesWrittenAfterNotification, TEXT("writing the values of built entities after announcing them")
		, TEXT("Float value when notified") },
	{ EObserverFlushModelVariant::InstanceValueWrittenAfterNotification, TEXT("writing an instance's value after the notification")
		, TEXT("Float value when notified") },
	{ EObserverFlushModelVariant::ObserverCommandsLeftPending, TEXT("whose flush leaves the commands its observers push pending")
		, TEXT("observer commands") },
	{ EObserverFlushModelVariant::DestroyedEntitiesLeftAlive, TEXT("whose flush leaves the entities it destroys alive"), TEXT("to be active") },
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

/** What one flush of pushed commands makes of the state of an FObserverNotificationsModel. */
struct FObserverFlushModel
{
	using FEntity = FObserverNotificationsModel::FEntity;
	using FExpectation = FObserverNotificationsModel::FExpectation;

	/** What the last Flush() reached, for the coverage of a seed. */
	struct FEvents
	{
		/** Entities a command changed or destroyed in the flush that built them. */
		int32 NumChangesOfEntitiesBuiltInFlush = 0;
		/** Entities a command was to add an element to that an earlier command of the flush had added. */
		int32 NumAddsOfElementsAddedInFlush = 0;
		/** Entities a command removed an element from that an earlier command of the flush had added. */
		int32 NumRemovalsOfElementsAddedInFlush = 0;
		/** Entities a command destroyed that an earlier command of the flush, one of those that only remove, had removed an element from. */
		int32 NumDestructionsAfterRemoval = 0;
		/** Entities a command was pushed for and passed over because an earlier command of the flush had destroyed them. */
		int32 NumEntitiesPassedOver = 0;
	};

	/** Per row of CommandTypes: what its GetCommandIndex returns, set by the driver. */
	TStaticArray<uint32, NumCommandTypes> CommandIndices{};
	/**
	 * Set by a flush of pushes the driver has to avoid, see "Not covered" at the top of the file.
	 * What the model says of such a flush means nothing.
	 */
	bool bReachedOpenDefect = false;
	EObserverFlushModelVariant Variant = EObserverFlushModelVariant::Reference;
	FEvents Events;

	/**
	 * Applies the flush of the pushes, given in the order they were made, to InState.
	 * @param InState the entities, the registrations and the pending observer commands
	 */
	FExpectation Flush(const TConstArrayView<FPush> Pushes, FObserverNotificationsModel& InState)
	{
		Events = FEvents();

		FExpectation Expectation;
		int32 NumCommandsPushed = 0;
		const ECommandOrder KnownBadOrder = Variant == EObserverFlushModelVariant::NotifiedAsIfRunInPushOrder ? ECommandOrder::Push
			: Variant == EObserverFlushModelVariant::NotifiedAsIfGroupRunInPushOrder ? ECommandOrder::GroupThenPush : ECommandOrder::GroupThenIndex;
		if (KnownBadOrder != ECommandOrder::GroupThenIndex)
		{
			// the state is left as the reference leaves it, so that the variant differs in its notifications alone
			FObserverNotificationsModel StateOfKnownBadOrder = InState;
			RunCommands(Pushes, StateOfKnownBadOrder, Expectation, KnownBadOrder);
			FExpectation ExpectationOfReference;
			RunCommands(Pushes, InState, ExpectationOfReference, ECommandOrder::GroupThenIndex);
			NumCommandsPushed = ExpectationOfReference.Notifications.Num();
		}
		else
		{
			RunCommands(Pushes, InState, Expectation, ECommandOrder::GroupThenIndex);
			NumCommandsPushed = Expectation.Notifications.Num();
		}

		for (int32 CommandIndex = 0; CommandIndex < NumCommandsPushed; ++CommandIndex)
		{
			InState.PendingCommands.Add(InState.NextCommandId++);
		}
		if (Variant != EObserverFlushModelVariant::ObserverCommandsLeftPending)
		{
			Expectation.CommandsRun = MoveTemp(InState.PendingCommands);
			InState.PendingCommands.Reset();
		}
		return Expectation;
	}

private:
	enum class ECommandOrder : uint8
	{
		/** By group, the commands of one group by CommandIndices. */
		GroupThenIndex,
		/** By group, the commands of one group in the order their types were first pushed in. */
		GroupThenPush,
		/** In the order their types were first pushed in. */
		Push,
	};

	/** Everything pushed to one command instance. */
	struct FCall
	{
		int32 CommandType = INDEX_NONE;
		TArray<FMassEntityHandle> Entities;
		TArray<int32> FloatValues;
	};

	void RunCommands(const TConstArrayView<FPush> Pushes, FObserverNotificationsModel& InState, FExpectation& Expectation
		, const ECommandOrder Order)
	{
		TGuardValue<FObserverNotificationsModel*> StateGuard(State, &InState);
		BuiltInFlush.Reset();
		RemovedFromInFlush.Reset();
		AddedInFlush.Reset();
		DestroyedInFlush.Reset();
		LateCreations.Reset();

		TArray<FCall> Calls;
		for (const FPush& Push : Pushes)
		{
			FCall* Call = Variant == EObserverFlushModelVariant::OneCallPerPush ? nullptr
				: Calls.FindByPredicate([&Push](const FCall& Candidate)
					{
						return Candidate.CommandType == Push.CommandType;
					});
			if (Call == nullptr)
			{
				Call = &Calls.AddDefaulted_GetRef();
				Call->CommandType = Push.CommandType;
			}
			Call->Entities.Append(Push.Entities);
			Call->FloatValues.Append(Push.FloatValues);
		}
		if (Order != ECommandOrder::Push)
		{
			Calls.StableSort([this, Order](const FCall& A, const FCall& B)
				{
					const int32 GroupOfA = GetGroupOrder(CommandTypes[A.CommandType].Operation);
					const int32 GroupOfB = GetGroupOrder(CommandTypes[B.CommandType].Operation);
					const bool bByIndex = Order == ECommandOrder::GroupThenIndex;
					return GroupOfA != GroupOfB ? GroupOfA < GroupOfB : bByIndex && CommandIndices[A.CommandType] < CommandIndices[B.CommandType];
				});
		}

		for (const FCall& Call : Calls)
		{
			const FCommandType& Type = CommandTypes[Call.CommandType];
			switch (Type.Operation)
			{
			case EMassCommandOperationType::Create:
				Build(Type, Call, Expectation);
				break;
			case EMassCommandOperationType::Set:
				AddInstances(Type, Call, Expectation);
				break;
			case EMassCommandOperationType::Destroy:
				Destroy(Call, Expectation);
				break;
			default:
				Change(Type, Call, Expectation);
				break;
			}
		}

		for (const TPair<FElementMask, FEntityGroup>& Creation : LateCreations)
		{
			const FEntityGroup Alive = Creation.Value.FilterByPredicate([this](const FMassEntityHandle Handle) -> bool
				{
					return State->Entities.Contains(Handle);
				});
			if (Alive.Num() > 0)
			{
				State->Notify(EMassObservedOperation::CreateEntity, Creation.Key, Alive, Expectation);
			}
		}
		if (Variant == EObserverFlushModelVariant::DestroyedEntitiesLeftAlive)
		{
			State->Entities.Append(DestroyedInFlush);
		}
	}

	/**
	 * @param bReversed whether the groups are in the reverse of the order their first entity is in
	 * @return the entities that are alive, grouped by composition, each group sorted by handle index
	 */
	TArray<FEntityGroup> GroupByComposition(const TConstArrayView<FMassEntityHandle> Entities, const bool bReversed)
	{
		TArray<FEntityGroup> Groups;
		TArray<FElementMask, TInlineAllocator<8>> GroupElements;
		for (const FMassEntityHandle Handle : Entities)
		{
			// an entity the state lacks was destroyed by an earlier command, or is yet to be built in a known-bad order
			if (const FEntity* Entity = State->Entities.Find(Handle))
			{
				int32 GroupIndex = GroupElements.Find(Entity->Elements);
				if (GroupIndex == INDEX_NONE)
				{
					GroupIndex = GroupElements.Add(Entity->Elements);
					Groups.AddDefaulted();
				}
				if (Variant == EObserverFlushModelVariant::DuplicatePushNotifiedTwice)
				{
					Groups[GroupIndex].Add(Handle);
				}
				else
				{
					Groups[GroupIndex].AddUnique(Handle);
				}
			}
			else
			{
				Events.NumEntitiesPassedOver += DestroyedInFlush.Contains(Handle) ? 1 : 0;
			}
		}
		if (bReversed)
		{
			Algo::Reverse(Groups);
		}
		for (FEntityGroup& Group : Groups)
		{
			Group.Sort([](const FMassEntityHandle A, const FMassEntityHandle B)
				{
					return A.Index < B.Index;
				});
		}
		return Groups;
	}

	/** Records, for the coverage, that a command is about to add Added to and remove Removed from an entity that has Before. */
	void RecordChange(const FMassEntityHandle Handle, const FElementMask Before, const FElementMask Added, const FElementMask Removed)
	{
		FElementMask& AddedEarlier = AddedInFlush.FindOrAdd(Handle);
		const FElementMask AddedNow = Added & ~Before;
		const FElementMask RemovedNow = Removed & Before;
		Events.NumChangesOfEntitiesBuiltInFlush += BuiltInFlush.Contains(Handle) && (AddedNow | RemovedNow) != 0 ? 1 : 0;
		Events.NumAddsOfElementsAddedInFlush += (Added & AddedEarlier) != 0 ? 1 : 0;
		Events.NumRemovalsOfElementsAddedInFlush += (RemovedNow & AddedEarlier) != 0 ? 1 : 0;
		AddedEarlier = (AddedEarlier | AddedNow) & ~RemovedNow;
	}

	void Build(const FCommandType& Type, const FCall& Call, FExpectation& Expectation)
	{
		const bool bValuesWrittenFirst = Variant != EObserverFlushModelVariant::BuiltValuesWrittenAfterNotification;
		for (int32 Index = 0; Index < Call.Entities.Num(); ++Index)
		{
			FEntity& Entity = State->Entities.Add(Call.Entities[Index]);
			Entity.Elements = Type.Added;
			Entity.FloatValue = bValuesWrittenFirst ? Call.FloatValues[Index] : 0;
			BuiltInFlush.Add(Call.Entities[Index]);
			AddedInFlush.Add(Call.Entities[Index], Type.Added);
		}

		// the entities of a build are reserved ones, which are of no composition before it and of one after it
		TArray<FEntityGroup> Groups = GroupByComposition(Call.Entities, /*bReversed=*/false);
		if (Variant == EObserverFlushModelVariant::CreationNotifiedAfterOtherCommands)
		{
			LateCreations.Emplace(Type.Added, MoveTemp(Groups[0]));
		}
		else
		{
			State->Notify(EMassObservedOperation::CreateEntity, Type.Added, Groups[0], Expectation);
		}
		for (int32 Index = 0; Index < Call.Entities.Num(); ++Index)
		{
			State->Entities.FindChecked(Call.Entities[Index]).FloatValue = Call.FloatValues[Index];
		}
	}

	/** Removes Type.Removed from and adds Type.Added to the entities of the call, the entities of one composition after those of another. */
	void Change(const FCommandType& Type, const FCall& Call, FExpectation& Expectation)
	{
		const bool bReversed = Variant == EObserverFlushModelVariant::CompositionsNotifiedInReversePushOrder;
		const bool bRemovalNotifiedFirst = Variant != EObserverFlushModelVariant::RemovalNotifiedAfterTheChange;
		for (const FEntityGroup& Group : GroupByComposition(Call.Entities, bReversed))
		{
			const FElementMask Before = State->Entities.FindChecked(Group[0]).Elements;
			const FElementMask Removed = Type.Removed & Before;
			const FElementMask Added = Type.Added & ~Before;
			if (bRemovalNotifiedFirst)
			{
				State->Notify(EMassObservedOperation::RemoveElement, Removed, Group, Expectation);
			}
			for (const FMassEntityHandle Handle : Group)
			{
				FEntity& Entity = State->Entities.FindChecked(Handle);
				RecordChange(Handle, Before, Type.Added, Type.Removed);
				if (Type.Operation == EMassCommandOperationType::Remove && Removed != 0)
				{
					RemovedFromInFlush.Add(Handle);
				}
				Entity.Elements = (Before & ~Removed) | Added;
				if (Removed & FloatMask)
				{
					Entity.FloatValue = 0;
				}
			}
			if (!bRemovalNotifiedFirst)
			{
				State->Notify(EMassObservedOperation::RemoveElement, Removed, Group, Expectation);
			}
			State->Notify(EMassObservedOperation::AddElement, Added, Group, Expectation);
		}
	}

	/** Adds Type.Added to the entities of the call that lack it and writes the value each of them was pushed with. */
	void AddInstances(const FCommandType& Type, const FCall& Call, FExpectation& Expectation)
	{
		TMap<FMassEntityHandle, int32> Values;
		for (int32 Index = 0; Index < Call.Entities.Num(); ++Index)
		{
			bReachedOpenDefect |= Values.Contains(Call.Entities[Index]);
			Values.Add(Call.Entities[Index], Call.FloatValues[Index]);
		}

		const bool bReversed = Variant != EObserverFlushModelVariant::InstanceCompositionsNotifiedInPushOrder;
		const bool bValueWrittenFirst = Variant != EObserverFlushModelVariant::InstanceValueWrittenAfterNotification;
		for (const FEntityGroup& Group : GroupByComposition(Call.Entities, bReversed))
		{
			const FElementMask Before = State->Entities.FindChecked(Group[0]).Elements;
			const FElementMask Added = Type.Added & ~Before;
			for (const FMassEntityHandle Handle : Group)
			{
				FEntity& Entity = State->Entities.FindChecked(Handle);
				RecordChange(Handle, Before, Type.Added, 0);
				Entity.Elements = Before | Added;
				if (bValueWrittenFirst)
				{
					Entity.FloatValue = Values.FindChecked(Handle);
				}
			}
			State->Notify(EMassObservedOperation::AddElement, Added, Group, Expectation);
			for (const FMassEntityHandle Handle : Group)
			{
				State->Entities.FindChecked(Handle).FloatValue = Values.FindChecked(Handle);
			}
		}
	}

	void Destroy(const FCall& Call, FExpectation& Expectation)
	{
		const bool bReversed = Variant == EObserverFlushModelVariant::CompositionsNotifiedInReversePushOrder;
		for (const FEntityGroup& Group : GroupByComposition(Call.Entities, bReversed))
		{
			State->Notify(EMassObservedOperation::DestroyEntity, State->Entities.FindChecked(Group[0]).Elements, Group, Expectation);
			for (const FMassEntityHandle Handle : Group)
			{
				// a known-bad variant has an entity in the group twice
				FEntity Entity;
				if (State->Entities.RemoveAndCopyValue(Handle, Entity))
				{
					Events.NumChangesOfEntitiesBuiltInFlush += BuiltInFlush.Contains(Handle) ? 1 : 0;
					Events.NumDestructionsAfterRemoval += RemovedFromInFlush.Contains(Handle) ? 1 : 0;
					DestroyedInFlush.Add(Handle, Entity);
				}
			}
		}
	}

	/** The state the flush being applied works on, set for the duration of RunCommands(). */
	FObserverNotificationsModel* State = nullptr;
	/** The entities the flush being applied has built. */
	TSet<FMassEntityHandle> BuiltInFlush;
	/** The entities a command that only removes has removed an element from in the flush being applied. */
	TSet<FMassEntityHandle> RemovedFromInFlush;
	/** Per entity: the elements the flush being applied has added to it and not removed since, those it was built with included. */
	TMap<FMassEntityHandle, FElementMask> AddedInFlush;
	/** The entities the flush being applied has destroyed, as they were. */
	TMap<FMassEntityHandle, FEntity> DestroyedInFlush;
	/** A known-bad variant: the composition and the entities of the builds that have not been announced. */
	TArray<TPair<FElementMask, FEntityGroup>> LateCreations;
};

struct FObserverFlushCoverage
{
	/** Per variant: the flushes a model of that variant expects something else of, or is left with other entities by, than the reference model. */
	int32 NumFlushesVariantGetsWrong[NumVariants] = {};
	/** Entities a command changed or destroyed in the flush that built them. */
	int32 NumChangesOfEntitiesBuiltInFlush = 0;
	/** Entities a command was to add an element to that an earlier command of the same flush had added. */
	int32 NumAddsOfElementsAddedInFlush = 0;
	/** Entities a command removed an element from that an earlier command of the same flush had added. */
	int32 NumRemovalsOfElementsAddedInFlush = 0;
	/** Entities a command destroyed that an earlier command of the same flush, one of those that only remove, had removed an element from. */
	int32 NumDestructionsAfterRemoval = 0;
	/** Entities a command was pushed for and passed over because an earlier command of the same flush had destroyed them. */
	int32 NumEntitiesPassedOver = 0;
	int32 NumUnregistrations = 0;
	/** Rolled pushes the driver did not make because they reach what it avoids. */
	int32 NumPushesAvoided = 0;
};

struct FObserverFlushRunResult
{
	/** The first failure of any check Run() makes, before the first step and in the cleanup included; empty if none failed. */
	FString Mismatch;
	FObserverFlushCoverage Coverage;
};

/** Something the step sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FObserverFlushRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("changes or destroys an entity in the flush that builds it")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumChangesOfEntitiesBuiltInFlush > 0; } },
	{ TEXT("pushes the add of an element an earlier command of the flush adds")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumAddsOfElementsAddedInFlush > 0; } },
	{ TEXT("removes an element an earlier command of the flush added")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumRemovalsOfElementsAddedInFlush > 0; } },
	{ TEXT("destroys an entity that a command that only removes, earlier in the flush, removed an element from")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumDestructionsAfterRemoval > 0; } },
	{ TEXT("pushes a command for an entity an earlier command of the flush destroys")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumEntitiesPassedOver > 0; } },
	{ TEXT("unregisters observers")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumUnregistrations > 0; } },
	{ TEXT("rolls a push it has to avoid")
		, [](const FObserverFlushRunResult& Result) { return Result.Coverage.NumPushesAvoided > 0; } },
};

/** The console variable the model assumes is off. */
constexpr const TCHAR* LockObserversDuringFlushingName = TEXT("mass.commands.LockObserversDuringFlushing");

/** FObserverNotificationsDriver applying one seeded sequence of pushes and flushes to an entity manager and to the models. */
struct FObserverFlushDriver : FObserverNotificationsDriver
{
	FObserverFlushDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const FObserverFactory ObserverFactory, const int32 InSeed
		, const EObserverFlushModelVariant InVariant)
		: FObserverNotificationsDriver(InEntityManager, ObserverFactory, InSeed, EObserverNotificationsModelVariant::Reference)
	{
		FlushModel.Variant = InVariant;
		// the first driver of the process gives the commands their indices, in the order of the table
		for (int32 CommandType = 0; CommandType < NumCommandTypes; ++CommandType)
		{
			FlushModel.CommandIndices[CommandType] = CommandTypes[CommandType].GetCommandIndex();
		}
	}

	FObserverFlushRunResult Run()
	{
		CheckBeforeFirstStep();
		if (GetEntityManager().GetObserverManager().IsLocked())
		{
			Fail(TEXT("the observers are locked before the first step"));
		}
		// a value set from the console outranks the one the driver sets
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(LockObserversDuringFlushingName, /*bTrackFrequentCalls=*/false);
		if (!Variable || Variable->GetBool())
		{
			Fail(FString::Printf(TEXT("the console variable %s could not be turned off"), LockObserversDuringFlushingName));
		}

		for (int32 Index = 0; Index < NumStepsPerSeed && !HasFailed(); ++Index)
		{
			MakeStep(Index);
		}

		UnregisterObservers();
		FlushCommandsAndDestroyEntities();
		// the entities of this driver are not the ones FObserverNotificationsDriver keeps and destroys
		GetEntityManager().BatchDestroyEntities(Entities);
		for (const FMassEntityHandle Handle : Entities)
		{
			if (GetEntityManager().IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("entity %s is left after the cleanup destroyed every entity"), *Handle.DebugGetDescription()));
			}
		}
		return { GetMismatch(), Coverage };
	}

private:
	/**
	 * Half of the time the pick is among the entities the step has pushed a command for, if there are any.
	 * A fragment instance is otherwise for an entity that lacks the fragment, if there is one: only that add is notified.
	 * @return an entity of the model, or one the step is building
	 */
	FMassEntityHandle PickEntity(const EOperationKind Kind)
	{
		FRandomStream& Stream = GetRandomStream();
		if (StepEntities.Num() > 0 && Stream.RandRange(0, 1) == 1)
		{
			return StepEntities[Stream.RandRange(0, StepEntities.Num() - 1)];
		}
		const int32 First = Stream.RandRange(0, Entities.Num() - 1);
		if (Kind == EOperationKind::AddFloatInstance)
		{
			for (int32 Offset = 0; Offset < Entities.Num(); ++Offset)
			{
				const FMassEntityHandle Handle = Entities[(First + Offset) % Entities.Num()];
				const FObserverFlushModel::FEntity* Entity = GetModel().Entities.Find(Handle);
				if (Entity && !(Entity->Elements & FloatMask))
				{
					return Handle;
				}
			}
		}
		return Entities[First];
	}

	/** @return up to MaxBatchSize different entities, of the model or ones the step is building */
	TArray<FMassEntityHandle> PickEntities()
	{
		FRandomStream& Stream = GetRandomStream();
		TArray<FMassEntityHandle> Picked = Entities;
		const int32 Count = FMath::Min(Picked.Num(), Stream.RandRange(2, MaxBatchSize));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Picked.Swap(Index, Stream.RandRange(Index, Picked.Num() - 1));
		}
		Picked.SetNum(Count);
		return Picked;
	}

	/** Adds the push to those of the step, unless it is one the driver avoids. */
	void AddPush(TArray<FPush>& Pushes, FPush&& Push)
	{
		const EMassCommandOperationType Operation = CommandTypes[Push.CommandType].Operation;
		if (Operation == EMassCommandOperationType::Set)
		{
			for (const FMassEntityHandle Handle : Push.Entities)
			{
				if (StepEntitiesGivenInstance.Contains(Handle))
				{
					++Coverage.NumPushesAvoided;
					return;
				}
			}
			StepEntitiesGivenInstance.Append(Push.Entities);
		}
		if (Operation == EMassCommandOperationType::Create)
		{
			Entities.Append(Push.Entities);
		}
		for (const FMassEntityHandle Handle : Push.Entities)
		{
			StepEntities.AddUnique(Handle);
		}
		Pushes.Add(MoveTemp(Push));
	}

	/** Rolls an operation: one on entities becomes a push of the step, a registration change is made at once. */
	void Roll(TArray<FPush>& Pushes)
	{
		FRandomStream& Stream = GetRandomStream();
		const bool bRepeatable = Pushes.Num() > 0 && CommandTypes[Pushes.Last().CommandType].Operation != EMassCommandOperationType::Create;
		if (bRepeatable && Stream.RandRange(0, 99) < RepeatPushPercent)
		{
			AddPush(Pushes, FPush(Pushes.Last()));
			return;
		}

		FOperation Operation = RollOperation(OperationRollBands, [this](const EOperationKind Kind) -> FMassEntityHandle
			{
				return PickEntity(Kind);
			});
		FPush Push;
		switch (Operation.Kind)
		{
		case EOperationKind::Create:
		case EOperationKind::BatchCreate:
		{
			// RollOperation counts the entities of the model, which the ones the step is building are not among yet
			if (Entities.Num() >= MaxLiveEntities)
			{
				return;
			}
			Push.CommandType = FindCommandType(EMassCommandOperationType::Create, Operation.Added, 0);
			const int32 Count = Operation.Kind == EOperationKind::Create ? 1 : Stream.RandRange(2, MaxBatchSize);
			// an entity reserved for a push that is not made would be left reserved
			for (int32 Index = 0; Index < Count && Push.CommandType != INDEX_NONE; ++Index)
			{
				Push.Entities.Add(GetEntityManager().ReserveEntity());
				Push.FloatValues.Add((Operation.Added & FloatMask) ? --LastOwnValue : 0);
			}
			break;
		}
		case EOperationKind::Destroy:
			Push.CommandType = FindCommandType(EMassCommandOperationType::Destroy, 0, 0);
			Push.Entities = MoveTemp(Operation.Groups[0]);
			break;
		case EOperationKind::BatchDestroy:
			Push.CommandType = FindCommandType(EMassCommandOperationType::Destroy, 0, 0);
			Push.Entities = PickEntities();
			break;
		case EOperationKind::AddElement:
			Push.CommandType = FindCommandType(EMassCommandOperationType::Add, Operation.Added, 0);
			Push.Entities = MoveTemp(Operation.Groups[0]);
			break;
		case EOperationKind::AddFloatInstance:
			Push.CommandType = FindCommandType(EMassCommandOperationType::Set, FloatMask, 0);
			Push.Entities = MoveTemp(Operation.Groups[0]);
			Push.FloatValues.Add(Operation.FloatValue);
			// a command that adds the fragment to entities of two compositions is too rare with one instance per roll for every seed to push one
			if (Stream.RandRange(0, 1) == 1)
			{
				const FMassEntityHandle Second = PickEntity(Operation.Kind);
				if (!Push.Entities.Contains(Second))
				{
					Push.Entities.Add(Second);
					Push.FloatValues.Add(--LastOwnValue);
				}
			}
			break;
		case EOperationKind::RemoveElement:
			Push.CommandType = FindCommandType(EMassCommandOperationType::Remove, 0, Operation.Removed);
			Push.Entities = MoveTemp(Operation.Groups[0]);
			break;
		case EOperationKind::SwapTags:
			Push.CommandType = FindCommandType(EMassCommandOperationType::ChangeComposition, Operation.Added, Operation.Removed);
			Push.Entities = MoveTemp(Operation.Groups[0]);
			break;
		case EOperationKind::BatchChangeTags:
		{
			// RollOperation picks from the entities FObserverNotificationsDriver keeps, which are none
			const EMassCommandOperationType CommandOperation = Operation.Removed == 0 ? EMassCommandOperationType::Add
				: Operation.Added == 0 ? EMassCommandOperationType::Remove : EMassCommandOperationType::ChangeComposition;
			Push.CommandType = FindCommandType(CommandOperation, Operation.Added, Operation.Removed);
			Push.Entities = PickEntities();
			break;
		}
		case EOperationKind::Register:
		case EOperationKind::Unregister:
			Execute(Operation);
			GetModel().Apply(Operation);
			Coverage.NumUnregistrations += Operation.Kind == EOperationKind::Unregister ? 1 : 0;
			return;
		default:
			return;
		}
		if (Push.CommandType == INDEX_NONE)
		{
			Fail(TEXT("the driver has no command for an operation it rolled"), &Operation);
			return;
		}
		AddPush(Pushes, MoveTemp(Push));
	}

	void MakeStep(const int32 InStepIndex)
	{
		BeginStep(InStepIndex);
		StepEntities.Reset();
		StepEntitiesGivenInstance.Reset();

		TArray<FPush> Pushes;
		const int32 NumRolls = GetRandomStream().RandRange(1, MaxRollsPerStep);
		for (int32 RollIndex = 0; RollIndex < NumRolls; ++RollIndex)
		{
			Roll(Pushes);
		}
		for (const FPush& Push : Pushes)
		{
			CommandTypes[Push.CommandType].Push(GetEntityManager().Defer(), Push);
		}
		GetEntityManager().FlushCommands();

		if (FlushModel.Variant == EObserverFlushModelVariant::Reference)
		{
			RecordCoverage(Pushes);
		}
		FOperation Flush;
		Flush.Kind = EOperationKind::FlushCommands;
		// the entities the comparison expects to be destroyed, if the model has them no more
		Flush.Groups.Add(StepEntities);
		CompareStep(Flush, FlushModel.Flush(Pushes, GetModel()));
		if (FlushModel.bReachedOpenDefect)
		{
			Fail(TEXT("the driver made a push the model says it has to avoid"), &Flush);
		}
		// an entity the model has no more and the entity manager still has is a reported mismatch: it stays, for the cleanup to destroy
		Entities.RemoveAll([this](const FMassEntityHandle Handle) -> bool
			{
				return !GetModel().Entities.Contains(Handle) && !GetEntityManager().IsEntityValid(Handle);
			});
	}

	/** Called for the reference variant, before FlushModel is told of the flush. */
	void RecordCoverage(const TConstArrayView<FPush> Pushes)
	{
		FObserverNotificationsModel ReferenceState = GetModel();
		FObserverFlushModel Reference = FlushModel;
		const FObserverFlushModel::FExpectation Expectation = Reference.Flush(Pushes, ReferenceState);
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			FObserverNotificationsModel StateOfVariant = GetModel();
			FObserverFlushModel ModelOfVariant = FlushModel;
			ModelOfVariant.Variant = KnownBad.Variant;
			const bool bSameExpectation = ModelOfVariant.Flush(Pushes, StateOfVariant) == Expectation;
			const bool bGetsWrong = !bSameExpectation || !StateOfVariant.Entities.OrderIndependentCompareEqual(ReferenceState.Entities);
			Coverage.NumFlushesVariantGetsWrong[static_cast<int32>(KnownBad.Variant)] += bGetsWrong ? 1 : 0;
		}

		const FObserverFlushModel::FEvents& Events = Reference.Events;
		Coverage.NumChangesOfEntitiesBuiltInFlush += Events.NumChangesOfEntitiesBuiltInFlush;
		Coverage.NumAddsOfElementsAddedInFlush += Events.NumAddsOfElementsAddedInFlush;
		Coverage.NumRemovalsOfElementsAddedInFlush += Events.NumRemovalsOfElementsAddedInFlush;
		Coverage.NumDestructionsAfterRemoval += Events.NumDestructionsAfterRemoval;
		Coverage.NumEntitiesPassedOver += Events.NumEntitiesPassedOver;
	}

	/** What a flush does to the state that is in the Model of FObserverNotificationsDriver. */
	FObserverFlushModel FlushModel;
	/**
	 * The entities of the model and the ones the current step is building, in creation order.
	 * FObserverNotificationsDriver keeps the entities its Execute() creates, and no command is made through that.
	 */
	TArray<FMassEntityHandle> Entities;
	/** The entities the current step has pushed a command for. */
	TArray<FMassEntityHandle> StepEntities;
	/** The entities the current step has pushed a fragment instance for to the command that adds fragment instances. */
	TSet<FMassEntityHandle> StepEntitiesGivenInstance;
	FObserverFlushCoverage Coverage;
	/** The Float values the driver makes are negative: never 0, and never one RollOperation makes for a fragment instance. */
	int32 LastOwnValue = 0;
	FScopedCVar<bool> LockObserversDuringFlushing{ LockObserversDuringFlushingName, false };
};

/**
 * Runs one seeded step sequence with observers of the suite's test processor type.
 * @param TProcessor a UMassProcessor that the suite's NewTestProcessor creates and that has an ExecutionFunction member
 * @return the first mismatch and what the sequence reached, of which the per-variant flushes and what the commands of a flush do
 *	are counted for the Reference variant only
 */
template<typename TProcessor>
FObserverFlushRunResult RunDriver(const TSharedPtr<FMassEntityManager>& EntityManager, const int32 Seed, const EObserverFlushModelVariant Variant)
{
	auto MakeObserverOfSuite = [&EntityManager](FObserverFunction&& Function, const int16 Priority) -> UMassProcessor*
	{
		return Base::MakeObserver<TProcessor>(EntityManager, MoveTemp(Function), Priority);
	};
	return FObserverFlushDriver(EntityManager.ToSharedRef(), MakeObserverOfSuite, Seed, Variant).Run();
}

} // namespace UE::Mass::ModelTests::ObserverFlushModel
