// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ActorEditorContextState.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "EditorSubsystem.h"
#include "IActorEditorContextClient.h"
#include "Internationalization/Text.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "StreamingFiltersEditorSubsystem.generated.h"

#define UE_API STREAMINGFILTERSEDITOR_API

class FTransactionObjectEvent;
class UClass;
class UWorld;
struct FPropertyChangedEvent;
namespace verse
{
	class component;
	class entity;
	class streaming_component;
}

/** What a streaming filter class is, for display. */
enum class EStreamingFilterKind : uint8
{
	/** A data layer whose state gameplay sets (gameplay_data_layer). */
	GameplayDataLayer,
	/** A data layer whose state is the max of a list of layers (any_data_layer). */
	AnyDataLayer,
	/** A data layer whose state is the min of a list of layers (all_data_layer). */
	AllDataLayer,
	/** A data layer whose state its Verse code computes. */
	ComputedDataLayer,
	/** A streaming filter that is not a data layer: whoever defines it sets its state. */
	Other,
};

/** The state of a filter in a play session, for display. */
enum class EStreamingFilterRuntimeState : uint8
{
	/** Not in a play session. */
	None,
	/** A data layer while the data layer runtime does not run (SceneGraph.DataLayers.Enabled off, or a client world). */
	Inactive,
	/** Data layer states. */
	Unloaded,
	Loaded,
	Activated,
	/** Entity streaming filter states, for filters that are not data layers. */
	Excluded,
	LoadOnly,
	Included,
};

/** The states a gameplay data layer can be set to. */
enum class EGameplayDataLayerState : uint8
{
	Unloaded,
	Loaded,
	Activated,
};

/** The current streaming filters of a saved Actor Editor Context, by filter path so Verse recompiles keep them. */
UCLASS(MinimalAPI)
class UActorEditorContextStreamingFiltersState : public UActorEditorContextClientState
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Streaming Filters")
	TArray<FString> FilterPaths;
};

/**
 * Editor model of the Scene Graph streaming filters: which concrete streaming_filter classes exist, which entities of the
 * editor world list them in their streaming_component, and the editor-only visibility of each filter.
 * The Streaming Filters outliner is a view on it, and every edit it makes goes through here.
 * It is also an Actor Editor Context client, as the data layer editor is: entities created in the editor world are added
 * to the current filters, and the viewport's Actor Editor Context panel lists them.
 */
UCLASS(MinimalAPI)
class UStreamingFiltersEditorSubsystem : public UEditorSubsystem, public IActorEditorContextClient
{
	GENERATED_BODY()

public:
	/** An entity with the filter of the outliner row it was picked from. */
	using FEntityFilterPair = TPair<verse::entity*, UClass*>;

	static UE_API UStreamingFiltersEditorSubsystem* Get();

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void Deinitialize() override;

	/** Every concrete streaming_filter class currently loaded, sorted by display name. Cached for the frame. */
	UE_API TConstArrayView<UClass*> GetFilterClasses() const;

	static UE_API EStreamingFilterKind GetFilterKind(const UClass* FilterClass);

	/** The short Verse name of a filter class (dark_world_layer), or its class name when it has no Verse path. */
	static UE_API FString GetFilterDisplayName(const UClass* FilterClass);

	/** The Verse path of a filter class, or its path name when it has no Verse path. */
	static UE_API FString GetFilterPath(const UClass* FilterClass);

	/** The layers an any_data_layer or all_data_layer lists, read from its default object. Empty for other filters. */
	static UE_API TArray<UClass*> GetMemberLayers(const UClass* FilterClass);

	/** The world the editor shows: the editor world, never a play world. */
	UE_API UWorld* GetEditorWorld() const;

	/** Calls Callback for each entity of World that lists at least one filter in its own streaming_component. */
	UE_API void ForEachFilteredEntity(UWorld* World, TFunctionRef<void(verse::entity& Entity, TConstArrayView<UClass*> Filters)> Callback) const;

	/** How many entities of the editor world list FilterClass in their own streaming_component. Cached until the filters change. */
	UE_API int32 GetFilterEntityCount(const UClass* FilterClass) const;

	/** The filter classes an entity lists in its own streaming_component (not those of its ancestors). */
	static UE_API TArray<UClass*> GetEntityFilters(const verse::entity& Entity);

	/**
	 * Whether the user may change the filters of an entity: an entity placed in a level, not a class default or archetype,
	 * and not a member of a prefab instance (its filters come from the prefab).
	 */
	static UE_API bool CanEditEntityFilters(const verse::entity& Entity);

	/**
	 * Adds the filters to each entity's streaming_component, creating the component when the entity has none.
	 * Entities that cannot be edited and filters an entity already lists are skipped. One transaction, none when nothing
	 * changes. Returns whether anything changed.
	 */
	UE_API bool AddFiltersToEntities(TConstArrayView<verse::entity*> Entities, TConstArrayView<UClass*> Filters);

	/** Removes the filters from each entity's streaming_component. The component itself is kept. One transaction. */
	UE_API bool RemoveFiltersFromEntities(TConstArrayView<verse::entity*> Entities, TConstArrayView<UClass*> Filters);

	/** Removes each pair's filter from its entity, in one transaction (the outliner's delete of entity rows). */
	UE_API bool RemoveEntityFilterPairs(TConstArrayView<FEntityFilterPair> Pairs);

	/** Replaces each pair's filter with ToFilter in its entity's list, in one transaction (Alt+drag of entity rows). */
	UE_API bool MoveEntityFilterPairs(TConstArrayView<FEntityFilterPair> Pairs, UClass* ToFilter);

	/** The entities selected in the level editor. Cached for the frame. */
	UE_API TConstArrayView<verse::entity*> GetSelectedEntities() const;

	/** Whether every selected entity can be edited, and at least one is selected. */
	UE_API bool CanEditSelectedEntities() const;

	/** Selects (or deselects) the entities of the editor world that list one of the filters directly. */
	UE_API void SelectEntitiesInFilters(TConstArrayView<UClass*> Filters, bool bSelect, bool bClearSelectionFirst);

	/** Replaces the level editor selection with these entities. */
	UE_API void SetSelectedEntities(TConstArrayView<verse::entity*> Entities);

	/** Whether a selected entity lists FilterClass directly. */
	UE_API bool DoesFilterContainSelectedEntities(const UClass* FilterClass) const;

	UE_API bool IsFilterVisible(const UClass* FilterClass) const;
	UE_API void SetFiltersVisible(TConstArrayView<UClass*> FilterClasses, bool bVisible);
	UE_API void MakeAllFiltersVisible();
	UE_API bool AreAllFiltersVisible() const;

	/**
	 * The state of a filter in a play world: the data layer state for data layers and the entity streaming filter state
	 * for other filters. Data layer states come from the one data layer runtime of the process, whichever play world is given.
	 */
	UE_API EStreamingFilterRuntimeState GetRuntimeState(const UClass* FilterClass, const UWorld* PlayWorld) const;

	/** GetRuntimeState as display text. Empty outside play. */
	static UE_API FText GetRuntimeStateText(EStreamingFilterRuntimeState State);

	/**
	 * Finds the .verse file and line that declare a filter class, in the plugin whose Verse path holds the class: its
	 * content first, then the Verse files of its modules (native classes). Text search: a declaration is a line that starts
	 * with the class name, optional specifiers and ":= class". Cached until the filters change.
	 */
	UE_API bool FindFilterVerseSource(const UClass* FilterClass, FString& OutFilePath, int32& OutLine) const;

	/** Whether Open Verse Class can open the class: in the current Verse project, or through FindFilterVerseSource. */
	UE_API bool CanOpenFilterVerseClass(const UClass* FilterClass) const;

	/** Opens the Verse code that declares a filter class in the Verse editor (VS Code), at its declaration. */
	UE_API void OpenFilterVerseClass(const UClass* FilterClass) const;

	/**
	 * Whether FilterClass is a current filter. Entities created in the editor world (placed, duplicated, pasted, new
	 * children) are added to the current filters, except those an ancestor already lists. Editor state for the editor
	 * world: not saved, not undoable, cleared when another world opens.
	 */
	UE_API bool IsFilterCurrent(const UClass* FilterClass) const;

	/** The current filter classes, in the order they were made current. */
	UE_API TArray<UClass*> GetCurrentFilters() const;

	UE_API bool HasCurrentFilters() const;
	UE_API void AddCurrentFilters(TConstArrayView<UClass*> FilterClasses);
	UE_API void RemoveCurrentFilters(TConstArrayView<UClass*> FilterClasses);
	UE_API void ClearCurrentFilters();

	//~ Begin IActorEditorContextClient
	UE_API virtual void OnExecuteActorEditorContextAction(UWorld* InWorld, const EActorEditorContextAction& InType, AActor* InActor = nullptr) override;
	UE_API virtual void CaptureActorEditorContextState(UWorld* InWorld, UActorEditorContextStateCollection* InStateCollection) const override;
	UE_API virtual void RestoreActorEditorContextState(UWorld* InWorld, const UActorEditorContextStateCollection* InStateCollection) override;
	UE_API virtual bool GetActorEditorContextDisplayInfo(UWorld* InWorld, FActorEditorContextClientDisplayInfo& OutDiplayInfo) const override;
	UE_API virtual bool CanResetContext(UWorld* InWorld) const override;
	UE_API virtual TSharedRef<SWidget> GetActorEditorContextWidget(UWorld* InWorld) const override;
	virtual FOnActorEditorContextClientChanged& GetOnActorEditorContextClientChanged() override
	{
		return ActorEditorContextClientChanged;
	}
	//~ End IActorEditorContextClient

	/** Whether FilterClass is a gameplay_data_layer, the only filters whose state can be set from the editor. */
	static UE_API bool IsGameplayDataLayer(const UClass* FilterClass);

	/** Sets the state of a gameplay data layer in the running play session. Runtime state: not undoable. */
	UE_API void SetGameplayDataLayerState(UClass* FilterClass, EGameplayDataLayerState State);

	/** Broadcast (at most once per frame) when the filters, the entities that list them or their visibility change. */
	FSimpleMulticastDelegate& OnFiltersChanged()
	{
		return FiltersChangedEvent;
	}

private:
	enum class EFiltersEdit : uint8
	{
		Add,
		Remove,
	};

	/** Applies an edit to the entity's list, without a transaction. Returns whether the list changed. */
	static bool EditEntityFilters(verse::entity& Entity, TConstArrayView<UClass*> Filters, EFiltersEdit Edit);

	/**
	 * Edits Filters of a streaming_component in place through its property (TVal has no setter), with edit notifications
	 * so Scene Graph and undo see it. Entries the edit does not touch, empty ones included, are kept.
	 */
	static bool EditComponentFilters(verse::streaming_component& Component, TConstArrayView<UClass*> Filters, EFiltersEdit Edit);

	/** Visibility and listeners catch up at the next tick, once per frame however many edits happened. */
	void RequestRefresh();
	void OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event);
	void OnObjectTransacted(UObject* Object, const FTransactionObjectEvent& Event);
	void OnObjectsReinstanced(const TMap<UObject*, UObject*>& OldToNewObjects);
	void OnMapChange(uint32 MapChangeFlags);
	void OnEntityCreated(verse::entity* Entity);

	/** Replaces the current filters and tells the Actor Editor Context, when they change. */
	void SetCurrentFilterPaths(TArray<FString>&& FilterPaths);

	/**
	 * Hides the components of the entities whose every listed filter is hidden, with their descendants (entity streaming
	 * never loads a child without its parent), and shows the components this subsystem hid that no longer need to be.
	 * Component rows are written instead of the entity row so the entity's own visibility, and components the user hid,
	 * are left alone; a component the user shows again is no longer tracked, so the user always has the last word.
	 */
	void ApplyVisibility();

	/** Hidden filters, by filter path so a Verse recompile that replaces the class keeps the choice. Not saved. */
	TSet<FString> HiddenFilterPaths;
	TSet<TWeakObjectPtr<verse::component>> ComponentsHiddenByFilters;
	TWeakObjectPtr<UWorld> VisibilityWorld;

	mutable TArray<UClass*> CachedFilterClasses;
	mutable uint64 CachedFilterClassesFrame = MAX_uint64;
	mutable TArray<verse::entity*> CachedSelectedEntities;
	mutable uint64 CachedSelectedEntitiesFrame = MAX_uint64;

	mutable TMap<TObjectKey<UClass>, int32> CachedEntityCounts;
	mutable bool bEntityCountsCached = false;

	/** The current filters by filter path, so a Verse recompile that replaces the class keeps them. */
	TArray<FString> CurrentFilterPaths;
	/** Actor Editor Context pushes (sub-level editing, for example) save the current filters here until the pop. */
	TArray<TArray<FString>> CurrentFilterPathStack;
	TWeakObjectPtr<UWorld> CurrentFiltersWorld;
	FOnActorEditorContextClientChanged ActorEditorContextClientChanged;
	FDelegateHandle EntityCreatedHandle;

	/** FindFilterVerseSource results by filter path, misses included (empty file path). */
	mutable TMap<FString, TPair<FString, int32>> CachedVerseSources;

	FSimpleMulticastDelegate FiltersChangedEvent;
	FTSTicker::FDelegateHandle PendingRefreshHandle;
	FDelegateHandle ObjectPropertyChangedHandle;
	FDelegateHandle ObjectTransactedHandle;
	FDelegateHandle ObjectsReinstancedHandle;
	FDelegateHandle MapChangeHandle;
};

#undef UE_API
