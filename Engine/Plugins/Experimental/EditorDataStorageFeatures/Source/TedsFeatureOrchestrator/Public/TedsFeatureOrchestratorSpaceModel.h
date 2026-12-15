// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ComputedSignal.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Framework/Docking/TabManager.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "TedsFeatureOrchestratorSpaces.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"
#include "WritableSignal.h"

#define UE_API TEDSFEATUREORCHESTRATOR_API

namespace UE::Editor::DataStorage::FeatureOrchestrator
{

/** What can be done to a Feature Space. Each of the model's operations does nothing unless the space's capabilities allow it. */
struct FFeatureSpaceCapabilities
{
	/** Whether Save can keep the user's arrangement of the space. */
	bool bCanSave = false;

	/** Where Save keeps it: User for a built-in, as its customization, and the space's own location otherwise. */
	EFeatureSpaceLocation SaveLocation = EFeatureSpaceLocation::User;

	/** Whether the space can be kept as a new space. */
	bool bCanSaveAs = false;

	/** Whether the space has an arrangement of the user's to discard. */
	bool bCanRevert = false;

	/**
	 * Whether Reset can go back to what the space came from: a customization is deleted, so its built-in shows; any other
	 * space takes its base's layout.
	 */
	bool bCanReset = false;

	/** The name of what Reset goes back to. */
	FText ResetToName;

	/** Whether the space can be renamed and deleted: only spaces other than built-ins and customizations. */
	bool bCanRenameAndDelete = false;

	/** Whether the space can be moved or copied to another location: any but a built-in. */
	bool bCanMoveAndCopy = false;

	/** Whether SetIcon can change the space's icon: only spaces other than built-ins and customizations. */
	bool bCanChangeIcon = false;

	UE_API bool operator==(const FFeatureSpaceCapabilities& Other) const;
};

/** A Feature Space as a space picker lists it. */
struct FFeatureSpaceSummary
{
	/** Unset in the summary of the active space when there is none. */
	FFeatureSpaceRef Ref;
	/** A customization's is its built-in's. */
	FText DisplayName;
	FText ToolTip;
	FSlateIcon Icon;

	/** Whether every tab the space requires is available, so it can be picked. */
	bool bAvailable = false;

	/** Whether this is a customization, shown in its built-in's place. */
	bool bCustomized = false;

	/** The name of the space it is based on, or empty. Customizations aren't said to be based on their built-in. */
	FText BasedOnName;

	/** Whether it is based on a space that isn't registered. */
	bool bBaseMissing = false;

	/** Whether the user arranged its tabs differently from its layout, and hasn't saved or reverted that. */
	bool bModified = false;

	/** Whether the user pinned it, so a picker shows it as one of its segments. A customization is pinned as its built-in. */
	bool bPinned = false;

	/** What can be done to it. */
	FFeatureSpaceCapabilities Capabilities;

	UE_API bool operator==(const FFeatureSpaceSummary& Other) const;
};

/**
 * Which spaces a picker shows as segments, one click away, as functions of the spaces listed and the user's pins. Pure,
 * so the rules can be tested without the model.
 */
namespace SpaceSegments
{
	/** The number of segments a picker shows when nothing says otherwise. */
	inline constexpr int32 DefaultSlots = 5;

	/**
	 * What a pin of the space names: a built-in, or a customization in its place, as the built-in, so the pin stays with
	 * whatever stands for the built-in; any other space as itself.
	 */
	UE_API FFeatureSpaceRef GetPinRef(const FFeatureSpaceSummary& Space);

	/**
	 * The available spaces the pins name, in pin order. A pin of a space that isn't listed, or isn't available, is skipped,
	 * and a space pinned twice is there once.
	 */
	UE_API TArray<FFeatureSpaceSummary> ResolvePins(const TArray<FFeatureSpaceSummary>& Listed, const TArray<FFeatureSpaceRef>& Pins);

	/**
	 * The segments, Slots of them at most (at least 1):
	 * - the pinned spaces first, in pin order, as many as there are slots;
	 * - then the listed spaces that aren't pinned, in listed order, in the slots left;
	 * - the active space, if it isn't one of them, in the last slot in place of what was there, for as long as it is active.
	 * Unavailable spaces are never segments; a pinned one keeps its pin, and is a segment again once it is available.
	 */
	UE_API TArray<FFeatureSpaceSummary> MakeSegments(const TArray<FFeatureSpaceSummary>& Listed, const TArray<FFeatureSpaceRef>& Pins, const FFeatureSpaceRef& Active, int32 Slots);
}

/**
 * The Feature Spaces of one orchestrator: the spaces registered, the one it shows, and how the user arranged each of them.
 *
 * The model is the only place that data is kept, in signals. Everything else about the spaces is computed from them, as
 * signals of their own: what a picker lists, with what can be done to each space, and the layout the orchestrator's tabs
 * should have. UI binds to those, so it follows the model without being told.
 */
class FFeatureSpaceModel
{
public:
	/**
	 * The spaces registered. A definition is never changed once registered, only replaced, so one that is held stays as it
	 * was whatever happens to the spaces after.
	 */
	using FSpaces = TArray<TSharedRef<const FFeatureSpaceDefinition>>;

	/** How the user arranged the tabs of the spaces they rearranged, until they save or revert it. */
	using FArrangements = TMap<FFeatureSpaceRef, TSharedPtr<FTabManager::FLayout>>;

	/** The spaces the user pinned, as GetPinRef names them, in the order they are shown. */
	using FPins = TArray<FFeatureSpaceRef>;

	/**
	 * @param InRegisteredTabIds The tabs registered with the orchestrator, which decide which spaces are available. Belongs
	 * to whoever keeps the tabs. Without one, no tab is registered.
	 * @param InPinnedSpaces The spaces the user pinned. Belongs to whoever keeps them, which may share them between models.
	 * Without one, the model keeps its own, which nothing saves.
	 * @param InSegmentSlots How many segments a picker shows. Without one, SpaceSegments::DefaultSlots.
	 */
	UE_API explicit FFeatureSpaceModel(
		const UE::Signals::TSignal<TSet<FName>>::FPtr& InRegisteredTabIds = nullptr,
		const UE::Signals::TWritableSignal<FPins>::FPtr& InPinnedSpaces = nullptr,
		const UE::Signals::TSignal<int32>::FPtr& InSegmentSlots = nullptr);

	UE_API ~FFeatureSpaceModel();

	FFeatureSpaceModel(const FFeatureSpaceModel&) = delete;
	FFeatureSpaceModel& operator=(const FFeatureSpaceModel&) = delete;

	/** The spaces registered, at every location, in registration order. */
	UE::Signals::TSignal<FSpaces>::FPtr GetSpaces() const { return Spaces; }

	/** The space shown. Unset when there is none. */
	UE::Signals::TSignal<FFeatureSpaceRef>::FPtr GetActiveSpace() const { return ActiveSpace; }

	UE::Signals::TSignal<FArrangements>::FPtr GetArrangements() const { return Arrangements; }

	/** Where the spaces the user saves are kept. Without one, nothing can be saved. */
	UE::Signals::TSignal<TSharedPtr<IFeatureSpaceStore>>::FPtr GetStore() const { return Store; }

	UE::Signals::TSignal<TSet<FName>>::FPtr GetRegisteredTabIds() const { return RegisteredTabIds; }

	/**
	 * The spaces the user pinned, in their order. A pin may name a space that isn't registered, or isn't available: it is
	 * kept, and skipped until the space is there.
	 */
	UE::Signals::TSignal<FPins>::FPtr GetPinnedSpaces() const { return PinnedSpaces; }

	UE::Signals::TSignal<int32>::FPtr GetSegmentSlots() const { return SegmentSlots; }

	/** Offer a space, replacing the one with its ID at its location. */
	UE_API void RegisterSpace(FFeatureSpaceDefinition Definition);

	/**
	 * Withdraw a space. If it is the active one, its built-in or customization takes over if it has one, with the user's
	 * arrangement. Otherwise there is no active space until one is started in.
	 */
	UE_API void UnregisterSpace(FName SpaceId, EFeatureSpaceLocation Location = EFeatureSpaceLocation::BuiltIn);

	/**
	 * Sets the store for user-saved spaces and registers its spaces, replacing any from a previous store. Re-syncs
	 * when the store reports a change.
	 */
	UE_API void SetStore(const TSharedPtr<IFeatureSpaceStore>& InStore);

	/**
	 * Record how the user just arranged the tabs of the active space, from the live layout. A tab that is only closed
	 * because it isn't registered, or because it is contextual, keeps the state the space gave it.
	 */
	UE_API void SetActiveArrangement(const FTabManager::FLayout& LiveLayout);

	/** Make the best available space the active one, if there is no active space. @see GetBestAvailableSpace */
	UE_API void StartInBestSpace();

	/** The definition of the active space, or null when there is none. */
	UE::Signals::TSignal<TSharedPtr<const FFeatureSpaceDefinition>>::FPtr GetActiveDefinition() const { return ActiveDefinition; }

	/** Built-ins, or their customizations in their place, in the order registered; then every other space. */
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr GetListedSpaces() const { return ListedSpaces; }

	/** The active space as a picker shows it. Its Ref is unset when there is none. */
	UE::Signals::TSignal<FFeatureSpaceSummary>::FPtr GetActiveSummary() const { return ActiveSummary; }

	/** The pinned spaces that are listed and available, in pin order. @see SpaceSegments::ResolvePins */
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr GetPinnedListedSpaces() const { return PinnedListedSpaces; }

	/** The spaces a picker shows as segments, in their order. @see SpaceSegments::MakeSegments */
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr GetSegmentSpaces() const { return SegmentSpaces; }

	/**
	 * The space to start in: the available built-in with the highest priority, the first registered among equals, or its
	 * customization in its place. Another space only when no built-in is available. Unset when no space is available.
	 */
	UE::Signals::TSignal<FFeatureSpaceRef>::FPtr GetBestAvailableSpace() const { return BestAvailableSpace; }

	/**
	 * The layout the tabs should have: the user's arrangement of the active space, or its own layout without one, with the
	 * tabs that aren't registered, and the contextual ones, closed where they are. Null without an active space.
	 */
	UE::Signals::TSignal<TSharedPtr<FTabManager::FLayout>>::FPtr GetLayoutToApply() const { return LayoutToApply; }

	/** Show a space. It must be available. */
	UE_API void Select(const FFeatureSpaceRef& Space);

	/** Discard the user's arrangement of the space. */
	UE_API void Revert(const FFeatureSpaceRef& Space);

	/** Keep the user's arrangement as the space. A built-in is kept as its customization, which takes its place. */
	UE_API void Save(const FFeatureSpaceRef& Space);

	/**
	 * Keep the space, as the user arranged it, as a new space based on it. The arrangement goes with the new space, which
	 * becomes the active one if the space was.
	 */
	UE_API void SaveAs(const FFeatureSpaceRef& Space, const FText& Name, EFeatureSpaceLocation Location);

	UE_API void Reset(const FFeatureSpaceRef& Space);
	UE_API void Rename(const FFeatureSpaceRef& Space, const FText& Name);

	/** Keep the space with another icon. An unset icon shows the icon of what the space is based on. */
	UE_API void SetIcon(const FFeatureSpaceRef& Space, const FSlateIcon& Icon);

	/** The icons the host offers for SetIcon, besides those of the spaces. */
	const TArray<FSlateIcon>& GetIconChoices() const { return IconChoices; }
	void SetIconChoices(TArray<FSlateIcon> InIconChoices) { IconChoices = MoveTemp(InIconChoices); }

	/** The icons a space picker offers for SetIcon: the icon choices, then the icon of each registered space that isn't one of them, in registration order. */
	UE_API TArray<FSlateIcon> GetOfferedIcons() const;

	/** Delete the space. If it was the active one, there is no active space until one is started in. */
	UE_API void Delete(const FFeatureSpaceRef& Space);

	/** Keep the space at another location instead. It stays the active space if it was. */
	UE_API void Move(const FFeatureSpaceRef& Space, EFeatureSpaceLocation Location);

	/** Keep a copy of the space at a location, as a space of its own. */
	UE_API void Copy(const FFeatureSpaceRef& Space, EFeatureSpaceLocation Location);

	/** Pin a listed space after the others, so a picker shows it as a segment. A built-in or its customization is pinned as the built-in. */
	UE_API void Pin(const FFeatureSpaceRef& Space);

	/** Unpin a space, given as listed or as its pin names it. */
	UE_API void Unpin(const FFeatureSpaceRef& Space);

	/** Move a pinned space to another place among the pins, clamped to them. */
	UE_API void MovePin(const FFeatureSpaceRef& Space, int32 NewIndex);

private:
	void ModifySpaces(TFunctionRef<void(FSpaces&)> Modify);
	void SetActiveSpace(const FFeatureSpaceRef& Ref);
	void SetArrangement(const FFeatureSpaceRef& Ref, const TSharedRef<FTabManager::FLayout>& Layout);
	void RemoveArrangement(const FFeatureSpaceRef& Ref);

	/** Gives the arrangement of one space to another that has none, as when one comes to stand for the other. */
	void MoveArrangement(const FFeatureSpaceRef& From, const FFeatureSpaceRef& To);

	/** What can be done to the space now, if it is listed. */
	FFeatureSpaceCapabilities GetCapabilities(const FFeatureSpaceRef& Ref) const;

	/** Moves the active space on to what now stands for it, when it was customized, or went. */
	void ReconcileActiveSpace();

	/** Writes the space through the store. @returns whether it was kept. */
	bool KeepSpace(const FFeatureSpaceDefinition& Space);

	/** Deletes the space through the store, and takes it from the spaces. Doesn't move the active space on. @returns whether it was deleted. */
	bool ForgetSpace(const FFeatureSpaceRef& Ref);

	/** Registers the store's spaces and unregisters stored spaces that are gone. */
	void SyncStoredSpaces();

	void UnsubscribeFromStore();

	/** What a pin of the space names, whether it is given as listed or as a pin names it. Unset when it is neither. */
	FFeatureSpaceRef FindPinRef(const FFeatureSpaceRef& Ref) const;

	void SetPins(FPins NewPins);

	UE::Signals::TWritableSignal<FSpaces>::FPtr Spaces;
	UE::Signals::TWritableSignal<FFeatureSpaceRef>::FPtr ActiveSpace;
	UE::Signals::TWritableSignal<FArrangements>::FPtr Arrangements;
	UE::Signals::TWritableSignal<TSharedPtr<IFeatureSpaceStore>>::FPtr Store;
	UE::Signals::TSignal<TSet<FName>>::FPtr RegisteredTabIds;
	UE::Signals::TWritableSignal<FPins>::FPtr PinnedSpaces;
	UE::Signals::TSignal<int32>::FPtr SegmentSlots;

	/** Spaces registered from the store. */
	TArray<FFeatureSpaceRef> StoredSpaces;

	TArray<FSlateIcon> IconChoices;

	TWeakPtr<IFeatureSpaceStore> SubscribedStore;
	FDelegateHandle StoreChangedHandle;

	UE::Signals::TSignal<TSharedPtr<const FFeatureSpaceDefinition>>::FPtr ActiveDefinition;
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr ListedSpaces;
	UE::Signals::TSignal<FFeatureSpaceSummary>::FPtr ActiveSummary;
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr PinnedListedSpaces;
	UE::Signals::TSignal<TArray<FFeatureSpaceSummary>>::FPtr SegmentSpaces;
	UE::Signals::TSignal<FFeatureSpaceRef>::FPtr BestAvailableSpace;
	UE::Signals::TSignal<TSharedPtr<FTabManager::FLayout>>::FPtr LayoutToApply;
};

}

#undef UE_API
