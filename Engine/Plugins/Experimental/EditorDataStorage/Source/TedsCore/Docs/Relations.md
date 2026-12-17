# Relations and Hierarchies

Relations connect two rows with a typed edge. Use Relations for new code. The Hierarchy API
is the older parent-child system and its Legacy backend is deprecated.

## Why relation rows

A relation is stored as its own **relation row**, holding a Subject handle, an Object
handle, and a tag generated for the relation type. The participating rows are never
modified. Creating or destroying an edge causes no archetype change on Subject or Object.

That is the whole point of the design. The Legacy hierarchy backend stored the adjacency
list as columns on the participant rows, so every parent or child change churned their
archetypes.

TEDS Relations wraps the Mass Entity relations system (`FMassRelationManager`). It
deliberately does not use Mass' persistent-tag role feature, so participant rows receive no
persistent columns from the Mass layer.

## Registering a relation type

```cpp
struct FRelationRegistrationParams
{
    FName Name;
    FTedsRelationTraits Traits;          // Subject/Object role config + HierarchyMode
    bool bEnableSubjectChangedColumn;    // transient change tag on Subject rows
    bool bEnableObjectChangedColumn;     // transient change tag on Object rows
};

struct FTedsRelationTraits
{
    FTedsRelationRoleTraits Subject;     // bExclusive, EDestructionPolicy
    FTedsRelationRoleTraits Object;
    EHierarchyMode HierarchyMode;        // Disabled | WalkOnly | IntervalEncoded
    int64 IntervalGap = 1000;
};
```

`EDestructionPolicy` decides what happens to the other participant when one side goes away:
`CleanUp` removes the relation, `Cascade` destroys the other row, `Orphan` leaves it.

Set `Subject.bExclusive` or `Object.bExclusive` to limit a role to a single edge. One parent
per child is `Object.bExclusive = true`.

## Relations in a table's composition

The first time a row joins a relation type, as Subject or Object, it gets that type's tag,
which moves it to another table. A table whose rows almost always join a relation can list
it next to its columns with `TRelation`.

A relation with a compile-time name is a template argument, in any position among the
columns and tags:

```cpp
using FChildOf = TRelation<ERelationMatch::IsIn, "ChildOf">;

// Only a relation.
Storage.RegisterTable<FChildOf>("MyTable");
// Mixed with columns and tags, in any order.
Storage.RegisterTable<FMyColumn, FChildOf, FMyTag>("MyTable");
Storage.RegisterTable<FChildOf, FMyColumn>("MyTable");
// Several relations.
Storage.RegisterTable<FMyColumn, FChildOf, TRelation<ERelationMatch::IsIn, "OwnedBy">>("MyTable");
// With options, which always come last.
Storage.RegisterTable<FMyColumn, FChildOf>("MyTable", FTableRegistrationOptions{ .SourceTable = BaseTable });
```

A relation that's only known at runtime, by handle or by name, goes in a list after the
table name. It combines with template arguments for columns and compile-time relations:

```cpp
// By handle or by name.
Storage.RegisterTable<FMyColumn>("MyTable", { TRelation(ChildOfType) });
Storage.RegisterTable<FMyColumn>("MyTable", { TRelation(FName("ChildOf")) });
// Mixed with a compile-time relation, with options last.
Storage.RegisterTable<FMyColumn, FChildOf>("MyTable", { TRelation(OwnedByType) }, Options);
```

Rows of that table, and of any table derived from it, are created with the tag in place, so
joining the relation moves nothing. The relation type has to be registered before the table.

The tag doesn't mean the row has a relation. A row that never joined has it too. Always ask
through the relation API (`HasRelation`, `HasRelationSubjects`, `GetRelationObjects` and the
rest), never by testing for the tag. A query on the relation's table by name matches every
row of such a table for the same reason.

Use it for tables whose rows nearly all take part. Removing a row of the table runs the
relation type's destruction handling even when the row never joined, which costs a lookup
to find out there's nothing to clean up.

## Hierarchy modes

With `HierarchyMode` set to anything but `Disabled`, TEDS adds metadata to each relation
row.

- **`WalkOnly`** adds `Depth` from the root and the `Root` handle.
- **`IntervalEncoded`** adds those plus a nested-set interval (`IntervalLeft`,
  `IntervalRight`) and an `IntervalVersion`. This buys O(1) `IsDescendantOf`, falling back
  to an O(depth) walk when the version is stale. Intervals rebalance automatically at frame
  end when the tree changes. This is the recommended mode.

The initial gap between nodes defaults to 1000, configurable via
`FTedsRelationTraits::IntervalGap`.

## Change detection

Only optional, frame-scoped tags land on participant rows, and only if you ask for them:

- `bEnableSubjectChangedColumn` stamps the Subject when a relation is created or destroyed.
  Retrieve the type with `GetRelationSubjectChangedColumn()`.
- `bEnableObjectChangedColumn` does the same for the Object.

Both are removed at frame end. Watch them with `FObserver::OnAdd`, or with a processor
using `Where(TColumn(col))`.

## Query surface

**Instances:** `CreateRelation`, `BatchCreateRelations`, `DestroyRelation`, `HasRelation`,
`HasRelationObject`, `HasRelationSubject`.

**Basic traversal:** `GetRelationObjects` / `GetRelationSubjects` for all edges, the
singular `GetRelationObject` / `GetRelationSubject` for exclusive roles, and
`ForEachRelationObject` / `ForEachRelationSubject` to iterate without a `TArray`
allocation.

**Descendant walks, any relation type:** `GetDescendants`, `TraverseDescendants` (DFS, pre- or
post-order, depth-capped), and `ComputeDescendantCount`. They only follow Subject edges. On a
many-to-many type a row reachable through several objects is visited once, at the depth of the
path that reached it first; a revisit is only flagged as a cycle when the Object role is
exclusive.

**Descendant checks, any relation type:** `IsDescendantOf` and `IsAncestorOf`, also available as
query predicates. They follow every Object edge upward, so on a many-to-many type a row reachable
through several objects is expanded once; a revisit is only flagged as a cycle when the Object role
is exclusive. `IntervalEncoded` types with an exclusive Object role answer in O(1) while their
intervals are fresh and fall back to the walk otherwise; intervals describe one parent per row, so
non-exclusive types always walk.

**Hierarchical, requires `HierarchyMode != Disabled`:** `GetHierarchyRoot`, `GetHierarchyDepth`,
`GetAncestors`, and `TraverseAncestors` (early-exit). Unlike the walks above, these follow a single
Object edge per row, so on a many-to-many type they only see one of the paths upwards.

`ComputeDescendantCount` is not cached; it walks the subtree.

## The Hierarchy API

Two backends:

- **`EBackend::Legacy`** - deprecated. Stores an adjacency list as columns on entity rows,
  churning archetypes on every change.
- **`EBackend::Relations`** - a thin wrapper over Relations with
  `HierarchyMode=IntervalEncoded`. TEDS registers its relation types with Mass'
  `bGroupParticipantsByDepth` turned off, so a parent or child change does not move rows
  between per-depth archetypes.

Existing Hierarchy callers can switch backend with no call-site changes, which is the
low-risk first step:

```cpp
FHierarchyRegistrationParams Params;
Params.Name = TEXT("MyHierarchy");
Params.Backend = FHierarchyRegistrationParams::EBackend::Relations;
```

Four introspection calls return `nullptr` on the Relations backend: `GetChildTagType`,
`GetParentTagType`, `GetHierarchyDataColumnType`, and `CreateParentExtractionFunction`.
Replace tag-based change detection with `HasRelationSubject` / `HasRelationObject`, or with
the optional changed columns.

### Moving to raw Relations

| Hierarchy API | Relations API |
| --- | --- |
| `SetParentRow(H, Child, Parent)` | `CreateRelation(R, Child, Parent)` |
| `GetParentRow(H, Child)` | `GetRelationObject(R, Child)` |
| `HasChildren(H, Row)` | `HasRelationSubject(R, Row)` |
| `WalkDepthFirst(H, Row, Fn, Order)` | `TraverseDescendants(R, Row, Fn, Order)` |
| `IterateChildren(H, Row, Fn)` | `ForEachRelationSubject(R, Row, Fn)` |
| `GetParentChangedColumnType(H)` | `GetRelationSubjectChangedColumn(R)` |
| `ResolveHierarchy(H)` | no equivalent; see below |

### The one gap

`SetUnresolvedParent` registers a parent whose row does not exist in TEDS yet. TEDS retries
resolution each frame until the parent appears, then establishes the edge. Raw Relations has
no equivalent, because both rows must exist to create an edge.

Call sites depending on it should stay on the Hierarchy API with the Relations backend until
the row-ordering problem is solved at the source.

## Existing hierarchy users

The scope system, the table viewer and outliner tree model, and the widget purpose fallback
lookup are all built on named hierarchies. All use the Relations backend.

## See also

- `Scopes.md` - contextual data propagation over a named hierarchy.
- `Queries.md` - reading a related row from inside a callback requires a subquery.
