// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// dna3 filters, templated impl: the dna3 policy shared by the public filters
// and their extension mirrors. The dependency-closure BFS is
// n2io::WithDependenciesFilter, bound here to MemoryResource-backed
// worklists and, over chunks, to ChunkSchema.

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/FiltersImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/DNA.h"
#include "dna3/Filters.h"
#include "dna3/LODSets.h"
#include "dna3/types/Aliases.h"

#include <n2io/ByteOrderSwap.h>
#include <n2io/Filter.h>
#include <n2io/Flags.h>
#include <n2io/Image.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/TypeList.h>
#include <n2io/UnitRanges.h>
#include <n2io/WithDependenciesFilter.h>

#include <pma/TypeDefs.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace dna3 {

class Fragment;

namespace impl {

// What a DNA3 verb states to the filters it asks about one fragment's
// units: its LOD statement where Held - one stating nothing where the
// fragment holds no Descriptor or is none - else why it is not: Unfetched
// where the Descriptor is held and not Ready, Unread where no fragment is
// installed yet (a manifest load, a DNA load's first survival ask) or
// lodSetsWithinUnit refuses the Descriptor's LOD columns. It lives on the stack of the one
// verb asking, which hands it to every filter it asks; a filter reading the
// statement casts it. A filter whose answer depends on a statement the
// context does not hold sets `unanswered`, and the verb refuses.
struct DNA3API_TYPE FragmentContext : n2io::FilterContext {
    enum class Sets : std::uint8_t {
        Held,
        Unfetched,
        Unread,
    };

    explicit FragmentContext(Sets sets_) :
        sets{sets_},
        unanswered{false},
        activeFor{nullptr},
        lowestActive{0u},
        changedImage{nullptr} {
    }

    // The fragment's statement, read once: the columns' extents by offset
    // within the Descriptor's bytes, then the statement. It ends with the
    // statement: a structural edit, clean, fetch, evict or load.
    DNA3API_MEMBER explicit FragmentContext(const Fragment& fragment);

    // Whether `asked`, a filter asking under this context, answers over a
    // statement it does not hold: the dry ask over `fragment`'s partition a
    // verb acting before it asks runs where the context is Unfetched or
    // Unread; false at once elsewhere.
    DNA3API_MEMBER bool answersUnheld(const Fragment& fragment, const n2io::ImageFilter* asked) const;

    Sets sets;
    mutable bool unanswered;
    LODSets statement;
    // The lowest chunk whose set is active at a LOD the LODFilter `activeFor`
    // selects, numChunks where none does, kept for the last LODFilter to
    // ask about a range of chunks: a verb walks the chunks for it once, not
    // once an ask, as a dependency closure asks about every chunk from 0.
    mutable const n2io::ImageFilter* activeFor;
    mutable n2io::UnitId lowestActive;
    // Where a load's partition is one ChangedPartitions holds: the image the
    // load fills, or the one held by a shell it streams into; it outlives
    // the load's last ask. Null elsewhere.
    const n2io::ResidentImage* changedImage;
};

// A verb's scope: `filter` asked as it is, whatever context it is handed,
// with the scope's own: `fragment`'s, read only where `filter` is not null
// (null asks nothing), or `sets` where no fragment is installed yet. A unit
// query naming no declaration (flags::Unknown) is handed on under the
// declaration the extensions attached to `declaring` state, where one does:
// n2io forms every query of the base schema alone. `declaring`: the fragment
// whose image the verb reads or writes where it is not `fragment_` (a load,
// whose LOD sets are its required units'); null: `fragment_`.
class DNA3API_TYPE FragmentScope final : public n2io::ImageFilter {
public:
    DNA3API_MEMBER FragmentScope(const Fragment& fragment_,
                                 const n2io::ImageFilter* filter_,
                                 const Fragment* declaring_ = nullptr,
                                 const n2io::ResidentImage* changedImage = nullptr);

    FragmentScope(FragmentContext::Sets sets,
                  const n2io::ImageFilter* filter_,
                  const n2io::ResidentImage* changedImage = nullptr) :
        filter{filter_},
        subject{nullptr},
        declaring{nullptr},
        generation{nullptr},
        captured{0u},
        context{sets} {
        context.changedImage = changedImage;
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* /*context*/) const override {
        if (generation != nullptr && *generation != captured) {
            recapture();
        }
        if ((unit.flags & n2io::flags::Unknown) != 0u && declaring != nullptr) {
            return isAttachedUnitNeeded(unit);
        }
        return filter->isUnitNeeded(unit, &context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* /*context*/) const override {
        if (generation != nullptr && *generation != captured) {
            recapture();
        }
        return filter->isUnitRangeNeeded(range, &context);
    }

    DNA3API_MEMBER n2io::UnitKeyRange keyRange() const override;

    // The scope a verb hands on: null where `filter` is.
    const n2io::ImageFilter* scope() const {
        return filter != nullptr ? this : nullptr;
    }

    // The dry ask over `fragment`, the fragment the scope was read from.
    bool answersUnheld(const Fragment& fragment) const {
        return filter != nullptr && context.answersUnheld(fragment, this);
    }

    // Whether an answer given under the scope stood on a statement it does
    // not hold.
    bool unanswered() const {
        return context.unanswered;
    }

private:
    // Measured exception: out of line, the ask inline, as a walk asks once
    // a unit: an enumerate under LODFilter(4) costs 62,614 instructions,
    // 64,368 with the ask out of line (callgrind, gcc-11 -O3).
    DNA3API_MEMBER void recapture() const;
    // Out of line: the attached extensions' walk is folded once an ask.
    DNA3API_MEMBER bool isAttachedUnitNeeded(const n2io::UnitQuery& unit) const;

    const n2io::ImageFilter* filter;
    // A Mutable backing's generation, which every structural edit advances:
    // an ask behind one takes the statement again, its unanswered flag
    // kept, as a table edit's sink may resize (the store moves).
    const Fragment* subject;
    // Null where `filter` is or no fragment is installed yet.
    const Fragment* declaring;
    const std::uint64_t* generation;
    mutable std::uint64_t captured;
    mutable FragmentContext context;
};

// A LOD selection over TSchema, of the units `inner` keeps: the rule
// filters::LODFilter states. The filter holds the selection as its ranges
// of LODs, ascending and apart, built at construction.
template<class TSchema>
class LODFilter : public n2io::ImageFilter {
public:
    explicit LODFilter(std::uint32_t lod, const n2io::ImageFilter* inner_ = nullptr, MemoryResource* memRes = nullptr) :
        LODFilter{lod, lod, inner_, memRes} {
    }

    // Max detail = numerically smallest LOD; min detail = largest. Range
    // inclusive, any uint32 endpoint public input. Reversed endpoints
    // select nothing.
    LODFilter(std::uint32_t maxDetailLOD,
              std::uint32_t minDetailLOD,
              const n2io::ImageFilter* inner_ = nullptr,
              MemoryResource* memRes = nullptr) :
        selected{PolyAllocator<n2io::UnitIdRange>{memRes}},
        inner{inner_} {
        if (maxDetailLOD <= minDetailLOD) {
            selected.push_back(n2io::UnitIdRange{maxDetailLOD, minDetailLOD});
        }
    }

    // The LODs listed, sorted, held as the runs of consecutive ones.
    LODFilter(av::ArrayView<const std::uint32_t> lods,
              const n2io::ImageFilter* inner_ = nullptr,
              MemoryResource* memRes = nullptr) :
        selected{PolyAllocator<n2io::UnitIdRange>{memRes}},
        inner{inner_} {
        pma::Vector<std::uint32_t> sorted{lods.begin(), lods.end(), PolyAllocator<std::uint32_t>{memRes}};
        std::sort(sorted.begin(), sorted.end());
        std::size_t i = 0u;
        while (i != sorted.size()) {
            const std::uint32_t first = sorted[i];
            std::uint32_t last = first;
            for (++i; i != sorted.size() && sorted[i] - last <= 1u; ++i) {
                last = sorted[i];
            }
            selected.push_back(n2io::UnitIdRange{first, last});
        }
    }

    LODFilter(LODFilter&&) = default;
    LODFilter& operator=(LODFilter&&) = default;
    LODFilter(const LODFilter&) = delete;
    LODFilter& operator=(const LODFilter&) = delete;
    ~LODFilter() override = default;

    // The inner filter is asked first: over a statement the context does
    // not hold, a unit it refuses is refused whatever the statement, and
    // the context records nothing for it.
    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return (inner == nullptr || inner->isUnitNeeded(unit, context)) &&
               byKind(unit, [this, context](const n2io::UnitRangeQuery& keys) { return keeps(keys, context); });
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        return (inner == nullptr || inner->isUnitRangeNeeded(range, context)) &&
               byKind(range, [this, context](const n2io::UnitRangeQuery& keys) { return keeps(keys, context); });
    }

    bool hasInner() const {
        return inner != nullptr;
    }

    // Whether the sets of `fragment`, Held for any unit but a Singleton's,
    // keep a unit `asked` holds, by its kind (byKind).
    template<class TQuery>
    bool statedKeeps(const TQuery& asked, const FragmentContext& fragment) const {
        return byKind(asked, [this, &fragment](const n2io::UnitRangeQuery& keys) {
            return chunksKeep(keys.first, keys.last, fragment);
        });
    }

private:
    enum class Kind : std::uint8_t {
        Singleton,
        Partitioned,
        Either,
    };

    // TSchema's declaration of the type decides where TSchema declares it, at
    // any version (a declared type is Singleton or Partitioned at every
    // version alike); a type it does not declare is Partitioned where `bits`
    // state flags::Partitioned, else Either.
    static Kind kindOf(n2io::UnitType type, n2io::FlagsType bits) {
        if (n2io::isSingletonUnit<TSchema>(type)) {
            return Kind::Singleton;
        }
        return (bits & n2io::flags::Partitioned) != 0u || n2io::impl::UnitTypeIn<typename TSchema::Units>::holds(type)
                   ? Kind::Partitioned
                   : Kind::Either;
    }

    static Kind kindOf(const n2io::UnitQuery& unit) {
        return kindOf(unit.type, unit.flags);
    }

    // A range states no bits: n2io::UnitRangeQuery carries no entry.
    static Kind kindOf(const n2io::UnitRangeQuery& range) {
        return kindOf(range.type, n2io::FlagsType{});
    }

    // A Singleton is kept at id 0 alone, whatever the selection; a
    // Partitioned unit as `partitioned` keeps its ids; an Either unit at id 0
    // and as `partitioned` keeps its ids, so a range never refuses a unit
    // its ask keeps.
    template<class TQuery, class F>
    static bool byKind(const TQuery& asked, F partitioned) {
        const n2io::UnitRangeQuery keys{asked};
        const Kind kind = kindOf(asked);
        if (kind != Kind::Partitioned && keys.first == 0u) {
            return true;
        }
        return kind != Kind::Singleton && partitioned(keys);
    }

    // Whether a chunk of first..last has a set active at a LOD selected - a
    // chunk past the columns, or whose gaps cannot be read, is active at
    // none. One chunk costs its gaps; a range of them the chunks from its
    // first past the lowest active, which the context holds.
    bool chunksKeep(n2io::UnitId first, n2io::UnitId last, const FragmentContext& fragment) const {
        const std::size_t chunks = fragment.statement.numChunks();
        if (first > last || first >= chunks) {
            return false;
        }
        if (first == last) {
            return activeAt(first, fragment.statement);
        }
        const n2io::UnitId lowest = lowestActive(fragment);
        if (first <= lowest) {
            return lowest < chunks && lowest <= last;
        }
        const n2io::UnitId end = last < chunks ? last : static_cast<n2io::UnitId>(chunks - 1u);
        for (n2io::UnitId chunk = first;; ++chunk) {
            if (activeAt(chunk, fragment.statement)) {
                return true;
            }
            if (chunk == end) {
                return false;
            }
        }
    }

    // What the selection keeps of the Partitioned or Either `range`, the
    // inner filter unasked.
    bool keeps(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
        if (context == nullptr) {
            assert(false && "LODFilter: a bare ask; a DNA3 verb hands the fragment's context");
            return false;
        }
        const auto& fragment = *static_cast<const FragmentContext*>(context);
        if (fragment.sets != FragmentContext::Sets::Held) {
            fragment.unanswered = true;
            return false;
        }
        return chunksKeep(range.first, range.last, fragment);
    }

    bool activeAt(n2io::UnitId chunk, const LODSets& statement) const {
        LODSet set{};
        return statement.setOf(chunk, &set) && activeAtSelected(set);
    }

    n2io::UnitId lowestActive(const FragmentContext& fragment) const {
        if (fragment.activeFor != this) {
            const std::size_t chunks = fragment.statement.numChunks();
            n2io::UnitId chunk = 0u;
            while (chunk < chunks && !activeAt(chunk, fragment.statement)) {
                ++chunk;
            }
            fragment.activeFor = this;
            fragment.lowestActive = chunk;
        }
        return fragment.lowestActive;
    }

    // One pass over the gaps: canonical, so the active spans are the LODs
    // from the span's first to the first gap, between two gaps, and from
    // the last gap to the span's last, none of them empty.
    bool activeAtSelected(const LODSet& set) const {
        if (set.span.first > set.span.last) {
            return false;
        }
        n2io::UnitId lod = set.span.first;
        for (const LODRange& gap : set.gaps) {
            if (selects(lod, gap.first - 1u)) {
                return true;
            }
            lod = gap.last + 1u;
        }
        return selects(lod, set.span.last);
    }

    // Whether a LOD of first..last is selected.
    bool selects(std::uint32_t first, std::uint32_t last) const {
        const std::size_t at = n2io::impl::rangeEndingAtOrPast(selected, 0u, selected.size(), first);
        return at != selected.size() && selected[at].first <= last;
    }

    pma::Vector<n2io::UnitIdRange> selected;
    const n2io::ImageFilter* inner;
};

// The edge from any chunk of the dependent onto every chunk of its target.
struct EveryChunk {
    template<class F>
    static void forEachDependentRange(n2io::UnitId /*first*/, n2io::UnitId /*last*/, F& visit) {
        visit(n2io::UnitId{0u}, n2io::kLastUnitId);
    }
};

// TDependent's edge TDependency read over chunks, by the rule
// filters::WithDependenciesFilter states; kSingletonTarget: whether the
// schema declares the edge's target a Singleton.
template<class TDependent, class TDependency, bool kSingletonTarget>
struct ChunkRelation {
    using Target = typename TDependency::Unit;
    using Relation = typename TDependency::Relation;

    static const bool kOneChunk =
        std::is_same<Relation, n2io::Same>::value && !n2io::impl::HasSingletonUnit<TDependent>::value && !kSingletonTarget;
    static const bool kPartitioning =
        std::is_same<Relation, n2io::Singular>::value || std::is_same<Relation, n2io::Plural>::value;

    using type = typename std::conditional<kOneChunk || kPartitioning, Relation, EveryChunk>::type;
};

template<bool... kSingletonTargets>
struct SingletonTargets {};

template<class TDependent, class TDependsOn, class TSingletonTargets>
struct ChunkDependsOn;

template<class TDependent, class... TDependencies, bool... kSingletonTargets>
struct ChunkDependsOn<TDependent, n2io::DependencyList<TDependencies...>, SingletonTargets<kSingletonTargets...>> {
    using type =
        n2io::DependencyList<n2io::Dependency<typename TDependencies::Unit,
                                              typename ChunkRelation<TDependent, TDependencies, kSingletonTargets>::type>...>;
};

// TUnit read over chunks, kSingletonTargets in the order of its edges. Named
// by the unit and those verdicts alone: a name spelling the schema (its whole
// unit list) would be spelled again in every type the walk builds over the
// chunk units, which costs a compiler its heap.
template<class TUnit, bool... kSingletonTargets>
struct ChunkUnit : TUnit {
    using DependsOn = typename ChunkDependsOn<TUnit, typename TUnit::DependsOn, SingletonTargets<kSingletonTargets...>>::type;
};

template<class TSchema, class TUnit, class TDependsOn>
struct ChunkUnitOf;

template<class TSchema, class TUnit, class... TDependencies>
struct ChunkUnitOf<TSchema, TUnit, n2io::DependencyList<TDependencies...>> {
    using Pack = n2io::impl::LoadClosurePack<typename TSchema::Units>;
    using type = ChunkUnit<TUnit, Pack::template HasSingletonAt<typename TDependencies::Unit>::value...>;
};

template<class TSchema, class TUnits>
struct ChunkUnits;

template<class TSchema, class... TUnits>
struct ChunkUnits<TSchema, n2io::TypeList<TUnits...>> {
    using type = n2io::TypeList<typename ChunkUnitOf<TSchema, TUnits, typename TUnits::DependsOn>::type...>;
};

// Whether the DependencyList `TDeps` holds an edge onto a unit of type `kType`.
template<n2io::UnitType kType, class TDeps>
struct NamesUnitType;

template<n2io::UnitType kType, class... TDeps>
struct NamesUnitType<kType, n2io::DependencyList<TDeps...>>
    : std::integral_constant<bool, !n2io::impl::AllOf<(TDeps::Unit::type() != kType)...>::value> {};

// Whether no unit of the pack `TUnits` declares an edge onto its own type: a
// Partitioned unit's chunk holds the LODs its stated set names, and an edge
// onto its own type other than Same reaches chunks of it beside the one it is
// read at: the closure of a base other than a LODFilter would keep them.
template<class TUnits>
struct HasNoSelfDependency;

template<class... TUnits>
struct HasNoSelfDependency<n2io::TypeList<TUnits...>>
    : std::integral_constant<bool,
                             n2io::impl::AllOf<!NamesUnitType<TUnits::type(), typename TUnits::DependsOn>::value...>::value> {};

// TSchema's units, their edges read over chunks: what the dependency
// closure walks.
template<class TSchema>
struct ChunkSchema {
    static_assert(HasNoSelfDependency<typename TSchema::Units>::value,
                  "a unit declares no edge onto its own type: the stated LOD sets of its chunks say what a LOD load keeps");

    using Units = typename ChunkUnits<TSchema, typename TSchema::Units>::type;

    // The declarations are TSchema's: a chunk unit differs from its unit by
    // its edges alone.
    template<class TCallback>
    static void forEachUnit(TCallback& callback) {
        TSchema::forEachUnit(callback);
    }

    template<n2io::LookupType LT = n2io::LookupType::Linear, class TCallback, typename... Args>
    static bool forUnit(n2io::UnitType type, n2io::VersionType version, TCallback& callback, Args&&... args) {
        return TSchema::template forUnit<LT>(type, version, callback, std::forward<Args>(args)...);
    }
};

// The rule filters::WithDependenciesFilter states, over TSchema. `lod` is
// the base where it is handed as a LODFilter, else null.
template<class TSchema>
class WithDependenciesFilter : public n2io::ImageFilter {
public:
    WithDependenciesFilter(const n2io::ImageFilter* base_,
                           n2io::Unsettled unsettled_,
                           n2io::Selection selection_,
                           MemoryResource* memRes_ = nullptr) :
        base{base_},
        lod{nullptr},
        unsettled{unsettled_},
        selection{selection_},
        memRes{memRes_} {
    }

    // Closed as a selection of unit ids where `base_` has no inner filter,
    // else of units.
    WithDependenciesFilter(const LODFilter<TSchema>* base_, n2io::Unsettled unsettled_, MemoryResource* memRes_ = nullptr) :
        base{base_},
        lod{base_},
        unsettled{unsettled_},
        selection{base_->hasInner() ? n2io::Selection::Units : n2io::Selection::UnitIds},
        memRes{memRes_} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return keeps(unit, context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        return keeps(range, context);
    }

private:
    template<class TQuery>
    bool keeps(const TQuery& asked, const n2io::FilterContext* context) const {
        const auto* fragment = static_cast<const FragmentContext*>(context);
        // A LODFilter base records its own asks over sets not held.
        if (lod != nullptr && fragment != nullptr && fragment->sets == FragmentContext::Sets::Held &&
            !lod->statedKeeps(asked, *fragment)) {
            return false;
        }
        return closed(asked, context);
    }

    // `base` closed over the chunk edges.
    bool closed(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
        return n2io::WithDependenciesFilter<ChunkSchema<TSchema>, PolyAllocator<n2io::UnitKeyRange>>{
            base,
            unsettled,
            selection,
            PolyAllocator<n2io::UnitKeyRange>{memRes}}
            .isUnitNeeded(unit, context);
    }

    bool closed(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
        return n2io::WithDependenciesFilter<ChunkSchema<TSchema>, PolyAllocator<n2io::UnitKeyRange>>{
            base,
            unsettled,
            selection,
            PolyAllocator<n2io::UnitKeyRange>{memRes}}
            .isUnitRangeNeeded(range, context);
    }

private:
    const n2io::ImageFilter* base;
    const LODFilter<TSchema>* lod;
    n2io::Unsettled unsettled;
    n2io::Selection selection;
    MemoryResource* memRes;
};

}  // namespace impl
}  // namespace dna3
