// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite: include it after the suite's header of test types.

#pragma once

#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "Mass/ObserverNotificationTypes.h"
#include "MassObserverNotificationsModel.inl"
#include "Misc/ScopedCVar.h"
#include "Templates/UnrealTemplate.h"

//-----------------------------------------------------------------------------
// Model-based test of observer notifications raised by synchronous entity manager calls while an observer lock or a creation context
// is held, and when it is released.
// FObserverLockModel states, per call and per release, which observer is notified of which operation, in what order, over which entities,
// what those entities hold at that moment, and which of the commands the observers pushed have run.
// FObserverLockDriver applies a seeded random sequence of lock and creation context references taken and dropped, entity creation
// and destruction, composition changes and observer registration changes to a real entity manager and to the model,
// and reports the first step at which the two disagree.
// With no lock held a call does what FObserverNotificationsModel says, whose state this model works on;
// the driver is FObserverNotificationsDriver with the lock steps added, bands of its own for the operation roll,
// and picks that favour the entities the lock created or owes an add for.
//
// The rules the model states, for calls made on the game thread, outside of processing, with mass.observers.DeliverRemovalsUnderLock on
// and mass.observers.CoalesceBufferedNotifications off, which the driver sets for the length of a run and restores after it.
// Contract, stated by the observer manager's comments or pinned by MassObserverLockDeliveryTest:
// - an add of an element that has an AddElement observer is buffered while the lock is held and notifies nobody until it is sent
// - a removal or a destruction that has an observer, of an entity that existed before the lock, first sends every add buffered so far,
//   and is then notified before the change; an add sent this way is not sent again at the release
// - an entity created under the lock is announced once, at the release, to the CreateEntity observers of the elements it then has,
//   with the values it then has; one that is created and destroyed under the lock is never announced;
//   removing from or destroying such an entity notifies nobody and sends no buffered add
// - an add on an entity created under the lock is sent only to the AddElement observers that are not CreateEntity observers of the element
// - an observer sees the entities as they are when it runs, not as they were when the call was made
// - any number of references to the lock, and a creation context taken while it is held, are one lock:
//   dropping one of them that is not the last sends nothing and flushes no command
//
// Pinned as current behaviour, not as contract:
// - an add of an element that has no AddElement observer at the time of the call is never notified, also not to an observer registered later;
//   an observer registered or unregistered after a buffered add was made does or does not hear it according to the registrations when it is sent
// - a removal or a destruction that has no observer at the time of the call sends no buffered add
// - a removal sends the buffered adds of every entity, in the order the calls were made, not only those of the entity it removes from
// - the release sends what is left in the order of the lock's buffer, creations and adds alike: an add is where its call was made,
//   a creation where its first creating call was made, or where the creation context it was made under was taken
// - the release flushes the entity manager's deferred commands if one of the entries left reached the observers' pipelines,
//   whether or not an observer then ran; the commands pushed by the observers of removals and of adds sent ahead of a removal stay pending,
//   also through a release that has nothing left to send
// - a batch destroy under the lock flushes the deferred commands as it does with no lock held
// - everything ObserverNotificationsModel pins
//
// Not covered, and avoided by the driver from the model's state because the entity manager's behaviour there is an open defect or undecided:
// - a buffered add whose entity is destroyed, or has lost the element, when the add is sent:
//   no call destroys an entity or removes an element that a buffered add is still owed for, unless that call sends the add first
// - a buffered add of a batch call whose entities are of several compositions when it is sent:
//   an entity such an add is still owed for keeps its composition, unless the call that changes it sends the add first
// - an add of two observed elements on an entity created under the lock
// - a creation notification over entities of several compositions, and creations of separate calls joined into one notification:
//   the entities of a batch create keep their composition until the release, and a creating call never joins an entry
//   an earlier call has put entities in, which is the one a CreateEntity call opened until a batch create or a creation context
//   came between, and the one of a creation context the driver holds
// - destroying entities while a creation context is alive
// Not covered at all: an entity manager torn down with a lock alive, locks released while parked, which sends without flushing,
// observers that take locks or change composition,
// observers of equal priority, mass.observers.DeliverRemovalsUnderLock off, mass.observers.CoalesceBufferedNotifications on,
// mass.commands.LockObserversDuringFlushing on, which is not its default and which the driver leaves as it finds it,
// notifications raised by flushed commands, calls made off the game thread or while processing,
// and everything ObserverNotificationsModel leaves out other than locks.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ObserverLockModel
{

namespace Base = UE::Mass::ModelTests::ObserverNotificationsModel;

using Base::AllElementsMask;
using Base::EElement;
using Base::EObserverNotificationsModelVariant;
using Base::EOperationKind;
using Base::FElementMask;
using Base::FEntityGroup;
using Base::FloatMask;
using Base::FNotification;
using Base::FObserverFactory;
using Base::FObserverFunction;
using Base::FObserverMask;
using Base::FObserverNotificationsDriver;
using Base::FObserverNotificationsModel;
using Base::FOperationRollBands;
using Base::FOperation;
using Base::GetSeedsToRun;
using Base::MaxBatchSize;
using Base::MaxLiveEntities;
using Base::NumElements;
/** Shared with ObserverNotificationsModel: set there, it makes the tests of both models run that seed alone. */
using Base::SingleSeedToRun;
using Base::TagAMask;
using Base::TagBMask;

constexpr int32 NumStepsPerSeed = 1500;
/** A step is rolled this many times at most: if every roll reaches what the driver avoids, the step flushes the deferred commands instead. */
constexpr int32 MaxAttemptsPerStep = 8;

/**
 * A step rolls a number in [0, 100) and does what the band that holds it says.
 * Each constant is the end of its band, which starts where the one before it ends; the rest of the range is an operation.
 * With nothing held the bands are TakeLock and TakeCreationContext.
 * With something held they are TakeLock, the creation context taken or dropped, and a reference dropped.
 * A roll that would drop the last reference of a lock that owes buffered adds and has no creation entry makes a removal that sends them,
 * if it can:
 * a release with nothing left to send is too rare in the rolled steps for every seed to make one.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 FreeRollEndTakeLock = 12;
constexpr int32 FreeRollEndTakeCreationContext = 15;
constexpr int32 HeldRollEndTakeLock = 4;
constexpr int32 HeldRollEndToggleCreationContext = 7;
constexpr int32 HeldRollEndDropReference = 19;

/**
 * The bands of the roll FObserverNotificationsDriver::RollOperation makes for an operation.
 * They are not those of ObserverNotificationsModel: the coverage every seed has to reach depends on these shares too.
 */
constexpr FOperationRollBands OperationRollBands = { .EndCreate = 10, .EndBatchCreate = 14, .EndDestroy = 20, .EndBatchDestroy = 24
	, .EndAddElement = 41, .EndAddFloatInstance = 50, .EndRemoveElement = 63, .EndSwapTags = 70, .EndBatchChangeTags = 79
	, .EndRegister = 89, .EndUnregister = 96 };

enum class EStepKind : uint8
{
	/** A call of the entity manager or of its observer manager. */
	Operation,
	/** Takes one more reference to the observer lock, which makes the lock if there is none. */
	TakeLock,
	/** Takes the creation context, which makes the lock if there is none. */
	TakeCreationContext,
	DropCreationContext,
	/** Drops one of the references TakeLock took. */
	DropLock,
	MAX
};

struct FStep
{
	EStepKind Kind = EStepKind::MAX;
	/** EStepKind::Operation: the call. */
	FOperation Operation;
};

enum class EObserverLockModelVariant : uint8
{
	Reference,
	/** Known-bad: an add under the lock is notified at once. */
	AddNotifiedAtOnce,
	/** Known-bad: an add that had no observer when it was made is buffered, and reaches an observer registered before it is sent. */
	UnobservedAddReachesLaterObserver,
	/** Known-bad: an observed removal does not send the buffered adds first, they wait for the release. */
	ObservedRemovalDoesNotSendAdds,
	/** Known-bad: the release sends again the adds a removal sent. */
	SentAddsSentAgainAtRelease,
	/** Known-bad: a removal under the lock is notified after the change. */
	RemovalNotifiedAfterTheChange,
	/** Known-bad: a removal that has no observer sends the buffered adds. */
	UnobservedRemovalSendsAdds,
	/** Known-bad: an entity created under the lock is announced by the creating call. */
	CreationAnnouncedAtOnce,
	/** Known-bad: removing from and destroying an entity created under the lock is notified like any other. */
	RemovalsOfCreatedEntitiesNotified,
	/** Known-bad: an entity created under the lock is announced with the values it was created with. */
	CreationAnnouncedWithValuesAtCreation,
	/** Known-bad: an add on an entity created under the lock is also sent to the CreateEntity observers of the element. */
	AddOnCreatedEntityReachesCreateObservers,
	/** Known-bad: the release sends the adds left before the creations. */
	ReleaseSendsAddsFirst,
	/** Known-bad: the observers of a buffered add see the elements the entity had when the add was made. */
	BufferedAddSeesElementsAtCall,
	/** Known-bad: the release never flushes the deferred commands. */
	ReleaseNeverFlushes,
	/** Known-bad: the release flushes the deferred commands whether or not anything was left to send. */
	ReleaseAlwaysFlushes,
	/** Known-bad: dropping a reference sends what is buffered although other references remain. */
	AnyReferenceDropSends,
	/** Known-bad: a batch destroy under the lock does not flush the deferred commands. */
	BatchDestroyUnderLockDoesNotFlush,
	/** Known-bad: a buffered add is sent to the AddElement observers its elements had when it was made. */
	BufferedAddSentToObserversAtCall,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(EObserverLockModelVariant::MAX);

struct FKnownBadVariant
{
	EObserverLockModelVariant Variant;
	const TCHAR* Description;
	/** Part of the mismatch only the comparison that has to report the variant produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EObserverLockModelVariant::AddNotifiedAtOnce, TEXT("notifying an add under the lock at once"), TEXT("notifications differ") },
	{ EObserverLockModelVariant::UnobservedAddReachesLaterObserver, TEXT("sending an unobserved add to an observer registered later")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::ObservedRemovalDoesNotSendAdds, TEXT("whose observed removal does not send the buffered adds first")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::SentAddsSentAgainAtRelease, TEXT("whose release sends again the adds a removal sent")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::RemovalNotifiedAfterTheChange, TEXT("notifying a removal under the lock after the change")
		, TEXT("elements when notified") },
	{ EObserverLockModelVariant::UnobservedRemovalSendsAdds, TEXT("whose unobserved removal sends the buffered adds")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::CreationAnnouncedAtOnce, TEXT("announcing an entity created under the lock at once")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::RemovalsOfCreatedEntitiesNotified, TEXT("notifying removals of entities created under the lock")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::CreationAnnouncedWithValuesAtCreation, TEXT("announcing a created entity with the values it was created with")
		, TEXT("Float value when notified") },
	{ EObserverLockModelVariant::AddOnCreatedEntityReachesCreateObservers, TEXT("sending the add on a created entity to CreateEntity observers")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::ReleaseSendsAddsFirst, TEXT("whose release sends the adds before the creations"), TEXT("notifications differ") },
	{ EObserverLockModelVariant::BufferedAddSeesElementsAtCall, TEXT("whose buffered add shows the elements the entity had when it was made")
		, TEXT("elements when notified") },
	{ EObserverLockModelVariant::ReleaseNeverFlushes, TEXT("whose release never flushes the deferred commands"), TEXT("observer commands") },
	{ EObserverLockModelVariant::ReleaseAlwaysFlushes, TEXT("whose release flushes the deferred commands with nothing left to send")
		, TEXT("observer commands") },
	{ EObserverLockModelVariant::AnyReferenceDropSends, TEXT("sending what is buffered when a reference goes and others remain")
		, TEXT("notifications differ") },
	{ EObserverLockModelVariant::BatchDestroyUnderLockDoesNotFlush, TEXT("whose batch destroy under the lock does not flush the deferred commands")
		, TEXT("observer commands") },
	{ EObserverLockModelVariant::BufferedAddSentToObserversAtCall, TEXT("sending a buffered add to the observers registered when it was made")
		, TEXT("notifications differ") },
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

/** What is held, what the lock has buffered, and what each step makes of it and of the state of an FObserverNotificationsModel. */
struct FObserverLockModel
{
	using FExpectation = FObserverNotificationsModel::FExpectation;

	/** A notification the lock owes, or a record of an add it owes nobody. */
	struct FBufferedEntry
	{
		/** AddElement or CreateEntity. */
		EMassObservedOperation Operation = EMassObservedOperation::MAX;
		/** Sorted by handle index. */
		FEntityGroup Entities;
		/** AddElement: the added elements that had an AddElement observer when the call was made. */
		FElementMask Observed = 0;
		/** AddElement: the added elements that had none, which only a known-bad variant sends. */
		FElementMask Unobserved = 0;
		/** AddElement, per entity of Entities: the elements it had when the call returned. */
		TArray<FElementMask> ElementsAtCall;
		/** AddElement, per EElement: the AddElement observers the element had when the call was made. */
		FObserverMask ObserversAtCall[NumElements] = {};
		/** AddElement: made by BatchChangeTags. */
		bool bFromBatchCall = false;
		bool bSent = false;

		/** Whether the entity manager has an entry for it. */
		bool IsBuffered() const
		{
			return Operation == EMassObservedOperation::CreateEntity || Observed != 0;
		}
	};

	/** What the last Apply() reached, for the coverage of a seed. */
	struct FEvents
	{
		int32 NumCommandsPendingBefore = 0;
		int32 NumCreatedEntitiesDestroyed = 0;
		/** A removal sent a buffered add that notified an observer. */
		bool bRemovalSentAdds = false;
		bool bReleased = false;
		/** The release found adds buffered, all of them sent, and no creation. */
		bool bReleasedWithNothingLeft = false;
		bool bFlushedAtRelease = false;
		bool bCreationAnnounced = false;
		/** An add on an entity created under the lock was kept from a CreateEntity observer of the element. */
		bool bAddOnCreatedEntityWithheld = false;
		/** An add on an entity created under the lock notified an observer. */
		bool bAddOnCreatedEntityNotified = false;
		/** A batch create started an entry of its own although a CreateEntity call had one open. */
		bool bBatchCreateFollowedCreate = false;
		/** A batch destroy flushed the deferred commands while the lock was held. */
		bool bBatchDestroyFlushedUnderLock = false;
		/** An add came to be sent that had been buffered for an observer unregistered since. */
		bool bSentAddMissedUnregisteredObserver = false;
	};

	/** In the order the calls were made; emptied by the release. */
	TArray<FBufferedEntry> Buffer;
	/** Destroyed ones included. */
	TSet<FMassEntityHandle> CreatedUnderLock;
	/** The entities of CreatedUnderLock a batch create made. */
	TSet<FMassEntityHandle> BatchCreatedUnderLock;
	int32 NumLockReferences = 0;
	/** The creation entry the next creating call joins, INDEX_NONE if it starts one. */
	int32 OpenCreationEntry = INDEX_NONE;
	/** A creating call has joined OpenCreationEntry. */
	bool bOpenCreationEntryTaken = false;
	bool bCreationContextHeld = false;
	/**
	 * Set by a step that does what the driver has to avoid, see "Not covered" at the top of the file.
	 * What the model says of such a step means nothing.
	 */
	bool bReachedOpenDefect = false;
	EObserverLockModelVariant Variant = EObserverLockModelVariant::Reference;
	FEvents Events;

	bool IsLocked() const
	{
		return NumLockReferences > 0 || bCreationContextHeld;
	}

	/** Whether the lock has a buffered add for the entity that has not been sent. */
	bool OwesAddFor(const FMassEntityHandle Handle) const
	{
		return Buffer.ContainsByPredicate([Handle](const FBufferedEntry& Entry)
			{
				return Entry.Operation == EMassObservedOperation::AddElement && Entry.IsBuffered() && !Entry.bSent && Entry.Entities.Contains(Handle);
			});
	}

	/** Whether the lock has buffered adds that have not been sent, and no creation. */
	bool OwesOnlyAdds() const
	{
		bool bOwesAdd = false;
		for (const FBufferedEntry& Entry : Buffer)
		{
			if (Entry.Operation == EMassObservedOperation::CreateEntity)
			{
				return false;
			}
			bOwesAdd |= Entry.IsBuffered() && !Entry.bSent;
		}
		return bOwesAdd;
	}

	/**
	 * Applies the step to this and to InState.
	 * The entities of a creation are named by the operation; with none named the step is only probed for bReachedOpenDefect.
	 * @param InState the entities, the registrations and the pending observer commands;
	 *	it applies the operations made with nothing held, and every Register, Unregister and FlushCommands
	 */
	FExpectation Apply(const FStep& Step, FObserverNotificationsModel& InState)
	{
		TGuardValue<FObserverNotificationsModel*> StateGuard(State, &InState);
		Events = FEvents();
		Events.NumCommandsPendingBefore = State->PendingCommands.Num();

		FExpectation Expectation;
		bool bFlushes = false;
		switch (Step.Kind)
		{
		case EStepKind::TakeLock:
			++NumLockReferences;
			break;
		case EStepKind::TakeCreationContext:
			// the context starts a creation entry of its own, and the one a CreateEntity call may have open takes no more entities
			bCreationContextHeld = true;
			OpenCreationEntry = Buffer.Num();
			bOpenCreationEntryTaken = false;
			Buffer.AddDefaulted_GetRef().Operation = EMassObservedOperation::CreateEntity;
			break;
		case EStepKind::DropCreationContext:
			bCreationContextHeld = false;
			OpenCreationEntry = INDEX_NONE;
			bOpenCreationEntryTaken = false;
			bFlushes = DropReference(Expectation);
			break;
		case EStepKind::DropLock:
			--NumLockReferences;
			bFlushes = DropReference(Expectation);
			break;
		case EStepKind::Operation:
		{
			const EOperationKind Kind = Step.Operation.Kind;
			const bool bChangesEntities = Kind != EOperationKind::Register && Kind != EOperationKind::Unregister
				&& Kind != EOperationKind::FlushCommands;
			if (!IsLocked() || !bChangesEntities)
			{
				return State->Apply(Step.Operation);
			}
			bFlushes = ApplyUnderLock(Step.Operation, Expectation);
			break;
		}
		default:
			checkNoEntry();
			break;
		}

		for (int32 NotificationIndex = 0; NotificationIndex < Expectation.Notifications.Num(); ++NotificationIndex)
		{
			State->PendingCommands.Add(State->NextCommandId++);
		}
		if (bFlushes)
		{
			Expectation.CommandsRun = MoveTemp(State->PendingCommands);
			State->PendingCommands.Reset();
		}
		return Expectation;
	}

private:
	/** The state the step being applied works on, set for the duration of Apply(). */
	FObserverNotificationsModel* State = nullptr;

	struct FNotifyOptions
	{
		/** The entry whose ElementsAtCall the notification shows in place of the entities' elements. */
		const FBufferedEntry* ElementsAtCallOf = nullptr;
		/** Leaves out the observers that are CreateEntity observers of the element they would run for. */
		bool bWithholdFromCreateObservers = false;
		/** Shows a Float value of 0 in place of the entities' values. */
		bool bShowValuesAtCreation = false;
		/** The entry whose ObserversAtCall are notified in place of the observers registered for the operation. */
		const FBufferedEntry* ObserversAtCallOf = nullptr;
	};

	bool IsObserved(const FElementMask Elements, const EMassObservedOperation Operation) const
	{
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if ((Elements & (1 << ElementIndex)) && State->Registered[ElementIndex][static_cast<int32>(Operation)] != 0)
			{
				return true;
			}
		}
		return false;
	}

	/** @return the elements of Elements that have an observer of the operation */
	FElementMask GetObserved(const FElementMask Elements, const EMassObservedOperation Operation) const
	{
		FElementMask Observed = 0;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			if (IsObserved(Elements & (1 << ElementIndex), Operation))
			{
				Observed |= static_cast<FElementMask>(1 << ElementIndex);
			}
		}
		return Observed;
	}

	/**
	 * One notification of the observer manager, as FObserverNotificationsModel::Notify states it.
	 * Entities of Group the state no longer has are left out: a creation entry keeps the ones destroyed under the lock.
	 */
	void Notify(const EMassObservedOperation Operation, const FElementMask Changed, const TConstArrayView<FMassEntityHandle> Group
		, FExpectation& Expectation, const FNotifyOptions& Options)
	{
		FEntityGroup Alive;
		for (const FMassEntityHandle Handle : Group)
		{
			if (State->Entities.Contains(Handle))
			{
				Alive.Add(Handle);
			}
		}
		if (Alive.IsEmpty())
		{
			return;
		}

		const int32 OperationIndex = static_cast<int32>(Operation);
		FObserverMask Withheld[NumElements] = {};
		if (Options.bWithholdFromCreateObservers)
		{
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				Withheld[ElementIndex] = State->Registered[ElementIndex][static_cast<int32>(EMassObservedOperation::CreateEntity)];
				const bool bChanged = (Changed & (1 << ElementIndex)) != 0;
				const FObserverMask Observers = State->Registered[ElementIndex][OperationIndex];
				Events.bAddOnCreatedEntityWithheld |= bChanged && (Observers & Withheld[ElementIndex]) != 0;
			}
		}
		const int32 FirstNotification = Expectation.Notifications.Num();
		FObserverNotificationsModel StateOfObserversAtCall;
		const FObserverNotificationsModel* NotifyingState = State;
		if (const FBufferedEntry* Entry = Options.ObserversAtCallOf)
		{
			StateOfObserversAtCall = *State;
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				StateOfObserversAtCall.Registered[ElementIndex][OperationIndex] = Entry->ObserversAtCall[ElementIndex];
			}
			NotifyingState = &StateOfObserversAtCall;
		}
		NotifyingState->Notify(Operation, Changed, Alive, Expectation, Options.bWithholdFromCreateObservers ? Withheld : nullptr);
		Events.bAddOnCreatedEntityNotified |= Options.bWithholdFromCreateObservers && Expectation.Notifications.Num() > FirstNotification;

		for (int32 Index = FirstNotification; Index < Expectation.Notifications.Num(); ++Index)
		{
			FNotification& Notification = Expectation.Notifications[Index];
			for (int32 EntityIndex = 0; EntityIndex < Notification.Entities.Num(); ++EntityIndex)
			{
				if (const FBufferedEntry* Entry = Options.ElementsAtCallOf)
				{
					const int32 IndexInEntry = Entry->Entities.IndexOfByKey(Notification.Entities[EntityIndex]);
					Notification.ElementsWhenNotified[EntityIndex] = Entry->ElementsAtCall[IndexInEntry];
				}
				if (Options.bShowValuesAtCreation)
				{
					Notification.FloatValuesWhenNotified[EntityIndex] = 0;
				}
			}
		}
	}

	/**
	 * Sends one buffered add.
	 * @return whether it reached the observers' pipelines, which it does with an AddElement observer left for one of its elements
	 */
	bool SendAdd(const FBufferedEntry& Entry, FExpectation& Expectation)
	{
		const bool bSendsUnobserved = Variant == EObserverLockModelVariant::UnobservedAddReachesLaterObserver;
		const bool bToObserversAtCall = Variant == EObserverLockModelVariant::BufferedAddSentToObserversAtCall;
		const FElementMask Buffered = Entry.Observed | (bSendsUnobserved ? Entry.Unobserved : 0);
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const FObserverMask Observers = State->Registered[ElementIndex][static_cast<int32>(EMassObservedOperation::AddElement)];
			Events.bSentAddMissedUnregisteredObserver |= (Entry.ObserversAtCall[ElementIndex] & ~Observers) != 0;
		}
		const FElementMask Elements = bToObserversAtCall ? Buffered : GetObserved(Buffered, EMassObservedOperation::AddElement);
		if (Elements == 0)
		{
			return false;
		}

		FEntityGroup Created;
		FEntityGroup Others;
		for (const FMassEntityHandle Handle : Entry.Entities)
		{
			(CreatedUnderLock.Contains(Handle) ? Created : Others).Add(Handle);
		}
		FNotifyOptions Options;
		Options.ObserversAtCallOf = bToObserversAtCall ? &Entry : nullptr;
		Options.ElementsAtCallOf = Variant == EObserverLockModelVariant::BufferedAddSeesElementsAtCall ? &Entry : nullptr;
		Notify(EMassObservedOperation::AddElement, Elements, Others, Expectation, Options);
		Options.bWithholdFromCreateObservers = Variant != EObserverLockModelVariant::AddOnCreatedEntityReachesCreateObservers;
		Notify(EMassObservedOperation::AddElement, Elements, Created, Expectation, Options);
		return true;
	}

	/**
	 * Announces the entities of one creation entry that are left.
	 * @return whether it reached the observers' pipelines, which it does with a CreateEntity observer of an element one of the entities has
	 */
	bool AnnounceCreation(const FBufferedEntry& Entry, FExpectation& Expectation)
	{
		FElementMask Elements = 0;
		for (const FMassEntityHandle Handle : Entry.Entities)
		{
			if (const FObserverNotificationsModel::FEntity* Entity = State->Entities.Find(Handle))
			{
				Elements |= Entity->Elements;
			}
		}
		if (!IsObserved(Elements, EMassObservedOperation::CreateEntity))
		{
			return false;
		}
		FNotifyOptions Options;
		Options.bShowValuesAtCreation = Variant == EObserverLockModelVariant::CreationAnnouncedWithValuesAtCreation;
		Notify(EMassObservedOperation::CreateEntity, Elements, Entry.Entities, Expectation, Options);
		Events.bCreationAnnounced = true;
		return true;
	}

	/** Sends the buffered adds that have not been sent, ahead of a removal. */
	void SendAddsAheadOfRemoval(FExpectation& Expectation)
	{
		const int32 NumNotificationsBefore = Expectation.Notifications.Num();
		for (FBufferedEntry& Entry : Buffer)
		{
			if (Entry.Operation == EMassObservedOperation::AddElement && !Entry.bSent)
			{
				Entry.bSent = true;
				SendAdd(Entry, Expectation);
			}
		}
		Events.bRemovalSentAdds |= Expectation.Notifications.Num() > NumNotificationsBefore;
	}

	/**
	 * Sends what the lock still owes.
	 * @return whether any of it reached the observers' pipelines
	 */
	bool SendWhatIsLeft(FExpectation& Expectation)
	{
		const bool bAddsFirst = Variant == EObserverLockModelVariant::ReleaseSendsAddsFirst;
		bool bReachedObservers = false;
		for (int32 Pass = 0; Pass < (bAddsFirst ? 2 : 1); ++Pass)
		{
			for (FBufferedEntry& Entry : Buffer)
			{
				const bool bCreation = Entry.Operation == EMassObservedOperation::CreateEntity;
				const bool bOwed = !Entry.bSent || (!bCreation && Variant == EObserverLockModelVariant::SentAddsSentAgainAtRelease);
				if (!bOwed || (bAddsFirst && bCreation != (Pass == 1)))
				{
					continue;
				}
				// an add the known-bad variant sends again has no say in the flush, so that the variant differs in its notifications alone
				const bool bSentAgain = Entry.bSent;
				Entry.bSent = true;
				const bool bReached = bCreation ? AnnounceCreation(Entry, Expectation) : SendAdd(Entry, Expectation);
				bReachedObservers |= bReached && !bSentAgain;
			}
		}
		return bReachedObservers;
	}

	/**
	 * A lock reference or the creation context has gone.
	 * @return whether the deferred commands are flushed
	 */
	bool DropReference(FExpectation& Expectation)
	{
		if (IsLocked())
		{
			if (Variant == EObserverLockModelVariant::AnyReferenceDropSends)
			{
				SendWhatIsLeft(Expectation);
			}
			return false;
		}

		bool bHadAdds = false;
		bool bAnythingLeft = false;
		for (const FBufferedEntry& Entry : Buffer)
		{
			bHadAdds |= Entry.Operation == EMassObservedOperation::AddElement && Entry.IsBuffered();
			bAnythingLeft |= Entry.IsBuffered() && !Entry.bSent;
		}
		Events.bReleased = true;
		Events.bReleasedWithNothingLeft = bHadAdds && !bAnythingLeft;

		const bool bReachedObservers = SendWhatIsLeft(Expectation);
		Buffer.Reset();
		CreatedUnderLock.Reset();
		BatchCreatedUnderLock.Reset();
		OpenCreationEntry = INDEX_NONE;
		bOpenCreationEntryTaken = false;

		Events.bFlushedAtRelease = Variant == EObserverLockModelVariant::ReleaseAlwaysFlushes
			|| (bReachedObservers && Variant != EObserverLockModelVariant::ReleaseNeverFlushes);
		return Events.bFlushedAtRelease;
	}

	/**
	 * A removal or a destruction of the entities of one composition, before the change.
	 * @return whether it reached the observers' pipelines
	 */
	bool NotifyRemoval(const EMassObservedOperation Operation, const FElementMask Changed, const FEntityGroup& Group, FExpectation& Expectation)
	{
		FEntityGroup Owed;
		for (const FMassEntityHandle Handle : Group)
		{
			if (!CreatedUnderLock.Contains(Handle) || Variant == EObserverLockModelVariant::RemovalsOfCreatedEntitiesNotified)
			{
				Owed.Add(Handle);
			}
		}
		if (Owed.IsEmpty())
		{
			return false;
		}
		if (!IsObserved(Changed, Operation))
		{
			if (Variant == EObserverLockModelVariant::UnobservedRemovalSendsAdds)
			{
				SendAddsAheadOfRemoval(Expectation);
			}
			return false;
		}
		if (Variant != EObserverLockModelVariant::ObservedRemovalDoesNotSendAdds)
		{
			SendAddsAheadOfRemoval(Expectation);
		}
		Notify(Operation, Changed, Owed, Expectation, FNotifyOptions());
		return true;
	}

	/**
	 * Sets bReachedOpenDefect if the entities are about to lose elements, or to be destroyed, in a way the driver has to avoid.
	 * @param Lost the elements the entities lose, all of them for a destruction
	 * @param bChangesComposition false for a destruction
	 */
	void FlagOpenDefects(const FEntityGroup& Group, const FElementMask Lost, const bool bChangesComposition)
	{
		for (const FMassEntityHandle Handle : Group)
		{
			bReachedOpenDefect |= bChangesComposition && BatchCreatedUnderLock.Contains(Handle);
			for (const FBufferedEntry& Entry : Buffer)
			{
				const bool bOwed = Entry.Operation == EMassObservedOperation::AddElement && Entry.IsBuffered() && !Entry.bSent;
				bReachedOpenDefect |= bOwed && ((Lost & Entry.Observed) != 0 || Entry.bFromBatchCall) && Entry.Entities.Contains(Handle);
			}
		}
	}

	/** Removes Operation.Removed from and adds Operation.Added to the entities of one composition, as one change made under the lock. */
	void ChangeGroup(const FOperation& Operation, const FEntityGroup& Group, FExpectation& Expectation)
	{
		const FElementMask ElementsBefore = State->Entities.FindChecked(Group[0]).Elements;
		const FElementMask Removed = Operation.Removed & ElementsBefore;
		const FElementMask Added = Operation.Added & ~ElementsBefore;
		const bool bRemovalNotifiedFirst = Variant != EObserverLockModelVariant::RemovalNotifiedAfterTheChange;

		if (Removed != 0 && bRemovalNotifiedFirst)
		{
			NotifyRemoval(EMassObservedOperation::RemoveElement, Removed, Group, Expectation);
		}
		if ((Removed | Added) != 0)
		{
			FlagOpenDefects(Group, Removed, /*bChangesComposition=*/true);
		}
		for (const FMassEntityHandle Handle : Group)
		{
			FObserverNotificationsModel::FEntity& Entity = State->Entities.FindChecked(Handle);
			Entity.Elements = (Entity.Elements & ~Removed) | Added;
			if (Removed & FloatMask)
			{
				Entity.FloatValue = 0;
			}
			if (Operation.Kind == EOperationKind::AddFloatInstance)
			{
				Entity.FloatValue = Operation.FloatValue;
			}
		}
		if (Removed != 0 && !bRemovalNotifiedFirst)
		{
			NotifyRemoval(EMassObservedOperation::RemoveElement, Removed, Group, Expectation);
		}
		if (Added == 0)
		{
			return;
		}

		if (Variant == EObserverLockModelVariant::AddNotifiedAtOnce)
		{
			Notify(EMassObservedOperation::AddElement, Added, Group, Expectation, FNotifyOptions());
			return;
		}
		FBufferedEntry& Entry = Buffer.AddDefaulted_GetRef();
		Entry.Operation = EMassObservedOperation::AddElement;
		Entry.Entities = Group;
		Entry.Observed = GetObserved(Added, EMassObservedOperation::AddElement);
		Entry.Unobserved = Added & ~Entry.Observed;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			const bool bAdded = (Added & (1 << ElementIndex)) != 0;
			const FObserverMask Observers = State->Registered[ElementIndex][static_cast<int32>(EMassObservedOperation::AddElement)];
			Entry.ObserversAtCall[ElementIndex] = bAdded ? Observers : 0;
		}
		Entry.bFromBatchCall = Operation.Kind == EOperationKind::BatchChangeTags;
		for (const FMassEntityHandle Handle : Group)
		{
			Entry.ElementsAtCall.Add(State->Entities.FindChecked(Handle).Elements);
			bReachedOpenDefect |= FMath::CountBits(Entry.Observed) > 1 && CreatedUnderLock.Contains(Handle);
		}
	}

	/** @return whether the operation flushes the deferred commands before it returns */
	bool ApplyUnderLock(const FOperation& Operation, FExpectation& Expectation)
	{
		switch (Operation.Kind)
		{
		case EOperationKind::Create:
		case EOperationKind::BatchCreate:
		{
			const bool bBatch = Operation.Kind == EOperationKind::BatchCreate;
			for (const FMassEntityHandle Handle : Operation.Groups[0])
			{
				State->Entities.Add(Handle).Elements = Operation.Added;
				CreatedUnderLock.Add(Handle);
				if (bBatch)
				{
					BatchCreatedUnderLock.Add(Handle);
				}
			}

			// a batch create joins the entry of a live creation context only, and otherwise starts one of its own
			bReachedOpenDefect |= bOpenCreationEntryTaken && (bCreationContextHeld || !bBatch);
			Events.bBatchCreateFollowedCreate = bOpenCreationEntryTaken && !bCreationContextHeld && bBatch;
			int32 EntryIndex = OpenCreationEntry;
			if (!bCreationContextHeld)
			{
				// a batch create makes a creation context of its own, which leaves no entry open when it goes
				EntryIndex = Buffer.Num();
				Buffer.AddDefaulted_GetRef().Operation = EMassObservedOperation::CreateEntity;
				OpenCreationEntry = bBatch ? INDEX_NONE : EntryIndex;
			}
			bOpenCreationEntryTaken = OpenCreationEntry != INDEX_NONE;
			Buffer[EntryIndex].Entities.Append(Operation.Groups[0]);
			if (Variant == EObserverLockModelVariant::CreationAnnouncedAtOnce)
			{
				Buffer[EntryIndex].bSent = true;
				Notify(EMassObservedOperation::CreateEntity, Operation.Added, Operation.Groups[0], Expectation, FNotifyOptions());
			}
			return false;
		}
		case EOperationKind::Destroy:
		case EOperationKind::BatchDestroy:
		{
			bReachedOpenDefect |= bCreationContextHeld;
			bool bReachedObservers = false;
			for (const FEntityGroup& Group : Operation.Groups)
			{
				const FElementMask Elements = State->Entities.FindChecked(Group[0]).Elements;
				bReachedObservers |= NotifyRemoval(EMassObservedOperation::DestroyEntity, Elements, Group, Expectation);
				FlagOpenDefects(Group, AllElementsMask, /*bChangesComposition=*/false);
				for (const FMassEntityHandle Handle : Group)
				{
					Events.NumCreatedEntitiesDestroyed += CreatedUnderLock.Contains(Handle) ? 1 : 0;
					State->Entities.Remove(Handle);
				}
			}
			Events.bBatchDestroyFlushedUnderLock = Operation.Kind == EOperationKind::BatchDestroy && bReachedObservers
				&& Variant != EObserverLockModelVariant::BatchDestroyUnderLockDoesNotFlush;
			return Events.bBatchDestroyFlushedUnderLock;
		}
		case EOperationKind::AddElement:
		case EOperationKind::AddFloatInstance:
		case EOperationKind::RemoveElement:
		case EOperationKind::SwapTags:
			ChangeGroup(Operation, Operation.Groups[0], Expectation);
			return false;
		case EOperationKind::BatchChangeTags:
			for (const FEntityGroup& Group : Operation.Groups)
			{
				ChangeGroup(Operation, Group, Expectation);
			}
			return false;
		default:
			checkNoEntry();
			return false;
		}
	}
};

struct FObserverLockCoverage
{
	/** Per variant: the steps a model of that variant expects something else of, or is left with other entities by, than the reference model. */
	int32 NumStepsVariantGetsWrong[NumVariants] = {};
	/** Calls whose removal sent buffered adds to an observer first. */
	int32 NumRemovalsSendingAdds = 0;
	/** Releases of a lock that had buffered adds, all of them sent by removals, and no creation. */
	int32 NumReleasesWithNothingLeft = 0;
	/** Entities created and destroyed under one lock. */
	int32 NumCreatedEntitiesDestroyed = 0;
	int32 NumReleasesAnnouncingCreations = 0;
	/** Steps that sent an add on an entity created under the lock and kept it from a CreateEntity observer of the element. */
	int32 NumAddsOnCreatedEntitiesWithheld = 0;
	/** Steps that sent an add on an entity created under the lock to an observer. */
	int32 NumAddsOnCreatedEntitiesNotified = 0;
	/** Releases that flushed commands pushed by observers before the release. */
	int32 NumReleasesFlushingEarlierCommands = 0;
	/** Releases that left commands pushed by observers pending. */
	int32 NumReleasesLeavingCommandsPending = 0;
	/** Lock references and creation contexts dropped while another reference kept the lock. */
	int32 NumReferenceDropsKeepingTheLock = 0;
	int32 NumCreationContextsTakenUnderLock = 0;
	/** Rolled steps the driver did not make because they reach what it avoids. */
	int32 NumStepsAvoided = 0;
	/** Batch creates made under a lock with no creation context, after a CreateEntity call that no batch create has followed yet. */
	int32 NumBatchCreatesFollowingCreate = 0;
	/** Batch destroys under a lock that flushed commands pushed by observers. */
	int32 NumBatchDestroysFlushingUnderLock = 0;
	/** Steps in which an add came to be sent that had been buffered for an observer unregistered since. */
	int32 NumSentAddsMissingUnregisteredObserver = 0;
};

struct FObserverLockRunResult
{
	/** The first failure of any check Run() makes, before the first step and in the cleanup included; empty if none failed. */
	FString Mismatch;
	FObserverLockCoverage Coverage;
};

/** Something the step sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FObserverLockRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("makes a removal send buffered adds first")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumRemovalsSendingAdds > 0; } },
	{ TEXT("releases a lock whose buffered adds had all been sent")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumReleasesWithNothingLeft > 0; } },
	{ TEXT("destroys an entity under the lock it was created under")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumCreatedEntitiesDestroyed > 0; } },
	{ TEXT("announces entities created under a lock at its release")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumReleasesAnnouncingCreations > 0; } },
	{ TEXT("keeps an add on a created entity from a CreateEntity observer")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumAddsOnCreatedEntitiesWithheld > 0; } },
	{ TEXT("sends an add on a created entity to an observer")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumAddsOnCreatedEntitiesNotified > 0; } },
	{ TEXT("makes a release flush the observer commands of an earlier step")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumReleasesFlushingEarlierCommands > 0; } },
	{ TEXT("makes a release leave observer commands pending")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumReleasesLeavingCommandsPending > 0; } },
	{ TEXT("drops a reference while another keeps the lock")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumReferenceDropsKeepingTheLock > 0; } },
	{ TEXT("takes a creation context while the lock is held")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumCreationContextsTakenUnderLock > 0; } },
	{ TEXT("rolls a step it has to avoid")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumStepsAvoided > 0; } },
	{ TEXT("makes a batch create follow a CreateEntity call under one lock")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumBatchCreatesFollowingCreate > 0; } },
	{ TEXT("makes a batch destroy under a lock flush observer commands")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumBatchDestroysFlushingUnderLock > 0; } },
	{ TEXT("sends a buffered add after one of its observers was unregistered")
		, [](const FObserverLockRunResult& Result) { return Result.Coverage.NumSentAddsMissingUnregisteredObserver > 0; } },
};

/** A console variable and the value the model assumes it has. */
struct FAssumedConsoleVariable
{
	const TCHAR* Name;
	bool bValue;
};
/** mass.observers.DeliverRemovalsUnderLock is read when a lock is made, so the driver sets the variables before it takes its first lock. */
constexpr FAssumedConsoleVariable AssumedConsoleVariables[] = {
	{ TEXT("mass.observers.DeliverRemovalsUnderLock"), true },
	{ TEXT("mass.observers.CoalesceBufferedNotifications"), false },
};

/** FObserverNotificationsDriver applying one seeded sequence of lock steps and operations to an entity manager and to the models. */
struct FObserverLockDriver : FObserverNotificationsDriver
{
	FObserverLockDriver(const TSharedRef<FMassEntityManager>& InEntityManager, const FObserverFactory ObserverFactory, const int32 InSeed
		, const EObserverLockModelVariant InVariant)
		: FObserverNotificationsDriver(InEntityManager, ObserverFactory, InSeed, EObserverNotificationsModelVariant::Reference)
	{
		LockModel.Variant = InVariant;
		ReferenceState = GetModel();
	}

	FObserverLockRunResult Run()
	{
		CheckBeforeFirstStep();
		if (GetEntityManager().GetObserverManager().IsLocked())
		{
			Fail(TEXT("the observers are locked before the first step"));
		}
		for (const FAssumedConsoleVariable& Assumed : AssumedConsoleVariables)
		{
			// a value set from the console outranks the one the driver sets
			const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Assumed.Name, /*bTrackFrequentCalls=*/false);
			if (!Variable || Variable->GetBool() != Assumed.bValue)
			{
				Fail(FString::Printf(TEXT("the console variable %s could not be put in the state the model assumes"), Assumed.Name));
			}
		}

		for (int32 Index = 0; Index < NumStepsPerSeed && !HasFailed(); ++Index)
		{
			MakeStep(Index);
		}

		// the observers go first, so that the release has nobody to send to whatever state a mismatch left behind
		UnregisterObservers();
		CreationContext.Reset();
		LockReferences.Reset();
		if (GetEntityManager().GetObserverManager().IsLocked())
		{
			Fail(TEXT("the observers are locked after the cleanup dropped every reference"));
		}
		FlushCommandsAndDestroyEntities();
		for (const FMassEntityHandle Handle : GetLiveHandles())
		{
			if (GetEntityManager().IsEntityValid(Handle))
			{
				Fail(FString::Printf(TEXT("entity %s is left after the cleanup destroyed every entity"), *Handle.DebugGetDescription()));
			}
		}
		FString Mismatch = GetMismatch();
		if (StepKindOfMismatch != EStepKind::MAX)
		{
			// the operation kind is that of no operation for a step that takes or drops a reference
			Mismatch += FString::Printf(TEXT(" (step kind %d)"), static_cast<int32>(StepKindOfMismatch));
		}
		return { MoveTemp(Mismatch), Coverage };
	}

private:
	/**
	 * With a lock held, half of the time the pick is among the entities the lock created or owes a buffered add for, if there are any.
	 * @param bForCompositionChange leaves the entities of a batch create out of those, which keep their composition until the release
	 * @return a live entity
	 */
	FMassEntityHandle PickLive(const bool bForCompositionChange)
	{
		if (ReferenceLockModel.IsLocked() && GetRandomStream().RandRange(0, 1) == 1)
		{
			TArray<FMassEntityHandle, TInlineAllocator<MaxLiveEntities + MaxBatchSize>> OfTheLock;
			for (const FMassEntityHandle Handle : GetLiveHandles())
			{
				const bool bCreated = ReferenceLockModel.CreatedUnderLock.Contains(Handle)
					&& !(bForCompositionChange && ReferenceLockModel.BatchCreatedUnderLock.Contains(Handle));
				if (bCreated || ReferenceLockModel.OwesAddFor(Handle))
				{
					OfTheLock.Add(Handle);
				}
			}
			if (OfTheLock.Num() > 0)
			{
				return OfTheLock[GetRandomStream().RandRange(0, OfTheLock.Num() - 1)];
			}
		}
		return FObserverNotificationsDriver::PickLive();
	}

	/**
	 * Makes Operation remove an element that has a RemoveElement observer from an entity that existed before the lock,
	 * or destroy such an entity that has an element with a DestroyEntity observer, starting the search at a random one of the live entities.
	 * @return false if there is neither
	 */
	bool MakeObservedRemoval(FOperation& Operation)
	{
		constexpr FElementMask OptionalElements[] = { FloatMask, TagAMask, TagBMask };
		const int32 First = GetRandomStream().RandRange(0, GetLiveHandles().Num() - 1);
		for (int32 Offset = 0; Offset < GetLiveHandles().Num(); ++Offset)
		{
			const FMassEntityHandle Handle = GetLiveHandles()[(First + Offset) % GetLiveHandles().Num()];
			if (ReferenceLockModel.CreatedUnderLock.Contains(Handle))
			{
				continue;
			}
			for (const FElementMask Element : OptionalElements)
			{
				const bool bObserved = ReferenceState.Registered[FMath::CountTrailingZeros(Element)]
					[static_cast<int32>(EMassObservedOperation::RemoveElement)] != 0;
				if (bObserved && (ReferenceState.Entities.FindChecked(Handle).Elements & Element))
				{
					Operation.Kind = EOperationKind::RemoveElement;
					Operation.Groups.Add({ Handle });
					Operation.Removed = Element;
					return true;
				}
			}
		}
		for (int32 Offset = 0; Offset < GetLiveHandles().Num(); ++Offset)
		{
			const FMassEntityHandle Handle = GetLiveHandles()[(First + Offset) % GetLiveHandles().Num()];
			if (ReferenceLockModel.CreatedUnderLock.Contains(Handle))
			{
				continue;
			}
			const FElementMask Elements = ReferenceState.Entities.FindChecked(Handle).Elements;
			for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
			{
				const bool bObserved = ReferenceState.Registered[ElementIndex][static_cast<int32>(EMassObservedOperation::DestroyEntity)] != 0;
				if (bObserved && (Elements & (1 << ElementIndex)))
				{
					Operation.Kind = EOperationKind::Destroy;
					Operation.Groups.Add({ Handle });
					return true;
				}
			}
		}
		return false;
	}

	FStep RollStep()
	{
		FStep Step;
		const int32 Roll = GetRandomStream().RandRange(0, 99);
		if (!ReferenceLockModel.IsLocked())
		{
			Step.Kind = Roll < FreeRollEndTakeLock ? EStepKind::TakeLock
				: Roll < FreeRollEndTakeCreationContext ? EStepKind::TakeCreationContext : EStepKind::Operation;
		}
		else if (Roll < HeldRollEndTakeLock)
		{
			Step.Kind = EStepKind::TakeLock;
		}
		else if (Roll < HeldRollEndToggleCreationContext)
		{
			Step.Kind = ReferenceLockModel.bCreationContextHeld ? EStepKind::DropCreationContext : EStepKind::TakeCreationContext;
		}
		else if (Roll < HeldRollEndDropReference)
		{
			const bool bLastReference = ReferenceLockModel.NumLockReferences + (ReferenceLockModel.bCreationContextHeld ? 1 : 0) == 1;
			if (bLastReference && ReferenceLockModel.OwesOnlyAdds() && GetLiveHandles().Num() > 0 && MakeObservedRemoval(Step.Operation))
			{
				Step.Kind = EStepKind::Operation;
				return Step;
			}
			Step.Kind = ReferenceLockModel.NumLockReferences > 0 ? EStepKind::DropLock : EStepKind::DropCreationContext;
		}
		else
		{
			Step.Kind = EStepKind::Operation;
		}
		if (Step.Kind == EStepKind::Operation)
		{
			Step.Operation = RollOperation(OperationRollBands, [this](const EOperationKind Kind) -> FMassEntityHandle
				{
					// a destroy, and a Float value written to an entity that has the fragment, are made on the entities of a batch create too
					return PickLive(/*bForCompositionChange=*/Kind != EOperationKind::Destroy && Kind != EOperationKind::AddFloatInstance);
				});
		}
		return Step;
	}

	/** @return the next step, which is one the reference model does not flag as reaching what the driver avoids */
	FStep PickStep()
	{
		for (int32 Attempt = 0; Attempt < MaxAttemptsPerStep; ++Attempt)
		{
			FStep Step = RollStep();
			FObserverNotificationsModel ProbedState = ReferenceState;
			FObserverLockModel Probe = ReferenceLockModel;
			Probe.Apply(Step, ProbedState);
			if (!Probe.bReachedOpenDefect)
			{
				return Step;
			}
			++Coverage.NumStepsAvoided;
		}
		FStep Step;
		Step.Kind = EStepKind::Operation;
		Step.Operation.Kind = EOperationKind::FlushCommands;
		return Step;
	}

	void Execute(FStep& Step)
	{
		switch (Step.Kind)
		{
		case EStepKind::Operation:
			FObserverNotificationsDriver::Execute(Step.Operation);
			break;
		case EStepKind::TakeLock:
			LockReferences.Add(GetEntityManager().GetOrMakeObserversLock().ToSharedPtr());
			break;
		case EStepKind::TakeCreationContext:
			CreationContext = GetEntityManager().GetOrMakeCreationContext().ToSharedPtr();
			break;
		case EStepKind::DropCreationContext:
			CreationContext.Reset();
			break;
		case EStepKind::DropLock:
			LockReferences.Pop();
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	void MakeStep(const int32 InStepIndex)
	{
		BeginStep(InStepIndex);
		FStep Step = PickStep();

		// a batch call reads the composition of its groups from the model, so the models are told only after the call
		Execute(Step);

		const FObserverNotificationsModel ReferenceStateBefore = ReferenceState;
		const FObserverLockModel ReferenceLockModelBefore = ReferenceLockModel;
		const FObserverLockModel::FExpectation ReferenceExpectation = ReferenceLockModel.Apply(Step, ReferenceState);
		if (LockModel.Variant == EObserverLockModelVariant::Reference)
		{
			RecordCoverage(Step, ReferenceStateBefore, ReferenceLockModelBefore, ReferenceExpectation);
		}
		CompareStep(Step.Operation, LockModel.Apply(Step, GetModel()));
		if (GetEntityManager().GetObserverManager().IsLocked() != LockModel.IsLocked())
		{
			Fail(FString::Printf(TEXT("expected the observers to be locked: %d"), LockModel.IsLocked()), &Step.Operation);
		}
		if (ReferenceLockModel.bReachedOpenDefect)
		{
			Fail(TEXT("the driver made a step the reference model says it has to avoid"), &Step.Operation);
		}
		if (HasFailed())
		{
			StepKindOfMismatch = Step.Kind;
		}
	}

	/**
	 * @param StateBefore ReferenceState before the step
	 * @param LockModelBefore ReferenceLockModel before the step
	 * @param Expectation what ReferenceLockModel expects of the step
	 */
	void RecordCoverage(const FStep& Step, const FObserverNotificationsModel& StateBefore, const FObserverLockModel& LockModelBefore
		, const FObserverLockModel::FExpectation& Expectation)
	{
		for (const FKnownBadVariant& KnownBad : KnownBadVariants)
		{
			FObserverNotificationsModel StateOfVariant = StateBefore;
			FObserverLockModel ModelOfVariant = LockModelBefore;
			ModelOfVariant.Variant = KnownBad.Variant;
			const bool bSameExpectation = ModelOfVariant.Apply(Step, StateOfVariant) == Expectation;
			const bool bGetsWrong = !bSameExpectation || !StateOfVariant.Entities.OrderIndependentCompareEqual(ReferenceState.Entities);
			Coverage.NumStepsVariantGetsWrong[static_cast<int32>(KnownBad.Variant)] += bGetsWrong ? 1 : 0;
		}

		const FObserverLockModel::FEvents& Events = ReferenceLockModel.Events;
		const bool bCommandsLeftPending = ReferenceState.PendingCommands.Num() > 0;
		const bool bDropsReference = Step.Kind == EStepKind::DropLock || Step.Kind == EStepKind::DropCreationContext;
		Coverage.NumRemovalsSendingAdds += Events.bRemovalSentAdds ? 1 : 0;
		Coverage.NumReleasesWithNothingLeft += Events.bReleasedWithNothingLeft ? 1 : 0;
		Coverage.NumCreatedEntitiesDestroyed += Events.NumCreatedEntitiesDestroyed;
		Coverage.NumReleasesAnnouncingCreations += Events.bReleased && Events.bCreationAnnounced ? 1 : 0;
		Coverage.NumAddsOnCreatedEntitiesWithheld += Events.bAddOnCreatedEntityWithheld ? 1 : 0;
		Coverage.NumAddsOnCreatedEntitiesNotified += Events.bAddOnCreatedEntityNotified ? 1 : 0;
		Coverage.NumReleasesFlushingEarlierCommands += Events.bFlushedAtRelease && Events.NumCommandsPendingBefore > 0 ? 1 : 0;
		Coverage.NumReleasesLeavingCommandsPending += Events.bReleased && !Events.bFlushedAtRelease && bCommandsLeftPending ? 1 : 0;
		Coverage.NumReferenceDropsKeepingTheLock += bDropsReference && ReferenceLockModel.IsLocked() ? 1 : 0;
		Coverage.NumCreationContextsTakenUnderLock += Step.Kind == EStepKind::TakeCreationContext && LockModelBefore.IsLocked() ? 1 : 0;
		Coverage.NumBatchCreatesFollowingCreate += Events.bBatchCreateFollowedCreate ? 1 : 0;
		Coverage.NumBatchDestroysFlushingUnderLock += Events.bBatchDestroyFlushedUnderLock && Expectation.CommandsRun.Num() > 0 ? 1 : 0;
		Coverage.NumSentAddsMissingUnregisteredObserver += Events.bSentAddMissedUnregisteredObserver ? 1 : 0;
	}

	/** What is held and buffered; the entities, registrations and pending commands are in the Model of FObserverNotificationsDriver. */
	FObserverLockModel LockModel;
	/**
	 * The reference model, advanced by every step whatever the variant of LockModel: the steps are picked from it,
	 * so that a known-bad variant runs the sequence the reference run does up to the step that reports it.
	 * The helpers of FObserverNotificationsDriver pick from Model,
	 * whose entities and registrations every variant of LockModel changes exactly as the reference does.
	 */
	FObserverLockModel ReferenceLockModel;
	/** The state ReferenceLockModel works on. */
	FObserverNotificationsModel ReferenceState;
	/** One per TakeLock step that has not been matched by a DropLock step. */
	TArray<TSharedPtr<FMassObserverManager::FObserverLock>> LockReferences;
	TSharedPtr<FMassEntityManager::FEntityCreationContext> CreationContext;
	FObserverLockCoverage Coverage;
	/** The kind of the step that failed, MAX if none did. */
	EStepKind StepKindOfMismatch = EStepKind::MAX;
	FScopedCVar<bool> DeliverRemovalsUnderLock{ AssumedConsoleVariables[0].Name, AssumedConsoleVariables[0].bValue };
	FScopedCVar<bool> CoalesceBufferedNotifications{ AssumedConsoleVariables[1].Name, AssumedConsoleVariables[1].bValue };
};

/**
 * Runs one seeded step sequence with observers of the suite's test processor type.
 * @param TProcessor a UMassProcessor that the suite's NewTestProcessor creates and that has an ExecutionFunction member
 * @return the first mismatch and what the sequence reached, of which all but NumStepsAvoided is counted for the Reference variant only
 */
template<typename TProcessor>
FObserverLockRunResult RunDriver(const TSharedPtr<FMassEntityManager>& EntityManager, const int32 Seed, const EObserverLockModelVariant Variant)
{
	auto MakeObserverOfSuite = [&EntityManager](FObserverFunction&& Function, const int16 Priority) -> UMassProcessor*
	{
		return Base::MakeObserver<TProcessor>(EntityManager, MoveTemp(Function), Priority);
	};
	return FObserverLockDriver(EntityManager.ToSharedRef(), MakeObserverOfSuite, Seed, Variant).Run();
}

} // namespace UE::Mass::ModelTests::ObserverLockModel
