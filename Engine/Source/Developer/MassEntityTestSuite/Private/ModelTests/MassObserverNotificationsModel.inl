// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's headers of test types and NewTestProcessor.

#pragma once

#include "Containers/StaticArray.h"
#include "Mass/ArchetypeTypes.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/ObserverManager.h"
#include "Mass/ObserverProcessor.h"
#include "Mass/Processor.h"
#include "Math/RandomStream.h"

//-----------------------------------------------------------------------------
// Model-based test of observer notifications raised by synchronous entity manager calls while no observer lock is held.
// FObserverNotificationsModel states, per call, which observer is notified of which operation, in what order, over which entities,
// and what those entities hold at that moment.
// FObserverNotificationsDriver applies a seeded random sequence of entity creation and destruction, composition changes
// and observer registration changes to a real entity manager and to the model, and reports the first call whose notifications,
// whose effect on the commands the observers push, or the entities' state after which, disagree.
//
// The rules the model states:
// - an operation notifies the observers registered for it and for an element it changes, and no others:
//   creating an entity notifies CreateEntity observers of its elements and not AddElement observers,
//   destroying one notifies DestroyEntity observers and not RemoveElement observers
// - adding an element the entity has, or removing one it lacks, notifies nobody;
//   a fragment instance added to an entity that has the fragment still has its value written
// - an add is notified after the change, with the value of an added fragment instance already set
// - a removal and a destruction are notified before the change, while the entity still has the element
// - a call that removes and adds notifies the removal first; a batch call does so for one archetype's entities after another
// - an observer registered for several of the changed elements runs once per notification
// - observers run element by element, in the order the notification lists the changed elements, each at the first of them it is registered for;
//   the observers of one element run in descending execution priority
// - a batch destroy, and a batch create whose creation context goes away, flush the entity manager's deferred commands
//   before returning if they ran an observer; any other call leaves the commands its observers push pending
//
// Pinned as current behaviour, not as contract:
// - the order of the changed elements in a notification, which the model reads from the entity manager,
//   and with it the order in which observers registered for different elements run
// - which calls flush the deferred commands, and that the commands of one flush run in the order the notifications pushed them
//
// Not covered: observer locks and creation contexts kept alive, notifications raised by flushed commands, observers that change
// composition, observers of equal priority, queries of observers, sparse elements, shared and chunk fragments, relations,
// UMassObserverProcessor registration, calls made off the game thread or while processing.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ObserverNotificationsModel
{

inline constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
inline constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 500;
constexpr int32 MaxLiveEntities = 24;
constexpr int32 MaxBatchSize = 6;
/** Observer 0 has the highest execution priority, the last one the lowest. */
constexpr int32 NumObservers = 5;
constexpr int32 NumOperations = static_cast<int32>(EMassObservedOperation::MAX);

enum class EElement : uint8
{
	/** Every entity has it, so it is only ever part of a creation or a destruction. */
	Int,
	Float,
	TagA,
	TagB,
	MAX
};
constexpr int32 NumElements = static_cast<int32>(EElement::MAX);

/** One bit per EElement. */
using FElementMask = uint8;
/** One bit per observer. */
using FObserverMask = uint8;
/** One bit per EMassObservedOperation, the values of EMassObservedOperationFlags. */
using FOperationMask = uint8;
static_assert(NumElements <= sizeof(FElementMask) * 8, "Every EElement has a bit in FElementMask.");
static_assert(NumObservers <= sizeof(FObserverMask) * 8, "Every observer has a bit in FObserverMask.");
static_assert(NumOperations <= sizeof(FOperationMask) * 8, "Every EMassObservedOperation has a bit in FOperationMask.");

constexpr FElementMask ToMask(const EElement Element)
{
	return static_cast<FElementMask>(1 << static_cast<int32>(Element));
}
constexpr FElementMask IntMask = ToMask(EElement::Int);
constexpr FElementMask FloatMask = ToMask(EElement::Float);
constexpr FElementMask TagAMask = ToMask(EElement::TagA);
constexpr FElementMask TagBMask = ToMask(EElement::TagB);
constexpr FElementMask AllElementsMask = (1 << NumElements) - 1;
constexpr FOperationMask AllOperationsMask = (1 << NumOperations) - 1;

inline TNotNull<const UScriptStruct*> GetStruct(const EElement Element)
{
	switch (Element)
	{
	case EElement::Int: return FTestFragment_Int::StaticStruct();
	case EElement::Float: return FTestFragment_Float::StaticStruct();
	case EElement::TagA: return FTestTag_A::StaticStruct();
	case EElement::TagB: return FTestTag_B::StaticStruct();
	default: checkNoEntry(); return FTestFragment_Int::StaticStruct();
	}
}

/**
 * A step rolls a number in [0, 100) and runs the operation whose band holds it.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range flushes the deferred commands.
 * Below MinLiveEntities every roll creates a batch, and at MaxLiveEntities or more a roll in the two create bands flushes them.
 * So does a roll in the Unregister band while nothing is registered.
 * The steps DirectedSilentBatchCallStep describes do not roll.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 StepRollEndCreate = 8;
constexpr int32 StepRollEndBatchCreate = 14;
constexpr int32 StepRollEndDestroy = 19;
constexpr int32 StepRollEndBatchDestroy = 24;
constexpr int32 StepRollEndAddElement = 36;
constexpr int32 StepRollEndAddFloatInstance = 46;
constexpr int32 StepRollEndRemoveElement = 58;
constexpr int32 StepRollEndSwapTags = 66;
constexpr int32 StepRollEndBatchChangeTags = 78;
constexpr int32 StepRollEndRegister = 90;
constexpr int32 StepRollEndUnregister = 94;
/** The ends of the bands of an operation roll, in the order of the constants above. */
struct FOperationRollBands
{
	int32 EndCreate;
	int32 EndBatchCreate;
	int32 EndDestroy;
	int32 EndBatchDestroy;
	int32 EndAddElement;
	int32 EndAddFloatInstance;
	int32 EndRemoveElement;
	int32 EndSwapTags;
	int32 EndBatchChangeTags;
	int32 EndRegister;
	int32 EndUnregister;
};
inline constexpr FOperationRollBands StepRollBands = { StepRollEndCreate, StepRollEndBatchCreate, StepRollEndDestroy, StepRollEndBatchDestroy
	, StepRollEndAddElement, StepRollEndAddFloatInstance, StepRollEndRemoveElement, StepRollEndSwapTags, StepRollEndBatchChangeTags
	, StepRollEndRegister, StepRollEndUnregister };
/**
 * From this step on the sequence is directed once, for as many steps as it takes, and not rolled:
 * with observer commands pending it unregisters everything and then makes one batch call.
 * A batch call that notifies nobody while commands are pending is too rare in the rolled steps for every seed to make one.
 */
constexpr int32 DirectedSilentBatchCallStep = 250;
/** Below this many live entities every rolled step creates a batch. */
constexpr int32 MinLiveEntities = 4;

enum class EOperationKind : uint8
{
	Create,
	/** BatchCreateEntities, the returned reference to the creation context is dropped at once. */
	BatchCreate,
	Destroy,
	/** BatchDestroyEntityChunks. */
	BatchDestroy,
	/** Adds one fragment or tag to one entity. */
	AddElement,
	/** Adds a Float fragment instance carrying a value to one entity. */
	AddFloatInstance,
	/** Removes one fragment or tag from one entity. */
	RemoveElement,
	SwapTags,
	BatchChangeTags,
	Register,
	Unregister,
	FlushCommands,
	MAX
};

/** Sorted by handle index, all of one composition. */
using FEntityGroup = TArray<FMassEntityHandle>;

struct FOperation
{
	EOperationKind Kind = EOperationKind::MAX;
	/**
	 * Create and BatchCreate: one group, the created entities.
	 * BatchDestroy and BatchChangeTags: the groups in the order the call is given them.
	 * Every other entity operation: one group of one entity.
	 */
	TArray<FEntityGroup> Groups;
	/** The composition to create, or the elements to add. */
	FElementMask Added = 0;
	/** The elements to remove. */
	FElementMask Removed = 0;
	/** AddFloatInstance: the value the instance carries. */
	int32 FloatValue = 0;
	/** Register and Unregister: the observer, the element and the operations. */
	int32 Observer = INDEX_NONE;
	EElement Element = EElement::MAX;
	FOperationMask Operations = 0;
};

struct FNotification
{
	int32 Observer = INDEX_NONE;
	EMassObservedOperation Operation = EMassObservedOperation::MAX;
	/** The observed elements the operation changes, in the order the observer is given them. */
	TArray<EElement, TInlineAllocator<NumElements>> Elements;
	/** Sorted by handle index. */
	TArray<FMassEntityHandle> Entities;
	/** Per entity of Entities: the elements it has when the observer runs. */
	TArray<FElementMask> ElementsWhenNotified;
	/**
	 * Per entity of Entities: the value of its Float fragment when the observer runs, 0 without the fragment.
	 * The driver records MIN_int32 for a value that is not a whole number.
	 */
	TArray<int32> FloatValuesWhenNotified;

	/** Whether both are the same observer notified of the same operation on the same elements and entities. */
	bool IsSameCall(const FNotification& Other) const
	{
		return Observer == Other.Observer && Operation == Other.Operation && Elements == Other.Elements && Entities == Other.Entities;
	}

	bool operator==(const FNotification& Other) const
	{
		return IsSameCall(Other) && ElementsWhenNotified == Other.ElementsWhenNotified
			&& FloatValuesWhenNotified == Other.FloatValuesWhenNotified;
	}
};

enum class EObserverNotificationsModelVariant : uint8
{
	Reference,
	/** Known-bad: creating an entity also notifies the AddElement observers of its elements. */
	CreationNotifiesAddElementObservers,
	/** Known-bad: destroying an entity also notifies the RemoveElement observers of its elements. */
	DestructionNotifiesRemoveElementObservers,
	/** Known-bad: adding an element the entity has notifies. */
	PresentElementAddNotifies,
	/** Known-bad: removing an element the entity lacks notifies. */
	AbsentElementRemovalNotifies,
	/** Known-bad: a removal is notified after the change. */
	RemovalNotifiedAfterTheChange,
	/** Known-bad: an observer registered for several of the changed elements runs once per element. */
	ObserverRunsOncePerElement,
	/** Known-bad: observers of one element run in ascending execution priority. */
	LowPriorityRunsFirst,
	/** Known-bad: the value of an added fragment instance is set after the notification. */
	InstanceValueSetAfterNotification,
	/** Known-bad: a batch call notifies every removal before any add. */
	BatchRemovalsBeforeAllAdds,
	/** Known-bad: no entity operation flushes the deferred commands. */
	ObserverCommandsNeverFlushed,
	/** Known-bad: a batch destroy and a batch create flush the deferred commands whether or not they ran an observer. */
	BatchCallsAlwaysFlush,
	/** Known-bad: a fragment instance added to an entity that has the fragment does not have its value written. */
	PresentFragmentInstanceValueNotWritten,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(EObserverNotificationsModelVariant::MAX);

struct FKnownBadVariant
{
	EObserverNotificationsModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
inline constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EObserverNotificationsModelVariant::CreationNotifiesAddElementObservers, TEXT("whose creation notifies AddElement observers")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::DestructionNotifiesRemoveElementObservers, TEXT("whose destruction notifies RemoveElement observers")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::PresentElementAddNotifies, TEXT("notifying the add of an element the entity has")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::AbsentElementRemovalNotifies, TEXT("notifying the removal of an element the entity lacks")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::RemovalNotifiedAfterTheChange, TEXT("notifying a removal after the change")
		, TEXT("elements when notified") },
	{ EObserverNotificationsModelVariant::ObserverRunsOncePerElement, TEXT("running an observer once per changed element")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::LowPriorityRunsFirst, TEXT("running observers in ascending priority"), TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::InstanceValueSetAfterNotification, TEXT("setting an instance's value after the notification")
		, TEXT("Float value when notified") },
	{ EObserverNotificationsModelVariant::BatchRemovalsBeforeAllAdds, TEXT("whose batch call notifies every removal before any add")
		, TEXT("notifications differ") },
	{ EObserverNotificationsModelVariant::ObserverCommandsNeverFlushed, TEXT("whose entity operations never flush the deferred commands")
		, TEXT("observer commands") },
	{ EObserverNotificationsModelVariant::BatchCallsAlwaysFlush, TEXT("whose batch calls flush the deferred commands without having run an observer")
		, TEXT("observer commands") },
	{ EObserverNotificationsModelVariant::PresentFragmentInstanceValueNotWritten
		, TEXT("not writing the value of an instance of a fragment the entity has")
		, TEXT("to have Float value") },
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

/** The entities, the observer registrations and the pending observer commands, and what each operation makes of them. */
struct FObserverNotificationsModel
{
	struct FEntity
	{
		FElementMask Elements = 0;
		/** 0 without the fragment. */
		int32 FloatValue = 0;

		bool operator==(const FEntity& Other) const
		{
			return Elements == Other.Elements && FloatValue == Other.FloatValue;
		}
	};

	/** What one operation makes the observers do. */
	struct FExpectation
	{
		TArray<FNotification> Notifications;
		/** The ids of the observer commands that run before the operation returns, in order. */
		TArray<int32> CommandsRun;

		bool operator==(const FExpectation& Other) const
		{
			return Notifications == Other.Notifications && CommandsRun == Other.CommandsRun;
		}
	};

	TMap<FMassEntityHandle, FEntity> Entities;
	/** The observers registered per element and operation. */
	FObserverMask Registered[NumElements][NumOperations] = {};
	/** The order in which a notification lists the elements it is about, set by the driver. */
	TStaticArray<EElement, NumElements> ElementOrder;
	/** The ids of the commands pushed by observers that have not run, in push order. */
	TArray<int32> PendingCommands;
	/** Every notification pushes one command, with the next id. */
	int32 NextCommandId = 0;
	EObserverNotificationsModelVariant Variant = EObserverNotificationsModelVariant::Reference;

	/** Applies the operation to the state. */
	FExpectation Apply(const FOperation& Operation)
	{
		FExpectation Expectation;
		bool bFlushesIfNotified = false;
		switch (Operation.Kind)
		{
		case EOperationKind::BatchCreate:
			bFlushesIfNotified = true;
			[[fallthrough]];
		case EOperationKind::Create:
			for (const FMassEntityHandle Handle : Operation.Groups[0])
			{
				Entities.Add(Handle).Elements = Operation.Added;
			}
			Notify(EMassObservedOperation::CreateEntity, Operation.Added, Operation.Groups[0], Expectation);
			if (Variant == EObserverNotificationsModelVariant::CreationNotifiesAddElementObservers)
			{
				Notify(EMassObservedOperation::AddElement, Operation.Added, Operation.Groups[0], Expectation);
			}
			break;
		case EOperationKind::BatchDestroy:
			bFlushesIfNotified = true;
			[[fallthrough]];
		case EOperationKind::Destroy:
			for (const FEntityGroup& Group : Operation.Groups)
			{
				const FElementMask Elements = Entities.FindChecked(Group[0]).Elements;
				if (Variant == EObserverNotificationsModelVariant::DestructionNotifiesRemoveElementObservers)
				{
					Notify(EMassObservedOperation::RemoveElement, Elements, Group, Expectation);
				}
				Notify(EMassObservedOperation::DestroyEntity, Elements, Group, Expectation);
				for (const FMassEntityHandle Handle : Group)
				{
					Entities.Remove(Handle);
				}
			}
			break;
		case EOperationKind::AddElement:
		case EOperationKind::AddFloatInstance:
		case EOperationKind::RemoveElement:
		case EOperationKind::SwapTags:
			ChangeGroup(Operation, Operation.Groups[0], Expectation, /*bNotifyRemoval=*/true, /*bNotifyAdd=*/true);
			break;
		case EOperationKind::BatchChangeTags:
			if (Variant == EObserverNotificationsModelVariant::BatchRemovalsBeforeAllAdds)
			{
				// the adds are notified by a second pass that changes nothing more: its entities have what the first pass added
				TArray<FElementMask, TInlineAllocator<8>> AddedPerGroup;
				for (const FEntityGroup& Group : Operation.Groups)
				{
					AddedPerGroup.Add(Operation.Added & ~Entities.FindChecked(Group[0]).Elements);
					ChangeGroup(Operation, Group, Expectation, /*bNotifyRemoval=*/true, /*bNotifyAdd=*/false);
				}
				for (int32 GroupIndex = 0; GroupIndex < Operation.Groups.Num(); ++GroupIndex)
				{
					Notify(EMassObservedOperation::AddElement, AddedPerGroup[GroupIndex], Operation.Groups[GroupIndex], Expectation);
				}
			}
			else
			{
				for (const FEntityGroup& Group : Operation.Groups)
				{
					ChangeGroup(Operation, Group, Expectation, /*bNotifyRemoval=*/true, /*bNotifyAdd=*/true);
				}
			}
			break;
		case EOperationKind::Register:
		case EOperationKind::Unregister:
			for (int32 OperationIndex = 0; OperationIndex < NumOperations; ++OperationIndex)
			{
				if (Operation.Operations & (1 << OperationIndex))
				{
					FObserverMask& Observers = Registered[static_cast<int32>(Operation.Element)][OperationIndex];
					const FObserverMask Observer = static_cast<FObserverMask>(1 << Operation.Observer);
					Observers = Operation.Kind == EOperationKind::Register ? (Observers | Observer) : (Observers & ~Observer);
				}
			}
			break;
		case EOperationKind::FlushCommands:
			break;
		default:
			checkNoEntry();
			break;
		}

		for (int32 NotificationIndex = 0; NotificationIndex < Expectation.Notifications.Num(); ++NotificationIndex)
		{
			PendingCommands.Add(NextCommandId++);
		}
		const bool bRanObserver = Expectation.Notifications.Num() > 0 || Variant == EObserverNotificationsModelVariant::BatchCallsAlwaysFlush;
		const bool bOperationFlushes = bFlushesIfNotified && bRanObserver
			&& Variant != EObserverNotificationsModelVariant::ObserverCommandsNeverFlushed;
		if (bOperationFlushes || Operation.Kind == EOperationKind::FlushCommands)
		{
			Expectation.CommandsRun = MoveTemp(PendingCommands);
			PendingCommands.Reset();
		}
		return Expectation;
	}

	/** @return the operations Observer is registered for on Element, as the operation flags AddObserverInstance takes. */
	FOperationMask GetRegisteredOperations(const int32 Observer, const EElement Element) const
	{
		FOperationMask Operations = 0;
		for (int32 OperationIndex = 0; OperationIndex < NumOperations; ++OperationIndex)
		{
			if (Registered[static_cast<int32>(Element)][OperationIndex] & (1 << Observer))
			{
				Operations |= static_cast<FOperationMask>(1 << OperationIndex);
			}
		}
		return Operations;
	}

private:
	/** Removes Operation.Removed from and adds Operation.Added to the entities of one composition, as one change. */
	void ChangeGroup(const FOperation& Operation, const FEntityGroup& Group, FExpectation& Expectation, const bool bNotifyRemoval
		, const bool bNotifyAdd)
	{
		const FElementMask ElementsBefore = Entities.FindChecked(Group[0]).Elements;
		const FElementMask Removed = Operation.Removed & ElementsBefore;
		const FElementMask Added = Operation.Added & ~ElementsBefore;
		const bool bRemovalNotifiedFirst = Variant != EObserverNotificationsModelVariant::RemovalNotifiedAfterTheChange;
		const bool bValueSetFirst = Variant != EObserverNotificationsModelVariant::InstanceValueSetAfterNotification;
		const bool bValueWritten = Variant != EObserverNotificationsModelVariant::PresentFragmentInstanceValueNotWritten
			|| !(ElementsBefore & FloatMask);
		const bool bAbsentRemovalNotified = Variant == EObserverNotificationsModelVariant::AbsentElementRemovalNotifies;
		const FElementMask NotifiedRemoved = bAbsentRemovalNotified ? Operation.Removed : Removed;

		if (bNotifyRemoval && bRemovalNotifiedFirst)
		{
			Notify(EMassObservedOperation::RemoveElement, NotifiedRemoved, Group, Expectation);
		}
		for (const FMassEntityHandle Handle : Group)
		{
			FEntity& Entity = Entities.FindChecked(Handle);
			Entity.Elements = (Entity.Elements & ~Removed) | Added;
			if (Removed & FloatMask)
			{
				Entity.FloatValue = 0;
			}
			if (Operation.Kind == EOperationKind::AddFloatInstance && bValueSetFirst && bValueWritten)
			{
				// the reference writes the value whether or not the entity had the fragment, bValueWritten is false only in a known-bad variant
				Entity.FloatValue = Operation.FloatValue;
			}
		}
		if (bNotifyRemoval && !bRemovalNotifiedFirst)
		{
			Notify(EMassObservedOperation::RemoveElement, NotifiedRemoved, Group, Expectation);
		}
		if (bNotifyAdd)
		{
			const bool bNotifyPresent = Variant == EObserverNotificationsModelVariant::PresentElementAddNotifies;
			Notify(EMassObservedOperation::AddElement, bNotifyPresent ? Operation.Added : Added, Group, Expectation);
		}
		if (Operation.Kind == EOperationKind::AddFloatInstance && !bValueSetFirst)
		{
			Entities.FindChecked(Group[0]).FloatValue = Operation.FloatValue;
		}
	}

public:
	/**
	 * One notification of the observer manager: the entities are passed as they are in the model at this moment.
	 * @param ExcludedPerElement if set, per EElement the observers that are left out where they would run for that element
	 */
	void Notify(const EMassObservedOperation Operation, const FElementMask Changed, const FEntityGroup& Group, FExpectation& Expectation
		, const FObserverMask* ExcludedPerElement = nullptr) const
	{
		const int32 OperationIndex = static_cast<int32>(Operation);
		FNotification Notification;
		Notification.Operation = Operation;
		for (const EElement Element : ElementOrder)
		{
			if ((Changed & ToMask(Element)) && Registered[static_cast<int32>(Element)][OperationIndex] != 0)
			{
				Notification.Elements.Add(Element);
			}
		}
		if (Notification.Elements.IsEmpty())
		{
			return;
		}
		Notification.Entities = Group;
		for (const FMassEntityHandle Handle : Group)
		{
			const FEntity& Entity = Entities.FindChecked(Handle);
			Notification.ElementsWhenNotified.Add(Entity.Elements);
			Notification.FloatValuesWhenNotified.Add(Entity.FloatValue);
		}

		FObserverMask ObserversRun = 0;
		for (const EElement Element : Notification.Elements)
		{
			FObserverMask Observers = Registered[static_cast<int32>(Element)][OperationIndex] & ~ObserversRun;
			if (Variant != EObserverNotificationsModelVariant::ObserverRunsOncePerElement)
			{
				ObserversRun |= Observers;
			}
			if (ExcludedPerElement)
			{
				// an excluded observer has had its run: it does not run at a later element either
				Observers &= ~ExcludedPerElement[static_cast<int32>(Element)];
			}
			for (int32 Position = 0; Position < NumObservers; ++Position)
			{
				const int32 Observer = Variant == EObserverNotificationsModelVariant::LowPriorityRunsFirst ? NumObservers - 1 - Position : Position;
				if (Observers & (1 << Observer))
				{
					Expectation.Notifications.Add_GetRef(Notification).Observer = Observer;
				}
			}
		}
	}
};

struct FObserverNotificationsCoverage
{
	/** Per variant: the operations a model of that variant expects something else of, or is left in another state by, than the reference model. */
	int32 NumOperationsVariantGetsWrong[NumVariants] = {};
	int32 NumNotifications = 0;
	/** Notifications of an observer registered for more than one of the elements the notification lists. */
	int32 NumNotificationsOfSeveralElementsToOneObserver = 0;
	/** Notifications of batch calls that list more than one entity. */
	int32 NumNotificationsOfSeveralEntities = 0;
	/** Batch calls that were given entities of more than one composition and notified for more than one of them. */
	int32 NumBatchCallsNotifyingForSeveralGroups = 0;
	/** Batch destroys that ran commands pushed by the observers of an earlier operation. */
	int32 NumBatchDestroysRunningEarlierCommands = 0;
	/** Batch creates that ran commands pushed by the observers of an earlier operation. */
	int32 NumBatchCreatesRunningEarlierCommands = 0;
	int32 NumUnregistrations = 0;
};

struct FObserverNotificationsRunResult
{
	/** The first failure of any check Run() makes, before the first step and in the cleanup included; empty if none failed. */
	FString Mismatch;
	FObserverNotificationsCoverage Coverage;
};

/** Something the operation sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FObserverNotificationsRunResult&);
};
inline constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("notifies an observer registered for several of the changed elements")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumNotificationsOfSeveralElementsToOneObserver > 0; } },
	{ TEXT("notifies of several entities at once")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumNotificationsOfSeveralEntities > 0; } },
	{ TEXT("makes a batch call that notifies for entities of several compositions")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumBatchCallsNotifyingForSeveralGroups > 0; } },
	{ TEXT("makes a batch destroy run the observer commands of an earlier operation")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumBatchDestroysRunningEarlierCommands > 0; } },
	{ TEXT("makes a batch create run the observer commands of an earlier operation")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumBatchCreatesRunningEarlierCommands > 0; } },
	{ TEXT("unregisters observers")
		, [](const FObserverNotificationsRunResult& Result) { return Result.Coverage.NumUnregistrations > 0; } },
};

/** Receives the execution context of one notification. */
using FObserverFunction = TFunction<void(FMassExecutionContext&)>;
/**
 * Creates an observer processor of the suite's test processor type, initialized for the entity manager and not registered.
 * The processor has the given execution priority and calls the function, with no query of its own, every time it is executed.
 */
using FObserverFactory = TFunctionRef<UMassProcessor*(FObserverFunction&&, int16)>;

/** Applies one seeded operation sequence to an entity manager and to the model. */
struct FObserverNotificationsDriver
{
	FObserverNotificationsDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const FObserverFactory ObserverFactory, const int32 InSeed
		, const EObserverNotificationsModelVariant InVariant)
		: EntityManager(InEntityManager)
		, RandomStream(InSeed)
		, Seed(InSeed)
	{
		Model.Variant = InVariant;

		for (int32 Composition = 0; Composition <= AllElementsMask; ++Composition)
		{
			if (Composition & IntMask)
			{
				TArray<const UScriptStruct*, TInlineAllocator<NumElements>> ElementTypes;
				for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
				{
					if (Composition & (1 << ElementIndex))
					{
						ElementTypes.Add(GetStruct(static_cast<EElement>(ElementIndex)));
					}
				}
				Archetypes[Composition] = EntityManager->CreateArchetype(ElementTypes);
			}
		}

		TArray<const UScriptStruct*> OrderedTypes;
		EntityManager->GetArchetypeComposition(Archetypes[AllElementsMask]).GetElementsBitSet().ExportTypes(OrderedTypes);
		int32 NumOrdered = 0;
		for (const UScriptStruct* Type : OrderedTypes)
		{
			const EElement Element = FindElement(Type);
			if (Element != EElement::MAX && NumOrdered < NumElements)
			{
				Model.ElementOrder[NumOrdered++] = Element;
			}
		}
		bElementOrderKnown = NumOrdered == NumElements;

		for (int32 ObserverIndex = 0; ObserverIndex < NumObservers; ++ObserverIndex)
		{
			Observers[ObserverIndex] = ObserverFactory([this, ObserverIndex](FMassExecutionContext& Context)
				{
					OnNotified(ObserverIndex, Context);
				}, static_cast<int16>(NumObservers - ObserverIndex));
		}
	}

	~FObserverNotificationsDriver()
	{
		ensureMsgf(!bRunStarted || bCleanupDone
			, TEXT("a run of the driver ended without UnregisterObservers() and FlushCommandsAndDestroyEntities()"));
	}

	FObserverNotificationsRunResult Run()
	{
		CheckBeforeFirstStep();
		for (int32 Index = 0; Index < NumStepsPerSeed && !HasFailed(); ++Index)
		{
			Step(Index);
		}

		UnregisterObservers();
		FlushCommandsAndDestroyEntities();
		return Result;
	}

protected:
	void CheckBeforeFirstStep()
	{
		bRunStarted = true;
		if (!bElementOrderKnown)
		{
			Fail(TEXT("the composition of the archetype that has every element does not list the four elements"));
		}
		else if (EntityManager->Defer().HasPendingCommands())
		{
			Fail(TEXT("the entity manager has pending commands before the first step"));
		}
	}

	/**
	 * The first part of the cleanup: from here on the observers record nothing and push no command.
	 * A derived Run() calls this, and then FlushCommandsAndDestroyEntities(), before the driver is destroyed.
	 * The function of the observers captures the driver, and the entity manager they are registered with outlives it.
	 */
	void UnregisterObservers()
	{
		bCleaningUp = true;
		for (int32 ObserverIndex = 0; ObserverIndex < NumObservers; ++ObserverIndex)
		{
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				const EElement Element = static_cast<EElement>(ElementIndex);
				const FOperationMask Operations = Model.GetRegisteredOperations(ObserverIndex, Element);
				if (Operations != 0)
				{
					EntityManager->GetObserverManager().RemoveObserverInstance(GetStruct(Element)
						, static_cast<EMassObservedOperationFlags>(Operations), Observers[ObserverIndex]);
				}
			}
		}
	}

	/**
	 * The rest of the cleanup: runs the commands the observers pushed and destroys the entities.
	 * A derived Run() calls this after UnregisterObservers() and before the driver is destroyed.
	 * The commands capture the driver, and the entity manager that holds them until they are flushed outlives it.
	 * The next run on the entity manager starts with no observers, no pending commands and no entities.
	 */
	void FlushCommandsAndDestroyEntities()
	{
		EntityManager->FlushCommands();
		if (EntityManager->Defer().HasPendingCommands())
		{
			EntityManager->Defer().CancelCommands();
			Fail(TEXT("commands are pending after the cleanup flush, they were cancelled"));
		}
		EntityManager->BatchDestroyEntities(LiveHandles);
		bCleanupDone = bCleaningUp;
	}

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	/** @return the first failure of any check, empty if none failed */
	const FString& GetMismatch() const
	{
		return Result.Mismatch;
	}

	FMassEntityManager& GetEntityManager() const
	{
		return *EntityManager;
	}

	/** @return the model, for a derived driver whose own model works on its state */
	FObserverNotificationsModel& GetModel()
	{
		return Model;
	}

	/** @return the entities of the model in creation order */
	TConstArrayView<FMassEntityHandle> GetLiveHandles() const
	{
		return LiveHandles;
	}

	/** @return the stream every random choice of the sequence is drawn from */
	FRandomStream& GetRandomStream()
	{
		return RandomStream;
	}

	/** Starts a step: drops what the observers recorded during the step before. */
	void BeginStep(const int32 InStepIndex)
	{
		StepIndex = InStepIndex;
		Notifications.Reset();
		CommandsRun.Reset();
		NumInvalidCollections = 0;
	}

	/**
	 * Compares what the observers recorded during the step, and the entity manager's state, with the expectation and the model.
	 * The first difference fails the run.
	 * @param Operation the operation the step executed
	 */
	void CompareStep(const FOperation& Operation, const FObserverNotificationsModel::FExpectation& Expectation)
	{
		CurrentOperation = &Operation;
		Compare(Expectation);
		CurrentOperation = nullptr;
	}

	/**
	 * Records the failure of a check, unless one has been recorded: the first failure is the result of the run.
	 * @param Operation the operation the failure is reported for, if it is not one CompareStep() is comparing
	 */
	void Fail(const FString& Description, const FOperation* Operation = nullptr)
	{
		if (Result.Mismatch.IsEmpty())
		{
			Operation = Operation ? Operation : CurrentOperation;
			const FString Where = bCleaningUp ? FString(TEXT("the cleanup")) : FString::Printf(TEXT("step %d"), StepIndex);
			const int32 Kind = Operation ? static_cast<int32>(Operation->Kind) : INDEX_NONE;
			Result.Mismatch = FString::Printf(TEXT("seed %d, %s, operation kind %d: %s"), Seed, *Where, Kind, *Description);
		}
	}

	FMassEntityHandle PickLive()
	{
		return LiveHandles[RandomStream.RandRange(0, LiveHandles.Num() - 1)];
	}

	/**
	 * Rolls a number in [0, 100) and makes the operation whose band holds it, with the exceptions FOperationRollBands lists.
	 * @param PickEntity picks the live entity of an operation of the given kind that is made on one entity
	 */
	FOperation RollOperation(const FOperationRollBands& Bands, const TFunctionRef<FMassEntityHandle(EOperationKind)> PickEntity)
	{
		constexpr EElement OptionalElements[] = { EElement::Float, EElement::TagA, EElement::TagB };

		FOperation Operation;
		const int32 NumLive = Model.Entities.Num();
		const int32 Roll = RandomStream.RandRange(0, 99);
		if (NumLive < MinLiveEntities || (Roll < Bands.EndBatchCreate && Roll >= Bands.EndCreate && NumLive < MaxLiveEntities))
		{
			Operation.Kind = EOperationKind::BatchCreate;
			Operation.Added = PickComposition();
			Operation.Groups.AddDefaulted();
		}
		else if (Roll < Bands.EndCreate && NumLive < MaxLiveEntities)
		{
			Operation.Kind = EOperationKind::Create;
			Operation.Added = PickComposition();
			Operation.Groups.AddDefaulted();
		}
		else if (Roll < Bands.EndBatchCreate)
		{
			// no room to create
			Operation.Kind = EOperationKind::FlushCommands;
		}
		else if (Roll < Bands.EndDestroy)
		{
			Operation.Kind = EOperationKind::Destroy;
			Operation.Groups.Add({ PickEntity(Operation.Kind) });
		}
		else if (Roll < Bands.EndBatchDestroy)
		{
			Operation.Kind = EOperationKind::BatchDestroy;
			Operation.Groups = PickLiveGroups();
		}
		else if (Roll < Bands.EndAddElement)
		{
			Operation.Kind = EOperationKind::AddElement;
			Operation.Groups.Add({ PickEntity(Operation.Kind) });
			Operation.Added = ToMask(PickFrom(RandomStream, OptionalElements));
		}
		else if (Roll < Bands.EndAddFloatInstance)
		{
			Operation.Kind = EOperationKind::AddFloatInstance;
			Operation.Groups.Add({ PickEntity(Operation.Kind) });
			Operation.Added = FloatMask;
			Operation.FloatValue = MakeValue();
		}
		else if (Roll < Bands.EndRemoveElement)
		{
			Operation.Kind = EOperationKind::RemoveElement;
			Operation.Groups.Add({ PickEntity(Operation.Kind) });
			Operation.Removed = ToMask(PickFrom(RandomStream, OptionalElements));
		}
		else if (Roll < Bands.EndSwapTags)
		{
			Operation.Kind = EOperationKind::SwapTags;
			Operation.Groups.Add({ PickEntity(Operation.Kind) });
			const bool bAToB = RandomStream.RandRange(0, 1) == 1;
			Operation.Removed = bAToB ? TagAMask : TagBMask;
			Operation.Added = bAToB ? TagBMask : TagAMask;
		}
		else if (Roll < Bands.EndBatchChangeTags)
		{
			Operation.Kind = EOperationKind::BatchChangeTags;
			Operation.Groups = PickLiveGroups();
			// half of the changes add one tag and remove the other, which is what shows the order of removals and adds
			struct FTagChange
			{
				FElementMask Added;
				FElementMask Removed;
			};
			constexpr FElementMask BothTagsMask = TagAMask | TagBMask;
			constexpr FTagChange TagChanges[] = {
				{ TagAMask, 0 }, { TagBMask, 0 }, { BothTagsMask, 0 }, { 0, TagAMask }, { 0, TagBMask }, { 0, BothTagsMask },
				{ TagAMask, TagBMask }, { TagAMask, TagBMask }, { TagAMask, TagBMask },
				{ TagBMask, TagAMask }, { TagBMask, TagAMask }, { TagBMask, TagAMask },
			};
			const FTagChange& Change = TagChanges[RandomStream.RandRange(0, UE_ARRAY_COUNT(TagChanges) - 1)];
			Operation.Added = Change.Added;
			Operation.Removed = Change.Removed;
		}
		else if (Roll < Bands.EndRegister)
		{
			Operation.Kind = EOperationKind::Register;
			Operation.Observer = RandomStream.RandRange(0, NumObservers - 1);
			Operation.Element = static_cast<EElement>(RandomStream.RandRange(0, NumElements - 1));
			Operation.Operations = static_cast<FOperationMask>(RandomStream.RandRange(1, AllOperationsMask));
		}
		else if (Roll < Bands.EndUnregister)
		{
			if (!MakeUnregister(Operation))
			{
				Operation.Kind = EOperationKind::FlushCommands;
			}
		}
		else
		{
			Operation.Kind = EOperationKind::FlushCommands;
		}
		return Operation;
	}

	/** Runs the operation on the entity manager, and names the entities a creation made in the operation. */
	void Execute(FOperation& Operation)
	{
		const FMassEntityHandle Handle = Operation.Groups.Num() > 0 && Operation.Groups[0].Num() > 0 ? Operation.Groups[0][0] : FMassEntityHandle();
		switch (Operation.Kind)
		{
		case EOperationKind::Create:
			Operation.Groups[0].Add(EntityManager->CreateEntity(Archetypes[Operation.Added]));
			LiveHandles.Append(Operation.Groups[0]);
			break;
		case EOperationKind::BatchCreate:
			// the returned reference to the creation context goes away with this statement
			EntityManager->BatchCreateEntities(Archetypes[Operation.Added], RandomStream.RandRange(2, MaxBatchSize), Operation.Groups[0]);
			LiveHandles.Append(Operation.Groups[0]);
			SortByIndex(Operation.Groups[0]);
			break;
		case EOperationKind::Destroy:
			EntityManager->DestroyEntity(Handle);
			LiveHandles.Remove(Handle);
			break;
		case EOperationKind::BatchDestroy:
			EntityManager->BatchDestroyEntityChunks(MakeCollections(Operation.Groups));
			for (const FEntityGroup& Group : Operation.Groups)
			{
				for (const FMassEntityHandle Destroyed : Group)
				{
					LiveHandles.Remove(Destroyed);
				}
			}
			break;
		case EOperationKind::AddElement:
			if (Operation.Added == FloatMask)
			{
				EntityManager->AddFragmentToEntity(Handle, FTestFragment_Float::StaticStruct());
			}
			else
			{
				EntityManager->AddTagToEntity(Handle, Operation.Added == TagAMask ? FTestTag_A::StaticStruct() : FTestTag_B::StaticStruct());
			}
			break;
		case EOperationKind::AddFloatInstance:
		{
			const FInstancedStruct Instance = FInstancedStruct::Make(FTestFragment_Float(static_cast<float>(Operation.FloatValue)));
			EntityManager->AddFragmentInstanceListToEntity(Handle, MakeArrayView(&Instance, 1));
			break;
		}
		case EOperationKind::RemoveElement:
			if (Operation.Removed == FloatMask)
			{
				EntityManager->RemoveFragmentFromEntity(Handle, FTestFragment_Float::StaticStruct());
			}
			else
			{
				EntityManager->RemoveTagFromEntity(Handle, Operation.Removed == TagAMask ? FTestTag_A::StaticStruct() : FTestTag_B::StaticStruct());
			}
			break;
		case EOperationKind::SwapTags:
			EntityManager->SwapTagsForEntity(Handle, Operation.Removed == TagAMask ? FTestTag_A::StaticStruct() : FTestTag_B::StaticStruct()
				, Operation.Added == TagAMask ? FTestTag_A::StaticStruct() : FTestTag_B::StaticStruct());
			break;
		case EOperationKind::BatchChangeTags:
			EntityManager->BatchChangeTagsForEntities(MakeCollections(Operation.Groups), MakeTagBitSet(Operation.Added)
				, MakeTagBitSet(Operation.Removed));
			break;
		case EOperationKind::Register:
			EntityManager->GetObserverManager().AddObserverInstance(GetStruct(Operation.Element)
				, static_cast<EMassObservedOperationFlags>(Operation.Operations), Observers[Operation.Observer]);
			break;
		case EOperationKind::Unregister:
			EntityManager->GetObserverManager().RemoveObserverInstance(GetStruct(Operation.Element)
				, static_cast<EMassObservedOperationFlags>(Operation.Operations), Observers[Operation.Observer]);
			break;
		case EOperationKind::FlushCommands:
			EntityManager->FlushCommands();
			break;
		default:
			checkNoEntry();
			break;
		}
	}

private:
	static EElement FindElement(const UScriptStruct* Type)
	{
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if (GetStruct(static_cast<EElement>(ElementIndex)) == Type)
			{
				return static_cast<EElement>(ElementIndex);
			}
		}
		return EElement::MAX;
	}

	void OnNotified(const int32 ObserverIndex, FMassExecutionContext& Context)
	{
		if (bCleaningUp)
		{
			return;
		}
		FNotification& Notification = Notifications.AddDefaulted_GetRef();
		Notification.Observer = ObserverIndex;
		if (const FMassObserverExecutionContext* ObserverContext = Context.GetAuxData().GetPtr<FMassObserverExecutionContext>())
		{
			Notification.Operation = ObserverContext->GetOperationType();
			for (const UScriptStruct* Type : ObserverContext->GetTypesInOperation())
			{
				Notification.Elements.Add(FindElement(Type));
			}
		}
		// the handles of a collection that has no archetype, or is out of date, cannot be exported
		const FMassArchetypeEntityCollection& Collection = Context.GetEntityCollection();
		if (Collection.GetArchetype().IsValid() && Collection.IsUpToDate())
		{
			Collection.ExportEntityHandles(Notification.Entities);
		}
		else
		{
			++NumInvalidCollections;
		}
		SortByIndex(Notification.Entities);
		for (const FMassEntityHandle Handle : Notification.Entities)
		{
			FElementMask Elements = 0;
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				if (EntityManager->DoesEntityHaveElement(Handle, GetStruct(static_cast<EElement>(ElementIndex))))
				{
					Elements |= static_cast<FElementMask>(1 << ElementIndex);
				}
			}
			Notification.ElementsWhenNotified.Add(Elements);
			const FTestFragment_Float* FloatFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(Handle);
			const float FloatValue = FloatFragment ? FloatFragment->Value : 0.f;
			// a value that is not a whole number is recorded as one the model never expects
			const bool bIsWholeNumber = static_cast<float>(static_cast<int32>(FloatValue)) == FloatValue;
			Notification.FloatValuesWhenNotified.Add(bIsWholeNumber ? static_cast<int32>(FloatValue) : MIN_int32);
		}

		Context.Defer().PushCommand<FMassDeferredSetCommand>([this, CommandId = NextCommandId++](FMassEntityManager&)
			{
				CommandsRun.Add(CommandId);
			});
	}

	static void SortByIndex(TArray<FMassEntityHandle>& Handles)
	{
		Handles.Sort([](const FMassEntityHandle A, const FMassEntityHandle B)
			{
				return A.Index < B.Index;
			});
	}

	/** Never 0, so that a written value differs from a default constructed fragment. */
	int32 MakeValue()
	{
		return ++LastValue;
	}

	/** @return a live entity that lacks the Float fragment, searching from a random one, or any live entity if all have it. */
	FMassEntityHandle PickLivePreferablyWithoutFloat()
	{
		const int32 First = RandomStream.RandRange(0, LiveHandles.Num() - 1);
		for (int32 Offset = 0; Offset < LiveHandles.Num(); ++Offset)
		{
			const FMassEntityHandle Handle = LiveHandles[(First + Offset) % LiveHandles.Num()];
			if (!(Model.Entities.FindChecked(Handle).Elements & FloatMask))
			{
				return Handle;
			}
		}
		return LiveHandles[First];
	}

	/** @return up to MaxBatchSize live entities, grouped by composition, the groups in random order. */
	TArray<FEntityGroup> PickLiveGroups()
	{
		TArray<FMassEntityHandle> Handles = LiveHandles;
		const int32 Count = FMath::Min(Handles.Num(), RandomStream.RandRange(2, MaxBatchSize));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Handles.Swap(Index, RandomStream.RandRange(Index, Handles.Num() - 1));
		}
		Handles.SetNum(Count);

		TArray<FEntityGroup> Groups;
		TArray<FElementMask, TInlineAllocator<8>> GroupElements;
		for (const FMassEntityHandle Handle : Handles)
		{
			const FElementMask Elements = Model.Entities.FindChecked(Handle).Elements;
			int32 GroupIndex = GroupElements.Find(Elements);
			if (GroupIndex == INDEX_NONE)
			{
				GroupIndex = GroupElements.Add(Elements);
				Groups.AddDefaulted();
			}
			Groups[GroupIndex].Add(Handle);
		}
		for (int32 Index = Groups.Num() - 1; Index > 0; --Index)
		{
			Groups.Swap(Index, RandomStream.RandRange(0, Index));
		}
		for (FEntityGroup& Group : Groups)
		{
			SortByIndex(Group);
		}
		return Groups;
	}

	FElementMask PickComposition()
	{
		return static_cast<FElementMask>(IntMask | (RandomStream.RandRange(0, AllElementsMask) & ~IntMask));
	}

	static EElement PickFrom(FRandomStream& Stream, const TConstArrayView<EElement> Elements)
	{
		return Elements[Stream.RandRange(0, Elements.Num() - 1)];
	}

	/**
	 * Makes Operation unregister everything one observer is registered for on one element, starting the search at a random one of the pairs.
	 * Nothing else is unregistered: removing an observer where no observer is registered for the element and operation is reported through an ensure.
	 * @return false if nothing is registered
	 */
	bool MakeUnregister(FOperation& Operation)
	{
		const int32 NumPairs = NumObservers * NumElements;
		const int32 FirstPair = RandomStream.RandRange(0, NumPairs - 1);
		for (int32 Offset = 0; Offset < NumPairs; ++Offset)
		{
			const int32 Pair = (FirstPair + Offset) % NumPairs;
			const FOperationMask Operations = Model.GetRegisteredOperations(Pair / NumElements, static_cast<EElement>(Pair % NumElements));
			if (Operations != 0)
			{
				Operation.Kind = EOperationKind::Unregister;
				Operation.Observer = Pair / NumElements;
				Operation.Element = static_cast<EElement>(Pair % NumElements);
				Operation.Operations = Operations;
				return true;
			}
		}
		return false;
	}

	FOperation MakeOperation()
	{
		FOperation Operation;
		const int32 NumLive = Model.Entities.Num();
		const bool bDirected = StepIndex >= DirectedSilentBatchCallStep && !bDirectedBatchCallMade
			&& (bUnregisteringAll || Model.PendingCommands.Num() > 0);
		if (bDirected)
		{
			// no directed step flushes, so the commands that were pending when the first one ran still are when the batch call is made
			bUnregisteringAll = true;
			if (!MakeUnregister(Operation))
			{
				bDirectedBatchCallMade = true;
				if (NumLive < MaxLiveEntities)
				{
					Operation.Kind = EOperationKind::BatchCreate;
					Operation.Added = PickComposition();
					Operation.Groups.AddDefaulted();
				}
				else
				{
					Operation.Kind = EOperationKind::BatchDestroy;
					Operation.Groups = PickLiveGroups();
				}
			}
			return Operation;
		}
		return RollOperation(StepRollBands, [this](const EOperationKind Kind) -> FMassEntityHandle
			{
				// most entities end up with the fragment, and only an add to one without it is notified
				const bool bPreferablyWithoutFloat = Kind == EOperationKind::AddFloatInstance && RandomStream.RandRange(0, 1) == 1;
				return bPreferablyWithoutFloat ? PickLivePreferablyWithoutFloat() : PickLive();
			});
	}

	TArray<FMassArchetypeEntityCollection> MakeCollections(const TConstArrayView<FEntityGroup> Groups) const
	{
		TArray<FMassArchetypeEntityCollection> Collections;
		for (const FEntityGroup& Group : Groups)
		{
			Collections.Emplace(Archetypes[Model.Entities.FindChecked(Group[0]).Elements], Group, FMassArchetypeEntityCollection::NoDuplicates);
		}
		return Collections;
	}

	static FMassTagBitSet MakeTagBitSet(const FElementMask Tags)
	{
		FMassTagBitSet BitSet;
		if (Tags & TagAMask)
		{
			BitSet.Add<FTestTag_A>();
		}
		if (Tags & TagBMask)
		{
			BitSet.Add<FTestTag_B>();
		}
		return BitSet;
	}

	void Step(const int32 InStepIndex)
	{
		BeginStep(InStepIndex);
		FOperation Operation = MakeOperation();

		// a batch call reads the composition of its groups from the model, so the model is told only after the call
		Execute(Operation);

		if (Model.Variant == EObserverNotificationsModelVariant::Reference)
		{
			RecordCoverage(Operation);
		}
		CompareStep(Operation, Model.Apply(Operation));
	}

	void RecordCoverage(const FOperation& Operation)
	{
		FObserverNotificationsModel Reference = Model;
		const int32 NumPendingBefore = Reference.PendingCommands.Num();
		const FObserverNotificationsModel::FExpectation Expectation = Reference.Apply(Operation);
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			FObserverNotificationsModel ModelOfVariant = Model;
			ModelOfVariant.Variant = KnownBad.Variant;
			const bool bSameExpectation = ModelOfVariant.Apply(Operation) == Expectation;
			const bool bGetsWrong = !bSameExpectation || !ModelOfVariant.Entities.OrderIndependentCompareEqual(Reference.Entities);
			Result.Coverage.NumOperationsVariantGetsWrong[static_cast<int32>(KnownBad.Variant)] += bGetsWrong ? 1 : 0;
		}

		Result.Coverage.NumNotifications += Expectation.Notifications.Num();
		TArray<const FEntityGroup*, TInlineAllocator<8>> NotifiedGroups;
		for (const FNotification& Notification : Expectation.Notifications)
		{
			int32 NumElementsOfObserver = 0;
			for (const EElement Element : Notification.Elements)
			{
				const FObserverMask RegisteredForElement = Model.Registered[static_cast<int32>(Element)][static_cast<int32>(Notification.Operation)];
				NumElementsOfObserver += (RegisteredForElement & (1 << Notification.Observer)) ? 1 : 0;
			}
			Result.Coverage.NumNotificationsOfSeveralElementsToOneObserver += NumElementsOfObserver > 1 ? 1 : 0;
			Result.Coverage.NumNotificationsOfSeveralEntities += Notification.Entities.Num() > 1 ? 1 : 0;
			for (const FEntityGroup& Group : Operation.Groups)
			{
				if (Group == Notification.Entities)
				{
					NotifiedGroups.AddUnique(&Group);
				}
			}
		}
		const bool bBatchCall = Operation.Kind == EOperationKind::BatchDestroy || Operation.Kind == EOperationKind::BatchChangeTags;
		Result.Coverage.NumBatchCallsNotifyingForSeveralGroups += bBatchCall && NotifiedGroups.Num() > 1 ? 1 : 0;
		const bool bRunsEarlierCommands = NumPendingBefore > 0 && Expectation.CommandsRun.Num() > 0;
		Result.Coverage.NumBatchDestroysRunningEarlierCommands += Operation.Kind == EOperationKind::BatchDestroy && bRunsEarlierCommands ? 1 : 0;
		Result.Coverage.NumBatchCreatesRunningEarlierCommands += Operation.Kind == EOperationKind::BatchCreate && bRunsEarlierCommands ? 1 : 0;
		Result.Coverage.NumUnregistrations += Operation.Kind == EOperationKind::Unregister ? 1 : 0;
	}

	static FString Describe(const FNotification* Notification)
	{
		if (!Notification)
		{
			return TEXT("none");
		}
		FString Elements;
		for (const EElement Element : Notification->Elements)
		{
			Elements += FString::Printf(TEXT(" %d"), static_cast<int32>(Element));
		}
		return FString::Printf(TEXT("observer %d, operation %d, elements%s, %d entities"), Notification->Observer
			, static_cast<int32>(Notification->Operation), *Elements, Notification->Entities.Num());
	}

	/** @return the first index at which the two arrays, of one size, differ, INDEX_NONE if they are equal. */
	template<typename T>
	static int32 FindFirstDifference(const TArray<T>& A, const TArray<T>& B)
	{
		check(A.Num() == B.Num());
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			if (A[Index] != B[Index])
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	static FString DescribeIds(const TConstArrayView<int32> Ids)
	{
		return FString::JoinBy(Ids, TEXT(" "), [](const int32 Id) -> FString
			{
				return FString::FromInt(Id);
			});
	}

	void Compare(const FObserverNotificationsModel::FExpectation& Expectation)
	{
		// the model expects none: every notification is over entities that are alive, in an archetype
		if (NumInvalidCollections != 0)
		{
			Fail(FString::Printf(TEXT("%d of %d observer calls were given an entity collection that has no archetype or is out of date")
				, NumInvalidCollections, Notifications.Num()));
			return;
		}
		const int32 NumExpected = Expectation.Notifications.Num();
		for (int32 Index = 0; Index < FMath::Max(Notifications.Num(), NumExpected); ++Index)
		{
			const FNotification* Expected = Expectation.Notifications.IsValidIndex(Index) ? &Expectation.Notifications[Index] : nullptr;
			const FNotification* Actual = Notifications.IsValidIndex(Index) ? &Notifications[Index] : nullptr;
			if (!Expected || !Actual || !Actual->IsSameCall(*Expected))
			{
				Fail(FString::Printf(TEXT("notifications differ at %d: expected %d of them and here (%s), got %d of them and here (%s)"), Index
					, NumExpected, *Describe(Expected), Notifications.Num(), *Describe(Actual)));
				return;
			}
			// the same entities are in both, so the per entity arrays are of one size
			int32 EntityIndex = FindFirstDifference(Actual->ElementsWhenNotified, Expected->ElementsWhenNotified);
			if (EntityIndex != INDEX_NONE)
			{
				Fail(FString::Printf(TEXT("notification %d (%s) finds other elements when notified than expected: entity %s, expected %d, got %d")
					, Index, *Describe(Expected), *Expected->Entities[EntityIndex].DebugGetDescription()
					, Expected->ElementsWhenNotified[EntityIndex], Actual->ElementsWhenNotified[EntityIndex]));
				return;
			}
			EntityIndex = FindFirstDifference(Actual->FloatValuesWhenNotified, Expected->FloatValuesWhenNotified);
			if (EntityIndex != INDEX_NONE)
			{
				Fail(FString::Printf(TEXT("notification %d (%s) finds another Float value when notified than expected: entity %s, wanted %d, got %d")
					, Index, *Describe(Expected), *Expected->Entities[EntityIndex].DebugGetDescription()
					, Expected->FloatValuesWhenNotified[EntityIndex], Actual->FloatValuesWhenNotified[EntityIndex]));
				return;
			}
		}
		if (CommandsRun != Expectation.CommandsRun)
		{
			Fail(FString::Printf(TEXT("expected the observer commands (%s) to run before the operation returns, got (%s)")
				, *DescribeIds(Expectation.CommandsRun), *DescribeIds(CommandsRun)));
			return;
		}
		if (EntityManager->Defer().HasPendingCommands() != (Model.PendingCommands.Num() > 0))
		{
			Fail(FString::Printf(TEXT("expected Defer() to have pending commands: %d"), Model.PendingCommands.Num() > 0));
			return;
		}

		for (const TPair<FMassEntityHandle, FObserverNotificationsModel::FEntity>& Pair : Model.Entities)
		{
			if (!EntityManager->IsEntityActive(Pair.Key))
			{
				Fail(FString::Printf(TEXT("expected entity %s to be active"), *Pair.Key.DebugGetDescription()));
				return;
			}
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				const bool bExpected = (Pair.Value.Elements & (1 << ElementIndex)) != 0;
				if (EntityManager->DoesEntityHaveElement(Pair.Key, GetStruct(static_cast<EElement>(ElementIndex))) != bExpected)
				{
					Fail(FString::Printf(TEXT("expected entity %s to have element %d: %d"), *Pair.Key.DebugGetDescription(), ElementIndex
						, bExpected));
					return;
				}
			}
			const FTestFragment_Float* FloatFragment = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(Pair.Key);
			if (FloatFragment && FloatFragment->Value != static_cast<float>(Pair.Value.FloatValue))
			{
				Fail(FString::Printf(TEXT("expected entity %s to have Float value %d, got %f"), *Pair.Key.DebugGetDescription()
					, Pair.Value.FloatValue, FloatFragment->Value));
				return;
			}
		}
		if (CurrentOperation)
		{
			for (const FEntityGroup& Group : CurrentOperation->Groups)
			{
				for (const FMassEntityHandle Handle : Group)
				{
					if (!Model.Entities.Contains(Handle) && EntityManager->IsEntityValid(Handle))
					{
						Fail(FString::Printf(TEXT("expected entity %s to be destroyed"), *Handle.DebugGetDescription()));
						return;
					}
				}
			}
		}
	}

	const TSharedRef<FMassEntityManager> EntityManager;
	/** Indexed by composition, valid for the compositions that have the Int fragment. */
	FMassArchetypeHandle Archetypes[AllElementsMask + 1];
	UMassProcessor* Observers[NumObservers] = {};
	FObserverNotificationsModel Model;
	/**
	 * The entities of the model in creation order.
	 * The driver picks from this and not by handle index,
	 * so that the sequence of a seed does not depend on which indices the entity manager hands out.
	 */
	TArray<FMassEntityHandle> LiveHandles;
	FRandomStream RandomStream;
	/** What the observers saw during the current operation. */
	TArray<FNotification> Notifications;
	/** The ids of the observer commands that ran during the current operation. */
	TArray<int32> CommandsRun;
	FObserverNotificationsRunResult Result;
	const FOperation* CurrentOperation = nullptr;
	const int32 Seed = 0;
	int32 StepIndex = 0;
	int32 LastValue = 0;
	int32 NextCommandId = 0;
	/** The observer calls of the current operation whose entity collection could not be read. */
	int32 NumInvalidCollections = 0;
	/** The directed steps have started. */
	bool bUnregisteringAll = false;
	bool bDirectedBatchCallMade = false;
	bool bElementOrderKnown = false;
	bool bCleaningUp = false;
	bool bRunStarted = false;
	bool bCleanupDone = false;
};

/**
 * Creates an observer of the suite's test processor type, as FObserverFactory describes it.
 * @param TProcessor a UMassProcessor that the suite's NewTestProcessor creates and that has an ExecutionFunction member
 */
template<typename TProcessor>
UMassProcessor* MakeObserver(const TSharedPtr<FMassEntityManager>& EntityManager, FObserverFunction&& Function, const int16 Priority)
{
	TProcessor* Processor = NewTestProcessor<TProcessor>(EntityManager);
	Processor->SetExecutionPriority(Priority);
	Processor->ExecutionFunction = [Function = MoveTemp(Function)](FMassEntityManager&, FMassExecutionContext& Context)
	{
		Function(Context);
	};
	return Processor;
}

/**
 * Runs one seeded operation sequence with observers of the suite's test processor type.
 * @param TProcessor a UMassProcessor that the suite's NewTestProcessor creates and that has an ExecutionFunction member
 * @return the first mismatch and, for the Reference variant only, what the sequence reached
 */
template<typename TProcessor>
FObserverNotificationsRunResult RunDriver(const TSharedPtr<FMassEntityManager>& EntityManager, const int32 Seed
	, const EObserverNotificationsModelVariant Variant)
{
	auto MakeObserverOfSuite = [&EntityManager](FObserverFunction&& Function, const int16 Priority) -> UMassProcessor*
	{
		return MakeObserver<TProcessor>(EntityManager, MoveTemp(Function), Priority);
	};
	return FObserverNotificationsDriver(EntityManager.ToSharedRef(), MakeObserverOfSuite, Seed, Variant).Run();
}

inline TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::ObserverNotificationsModel
