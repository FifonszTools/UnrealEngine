// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/DependencyWalker.h"
#include "n2io/Filter.h"
#include "n2io/ImageImpl.h"
#include "n2io/Macros.h"
#include "n2io/Manifest.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/UnitRanges.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// What a WithDependenciesFilter whose guard tripped returns, stated by the
// operation it serves so that the unit stays: NotNeeded where the filter
// names what is dropped (an evict), Needed where it names what is kept (a
// load).
enum class Unsettled : std::uint8_t {
    NotNeeded,
    Needed
};

// Dependency closure over `base`, which selects what `selection` says: a
// unit is needed when `base` needs it, or needs a unit whose DependsOn
// pulls it at an id the relation maps onto - an iterative walk over ranges
// of ids, each (type, version)'s visited ids held as ranges. `base`'s range
// ask prunes: a range it refuses holds no needed dependent. Where the query
// asked about states its table, a range `base` accepts is confirmed by
// `base`'s unit ask over the table's entries in it, up to the first needed,
// so a dependent the table does not store makes nothing needed; a range
// ask, or a query stating no table, takes the range's verdict. The walk
// goes on past a range whatever its verdict: a chain through a unit not
// stored still reaches a stored one.
//
// The ids of a query come from attacker-controlled Index entries (filters
// run at manifest parse, BEFORE any layout gate), and the walk costs a
// constant of the schema whatever they are: the built-in relations cut the
// id axis at the two ends queried alone and a Singleton dependent at id 0,
// so the ranges walked are joined from four pieces of it - id 0, the ids
// below the query, the query, the ids above it - and `base` is asked about
// at most four ranges of each unit, none holding an id of another. A
// confirm asks `base` once an entry of the ranges it accepted: over a
// relation wider than Same that is up to the partition's entries a query,
// so a manifest of N entries costs up to N squared unit asks.
//
// A relation whose ranges never settle is a defect the walk guards: an
// assert at the first range lying as far from the query as the relation
// contract lets no chain reach - the walk asks `base` about every range
// nearer than that, and over the built-in relations a chain crosses each
// unit's four pieces once at most. The ranges one edge visits lengthen no
// chain: the guard bounds the chain, never the ranges a relation visits
// per call. Without asserts the verdict is then `unsettled`, whatever
// `base` holds.
//
// `base` must outlive the filter. A query `base` accepts outright, or of a
// Singleton past id 0, takes no memory; any other holds two worklists over
// `allocator`, which stay empty for a unit nothing depends on, and returns
// what they took.
template<class TSchema, class TAllocator = std::allocator<UnitKeyRange>>
class WithDependenciesFilter : public ImageFilter {
public:
    WithDependenciesFilter(const ImageFilter* base, Unsettled unsettled, Selection selection, const TAllocator& allocator) :
        base_{base},
        allocator_{allocator},
        unsettled_{unsettled},
        selection_{selection} {
    }

    // A Singleton has no unit past id 0 to need.
    bool isUnitNeeded(const UnitQuery& unit, const FilterContext* context) const override {
        if (isSingletonUnit<TSchema>(unit.type) && unit.id != 0u) {
            return false;
        }
        return base_->isUnitNeeded(unit, context) || isDependentNeeded(UnitRangeQuery{unit}, unit.table, context);
    }

    bool isUnitRangeNeeded(const UnitRangeQuery& range, const FilterContext* context) const override {
        assert(range.first <= range.last && "WithDependenciesFilter: a range whose ends are reversed");
        UnitRangeQuery asked = range;
        if (isSingletonUnit<TSchema>(range.type)) {
            if (range.first != 0u) {
                return false;
            }
            asked.last = 0u;
        }
        return base_->isUnitRangeNeeded(asked, context) || isDependentNeeded(asked, nullptr, context);
    }

private:
    using Ranges = std::vector<UnitKeyRange, TAllocator>;

    // Whether `base` may need a unit that depends on one of `range`; of the
    // entries of `table` alone where it is not null.
    bool isDependentNeeded(const UnitRangeQuery& range, const IndexTable* table, const FilterContext* context) const {
        const UnitType type = range.type;
        const VersionType version = range.version;
        Ranges pending{allocator_};
        Ranges visited{allocator_};
        Visit visit{&pending, &visited, UnitKeyRange{UnitKey{type, version, range.first}, UnitKey{type, version, range.last}}};
        DependencyWalker<TSchema>::forEachDependentRange(type, version, range.first, range.last, selection_, visit);
        const std::size_t unitLength = impl::LoadClosurePack<typename TSchema::Units>::kLength + 1u;
        // pending[next..roundEnd) lie `edges` edges from the query, the
        // ranges behind them one more.
        std::size_t edges = 1u;
        std::size_t roundEnd = pending.size();
        for (std::size_t next = 0u; next != pending.size(); ++next) {
            if (next == roundEnd) {
                ++edges;
                roundEnd = pending.size();
                if (edges == 4u * unitLength * unitLength) {
                    assert(false && "WithDependenciesFilter: a relation whose ranges never settle");
                    return unsettled_ == Unsettled::Needed;
                }
            }
            const UnitKeyRange q = pending[next];
            const UnitRangeQuery dependents{q.first.type,
                                            q.first.version,
                                            q.first.id,
                                            q.last.id,
                                            range.assetId,
                                            range.fragmentId};
            if (base_->isUnitRangeNeeded(dependents, context) &&
                (table == nullptr || isStoredDependentNeeded(*table, dependents, context))) {
                return true;
            }
            DependencyWalker<TSchema>::forEachDependentRange(q.first.type,
                                                             q.first.version,
                                                             q.first.id,
                                                             q.last.id,
                                                             selection_,
                                                             visit);
        }
        return false;
    }

    // Whether `base` needs an entry of `table` whose key `range` holds.
    bool isStoredDependentNeeded(const IndexTable& table, const UnitRangeQuery& range, const FilterContext* context) const {
        const impl::SlotSpan span = impl::slotsOfKeyRange(
            table,
            range.assetId,
            range.fragmentId,
            UnitKeyRange{UnitKey{range.type, range.version, range.first}, UnitKey{range.type, range.version, range.last}});
        impl::IndexQuery query{&table};
        for (LengthType slot = span.from; slot < span.to; ++slot) {
            if (base_->isUnitNeeded(query.of<TSchema>(table.indices[slot]), context)) {
                return true;
            }
        }
        return false;
    }

    static bool precedes(const UnitKeyRange& a, const UnitKeyRange& b) {
        return a.first.type < b.first.type || (a.first.type == b.first.type && a.first.version < b.first.version);
    }

    struct Unvisited {
        Ranges* pending;
        UnitType type;
        VersionType version;

        void operator()(UnitId first, UnitId last) {
            pending->push_back(UnitKeyRange{UnitKey{type, version, first}, UnitKey{type, version, last}});
        }
    };

    // The walker's visitor: the ids of a range not visited before join the
    // visited ranges - ordered by (type, version, first) - and the
    // worklist, so the ids a self edge repeats are dropped and a cycle of
    // edges ends: every unit on one joins every member's closure. `queried`,
    // which `base` was asked about ahead of the walk, is visited from the
    // first range on.
    struct Visit {
        Ranges* pending;
        Ranges* visited;
        UnitKeyRange queried;

        void operator()(UnitType type, VersionType version, UnitId first, UnitId last) {
            if (visited->empty()) {
                visited->push_back(queried);
            }
            const UnitKeyRange range{UnitKey{type, version, first}, UnitKey{type, version, last}};
            const auto ofUnit = std::equal_range(visited->begin(), visited->end(), range, precedes);
            Unvisited unvisited{pending, type, version};
            impl::keepRange(visited,
                            static_cast<std::size_t>(ofUnit.first - visited->begin()),
                            static_cast<std::size_t>(ofUnit.second - visited->begin()),
                            range,
                            unvisited);
        }
    };

    const ImageFilter* base_;
    TAllocator allocator_;
    Unsettled unsettled_;
    Selection selection_;
};

}  // namespace n2io
