// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// ReferencePolicy - the declared-reference projection over the ValueWalk
// kernel: one sink call per cell of every declared RefColumn,
// owner-attributed from the declarations. The policy owns selection and
// owner context ONLY; the kernel recurses, the sink interprets.
//
// Owner-context rules:
//   - keyed-unit columns attribute entry i to the key's id at slot i;
//   - keyless anchor-group columns attribute entry i to the group's
//     declared OwnerRef column at i; a group without one attributes per entry
//     with a null owner at unit scope only - inside a record its cells keep
//     the scope owner;
//   - records inherit the enclosing owner unless they declare their own
//     OwnerRef column; an OwnerRef column's own cell reports the INHERITED
//     owner, never itself;
//   - list columns (no per-entry source) carry the scope owner.
//
// TCellSink duck type. One `column` per declared PID column INSTANCE met
// (a record's column once per record) carrying the column's ReferenceMetadata - field,
// fieldId, flags, targetObjectType, disposition, ownershipScope, binding; unitId and path
// are the sink's to fill; the ReferenceMetadata outlives the walk, so a sink may
// hold its address. Then one `cell` per cell under it
// (`component` is the kernel path to the CELL: a span cell gets its own
// Index component under its holder's; false stops the walk):
//   void column(const ReferenceMetadata& referenceMetadata)
//   bool cell(const PersistentId& owner, PersistentId& ref, const PathComponent& component)
// EDGE sinks (the default) never see null cells or SelfEdgeIsRoot
// self-references - roots and absences are not edges. A sink declaring
// `static const bool kEveryValue = true` receives EVERY declared cell with
// its ReferenceTopology:
//   bool cell(const PersistentId& owner, PersistentId& ref, ReferenceTopology topology,
//             const PathComponent& component)

#include "n2io/Columns.h"
#include "n2io/FieldWalk.h"
#include "n2io/Introspect.h"
#include "n2io/Manifest.h"
#include "n2io/PersistentId.h"
#include "n2io/SchemaWalk.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/ValueWalk.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace walk {

namespace impl {

// A declared column's value IS reference cells when its wrapper chain -
// Array, Pointer and native-array wrappers in any order and depth - bottoms
// out in PersistentId; any other value is a record container the walk
// descends.
template<typename T, bool Stripped = StripWrapper<T>::kStripped>
struct PidCells;

template<typename T>
struct PidCells<T, true> {
    static const bool value = PidCells<typename StripWrapper<T>::type>::value;
};

template<typename T>
struct PidCells<T, false> {
    static const bool value = std::is_same<T, PersistentId>::value;
};

// Detected, not defaulted: edge sinks stay untouched.
template<class TSink>
class WantsEveryValue {
private:
    template<class U>
    static auto detect(int) -> decltype(std::integral_constant<bool, U::kEveryValue>{});

    template<class>
    static std::false_type detect(...);

public:
    static const bool value = decltype(detect<TSink>(0))::value;
};

// GENUINELY key-parallel: the keyed default of an Array column, decided
// from ColumnMetadata so RefColumn cells and DataColumn record containers
// answer identically. Only such columns attribute per slot - a Pool has no
// per-entry correspondence, so per-slot attribution would fabricate the
// local key as owner.
template<class TField, class TOwner, bool Keyed = IsKeyedTable<TOwner>::value>
struct FieldKeyParallel {
    static const bool value = false;
};

template<class TField, class TOwner>
struct FieldKeyParallel<TField, TOwner, true> {
    static const bool value = n2io::impl::ColumnMetadata<TOwner, true, typename TField::Column>::kKeyParallel;
};

// The keyed root scope's parallel owner source, read through the KEY
// DESCRIPTOR (never captured from walk order).
template<class TUnit, bool Keyed = IsKeyedTable<TUnit>::value>
struct KeySlotSourceOf {
    static const PersistentId* ids(const TUnit&) {
        return nullptr;
    }

    static LengthType length(const TUnit&) {
        return 0;
    }
};

template<class TUnit>
struct KeySlotSourceOf<TUnit, true> {
    static const PersistentId* ids(const TUnit& unit) {
        return ColumnsOf<TUnit>::KeyField::of(unit).ids.data();
    }

    static LengthType length(const TUnit& unit) {
        return ColumnsOf<TUnit>::KeyField::of(unit).ids.length();
    }
};

// The deepest owner-scope chain the reference walk can push under T:
// described records reached through wanted (PID-bearing) branches each push
// one scope; wrappers and slot maps push none. Bounds the fixed scope stack
// at COMPILE time; only wanted branches count, since unwanted ones are
// pruned before any descent. Tag-dispatched: type-level || / ?: do not
// short-circuit instantiation.
template<typename T, bool Described = reflect::HasFields<T>::value>
struct ScopeDepthOf;

template<class TField, bool Wanted = ContainsPids<typename TField::Value>::value>
struct FieldScopeDepthOf {
    static const std::uint32_t value = 0;  // pruned before any descent
};

template<class TField>
struct FieldScopeDepthOf<TField, true> {
    static const std::uint32_t value = ScopeDepthOf<typename TField::Value>::value;
};

template<class TList>
struct MaxFieldScopeDepth;

template<>
struct MaxFieldScopeDepth<TypeList<>> {
    static const std::uint32_t value = 0;
};

template<class THead, class... TTail>
struct MaxFieldScopeDepth<TypeList<THead, TTail...>> {
private:
    static const std::uint32_t kHead = FieldScopeDepthOf<THead>::value;
    static const std::uint32_t kTail = MaxFieldScopeDepth<TypeList<TTail...>>::value;

public:
    static const std::uint32_t value = kHead > kTail ? kHead : kTail;
};

template<typename T, bool Stripped = StripWrapper<T>::kStripped>
struct WrappedScopeDepthOf;

template<typename T>
struct ScopeDepthOf<T, true> {
    static const std::uint32_t value = 1u + MaxFieldScopeDepth<typename Reflect<T>::Fields::List>::value;
};

template<typename T>
struct ScopeDepthOf<T, false> {
    static const std::uint32_t value = WrappedScopeDepthOf<T>::value;
};

template<typename T>
struct WrappedScopeDepthOf<T, true> {
    static const std::uint32_t value = ScopeDepthOf<typename StripWrapper<T>::type>::value;
};

template<typename T>
struct WrappedScopeDepthOf<T, false> {
    static const std::uint32_t value = 0;
};

// A schema's scope capacity: its deepest unit's chain sizes every
// ReferencePolicy the schema dispatches.
template<class TList>
struct MaxUnitScopeDepth;

template<>
struct MaxUnitScopeDepth<TypeList<>> {
    static const std::uint32_t value = 0;
};

template<class THead, class... TTail>
struct MaxUnitScopeDepth<TypeList<THead, TTail...>> {
private:
    static const std::uint32_t kHead = ScopeDepthOf<THead>::value;
    static const std::uint32_t kTail = MaxUnitScopeDepth<TypeList<TTail...>>::value;

public:
    static const std::uint32_t value = kHead > kTail ? kHead : kTail;
};

template<class TSchema>
struct SchemaScopeDepthOf {
    static const std::uint32_t value = MaxUnitScopeDepth<typename TSchema::Units>::value;
};

// The deepest subscript chain under T: an Array or native-array wrapper
// adds one, a pointer none, a described record or a slot map the deepest
// of its fields. Every field counts, so every path of a unit fits the
// capacity - not only the reference walk's.
template<typename T, bool Described = reflect::HasFields<T>::value>
struct SubscriptDepthOf;

template<class TList>
struct MaxFieldSubscriptDepth;

template<>
struct MaxFieldSubscriptDepth<TypeList<>> {
    static const std::uint32_t value = 0;
};

template<class THead, class... TTail>
struct MaxFieldSubscriptDepth<TypeList<THead, TTail...>> {
private:
    static const std::uint32_t kHead = SubscriptDepthOf<typename THead::Value>::value;
    static const std::uint32_t kTail = MaxFieldSubscriptDepth<TypeList<TTail...>>::value;

public:
    static const std::uint32_t value = kHead > kTail ? kHead : kTail;
};

template<typename T>
struct WrappedSubscriptDepthOf {
    static const std::uint32_t value = 0;
};

template<typename U>
struct WrappedSubscriptDepthOf<Array<U>> {
    static const std::uint32_t value = 1u + SubscriptDepthOf<U>::value;
};

template<typename U>
struct WrappedSubscriptDepthOf<Pointer<U>> {
    static const std::uint32_t value = SubscriptDepthOf<U>::value;
};

template<typename U, std::size_t N>
struct WrappedSubscriptDepthOf<U[N]> {
    static const std::uint32_t value = 1u + SubscriptDepthOf<U>::value;
};

template<std::uint16_t OTV>
struct WrappedSubscriptDepthOf<SlotMap<OTV>> {
    static const std::uint32_t value =
        MaxFieldSubscriptDepth<TypeList<SlotMapIdsField<OTV>, SlotMapOrdinalToSlotField<OTV>>>::value;
};

template<typename T>
struct SubscriptDepthOf<T, true> {
    static const std::uint32_t value = MaxFieldSubscriptDepth<typename Reflect<T>::Fields::List>::value;
};

template<typename T>
struct SubscriptDepthOf<T, false> {
    static const std::uint32_t value = WrappedSubscriptDepthOf<typename std::remove_cv<T>::type>::value;
};

template<class TList>
struct MaxUnitSubscriptDepth;

template<>
struct MaxUnitSubscriptDepth<TypeList<>> {
    static const std::uint32_t value = 0;
};

template<class THead, class... TTail>
struct MaxUnitSubscriptDepth<TypeList<THead, TTail...>> {
private:
    static const std::uint32_t kHead = SubscriptDepthOf<THead>::value;
    static const std::uint32_t kTail = MaxUnitSubscriptDepth<TypeList<TTail...>>::value;

public:
    static const std::uint32_t value = kHead > kTail ? kHead : kTail;
};

// At least one: a schema without a subscript anywhere still reports.
template<class TSchema>
struct SchemaSubscriptDepthOf {
private:
    static const std::uint32_t kDeepest = MaxUnitSubscriptDepth<typename TSchema::Units>::value;

public:
    static const std::uint32_t value = kDeepest == 0u ? 1u : kDeepest;
};

// A record's own SCALAR OwnerRef column (the role read from its Reference
// projection) replaces the inherited owner for its siblings. An
// ARRAY-valued OwnerRef column is an anchor group's PER-ENTRY owner source
// - reading it as one identity would take the array header for a
// PersistentId - so only scalar declarations qualify.
template<class TField, bool Declared = n2io::impl::DeclaresColumn<TField>::value>
struct FieldScalarOwner {
    static const bool value = false;
    static const std::size_t kOffset = 0;
};

template<class TField>
struct FieldScalarOwner<TField, true> {
    static const bool value = n2io::impl::IsScalarOwnerRefColumn<typename TField::Column>::value;
    static const std::size_t kOffset = TField::Column::kOffset;
};

template<class TList>
struct ScalarOwnerIn;

template<>
struct ScalarOwnerIn<TypeList<>> {
    static const bool kFound = false;
    static const std::size_t kOffset = 0;
};

template<class THead, class... TTail>
struct ScalarOwnerIn<TypeList<THead, TTail...>> {
private:
    typedef ScalarOwnerIn<TypeList<TTail...>> Rest;
    static const bool kHead = FieldScalarOwner<THead>::value;

public:
    static const bool kFound = kHead || Rest::kFound;
    static const std::size_t kOffset = kHead ? FieldScalarOwner<THead>::kOffset : Rest::kOffset;
};

template<class TRecord>
inline PersistentId scopeOwnerOf(const TRecord& record, const PersistentId& /*inherited*/, std::true_type /*scalar owner*/) {
    using Bare = typename std::remove_cv<TRecord>::type;
    return *reinterpret_cast<const PersistentId*>(reinterpret_cast<const char*>(&record) +
                                                  ScalarOwnerIn<typename Reflect<Bare>::Fields::List>::kOffset);
}

template<class TRecord>
inline PersistentId scopeOwnerOf(const TRecord&, const PersistentId& inherited, std::false_type /*no scalar owner*/) {
    return inherited;
}

template<class TRecord>
inline PersistentId scopeOwnerOf(const TRecord& record, const PersistentId& inherited) {
    using Bare = typename std::remove_cv<TRecord>::type;
    return scopeOwnerOf(record,
                        inherited,
                        std::integral_constant<bool, ScalarOwnerIn<typename Reflect<Bare>::Fields::List>::kFound>{});
}

}  // namespace impl

// The ReferenceMetadata of one declared reference column under its owner,
// a constant expression (every descriptor member is constexpr); unitId and
// path are the sink's to fill.
template<class TField, class TOwner>
constexpr ReferenceMetadata referenceMetadataOf() {
    return ReferenceMetadata{TField::name(),
                             fieldIdOf<TField>(),
                             0u,
                             nullptr,
                             FieldSemanticsOf<TField>::flags(),
                             FieldSemanticsOf<TField>::targetObjectType(),
                             impl::StructureOf<TField, TOwner>::disposition(),
                             n2io::impl::OwnershipScopeOf<typename TField::Column>::value,
                             n2io::impl::BindingRecordOf<typename FieldSemanticsOf<TField>::Binding>::declared()};
}

template<class TCellSink, std::uint32_t kScopeDepth>
struct ReferencePolicy : PolicyBase<ReferencePolicy<TCellSink, kScopeDepth>> {
    TCellSink* sink;

    // The slot map is identity bookkeeping, not references.
    static const bool kSlotMapIdentity = false;
    static const bool kSlotMapBookkeeping = false;

    template<class TField>
    struct Wants : std::integral_constant<bool, ContainsPids<typename TField::Value>::value> {};

    // Owner scope of the record being walked (unit at depth 0). Each scope
    // carries its OWN owner sources - the keyed slot source and the current
    // FIELD's anchor-group per-entry source (set at enterField, cleared at
    // leaveField, read one level down) - so nested groups stay independent.
    struct Scope {
        const char* base;
        const PersistentId* slotIds;  // keyed-unit parallel owner source
        LengthType numSlots;
        const PersistentId* fieldOwners;  // the current field's anchor-group source
        LengthType numFieldOwners;
        PersistentId inherited;
        PersistentId owner;
        bool unitScope;
    };

    // Sized by the dispatching schema's deepest unit (SchemaScopeDepthOf);
    // a direct drive deeper than that is a DEFECT the enterRecord guard
    // refuses, not an input condition.
    Scope stack[kScopeDepth];
    std::uint32_t depth;
    std::uint32_t refusedRecords;  // guard-refused enters whose balanced leaves must not pop

    // The current declared PID column's cell context; PID fields carry no
    // nested fields, so one slot suffices.
    struct CellContext {
        bool active;
        bool ownerColumn;  // the column's own cells report the inherited owner
        bool perSlot;      // keyed-unit parallel attribution
        bool perEntry;     // keyless anchor-group attribution
        bool subscripted;  // an element of a per-slot / per-entry column is open
        const PersistentId* entryOwners;
        LengthType numEntryOwners;
        PersistentId subscriptedOwner;  // the open element's owner, shared by every cell below it
        RefFlags flags;
    };
    CellContext cell;

    explicit ReferencePolicy(TCellSink* sink_) :
        sink(sink_),
        depth(0),
        refusedRecords(0),
        cell() {
    }

    Scope& top() {
        return stack[depth - 1];
    }

    template<class TUnit>
    void beginUnit(TUnit& unit) {
        assert(depth == 0 && "reference walk: unit scope must be the root");
        Scope& scope = stack[0];
        scope.base = reinterpret_cast<const char*>(&unit);
        scope.slotIds = impl::KeySlotSourceOf<typename std::remove_cv<TUnit>::type>::ids(unit);
        scope.numSlots = impl::KeySlotSourceOf<typename std::remove_cv<TUnit>::type>::length(unit);
        scope.fieldOwners = nullptr;
        scope.numFieldOwners = 0;
        scope.inherited = PersistentId{};
        scope.owner = PersistentId{};
        scope.unitScope = true;
        depth = 1;
    }

    PersistentId slotOwner(LengthType slot) const {
        const Scope& scope = stack[depth - 1];
        if (scope.unitScope && scope.slotIds != nullptr && slot < scope.numSlots) {
            return scope.slotIds[slot];
        }
        return scope.owner;
    }

    PersistentId entryOwner(LengthType i) const {
        return cell.entryOwners != nullptr && i < cell.numEntryOwners ? cell.entryOwners[i] : PersistentId{};
    }

    static PersistentId fieldOwnerOf(const Scope& scope, LengthType i) {
        return scope.fieldOwners != nullptr && i < scope.numFieldOwners ? scope.fieldOwners[i] : PersistentId{};
    }

    template<class TField, typename TValue, class TOwner>
    Control enterField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
        using Value = typename std::remove_cv<TValue>::type;
        return enterFieldShaped<TField, TOwner>(std::integral_constant<bool, impl::PidCells<Value>::value>{});
    }

    template<class TField, class TOwner>
    Control enterFieldShaped(std::false_type /*record/container field: descend*/) {
        using Bare = typename std::remove_cv<TOwner>::type;
        Scope& scope = top();
        if (scope.slotIds != nullptr) {
            resolveKeyParallelOwners<TField, Bare>(scope,
                                                   std::integral_constant<bool, n2io::impl::DeclaresColumn<TField>::value>{});
        } else {
            resolveGroupOwners<TField, Bare>(scope, std::integral_constant<bool, n2io::impl::DeclaresColumn<TField>::value>{});
        }
        return Control::Continue;
    }

    // Routing the slot ids through fieldOwners keeps enterRecord free of
    // keyed special cases: a Pool container's records own nothing locally.
    template<class TField, class TOwner>
    void resolveKeyParallelOwners(Scope& scope, std::true_type /*declared column*/) {
        if (impl::FieldKeyParallel<TField, TOwner>::value) {
            scope.fieldOwners = scope.slotIds;
            scope.numFieldOwners = scope.numSlots;
        }
    }

    template<class TField, class TOwner>
    void resolveKeyParallelOwners(Scope&, std::false_type /*undeclared: no owner context*/) {
    }

    template<class TField, class TOwner>
    void resolveGroupOwners(Scope& scope, std::true_type /*declared column*/) {
        const PersistentId* owners = nullptr;
        LengthType numOwners = 0;
        if (anchorEntryOwnersOf<TOwner>(TField::Column::kOffset, scope, owners, numOwners)) {
            scope.fieldOwners = owners;
            scope.numFieldOwners = numOwners;
        }
    }

    template<class TField, class TOwner>
    void resolveGroupOwners(Scope&, std::false_type /*undeclared: no group*/) {
    }

    template<class TField, class TOwner>
    Control enterFieldShaped(std::true_type /*PID cells*/) {
        return enterCellColumn<TField, TOwner>(
            std::integral_constant<bool, FieldSemanticsOf<TField>::kSemantic == FieldSemantic::Reference>{});
    }

    template<class TField, class TOwner>
    Control enterCellColumn(std::false_type /*undeclared PID column: bookkeeping, never a reference*/) {
        return Control::SkipChildren;
    }

    template<class TField, class TOwner>
    Control enterCellColumn(std::true_type) {
        using Semantics = FieldSemanticsOf<TField>;
        using Bare = typename std::remove_cv<TOwner>::type;
        Scope& scope = top();
        cell.active = true;
        cell.ownerColumn = anyOf(Semantics::flags(), RefFlags::OwnerRef);
        cell.perSlot = scope.unitScope && scope.slotIds != nullptr && impl::FieldKeyParallel<TField, Bare>::value;
        cell.perEntry = false;
        cell.subscripted = false;
        cell.entryOwners = nullptr;
        cell.numEntryOwners = 0;
        cell.flags = Semantics::flags();
        resolveAnchorEntryOwners<Bare>(TField::Column::kOffset,
                                       scope,
                                       std::integral_constant<bool, n2io::impl::IsArrayValue<typename TField::Value>::value>{});
        // One ReferenceMetadata per declared column, constant-initialised: its
        // type-level content never varies per instance, and its address names
        // the column for the walk's lifetime.
        static constexpr ReferenceMetadata referenceMetadata = referenceMetadataOf<TField, Bare>();
        sink->column(referenceMetadata);
        return Control::Continue;
    }

    // UNIT-scope groups attribute per entry even without an OwnerRef column
    // (their entries ARE the unit's rows; the owner is null); a record's
    // INTERIOR group attributes per entry only when it declares an owner
    // source - otherwise its lists keep list coordinates under the row's
    // ordinal. Only an Array-valued column can be grouped, so a scalar-like
    // column skips the lookup: it guards a function-local static, paid per
    // column instance met.
    template<class TOwner>
    void resolveAnchorEntryOwners(std::size_t memberOffset, Scope& scope, std::true_type /*Array value*/) {
        if (scope.slotIds != nullptr || ColumnsOf<TOwner>::findAnchor(memberOffset) == nullptr) {
            return;
        }
        const PersistentId* owners = nullptr;
        LengthType numOwners = 0;
        const bool owned = anchorEntryOwnersOf<TOwner>(memberOffset, scope, owners, numOwners);
        if (owned || scope.unitScope) {
            cell.perEntry = true;
            cell.entryOwners = owners;
            cell.numEntryOwners = numOwners;
        }
    }

    template<class TOwner>
    void resolveAnchorEntryOwners(std::size_t, Scope&, std::false_type /*no Array wrapper: never grouped*/) {
    }

    // The group's OwnerRef column (its Anchor) for the member at
    // `memberOffset`, the member itself excluded - an OwnerRef column
    // attributes its siblings.
    template<class TOwner>
    bool anchorEntryOwnersOf(std::size_t memberOffset,
                             const Scope& scope,
                             const PersistentId*& owners,
                             LengthType& numOwners) const {
        const DeclaredAnchorColumn* anchor = ColumnsOf<TOwner>::findAnchor(memberOffset);
        if (anchor == nullptr) {
            return false;
        }
        const DeclaredReference* refs = ColumnsOf<TOwner>::referenceColumns();
        for (std::size_t r = 0; r < ColumnsOf<TOwner>::kReferenceColumnsLength; ++r) {
            // Only a FLAT OwnerRef column is a per-entry id source; a ragged
            // one holds inner-array headers, never one id per entry.
            if (!anyOf(refs[r].flags, RefFlags::OwnerRef) || refs[r].offset == memberOffset || !refs[r].flat) {
                continue;
            }
            const DeclaredAnchorColumn* ownerAnchor = ColumnsOf<TOwner>::findAnchor(refs[r].offset);
            if (ownerAnchor != nullptr && ownerAnchor->anchorOffset == anchor->anchorOffset) {
                const auto* column = reinterpret_cast<const Array<PersistentId>*>(scope.base + refs[r].offset);
                owners = column->data();
                numOwners = column->length();
                return true;
            }
        }
        return false;
    }

    template<class TField, typename TValue, class TOwner>
    void leaveField(FieldTag<TField>, TValue&, TOwner&, const PathComponent&) {
        using Value = typename std::remove_cv<TValue>::type;
        if (impl::PidCells<Value>::value) {
            cell.active = false;
        } else {
            Scope& scope = top();
            scope.fieldOwners = nullptr;
            scope.numFieldOwners = 0;
        }
    }

    template<typename T>
    Control enterRecord(T& record, const PathComponent& component) {
        // Guard: unreachable through the dispatcher (the stack is sized to
        // its schema); a direct drive refuses identically in every build.
        // The kernel still delivers the matching leaveRecord, which must not
        // pop a scope this refusal never pushed.
        if (depth >= kScopeDepth) {
            ++refusedRecords;
            return Control::Stop;
        }
        const Scope& outer = stack[depth - 1];
        PersistentId inherited = outer.owner;
        LengthType entry = 0;
        if (entryIndexOf(component, entry)) {
            inherited = outer.fieldOwners != nullptr ? fieldOwnerOf(outer, entry) : outer.owner;
        }
        Scope& scope = stack[depth];
        scope.base = reinterpret_cast<const char*>(&record);
        scope.slotIds = nullptr;
        scope.numSlots = 0;
        scope.fieldOwners = nullptr;
        scope.numFieldOwners = 0;
        scope.inherited = inherited;
        scope.owner = impl::scopeOwnerOf(record, inherited);
        scope.unitScope = false;
        ++depth;
        return Control::Continue;
    }

    template<typename T>
    void leaveRecord(T&, const PathComponent&) {
        if (refusedRecords > 0) {
            --refusedRecords;
            return;
        }
        --depth;
    }

    template<typename T>
    Control leaf(T&, const PathComponent&) {
        return Control::Continue;  // non-PID content inside a wanted branch
    }

    template<typename T>
    Control leafSpan(T*, LengthType, const PathComponent&) {
        return Control::Continue;
    }

    // The entry coordinate of a cell or record under a field: the Index
    // component NEAREST THE FIELD's Member, whatever Array and Pointer
    // wrappers alternate below it - the anchor-parallel / key-parallel
    // coordinate that selects the owner. False under no subscript at all.
    static bool entryIndexOf(const PathComponent& component, LengthType& entry) {
        bool found = false;
        for (const PathComponent* at = &component; at != nullptr && at->type != PathComponentType::Member; at = at->parent) {
            if (at->type == PathComponentType::Index) {
                entry = at->index;
                found = true;
            }
        }
        return found;
    }

    // The owner of a per-slot / per-entry cell at entry coordinate `entry`.
    PersistentId cellOwner(LengthType entry) const {
        return cell.perSlot ? slotOwner(entry) : entryOwner(entry);
    }

    // The entry is searched for once per element, never per cell.
    Control element(LengthType, const PathComponent& component) {
        if (cell.active && (cell.perSlot || cell.perEntry)) {
            LengthType entry = 0;
            cell.subscripted = entryIndexOf(component, entry);
            cell.subscriptedOwner = cellOwner(entry);
        }
        return Control::Continue;
    }

    // Each innermost Array<PersistentId> arrives as one SPAN under the component
    // of its holder (the column's Member for a flat column, an outer
    // element or a pointer target below it otherwise); each cell is emitted
    // under its own Index component. A per-slot / per-entry span with no
    // element open above it is the flat column itself: its own subscript is
    // the entry coordinate. Any other span shares one owner, selected before
    // its loop - a selection per cell is a call per cell on the hot path.
    Control leafSpan(PersistentId* cells, LengthType length, const PathComponent& component) {
        if (!cell.active) {
            return Control::Continue;  // undeclared PID span reached structurally
        }
        const Scope& scope = stack[depth - 1];
        if ((cell.perSlot || cell.perEntry) && !cell.subscripted) {
            assert(component.type == PathComponentType::Member && "reference walk: a per-entry span below a non-Array column");
            if (cell.perSlot) {
                for (LengthType k = 0; k < length; ++k) {
                    const PathComponent at{&component, nullptr, k, PathComponentType::Index};
                    if (!emit(slotOwner(k), cells[k], at)) {
                        return Control::Stop;
                    }
                }
                return Control::Continue;
            }
            for (LengthType k = 0; k < length; ++k) {
                const PathComponent at{&component, nullptr, k, PathComponentType::Index};
                if (!emit(entryOwner(k), cells[k], at)) {
                    return Control::Stop;
                }
            }
            return Control::Continue;
        }
        const PersistentId owner = cell.subscripted ? cell.subscriptedOwner : cell.ownerColumn ? scope.inherited : scope.owner;
        for (LengthType k = 0; k < length; ++k) {
            const PathComponent at{&component, nullptr, k, PathComponentType::Index};
            if (!emit(owner, cells[k], at)) {
                return Control::Stop;
            }
        }
        return Control::Continue;
    }

    // A cell reached singly: the scalar column itself (Member), a pointer
    // target (Indirection) or a native-array element (Index). The column
    // itself is never below an open element; testing the component type
    // first says so where the kernel's field site knows it statically.
    Control leaf(PersistentId& ref, const PathComponent& component) {
        if (!cell.active) {
            return Control::Continue;  // undeclared PID reached structurally
        }
        const Scope& scope = stack[depth - 1];
        const PersistentId scoped = cell.ownerColumn ? scope.inherited : scope.owner;
        const PersistentId owner =
            component.type != PathComponentType::Member && cell.subscripted ? cell.subscriptedOwner : scoped;
        return emit(owner, ref, component) ? Control::Continue : Control::Stop;
    }

    // The one filter site, tag-dispatched on the sink trait so an edge sink
    // (the edit capability's) pays nothing for the cells it is not offered.
    bool emit(const PersistentId& owner, PersistentId& ref, const PathComponent& component) {
        return emitShaped(owner, ref, component, std::integral_constant<bool, impl::WantsEveryValue<TCellSink>::value>{});
    }

    bool emitShaped(const PersistentId& owner, PersistentId& ref, const PathComponent& component, std::false_type /*edges*/) {
        if (ref == PersistentId{}) {
            return true;  // null = "no reference"
        }
        if (anyOf(cell.flags, RefFlags::SelfEdgeIsRoot) && ref == owner) {
            return true;  // a self-reference marks a root, not an edge
        }
        return sink->cell(owner, ref, component);
    }

    bool emitShaped(const PersistentId& owner, PersistentId& ref, const PathComponent& component, std::true_type /*every cell*/) {
        const ReferenceTopology topology = ref == PersistentId{} ? ReferenceTopology::Null
                                           : anyOf(cell.flags, RefFlags::SelfEdgeIsRoot) && ref == owner
                                               ? ReferenceTopology::SelfRoot
                                               : ReferenceTopology::Edge;
        return sink->cell(owner, ref, topology, component);
    }
};

// The visitor's stop verdict survives the per-unit sink through
// `keepWalking` so multi-unit scopes stop too.
// The sink binds the column's ReferenceMetadata by address and copies
// it, with the unit id, at the column's first cell: an empty column
// costs the bind alone, a column re-entered per record copies once;
// `path` is set per cell. One sink serves one unit: the copy stamps the
// unit id once.
struct ReferenceVisitorSink {
    ReferenceVisitor* sink;
    const UnitId unitId;
    bool keepWalking;
    const ReferenceMetadata* declared;
    const ReferenceMetadata* bound;
    ReferenceMetadata metadata;

    static const bool kEveryValue = true;

    ReferenceVisitorSink(ReferenceVisitor* sink_, UnitId unitId_) :
        sink(sink_),
        unitId(unitId_),
        keepWalking(true),
        declared(nullptr),
        bound(nullptr),
        metadata() {
    }

    void column(const ReferenceMetadata& referenceMetadata) {
        declared = &referenceMetadata;
    }

    bool cell(const PersistentId& owner, PersistentId& ref, ReferenceTopology topology, const PathComponent& component) {
        if (declared != bound) {
            metadata = *declared;
            metadata.unitId = unitId;
            bound = declared;
        }
        metadata.path = &component;
        keepWalking = sink->onReference(owner, ref, topology, metadata);
        return keepWalking;
    }
};

template<class TSchema, class TCellSink>
struct ReferenceUnitWalkDispatcher {
    using Policy = ReferencePolicy<TCellSink, impl::SchemaScopeDepthOf<TSchema>::value>;

    char* unitBytes;
    TCellSink* sink;

    ReferenceUnitWalkDispatcher(char* unitBytes_, TCellSink* sink_) :
        unitBytes(unitBytes_),
        sink(sink_) {
    }

    template<class TUnit>
    void operator()() {
        auto& unit = *reinterpret_cast<TUnit*>(unitBytes);
        Policy policy{sink};
        policy.template beginUnit<TUnit>(unit);
        ValueWalk<Policy> kernel{&policy};
        kernel.walkFields(unit);
    }
};

// One resident unit's reference projection, framed by the visitor's
// onUnitBegin/onUnitEnd. Returns false when the schema does not know
// (type, version) - the framing still fires with no cell events; read walks
// tolerate foreign units, EDIT scopes must decide the verdict (an unknown
// unit may hold undeclared references).
template<class TSchema, class TCellSink, class TVisitor>
inline bool referenceUnitBody(const Index& idx, const Image* image, TCellSink& cells, TVisitor& visitor) {
    visitor.onUnitBegin(UnitKey{idx.type, idx.version, idx.id});
    // const_cast: read walks never write through the handle; edit walks own
    // the image.
    ReferenceUnitWalkDispatcher<TSchema, TCellSink> dispatch{const_cast<char*>(image->get(idx.offset(image->get(0)))), &cells};
    const bool known = TSchema::forUnit(idx.type, idx.version, dispatch);
    visitor.onUnitEnd();
    return known;
}

}  // namespace walk

template<class TSchema>
using PathSubscriptsOf = PathSubscripts<walk::impl::SchemaSubscriptDepthOf<TSchema>::value>;

// A path deeper than the schema's capacity belongs to another schema - a
// DEFECT; the guard keeps the innermost subscripts up to the capacity.
template<class TSchema>
inline PathSubscriptsOf<TSchema> subscriptsOf(const PathComponent* path) {
    PathSubscriptsOf<TSchema> subscripts{};
    LengthType found = 0;
    for (const PathComponent* at = path; at != nullptr; at = at->parent) {
        found += at->type == PathComponentType::Index ? 1u : 0u;
    }
    assert(found <= subscripts.kCapacity && "subscriptsOf: a path deeper than its schema's capacity");
    subscripts.length = found < subscripts.kCapacity ? found : subscripts.kCapacity;
    LengthType slot = subscripts.length;
    for (const PathComponent* at = path; slot > 0u; at = at->parent) {
        if (at->type == PathComponentType::Index) {
            --slot;
            subscripts.at[slot] = at->index;
        }
    }
    if (subscripts.length >= 2u) {
        subscripts.index = subscripts.at[subscripts.length - 2u];
        subscripts.subIndex = subscripts.at[subscripts.length - 1u];
    } else if (subscripts.length == 1u) {
        subscripts.index = subscripts.at[0];
    }
    return subscripts;
}

}  // namespace n2io
