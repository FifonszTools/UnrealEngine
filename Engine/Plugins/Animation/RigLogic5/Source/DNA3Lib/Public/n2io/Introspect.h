// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The introspection vocabulary: leaf/field classification, the metadata
// records the walks transport, the enum-description protocol and the
// CAPABILITY-TYPED visitor interfaces. The visitor TYPE selects the
// operation - field walk, declared-reference projection or key-table walk,
// each in a read and (where meaningful) an edit capability - so no callback
// ever means something different under a mode flag and a read visitor can
// never return an action that would be ignored. Consumer libraries bind
// these to their scopes; schema providers supply the descriptions.

#include "n2io/Buffer.h"
#include "n2io/Columns.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/UnitMetadata.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// Classification of a field's LEAF type, delivered with `onFieldBegin` so a
// consumer can pick a renderer before any value arrives. Containers report
// their element's leaf type (Array<Array<float>> tags F32; Array<char> tags
// Char, i.e. "string").
enum class TypeTag : std::uint8_t {
    U8,
    U16,
    U32,
    U64,
    F32,
    Char,  // char leaves (name/string content); values arrive via onU8
    PersistentId,
    ObjectType,  // the two-byte object-type tag; values arrive via onObjectType
    Struct,      // described composite (nested fields follow)
    Opaque,      // fixed-size scalar without a typed callback; values arrive
                 // via onScalarBytes
    Enum,        // a DESCRIBED enum: onFieldEnum delivers its labels right
                 // after onFieldBegin; values still arrive via onScalarBytes
                 // at the field's stored width
};

// How a leaf's bytes read as a number on every platform: an integer by its
// signedness, a bool as Boolean (0 or 1, where an integer of its size holds
// more), an enum by its underlying type, and Floating the IEC 60559 binary
// format of the leaf's size - binary32, binary64, binary128. None for every
// other leaf, two arithmetic ones included: char, whose signedness is the
// platform's, and a floating type in a format of the platform's own (x87
// extended, double-double) - every such format the one None: bytes one
// platform alone reads are no wire format.
enum class LeafEncoding : std::uint8_t {
    None,
    Unsigned,
    Signed,
    Floating,
    Boolean,
};

// Traversal control returned by walk hooks. Stop propagates through every
// open frame - no new siblings are entered, and every DELIVERED begin event
// still receives its matching end. SkipChildren suppresses the current
// frame's children only. Failure is a visitor-side concern - the walk only
// steers.
enum class Control : std::uint8_t {
    Continue,
    SkipChildren,
    Stop,
};

// Schema-declared classification of a named field, delivered on
// onFieldBegin.
enum class FieldSemantic : std::uint8_t {
    Plain,      // payload; no identity semantics
    Key,        // the table key: assigns identities
    Reference,  // declared reference column; the reference tags (incl.
                // Owner attribution) travel in the event's RefFlags
};

// What a ReferenceEditor asks the walk to do with the visited cell,
// done in place as the walk goes. Cancel is the editor's stop, the table
// editor's false: the walk ends, the cells nulled before it stand, a
// normal outcome the caller reads from the result.
enum class ReferenceAction : std::uint8_t {
    Keep,
    Null,    // write PersistentId{} into the cell at once; the unit goes Dirty
    Cancel,  // stop walking
};

// One keyed table's IDENTITY under the table walks. The schema IS the
// registry: consumers subscribe here instead of hand-listing "every id
// table", so a new keyed unit becomes visible with no consumer edit. The
// table's DATA (ids, the declared DisplayName column, on the read walk the
// reference columns) arrives as event parameters - const buffers on
// TableVisitor, mutable on TableEditor.
struct KeyTableMetadata {
    const char* table;                 // the schema unit label
    UnitType unit;                     // the owning unit's type
    VersionType version;               // the owning unit's version: with unit and unitId, the key that opens its one entry
    ObjectType assigns;                // the ObjectType the table's ids assign
    UnitId unitId;                     // owning chunk on the unit-id axis (0 for rig-global singletons)
    bool partitioned;                  // per-chunk partitioned vs rig-global singleton
    const char* displayNameField;      // the DisplayName field's declared name; nullptr when undeclared
    FieldId displayNameFieldId;        // the DisplayName field's descriptor identity; nullptr when undeclared
    NameUniqueness nameUniqueness;     // the DisplayName column's declared NamePolicy; None when undeclared
    const DeclaredReference* columns;  // the unit's declared reference columns, declaration order (static storage)
    std::size_t numColumns;
};

// The reference columns of one keyed unit under the table read walk, column
// c being `metadata.columns[c]`, c below `metadata.numColumns` (a guard).
// It is gated as a handle is, through the unit's generation cell captured
// at the event, one gate for every column of the event: a copy kept past
// the event reads each column as the image holds it now until an edit the
// engine makes moves the unit or reaches the column headers; then the
// columns answer the unbound handle and a Debug build trips a guard, a call
// past such an edit being a caller defect. The handles it returns follow
// the Buffer handle contract. They are positional: element i
// is entry i's, and no handle is bound to the key's slot map, so `has(id)`
// and `operator[](id)` answer as on any unbound-key handle. `lists(c)`
// hands a ragged column that follows the key, `cells(c)` a flat one; any
// other column (one that does not follow the key, one of the other form or
// of neither) answers the unbound handle, while a column the unit holds
// empty answers a bound handle of length 0. A column is handed as the image
// holds it: where its length differs from the key's (an edit under
// Propagation::Off in transit) only the elements below the shorter of the
// two name entries; over bytes the UnitLayout gate has not passed, its reads
// are bounded as every handle's are, by that gate alone.
class KeyColumns {
public:
    KeyColumns(const ResidentImage* image_,
               const UnitGeneration* unit_,
               AbsOffType unitOffset_,
               const DeclaredReference* columns_,
               std::size_t numColumns_) :
        image{image_},
        gate{GenerationGate::ofCell(image_, unit_)},
        unitOffset{unitOffset_},
        columns{columns_},
        numColumns{numColumns_} {
    }

    Buffer<Buffer<const PersistentId>> lists(std::size_t column) const {
        AbsOffType offset = 0u;
        if (!gatedHeader(column, &DeclaredReference::ragged, &offset)) {
            return {};
        }
        return Buffer<Buffer<const PersistentId>>(image, offset, &gate);
    }

    Buffer<const PersistentId> cells(std::size_t column) const {
        AbsOffType offset = 0u;
        if (!gatedHeader(column, &DeclaredReference::flat, &offset)) {
            return {};
        }
        return Buffer<const PersistentId>(image, offset, &gate);
    }

    // Whether any list `lists(column)` hands holds an id, a null id counting
    // as one, read from each list's stored length in turn with no handle
    // built and no allocation, on every backing: false where
    // `lists(column)` hands no list or empty lists alone - the unbound
    // handle, a column the unit holds empty, a unit not resident. Gated as
    // `lists(column)` is.
    bool listsHoldAny(std::size_t column) const {
        AbsOffType offset = 0u;
        if (!gatedHeader(column, &DeclaredReference::ragged, &offset)) {
            return false;
        }
        const auto* outer = reinterpret_cast<const Array<Array<PersistentId>>*>(image->get(offset));
        if (outer == nullptr) {
            return false;
        }
        const Array<PersistentId>* const inner = outer->data();
        for (LengthType i = 0u; i < outer->length(); ++i) {
            if (inner[i].length() != 0u) {
                return true;
            }
        }
        return false;
    }

private:
    // A Release build answers as for a column of neither form, never reading
    // past the table.
    bool declared(std::size_t column) const {
        assert(column < numColumns && "KeyColumns asked for a column past metadata.numColumns");
        return column < numColumns;
    }

    // Whether `column` follows the key in the form `form` names and the gate
    // passes its header, whose offset goes to `offset`, never null.
    bool gatedHeader(std::size_t column, bool DeclaredReference::* form, AbsOffType* offset) const {
        assert(offset != nullptr && "KeyColumns::gatedHeader handed a null offset");
        if (!declared(column) || !columns[column].followsKey || !(columns[column].*form)) {
            return false;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        *offset = unitOffset + static_cast<AbsOffType>(columns[column].offset);
        N2IO_IGNORE_USELESS_CAST_POP
        const bool current = gate.valid(image, *offset, sizeof(Array<PersistentId>));
        assert(current && "KeyColumns called past its event: an edit of its unit reached the column");
        return current;
    }

    const ResidentImage* image;
    GenerationGate gate;
    AbsOffType unitOffset;
    const DeclaredReference* columns;
    std::size_t numColumns;
};

struct PathComponent;

// One column instance under the table walks: an owner anchor (an anchor
// group's OwnerRef column - a keyless unit's, a record instance's, or, on
// the edit capability, a keyed entry's inner list - the per-entry owner
// source of a local group of auxiliary entries keyed by the object they
// attribute to) or, on the edit capability, a column whose cells erase their
// entry with the object they name; one event per instance (per record, per
// keyed entry). The PIDs are
// REFERENCES, never identities - deliberately NOT part of the onKeyTable
// identity census (duplicate/dangling analysis would count references as
// definitions).
struct OwnerAnchorMetadata {
    const char* field;            // the OwnerRef column's declared field name
    FieldId fieldId;              // the column's descriptor identity
    UnitType unit;                // the owning unit's type
    UnitId unitId;                // owning chunk on the unit-id axis
    RefFlags flags;               // the column's reference tags, verbatim
    ObjectType targetObjectType;  // the declared Target domain; kNoTargetObjectType when undeclared
    OwnershipScope ownershipScope;
    // The handed-out column's path from the unit root: the record hops and
    // the keyed entry's subscript that tell one owner instance from the
    // next.
    const PathComponent* path;
};

// The records of one array under a scalar reference column, as the edit
// table walk hands them out: `id(i)` reads record i's cell from the image on
// every call, so the handle survives erasures through it; `erase(i)` removes
// record i with its payload (the array's group along where it heads or
// follows one), false when the engine refused with nothing mutated.
// Callback lifetime: a bare array offset under no generation gate. Past an
// edit made otherwise, the handle reads the array as the image holds it
// while the array's header stands where it stood (a store relocation moves
// no offset); past one that moved the header, a call on it is a caller
// defect.
class RecordCells {
public:
    RecordCells(ResidentImage* image_, AbsOffType arrayOffset_, std::size_t stride_, std::size_t cellOffset_) :
        image{image_},
        arrayOffset{arrayOffset_},
        stride{stride_},
        cellOffset{cellOffset_} {
    }

    LengthType length() const {
        return header()->length();
    }

    PersistentId id(LengthType index) const {
        const Array<char>* array = header();
        N2IO_IGNORE_USELESS_CAST_PUSH
        const char* record = array->data() + static_cast<std::size_t>(index) * stride;
        N2IO_IGNORE_USELESS_CAST_POP
        return *reinterpret_cast<const PersistentId*>(record + cellOffset);
    }

    bool erase(LengthType index) {
        const OperationResult result = image->remove(arrayOffset, index, 1u, Propagation::On);
        arrayOffset = result.targetOffset;
        return result.applied;
    }

private:
    // Every Array<T> header is the same two fields; the element type lives
    // in `stride`.
    const Array<char>* header() const {
        return reinterpret_cast<const Array<char>*>(image->get(arrayOffset));
    }

    ResidentImage* image;
    AbsOffType arrayOffset;
    std::size_t stride;
    std::size_t cellOffset;
};

// One enumerator: declared spelling and stored value (widened; negative
// enumerators exist).
struct EnumEntry {
    const char* label;
    std::int64_t value;
};

// One described enum under onFieldEnum. `entries` points at the
// description's static storage - a stable per-enum identity consumers may
// key on; `byteWidth` is the field's stored width (the onScalarBytes size).
struct EnumMetadata {
    const char* name;  // the enum's schema name
    const EnumEntry* entries;
    std::uint32_t entryLength;
    std::uint8_t byteWidth;
};

// Enum-description customization point; a schema provider specializes with
//   static constexpr const char* name();
//   static const EnumEntry* entries(std::uint32_t& length);
// `entries` returns function-local static storage; values are spelled
// through the enumerators, never literals.
template<class TEnum>
struct EnumOf;

// A field's local structural membership, from its declared Column: the
// keyed default (KeyParallel - every Array column of a keyed table with no
// disposition), a declared disposition, or None for a scalar, a key or a
// plain field. Beside a key a declared disposition speaks of the entry's
// inner lists; the outer array follows the key.
enum class Disposition : std::uint8_t {
    None,
    KeyParallel,  // follows the table key; anchorField names the key
    Anchor,       // heads a group; anchorField names itself
    ParallelTo,   // follows a group; anchorField names its Anchor
    Matrix,       // row-major [rows x columns] cells; anchorField names the rows Anchor, columnAnchorField the columns Anchor
    Pool,         // shared storage outside every group
};

enum class DescriptionType : std::uint8_t {
    CorrespondsTo,
    IndicesInto,
};

enum class ViaDirection : std::uint8_t {
    Forward,
    Reverse,
};

enum class ValueScope : std::uint8_t {
    WholeField,
    EntryValue,
};

// One declared description of a field (a CorrespondsTo or IndicesInto
// annotation): the foreign FIELD, the Via edge selecting the correlated
// entry and the scope selecting the operand on each side. Names are
// display labels; the FieldId handles are the identities.
struct FieldDescription {
    DescriptionType type;
    const char* foreignField;  // the foreign FIELD's declared name
    FieldId foreignFieldId;    // the foreign FIELD's descriptor identity
    const char* viaField;      // the Via edge's RefColumn field name
    FieldId viaFieldId;        // the Via edge's descriptor identity
    ViaDirection direction;
    ValueScope sourceScope;
    ValueScope targetScope;
};

// One declared field under the SCHEMA walk: its stored layout, its
// structural membership (Column), reference tags (Reference), annotations
// (Metadata) and the binding it joins (Bindings). `descriptions` points at
// the description's static per-field storage.
struct FieldMetadata {
    const char* field;               // the declared field name
    FieldId fieldId;                 // the field's descriptor identity
    TypeTag leafType;                // the container-stripped leaf classification
    LeafEncoding leafEncoding;       // how the leaf's bytes read as a number
    std::uint32_t offset;            // the field's offset in its owner
    std::uint32_t size;              // the field's stored size in its owner: a container's header, a scalar or record whole
    std::uint32_t leafSize;          // the leaf's stored size: an element's stride
    std::uint32_t leafAlignment;     // the leaf's stored alignment
    FieldSemantic semantic;          // Key / Reference / Plain, from the declared Column
    RefFlags flags;                  // reference columns: the reference tags, verbatim
    ObjectType targetObjectType;     // the declared Target domain; kNoTargetObjectType when undeclared
    Disposition disposition;         // local structural membership
    bool required;                   // the column carries Required, or its disposition is KeyParallel (the gate holds it to
                                     // the key); a disposed column beside a key answers for its inner lists
    OwnershipScope ownershipScope;   // reference columns: what an OwnerRef cell owns
    const char* anchorField;         // the group's anchor field name (a matrix: its rows anchor); nullptr without a group
    FieldId anchorFieldId;           // the group's anchor descriptor identity; nullptr without a group
    const char* columnAnchorField;   // a matrix's columns anchor field name; nullptr otherwise
    FieldId columnAnchorFieldId;     // a matrix's columns anchor descriptor identity; nullptr otherwise
    const DeclaredBinding* binding;  // reference columns: the binding the column is a member of; nullptr when it joins none
    bool displayName;                // the table's DisplayName column
    NameUniqueness nameUniqueness;   // the DisplayName column's NamePolicy; None when undeclared
    const FieldDescription* descriptions;
    std::uint32_t descriptionLength;
};

// What one declared reference CELL contributes to the reference graph; the
// read walk delivers every declared cell with its topology.
enum class ReferenceTopology : std::uint8_t {
    Edge,      // a non-null reference to another object
    Null,      // PersistentId{} - "no reference" (an unset slot)
    SelfRoot,  // a SelfEdgeIsRoot column referencing its own owner - a root mark, not an edge
};

// One step of the structural path from a unit root to a datum, linked
// through the walker's stack frames (callback lifetime; no allocation). A
// consumer that retains a path copies it with its own storage.
enum class PathComponentType : std::uint8_t {
    Member,       // a described field access; `field` is the descriptor name
    Index,        // an array subscript; `index` is its position
    Indirection,  // a pointer dereference hop into the target
};

struct PathComponent {
    const PathComponent* parent;
    const char* field;  // Member components; nullptr otherwise
    LengthType index;   // Index components; 0 otherwise
    PathComponentType type;
};

// Every array subscript of a path, outermost first - a cell's report
// coordinates. `index` and `subIndex` are the two innermost (`index` the
// outer of the two, the only one when the path has one; 0 with fewer). The
// capacity is a schema's deepest subscript chain (`PathSubscriptsOf`), so
// no path of its units overflows.
template<LengthType kDepth>
struct PathSubscripts {
    static const LengthType kCapacity = kDepth;
    LengthType length;
    LengthType at[kDepth];
    LengthType index;
    LengthType subIndex;
};

template<LengthType kDepth>
const LengthType PathSubscripts<kDepth>::kCapacity;

// One reference cell's location. `path` addresses the cell itself: every
// array subscript, pointer hop and record hop from the unit root is a
// component, so any nesting depth is exact; `subscriptsOf<TSchema>(path)`
// projects it to report coordinates. `disposition` is the column's local structural membership:
// an OwnerRef cell on an Anchor column attributes an identity-less group
// entry, one on a key-parallel column the keyed record itself.
struct ReferenceMetadata {
    const char* field;  // the column's declared field name
    FieldId fieldId;    // the column's descriptor identity
    UnitId unitId;      // owning chunk on the unit-id axis (0 for rig-global singletons)
    const PathComponent* path;
    RefFlags flags;
    ObjectType targetObjectType;  // the declared Target domain; kNoTargetObjectType when undeclared
    Disposition disposition;
    OwnershipScope ownershipScope;
    const DeclaredBinding* binding;
};

namespace reflect {

template<class T>
class IsDescribedEnum {
private:
    template<class U>
    static auto detect(int) -> decltype(EnumOf<U>::name(), EnumOf<U>::entries(std::declval<std::uint32_t&>()), std::true_type());

    template<class>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<T>(0))::value;
};

template<class TEnum>
constexpr typename std::enable_if<(sizeof(TEnum) < 8u) || std::is_signed<typename std::underlying_type<TEnum>::type>::value,
                                  std::int64_t>::type
enumValue(TEnum v) {
    return static_cast<std::int64_t>(typename std::underlying_type<TEnum>::type(v));
}

template<class TEnum>
inline EnumMetadata enumMetadataOf() {
    // A 64-bit UNSIGNED enum could carry values the int64 transport cannot
    // represent: refuse statically rather than wrap silently.
    static_assert(sizeof(TEnum) < 8u || std::is_signed<typename std::underlying_type<TEnum>::type>::value,
                  "enum description: 64-bit unsigned enumerators do not fit the int64 transport");
    EnumMetadata metadata;
    metadata.name = EnumOf<TEnum>::name();
    metadata.entries = EnumOf<TEnum>::entries(metadata.entryLength);
    metadata.byteWidth = static_cast<std::uint8_t>(sizeof(TEnum));
    return metadata;
}

}  // namespace reflect

// The capability interfaces are header-only: consumer libraries subclass
// them across DLL lines, so every method is inline-virtual by design.
N2IO_IGNORE_WEAK_VTABLES_PUSH

// SAX-style receiver for the FIELD walk: the full declared field tree, one
// typed leaf event per primitive. The stream is self-describing (names +
// type tags + lengths), so generic consumers need no per-unit adapters and
// handle unknown unit types uniformly. Every callback defaults to no-op.
class FieldVisitor {
public:
    virtual ~FieldVisitor() = default;

    // A unit the schema does not recognise emits the begin/end pair with no
    // field events between.
    virtual void onUnitBegin(UnitKey /*unit*/) {
    }

    virtual void onUnitEnd() {
    }

    // Keyed units frame their fields with the declared label and the
    // ObjectType the table's ids assign.
    virtual void onTableBegin(const char* /*unitLabel*/, ObjectType /*assigns*/) {
    }

    virtual void onTableEnd() {
    }

    // `name` lives through the matching onFieldEnd(). `flags` carries the
    // reference tags verbatim (RefFlags::None unless a declared reference).
    // SkipChildren suppresses this field's subtree - onFieldEnum and
    // onFieldEnd still fire; Stop ends the walk with every delivered begin
    // still closed. Non-begin events deliberately carry no control: stop at
    // the next begin.
    virtual Control onFieldBegin(const char* /*name*/, TypeTag /*leafType*/, FieldSemantic /*semantic*/, RefFlags /*flags*/) {
        return Control::Continue;
    }

    // Fires right after onFieldBegin for a DESCRIBED enum (TypeTag::Enum).
    virtual void onFieldEnum(const EnumMetadata& /*metadata*/) {
    }

    virtual void onFieldEnd() {
    }

    // Length upfront so a consumer can size containers; followed by
    // `onArrayIndex(i)` per element. SkipChildren suppresses the elements
    // (onArrayEnd still fires).
    virtual Control onArrayBegin(LengthType /*length*/) {
        return Control::Continue;
    }

    virtual void onArrayEnd() {
    }

    virtual void onArrayIndex(LengthType /*index*/) {
    }

    // char leaves route through onU8; the field's TypeTag::Char tells string
    // content from numeric bytes.
    virtual void onFloat(float /*v*/) {
    }

    virtual void onU8(std::uint8_t /*v*/) {
    }

    virtual void onU16(std::uint16_t /*v*/) {
    }

    virtual void onU32(std::uint32_t /*v*/) {
    }

    virtual void onU64(std::uint64_t /*v*/) {
    }

    virtual void onPersistentId(PersistentId /*v*/) {
    }

    virtual void onObjectType(ObjectType /*v*/) {
    }

    // Leaf fields without a typed overload (described enums, byte structs);
    // consumers reinterpret from the field-name / TypeTag context.
    virtual void onScalarBytes(const void* /*bytes*/, std::size_t /*size*/) {
    }
};

// READ walk of every DECLARED reference cell: per resident unit,
// onUnitBegin/onUnitEnd framing and one onReference per declared cell with
// its ReferenceTopology - the non-null edges, the null cells and the
// SelfEdgeIsRoot self-references - no field/array/leaf events; the default
// onReference forwards an Edge cell to onEdge, so an edge consumer
// overrides onEdge alone and never sees a null cell, a value consumer
// overrides onReference. `owner` is the record's declared OwnerRef column,
// the same-slot table id for parallel columns, or the null id for
// ownerless entries. Still the REFERENCE projection - plain fields never
// visit and an EMPTY column has no cells (declared-but-empty structure is
// the schema walk's subject). RefFlags::AllowUnresolved cells are EMITTED -
// the consumer decides.
// Returning false from a leaf event stops the walk across units; a leaf has
// no children, so only stop is meaningful. The table walks share this
// idiom. The id cells come by reference, not by value: a 16-byte id by
// value through a non-inlinable virtual is passed by hidden copy on MSVC
// x64, about 15 % on the reference walk.
class ReferenceVisitor {
public:
    virtual ~ReferenceVisitor() = default;

    virtual void onUnitBegin(UnitKey /*unit*/) {
    }

    virtual void onUnitEnd() {
    }

    virtual bool onEdge(const PersistentId& /*owner*/, const PersistentId& /*ref*/, const ReferenceMetadata& /*metadata*/) {
        return true;
    }

    virtual bool onReference(const PersistentId& owner,
                             const PersistentId& ref,
                             ReferenceTopology topology,
                             const ReferenceMetadata& metadata) {
        return topology != ReferenceTopology::Edge || onEdge(owner, ref, metadata);
    }
};

// EDIT capability of the reference walk: an event after a Null reads the
// nulled cell. Offered the Edge cells alone, hence no onReference - a null
// cannot be nulled and a self-root is a root - and only the cells it may
// edit: a RefFlags::AllowUnresolved cell (pending authoring intent, a reference
// tag outranking any verdict) is not offered, so no verdict is ever dropped.
class ReferenceEditor {
public:
    virtual ~ReferenceEditor() = default;

    virtual void onUnitBegin(UnitKey /*unit*/) {
    }

    virtual void onUnitEnd() {
    }

    virtual ReferenceAction onEdge(const PersistentId& /*owner*/,
                                   const PersistentId& /*ref*/,
                                   const ReferenceMetadata& /*metadata*/) {
        return ReferenceAction::Keep;
    }
};

// READ walk of the declared tables: one onKeyTable per resident keyed unit
// (ids, the declared DisplayName column, the unit's reference columns) and
// one onOwnerAnchor per resident keyless owner-anchor instance (a keyless
// unit's, a record's); a keyed entry's OwnerRef list arrives once, in its
// column through `references`. `names` is an empty handle when undeclared. The buffers are image handles
// like a typed accessor's, under the Buffer handle contract: a copy, or a
// cell handle taken from one, may outlive the event and goes stale as any
// handle does.
// A `Buffer<Buffer<const T>>` is read-only at EVERY level: IsReadOnly
// recurses into the element type, so the outer handle binds a const image
// and has no mutator, and its operator[] yields a `Buffer<const T>` handle
// BY VALUE - no handle stored in the image can be reassigned through it.
// A visit does not edit the image the walk reads: the walk holds its place
// across the call.
// Returning false stops the walk. A populated owner-anchor column beside
// a key that is not aligned with the key is a diverged table: the walk
// stops there by itself, after the unit's onKeyTable (whose `references`
// hand that column as the image holds it) and ahead of every later event.
class TableVisitor {
public:
    virtual ~TableVisitor() = default;

    virtual bool onKeyTable(const KeyTableMetadata& /*metadata*/,
                            Buffer<const PersistentId> /*ids*/,
                            Buffer<Buffer<const char>> /*names*/,
                            KeyColumns /*references*/) {
        return true;
    }

    virtual bool onOwnerAnchor(const OwnerAnchorMetadata& /*metadata*/, Buffer<const PersistentId> /*owners*/) {
        return true;
    }
};

// EDIT capability over the declared tables: the mutable key and DisplayName
// columns per keyed unit (`names` empty when undeclared) and the mutable
// anchor handle per owner-anchor instance - a structural edit through it
// under Propagation::On edits the whole anchor group (consistent or
// refused). Deliberately no reference columns beside the key, unlike the
// read walk: the ones an edit removes entries through arrive list by list
// as onErasedWithTarget. The walk is schema-type-major. A visit may edit
// through the handles, relocate the storage, and insert, evict and replace
// units: past a unit's walk the walk goes on at the first entry of the
// unit's type keyed past it, so a unit inserted keyed past it is visited
// once, one keyed before it or of a type walked already never; where the
// visit left the image no table, it stops there as at a diverged one. Past a
// key event that re-based its unit, moved its slot or evicted it, the walk
// finds the unit again by key and walks it at its live start, or goes on
// past it where it is gone; past any other event, a visit that moved bytes
// the walk reads on through - the unit's start or slot, an owner or an
// array header it is inside - ends the unit's walk where it evicted the
// unit, and stops the walk there as at a diverged table otherwise. The Buffers are image handles as
// TableVisitor's are. This walk stops at a diverged table as the read walk
// does, and at an erase column of one too.
class TableEditor {
public:
    virtual ~TableEditor() = default;

    virtual bool onKeyTableEdit(const KeyTableMetadata& /*metadata*/,
                                Buffer<PersistentId> /*ids*/,
                                Buffer<Buffer<char>> /*names*/) {
        return true;
    }

    virtual bool onOwnerAnchor(const OwnerAnchorMetadata& /*metadata*/, Buffer<PersistentId> /*owners*/) {
        return true;
    }

    // One array column whose cells erase their entry with the object they
    // name - ErasedWithTarget or OwnedList: a keyless scope's flat column
    // (an anchor's rows, a list's elements) or a ragged column's inner list
    // (one event per outer element, beside a key the entry's own list) -
    // handed out to erase through: a remove under Propagation::On takes
    // the entry's whole group. OwnerRef anchors keep onOwnerAnchor.
    virtual bool onErasedWithTarget(const OwnerAnchorMetadata& /*metadata*/, Buffer<PersistentId> /*cells*/) {
        return true;
    }

    // One record array whose records a scalar column erases with the object
    // it names - ErasedWithTarget, or the record's own OwnerRef (a keyless
    // record goes with its owner); one event per such column per array
    // instance, before the records' own events (an erased record's interior
    // is never visited). `records` comes by pointer, never null: it is erased
    // through, where a Buffer handle is a value view and travels by value.
    virtual bool onErasedWithTargetRecords(const OwnerAnchorMetadata& /*metadata*/, RecordCells* /*records*/) {
        return true;
    }
};

// Walk of the SCHEMA itself: the declared field tree of a (type, version)
// with no instance, descending by TYPE. Every field header a value walk
// emits appears here too, and empty arrays / absent pointer targets a value
// walk cannot descend into DISCLOSE their nested declarations. Read-only by
// construction - the schema is immutable at runtime (a deliberate
// asymmetry: no editor twin).
//   - onFieldBegin/End frame each declared field; nested record fields and
//     slot-map projections (ids / ordinalToSlot) nest inside.
//   - onArrayBegin/End frame each container layer; `declaredLength` is N
//     for a native T[N] and 0 for a dynamically sized Array.
//   - onTargetBegin/End frame a Pointer target's declaration - optionality
//     is declared (float and Pointer<float> must never produce the
//     same stream).
//   - onUnitBegin frames each unit type with its UnitMetadata.
//   - onUnitDependency fires once per declared DependsOn edge, right after
//     onUnitBegin.
class SchemaVisitor {
public:
    virtual ~SchemaVisitor() = default;

    virtual void onUnitBegin(const UnitMetadata& /*metadata*/) {
    }

    virtual void onUnitDependency(UnitType /*dependsOn*/) {
    }

    virtual void onUnitEnd() {
    }

    virtual void onTableBegin(const char* /*unitLabel*/, ObjectType /*assigns*/) {
    }

    virtual void onTableEnd() {
    }

    virtual void onFieldBegin(const FieldMetadata& /*metadata*/) {
    }

    virtual void onFieldEnum(const EnumMetadata& /*metadata*/) {
    }

    virtual void onFieldEnd() {
    }

    virtual void onArrayBegin(LengthType /*declaredLength*/) {
    }

    virtual void onArrayEnd() {
    }

    virtual void onTargetBegin() {
    }

    virtual void onTargetEnd() {
    }
};

N2IO_IGNORE_WEAK_VTABLES_POP

}  // namespace n2io
