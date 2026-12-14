// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "UObject/FieldPath.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"
#include "Verse/VersePathRegistry.h"

#include "TedsVersePathRegistryColumns.generated.h"

class FProperty;

//
// Kind tags: mutually exclusive, exactly one is present per row.
//

USTRUCT(meta = (DisplayName = "Verse path kind: Domain", Hidden))
struct FVersePathKindDomainTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Module", Hidden))
struct FVersePathKindModuleTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Class", Hidden))
struct FVersePathKindClassTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Interface", Hidden))
struct FVersePathKindInterfaceTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Function", Hidden))
struct FVersePathKindFunctionTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Field", Hidden))
struct FVersePathKindFieldTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path kind: Alias", Hidden))
struct FVersePathKindAliasTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/**
 * Marks the Verse path root, "/", the editor-only row every top-level Verse path row is a child of. It sits in no module, so as a scope it sees
 * only Public members. Never combine with another kind tag: scope rules would then treat every row as inside it.
 */
USTRUCT(meta = (DisplayName = "Verse path kind: Root", Hidden))
struct FVersePathKindRootTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/** A Verse path row whose kind isn't known yet. The next Verse compile that declares it replaces this with the real kind tag. */
USTRUCT(meta = (DisplayName = "Verse path kind: Undetermined", Hidden))
struct FVersePathKindUndeterminedTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

//
// Flag tags: present only when the corresponding flag is set.
//

USTRUCT(meta = (DisplayName = "Verse path: field is mutable (var)", Hidden))
struct FVersePathIsVarTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT(meta = (DisplayName = "Verse path: type is abstract", Hidden))
struct FVersePathIsAbstractTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

// Present on rows whose declarer marked the symbol final. Applies to classes (cannot be subclassed)
// and to data fields (cannot be overridden in derived classes).
USTRUCT(meta = (DisplayName = "Verse path: symbol is final", Hidden))
struct FVersePathIsFinalTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

// A scope whose code may use epic_internal definitions: an Epic domain (Verse.org, UnrealEngine.com, Fortnite.com, Script), a scope a Verse
// compile flags, or a class in an InternalUser plugin. Rows under it inherit the permission.
USTRUCT(meta = (DisplayName = "Verse path: EpicInternal domain", Hidden))
struct FVersePathEpicInternalTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

// A field whose own access specifier is waived: declared with @editable{EditorIgnoreAccessSpecifiers := true}, or with
// @validator_ignore_access_specifiers on a field without @editable. The access provider ignores the field's own read
// specifier, epic_internal included; its enclosing definitions must still be readable, and Verse code
// access is unchanged.
USTRUCT(meta = (DisplayName = "Verse path: field access specifiers waived", Hidden))
struct FVersePathIgnoreAccessSpecifiersTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

//
// Data columns
//

USTRUCT(meta = (DisplayName = "Verse Path Name Segment"))
struct FVersePathNameSegmentColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY(meta = (Searchable, Sortable))
	FName NameSegment;
};

USTRUCT(meta = (DisplayName = "Verse Path Read Access"))
struct FVersePathReadAccessColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	EVerseAccessLevel ReadAccess = EVerseAccessLevel::Public;
};

// Only present on rows that also have FVersePathIsVarTag.
USTRUCT(meta = (DisplayName = "Verse Path Write Access"))
struct FVersePathWriteAccessColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	EVerseAccessLevel WriteAccess = EVerseAccessLevel::Public;
};

// Only present on rows that also have FVersePathKindClassTag.
USTRUCT(meta = (DisplayName = "Verse Path Constructor Access"))
struct FVersePathConstructorAccessColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	EVerseAccessLevel ConstructorAccess = EVerseAccessLevel::Public;
};

// When present, the sync code skips overwriting access columns on this row.
USTRUCT(meta = (DisplayName = "Verse Path Access Authored Override", Hidden))
struct FVersePathAccessAuthoredTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

// FProperty overlay -- present on FVersePathKindFieldTag rows that correspond to a UProperty
// on a UVerseClass. TFieldPath survives class reinstancing.
USTRUCT(meta = (DisplayName = "Verse Path Property", Hidden))
struct FVersePathPropertyColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	TFieldPath<FProperty> Property;
};

// Originating FPathHandle from the VersePathRegistry. Mirrors the two uint32 fields
// of UE::VersePathRegistry::FPathHandle (which is UE_INTERNAL and not USTRUCT-reflectable).
// Present on rows whose source is the VPR (initial sync, OnRegistryUpdated events, and
// writer-interface registrations whose path is also resolvable via FindPath). Synthetic
// stub rows (domain roots created by parent-derivation) do not have this column.
USTRUCT(meta = (DisplayName = "Verse Path Registry Handle"))
struct FVersePathRegistryHandleColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 Index = 0;

	UPROPERTY()
	uint32 Generation = 0;
};

//
// Module-level instance data
//

// These live on the value side, not on the Verse path rows above: a module-level instance gets an ICompatibilityProvider UObject row, and it
// has a relation setup with the verse path row as the object and the value row as the subject. This mirrors entity field rows.

// Present on the value row of a Verse module-level instance.
USTRUCT(meta = (DisplayName = "Verse module-level instance", Hidden))
struct FVerseModuleInstanceTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

// Column on the value (subject) row that contains a link to the field (object) row. Added to value rows who have been registered with
// TEDS Compatibility but the rows are reserved because of the delayed registration. TEDS Relations currently does not support reserved rows,
// so we run a processor that creates the relation once the value row has been assigned to a table.
// Mirrors FVerseFieldPendingReinstancingColumn in TedsVerseEntityFields
USTRUCT(meta = (DisplayName = "Verse module instance pending link", Hidden))
struct FVerseModuleInstancePendingLinkColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	FTedsRowHandle FieldRow;
};

// True for any row that represents a Verse class or interface. Both kinds carry the
// matching FVersePathKind*Tag via their per-kind table's schema.
inline bool IsVerseClassOrInterfaceRow(
	const UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle Row)
{
	return Storage.HasColumns<FVersePathKindClassTag>(Row)
		|| Storage.HasColumns<FVersePathKindInterfaceTag>(Row);
}
