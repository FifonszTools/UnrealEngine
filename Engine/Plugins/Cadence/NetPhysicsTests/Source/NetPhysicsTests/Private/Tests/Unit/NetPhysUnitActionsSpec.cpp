// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitHisTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitActions
{
	using FActionInstance = TInstancedStruct<FNetworkPhysicsActionPayload>;

	static FActionInstance MakeAction(const float Value, const uint32 SourceId, const uint16 ActionId = 0, const int32 ServerFrame = INDEX_NONE)
	{
		FNetPhysUnitActAction Action;
		Action.Value = Value;
		Action.SourceId = SourceId;
		Action.ActionId = ActionId;
		Action.ServerFrame = ServerFrame;
		return FActionInstance::Make<FNetPhysUnitActAction>(Action);
	}

	static FActionInstance MakeReplayAction(const float Value, const uint32 SourceId, const uint16 ActionId = 0)
	{
		FNetPhysUnitActReplayAction Action;
		Action.Value = Value;
		Action.SourceId = SourceId;
		Action.ActionId = ActionId;
		return FActionInstance::Make<FNetPhysUnitActReplayAction>(Action);
	}

	static FActionInstance MakeOtherAction(const uint32 SourceId)
	{
		FNetPhysUnitActOtherAction Action;
		Action.SourceId = SourceId;
		return FActionInstance::Make<FNetPhysUnitActOtherAction>(Action);
	}

	/** INDEX_NONE when the history holds no data for the frame. */
	static int32 NumEntries(const FActionHistory& History, const int32 LocalFrame)
	{
		const FActionHistoryFrameData* FrameData = History.FindFrameData(LocalFrame);
		return FrameData != nullptr ? FrameData->Entries.Num() : INDEX_NONE;
	}

	static FActionHistoryEntry* FindEntry(FActionHistory& History, const int32 LocalFrame, const int32 EntryIndex)
	{
		FActionHistoryFrameData* FrameData = History.FindFrameData(LocalFrame);
		return (FrameData != nullptr && FrameData->Entries.IsValidIndex(EntryIndex)) ? &FrameData->Entries[EntryIndex] : nullptr;
	}

	static bool IsActive(FActionHistory& History, const int32 LocalFrame, const int32 EntryIndex)
	{
		const FActionHistoryEntry* Entry = FindEntry(History, LocalFrame, EntryIndex);
		return Entry != nullptr && Entry->bActive;
	}

	static bool IsClaimed(FActionHistory& History, const int32 LocalFrame, const int32 EntryIndex)
	{
		const FActionHistoryEntry* Entry = FindEntry(History, LocalFrame, EntryIndex);
		return Entry != nullptr && Entry->bClaimedThisResim;
	}

	static void SetApplied(FActionHistory& History, const int32 LocalFrame, const int32 EntryIndex)
	{
		if (FActionHistoryEntry* Entry = FindEntry(History, LocalFrame, EntryIndex))
		{
			Entry->bApplied = true;
		}
	}

	/** The candidate frames of FirstFrame to LastFrame whose window of Window frames on each side finds an equivalent action, as "20 21". */
	static FString ListMatchingFrames(const FActionHistory& History, const FActionInstance& Candidate, const int32 FirstFrame, const int32 LastFrame, const int32 Window)
	{
		FString Frames;
		for (int32 Frame = FirstFrame; Frame <= LastFrame; ++Frame)
		{
			if (History.HasEquivalentActionInRange(Candidate, Frame - Window, Frame + Window, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false))
			{
				Frames += Frames.IsEmpty() ? FString::FromInt(Frame) : FString::Printf(TEXT(" %d"), Frame);
			}
		}
		return Frames;
	}

	/** Records the id of every action a component applies, in order; the component calls it on the physics thread. */
	class FActionIdRecorder : public INetworkPhysicsActionHandler_Internal
	{
	public:
		virtual ~FActionIdRecorder() = default;

		virtual void ApplyAction_Internal(const TInstancedStruct<FNetworkPhysicsActionPayload>& ActionInstance) override
		{
			const FScopeLock ScopeLock(&Lock);
			ActionIds.Add(ActionInstance.Get<FNetworkPhysicsActionPayload>().ActionId);
		}

		TArray<uint16> CopyActionIds() const
		{
			const FScopeLock ScopeLock(&Lock);
			return ActionIds;
		}

	private:
		mutable FCriticalSection Lock;
		TArray<uint16> ActionIds;
	};

	static constexpr uint16 ActionIdServerBit = 0x8000;
	static constexpr uint16 ActionIdSequenceMask = 0x7FFF;

	static int32 CountIdsWithServerBit(const TConstArrayView<uint16> ActionIds)
	{
		int32 Count = 0;
		for (const uint16 ActionId : ActionIds)
		{
			Count += (ActionId & ActionIdServerBit) != 0 ? 1 : 0;
		}
		return Count;
	}

	static int32 CountIdsWithSequenceZero(const TConstArrayView<uint16> ActionIds)
	{
		int32 Count = 0;
		for (const uint16 ActionId : ActionIds)
		{
			Count += (ActionId & ActionIdSequenceMask) == 0 ? 1 : 0;
		}
		return Count;
	}

	/** The sequence number the action of position Index has when the sequence starts at 1, counts up by one and goes from 32767 back to 1. */
	static int32 GetExpectedSequence(const int32 Index)
	{
		return (Index % static_cast<int32>(ActionIdSequenceMask)) + 1;
	}

	/** The first position whose sequence number is not the expected one, INDEX_NONE when every one is. */
	static int32 FindFirstSequenceMismatch(const TConstArrayView<uint16> ActionIds)
	{
		for (int32 Index = 0; Index < ActionIds.Num(); ++Index)
		{
			if (static_cast<int32>(ActionIds[Index] & ActionIdSequenceMask) != GetExpectedSequence(Index))
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	/** The ids in the order they first appear: a resimulation applies a replaying prediction again. */
	static TArray<uint16> GetDistinctIdsInOrder(const TConstArrayView<uint16> ActionIds)
	{
		TArray<uint16> Distinct;
		for (const uint16 ActionId : ActionIds)
		{
			Distinct.AddUnique(ActionId);
		}
		return Distinct;
	}

	static FString DescribeIds(const TConstArrayView<uint16> ActionIds)
	{
		FString Text;
		for (const uint16 ActionId : ActionIds)
		{
			Text += FString::Printf(TEXT("%s0x%04X"), Text.IsEmpty() ? TEXT("") : TEXT(" "), static_cast<uint32>(ActionId));
		}
		return Text;
	}

	static UNetworkPhysicsComponent* FindPawnNetworkPhysicsComponent(UWorld* World)
	{
		for (TActorIterator<ANetPhysTestPawn> It(World); It; ++It)
		{
			return It->FindComponentByClass<UNetworkPhysicsComponent>();
		}
		return nullptr;
	}
}

/** Unit.Actions: the per-frame history of networked actions and its replay bookkeeping, without a world. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitActionsSpec, "Unit.Actions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** U-ACT-02: the ids a server component and an owning client's component give the actions they produce. */
	void RunActionIdSequence();

	/** Kept past the case: the physics thread half of a component holds a raw pointer to its handler. */
	TSharedPtr<UE::NetPhysics::Tests::Private::UnitActions::FActionIdRecorder, ESPMode::ThreadSafe> ServerActionIds;
	TSharedPtr<UE::NetPhysics::Tests::Private::UnitActions::FActionIdRecorder, ESPMode::ThreadSafe> OwnerActionIds;

	static constexpr int32 OwnerClient = 0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitActionsSpec)

void FNetPhysUnitActionsSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitActions;

	Case(TEXT("U-ACT-01 Add, duplicate ActionId, ring wrap, deactivate, applied flag"), [this]()
	{
		FScopedNetPhysicsSettings Settings;
		Settings.SetFrameRatio(1);

		FActionHistory History;
		const bool bAddedBeforeInitialize = History.AddAction(MakeAction(1.0f, 7), 5, 100);
		History.Initialize(4);
		Check(TEXT("U-ACT-01.1"), !bAddedBeforeInitialize && History.IsInitialized() && History.HistorySize == 4 && NumEntries(History, 5) == INDEX_NONE,
			FString::Printf(TEXT("a history takes no action before it is initialized, and starts empty: added %d, initialized %d, size %d, entries on frame 5 %d"),
				bAddedBeforeInitialize ? 1 : 0, History.IsInitialized() ? 1 : 0, History.HistorySize, NumEntries(History, 5)));

		const bool bAdded = History.AddAction(MakeAction(1.0f, 7), 5, 100);
		const FActionHistoryEntry* Added = FindEntry(History, 5, 0);
		const FNetPhysUnitActAction* AddedAction = Added != nullptr ? Added->ActionInstance.GetPtr<FNetPhysUnitActAction>() : nullptr;
		Check(TEXT("U-ACT-01.2"), bAdded && NumEntries(History, 5) == 1 && Added != nullptr && Added->bActive && !Added->bApplied && !Added->bHasBeenQueuedForReplication && !Added->bReliable,
			FString::Printf(TEXT("an added action is the one entry of its frame, active, not applied, not queued, not reliable: added %d, entries %d, active %d, applied %d, queued %d, reliable %d"),
				bAdded ? 1 : 0, NumEntries(History, 5), (Added != nullptr && Added->bActive) ? 1 : 0, (Added != nullptr && Added->bApplied) ? 1 : 0, (Added != nullptr && Added->bHasBeenQueuedForReplication) ? 1 : 0, (Added != nullptr && Added->bReliable) ? 1 : 0));
		Check(TEXT("U-ACT-01.3"), AddedAction != nullptr && AddedAction->ServerFrame == 105 && AddedAction->ActionId == 0 && AddedAction->SourceId == 7 && FMath::IsNearlyEqual(AddedAction->Value, 1.0f),
			FString::Printf(TEXT("an action without a frame gets the server frame of its local frame 5 with tick offset 100, and keeps its id, source and value: server frame %d, id %d, source %u, value %.3f"),
				AddedAction != nullptr ? AddedAction->ServerFrame : INDEX_NONE, AddedAction != nullptr ? static_cast<int32>(AddedAction->ActionId) : INDEX_NONE, AddedAction != nullptr ? AddedAction->SourceId : 0u, AddedAction != nullptr ? AddedAction->Value : 0.0f));

		const bool bAddedCleared = History.AddAction(MakeAction(2.0f, 7, /*ActionId*/ 9, /*ServerFrame*/ 200), 5, 100, /*OverrideActionId*/ 0, /*bClearActionId*/ true, /*bInReliable*/ true);
		const bool bAddedOverridden = History.AddAction(MakeAction(3.0f, 7, /*ActionId*/ 9), 5, 100, /*OverrideActionId*/ 21);
		const FActionHistoryEntry* Cleared = FindEntry(History, 5, 1);
		const FActionHistoryEntry* Overridden = FindEntry(History, 5, 2);
		const FNetworkPhysicsActionPayload* ClearedAction = Cleared != nullptr ? Cleared->ActionInstance.GetPtr<FNetworkPhysicsActionPayload>() : nullptr;
		const FNetworkPhysicsActionPayload* OverriddenAction = Overridden != nullptr ? Overridden->ActionInstance.GetPtr<FNetworkPhysicsActionPayload>() : nullptr;
		Check(TEXT("U-ACT-01.4"), bAddedCleared && bAddedOverridden && NumEntries(History, 5) == 3 && Cleared != nullptr && Cleared->bReliable && ClearedAction != nullptr && ClearedAction->ServerFrame == 200 && ClearedAction->ActionId == 0
			&& OverriddenAction != nullptr && OverriddenAction->ActionId == 21,
			FString::Printf(TEXT("a set server frame is kept, the id is cleared or overridden on request and the reliable flag is stored: entries %d, cleared entry server frame %d id %d reliable %d, overridden entry id %d"),
				NumEntries(History, 5), ClearedAction != nullptr ? ClearedAction->ServerFrame : INDEX_NONE, ClearedAction != nullptr ? static_cast<int32>(ClearedAction->ActionId) : INDEX_NONE, (Cleared != nullptr && Cleared->bReliable) ? 1 : 0,
				OverriddenAction != nullptr ? static_cast<int32>(OverriddenAction->ActionId) : INDEX_NONE));

		const bool bAddedDuplicate = History.AddAction(MakeAction(4.0f, 8, /*ActionId*/ 21), 6, 100);
		Check(TEXT("U-ACT-01.5"), !bAddedDuplicate && NumEntries(History, 6) == INDEX_NONE && NumEntries(History, 5) == 3,
			FString::Printf(TEXT("an action whose id 21 an active entry already holds is refused: added %d, entries on frame 6 %d, on frame 5 %d"), bAddedDuplicate ? 1 : 0, NumEntries(History, 6), NumEntries(History, 5)));

		SetApplied(History, 5, 2);
		const bool bAddedDuplicateOfApplied = History.AddAction(MakeAction(4.0f, 8, /*ActionId*/ 21), 6, 100);
		const bool bFoundUnapplied = History.FindActiveActionById(21).IsValid();
		const bool bFoundWithApplied = History.FindActiveActionById(21, /*bIncludeApplied*/ true).IsValid();
		Check(TEXT("U-ACT-01.6"), !bAddedDuplicateOfApplied && !bFoundUnapplied && bFoundWithApplied,
			FString::Printf(TEXT("once applied the entry is still found when applied entries are asked for, and still refuses its id: duplicate added %d, found without applied %d, found with applied %d"),
				bAddedDuplicateOfApplied ? 1 : 0, bFoundUnapplied ? 1 : 0, bFoundWithApplied ? 1 : 0));

		const bool bAddedWithoutId = History.AddAction(MakeAction(5.0f, 7), 6, 100);
		Check(TEXT("U-ACT-01.7"), bAddedWithoutId && NumEntries(History, 6) == 1,
			FString::Printf(TEXT("id 0 is no id: a third action without an id is added: added %d, entries on frame 6 %d"), bAddedWithoutId ? 1 : 0, NumEntries(History, 6)));

		const FActionHistoryLocation Location21 = History.FindActiveActionById(21, /*bIncludeApplied*/ true);
		const int32 FrameOf21 = History.GetLocalFrame(Location21);
		const bool bDeactivated = History.Deactivate(Location21);
		const bool bFoundAfterDeactivate = History.FindActiveActionById(21, /*bIncludeApplied*/ true).IsValid();
		const bool bDeactivatedNothing = History.Deactivate(FActionHistoryLocation());
		const bool bAddedAfterDeactivate = History.AddAction(MakeAction(6.0f, 8, /*ActionId*/ 21), 6, 100);
		Check(TEXT("U-ACT-01.8"), FrameOf21 == 5 && bDeactivated && !IsActive(History, 5, 2) && !bFoundAfterDeactivate && !bDeactivatedNothing && bAddedAfterDeactivate,
			FString::Printf(TEXT("a deactivated entry is no longer found by its id and no longer refuses it: frame of id 21 %d, deactivated %d, found after %d, deactivating no location %d, id added again %d"),
				FrameOf21, bDeactivated ? 1 : 0, bFoundAfterDeactivate ? 1 : 0, bDeactivatedNothing ? 1 : 0, bAddedAfterDeactivate ? 1 : 0));

		const bool bDeactivatedById = History.DeactivateAllByActionId(21);
		const bool bDeactivatedNoId = History.DeactivateAllByActionId(0);
		const bool bDeactivatedUnknownId = History.DeactivateAllByActionId(99);
		Check(TEXT("U-ACT-01.9"), bDeactivatedById && !History.FindActiveActionById(21, /*bIncludeApplied*/ true).IsValid() && !bDeactivatedNoId && !bDeactivatedUnknownId,
			FString::Printf(TEXT("deactivating by id takes every entry of id 21 and nothing for id 0 or an unknown id: id 21 %d, found after %d, id 0 %d, id 99 %d"),
				bDeactivatedById ? 1 : 0, History.FindActiveActionById(21, /*bIncludeApplied*/ true).IsValid() ? 1 : 0, bDeactivatedNoId ? 1 : 0, bDeactivatedUnknownId ? 1 : 0));

		FActionHistory Ring;
		Ring.Initialize(4);
		const bool bAddedOnFrame5 = Ring.AddAction(MakeAction(1.0f, 7, /*ActionId*/ 50), 5, 0);
		const bool bRefusedBeforeWrap = !Ring.AddAction(MakeAction(1.0f, 7, /*ActionId*/ 50), 6, 0);
		const bool bAddedOnFrame9 = Ring.AddAction(MakeAction(2.0f, 7, /*ActionId*/ 51), 9, 0);
		const bool bAddedAfterWrap = Ring.AddAction(MakeAction(1.0f, 7, /*ActionId*/ 50), 10, 0);
		Check(TEXT("U-ACT-01.10"), bAddedOnFrame5 && bRefusedBeforeWrap && bAddedOnFrame9 && NumEntries(Ring, 5) == INDEX_NONE && NumEntries(Ring, 9) == 1 && bAddedAfterWrap && Ring.GetFrameIndex(-1) == 3,
			FString::Printf(TEXT("frame 9 takes the slot of frame 5 in a history of 4 frames, which frees the id frame 5 held: added on 5 %d, refused before the wrap %d, added on 9 %d, entries on 5 %d, on 9 %d, id added again %d, slot of frame -1 %d"),
				bAddedOnFrame5 ? 1 : 0, bRefusedBeforeWrap ? 1 : 0, bAddedOnFrame9 ? 1 : 0, NumEntries(Ring, 5), NumEntries(Ring, 9), bAddedAfterWrap ? 1 : 0, Ring.GetFrameIndex(-1)));
	});

	Case(TEXT("U-ACT-02 ActionId sequence ByBehaviour"), [this]()
	{
		RunActionIdSequence();
	});

	Case(TEXT("U-ACT-03 Equivalence queries by frame window and by source"), [this]()
	{
		FActionHistory Confirmed;
		Confirmed.Initialize(16);
		Confirmed.AddAction(MakeAction(10.0f, 1), 20, 0);
		const FActionInstance Equal = MakeAction(10.2f, 1);

		const FString MatchesWindow0 = ListMatchingFrames(Confirmed, Equal, 16, 24, 0);
		const FString MatchesWindow1 = ListMatchingFrames(Confirmed, Equal, 16, 24, 1);
		const FString MatchesWindow2 = ListMatchingFrames(Confirmed, Equal, 16, 24, 2);
		Check(TEXT("U-ACT-03.1"), MatchesWindow0 == TEXT("20"), FString::Printf(TEXT("with window 0 an action on frame 20 is equivalent to a candidate on frame 20 only: frames matched %s"), *MatchesWindow0));
		Check(TEXT("U-ACT-03.2"), MatchesWindow1 == TEXT("19 20 21"), FString::Printf(TEXT("with window 1 it is equivalent to candidates on frames 19 to 21 only: frames matched %s"), *MatchesWindow1));
		Check(TEXT("U-ACT-03.3"), MatchesWindow2 == TEXT("18 19 20 21 22"), FString::Printf(TEXT("with window 2 it is equivalent to candidates on frames 18 to 22 only: frames matched %s"), *MatchesWindow2));

		const FActionInstance OtherValue = MakeAction(99.0f, 1);
		const bool bOtherValueEquivalent = Confirmed.HasEquivalentActionInRange(OtherValue, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const bool bOtherValueSourceEquivalent = Confirmed.HasEquivalentActionInRange(OtherValue, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ true);
		Check(TEXT("U-ACT-03.4"), !bOtherValueEquivalent && bOtherValueSourceEquivalent,
			FString::Printf(TEXT("a candidate of the same type and source with another value matches by source only: by value %d, by source %d"), bOtherValueEquivalent ? 1 : 0, bOtherValueSourceEquivalent ? 1 : 0));

		const FActionInstance OtherSource = MakeAction(10.0f, 2);
		const bool bOtherSourceEquivalent = Confirmed.HasEquivalentActionInRange(OtherSource, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const bool bOtherSourceSourceEquivalent = Confirmed.HasEquivalentActionInRange(OtherSource, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ true);
		Check(TEXT("U-ACT-03.5"), !bOtherSourceEquivalent && !bOtherSourceSourceEquivalent,
			FString::Printf(TEXT("a candidate of another source matches neither way: by value %d, by source %d"), bOtherSourceEquivalent ? 1 : 0, bOtherSourceSourceEquivalent ? 1 : 0));

		const FActionInstance OtherType = MakeOtherAction(1);
		const bool bOtherTypeEquivalent = Confirmed.HasEquivalentActionInRange(OtherType, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const bool bOtherTypeSourceEquivalent = Confirmed.HasEquivalentActionInRange(OtherType, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ true);
		Check(TEXT("U-ACT-03.6"), !bOtherTypeEquivalent && !bOtherTypeSourceEquivalent,
			FString::Printf(TEXT("a candidate of another type with the same source matches neither way: by value %d, by source %d"), bOtherTypeEquivalent ? 1 : 0, bOtherTypeSourceEquivalent ? 1 : 0));

		const bool bReversedRange = Confirmed.HasEquivalentActionInRange(Equal, 21, 19, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const FActionHistoryLocation Found = Confirmed.FindEquivalentActionInRange(Equal, 18, 22, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const FActionInstance* FoundAction = Confirmed.GetAction(Found);
		const FNetPhysUnitActAction* FoundPayload = FoundAction != nullptr ? FoundAction->GetPtr<FNetPhysUnitActAction>() : nullptr;
		Check(TEXT("U-ACT-03.7"), bReversedRange && Confirmed.GetLocalFrame(Found) == 20 && FoundPayload != nullptr && FMath::IsNearlyEqual(FoundPayload->Value, 10.0f),
			FString::Printf(TEXT("a range given newest first is the same range, and the location found names the action on frame 20: reversed range matched %d, frame found %d, value %.3f"),
				bReversedRange ? 1 : 0, Confirmed.GetLocalFrame(Found), FoundPayload != nullptr ? FoundPayload->Value : 0.0f));

		SetApplied(Confirmed, 20, 0);
		const bool bAppliedIncluded = Confirmed.HasEquivalentActionInRange(Equal, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ false);
		const bool bAppliedExcluded = Confirmed.HasEquivalentActionInRange(Equal, 20, 20, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ false);
		Confirmed.Deactivate(Found);
		const bool bDeactivatedFound = Confirmed.HasEquivalentActionInRange(Equal, 20, 20, /*bIncludeApplied*/ true, /*bCheckSourceEquivalent*/ true);
		Check(TEXT("U-ACT-03.8"), bAppliedIncluded && !bAppliedExcluded && !bDeactivatedFound,
			FString::Printf(TEXT("an applied action matches only when applied entries are asked for, and a deactivated one never: applied included %d, applied excluded %d, deactivated %d"),
				bAppliedIncluded ? 1 : 0, bAppliedExcluded ? 1 : 0, bDeactivatedFound ? 1 : 0));
	});

	Case(TEXT("U-ACT-04 Replay bookkeeping of the action history"), [this]()
	{
		FActionHistory Predicted;
		Predicted.Initialize(16);
		Predicted.AddAction(MakeAction(1.0f, 1), 30, 0);
		Predicted.AddAction(MakeAction(1.1f, 1), 30, 0);
		const FActionInstance Candidate = MakeAction(1.0f, 1);
		Check(TEXT("U-ACT-04.1"), NumEntries(Predicted, 30) == 2 && !IsClaimed(Predicted, 30, 0) && !IsClaimed(Predicted, 30, 1),
			FString::Printf(TEXT("two actions of one source on frame 30 start unclaimed: entries %d, first claimed %d, second claimed %d"), NumEntries(Predicted, 30), IsClaimed(Predicted, 30, 0) ? 1 : 0, IsClaimed(Predicted, 30, 1) ? 1 : 0));

		const FActionHistoryLocation First = Predicted.FindEquivalentActionInRange(Candidate, 29, 31, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ true, /*bSkipClaimedThisResim*/ true);
		const bool bClaimedFirst = Predicted.MarkClaimed(First);
		const FActionHistoryLocation Second = Predicted.FindEquivalentActionInRange(Candidate, 29, 31, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ true, /*bSkipClaimedThisResim*/ true);
		const bool bClaimedSecond = Predicted.MarkClaimed(Second);
		const FActionHistoryLocation Third = Predicted.FindEquivalentActionInRange(Candidate, 29, 31, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ true, /*bSkipClaimedThisResim*/ true);
		const FActionHistoryLocation Unfiltered = Predicted.FindEquivalentActionInRange(Candidate, 29, 31, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ true, /*bSkipClaimedThisResim*/ false);
		Check(TEXT("U-ACT-04.2"), First.EntryIndex == 0 && bClaimedFirst && Second.EntryIndex == 1 && bClaimedSecond && !Third.IsValid() && Unfiltered.EntryIndex == 0,
			FString::Printf(TEXT("a query that skips claimed entries hands out each of the two entries once, and one that does not still finds the first: first %d (claimed %d), second %d (claimed %d), third valid %d, unfiltered %d"),
				First.EntryIndex, bClaimedFirst ? 1 : 0, Second.EntryIndex, bClaimedSecond ? 1 : 0, Third.IsValid() ? 1 : 0, Unfiltered.EntryIndex));
		Check(TEXT("U-ACT-04.3"), IsClaimed(Predicted, 30, 0) && IsClaimed(Predicted, 30, 1) && IsActive(Predicted, 30, 0) && IsActive(Predicted, 30, 1),
			FString::Printf(TEXT("a claim marks the entry and leaves it active: first claimed %d active %d, second claimed %d active %d"),
				IsClaimed(Predicted, 30, 0) ? 1 : 0, IsActive(Predicted, 30, 0) ? 1 : 0, IsClaimed(Predicted, 30, 1) ? 1 : 0, IsActive(Predicted, 30, 1) ? 1 : 0));

		Predicted.ClearResimClaims();
		const FActionHistoryLocation AfterClear = Predicted.FindEquivalentActionInRange(Candidate, 29, 31, /*bIncludeApplied*/ false, /*bCheckSourceEquivalent*/ true, /*bSkipClaimedThisResim*/ true);
		FActionHistoryLocation OutOfRange;
		OutOfRange.FrameIndex = 0;
		OutOfRange.EntryIndex = 5;
		const bool bClaimedNoLocation = Predicted.MarkClaimed(FActionHistoryLocation());
		const bool bClaimedOutOfRange = Predicted.MarkClaimed(OutOfRange);
		Check(TEXT("U-ACT-04.4"), !IsClaimed(Predicted, 30, 0) && !IsClaimed(Predicted, 30, 1) && AfterClear.EntryIndex == 0 && !bClaimedNoLocation && !bClaimedOutOfRange,
			FString::Printf(TEXT("clearing the claims frees both entries for the next pass, and a location that names no entry claims nothing: first claimed %d, second claimed %d, found after clear %d, no location %d, out of range %d"),
				IsClaimed(Predicted, 30, 0) ? 1 : 0, IsClaimed(Predicted, 30, 1) ? 1 : 0, AfterClear.EntryIndex, bClaimedNoLocation ? 1 : 0, bClaimedOutOfRange ? 1 : 0));

		FActionHistory ById;
		ById.Initialize(16);
		ById.AddAction(MakeReplayAction(1.0f, 1, /*ActionId*/ 5), 40, 0);
		ById.AddAction(MakeAction(1.0f, 1, /*ActionId*/ 6), 41, 0);
		SetApplied(ById, 40, 0);
		const bool bRetiredReplay = ById.DeactivateUnconfirmedReplayById(5);
		const bool bRetiredPlain = ById.DeactivateUnconfirmedReplayById(6);
		const bool bRetiredNoId = ById.DeactivateUnconfirmedReplayById(0);
		const bool bRetiredUnknownId = ById.DeactivateUnconfirmedReplayById(77);
		Check(TEXT("U-ACT-04.5"), bRetiredReplay && !IsActive(ById, 40, 0) && !bRetiredPlain && IsActive(ById, 41, 0) && !bRetiredNoId && !bRetiredUnknownId,
			FString::Printf(TEXT("retiring by id takes the applied entry of a type that replays while unconfirmed, and no entry of a type that does not: replay retired %d (active %d), plain retired %d (active %d), id 0 %d, unknown id %d"),
				bRetiredReplay ? 1 : 0, IsActive(ById, 40, 0) ? 1 : 0, bRetiredPlain ? 1 : 0, IsActive(ById, 41, 0) ? 1 : 0, bRetiredNoId ? 1 : 0, bRetiredUnknownId ? 1 : 0));

		FActionHistory UpToFrame;
		UpToFrame.Initialize(16);
		UpToFrame.AddAction(MakeReplayAction(1.0f, 1), 50, 0);
		UpToFrame.AddAction(MakeAction(1.0f, 2), 50, 0);
		UpToFrame.AddAction(MakeReplayAction(2.0f, 1), 51, 0);
		UpToFrame.AddAction(MakeReplayAction(3.0f, 1), 52, 0);
		UpToFrame.AddAction(MakeReplayAction(4.0f, 1), 53, 0);
		SetApplied(UpToFrame, 50, 0);
		SetApplied(UpToFrame, 50, 1);
		SetApplied(UpToFrame, 51, 0);
		SetApplied(UpToFrame, 53, 0);
		const int32 NumRetiredTo51 = UpToFrame.DeactivateUnconfirmedReplaysUpToFrame(51);
		const bool bStateAfter51 = !IsActive(UpToFrame, 50, 0) && IsActive(UpToFrame, 50, 1) && !IsActive(UpToFrame, 51, 0) && IsActive(UpToFrame, 52, 0) && IsActive(UpToFrame, 53, 0);
		const int32 NumRetiredTo53 = UpToFrame.DeactivateUnconfirmedReplaysUpToFrame(53);
		const bool bStateAfter53 = IsActive(UpToFrame, 50, 1) && IsActive(UpToFrame, 52, 0) && !IsActive(UpToFrame, 53, 0);
		const int32 NumRetiredToNoFrame = UpToFrame.DeactivateUnconfirmedReplaysUpToFrame(INDEX_NONE);
		Check(TEXT("U-ACT-04.6"), NumRetiredTo51 == 2 && bStateAfter51 && NumRetiredTo53 == 1 && bStateAfter53 && NumRetiredToNoFrame == 0,
			FString::Printf(TEXT("retiring up to a frame takes the applied replaying entries at or before it and leaves later, unapplied and non-replaying ones: up to 51 retired %d (2), state as expected %d, up to 53 retired %d (1), state as expected %d, no frame retired %d (0)"),
				NumRetiredTo51, bStateAfter51 ? 1 : 0, NumRetiredTo53, bStateAfter53 ? 1 : 0, NumRetiredToNoFrame));

		FActionHistory InRange;
		InRange.Initialize(16);
		InRange.AddAction(MakeAction(1.0f, 1), 60, 0);
		InRange.AddAction(MakeAction(1.0f, 1), 61, 0);
		InRange.AddAction(MakeAction(1.0f, 1), 63, 0);
		InRange.AddAction(MakeAction(1.0f, 1, /*ActionId*/ 9), 64, 0);
		SetApplied(InRange, 60, 0);
		const bool bDeactivatedInRange = InRange.DeactivateEquivalentActionsInRange(Candidate, 59, 61);
		const bool bStateAfterRange = !IsActive(InRange, 60, 0) && !IsActive(InRange, 61, 0) && IsActive(InRange, 63, 0) && IsActive(InRange, 64, 0);
		Check(TEXT("U-ACT-04.7"), bDeactivatedInRange && bStateAfterRange,
			FString::Printf(TEXT("deactivating the equivalent actions of frames 59 to 61 takes the applied one on frame 60 and the unapplied one on frame 61, and none outside: deactivated %d, frame 60 active %d, 61 active %d, 63 active %d, 64 active %d"),
				bDeactivatedInRange ? 1 : 0, IsActive(InRange, 60, 0) ? 1 : 0, IsActive(InRange, 61, 0) ? 1 : 0, IsActive(InRange, 63, 0) ? 1 : 0, IsActive(InRange, 64, 0) ? 1 : 0));

		const FActionInstance OtherValue = MakeAction(99.0f, 1);
		const bool bDeactivatedByValue = InRange.DeactivateEquivalentActionsInRange(OtherValue, 63, 63);
		const bool bActiveAfterValue = IsActive(InRange, 63, 0);
		const bool bDeactivatedBySource = InRange.DeactivateEquivalentActionsInRange(OtherValue, 63, 63, /*bCheckSourceEquivalent*/ true);
		const bool bDeactivatedById = InRange.DeactivateEquivalentActionsInRange(MakeAction(99.0f, 2, /*ActionId*/ 9), 64, 64);
		Check(TEXT("U-ACT-04.8"), !bDeactivatedByValue && bActiveAfterValue && bDeactivatedBySource && !IsActive(InRange, 63, 0) && bDeactivatedById && !IsActive(InRange, 64, 0),
			FString::Printf(TEXT("a candidate with another value deactivates by source only, and a candidate with the entry's id deactivates it whatever its value and source: by value %d, by source %d, by id %d"),
				bDeactivatedByValue ? 1 : 0, bDeactivatedBySource ? 1 : 0, bDeactivatedById ? 1 : 0));
	});
}

void FNetPhysUnitActionsSpec::RunActionIdSequence()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitActions;

	ServerActionIds = MakeShared<FActionIdRecorder, ESPMode::ThreadSafe>();
	OwnerActionIds = MakeShared<FActionIdRecorder, ESPMode::ThreadSafe>();

	FNetPhysCaseContext Context;
	Context.Driver = GetStockDriverName();
	Context.Host = GetActorHostName();
	ON_SCOPE_EXIT
	{
		Fixture.TearDown();
	};
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return;
	}

	/** The server's actions come from a component on an actor that does not replicate, so thousands of them cause no traffic. */
	UWorld* ServerWorld = Fixture.GetServerWorld();
	UWorld* OwnerWorld = Fixture.GetClientWorld(OwnerClient);
	UNetworkPhysicsComponent* ServerComponent = nullptr;
	{
		const FNetPhysScopedGWorld ScopedWorld(ServerWorld);
		if (AActor* ServerActor = ServerWorld->SpawnActor<AActor>())
		{
			ServerComponent = NewObject<UNetworkPhysicsComponent>(ServerActor);
			ServerComponent->RegisterComponent();
			ServerComponent->SetActionHandler(ServerActionIds.Get());
		}
	}
	UNetworkPhysicsComponent* OwnerComponent = FindPawnNetworkPhysicsComponent(OwnerWorld);
	const bool bServerComponentReady = ServerComponent != nullptr && ServerComponent->GetNetworkPhysicsComponent_Internal() != nullptr;
	if (!Check(TEXT("U-ACT-02.1"), bServerComponentReady && OwnerComponent != nullptr,
		FString::Printf(TEXT("the server has an action-only component with a physics thread half, and the owner has the pawn's component: server %d, owner %d"), bServerComponentReady ? 1 : 0, OwnerComponent != nullptr ? 1 : 0)))
	{
		return;
	}
	OwnerComponent->SetActionHandler(OwnerActionIds.Get());
	Fixture.TickFrames(2);

	/** The owner proposes three actions of a type that replays while unconfirmed: its prediction keeps the id of the proposal, which the handler sees. */
	const int32 NumOwnerActions = 3;
	const uint32 OwnerSourceId = 5;
	FNetPhysUnitActReplayAction OwnerAction;
	OwnerAction.AuthorStyle = static_cast<uint8>(FNetworkPhysicsActionPayload::Proposed);
	for (int32 Index = 0; Index < NumOwnerActions; ++Index)
	{
		{
			const FNetPhysScopedGWorld ScopedWorld(OwnerWorld);
			OwnerAction.Value = 100.0f * static_cast<float>(Index + 1);
			OwnerComponent->EnqueueImmediateAction_External(OwnerAction, OwnerSourceId);
		}
		Fixture.TickFrames(1);
	}

	/** Enough server actions to pass the 15-bit sequence once, a few per frame so the ids of old frames have left the history by then. */
	const int32 NumActionsPerFrame = 128;
	const int32 NumServerFrames = 258;
	const int32 NumServerActions = NumActionsPerFrame * NumServerFrames;
	const uint32 ServerSourceId = 7;
	FNetPhysUnitActAction ServerAction;
	for (int32 Frame = 0; Frame < NumServerFrames; ++Frame)
	{
		{
			const FNetPhysScopedGWorld ScopedWorld(ServerWorld);
			for (int32 Index = 0; Index < NumActionsPerFrame; ++Index)
			{
				ServerAction.Value = static_cast<float>(Frame * NumActionsPerFrame + Index);
				ServerComponent->EnqueueImmediateAction_External(ServerAction, ServerSourceId);
			}
		}
		Fixture.TickFrames(1);
	}
	Fixture.TickFrames(4);
	ServerComponent->SetActionHandler(nullptr);
	OwnerComponent->SetActionHandler(nullptr);
	Fixture.TickFrames(2);

	const TArray<uint16> ServerIds = ServerActionIds->CopyActionIds();
	const TArray<uint16> OwnerIds = GetDistinctIdsInOrder(OwnerActionIds->CopyActionIds());
	LogValue(TEXT("ServerActionsApplied"), ServerIds.Num());
	LogValue(TEXT("OwnerDistinctActionIds"), OwnerIds.Num());

	Check(TEXT("U-ACT-02.2"), ServerIds.Num() == NumServerActions,
		FString::Printf(TEXT("the server applies every action it produced, each once: applied %d, produced %d"), ServerIds.Num(), NumServerActions));
	const int32 NumWithServerBit = CountIdsWithServerBit(ServerIds);
	Check(TEXT("U-ACT-02.3"), NumWithServerBit == ServerIds.Num(),
		FString::Printf(TEXT("every id made on the server has bit 15 set: %d of %d"), NumWithServerBit, ServerIds.Num()));
	const int32 FirstMismatch = FindFirstSequenceMismatch(ServerIds);
	Check(TEXT("U-ACT-02.4"), FirstMismatch == INDEX_NONE,
		FString::Printf(TEXT("the lower 15 bits count 1, 2, 3 and so on, and go from 32767 back to 1: first action off the sequence %d (id 0x%04X, expected sequence %d)"),
			FirstMismatch, ServerIds.IsValidIndex(FirstMismatch) ? static_cast<uint32>(ServerIds[FirstMismatch]) : 0u, FirstMismatch != INDEX_NONE ? GetExpectedSequence(FirstMismatch) : 0));
	const int32 LastBeforeWrap = static_cast<int32>(ActionIdSequenceMask) - 1;
	const bool bWrapped = ServerIds.IsValidIndex(LastBeforeWrap + 1) && (ServerIds[LastBeforeWrap] & ActionIdSequenceMask) == ActionIdSequenceMask && (ServerIds[LastBeforeWrap + 1] & ActionIdSequenceMask) == 1;
	const int32 NumWithSequenceZero = CountIdsWithSequenceZero(ServerIds);
	Check(TEXT("U-ACT-02.5"), bWrapped && NumWithSequenceZero == 0,
		FString::Printf(TEXT("action 32767 has sequence 32767 and action 32768 has sequence 1, so 0 is skipped: wrapped %d, id of action 32767 0x%04X, of action 32768 0x%04X, ids with sequence 0 %d"),
			bWrapped ? 1 : 0, ServerIds.IsValidIndex(LastBeforeWrap) ? static_cast<uint32>(ServerIds[LastBeforeWrap]) : 0u, ServerIds.IsValidIndex(LastBeforeWrap + 1) ? static_cast<uint32>(ServerIds[LastBeforeWrap + 1]) : 0u, NumWithSequenceZero));
	Check(TEXT("U-ACT-02.6"), OwnerIds.Num() == NumOwnerActions && OwnerIds[0] == 1 && OwnerIds[1] == 2 && OwnerIds[2] == 3,
		FString::Printf(TEXT("the ids an owning client makes count 1, 2, 3 without bit 15: %s"), *DescribeIds(OwnerIds)));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
