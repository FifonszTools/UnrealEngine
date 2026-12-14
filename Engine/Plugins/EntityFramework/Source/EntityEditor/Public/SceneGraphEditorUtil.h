// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "DataStorage/Handles.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Containers/Array.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Settings/LevelEditorMiscSettings.h"
#include "Templates/Function.h" // TFunctionRef
#include "Templates/SubclassOf.h"
#include "Templates/ValueOrError.h"
#include "UObject/OverridableManager.h"
#include "UObject/PropertyVisitor.h"

class AEntityProxyActor;
struct FTypedElementSelectionOptions;
class ULevel;
class UStaticMesh;
class UTypedElementSelectionSet;
class ULevelEditorContextMenuContext;
class UTypedElementCommonActions;

namespace verse
{
	class entity;
	class level_entity;
	class mesh_component;
}

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
} // namespace UE::Editor::DataStorage

// TODO: This is a place to put scene graph and entity helper functions that require editor module dependencies.
// If a helper function does not require editor module dependencies, then it should probably go in SceneGraphUtil
// so that it can be someday used at runtime.

// Note: most of the below utility functions should not issue undo/redo transactions themselves (or else have it
// be optional with default set to false), to allow them to be easier composed and/or to be called from inside 
// an undo/redo transaction.

namespace UE::SceneGraphEditorUtil
{
	/**
	 * Returns the raw Verse identifier for a class as FText. Preserves underscores instead of converting them to spaces the way
	 * UClass::GetDisplayNameText() does. Pass the UClass when one is available: Verse-compiled classes carry a "DisplayName" metadata
	 * set by the Solaris compiler that takes precedence over the FName-with-_C-stripped fallback.
	 */
	ENTITYEDITOR_API FText GetVerseClassDisplayNameText(FName ClassFName, const UClass* OptionalClass = nullptr);

	/**
	 * Convenience overload that pulls the FName from the class. Returns FText::GetEmpty() when Class is null.
	 */
	ENTITYEDITOR_API FText GetVerseClassDisplayNameText(const UClass* Class);

	/** Level entities are internal objects with a fixed name, so creators should see the level's name instead. */
	ENTITYEDITOR_API FText GetLevelEntityDisplayNameText(TNotNull<const verse::level_entity*> LevelEntity);

	/**
	 * Given a TEDS row handle, gives back an entity, or nullptr if the handle is invalid or doesn't correspond
	 * to an entity.
	 */
	verse::entity* GetEntityFromTEDSRowHandle(const UE::Editor::DataStorage::ICoreProvider* Storage, UE::Editor::DataStorage::RowHandle RowHandle);

	/**
	 * Returns a pointer to the Entity for Object if it exists, else it returns nullptr
	 *
	 * @param Registry the UTypedElementRegistry* that will hold the mapping from the UObject to the Entity
	 * @param Object the UObject* for which the Entity will be returned    
	 */
	verse::entity* CastToEntity(const UObject* Object);

	ENTITYEDITOR_API bool IsEntitySelectedInTEDS(TNotNull<const verse::entity*> Entity, const FName& SelectionSet = FName());

	/**
	 * Run a function on each entity selected in TEDS.
	 * 
	 * @return true if successful
	 */
	ENTITYEDITOR_API bool ForEachSelectedEntityInTEDS(TFunctionRef<void(TNotNull<verse::entity*> Entity)> Callback, const FName& SelectionSet = FName());
	
	/**
	 * Same as the other overload, but also passes in the row handle of the entity.
	 * 
	 * @return true if successful
	 */
	ENTITYEDITOR_API bool ForEachSelectedEntityInTEDS(TFunctionRef<void(TNotNull<verse::entity*> Entity, UE::Editor::DataStorage::RowHandle RowHandle)> Callback, const FName& SelectionSet = FName());
	
	/**
	 * Check if at least one entity is selected in TEDS.
	 */
	ENTITYEDITOR_API bool IsSomeEntitySelectedInTEDS(const FName& SelectionSet = FName());

	/**
	 * Check if at least one non entity is selected in TEDS
	 */
	ENTITYEDITOR_API bool IsSomeNonEntitySelectedInTEDS(const FName& SelectionSet = FName());

	/**
	 * Check if at least one object that is not an entity and not a component is selected in TEDS
	 */
	ENTITYEDITOR_API bool IsSomeNonEntityOrComponentSelectedInTEDS(const FName& SelectionSet = FName());

	/**
	 * Create a prefab from the given entity (if possible)
	 * 
	 * The _UIAction postfix refers to the fact that this is meant to be UI triggered, as it pops up a window for
	 * user to pick the destination. Programmatic creation can go through the method in SceneGraphUtil.
	 * 
	 * @param InitialPath If present, initializes the path in the popup to the given path.
	 */
	ENTITYEDITOR_API void CreatePrefabFromEntity_UIAction(TNotNull<verse::entity*> Entity, const FString* InitialPath = nullptr);

	/**
	 * Create a prefab from the given entities (if possible) and replace entities with the prefab instance.
	 *
	 * The _UIAction postfix refers to the fact that this is meant to be UI triggered, as it pops up a window for
	 * user to pick the destination. Programmatic creation can go through the method in SceneGraphUtil.
	 *
	 * @param InitialPath If present, initializes the path in the popup to the given path.
	 */
	ENTITYEDITOR_API void CreatePrefabFromEntities_UIAction(TArrayView<const TNotNull<verse::entity*>> Entities, const FString* InitialPath = nullptr);


	/**
	 * Create a new Prefab subclass from the given Prefab
	 * @param InitialPath If present, initializes the path in the popup to the given path.
	 */
	ENTITYEDITOR_API void CreatePrefabSubclass(const UBlueprint* Prefab, const FString* InitialPath = nullptr);

	struct FOverrideDesc
	{
		TWeakObjectPtr<UObject>	Object;
		const FProperty* Property;
		EOverriddenPropertyOperation Operation;
		TWeakObjectPtr<UObject>	SubObject;
	};

	enum class EOverrideDescsOptions : uint8
	{
		None = 0,
		IncludeOwnedSubObjects = 1 << 0,
		EditablesOnly = 1 << 1,
		MostDerivedOnly = 1 << 2,
	};
	ENUM_CLASS_FLAGS(EOverrideDescsOptions)

	/**
	 * Collects override descriptors for a single property on an object, walking the full archetype chain.
	 * For array and map properties containing instanced sub-objects, also emits Add/Remove descriptors
	 * for elements that differ from the archetype.
	 *
	 * @param InInstance        The object instance to inspect.
	 * @param InPropertyPath    Full property path from InInstance's class root to the property being
	 *                          queried, as produced by the property visitor (Context.Path). Must not
	 *                          be empty. The path is used to correctly navigate the overridable node
	 *                          hierarchy for properties nested inside struct members.
	 * @param InOptions         Bitmask of EOverrideDescsOptions flags (e.g. EditablesOnly).
	 * @param OutOverridesDescs Receives one descriptor per override found in the archetype chain.
	 */
	ENTITYEDITOR_API void GetOverrideDescriptorsForProperty(TNonNullPtr<UObject> InInstance, TArrayView<const FPropertyVisitorInfo> InPropertyPath, EOverrideDescsOptions InOptions, TArray<FOverrideDesc>& OutOverridesDescs);

	/**
	 * Collects override descriptors for all properties on an object, recursing into instanced
	 * sub-objects when IncludeOwnedSubObjects is set.
	 *
	 * Visits every property of InInstance's class. For each visited property, calls
	 * GetOverrideDescriptorsForProperty with the current owning object. When an instanced
	 * object property is encountered and IncludeOwnedSubObjects is set, the visitor descends
	 * into the sub-object, attributing subsequent property overrides to it rather than InInstance.
	 *
	 * @param InInstance    The root object instance to inspect.
	 * @param InOptions     Bitmask of EOverrideDescsOptions flags controlling recursion and filtering.
	 * @param OutOverridesDescs  Receives all override descriptors found.
	 */
	ENTITYEDITOR_API void GetOverrideDescriptorsForObject(TNonNullPtr<UObject> InInstance, EOverrideDescsOptions InOptions, TArray<FOverrideDesc>& OutOverridesDescs);

	/**
	 * Logs all property overrides on InObject to the output log.
	 *
	 * Calls GetOverrideDescriptorsForObject and prints each override as a log line.
	 * Verse-mangled property names (e.g. __verse_0xABCD_myprop) are undecorated to their
	 * short form before printing.
	 *
	 * @param InObject   The object to inspect.
	 * @param InOptions  Bitmask of EOverrideDescsOptions flags (e.g. EditablesOnly, IncludeOwnedSubObjects).
	 */
	ENTITYEDITOR_API void LogOverrides(TNonNullPtr<UObject> InObject, EOverrideDescsOptions InOptions);

	/**
	 * Whether a prefab class can be opened in the prefab editor: source prefabs for editing, cooked prefabs read only.
	 */
	ENTITYEDITOR_API bool CanOpenPrefabClassEditor(const UClass* PrefabClass);

	/**
	 * Open a prefab class in the prefab editor, read only when its asset can't be edited (cooked prefabs).
	 * Returns false when there is nothing to open.
	 */
	ENTITYEDITOR_API bool OpenPrefabClassEditor(const UClass* PrefabClass);

	/**
	 * Check if the given entity has a prefab, and it is possible to open it in the prefab editor
	 */
	bool CanOpenPrefabEditor(TNotNull<const verse::entity*> Entity);

	/**
	 * Open the prefab associated with the given entity in the prefab editor (if possible)
	 */
	void OpenPrefabEditor(TNotNull<const verse::entity*> Entity);

	/**
	 * Name of the prefab that OpenPrefabEditor opens for the given entity, empty when there is none
	 */
	FText GetPrefabEditorTargetName(TNotNull<const verse::entity*> Entity);

	/**
	 * Tests whether an entity can be duplicated from the editor: it has to pass UE::SceneGraphUtil::CanDuplicateEntity, and for
	 * prefab contents, the parent's package must be editable.
	 * @param Entity The entity that should be duplicated.
	 * @param OutError [optional] If the entity cannot be duplicated, the reason will be written to this parameter.
	 */
	ENTITYEDITOR_API bool CanDuplicateEntity(TNotNull<const verse::entity*> Entity, FText* OutError = nullptr);

	/**
	 * @return true if overrides are enabled for this entity. It does not test for an actual override.
	 */
	bool HasPrefabOverride(TNotNull<const verse::entity*> Entity);

	/**
	 * Push any changes this prefab instance has to the prefab asset 
	 */
	void PushPrefabOverrides(TNotNull<const verse::entity*> Entity);

	/**
	 * From the given entity list, grab any prefab instances and browse to them in the Content Browser
	 */
	void BrowseToPrefabAssets(TArray<TNotNull<verse::entity*>> Entities);

	// Parameter struct for DeleteEntities_Action. Might change if we determine that we need more control (enabling/disabling reference
	// checking, etc).
	struct FDeleteEntitiesActionOptions
	{
		// Optional selection set from which to remove corresponding elements. By default, the level editor
		// selection will be used
		UTypedElementSelectionSet* SelectionSetToRemoveFrom = nullptr;

		bool bWarnAboutReferences = GetDefault<ULevelEditorMiscSettings>()->bCheckReferencesOnDelete;

		// When true, remove any entities from the input list whose ancestors are already in the input
		// list, to avoid attempted double deletion. Keep false if the input list is already normalized
		// prior to the call.
		bool bNormalizeSelection = false;
	};

	/**
	 * Attempts to perform an entity deletion action, returns true if successful. 
	 * 
	 * The _UIAction postfix refers to the fact that this is meant to be UI triggered, as it may do various "are you sure"
	 * queries to the user, etc. Programmatic deletion of entities would likely have its own function as that may have
	 * different constraints/options.
	 */
	ENTITYEDITOR_API bool DeleteEntities_UIAction(TArrayView<TNotNull<verse::entity*>> Entities, const FDeleteEntitiesActionOptions& Options);

	// TODO: Place other functions here as that functionality is used, like adding child entities, dealing with prefabs
	// and instances, etc.

	// Select the entity in the level editor
	ENTITYEDITOR_API void AddEntityToLevelEditorSelection(TNotNull<const verse::entity*> Entity);

	// Deselect the entity in the level editor
	ENTITYEDITOR_API void RemoveEntityFromLevelEditorSelection(TNotNull<const verse::entity*> Entity, bool bDeselectChildren);

	/**
	 * Deselects EntitiesIn from SelectionSet, along with any of their descendants that are currently selected.
	 */
	void DeselectIncludingChildren(
		UTypedElementSelectionSet& SelectionSet,
		TConstArrayView<TNotNull<const verse::entity*>> EntitiesIn,
		const FTypedElementSelectionOptions& SelectionOptions);

	/**
	 * Returns true if an instance of Class can be created in the editor without supplying values up front. That's the case for
	 * non-abstract classes that are <concrete>, or whose fields without a default value can all be edited after creation.
	 * Classes that aren't Verse classes have no fields without a default, so only abstract and interface classes are rejected for them.
	 */
	UE_INTERNAL ENTITYEDITOR_API bool IsVerseClassConstructible(const UClass* Class);

	/**
	 * Resolves the editing scope containing QueryRow to its Verse-path mapping-domain row.
	 * A path with no row resolves to the nearest registered row above it, or to the Verse path root, which sees only public definitions.
	 * Returns InvalidRowHandle when no scope is published or the registry isn't ready.
	 * TODO: Drop the fallback once every content folder has a module, so every content path has its own row.
	 *
	 * QueryRow picks the innermost open scope whose root is QueryRow itself or one of its ancestors in the editor-object hierarchy, so a row
	 * inside an outer scope still resolves to that scope while a nested one is open. A QueryRow outside every open scope resolves to the
	 * outermost one, i.e. whatever the session was opened on. Leave it as InvalidRowHandle to get the innermost open scope, which is where
	 * newly created content lands and the right answer for callers with no particular row in hand (menus, class pickers).
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::RowHandle ResolveEditingScopeVerseRow(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle EditingScopeRow,
		UE::Editor::DataStorage::RowHandle QueryRow = UE::Editor::DataStorage::InvalidRowHandle);

	/**
	 * Resolves the Verse path of the editing scope containing QueryRow, or an empty string when no scope is published.
	 * QueryRow is matched as described on ResolveEditingScopeVerseRow.
	 */
	UE_INTERNAL FString ResolveEditingScopeVersePath(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle EditingScopeRow,
		UE::Editor::DataStorage::RowHandle QueryRow = UE::Editor::DataStorage::InvalidRowHandle);

	/**
	 * Resolves the editor-object subtree root of the editing scope containing QueryRow, or InvalidRowHandle when no scope is published.
	 * QueryRow is matched as described on ResolveEditingScopeVerseRow.
	 */
	UE_INTERNAL UE::Editor::DataStorage::RowHandle ResolveEditingScopeRootRow(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle EditingScopeRow,
		UE::Editor::DataStorage::RowHandle QueryRow = UE::Editor::DataStorage::InvalidRowHandle);

	/*
	 * Validates if the given drag/drop operation is valid. This should eventually be moved to TEDS or the TEDS-Outliner, but currently lives here since it is needed by
	 * the TEDS-Outliner and the Prefab Editor.
	 *
	 * @param DropTargetEntity The entity we are dropping into
	 * @param DraggedEntities The entities being dragged
	 * @param OutOptionalErrorMessage An optional error message that will be filled in if the drop is invalid
	 *
	 * @return true if the drop is valid, false otherwise
	 */
	ENTITYEDITOR_API bool ValidateEntityDrop(const verse::entity* DropTargetEntity, const TConstArrayView<TWeakObjectPtr<verse::entity>>& DraggedEntities, FText* OutOptionalErrorMessage);
	
	struct FGetHierarchyEntityToSelectOptions
	{
		/** Name of the selection set to look for currently selected entities. */
		FName SelectionSetName = NAME_None;

		/** If true, we'll avoid going all the way up to the root prefab (useful in prefab editor), unless nothing below it is readable. */
		bool bAvoidRoot = false;

		/**
		 * Optional predicate to stop traversal upward early. E.g. can be used to avoid climbing out of a nested
		 *  edit-in-place prefab via implicit selection.
		 */
		TFunction<bool(TNotNull<verse::entity*>)> CanImplicitlySelect;

		/** The editing scope row. InvalidRowHandle skips the verse access checks. */
		UE::Editor::DataStorage::RowHandle EditingScopeRow = UE::Editor::DataStorage::InvalidRowHandle;
	};

	/**
	 * Travel up the entity hierarchy to select the "correct" entity given the input entity and already-selected entities.
	 * (In most cases this will be the prefab that contains the input entity, or the entity itself if the prefab is already selected. See implementation for details)
	 *
	 * When access specifiers are enforced and the entity this lands on can't be read from EditingScopeRow, it walks up its parents to the
	 * first readable one, stopping at the root of its prefab.
	 *
	 * @param EntityIn					Initially-selected entity
	 * @param Options					Controls the walk
	 * @return	The entity that should be selected, or nullptr when enforcement is on and nothing reachable was found
	 */
	ENTITYEDITOR_API verse::entity* GetHierarchyEntityToSelect(TNotNull<verse::entity*> EntityIn, const FGetHierarchyEntityToSelectOptions& Options = {});

	/**
	 * Helper to update the owning entity's proxy actor transform, so that we don't
	 *  have to wait until the next tick for it to be correct, and can safely use any
	 *  editor functions that still rely on the proxy actor.
	 * Safe to use with nullptr argument (does nothing). 
	 * Can be removed when proxy actors are no longer used.
	 */
	ENTITYEDITOR_API void SyncProxyActorTransform(verse::component* Component);

	/**
	 * Run a function on each component selected in TEDS.
	 *
	 * @return true if successful
	 */
	ENTITYEDITOR_API bool ForEachSelectedComponentInTEDS(TFunctionRef<void(TNotNull<verse::component*> Component)> Callback, const FName& SelectionSet = FName());

	/**
	 * Run a function on each component selected in TEDS (with RowHandle given).
	 *
	 * @return true if successful
	 */
	ENTITYEDITOR_API bool ForEachSelectedComponentInTEDS(TFunctionRef<void(TNotNull<verse::component*> Component, UE::Editor::DataStorage::RowHandle RowHandle)> Callback, const FName& SelectionSet = FName());

	/**
	 * Whether override UI (outliner badge, Details component tree badge and status dot) applies to an entity or component:
	 * members of a placed prefab instance, a prefab deriving from another prefab in the prefab editor, and entities added
	 * to either. Components of an added plain entity never qualify, those of an added prefab instance do. Other objects
	 * resolve through their outer chain; anything that is not scene graph data returns true.
	 */
	ENTITYEDITOR_API bool ShouldShowUserFacingOverrides(TNotNull<const UObject*> Object);

	/**
	 * The component's overridden state as presented: public properties only, NoOverrides unless
	 * ShouldShowUserFacingOverrides, and an instance root's transform ignores placement.
	 */
	ENTITYEDITOR_API EOverriddenState GetUserFacingOverriddenState(TNotNull<verse::component*> Component);
	/**
	 * The entity's own overridden state as presented: public properties and components, child entities excluded,
	 * an instance root's transform ignoring placement. Descendants are rolled up into FUserFacingOverrideColumn by the
	 * entity sync queries; see GetDisplayedOverriddenState.
	 */
	ENTITYEDITOR_API EOverriddenState GetUserFacingOverriddenState(TNotNull<verse::entity*> Entity);

	/**
	 * The state the outliner badge shows for an entity or component, from its FUserFacingOverrideColumn: its own state, or
	 * SubObjectsHasOverrides when only a descendant entity has one. NoOverrides without a row or column.
	 */
	ENTITYEDITOR_API EOverriddenState GetDisplayedOverriddenState(TNotNull<const UObject*> EntityOrComponent);

	/**
	 * True when this entity authored (did not inherit) an add, remove or replace of a child entity. A removed child has
	 * no row of its own, so this is how its removal is seen.
	 */
	ENTITYEDITOR_API bool HasUserFacingChildStructuralChange(TNotNull<verse::entity*> Entity);

	/** The removals subset of HasUserFacingChildStructuralChange: the one change no child row can show. */
	ENTITYEDITOR_API bool HasUserFacingRemovedChild(TNotNull<verse::entity*> Entity);

	/**
	 * Collects the user-facing override descriptors for an entity, approximating the filter that
	 * GetUserFacingOverriddenState(verse::entity*) uses to decide whether the override icon appears:
	 * instance-owned (non-archetype) overrides of user-editable or structural properties, with transform
	 * components reduced to a single local-transform entry and an instance root's placement omitted. Can diverge
	 * from the icon: an override recorded at an outer prefab level lights the icon but yields no descriptor here.
	 * Intended for diagnostic surfaces (the outliner icon tooltip, log dumps, etc.).
	 *
	 * @param Entity     The entity to inspect.
	 * @param OutDescs   Receives the meaningful descriptors. Stops collecting once MaxCount is reached.
	 * @param MaxCount   Hard cap on number of descriptors returned. Default 100 — pass a smaller value
	 *                   when only the first N are needed (e.g. tooltip preview).
	 */
	ENTITYEDITOR_API void GetUserFacingOverrideDescriptors(TNotNull<verse::entity*> Entity, TArray<FOverrideDesc>& OutDescs, int32 MaxCount = 100);

	/**
	 * User-presentable name for an overridden property: uses the authored display name like the details
	 * panel does, falling back to undecorating Verse-mangled names; relabels the internal transform field.
	 */
	ENTITYEDITOR_API FString GetUserFacingPropertyDisplayName(TNotNull<const FProperty*> Property);

	/**
	 * Resets the properties and components of the entity or whole entity tree to their (archetype) defaults.
	 * Added and removed child entities or components will be removed and recreated respectively.
	 * Supports transactions, but does not start a transaction scope on its own.
	 * @param Entity The (root) entity that should be reset.
	 * @param bExcludeDescendants Set to true if only the the given entity should be reset, false for the whole entity tree.
	 * @returns True if the operation succeeded, otherwise false.
 	 */
	ENTITYEDITOR_API bool ResetEntity(TNotNull<verse::entity*> Entity, bool bExcludeDescendants);

	/**
	 * Breaks the prefab into a plain entity while keeping all descendants and properties.
	 * Supports transactions, but does not start a transaction scope on its own.
	 * @param Entity The (root) entity that should be broken. Must be a prefab.
	 * @returns The recreated entity if the operation succeeds, otherwise nullptr. (Or the input if the class is already correct.)
	  */
	ENTITYEDITOR_API verse::entity* BreakPrefab(TNotNull<verse::entity*> Entity);

	/**
	 * Replaces the entity with a new instance of the given class under the same parent, keeping only the world transform
	 * of the replaced entity. Components, children and overrides of the replaced entity are discarded, as if the entity had
	 * been deleted and a fresh instance added in its place.
	 * Supports transactions, but does not start a transaction scope on its own.
	 * @param Entity The entity to replace. Must have a parent, and must not be a prefab's root entity (a class default object).
	 * @param NewClass The entity class (plain entity or prefab) to instantiate in its place.
	 * @returns The new entity, or the reason the entity cannot be replaced.
	 */
	ENTITYEDITOR_API TValueOrError<TNotNull<verse::entity*>, FText> ReplaceEntity(TNotNull<verse::entity*> Entity, TNotNull<TSubclassOf<verse::entity>> NewClass);

	/**
	 * Whether ReplaceLevelEntity may run on the level (see ALevelEntity::CanReplaceLevelEntity).
	 * @param Level The level whose level entity would be replaced.
	 * @param OutReason Optional. Receives the user-facing reason for a refusal.
	 */
	ENTITYEDITOR_API bool CanReplaceLevelEntity(TNotNull<const ULevel*> Level, FText* OutReason = nullptr);

	/**
	 * Replaces the level's level_entity with a new instance of NewClass (level_entity or a prefab created from it), keeping
	 * its name and the child entities added to it. Its components and the children of its previous prefab are not kept.
	 * Creates the level entity actor if the level has none yet.
	 * Not undoable: the swap clears the undo history. Do not call it from within a transaction.
	 * @param Level The level whose level entity to replace.
	 * @param NewClass The level_entity class to instantiate in its place.
	 * @returns The new level entity, or the existing one if its class already matches.
	 */
	ENTITYEDITOR_API TNotNull<verse::level_entity*> ReplaceLevelEntity(TNotNull<ULevel*> Level, TNotNull<TSubclassOf<verse::level_entity>> NewClass);

	/**
	 * Creates a child entity of the given class under Parent, named after the class (without the blueprint "_C" suffix)
	 * and with the default child components. This is what the Add Entity and Replace With Prefab menus create.
	 * Supports transactions, but does not start a transaction scope on its own.
	 */
	ENTITYEDITOR_API TNotNull<verse::entity*> CreateChildEntityOfClass(TNotNull<verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> EntityClass);
}//end UE::SceneGraphEditorUtil
