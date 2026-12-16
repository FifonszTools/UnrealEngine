// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Misc/Optional.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"

class IEnhancedInputSubsystemInterface;
class UEnhancedInputLocalPlayerSubsystem;
class UEnhancedPlayerInput;
class UInputMappingContext;
class UVerseReplicatedInputDataComponent;

/**
 * Client-side bookkeeping of a UVerseReplicatedInputDataComponent for the Verse-held IMCs it applies in the local player's
 * Enhanced Input subsystem: where native code applies them too, so that Verse can hand them back, and the changes Verse is
 * making to them, so that the subsystem's broadcasts can be told apart from native code's.
 */
struct FVerseInputClientMappingState
{
	explicit FVerseInputClientMappingState(UVerseReplicatedInputDataComponent& InComponent);

	struct FNativeMappingState
	{
		int32 Priority = 0;
		/** Native code's registrations of a counted IMC; INDEX_NONE until a move counts them. */
		int32 Registrations = INDEX_NONE;
	};

	struct FChangingMapping
	{
		const UInputMappingContext* Mapping = nullptr;
		/** The priority Verse's registrations of Mapping are applied at, at this point of the change. */
		int32 VersePriority = 0;
		/** The registrations a move has taken out of Enhanced Input so far, to add back. */
		int32 TakenOutRegistrations = 0;
		/** Mapping was unapplied after the latest call on it that this component heard of. */
		bool bUnapplied = false;
	};

	/** Marks InputMapping as one Verse is changing in Enhanced Input, for as long as the scope lives. */
	struct FChangingMappingScope
	{
		FChangingMappingScope(FVerseInputClientMappingState& InState, const UInputMappingContext* InputMapping, int32 VersePriority);
		~FChangingMappingScope();

		void SetVersePriority(int32 VersePriority);

		/** Called before each removal of a move, whose broadcast listeners can hear with the registration already out. */
		void TakeOutRegistration();

	private:
		FVerseInputClientMappingState& State;
		const int32 Index;
	};

	struct FVerseMappingCall
	{
		const UInputMappingContext* Mapping = nullptr;
		bool bAdd = false;
		bool bBroadcastSeen = false;
	};

	struct FNativeMappingChange
	{
		/** Native code's adds minus its removals. */
		int32 Registrations = 0;
		/** Native code's removals that found nothing to remove, as Verse's change had the IMC unapplied. */
		int32 NoOpRemovals = 0;
		/** The priority native code's latest add set, when it set one. */
		TOptional<int32> Priority;
		/** Native code's latest call left an untracked IMC unapplied. */
		bool bRemoved = false;
	};

	/**
	 * Moves an applied Verse mapping to Priority, keeping its Enhanced Input registration count. Key mappings that keep their
	 * winner keep their trigger state, with one exception: a move that reorders a chorded mapping against a plain one on the
	 * same key resets the plain mapping's trigger state.
	 */
	void RepositionInputMapping(const UInputMappingContext* InputMapping, int32 Priority);

	/** RepositionInputMapping's move, on the given subsystem whether or not input is locally available. */
	void MoveMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping, int32 Priority);

	/**
	 * After Verse's Enhanced Input calls on InputMapping, applies what listeners changed meanwhile about Verse's hold on it:
	 * a release, an add, or a move.
	 */
	void ApplyListenerChanges(const UInputMappingContext* InputMapping, bool bVerseHeldBefore);

	/** Verse's own Enhanced Input calls on an IMC it is changing, whose broadcasts are told apart from native code's. */
	void AddVerseMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping, int32 Priority);
	void RemoveVerseMappingContext(IEnhancedInputSubsystemInterface& Subsystem, const UInputMappingContext* InputMapping);

	/** Listens to Subsystem's mapping context broadcasts, which tell what native code does to the IMCs Verse holds. */
	void ObserveInputSubsystem(UEnhancedInputLocalPlayerSubsystem& Subsystem);
	void StopObservingInputSubsystem();

	/** Another component of the same local player that applied InputMapping for its own Verse code, if any. */
	UVerseReplicatedInputDataComponent* FindOtherVerseHolder(const UInputMappingContext* InputMapping) const;

	/**
	 * The priority InputMapping goes back to while this component's Verse code holds it without a place in the registration
	 * stack: another holder's stack or unstacked priority, else native code's, else the one this component applied it at, else the default.
	 */
	int32 GetUnstackedPriority(const UInputMappingContext* InputMapping) const;

	/** The innermost ChangingMappings entry for InputMapping, if Verse is changing it. */
	const FChangingMapping* FindChangingMapping(const UInputMappingContext* InputMapping) const;
	FChangingMapping* FindChangingMapping(const UInputMappingContext* InputMapping);

	/** Native code added MappingContext; an untracked add sets the native priority of an IMC Verse holds, a counted one adds a registration. */
	void OnSubsystemMappingContextAdded(const UInputMappingContext* MappingContext);

	/** Native code removed MappingContext; when it holds no registration of it any more, there is no native priority to return to. */
	void OnSubsystemMappingContextRemoved(const UInputMappingContext* MappingContext);

	/**
	 * Where native code applies each Verse-held IMC that it applies too, for the IMC to return to when Verse releases it.
	 * Taken when Verse applies an IMC that is already applied, and kept current from the subsystem's broadcasts: an untracked
	 * add sets the priority, and the entry goes once native code holds no registration. A counted add sets no priority, since
	 * Enhanced Input keeps the one the IMC is applied at.
	 */
	TMap<TObjectKey<UInputMappingContext>, FNativeMappingState> NativeMappings;

	/** The IMCs Verse applied in InputSubsystem. A Verse-held IMC can be missing: Verse applies nothing before the owning controller is known. */
	TSet<TObjectKey<UInputMappingContext>> AppliedMappings;

	/**
	 * The priority Verse applied each IMC at when it applied it with no registration stack priority and native code did not
	 * apply it, for the IMC to return to when it loses its place in the stack.
	 */
	TMap<TObjectKey<UInputMappingContext>, int32> UnstackedPriorities;

	/** The local player's subsystem that AppliedMappings and NativeMappings describe, whose broadcasts keep NativeMappings current. */
	TWeakObjectPtr<UEnhancedInputLocalPlayerSubsystem> InputSubsystem;

	/** The controller's PlayerInput that InputSubsystem applies IMCs to, which holds their registrations. A new controller brings a new one. */
	TWeakObjectPtr<UEnhancedPlayerInput> PlayerInput;

	/**
	 * The IMCs Verse is changing in Enhanced Input, innermost last. A listener's change to one of them waits for Verse's calls
	 * to end, so that those calls never nest, and so does native code's.
	 */
	TArray<FChangingMapping, TInlineAllocator<2>> ChangingMappings;

	/**
	 * Verse's Enhanced Input call in progress. Each call broadcasts once; any other broadcast for its IMC while it runs is
	 * native code's, made by a listener.
	 */
	FVerseMappingCall VerseMappingCall;

	/**
	 * What native code did to each IMC while Verse changed it: Verse's later calls in the same change can undo it in Enhanced
	 * Input, so it is read when it happens and applied to NativeMappings once the change ends.
	 */
	TMap<TObjectKey<UInputMappingContext>, FNativeMappingChange> DeferredNativeChanges;

	/** The priority a listener moved a Verse mapping to while Verse was changing it in Enhanced Input. */
	TMap<TObjectKey<UInputMappingContext>, int32> DeferredRepositions;

	/**
	 * The IMCs this client released when their plugin unmounted. A server that has not seen the unmount yet can still send
	 * them; they are ignored by identity, since a remount loads new objects at the same paths. Each unmount drops the entries
	 * whose object is gone, and each mount the entries under its path: an IMC that outlived the unmount is the asset again.
	 */
	TSet<FObjectKey> ReleasedMappings;

private:
	/** Whether this broadcast for MappingContext is the one Verse's call in progress makes. */
	bool IsVerseBroadcast(const UInputMappingContext* MappingContext, bool bAdded);

	/** Records native code's add or removal of an IMC Verse is changing, for ApplyNativeChanges. */
	void RecordNativeChange(const UInputMappingContext* MappingContext, bool bAdded, int32 VersePriority, int32 TakenOutRegistrations, bool bWasUnapplied);

	/**
	 * When Verse's change of InputMapping ends, updates NativeMappings with what native code did to it meanwhile, and so does
	 * every other component of the same local player, which took none of those calls for native code's. As outside a change,
	 * a native untracked add keeps the priority it set until Verse next moves the IMC.
	 */
	void ApplyNativeChanges(const UInputMappingContext* InputMapping);

	/** ApplyNativeChanges' update of this component's NativeMappings with Change. */
	void ApplyNativeChange(const UInputMappingContext* InputMapping, const FNativeMappingChange& Change);

	/** Whether another component of the same local player is making Verse's Enhanced Input calls on MappingContext. */
	bool IsOtherComponentChanging(const UInputMappingContext* MappingContext) const;

	/** How many other components of the same local player applied InputMapping for their own Verse code. */
	int32 CountOtherVerseHolders(const UInputMappingContext* InputMapping) const;

	/** A subsystem broadcast for an IMC Verse is changing; records native code's call and the IMC's state after it. */
	void OnChangingMappingBroadcast(FChangingMapping& Changing, bool bAdded, bool bNativeCall);

	UVerseReplicatedInputDataComponent& Component;
};
