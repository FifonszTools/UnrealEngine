// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Objects.h"
#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/LODs.h"
#include "dna3algo/Names.h"
#include "dna3algo/PSDLayerWalk.h"
#include "dna3algo/PhaseChains.h"
#include "dna3algo/Referrers.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/Types.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/ExpressionPhases.h>
#include <dna3/views/PSDDefinitions.h>

#include <n2io/Flags.h>
#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>

#include <cstddef>
#include <cstdint>

namespace dna3algo {

ObjectEnumerator::~ObjectEnumerator() = default;

ReferrerEnumerator::~ReferrerEnumerator() = default;

PSDLayerEnumerator::~PSDLayerEnumerator() = default;

namespace {

// Every keyed table the schema declares - the owning unit type, the kind
// its ids assign, whether it is LOD-partitioned - and every unit type it
// declares with its partitioning, read once per process: the
// schema is static, and a walk of it per query would cost more than the
// query. The bound guards a schema that grows past it (`overflow`: every
// lookup then falls back to the whole-fragment walk; a unit type past the
// bound is read through the fragment's schema walk scoped to it). A plain record (no
// destructor to run at exit), filled by a visitor that lives for the one
// walk.
struct SchemaTables {
    static constexpr std::size_t kMaxTables = 128u;

    struct Entry {
        n2io::UnitType unit;
        n2io::ObjectType assigns;
        bool partitioned;
    };

    struct UnitEntry {
        n2io::UnitType unit;
        bool partitioned;
    };

    // `unitSlots[t]`: the position in `units` of the type t below the
    // bound, kNoSlot where the schema does not declare it - the lookup a
    // per-unit activity takes. An enumerator, no object: binding it to a
    // reference needs no definition in a shared build.
    enum : std::uint8_t {
        kNoSlot = 0xFFu
    };

    Entry entries[kMaxTables];
    std::size_t numEntries;
    bool overflow;
    UnitEntry units[kMaxTables];
    std::size_t numUnits;
    std::uint8_t unitSlots[kMaxTables];
    // `kindSlots[k]`: the position in `entries` of the first table assigning
    // the kind k below the bound, kNoSlot where none does - where a lookup
    // by kind begins its scan.
    std::uint8_t kindSlots[kMaxTables];

    // The record of `type`; nullptr for a type the schema does not declare.
    const UnitEntry* unitEntry(n2io::UnitType type) const {
        if (type < kMaxTables) {
            const std::uint8_t slot = unitSlots[type];
            return slot == kNoSlot ? nullptr : &units[slot];
        }
        for (std::size_t i = 0; i < numUnits; ++i) {
            if (units[i].unit == type) {
                return &units[i];
            }
        }
        return nullptr;
    }

    // Whether a table recorded is owned by `unit`.
    bool keys(n2io::UnitType unit) const {
        for (std::size_t i = 0; i < numEntries; ++i) {
            if (entries[i].unit == unit) {
                return true;
            }
        }
        return false;
    }

    // The position in `entries` below which no table assigns `kind`.
    std::size_t firstAssigning(n2io::ObjectType kind) const {
        if (kind.value < kMaxTables) {
            const std::uint8_t slot = kindSlots[kind.value];
            return slot == kNoSlot ? numEntries : slot;
        }
        return 0u;
    }
};

struct SchemaTablesCollector : n2io::SchemaVisitor {
    SchemaTables tables;
    n2io::UnitType current;
    bool currentPartitioned;

    SchemaTablesCollector() :
        tables{},
        current{0u},
        currentPartitioned{false} {
        std::fill(std::begin(tables.unitSlots), std::end(tables.unitSlots), std::uint8_t{SchemaTables::kNoSlot});
        std::fill(std::begin(tables.kindSlots), std::end(tables.kindSlots), std::uint8_t{SchemaTables::kNoSlot});
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        current = metadata.type;
        currentPartitioned = (metadata.flags & n2io::flags::Partitioned) != 0u;
        if (tables.unitEntry(metadata.type) != nullptr || tables.numUnits == SchemaTables::kMaxTables) {
            return;
        }
        if (metadata.type < SchemaTables::kMaxTables) {
            tables.unitSlots[metadata.type] = static_cast<std::uint8_t>(tables.numUnits);
        }
        tables.units[tables.numUnits] = SchemaTables::UnitEntry{metadata.type, currentPartitioned};
        ++tables.numUnits;
    }

    void onTableBegin(const char* /*unitLabel*/, n2io::ObjectType assigns) override {
        for (std::size_t i = 0; i < tables.numEntries; ++i) {
            if (tables.entries[i].unit == current && tables.entries[i].assigns == assigns) {
                return;
            }
        }
        if (tables.numEntries == SchemaTables::kMaxTables) {
            tables.overflow = true;
            return;
        }
        if (assigns.value < SchemaTables::kMaxTables && tables.kindSlots[assigns.value] == SchemaTables::kNoSlot) {
            tables.kindSlots[assigns.value] = static_cast<std::uint8_t>(tables.numEntries);
        }
        tables.entries[tables.numEntries] = SchemaTables::Entry{current, assigns, currentPartitioned};
        ++tables.numEntries;
    }
};

SchemaTables collectSchemaTables() {
    SchemaTablesCollector collector;
    N2IO_UNUSED(dna3::introspect(&collector));
    return collector.tables;
}

// Inlined into each lookup, a measured exception: out of line its guard is
// a call a unit.
N2IO_FORCE_INLINE const SchemaTables& schemaTables() {
    static const SchemaTables tables = collectSchemaTables();
    return tables;
}

// The schema's record of `type`; nullptr for a type it does not know.
const SchemaTables::UnitEntry* declaredUnitEntry(n2io::UnitType type) {
    return schemaTables().unitEntry(type);
}

// The declaration of the one unit type the fragment's schema walk is scoped
// to: an attached extension's.
struct ScopedUnitCollector : n2io::SchemaVisitor {
    SchemaTables::UnitEntry entry;
    bool declared;

    explicit ScopedUnitCollector(n2io::UnitType type) :
        entry{type, true},
        declared{false} {
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        if (declared || metadata.type != entry.unit) {
            return;
        }
        declared = true;
        entry = SchemaTables::UnitEntry{metadata.type, (metadata.flags & n2io::flags::Partitioned) != 0u};
    }
};

// Whether the schemas `fragment` is read under declare `type`, and
// its record in `*entry`: the base schema's tables, else the fragment's
// schema walk scoped to the type at any version; a type neither declares is
// a partitioned table.
bool declaredUnit(const dna3::Fragment& fragment, n2io::UnitType type, SchemaTables::UnitEntry* entry) {
    const auto* declared = declaredUnitEntry(type);
    if (declared != nullptr) {
        *entry = *declared;
        return true;
    }
    const n2io::ExactUnitFilter scope{type, 0u};
    ScopedUnitCollector collector{type};
    N2IO_UNUSED(dna3::introspect(fragment, &collector, &scope));
    *entry = collector.entry;
    return collector.declared;
}

SchemaTables::UnitEntry unitEntryOf(const dna3::Fragment& fragment, n2io::UnitType type) {
    SchemaTables::UnitEntry entry{};
    N2IO_UNUSED(declaredUnit(fragment, type, &entry));
    return entry;
}

// The tables assigning one object type, each unit type once. The dna3
// schema assigns a kind from one table; `placed` is false when the schema
// does not place the kind (an extension's kind) or exceeds the bounds, and
// the walks then read every keyed table of the fragment.
struct KeyTableTypes {
    static constexpr std::size_t kMaxTables = 4u;

    n2io::UnitType types[kMaxTables];
    bool partitioned[kMaxTables];
    std::size_t numTypes;
    bool placed;

    // Whether the kind's activity can depend on the LOD source: a
    // Singleton table's entries are active at every LOD.
    bool readsSource() const {
        for (std::size_t i = 0; i < numTypes; ++i) {
            if (partitioned[i]) {
                return true;
            }
        }
        return !placed;
    }
};

KeyTableTypes tablesOf(n2io::ObjectType type) {
    KeyTableTypes tables{};
    tables.placed = true;
    const auto& all = schemaTables();
    if (all.overflow) {
        tables.placed = false;
        return tables;
    }
    for (std::size_t i = all.firstAssigning(type); i < all.numEntries; ++i) {
        if (all.entries[i].assigns != type) {
            continue;
        }
        if (tables.numTypes == KeyTableTypes::kMaxTables) {
            tables.placed = false;
            return tables;
        }
        tables.types[tables.numTypes] = all.entries[i].unit;
        tables.partitioned[tables.numTypes] = all.entries[i].partitioned;
        ++tables.numTypes;
    }
    if (tables.numTypes == 0u) {
        tables.placed = false;
    }
    return tables;
}

// Whether the unit at `id` of `type` is one LOD `lod` evaluates: a
// singleton's at id 0, a partitioned type's where its set holds `lod`. The
// unit 0 of a type no schema of the fragment declares may be a singleton's:
// evaluated at every LOD, so a cold one never passes as unevaluated.
bool evaluatedAt(const dna3::Fragment& fragment,
                 const dna3::LODSets& sets,
                 n2io::UnitType type,
                 n2io::UnitId id,
                 std::uint32_t lod) {
    SchemaTables::UnitEntry entry{};
    const bool declared = declaredUnit(fragment, type, &entry);
    if (declared && !entry.partitioned) {
        return id == 0u;
    }
    const dna3::LODSet set = impl::lodSetOf(sets, true, id);
    return (!declared && id == 0u) || set.activeAt(lod);
}

// Which partitioned units a TableScope admits: every one, or those whose
// chunk's set holds `lod` - a range of ids admitted whole, the walk asking
// one unit at a time. A type, not a member: a member costs a walk 0.4 to
// 0.8 percent of activeObjects (gcc 11 -O3, callgrind).
struct EveryChunk {
    bool admits(n2io::UnitId /*firstId*/, n2io::UnitId /*lastId*/) const {
        return true;
    }
};

struct ActiveChunks {
    const dna3::LODSets* sets;
    std::uint32_t lod;

    bool admits(n2io::UnitId firstId, n2io::UnitId lastId) const {
        return firstId != lastId || chunkActive(firstId);
    }

    // Out of line, and asked last by holds in tail position: the
    // asks that read no set (670 of a 9-kind sweep's 702) pay no frame for
    // it, 9.4K instructions a sweep.
    N2IO_NO_INLINE bool chunkActive(n2io::UnitId chunk) const {
        return impl::lodSetOf(*sets, true, chunk).activeAt(lod);
    }
};

// The scope of one query over a kind's tables: the units of the table
// types - a partitioned one that `chunks` admits, a singleton at id 0,
// within `units` when the query names units - so the walk reads them in one
// IndexTable pass and its skipped count is exactly the admitted cold units.
// A unit outside the scope is neither opened nor read.
template<class TChunks>
struct TableScope : n2io::ImageFilter {
    const KeyTableTypes* tables;
    av::ConstArrayView<n2io::UnitId> units;  // empty: every id
    TChunks chunks;

    TableScope(const KeyTableTypes* tables_, av::ConstArrayView<n2io::UnitId> units_, TChunks chunks_) :
        tables{tables_},
        units{units_},
        chunks{chunks_} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* /*context*/) const override {
        return holds(unit.type, unit.id, unit.id);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* /*context*/) const override {
        return holds(range.type, range.first, range.last);
    }

    // Whether a unit of `type` at an id firstId..lastId is in scope.
    bool holds(n2io::UnitType type, n2io::UnitId firstId, n2io::UnitId lastId) const {
        for (std::size_t t = 0; t < tables->numTypes; ++t) {
            if (tables->types[t] != type) {
                continue;
            }
            if (!tables->partitioned[t] && firstId != 0u) {
                return false;
            }
            if (units.size() != 0u) {
                const n2io::UnitId low = tables->partitioned[t] ? firstId : n2io::UnitId{0u};
                const n2io::UnitId high = tables->partitioned[t] ? lastId : n2io::UnitId{0u};
                std::size_t u = 0u;
                while (u < units.size() && (units[u] < low || units[u] > high)) {
                    ++u;
                }
                if (u == units.size()) {
                    return false;
                }
            }
            return !tables->partitioned[t] || chunks.admits(firstId, lastId);
        }
        return false;
    }
};

// The units of a kind's tables.
struct KindUnits {
    const KeyTableTypes* tables;

    bool operator()(n2io::UnitType type) const {
        for (std::size_t t = 0; t < tables->numTypes; ++t) {
            if (tables->types[t] == type) {
                return true;
            }
        }
        return false;
    }
};

struct KeyedUnits {
    bool operator()(n2io::UnitType type) const {
        const auto& all = schemaTables();
        return all.overflow || declaredUnitEntry(type) == nullptr || all.keys(type);
    }
};

// The units of the types a list names.
struct ListedUnits {
    av::ConstArrayView<n2io::UnitType> types;

    bool operator()(n2io::UnitType type) const {
        for (const n2io::UnitType listed : types) {
            if (listed == type) {
                return true;
            }
        }
        return false;
    }
};

struct PSDTableUnits {
    bool operator()(n2io::UnitType type) const {
        return type == dna3::units::expressionPhaseIdTable || type == dna3::units::psdDefinitionIdTable ||
               type == dna3::units::expressionIdTable;
    }
};

// A verdict's IndexTable pass: `loaded` is false once a unit `TChecked`
// names that the LOD `lod` evaluates - every one of them where `sets` is
// null - is not loaded, which ends the pass; until then, `counting`, `cold`
// counts the other units that are not loaded.
template<class TChecked>
struct UnitsLoaded : n2io::Enumerator {
    TChecked checked;
    const dna3::Fragment* fragment;
    const dna3::LODSets* sets;
    std::uint32_t lod;
    bool counting;
    bool loaded;
    n2io::SizeType cold;

    UnitsLoaded(TChecked checked_,
                const dna3::Fragment* fragment_,
                const dna3::LODSets* sets_,
                std::uint32_t lod_,
                bool counting_) :
        checked(checked_),
        fragment{fragment_},
        sets{sets_},
        lod{lod_},
        counting{counting_},
        loaded{true},
        cold{0u} {
    }

    bool visit(n2io::Unit unit) override {
        if (unit.status() == n2io::UnitStatus::Ready) {
            return true;
        }
        if (!checked(unit.type()) || (sets != nullptr && !evaluatedAt(*fragment, *sets, unit.type(), unit.id(), lod))) {
            cold += counting ? 1u : 0u;
            return true;
        }
        loaded = false;
        return false;
    }
};

// The units a walk under a scope skips: those it keeps that are not loaded.
struct ColdUnits : n2io::Enumerator {
    n2io::SizeType cold = 0u;

    bool visit(n2io::Unit unit) override {
        if (unit.status() != n2io::UnitStatus::Ready) {
            ++cold;
        }
        return true;
    }
};

// impl::unitsUnfetched over the unit types `admitted` admits. The PSD
// queries keep a compile-time predicate: the runtime list costs them 3 to 8
// percent more instructions.
template<class TAdmitted>
bool unitsUnfetched(const dna3::Fragment& fragment, TAdmitted admitted) {
    UnitsLoaded<TAdmitted> residency{admitted, &fragment, nullptr, 0u, false};
    fragment.enumerate(&residency);
    return !residency.loaded;
}

// Whether the walk under `scope` (null: every unit) that skipped `skipped`
// units read every unit its verdict covers. A null `sets`, or sets stating
// none read beside a descriptor not loaded, covers every unit; else every
// evaluated unit is loaded and as many units of `scope` are not loaded as
// the walk skipped. Out of line: inlined, the pass costs a query that
// skipped no unit 36 to 38 instructions under gcc 11 -O3.
template<class TChecked>
N2IO_NO_INLINE bool unitsLoaded(const dna3::Fragment& fragment,
                                const dna3::LODSets* sets,
                                TChecked checked,
                                std::uint32_t lod,
                                const n2io::ImageFilter* scope,
                                n2io::SizeType skipped) {
    dna3::LODSets settled{};
    const dna3::LODSets* evaluating = sets;
    if (sets != nullptr && sets->numChunks() == 0u) {
        settled = *sets;
        evaluating = impl::lodSetsUnfetched(fragment, &settled) ? nullptr : &settled;
    }
    UnitsLoaded<TChecked> residency{checked, &fragment, evaluating, lod, scope == nullptr};
    fragment.enumerate(&residency);
    if (!residency.loaded || scope == nullptr) {
        return residency.loaded && residency.cold >= skipped;
    }
    // A scope reading sets not held refuses the walk: not read.
    ColdUnits walked;
    return fragment.enumerate(&walked, scope) && walked.cold >= skipped;
}

// The verdict of the keyed-table walk under `scope` (null: every unit)
// that delivered `walked` into `delivery`: the table read's refusal, and
// incomplete when a unit `checked` names that the LOD `lod` evaluates - any
// of them where `sets` is null - is not loaded, or when fewer units of
// `scope` are not loaded than the walk skipped: one of them landed behind
// the walk. That is reported for any unit `scope` admits, one the query
// does not evaluate included - a keyless unit under no scope - and the next
// query reads the fragment as it then stands. The residency pass is taken
// only when the walk skipped a unit, so a resident fragment never pays it.
template<class TChecked>
void checkWalk(const dna3::Fragment& fragment,
               const dna3::LODSets* sets,
               const dna3::Result& walked,
               TChecked checked,
               const n2io::ImageFilter* scope,
               std::uint32_t lod,
               impl::Delivery* delivery) {
    if (walked.status == dna3::Status::Ok) {
        return;
    }
    delivery->refusal = impl::tableReadRefusal(walked, Status::Ok);
    if (delivery->incomplete || walked.status != dna3::Status::UnitNotResident) {
        return;
    }
    delivery->incomplete = !unitsLoaded(fragment, sets, checked, lod, scope, walked.data);
}

// One walk of the kind's tables under `scope`, its verdict into `delivery`
// (null: none taken).
template<class TVisit, class TChunks>
void walkTables(const dna3::Fragment& fragment,
                const dna3::LODSets* sets,
                const KeyTableTypes& tables,
                std::uint32_t lod,
                impl::Delivery* delivery,
                TVisit& visit,
                const TableScope<TChunks>& scope) {
    const auto walked = impl::forEachKeyTable(fragment, visit, &scope);
    if (delivery != nullptr) {
        checkWalk(fragment, sets, walked, KindUnits{&tables}, &scope, lod, delivery);
    }
}

// The keyed tables assigning `type` over the loaded units that may be
// active at `lod` - of `sets`, those whose set holds it -
// visit(metadata, ids, names, references) -> bool (false stops), units in
// IndexTable order (type-major, ids ascending), a singleton's one table at
// unit 0, in ONE walk under TableScope - never a pass per unit, which a
// hostile IndexTable's unit count would amplify. `delivery` (null: no
// verdict) receives the walk's verdict over the units of the kind's tables
// - over the keyed units for a kind the schema places in no table. A null
// `sets` reads every unit and takes the verdict over every unit.
template<class TVisit>
void forEachKeyTableOf(const dna3::Fragment& fragment,
                       const dna3::LODSets* sets,
                       n2io::ObjectType type,
                       std::uint32_t lod,
                       impl::Delivery* delivery,
                       TVisit&& visit) {
    const auto tables = tablesOf(type);
    if (!tables.placed) {
        // Every keyed table, the schema being the registry.
        const auto walked = impl::forEachKeyTable(fragment,
                                                  [&](const n2io::KeyTableMetadata& metadata,
                                                      const n2io::Buffer<const n2io::PersistentId>& ids,
                                                      const n2io::Buffer<n2io::Buffer<const char>>& names,
                                                      const n2io::KeyColumns& references) -> bool {
                                                      return metadata.assigns != type || visit(metadata, ids, names, references);
                                                  });
        if (delivery != nullptr) {
            checkWalk(fragment, sets, walked, KeyedUnits{}, nullptr, lod, delivery);
        }
        return;
    }
    if (sets != nullptr) {
        walkTables(fragment, sets, tables, lod, delivery, visit, TableScope<ActiveChunks>{&tables, {}, ActiveChunks{sets, lod}});
        return;
    }
    walkTables(fragment, sets, tables, lod, delivery, visit, TableScope<EveryChunk>{&tables, {}, EveryChunk{}});
}

}  // namespace

namespace impl {

bool unitsUnfetched(const dna3::Fragment& fragment, av::ConstArrayView<n2io::UnitType> types) {
    return dna3algo::unitsUnfetched(fragment, ListedUnits{types});
}

bool partitionedIn(const dna3::Fragment& fragment, n2io::UnitType type) {
    return unitEntryOf(fragment, type).partitioned;
}

bool assignedOnAxis(n2io::ObjectType type) {
    const auto& all = schemaTables();
    for (std::size_t i = all.firstAssigning(type); i < all.numEntries; ++i) {
        if (all.entries[i].assigns == type && all.entries[i].partitioned) {
            return true;
        }
    }
    return false;
}

bool placedOnAxis(n2io::UnitType type) {
    const SchemaTables::UnitEntry* entry = declaredUnitEntry(type);
    return entry == nullptr || entry->partitioned;
}

void checkKeyedWalk(const dna3::Fragment& fragment, const dna3::Result& walked, Delivery* delivery) {
    checkWalk(fragment, nullptr, walked, KeyedUnits{}, nullptr, 0u, delivery);
}

}  // namespace impl

LODRangeEnumerator::~LODRangeEnumerator() = default;

namespace {

// The sets of the unit of the key `unit`, read once, and whether its table
// is Partitioned; `status` the verdict lodsOf refuses with where it is not
// Ok.
struct UnitLODs {
    Status status;
    bool partitioned;
    dna3::LODSets sets;
};

UnitLODs unitLODsOf(const dna3::Fragment& fragment, n2io::UnitKey unit) {
    SchemaTables::UnitEntry entry{};
    if (!declaredUnit(fragment, unit.type, &entry)) {
        return UnitLODs{Status::UnknownUnit, false, {}};
    }
    UnitLODs read{Status::Ok, entry.partitioned, dna3::LODSets{fragment.descriptor()}};
    if (entry.partitioned && impl::lodSetsUnfetched(fragment, &read.sets)) {
        read.status = Status::Incomplete;
    }
    return read;
}

}  // namespace

Result lodsOf(const dna3::Fragment& fragment, n2io::UnitKey unit, LODRangeEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const UnitLODs read = unitLODsOf(fragment, unit);
    if (read.status != Status::Ok) {
        return Result{read.status, 0u};
    }
    // The one place a set's gaps are asked whether they can be read:
    // lodSetOf returns such a set as dna3::kNoLOD, which lodsOf refuses
    // apart from a chunk stating none.
    dna3::LODSet chunkSet{};
    if (read.partitioned && !read.sets.setOf(unit.id, &chunkSet)) {
        return Result{Status::ValidationFailed, 0u};
    }
    const dna3::LODSet set = impl::lodSetOf(read.sets, read.partitioned, unit.id);
    impl::Delivery delivery;
    const std::size_t length = impl::numRanges(set);
    for (std::size_t k = 0u; k < length && !delivery.stopped; ++k) {
        ++delivery.delivered;
        delivery.stopped = !enumerator->visit(impl::rangeOf(set, k));
    }
    return delivery.verdict();
}

bool activeAt(const dna3::Fragment& fragment, n2io::UnitKey unit, std::uint32_t lod) {
    const UnitLODs read = unitLODsOf(fragment, unit);
    return read.status == Status::Ok && impl::lodSetOf(read.sets, read.partitioned, unit.id).activeAt(lod);
}

Result activeObjects(const dna3::Fragment& fragment, n2io::ObjectType type, std::uint32_t lod, ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    dna3::LODSets sets{fragment.descriptor()};
    if (impl::lodSetsUnfetched(fragment, &sets) && tablesOf(type).readsSource()) {
        delivery.incomplete = true;
        return delivery.verdict();
    }
    if (!sets.readable() && tablesOf(type).readsSource()) {
        return Result{Status::ValidationFailed, 0u};
    }
    forEachKeyTableOf(fragment,
                      &sets,
                      type,
                      lod,
                      &delivery,
                      [&](const n2io::KeyTableMetadata& metadata,
                          const n2io::Buffer<const n2io::PersistentId>& ids,
                          const n2io::Buffer<n2io::Buffer<const char>>& /*names*/,
                          const n2io::KeyColumns& /*references*/) -> bool {
                          const auto unit = metadata.partitioned ? metadata.unitId : n2io::UnitId{0u};
                          const dna3::LODSet set = impl::lodSetOf(sets, metadata.partitioned, unit);
                          return !set.activeAt(lod) || impl::deliver(ids, unit, 0u, ids.length(), enumerator, &delivery);
                      });
    return delivery.verdict();
}

Result definedObjects(const dna3::Fragment& fragment, n2io::ObjectType type, ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::Delivery delivery;
    forEachKeyTableOf(fragment,
                      nullptr,
                      type,
                      0u,
                      &delivery,
                      [&](const n2io::KeyTableMetadata& metadata,
                          n2io::Buffer<const n2io::PersistentId> ids,
                          n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                          n2io::KeyColumns /*references*/) -> bool {
                          const auto unit = metadata.partitioned ? metadata.unitId : n2io::UnitId{0u};
                          return impl::deliver(ids, unit, 0u, ids.length(), enumerator, &delivery);
                      });
    return delivery.verdict();
}

Result inactiveObjects(const dna3::Fragment& fragment, av::ConstArrayView<std::uint32_t> lods, ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (lods.size() == 0u) {
        return Result{Status::InvalidConfig, 0u};
    }
    impl::Delivery delivery;
    dna3::LODSets sets{fragment.descriptor()};
    if (impl::lodSetsUnfetched(fragment, &sets)) {
        delivery.incomplete = true;
        return delivery.verdict();
    }
    if (!sets.readable()) {
        return Result{Status::ValidationFailed, 0u};
    }
    impl::forEachInactiveObject(
        fragment,
        sets,
        lods.size(),
        [&](std::size_t k, std::uint32_t* lod) {
            *lod = lods[k];
            return true;
        },
        enumerator,
        &delivery);
    return delivery.verdict();
}

namespace {

// The keyed-table entry that assigned `id`, searched over the tables of its
// kind: found(metadata, names, slot) is called AT MOST once, for the
// claiming table. `slot` indexes every column DECLARED parallel to the key,
// but a column may be authored SHORT - bounds-check slot before
// dereferencing.
template<class TFound>
void visitObjectSlot(const dna3::Fragment& fragment, n2io::PersistentId id, TFound&& found) {
    if (impl::isNull(id)) {
        return;
    }
    forEachKeyTableOf(fragment,
                      nullptr,
                      id.objectType(),
                      0u,
                      nullptr,
                      [&](const n2io::KeyTableMetadata& metadata,
                          n2io::Buffer<const n2io::PersistentId> ids,
                          n2io::Buffer<n2io::Buffer<const char>> names,
                          n2io::KeyColumns /*references*/) -> bool {
                          const auto slot = ids.slot(id);
                          if (slot == n2io::kInvalidSlot) {
                              return true;
                          }
                          found(metadata, names, slot);
                          return false;
                      });
}

}  // namespace

ObjectSlot objectSlot(const dna3::Fragment& fragment, n2io::PersistentId id) {
    ObjectSlot found{0u, n2io::kInvalidSlot};
    visitObjectSlot(
        fragment,
        id,
        [&](const n2io::KeyTableMetadata& metadata, n2io::Buffer<n2io::Buffer<const char>> /*names*/, n2io::LengthType slot) {
            found = ObjectSlot{metadata.partitioned ? metadata.unitId : n2io::UnitId{0u}, slot};
        });
    return found;
}

n2io::Buffer<const char> objectName(const dna3::Fragment& fragment, n2io::PersistentId id) {
    n2io::Buffer<const char> name;
    visitObjectSlot(
        fragment,
        id,
        [&](const n2io::KeyTableMetadata& /*metadata*/, n2io::Buffer<n2io::Buffer<const char>> names, n2io::LengthType slot) {
            if (slot < names.length()) {
                name = names[slot];
            }
        });
    return name;
}

n2io::Buffer<const char> objectName(const dna3::DNA& dna, n2io::PersistentId id) {
    const dna3::Fragment* owner = dna.find(id.assetId(), id.fragmentId());
    return owner == nullptr ? n2io::Buffer<const char>{} : objectName(*owner, id);
}

ObjectSlot objectSlot(const dna3::Fragment& fragment, n2io::PersistentId id, av::ConstArrayView<n2io::UnitId> units) {
    ObjectSlot found{0u, n2io::kInvalidSlot};
    if (impl::isNull(id)) {
        return found;
    }
    const auto tables = tablesOf(id.objectType());
    if (!tables.placed) {
        // The kind is placed by no table the schema knows: the whole-fragment
        // resolve, then the unit list decides.
        const auto anywhere = objectSlot(fragment, id);
        for (std::size_t u = 0; u < units.size() && anywhere.slot != n2io::kInvalidSlot; ++u) {
            if (units[u] == anywhere.unit) {
                return anywhere;
            }
        }
        return found;
    }
    if (units.size() == 0u) {
        return found;
    }
    auto visit = [&](const n2io::KeyTableMetadata& metadata,
                     n2io::Buffer<const n2io::PersistentId> ids,
                     n2io::Buffer<n2io::Buffer<const char>> /*names*/,
                     n2io::KeyColumns /*references*/) -> bool {
        const auto slot = ids.slot(id);
        if (slot == n2io::kInvalidSlot) {
            return true;
        }
        found = ObjectSlot{metadata.partitioned ? metadata.unitId : n2io::UnitId{0u}, slot};
        return false;
    };
    const TableScope<EveryChunk> scope{&tables, units, EveryChunk{}};
    N2IO_UNUSED(impl::forEachKeyTable(fragment, visit, &scope));
    return found;
}

namespace {

// The kernel's referrer hook for the read query: assembles the Referrer and
// hands it on; the delivery carries an enumerator's false across fragments.
struct ReferrerSink {
    const dna3::Fragment* fragment;
    ReferrerEnumerator* enumerator;
    impl::Delivery delivery;

    bool operator()(n2io::PersistentId owner,
                    const n2io::PersistentId& /*ref*/,
                    const n2io::ReferenceMetadata& metadata,
                    n2io::UnitKey unit) {
        const Referrer referrer{fragment, owner, unit.type, &metadata, dna3::subscriptsOf(metadata.path)};
        ++delivery.delivered;
        delivery.stopped = !enumerator->visit(referrer);
        return !delivery.stopped;
    }
};

using ReadWalk = impl::ReferrerWalk<n2io::ReferenceVisitor, impl::OneTarget, ReferrerSink>;

// One fragment's walk into `sink`; the fragment's residency folds into its
// delivery.
void referrersOf(const dna3::Fragment& fragment, const impl::OneTarget& target, ReferrerSink& sink) {
    sink.fragment = &fragment;
    ReadWalk walk{&target, &sink};
    const dna3::Result walked = dna3::introspect(fragment, &walk);
    sink.delivery.incomplete = sink.delivery.incomplete || walked.status != dna3::Status::Ok;
}

}  // namespace

Result referrers(const dna3::Fragment& fragment, n2io::PersistentId id, ReferrerEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    ReferrerSink sink{nullptr, enumerator, impl::Delivery{}};
    if (impl::isNull(id)) {
        sink.delivery.incomplete = !impl::everyUnitLoaded(fragment);
        return sink.delivery.verdict();
    }
    const impl::OneTarget target{id};
    referrersOf(fragment, target, sink);
    return sink.delivery.verdict();
}

n2io::PersistentId psdDefinitionOf(const dna3::Fragment& fragment, n2io::PersistentId control) {
    if (control == n2io::PersistentId{}) {
        return n2io::PersistentId{};
    }
    const auto phases = fragment.expressionPhases();
    const auto ids = phases.ids();
    const auto driving = phases.drivingControlIds();
    const n2io::LengthType numEntries = ids.length() < driving.length() ? ids.length() : driving.length();
    n2io::LengthType slot = n2io::kInvalidSlot;
    for (n2io::LengthType i = 0; i < numEntries; ++i) {
        if (driving[i] == control && !(ids[i] == n2io::PersistentId{})) {
            slot = i;
            break;
        }
    }
    if (slot == n2io::kInvalidSlot) {
        return n2io::PersistentId{};
    }
    slot = impl::splitChainEnd(ids, phases.functionTypes(), phases.inputPhaseIds(), slot);
    if (slot == n2io::kInvalidSlot) {
        return n2io::PersistentId{};
    }
    const n2io::LengthType definition = impl::tripletOfCorrective(fragment, ids[slot]).definition;
    return definition == n2io::kInvalidSlot ? n2io::PersistentId{} : fragment.psdDefinitions().ids()[definition];
}

Result psdLayerOf(const dna3::Fragment& fragment, n2io::PersistentId correctivePhase, dna3::MemoryResource* memRes) {
    if (unitsUnfetched(fragment, PSDTableUnits{})) {
        return Result{Status::Incomplete, 0u};
    }
    const impl::Triplet triplet = impl::tripletOfCorrective(fragment, correctivePhase);
    if (triplet.definition == n2io::kInvalidSlot) {
        return Result{Status::InvalidTarget, 0u};
    }
    if (!impl::scratchHolds(fragment.expressionPhases().ids()) || !impl::scratchHolds(fragment.psdDefinitions().ids()) ||
        !impl::scratchHolds(fragment.expressions().expressionPhaseIds())) {
        return Result{Status::ValidationFailed, 0u};
    }
    impl::PSDLayerWalk walk{fragment, pma::PolyAllocator<char>{memRes}};
    const n2io::LengthType complex = impl::keyedSlot(walk.phaseGraph().phases(), triplet.complex);
    if (!walk.settle(complex)) {
        return Result{Status::CorrectiveChainBroken, 0u};
    }
    return Result{Status::Ok, walk.layerOf(complex)};
}

Result psdLayers(const dna3::Fragment& fragment, PSDLayerEnumerator* enumerator, dna3::MemoryResource* memRes) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (unitsUnfetched(fragment, PSDTableUnits{})) {
        return Result{Status::Incomplete, 0u};
    }
    if (!impl::scratchHolds(fragment.expressionPhases().ids()) || !impl::scratchHolds(fragment.psdDefinitions().ids()) ||
        !impl::scratchHolds(fragment.expressions().expressionPhaseIds())) {
        return Result{Status::ValidationFailed, 0u};
    }
    impl::PSDLayerWalk walk{fragment, pma::PolyAllocator<char>{memRes}};
    const impl::PhaseGraph& graph = walk.phaseGraph();
    const impl::IdColumn& ids = graph.definitions().ids;
    for (n2io::LengthType d = 0; d < ids.length(); ++d) {
        if (!impl::isNull(ids[d]) && !walk.settle(graph.complexOf(impl::TripletKey{d, 0u}))) {
            return Result{Status::CorrectiveChainBroken, 0u};
        }
    }
    impl::Delivery delivery;
    for (n2io::LengthType d = 0; d < ids.length() && !delivery.stopped; ++d) {
        if (!impl::isNull(ids[d])) {
            ++delivery.delivered;
            delivery.stopped = !enumerator->visit(ids[d], walk.layerOf(graph.complexOf(impl::TripletKey{d, 0u})));
        }
    }
    return delivery.verdict();
}

Result referrers(const dna3::DNA& dna, n2io::PersistentId id, ReferrerEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const impl::OneTarget target{id};
    ReferrerSink sink{nullptr, enumerator, impl::Delivery{}};
    const auto fragments = dna.fragments();
    for (std::size_t i = 0; i < fragments.size() && !sink.delivery.stopped; ++i) {
        if (impl::isNull(id)) {
            sink.delivery.incomplete = sink.delivery.incomplete || !impl::everyUnitLoaded(*fragments[i]);
        } else {
            referrersOf(*fragments[i], target, sink);
        }
    }
    return sink.delivery.verdict();
}

namespace {

// Whether `unit`, a handle Fragment::enumerate hands, is a delta-block
// unit the enumeration does not mark Unknown; a twin at a version nothing
// declares is passed by, as a read walk reads nothing of it.
bool isDeltaBlockUnit(const n2io::Unit& unit) {
    return unit.type() == dna3::units::deltaBlock && (unit.flags() & n2io::flags::Unknown) == 0u;
}

// The delta-block units of the fragment in one IndexTable pass: the
// resident ids ascending (the table is identity-sorted, and one version
// is one span), the first kCapacity distinct ones - a fragment's chunks
// have no bound - `overflow` when more follow, `unfetched` when one is not
// Ready.
struct DeltaBlockUnits : n2io::Enumerator {
    static constexpr std::size_t kCapacity = static_cast<std::size_t>(dna3::kMaxNumLODs) + 1u;

    n2io::UnitId ids[kCapacity];
    std::size_t numIds;
    bool overflow;
    bool unfetched;

    DeltaBlockUnits() :
        ids{},
        numIds{0u},
        overflow{false},
        unfetched{false} {
    }

    bool visit(n2io::Unit unit) override {
        if (!isDeltaBlockUnit(unit)) {
            return true;
        }
        if (unit.status() != n2io::UnitStatus::Ready) {
            unfetched = true;
            return true;
        }
        const auto id = unit.id();
        for (std::size_t i = 0; i < numIds; ++i) {
            if (ids[i] == id) {
                return true;
            }
        }
        if (numIds == kCapacity) {
            overflow = true;
            return true;
        }
        ids[numIds] = id;
        ++numIds;
        return true;
    }
};

// The order delta-block units join in: dna3algo::coarser over their sets,
// a delta-block unit's id being its chunk.
struct JoinOrder {
    struct Key {
        dna3::LODSet set;
        n2io::UnitId unit;
    };

    const dna3::LODSets* sets;

    Key keyOf(n2io::UnitId unit) const {
        const dna3::LODSet set = impl::lodSetOf(*sets, true, unit);
        return Key{set, unit};
    }

    static bool joinsBefore(const Key& a, const Key& b) {
        return coarser(a.set, a.unit, b.set, b.unit);
    }
};

bool joinsBefore(const JoinOrder& order, n2io::UnitId a, n2io::UnitId b) {
    return JoinOrder::joinsBefore(order.keyOf(a), order.keyOf(b));
}

// `units` ordered so the last joins first: one pass tests the order as
// gathered, and only a layout out of it is keyed and sorted.
void orderByJoin(const JoinOrder& order, DeltaBlockUnits* units) {
    using Key = JoinOrder::Key;
    bool ordered = true;
    Key previous{};
    for (std::size_t u = 0u; u < units->numIds && ordered; ++u) {
        const Key key = order.keyOf(units->ids[u]);
        ordered = u == 0u || !JoinOrder::joinsBefore(previous, key);
        previous = key;
    }
    if (ordered) {
        return;
    }
    Key keys[DeltaBlockUnits::kCapacity];
    for (std::size_t u = 0u; u < units->numIds; ++u) {
        keys[u] = order.keyOf(units->ids[u]);
    }
    std::sort(keys, keys + units->numIds, [](const Key& a, const Key& b) { return JoinOrder::joinsBefore(b, a); });
    for (std::size_t u = 0u; u < units->numIds; ++u) {
        units->ids[u] = keys[u].unit;
    }
}

// The resident delta-block unit joining next after `after` - the first to
// join when `fromTop` - in one IndexTable pass: the walk a table past
// DeltaBlockUnits' capacity takes, one pass per unit: quadratic in the
// fragment's delta-block units, reached by a fragment holding delta blocks
// in more chunks than kCapacity.
struct NextUnitToJoin : n2io::Enumerator {
    const JoinOrder* order;
    n2io::UnitId after;
    bool fromTop;
    n2io::UnitId found;
    bool any;

    NextUnitToJoin(const JoinOrder* order_, n2io::UnitId after_, bool fromTop_) :
        order{order_},
        after{after_},
        fromTop{fromTop_},
        found{0u},
        any{false} {
    }

    bool visit(n2io::Unit unit) override {
        if (!isDeltaBlockUnit(unit) || unit.status() != n2io::UnitStatus::Ready) {
            return true;
        }
        const auto id = unit.id();
        if ((fromTop || joinsBefore(*order, after, id)) && (!any || joinsBefore(*order, id, found))) {
            found = id;
            any = true;
        }
        return true;
    }
};

// Whether a block of `group` at `unit` lists `control`, before column
// `before` of block `beforeBlock` when `unit` is that block's own.
bool listedAt(const dna3::Fragment& fragment,
              n2io::PersistentId group,
              n2io::UnitId unit,
              n2io::PersistentId control,
              n2io::LengthType beforeBlock,
              n2io::LengthType before) {
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    const auto numBlocks = blocks.length();
    for (n2io::LengthType b = 0; b < numBlocks && b <= beforeBlock; ++b) {
        if (!(blocks[b].deltaGroupId() == group)) {
            continue;
        }
        const auto controls = blocks[b].controlIds();
        const auto width = b == beforeBlock ? (before < controls.length() ? before : controls.length()) : controls.length();
        for (n2io::LengthType k = 0; k < width; ++k) {
            if (controls[k] == control) {
                return true;
            }
        }
    }
    return false;
}

// The controls delivered so far: the join's dedup set while it fits - a
// well-formed group is tens to hundreds of controls wide - and, once a
// group outgrows it, the controls it holds are still known duplicates
// while the rest are checked by the block scans.
struct Joined {
    static constexpr std::size_t kCapacity = 512u;

    n2io::PersistentId ids[kCapacity];
    std::size_t numIds;
    bool overflow;

    Joined() :
        ids{},
        numIds{0u},
        overflow{false} {
    }

    // The ordinal half first: a group's controls share their fragment's
    // half, so one compare tells most ids apart.
    bool has(n2io::PersistentId id) const {
        for (std::size_t i = 0; i < numIds; ++i) {
            if (ids[i].lo == id.lo && ids[i].hi == id.hi) {
                return true;
            }
        }
        return false;
    }

    void add(n2io::PersistentId id) {
        if (numIds == kCapacity) {
            overflow = true;
            return;
        }
        ids[numIds] = id;
        ++numIds;
    }
};

// The join's one unit: every block of `group` at `unit`, each control
// delivered unless a block joining earlier (`listedAbove`) or an earlier
// column of this unit lists it. Whether the enumerator never stopped.
template<class TListedAbove>
bool joinUnit(const dna3::Fragment& fragment,
              n2io::PersistentId group,
              n2io::UnitId unit,
              ObjectEnumerator& enumerator,
              impl::Delivery& delivery,
              Joined& joined,
              TListedAbove&& listedAbove) {
    const auto blocks = fragment.deltaBlocks(unit).blocks();
    const auto numBlocks = blocks.length();
    for (n2io::LengthType b = 0; b < numBlocks; ++b) {
        if (!(blocks[b].deltaGroupId() == group)) {
            continue;
        }
        const auto controls = blocks[b].controlIds();
        const auto width = controls.length();
        for (n2io::LengthType k = 0; k < width; ++k) {
            if (impl::isNull(controls[k]) || joined.has(controls[k])) {
                continue;
            }
            if (joined.overflow && (listedAt(fragment, group, unit, controls[k], b, k) || listedAbove(unit, controls[k]))) {
                continue;
            }
            joined.add(controls[k]);
            ++delivery.delivered;
            if (!enumerator.visit(controls[k], ObjectSlot{unit, b})) {
                delivery.stopped = true;
                return false;
            }
        }
    }
    return true;
}

// The join of `group`'s blocks over `units` in `order`.
Result joinGroup(const dna3::Fragment& fragment,
                 n2io::PersistentId group,
                 const JoinOrder& order,
                 DeltaBlockUnits* units,
                 ObjectEnumerator& enumerator,
                 impl::Delivery delivery) {
    Joined joined;
    if (!units->overflow) {
        orderByJoin(order, units);
        for (std::size_t u = units->numIds; u > 0u; --u) {
            const auto listedAbove = [&](n2io::UnitId /*unit*/, n2io::PersistentId control) {
                for (std::size_t v = units->numIds; v > u; --v) {
                    if (listedAt(fragment, group, units->ids[v - 1u], control, n2io::kInvalidSlot, 0u)) {
                        return true;
                    }
                }
                return false;
            };
            if (!joinUnit(fragment, group, units->ids[u - 1u], enumerator, delivery, joined, listedAbove)) {
                break;
            }
        }
        return delivery.verdict();
    }
    // Past the capacity: the table is walked in join order one pass per
    // unit, and the blocks joining before a unit are found by a pass per
    // control.
    const auto listedAbove = [&](n2io::UnitId unit, n2io::PersistentId control) {
        struct Above : n2io::Enumerator {
            const dna3::Fragment* fragment;
            const JoinOrder* order;
            const n2io::PersistentId* group;
            const n2io::PersistentId* control;
            n2io::UnitId unit;
            bool listed;

            bool visit(n2io::Unit u) override {
                if (!isDeltaBlockUnit(u) || u.status() != n2io::UnitStatus::Ready || !joinsBefore(*order, u.id(), unit)) {
                    return true;
                }
                listed = listedAt(*fragment, *group, u.id(), *control, n2io::kInvalidSlot, 0u);
                return !listed;
            }
        };
        Above above;
        above.fragment = &fragment;
        above.order = &order;
        above.group = &group;
        above.control = &control;
        above.unit = unit;
        above.listed = false;
        fragment.enumerate(&above);
        return above.listed;
    };
    n2io::UnitId current = 0u;
    for (bool fromTop = true;; fromTop = false) {
        NextUnitToJoin next{&order, current, fromTop};
        fragment.enumerate(&next);
        if (!next.any) {
            break;
        }
        current = next.found;
        if (!joinUnit(fragment, group, current, enumerator, delivery, joined, listedAbove)) {
            break;
        }
    }
    return delivery.verdict();
}

}  // namespace

Result deltaGroupControls(const dna3::Fragment& fragment, n2io::PersistentId group, ObjectEnumerator* enumerator) {
    if (enumerator == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    DeltaBlockUnits units;
    fragment.enumerate(&units);
    impl::Delivery delivery;
    delivery.incomplete = units.unfetched;
    if (impl::isNull(group)) {
        return delivery.verdict();
    }
    dna3::LODSets sets{fragment.descriptor()};
    if (impl::lodSetsUnfetched(fragment, &sets)) {
        delivery.incomplete = true;
        return delivery.verdict();
    }
    if (!sets.readable()) {
        return Result{Status::ValidationFailed, 0u};
    }
    return joinGroup(fragment, group, JoinOrder{&sets}, &units, *enumerator, delivery);
}

}  // namespace dna3algo
