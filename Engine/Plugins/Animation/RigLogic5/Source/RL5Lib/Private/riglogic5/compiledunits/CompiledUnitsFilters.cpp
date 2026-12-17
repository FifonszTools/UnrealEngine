// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/Filters.h"

#include "riglogic5/riglogic/CompiledUnits.h"

#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/Utils.h"

#include <dna3/DNA.h>
#include <dna3/ExtensionImpl.h>
#include <dna3/Filters.h>

#include <n2io/Insert.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>

#include <pma/PolyAllocator.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace rl5 {

namespace impl {

// What the constructor read of one fragment. `compiled`: its compiled-metadata unit is Ready and accepted, or listed
// and not Ready (the guess). `restores`: bit m where that unit offers module m of the filter's CompiledSources its units
// (impl::listedModule states Compiled), every bit under the guess. `listsCompiled`: bit m where module m restores and the
// fragment lists a unit of its compiled type.
// `noLODChunks`: the chunks of its stated sets whose set holds no LOD, ascending. `lodRule`: the entry of the filter's
// paired LOD rules its LOD map pairs it by, kRigLODRule where it is the filter's rule over the rig's LODs as given.
struct FragmentStanding {
    AssetId assetId;
    FragmentId fragmentId;
    bool listsMetadata;
    bool compiled;
    CompiledUnitTypes::Bits restores;
    CompiledUnitTypes::Bits listsCompiled;
    Vector<n2io::UnitId> noLODChunks;
    std::uint32_t lodRule;
};

constexpr std::uint32_t kRigLODRule = ~std::uint32_t{0u};

// The LOD rule over the compiled units' declarations beside DNA3's: a compiled unit is kept as the Partitioned unit it is,
// at a chunk whose stated set holds a selected LOD.
using LODRule = dna3::ext::LODFilter<format::CompiledUnitsSchema>;

// The rule of the fragments whose LOD maps hold `pairing` and `numLODs` (FragmentLODMap), whose source LODs a window of the
// rig's LODs pairs alike.
struct PairedLODRule {
    std::uint32_t pairing;
    std::uint32_t numLODs;
    LODRule rule;
};

// The source LODs forEachSourceLOD visits, from `first` to `last`, none where `first` is past `last`; `whole` where each differs
// from the one visited before it by one at most, so that every LOD between the two is visited.
struct SourceLODSpan {
    std::uint32_t first;
    std::uint32_t last;
    bool whole;
};

inline SourceLODSpan sourceLODSpanOf(const FragmentLODMap& map, dna3::LODRange lods) {
    SourceLODSpan span{UINT32_MAX, 0u, true};
    std::uint32_t previous = UINT32_MAX;
    forEachSourceLOD(map, lods, [&span, &previous](std::uint32_t sourceLOD) {
        span.first = std::min(span.first, sourceLOD);
        span.last = std::max(span.last, sourceLOD);
        span.whole = span.whole && ((previous == UINT32_MAX) || ((sourceLOD <= previous + 1u) && (previous <= sourceLOD + 1u)));
        previous = sourceLOD;
    });
    return span;
}

}  // namespace impl

InlineUnitsFilter::InlineUnitsFilter() = default;

bool InlineUnitsFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    return (unit.type == units::compiledMetadata) || dna3::filters::presets::required().isUnitNeeded(unit, context);
}

bool InlineUnitsFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    return (range.type == units::compiledMetadata) || dna3::filters::presets::required().isUnitRangeNeeded(range, context);
}

n2io::UnitKeyRange InlineUnitsFilter::keyRange() const {
    const n2io::UnitKeyRange required = dna3::filters::presets::required().keyRange();
    const n2io::UnitKey least{units::compiledMetadata, 0u, 0u};
    const n2io::UnitKey greatest{units::compiledMetadata, 0xFFFFFFFFu, n2io::kLastUnitId};
    return n2io::UnitKeyRange{(least < required.first) ? least : required.first,
                              (required.last < greatest) ? greatest : required.last};
}

struct RigUnitsFilter::Impl {
    using Words = impl::WordIndices<impl::CompiledUnitTypes::kWords>;

    // `lodRule` selects `lods` as given: the rule of every fragment whose source LODs those LODs evaluate it at are the ones
    // of them it declares, a fragment on the rig's axis of the rig's LOD count among them; `pairedLodRules`, a rule a LOD
    // map of the others.
    dna3::LODRange lods;
    impl::LODRule lodRule;
    Vector<impl::PairedLODRule> pairedLodRules;
    const n2io::ImageFilter* inner;
    UnitRepresentation representation;
    impl::CompiledSources sources;
    Vector<impl::FragmentStanding> fragments;

    Impl(dna3::LODRange lods_, UnitRepresentation representation_, const n2io::ImageFilter* inner_, MemoryResource* memRes) :
        lods{lods_},
        lodRule{lods_.first, lods_.last, nullptr, memRes},
        pairedLodRules{memRes},
        inner{inner_},
        representation{representation_},
        sources{},
        fragments{memRes} {
    }

    void readModules(ConstArrayView<ModuleInstance> instances) {
        sources = impl::compiledSources(instances);
    }

    // Appends the paired rule of `map`, laid at the first fragment of it: over the span of its source LODs where they leave no
    // gap, else over the list of them. Its entry of `pairedLodRules`.
    std::uint32_t layPairedLodRule(const impl::FragmentLODMap& map, const impl::SourceLODSpan& span) {
        MemoryResource* memRes = pairedLodRules.get_allocator().getMemoryResource();
        if ((span.first > span.last) || span.whole) {
            pairedLodRules.push_back(
                impl::PairedLODRule{map.pairing, map.numLODs, impl::LODRule{span.first, span.last, nullptr, memRes}});
        } else {
            Vector<std::uint32_t> sourceLODs{memRes};
            impl::forEachSourceLOD(map, lods, [&sourceLODs](std::uint32_t lod) { sourceLODs.push_back(lod); });
            pairedLodRules.push_back(impl::PairedLODRule{
                map.pairing,
                map.numLODs,
                impl::LODRule{ConstArrayView<std::uint32_t>{sourceLODs.data(), sourceLODs.size()}, nullptr, memRes}});
        }
        return static_cast<std::uint32_t>(pairedLodRules.size() - 1u);
    }

    // The LOD rule of a fragment whose LOD map is `map` (FragmentStanding::lodRule): the rule over `lods` as given where
    // the source LODs they evaluate it at are the ones of them it declares, else its map's paired rule, laid where no
    // fragment before it laid one.
    std::uint32_t layLodRule(const impl::FragmentLODMap& map) {
        if (impl::sourceLODsAreRigLODs(map)) {
            return impl::kRigLODRule;
        }
        for (std::size_t r = 0u; r < pairedLodRules.size(); ++r) {
            if ((pairedLodRules[r].pairing == map.pairing) && (pairedLodRules[r].numLODs == map.numLODs)) {
                return static_cast<std::uint32_t>(r);
            }
        }
        const impl::SourceLODSpan span = impl::sourceLODSpanOf(map, lods);
        // A source LOD lies below the fragment's number of LODs, so a span holding one has a last declared LOD to meet.
        const bool asGiven = (span.first > span.last) ? ((lods.first > lods.last) || (lods.first >= map.numLODs))
                                                      : (span.whole && (span.first == lods.first) &&
                                                         (span.last == std::min(lods.last, map.numLODs - 1u)));
        return asGiven ? impl::kRigLODRule : layPairedLodRule(map, span);
    }

    // The standing of the fragment of `ids` laid out for the LOD rule, the rule of its LOD map laid where none is, its
    // compiled form not read yet.
    impl::FragmentStanding layStanding(const impl::EvaluatedIds& ids) {
        const Fragment& fragment = ids.fragment();
        impl::FragmentStanding standing{fragment.assetId(),
                                        fragment.fragmentId(),
                                        false,
                                        false,
                                        impl::CompiledUnitTypes::Bits{},
                                        impl::CompiledUnitTypes::Bits{},
                                        Vector<n2io::UnitId>{fragments.get_allocator()},
                                        layLodRule(ids.lodMap())};
        // Where the sets are not held no chunk is read as stating no LOD, and the LOD rule, asked under the fetch's
        // statement, which is not held either, refuses the fetch.
        const dna3::LODSets& sets = ids.sets();
        for (std::size_t chunk = 0u; chunk < sets.numChunks(); ++chunk) {
            if (!holdsALOD(setAt(sets, static_cast<n2io::UnitId>(chunk)))) {
                standing.noLODChunks.push_back(static_cast<n2io::UnitId>(chunk));
            }
        }
        return standing;
    }

    void readFragment(ConstArrayView<ModuleInstance> instances, const Configuration& config, const impl::EvaluatedIds& ids) {
        const Fragment& fragment = ids.fragment();
        impl::FragmentStanding standing = layStanding(ids);
        ConstArrayView<char> bytes{};
        const impl::CompiledUnitResidence metadata = impl::compiledMetadataOf(fragment, &bytes);
        standing.listsMetadata = (metadata != impl::CompiledUnitResidence::Unlisted);
        const bool read = (metadata == impl::CompiledUnitResidence::Ready);
        const impl::CheckedCompiledMetadata checked =
            read ? impl::checkCompiledMetadata(fragment, bytes, instances, sources, config)
                 : impl::CheckedCompiledMetadata{Result{}, impl::CompiledMetadataView{}};
        const impl::CompiledMetadataView& view = checked.view;
        const bool accepted = !read || (checked.result.status == Status::Ok);
        standing.compiled = standing.listsMetadata && accepted;
        for (std::size_t m = 0u; standing.compiled && (m < sources.modules.size()); ++m) {
            const UnitType compiledUnitType = sources.modules[m].compiledUnitType;
            const ModuleInstance* stating = impl::compiledModuleOf(instances, compiledUnitType);
            if (read && (impl::listedModule(fragment,
                                            read,
                                            checked,
                                            *stating->computeModule,
                                            config,
                                            impl::compileReads(ids, stating->computeModule->metadata().unitTypes))
                             .representation != UnitRepresentation::Compiled)) {
                continue;
            }
            standing.restores =
                impl::joined(standing.restores, impl::bitOf<impl::CompiledUnitTypes::kWords>(m, Words{}), Words{});
            const impl::CompiledIdCoverage coverage = impl::compiledIdCoverage(read ? &view : nullptr, compiledUnitType, ids);
            // Read, the record says of each id whether its unit stands in for the source; the guess takes any unit.
            if (coverage.lists && (coverage.whole || !read)) {
                standing.listsCompiled =
                    impl::joined(standing.listsCompiled, impl::bitOf<impl::CompiledUnitTypes::kWords>(m, Words{}), Words{});
            }
        }
        fragments.push_back(std::move(standing));
    }

    const impl::FragmentStanding* standingOf(AssetId assetId, FragmentId fragmentId) const {
        for (const impl::FragmentStanding& standing : fragments) {
            if ((standing.assetId == assetId) && (standing.fragmentId == fragmentId)) {
                return &standing;
            }
        }
        return nullptr;
    }

    static bool asks(const n2io::ImageFilter& filter, const n2io::UnitQuery& unit, const n2io::FilterContext* context) {
        return filter.isUnitNeeded(unit, context);
    }

    static bool asks(const n2io::ImageFilter& filter, const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) {
        return filter.isUnitRangeNeeded(range, context);
    }

    // The LOD rule asked as the type it is, with no virtual call.
    static bool asks(const impl::LODRule& rule, const n2io::UnitQuery& unit, const n2io::FilterContext* context) {
        return rule.impl::LODRule::isUnitNeeded(unit, context);
    }

    static bool asks(const impl::LODRule& rule, const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) {
        return rule.impl::LODRule::isUnitRangeNeeded(range, context);
    }

    const impl::LODRule& lodRuleOf(const impl::FragmentStanding& standing) const {
        return (standing.lodRule == impl::kRigLODRule) ? lodRule : pairedLodRules[standing.lodRule].rule;
    }

    static bool atANoLODChunk(const impl::FragmentStanding& standing, const n2io::UnitRangeQuery& range) {
        const auto first = std::lower_bound(standing.noLODChunks.begin(), standing.noLODChunks.end(), range.first);
        return (first != standing.noLODChunks.end()) && (*first <= range.last);
    }

    // The LOD rule: a unit at a chunk whose stated set holds a source LOD the rig's LODs evaluate it at; an id table also at a
    // chunk whose set holds no LOD, as a rig lays that chunk's tables out at its coarsest LOD and numbers every slot behind them.
    template<typename TQuery>
    bool laid(const impl::FragmentStanding& standing, const TQuery& query, const n2io::FilterContext* context) const {
        const bool idTable = (idTableOf(query.type) != nullptr);
        return asks(lodRuleOf(standing), query, context) || (idTable && atANoLODChunk(standing, n2io::UnitRangeQuery{query}));
    }

    // Every value it reads was read by the constructor; `inner` is asked about `type` itself.
    template<typename TQuery>
    bool keeps(const TQuery& query, const n2io::FilterContext* context) const {
        const n2io::UnitType type = query.type;
        const impl::FragmentStanding* standing = standingOf(query.assetId, query.fragmentId);
        if ((standing == nullptr) || ((inner != nullptr) && !asks(*inner, query, context))) {
            return false;
        }
        if (asks(dna3::filters::presets::required(), query, context)) {
            return true;
        }
        const bool compiled = (representation == UnitRepresentation::Compiled) && standing->compiled;
        if (type == units::compiledMetadata) {
            return (representation == UnitRepresentation::Compiled) && standing->listsMetadata;
        }
        bool madeFrom = false;
        bool standsIn = compiled && !impl::compiledKeyedTable(type);
        for (std::size_t m = 0u; m < sources.modules.size(); ++m) {
            const impl::CompiledSources::Module& sourceModule = sources.modules[m];
            if (sourceModule.names(type)) {
                return compiled && standing->restores.holds(m) && laid(*standing, query, context);
            }
            if (sources.madeFrom(sourceModule, type)) {
                madeFrom = true;
                standsIn = standsIn && standing->listsCompiled.holds(m);
            }
        }
        return !(madeFrom && standsIn) && laid(*standing, query, context);
    }
};

RigUnitsFilter::RigUnitsFilter(const DNA& dna,
                               const Modules& modules,
                               const Configuration* config,
                               dna3::LODRange lods,
                               UnitRepresentation representation,
                               const n2io::ImageFilter* inner,
                               MemoryResource* memRes) :
    pImpl{makeScoped(pma::PolyAllocatorCreate<Impl>{memRes},
                     PolyAllocatorDestroy<Impl>{memRes},
                     lods,
                     representation,
                     inner,
                     memRes)} {
    const Configuration defaults{};
    const Configuration running = resolved((config == nullptr) ? defaults : *config);
    const impl::CompiledModuleSet set{modules, running, memRes};
    pImpl->readModules(set.instances());
    const impl::RigLODMaps lodMaps{dna, running.composition, memRes};
    for (const Fragment* fragment : dna.fragments()) {
        pImpl->readFragment(set.instances(), running, impl::EvaluatedIds{*fragment, lodMaps});
    }
}

RigUnitsFilter::RigUnitsFilter(RigUnitsFilter&& other) noexcept = default;
RigUnitsFilter& RigUnitsFilter::operator=(RigUnitsFilter&& other) noexcept = default;
RigUnitsFilter::~RigUnitsFilter() = default;

bool RigUnitsFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    return pImpl->keeps(unit, context);
}

bool RigUnitsFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    return pImpl->keeps(range, context);
}

}  // namespace rl5
