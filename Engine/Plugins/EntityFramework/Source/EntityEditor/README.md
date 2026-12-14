---
name: EntityEditor
purpose: 'Editor integration for the Verse Scene Graph: the TEDS-backed outliner and details customizations, the prefab editor mode, placement and drag-drop operations, component visualizers, and the AI-callable USceneGraphEditorSubsystem that edits and inspects entities and prefabs.'
status: experimental
status_remark: 'Editor-only. This README documents only the USceneGraphEditorSubsystem tool surface.'
---

## Scope

This file covers `USceneGraphEditorSubsystem` (`Private/SceneGraph/`). The rest of the module (outliner, details, prefab editor mode, placement, visualizers) is not documented here; its absence below means undocumented, not nonexistent.

## Usage Notes

- The subsystem is one toolset for the AI toolset registry and one Python API. Every tool is a `UFUNCTION` with `meta = (AICallable, PythonCallable, AIAccessMode = "Read"|"Write")`. Registration goes through `UE::Toolset::FToolsetRegistration` in `EntityEditorModule.cpp` and is gated by the CVar `SceneGraphEditorSubsystem.EnableToolset`; when it is off, Python can still call the functions.
- Tools are reached by instance dispatch (`UsesInstanceDispatch` is true, `ResolveToolDispatchTarget` returns the live editor subsystem). Every tool is an instance method, `const` when it only reads.
- Entity and prefab arguments are typed handles, `UBaseEntity*` and `UEntityPrefab*`, because `verse::entity` is not yet usable in reflection. Over the toolset registry a handle may also be given as the object's path, which the registry loads on the way in; Python callers load the object themselves. Given entities from a prefab asset's contents, the edit tools edit the prefab rather than a placed hierarchy; those edits reach placed instances only once `ApplyPrefabEdits` recompiles the prefab.
- Failures raise through `UKismetSystemLibrary::RaiseScriptError` and return an empty result. The registry surfaces the raise as a tool exception. `RaiseScriptError` is silent without a script frame, so direct C++ and test callers see nothing unless they open one, which the specs do through `FRaisedErrors`.
- Writes transact so they participate in undo. Prefab creation and `ApplyPrefabEdits` compile a Blueprint and are deliberately not transacted: an undone compile leaves the class invalid.
- A result lists `CoverageGaps` (`ESceneGraphCoverageGap`, `Private/SceneGraph/SceneGraphEditorTypes.h`) when part of its scope could not be inspected: the asset registry still scanning, an entity under the root invalid or still loading so what hangs below it was not visited, a prefab's Verse metadata unavailable. An empty list means the call saw everything in its scope, and a result without the field is complete whenever the call did not raise. What a cap the caller set dropped is not a gap, since the caller knows the cap: the lists carry a `NumMatching*` count taken before `MaxResults`, the Describe tools `bTruncated` with `NumEntitiesExpanded` against `NumEntitiesReturned`, and an entity whose children were not walked says why in `ChildrenOmitted`. A refused call raises and returns a default result.
- Property values are not read or written here. Pass an entity or component handle to `ObjectToolset` (`EditorToolset`), whose `GetProperties` and `SetProperties` take the object and dotted property paths. The Describe tools' `bIncludeProperties` is a diagnostic dump of the values as text, not the edit path.
- Over MCP, field names are lower camel case (`returnValue.coverageGaps`, `returnValue.entities`) and reflected booleans keep their `b` prefix.

## Tools

Every entity or prefab argument is a handle; `ListEntities`, `DescribeWorld` (whose `Levels` carry each level root), `ListPrefabs` and the prefab getters are how a caller obtains one.

### Read

| Tool | Result and scope |
| --- | --- |
| `DescribeWorld` | The entities placed in the loaded levels as a flat tree, from every level root or from a given placed entity. A prefab's own root is refused; `DescribePrefab` is the tool for it. `MaxEntities=0` lists the level roots with their expanded counts and no entities. |
| `ListEntities` | Entity handles under a root, or under every loaded level root when none is given. A prefab's contents are reached by passing its root entity. With `InstanceOfPrefabFilter`, only the roots of that exact prefab's placed instances, nested placements included; `DescribeWorld` on such a root with `MaxDepth=0` is its per-placement summary (override state, position, package), `GetPrefabOverrides` its local changes, and `GetPrefabForEntity` on its parent the prefab it is nested in. With `TagFilter`, only entities holding that Verse tag or a descendant of it. Empty on a level with no Scene Graph, not an error. |
| `GetComponents` | Component handles attached to the entity. |
| `GetEntityForComponent` | The entity a component is attached to. |
| `GetEntityTags` | The Verse tags stored on the entity, without the ancestors they imply. |
| `ListEntityClasses` | Concrete `verse::entity` subclasses the editor offers, loaded classes and unloaded prefab classes together, capped by `MaxResults` with the pre-cap count. `AssetRegistryLoading` in `CoverageGaps` while the asset registry scans. |
| `ListComponentClasses` | Same for `verse::component` subclasses. A mesh asset's component is the class Verse generates for that asset, found by the asset's name. |
| `GetEntityTransform` | The entity's world transform, or its transform relative to the prefab root inside a prefab. An entity without a transform component reports its parent's. `bWorldSpace=false` returns the transform relative to the parent entity. |
| `GetSelectedEntities` | The entities and entity components selected in the level editor, or in the editor `Asset` is open in. Selected actors are left out, `EditorAppToolset.GetSelectedActors` reads those. Raises when `Asset` is not open in an editor, or when that editor does not show entities. |
| `IsEntityVisibleInEditor` | Whether an entity is visible in the editor, the state the Outliner eye shows. Editor view state, not saved with the level. Raises for an entity in no world, such as a prefab asset's contents, and for one created in the same editor tick. |
| `ListPrefabs` | Entity prefab assets in the asset registry, unsaved ones included, without loading them. Assets rather than placeable classes: a cooked plugin's prefabs exist only as generated classes, so they appear in `ListEntityClasses` and not here. |
| `GetPrefab` | A prefab asset's handles: its root entity (the contents), generated class and parent class. |
| `GetPrefabForEntity` | The prefab an entity comes from, whether a placed instance, an inherited member or part of a prefab's own contents. Nested prefabs resolve to the innermost. Raises when it comes from none. |
| `DescribePrefab` | A prefab asset's contents as a flat tree with each entity's origin, its parent chain, the Verse metadata saved on the asset and access lint `Findings`. Nested instances list their roots only unless asked. `MaxEntities=0` returns the chain, the metadata and the counts alone. The metadata is read from the prefab's asset registry entry, the one the Verse digest reflects, so an unsaved prefab has it too. `FindingsPartialDueToTruncation` says the per-entity rules saw only part of the tree, so an empty list on a partial walk is not a clean prefab. |
| `GetPrefabOverrides` | A placed prefab instance's local changes as the details panel shows them, the instance root's own transform excluded. An entry names the changed property itself, a struct member by its own name rather than a dot path. Changes recorded on an outer prefab are not reported. |
| `DescribeArchetypeChain` | One loaded object's archetype chain: the object, the template it was instanced from, and so on to a class default object. Object inheritance, not the class hierarchy. Any entity, component, subobject or default object is accepted, a prefab's contents included. |
| `DescribeArchetypeGraph` | The chains of every entity under a placed root, or of a prefab's contents from its root entity, with components and owned subobjects on request. Each template is listed once however many chains reach it. Caps on entities, objects and chain length; each source says where its chain ended. |
| `DescribePrefabPackingContext` | What depends on a prefab, read from the asset registry without loading: derived prefabs, referencer and dependency packages with their disk sizes, and the loaded placements of it or of a derived prefab with their root override counts. Evidence for a packing decision, not a verdict. |

Archetype reports keep `Sources` apart from the deduplicated `Objects`: a source carries an ordered chain of report-local ids and a `ChainEnd`, a shared template keeps one record whose `NumSourceChains` counts the chains through it, and an `ArchetypeId` of `-1` with `Archetype` set means a cap kept that record out. Inspecting loads nothing, enables no override tracking and saves nothing.

`DescribeWorld` and `DescribePrefab` share one entity encoding. `Entities` is a flat, depth-first array with `Id`, `ParentId` and `Depth`: IDs are local to one report, every root has `ParentId=-1`, and the first N entities are always a connected subtree, which is what makes `MaxEntities` truncation well defined. Depth and nested-instance omissions are marked on the entity itself. Each entity and component description carries the handle `ListEntities` or `GetComponents` returns, so a tree feeds every other tool directly. Expanded counts come from a separate full traversal that ignores the walk's limits: limits bound output, not work. A description lists every recorded override, serialization bookkeeping included, while `NumOverriddenProperties` counts only the leaves that are creator changes.

### Write

Every write transacts and participates in undo, except `CreatePrefab`, `CreatePrefabFromEntities` and `ApplyPrefabEdits`, which compile a Blueprint, and `SelectEntities`, which opens no transaction.

| Tool | Effect and refusals |
| --- | --- |
| `CreateEntity` | Creates an entity of a class the editor offers at a world transform, at the persistent level root or under a parent. A parent is required inside a prefab, where the transform is relative to the prefab root and the name is a prefix. |
| `AddComponent` | Attaches a component class the editor offers. One component per type; raises when one already exists. |
| `DeleteEntity` | Destroys the entity with its children and components. Engine-owned roots, a prefab's own root and entities inherited from a prefab instance are refused. |
| `RemoveComponent` | Removes the component of the given class from the entity. |
| `AddEntityTags` | Adds Verse tags from `VerseTagsEditorSubsystem.ListTags`, creating the tag component if needed. Abstract tags are refused; tags already held are skipped. Stored ancestors are kept, as the entity tag picker does, where `AddActorTags` replaces them. |
| `RemoveEntityTags` | Removes held Verse tags and their descendants, then re-adds a parent no remaining tag implies, as the tag picker does. |
| `SetEntityTransform` | Sets the world transform, or the prefab-relative one inside a prefab, adding a transform component when the entity has none. `bWorldSpace=false` sets the transform relative to the parent entity. |
| `ReparentEntity` | Moves the entity under a new parent keeping identity and world transform; no parent means the hierarchy root. Same refusals as `DeleteEntity`, plus the prefab editor's drop rules. |
| `RenameEntity` | Renames the outliner label and keeps the entity's uniquifying suffix. Validates the name the way the rename widget does. |
| `DuplicateEntity` | Copies the entity with its children and components under the same parent, at the same relative transform, named as the editor names copies (`Door2`), in one undo step. A prefab instance root's copy stays an instance with its overrides; a copy inside a prefab reaches placed instances after `ApplyPrefabEdits`. Same refusals as `DeleteEntity`, plus simulation entities and their direct children, a read-only prefab's contents, and what `SceneGraph.EntityExport` does not allow copying. |
| `SelectEntities` | Replaces the selection of the level editor, selected actors included, or of the editor `Asset` is open in, with the given entities and entity components. An empty array clears it. An object of another type, or one outside the world that editor shows such as a prefab's contents for the level editor, raises and leaves the selection as it was. |
| `SetEntitiesVisibleInEditor` | Hides or shows the given entities in the editor with every entity and component below them, as the Outliner eye does, in one transaction. The viewport follows on the next editor tick. Raises and changes nothing when any of them is in no world, such as a prefab asset's contents, invalid, still loading or created in the same editor tick. |
| `CreatePrefab` | Creates an empty prefab asset, unsaved, in a folder under the open level's content root or at a given mounted path, deriving from the entity base, `simulation_entity` or another prefab's class. |
| `CreatePrefabFromEntities` | Moves sibling placed entities into a new unsaved prefab asset and replaces them in the scene by an instance of it. |
| `ApplyPrefabEdits` | Recompiles a prefab so edits to its contents reach placed instances. Not undoable, does not save. |
| `ResetPrefabInstance` | Discards a placed instance's local changes, removing added entities and components and restoring removed ones. |
| `BreakPrefabInstance` | Detaches a placed instance from its prefab, leaving a plain entity with the same contents. The returned `FSceneGraphEntityInfo` supersedes the passed handle, since the entity is recreated. |
| `ReplaceEntity` | Replaces a placed entity with a fresh instance of another class or prefab under the same parent, keeping its world transform. A delete followed by an add: the replacement has a new name, and the old entity's children, components, overrides and references to it are not carried over. Same refusals as `DeleteEntity`, plus a prefab's own contents; the returned handle supersedes the passed one. |

## Testing

- Specs live in `Private/Tests/`, registered as `AIAssistant.Toolsets.SceneGraph.Entity`, `AIAssistant.Toolsets.SceneGraph.Prefabs`, `AIAssistant.Toolsets.SceneGraph.Tags` and `AIAssistant.Toolsets.SceneGraph.DuplicateEntity` (EditorContext, `WITH_DEV_AUTOMATION_TESTS`): the `AIAssistant.Toolsets.` root is where every toolset's specs live, and the Fortnite Scene Graph presubmit still runs them because its `-RunTest=SceneGraph.` filters are substring matches (`FortniteGame/Build/SceneGraphBuild.xml`, `PresubmitVerse.xml`). They run against the live editor subsystem and the open editor world, and create their scratch entities and prefabs through the tools themselves.
- `Tests/SceneGraphEditorSubsystemTestUtils.h` provides the transient `UBaseVerseSubobject` fixture the inspection helper specs instantiate, and `FRaisedErrors`, which opens a script frame on the subsystem around a call so `RaiseScriptError` reports, and collects the raised descriptions. Assert tool failures through it; a direct call with no frame raises nothing and looks like success. Each spec wraps a call that must refuse in `ExpectRaise`, which registers the LogScript warning `ThrowScriptException` logs for every raise as an expected message before the call. Without that, each refusal leaves the spec "passed with warnings" on a project that does not set `bSuppressLogWarnings`, as the Verse presubmit's VersePrototypes project does not.

