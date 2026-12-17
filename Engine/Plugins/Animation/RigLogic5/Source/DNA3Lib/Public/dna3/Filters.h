// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3/Defs.h"
#include "dna3/Types.h"
#include "dna3/types/Aliases.h"

#include <n2io/Filter.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3 {

class Fragment;

namespace filters {

// Kept and Dropped: the filter's verdict over a fragment whose LOD
// statement is held. Unheld: the statement is not held (its Descriptor not
// Ready, or its LOD columns unreadable), no verdict; the verbs refuse it.
enum class Outcome : std::uint8_t {
    Dropped,
    Kept,
    Unheld
};

// `filter`'s (null: every unit) outcome for `range` by its range ask, under
// the fragment's LOD statement read once as a DNA3 verb reads it; over a
// null `fragment`, as over a fragment stating no LOD sets. A range states
// no entry: a verb's unit ask over a stored entry also reads its flags and
// its table, so a filter on those (n2io::UnitFlagsFilter, a closure's
// confirm, a LODFilter over a type its schema does not declare) may keep
// less of a range than this outcome.
DNA3API Outcome evaluate(const n2io::ImageFilter* filter, const Fragment* fragment, const n2io::UnitRangeQuery& range);

// Keeps the selected LOD(s) and every Singleton's unit beside them, of the
// units `inner` keeps (every unit under a null `inner`, which must outlive
// this one): a Singleton's unit at id 0 and every other unit at a chunk
// whose set (its span but its gaps) holds a LOD selected, as the
// fragment's LOD sets, which the verb asking hands in its context, state
// them; no DependsOn edge followed: a chunk past the columns, or whose gaps
// cannot be read, states no LOD, so a fragment stating no set keeps its
// Singletons' units alone. A unit's kind is its type's in the DNA schema,
// else the flags::Partitioned its ask carries (an attached extension's
// declaration, else its entry's; a range carries none); a unit of neither
// (an attached extension's Singleton among them) is kept at id 0 as a
// Singleton's and past it as any other.
// Over sets the context does not hold (Unfetched, Unread) a unit but a
// Singleton's is not kept and the context records the ask as standing on
// no sets. A bare ask (a null context) is a defect: a Debug assert;
// Release keeps the Singletons' units at id 0 alone.
// Both asks are final: a class derived from this one keeps what it
// keeps, which the dependency closure over a LODFilter relies on. LOD 0 is the
// HIGHEST detail, so the range form is max-detail..min-detail inclusive:
// LODFilter{0, 3} covers LODs 0..3, a reversed range selects nothing; any
// uint32 endpoint is accepted.
class DNA3API_TYPE LODFilter : public n2io::ImageFilter {
public:
    DNA3API_MEMBER explicit LODFilter(std::uint32_t lod,
                                      const n2io::ImageFilter* inner = nullptr,
                                      MemoryResource* memRes = nullptr);
    DNA3API_MEMBER LODFilter(std::uint32_t maxDetailLOD,
                             std::uint32_t minDetailLOD,
                             const n2io::ImageFilter* inner = nullptr,
                             MemoryResource* memRes = nullptr);
    DNA3API_MEMBER LODFilter(av::ArrayView<const std::uint32_t> lods,
                             const n2io::ImageFilter* inner = nullptr,
                             MemoryResource* memRes = nullptr);
    DNA3API_MEMBER LODFilter(LODFilter&&) noexcept;
    DNA3API_MEMBER LODFilter& operator=(LODFilter&&) noexcept;
    LODFilter(const LODFilter&) = delete;
    LODFilter& operator=(const LODFilter&) = delete;
    DNA3API_MEMBER ~LODFilter() override;
    DNA3API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const final;
    DNA3API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const final;

private:
    friend class WithDependenciesFilter;

    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

// Wraps any base filter with the schema's dependency closure. `base` is
// captured by pointer and must outlive the wrapper; a null base is a
// defect: an assert guard, no Release branch.
//
// A base handed over as a LODFilter with no inner filter is closed as a
// selection of unit ids, and the closure keeps what the filter keeps. Any
// other base is closed as
// a selection of units, whose Singletons need the tables they name at every
// id - a LODFilter wrapped in another filter first among them, which then
// loads those tables' units of the LODs it left out.
//
// A Partitioned unit's id is a chunk. Same between two Partitioned types,
// Singular and Plural keep their own meaning over chunks; every other
// relation an author writes reaches every chunk of its target. A LODFilter base
// keeps, of the units the closure reaches, those its sets keep alone: a
// Singleton's unit and a chunk whose set holds a LOD selected; with no
// inner filter, exactly the units the LODFilter keeps. Where the verb holds
// no sets a LODFilter base records its asks as standing on none: the verb refuses.
//
// No id is out of reach - a Singleton's sole unit is at id 0: `base` is
// asked about ranges of ids, at most four of each unit type per query,
// whatever the ids queried, so a query costs a constant of the schema times
// what `base` charges for a range. A unit ask whose query states its table
// confirms a range `base` accepts by `base`'s unit ask over the table's
// entries in it, up to the first needed, so a manifest of N entries costs
// up to N squared unit asks: a dependent the table does not store needs
// nothing.
class DNA3API_TYPE WithDependenciesFilter : public n2io::ImageFilter {
public:
    DNA3API_MEMBER WithDependenciesFilter(const n2io::ImageFilter* base, MemoryResource* memRes = nullptr);
    DNA3API_MEMBER WithDependenciesFilter(const LODFilter* base, MemoryResource* memRes = nullptr);

    DNA3API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    DNA3API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override;

private:
    // The base: `lod` where handed as a LODFilter, else `base`.
    const n2io::ImageFilter* base;
    const LODFilter* lod;
    MemoryResource* memRes;
};

using UnitTypeFilter = n2io::UnitTypeFilter;

// Keeps every Unit whose `assetId` is in the list (copied at construction).
class DNA3API_TYPE AssetIdListFilter : public n2io::ImageFilter {
public:
    DNA3API_MEMBER AssetIdListFilter(av::ArrayView<const n2io::AssetId> assetIds, MemoryResource* memRes = nullptr);
    DNA3API_MEMBER AssetIdListFilter(AssetIdListFilter&&) noexcept;
    DNA3API_MEMBER AssetIdListFilter& operator=(AssetIdListFilter&&) noexcept;
    AssetIdListFilter(const AssetIdListFilter&) = delete;
    AssetIdListFilter& operator=(const AssetIdListFilter&) = delete;
    DNA3API_MEMBER ~AssetIdListFilter() override;
    DNA3API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    DNA3API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override;

private:
    struct Impl;
    ScopedPtr<Impl, PolyAllocatorDestroy<Impl>> pImpl;
};

// Keeps one `(assetId, fragmentId)` partition: its Required units always
// (never delegated to `inner`), the rest as an optional inner filter says,
// asked with the context this filter is handed: null, or a DNA3 verb's.
class DNA3API_TYPE FragmentFilter : public n2io::ImageFilter {
public:
    DNA3API_MEMBER FragmentFilter(n2io::AssetId assetId_,
                                  n2io::FragmentId fragmentId_,
                                  const n2io::ImageFilter* inner_ = nullptr);
    DNA3API_MEMBER bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override;
    DNA3API_MEMBER bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override;

private:
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;
    const n2io::ImageFilter* inner;
};

namespace presets {

DNA3API LODFilter lod(std::uint32_t n);

// The unit-type presets answer views over lists that live as long as the
// program and keep the units of the types listed, no others; every list
// holds required()'s. A list not closed over the schema's dependencies
// leaves references into what it drops - geometry keeps the channel table
// and no control table, so a driven channel's cell dangles - and
// withDependencies over it brings them. Every UnitType the dna3 schema
// registers, and no extension's:
DNA3API UnitTypeFilter dna();

// The unit types the dna3 schema declares Required: in every partition a
// DNA3 load or save keeps, their units are kept whatever the caller's
// filter says, and an evict never drops one. An attached extension's
// Required declaration is not read by these verbs.
DNA3API UnitTypeFilter required();

// The dna3 unit types an import of an RDF file writes, and no extension's.
DNA3API UnitTypeFilter rdf();

// What RigLogic5 makes a rig from and evaluates: the unit types its modules
// compile from, closed over the schema's dependencies. The first call builds
// the list: the closure's scratch is the default memory resource's, taken
// and returned within that call.
DNA3API UnitTypeFilter runtime();

// The mesh units, the joints' visual metadata, the channel table and the
// (mesh, channel) pairs of `MeshBlendShapeChannelMappingUnit`.
// `includeBlendTargets = false` drops `BlendShapeTargetsUnit` (usually the
// heaviest payload) and keeps the pairs; no kept unit refers to a target.
DNA3API UnitTypeFilter geometry(bool includeBlendTargets = true);

// A null `base` is the constructor's defect: an assert guard, no Release
// branch.
DNA3API WithDependenciesFilter withDependencies(const n2io::ImageFilter* base, MemoryResource* memRes = nullptr);
DNA3API WithDependenciesFilter withDependencies(const LODFilter* base, MemoryResource* memRes = nullptr);

DNA3API AssetIdListFilter assets(av::ArrayView<const n2io::AssetId> assetIds, MemoryResource* memRes = nullptr);

}  // namespace presets

}  // namespace filters

}  // namespace dna3
