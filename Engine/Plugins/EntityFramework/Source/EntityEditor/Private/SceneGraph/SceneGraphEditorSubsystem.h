// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Components/AssetComponentHelpers.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Math/Transform.h"
#include "SceneGraph/SceneGraphEditorTypes.h"
#include "Templates/SubclassOf.h"
#include "ToolsetCore/ToolsetProvider.h"

#include "SceneGraphEditorSubsystem.generated.h"

class UEntityPrefab;

/**
 * Editor subsystem for most work on Verse Scene Graph entities, placed in the editor world or inside prefab assets:
 * inspecting, editing and selecting them.
 */
UCLASS(MinimalAPI)
class USceneGraphEditorSubsystem : public UEditorSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:
	virtual bool UsesInstanceDispatch() const override
	{
		return true;
	}

	virtual UObject* ResolveToolDispatchTarget() const override;

	/**
	 * Whether Scene Graph is enabled for the plugin that holds some content, which decides whether Verse there can use it,
	 * including the component classes Verse generates for assets. The answer follows the setting as it changes, so ask again
	 * after another project or level opens.
	 *
	 * @param ContentPath A package or object path, such as /MyProject/Maps/MyLevel. Empty checks the level open in the editor,
	 *        its persistent level rather than a sublevel made current.
	 * @return False for content outside any plugin, which cannot have Scene Graph.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	bool IsSceneGraphEnabled(const FString& ContentPath = TEXT("")) const;

	/**
	 * Walks the entities placed in the loaded levels, in the same entity encoding DescribePrefab uses. With overrides
	 * included, every entity's Overrides are the deltas the level records against the prefab archetype -- the per-instance
	 * changes a prefab description cannot see.
	 * @param RootEntity The entity to start from; omit to walk every loaded level from its root. Must be placed in a
	 *        loaded editor level: a prefab's contents are described by DescribePrefab instead.
	 * @param MaxDepth Deepest level to return, roots being 0. Negative means unlimited.
	 * @param MaxEntities Cap on returned entities. The walk stops there and bTruncated is set. Negative is unlimited; zero
	 *        returns the per-level roots and summary counts and no entities, which is how a caller lists the level roots.
	 * @param bIncludeOverrides Return the per-property override lists. Off returns only the summary state per object;
	 *        the override counts and each property's bOverridden are unaffected either way.
	 * @param bDescendIntoNestedInstances Walk into placed prefab instances. Off lists their roots only.
	 * @param bIncludeProperties Also return every reflected property value on each entity and component, as text.
	 *        Large; ask for it on a bounded walk.
	 * @param bIncludeSubobjects Also list the objects outered to each entity and component -- Verse asset-reference
	 *        wrappers and the like. They are always counted in ObjectClassCounts; this returns them one by one.
	 * @return The tree. An invalid root or a scene with no Scene Graph raises a script error.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphWorldTree DescribeWorld(UBaseEntity* RootEntity = nullptr, int32 MaxDepth = -1, int32 MaxEntities = 5000,
		bool bIncludeOverrides = true, bool bDescendIntoNestedInstances = true, bool bIncludeProperties = false, bool bIncludeSubobjects = false) const;

	/**
	 * List Verse entities in the current editor scene, optionally scoped and filtered.
	 *
	 * @param RootEntity An entity to list under; omit to list from the root of every loaded level.
	 *        A prefab's contents are only reachable by passing its root entity here.
	 * @param NameFilter Case-insensitive substring matched against each entity's friendly name; empty matches all.
	 * @param InstanceOfPrefabFilter Only the root entities of placed instances of this exact prefab; an instance of a prefab
	 *        derived from it does not match. Omit to list every entity.
	 * @param bRecursive Whole subtree when true, placements nested inside other prefab instances included.
	 *        Immediate children when false.
	 * @param MaxResults Cap on the number returned. Negative is unlimited; zero returns nothing but still counts.
	 * @param TagFilter A Verse tag path from VerseTagsEditorSubsystem.ListTags; its descendants match too. Empty matches all.
	 * @return Matching entities and the pre-cap count.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphEntityList ListEntities(UBaseEntity* RootEntity = nullptr, const FString& NameFilter = TEXT(""),
		UEntityPrefab* InstanceOfPrefabFilter = nullptr, bool bRecursive = true, int32 MaxResults = 1000,
		const FString& TagFilter = TEXT("")) const;

	/**
	 * List the components attached to a Verse entity.
	 *
	 * @param Entity The target entity.
	 * @return One entry per component.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	TArray<FSceneGraphEntityComponentInfo> GetComponents(UBaseEntity* Entity) const;

	/**
	 * Get the Verse entity a component is attached to.
	 *
	 * @param Component The target component, such as the PhysicsObjectOwner of a LevelToolset.TraceWorld or SweepWorld hit.
	 * @return The entity the component is attached to.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphEntityInfo GetEntityForComponent(UBaseComponent* Component) const;

	/**
	 * List the concrete Verse entity classes that can be instantiated (verse::entity subclasses),
	 * optionally filtered. Covers loaded classes (including a just-built, unsaved Verse class), unloaded
	 * prefab classes, and verse::entity itself. Loaded classes the editor does not offer are omitted.
	 *
	 * @param NameFilter Case-insensitive substring matched against each class's friendly name;
	 *        empty matches all.
	 * @param MaxResults Cap on the number returned. Negative is unlimited; zero returns nothing but still counts.
	 * @return Matching classes and the pre-cap count.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphClassList ListEntityClasses(const FString& NameFilter = TEXT(""), int32 MaxResults = 200) const;

	/**
	 * List the concrete Verse component classes that can be attached (verse::component subclasses),
	 * optionally filtered. Covers loaded classes (including a just-built, unsaved Verse class) and
	 * unloaded prefab classes. Loaded classes the editor does not offer are omitted.
	 *
	 * @param NameFilter Case-insensitive substring matched against each class's friendly name;
	 *        empty matches all.
	 * @param MaxResults Cap on the number returned. Negative is unlimited; zero returns nothing but still counts.
	 * @return Matching classes and the pre-cap count.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphClassList ListComponentClasses(const FString& NameFilter = TEXT(""), int32 MaxResults = 200) const;

	/**
	 * List the kinds of asset that enter the Scene Graph through a component class Verse generates for each asset, and the
	 * kinds of asset that must first be turned into one of those. A generated class is named after its asset, so
	 * ListComponentClasses finds it by the asset's name, and it exists only once the asset does and the project's Verse is
	 * built. The name can also carry the asset's folder name (Props-SM_Chair) or a suffix for its kind (M_Rain_decal), and
	 * a class named after a longer asset name, such as SM_Chair_Large, belongs to another asset. If it is still missing after a successful build, Verse skipped the asset: its name or a folder name is not a
	 * valid Verse identifier or clashes with another asset or folder, or the project's Verse asset settings or the asset's own
	 * settings, such as a material's domain, keep Verse from generating it.
	 *
	 * @return One entry per base component class.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	TArray<FAssetComponentType> ListAssetComponentTypes() const;

	/**
	 * Create a Verse entity in the current editor scene.
	 *
	 * @param EntityClass The entity class to instantiate (a verse::entity subclass). Classes the editor
	 *        does not offer are refused.
	 * @param Transform World transform for the new entity (a transform component is added for it);
	 *        relative to the prefab root when creating inside a prefab.
	 * @param Name Desired entity name; empty auto-generates one. Treated as a prefix inside a prefab.
	 *        Outside a prefab, a number is appended when a sibling already shows the name (Door, then Door2).
	 * @param ParentEntity The entity to create under; omit to create at the persistent level's root.
	 *        Required to create inside a prefab, which has no level to fall back on.
	 * @param bWorldSpace False reads Transform as relative to ParentEntity instead, or to the entity's origin
	 *        when its transform component has one.
	 * @param bTransient True creates a temporary entity, such as a preview or a helper, that is never saved and does not mark
	 *        the level as modified. Refused inside a prefab. Required under a transient parent.
	 * @return The created entity.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo CreateEntity(
		TSubclassOf<UBaseEntity> EntityClass,
		const FTransform& Transform,
		const FString& Name = TEXT(""),
		UBaseEntity* ParentEntity = nullptr,
		bool bWorldSpace = true,
		bool bTransient = false);

	/**
	 * Attach a component to a Verse entity.
	 *
	 * @param Entity The target entity.
	 * @param ComponentClass The component class to attach (a verse::component subclass). Classes the
	 *        editor does not offer are refused.
	 * @return The attached component. An entity holds one component per component key type, the class's
	 *         <final_super> ancestor: a sphere light and a spot light both have key type light_component,
	 *         so either one refuses the other. Remove the existing component first.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityComponentInfo AddComponent(UBaseEntity* Entity, TSubclassOf<UBaseComponent> ComponentClass);

	/**
	 * Delete a Verse entity from the current editor scene. Also destroys its child entities and components.
	 *
	 * @param Entity The target entity. Roots the engine owns, a prefab's own root entity, and entities
	 *        inherited from a prefab instance, cannot be deleted.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void DeleteEntity(UBaseEntity* Entity);

	/**
	 * Remove a component from a Verse entity.
	 *
	 * @param Entity The target entity.
	 * @param ComponentClass The component class to remove (a verse::component subclass).
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void RemoveComponent(UBaseEntity* Entity, TSubclassOf<UBaseComponent> ComponentClass);

	/**
	 * The Verse tags stored on an entity.
	 *
	 * @param Entity The target entity.
	 * @return The stored tag paths, without the ancestors they imply.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	TArray<FString> GetEntityTags(UBaseEntity* Entity) const;

	/**
	 * Adds Verse tags, creating the entity's tag data if needed. Ancestors of an added tag stay stored.
	 * A tag already held, directly or through a descendant, is skipped.
	 *
	 * @param Entity The target entity.
	 * @param Tags Verse tag paths from VerseTagsEditorSubsystem.ListTags. Abstract tags are refused.
	 * @return The resulting stored tags.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	TArray<FString> AddEntityTags(UBaseEntity* Entity, const TArray<FString>& Tags);

	/**
	 * Removes Verse tags. Each tag and its descendants are removed in order, then its parent is re-added if it is not
	 * abstract and no remaining tag implies it. Keeps the tag data; RemoveComponent removes it.
	 *
	 * @param Entity The target entity.
	 * @param Tags Verse tag paths from VerseTagsEditorSubsystem.ListTags. Each must be held.
	 * @return The resulting stored tags.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	TArray<FString> RemoveEntityTags(UBaseEntity* Entity, const TArray<FString>& Tags);

	/**
	 * Get a Verse entity's world transform.
	 *
	 * @param Entity The target entity. An entity with no transform component reports its parent's world transform.
	 * @param bWorldSpace False returns the transform relative to the parent entity instead, or to the entity's origin
	 *        when its transform component has one. Identity when the entity has no transform component.
	 * @return The entity's world-space transform, or its transform relative to the prefab root when
	 *         the entity belongs to a prefab.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FTransform GetEntityTransform(UBaseEntity* Entity, bool bWorldSpace = true) const;

	/**
	 * Get the axis-aligned bounds of a Verse entity from every component of it that reports bounds, and from its descendants' when asked.
	 *
	 * @param Entity The target entity.
	 * @param bIncludeDescendants Grow the box with every entity owned under it. Off measures the entity's own components only.
	 * @param bIncludeTransformLocations Also grow the box with the location of every transform component counted, so a
	 *        hierarchy without geometry still reports where its entities sit.
	 * @return The box in the space of the entity's hierarchy root. bHasBounds is false and the box is zero when nothing contributed.
	 *         (Including every entity of a saved prefab asset: its components are never initialized)
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphEntityBounds GetEntityBounds(UBaseEntity* Entity, bool bIncludeDescendants = true, bool bIncludeTransformLocations = false) const;

	/**
	 * Set a Verse entity's world transform (adds a transform component if it has none).
	 *
	 * @param Entity The target entity.
	 * @param Transform The new world-space transform, or relative to the prefab root when the entity
	 *        belongs to a prefab.
	 * @param bWorldSpace False reads Transform as relative to the parent entity instead, or to the entity's origin
	 *        when its transform component has one.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void SetEntityTransform(UBaseEntity* Entity, const FTransform& Transform, bool bWorldSpace = true);

	/**
	 * Move a Verse entity under a different parent, keeping its identity and world transform.
	 *
	 * @param Entity The entity to move. Engine-owned roots, a prefab's own root, and entities
	 *        inherited from a prefab instance are refused.
	 * @param NewParent The entity to move it under; omit for its own hierarchy's root: the level
	 *        root, or the prefab root inside a prefab. A transient parent takes only a transient entity.
	 * @return The moved entity.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo ReparentEntity(UBaseEntity* Entity, UBaseEntity* NewParent = nullptr);

	/**
	 * Rename a Verse entity, changing the label the outliner shows.
	 *
	 * @param Entity The target entity. A prefab's own root, entities inherited from a prefab
	 *        instance, and engine-owned roots are refused.
	 * @param NewName The new name, without the uniquifying suffix, which the entity keeps. Siblings may share a name.
	 * @return The renamed entity.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo RenameEntity(UBaseEntity* Entity, const FString& NewName);

	/**
	 * Duplicate a Verse entity with its children and components, under the same parent at the same relative transform.
	 * Inside a prefab, placed instances get the copy once ApplyPrefabEdits recompiles the prefab.
	 *
	 * @param Entity The entity to copy. Engine-owned roots, a prefab's own root, entities inherited from a prefab instance,
	 *        simulation entities and their direct children, and read-only content are refused. An instance's copy keeps its
	 *        prefab and overrides.
	 * @return The copy, named as the editor names copies (Door, then Door2).
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo DuplicateEntity(UBaseEntity* Entity);

	/**
	 * Save the files of entities that each have a file of their own, whether or not they have unsaved changes.
	 * DescribeWorld and DescribePrefab report such an entity with bIsTopEntityOfExternalPackage
	 *
	 * @param Entities The entities to save. Any other entity is refused, and then nothing is saved: save its level, its prefab
	 *        asset, or the nearest parent entity that has a file of its own.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void SaveEntities(const TArray<UBaseEntity*>& Entities);

	/**
	 * Get the entities and entity components selected in the level editor, or in the asset editor an asset is open in.
	 *
	 * @param Asset An asset open in an editor that shows entities, such as a prefab, to read that editor's selection.
	 *        Null reads the level editor's.
	 * @return The selected entities and entity components. Empty when none is selected.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	TArray<UObject*> GetSelectedEntities(UObject* Asset = nullptr) const;

	/**
	 * Select entities and entity components in the level editor, or in the asset editor an asset is open in,
	 *  the current selection. When one of the objects cannot be selected, the call raises and the selection stays as it was.
	 *
	 * @param Entities Entities or entity components placed in the level open in the editor, or shown in Asset's editor
	 *        when Asset is given. An empty array clears the selection.
	 * @param Asset An asset open in an editor that shows entities, such as a prefab, to select in that editor.
	 *        Null selects in the level editor.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void SelectEntities(const TArray<UObject*>& Entities, UObject* Asset = nullptr);

	/**
	 * Whether an entity is visible in the editor. It is editor view state, not saved with the level.
	 * Raises for an entity created in the same editor tick.
	 *
	 * @param Entity An entity placed in a level or shown in an asset editor.
	 * @return False when the entity is hidden in the editor.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	bool IsEntityVisibleInEditor(UBaseEntity* Entity) const;

	/**
	 * Hide or show entities in the editor with every entity and component below them.
	 * Raises and changes nothing when any of them is invalid, still loading or created in the same editor tick.
	 *
	 * @param Entities Entities placed in a level or shown in an asset editor.
	 * @param bVisible False hides the entities in the editor viewports, true shows them again.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void SetEntitiesVisibleInEditor(const TArray<UBaseEntity*>& Entities, bool bVisible);

	/**
	 * Create an empty Verse prefab asset.
	 *
	 * @param FolderPath Folder under the open level's content root, e.g. "Prefabs/Enemies"; empty for the root.
	 *        An unsaved level resolves under /Game. A path that already starts with a mounted root is used as-is.
	 * @param AssetName Name for the new asset; nothing may exist at that path yet.
	 * @param ParentClass Entity class the prefab derives from; omit to derive from the entity base. Also
	 *        accepts verse::simulation_entity for a simulation prefab, or another prefab's class.
	 * @return The created prefab, unsaved.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphPrefabInfo CreatePrefab(
		const FString& FolderPath,
		const FString& AssetName,
		TSubclassOf<UBaseEntity> ParentClass = nullptr);

	/**
	 * Create a Verse prefab asset out of entities already placed in the scene. The entities move into
	 * the prefab and are replaced in the scene by an instance of it.
	 *
	 * @param Entities The entities to build the prefab from; they must be siblings of one another.
	 * @param FolderPath Folder under the open level's content root, e.g. "Prefabs/Enemies"; empty for the root.
	 *        An unsaved level resolves under /Game. A path that already starts with a mounted root is used as-is.
	 * @param AssetName Name for the new asset; nothing may exist at that path yet.
	 * @return The created prefab, unsaved, and the instance of it now standing where the entities were.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphPrefabConversion CreatePrefabFromEntities(
		const TArray<UBaseEntity*>& Entities,
		const FString& FolderPath,
		const FString& AssetName);

	/**
	 * Lists entity prefab assets known to the asset registry, without loading them.
	 * @param NameFilter Case-insensitive substring of the asset name. Empty matches every prefab.
	 * @param MaxResults Cap on the number returned. Negative is unlimited; zero returns nothing.
	 * @return Matching prefabs and the pre-cap count.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphPrefabList ListPrefabs(const FString& NameFilter = TEXT(""), int32 MaxResults = 200) const;

	/**
	 * Read a prefab asset's handles, to edit its contents or place an instance of it.
	 *
	 * @param Prefab The target prefab asset.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphPrefabInfo GetPrefab(UEntityPrefab* Prefab) const;

	/**
	 * Find the prefab an entity comes from. The entity can be a placed instance, an entity inherited
	 * from one, or part of a prefab's own contents. Nested prefabs resolve to the innermost one.
	 *
	 * @param Entity The target entity.
	 * @return The prefab the entity comes from. Raises if it comes from none.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphPrefabInfo GetPrefabForEntity(UBaseEntity* Entity) const;

	/**
	 * Describes a prefab asset: its inheritance chain, its entity tree with each entity's origin (authored here,
	 * inherited from a base prefab, or part of a nested prefab instance), the components on each entity, and the
	 * property overrides recorded against the archetypes.
	 * The Verse access fields are what Verse compiles against: access edited in the prefab editor reaches them at the next save.
	 * @param Prefab The prefab asset to describe.
	 * @param MaxDepth Deepest level to return, root being 0. Negative means unlimited.
	 * @param MaxEntities Cap on returned entities. The walk stops there and bTruncated is set. Negative is unlimited; zero
	 *        returns the chain, the Verse metadata and the summary counts and no entities.
	 * @param bIncludeOverrides Return the per-property override lists. Off returns only the summary state per object;
	 *        the override counts and each property's bOverridden are unaffected either way.
	 * @param bDescendIntoNestedInstances Walk into the contents of nested prefab instances. Off lists their roots only,
	 *        since their contents belong to the other prefab and are better read by describing it directly.
	 * @param bIncludeProperties Also return every reflected property value on each entity and component, as text.
	 *        Large; ask for it on a bounded walk.
	 * @param bIncludeSubobjects Also list the objects outered to each entity and component -- Verse asset-reference
	 *        wrappers and the like. They are always counted in ObjectClassCounts; this returns them one by one.
	 * @return The description. A null or invalid prefab raises a script error.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphPrefabDescription DescribePrefab(UEntityPrefab* Prefab, int32 MaxDepth = -1, int32 MaxEntities = 500,
		bool bIncludeOverrides = true, bool bDescendIntoNestedInstances = false, bool bIncludeProperties = false, bool bIncludeSubobjects = false) const;

	/**
	 * Recompile a prefab so that edits to its contents reach its already-placed instances.
	 * Not undoable, and does not save the asset.
	 *
	 * @param Prefab The target prefab asset.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void ApplyPrefabEdits(UEntityPrefab* Prefab);

	/**
	 * Discard a placed prefab instance's local changes, restoring it to the prefab's own layout. Entities
	 * and components added to the instance are removed, and ones removed from it come back.
	 *
	 * @param Entity The prefab instance's root entity, as placed in a level.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	void ResetPrefabInstance(UBaseEntity* Entity);

	/**
	 * Detach a placed prefab instance from its prefab, leaving a plain entity with the same contents.
	 * Later edits to the prefab no longer reach it.
	 *
	 * @param Entity The prefab instance's root entity, as placed in a level.
	 * @return The plain entity that replaces it, now of the base entity class rather than the prefab's.
	 *         The passed entity is recreated, so this handle supersedes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo BreakPrefabInstance(UBaseEntity* Entity);

	/**
	 * Replace a placed entity with a fresh instance of another entity class or prefab under the same parent, keeping its world transform.
	 * A delete followed by an add: the replacement is a new entity with a new name, the old entity's children, components and
	 * overrides are discarded, and anything that referenced it, a derived prefab included, must be re-pointed at the replacement.
	 *
	 * @param Entity The entity to replace, placed in a level. Roots the engine owns, a prefab's own contents, and entities inherited
	 *        from a prefab instance are refused.
	 * @param NewClass The entity class to instantiate in its place (a verse::entity subclass).
	 *        Classes the editor does not offer are refused.
	 * @return The replacement entity. The passed entity is destroyed, so this handle supersedes it.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Write"))
	FSceneGraphEntityInfo ReplaceEntity(UBaseEntity* Entity, TSubclassOf<UBaseEntity> NewClass);

	/**
	 * List a placed prefab instance's local changes: what differs between it and its prefab, as the details panel
	 * shows them. A change recorded on an outer prefab rather than on the instance itself is not reported, and
	 * neither is serialization bookkeeping (SubObjectsShadowing, Externalized). An entry names the changed property
	 * itself, a struct member by its own name rather than a dot path, and its DisplayName and TopLevel* fields describe
	 * that property. The instance root's own transform is not a change, as the panel does not show it as one.
	 *
	 * @param Entity The prefab instance's root entity, as placed in a level.
	 * @param MaxResults Cap on returned changes. Negative is unlimited; zero returns none.
	 * @return One entry per change and the pre-cap count. Empty when the instance matches its prefab.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphOverrideList GetPrefabOverrides(UBaseEntity* Entity, int32 MaxResults = 100) const;

	/**
	 * Follows one loaded object's archetype chain: the object, the template it was instanced from, that template's
	 * archetype, and so on to a class default object. Object inheritance, not the class hierarchy. Inspecting loads
	 * nothing, changes nothing and leaves override tracking as it is.
	 * @param Object An entity, component, subobject or class default object. Objects from a prefab asset's contents are accepted.
	 * @param MaxChainDepth Cap on objects in the chain, the object itself included. Must be positive.
	 * @param bIncludeOverrides Return the recorded override operations on each object; the counts and the tracking state
	 *        come either way.
	 * @param bIncludeProperties Also return every reflected property value on each object, as text. Large.
	 * @return One source with its chain, and one record per object the chain reaches. A null or invalid object raises.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphArchetypeReport DescribeArchetypeChain(UObject* Object, int32 MaxChainDepth = 64, bool bIncludeOverrides = true,
		bool bIncludeProperties = false) const;

	/**
	 * The archetype chains of every entity under a root, and of their components and owned subobjects when asked, with
	 * each template and class default object listed once however many chains reach it. Which placed entities share a
	 * template, and which templates a prefab's contents inherit from, is read off the shared records.
	 * @param RootEntity A placed entity for its subtree, or a prefab's root entity (as GetPrefab returns it) for the
	 *        prefab's contents. Omit to walk every loaded level from its root.
	 * @param MaxEntities Cap on entities visited. Negative is unlimited; zero visits none and reports whether there were any.
	 * @param MaxObjects Cap on object records, archetypes included. Negative is unlimited; zero records none.
	 * @param MaxChainDepth Cap on objects per chain, the source included. Must be positive.
	 * @param bIncludeComponents Add a source per component on each visited entity.
	 * @param bIncludeSubobjects Add a source per object outered to each entity and component, Verse asset-reference
	 *        wrappers and the like.
	 * @param bIncludeOverrides Return the recorded override operations on each object; the counts and the tracking state
	 *        come either way.
	 * @param bIncludeProperties Also return every reflected property value on each object, as text. Large; prefer
	 *        DescribeArchetypeChain on one object.
	 * @return The graph. bTruncated says a cap left something out, and each source says where its chain ended. An entity
	 *         that is neither placed in a loaded level nor part of a prefab's contents raises.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphArchetypeReport DescribeArchetypeGraph(UBaseEntity* RootEntity = nullptr, int32 MaxEntities = 5000, int32 MaxObjects = 50000,
		int32 MaxChainDepth = 64, bool bIncludeComponents = true, bool bIncludeSubobjects = false, bool bIncludeOverrides = true,
		bool bIncludeProperties = false) const;

	/**
	 * What depends on a prefab, as evidence for how to pack it: the prefabs deriving from it and the packages referencing
	 * it, read from the asset registry without loading them, and the entities placed in the loaded levels that are
	 * instances of it or of a derived prefab, with their root override counts. States no verdict.
	 * @param Prefab The prefab asset.
	 * @param MaxResults Cap applied to each list separately. Negative is unlimited; zero returns the counts alone.
	 * @return The context. Unloaded levels are not surveyed, and a registry reference is a package dependency, not proof of
	 *         an override.
	 */
	UFUNCTION(meta = (AICallable, PythonCallable, AIAccessMode = "Read"))
	FSceneGraphPrefabPackingContext DescribePrefabPackingContext(UEntityPrefab* Prefab, int32 MaxResults = 200) const;
};
