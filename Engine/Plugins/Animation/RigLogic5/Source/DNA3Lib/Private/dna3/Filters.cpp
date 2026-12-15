// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Filters.h"
#include "dna3/Backing.h"
#include "dna3/FiltersImpl.h"
#include "dna3/Fragment.h"
#include "dna3/FragmentImpl.h"
#include "dna3/IntrospectImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"
#include "dna3/TypeDefs.h"
#include "dna3/ValidationImpl.h"
#include "dna3/views/Compositions.h"
#include "dna3/views/Descriptor.h"

#include <n2io/Flags.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>

#include <pma/TypeDefs.h>

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace dna3 {

namespace impl {

FragmentContext::FragmentContext(const Fragment& fragment) :
    sets{Sets::Held},
    unanswered{false},
    activeFor{nullptr},
    lowestActive{0u},
    changedImage{nullptr} {
    // The entry the statement reads: a version twin hides it from the
    // lookup of any version.
    const n2io::Unit descriptor = fragment.unit(n2io::UnitKey{units::descriptor, format::DescriptorUnit::version(), 0u});
    if (descriptor && descriptor.status() != n2io::UnitStatus::Ready) {
        sets = Sets::Unfetched;
        return;
    }
    if (!lodSetsWithinUnit(ext::Backing::image(&fragment))) {
        sets = Sets::Unread;
        return;
    }
    statement = LODSets{fragment.descriptor()};
}

bool FragmentContext::answersUnheld(const Fragment& fragment, const n2io::ImageFilter* asked) const {
    if (sets != Sets::Unfetched && sets != Sets::Unread) {
        return false;
    }
    const n2io::ResidentImage* image = ext::Backing::image(&fragment);
    const n2io::IndexTable* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(image));
    if (indexTable == nullptr) {
        return false;
    }
    const auto* partition = static_cast<const n2io::ImageImpl*>(image);
    AttachedUnitDeclarations attached{fragment};
    for (const n2io::Index& idx : *indexTable) {
        if (idx.assetId != partition->assetId() || idx.fragmentId != partition->fragmentId()) {
            continue;
        }
        N2IO_UNUSED(asked->isUnitNeeded(attached.queryOf<format::DNASchema>(idx, indexTable), nullptr));
        if (unanswered) {
            return true;
        }
    }
    return false;
}

FragmentScope::FragmentScope(const Fragment& fragment_,
                             const n2io::ImageFilter* filter_,
                             const Fragment* declaring_,
                             const n2io::ResidentImage* changedImage) :
    filter{filter_},
    subject{filter_ != nullptr ? &fragment_ : nullptr},
    declaring{filter_ == nullptr      ? nullptr
              : declaring_ != nullptr ? declaring_
                                      : &fragment_},
    generation{filter_ != nullptr ? ext::Backing::image(&fragment_)->generationCell() : nullptr},
    captured{generation != nullptr ? *generation : 0u},
    context{filter_ != nullptr ? FragmentContext{fragment_} : FragmentContext{FragmentContext::Sets::Held}} {
    context.changedImage = changedImage;
}

// What the context carries beside the statement is read after the read of
// the statement: held across it, it costs every ask a saved register, as gcc
// inlines this into the ask (a filtered DNA load of 64 fragments, 5,504
// entries: 171,840,813 instructions held, 170,431,533 read after; callgrind,
// gcc-11 -O3).
void FragmentScope::recapture() const {
    FragmentContext statement{*subject};
    statement.unanswered = context.unanswered;
    statement.changedImage = context.changedImage;
    context = statement;
    captured = *generation;
}

bool FragmentScope::isAttachedUnitNeeded(const n2io::UnitQuery& unit) const {
    AttachedUnitDeclarations attached{*declaring};
    return filter->isUnitNeeded(
        attached
            .queryOf<format::DNASchema>(unit.type, unit.version, unit.id, unit.assetId, unit.fragmentId, unit.flags, unit.table),
        &context);
}

n2io::UnitKeyRange FragmentScope::keyRange() const {
    return filter->keyRange();
}

}  // namespace impl

namespace filters {

struct LODFilter::Impl {
    impl::LODFilter<format::DNASchema> filter;

    Impl(av::ArrayView<const std::uint32_t> lods, const n2io::ImageFilter* inner, MemoryResource* memRes) :
        filter{lods, inner, memRes} {
    }

    Impl(std::uint32_t maxDetailLOD, std::uint32_t minDetailLOD, const n2io::ImageFilter* inner, MemoryResource* memRes) :
        filter{maxDetailLOD, minDetailLOD, inner, memRes} {
    }
};

WithDependenciesFilter::WithDependenciesFilter(const n2io::ImageFilter* base_, MemoryResource* memRes_) :
    base{base_},
    lod{nullptr},
    memRes{memRes_} {
    assert(base != nullptr && "WithDependenciesFilter: a null base");
}

WithDependenciesFilter::WithDependenciesFilter(const LODFilter* base_, MemoryResource* memRes_) :
    base{nullptr},
    lod{base_},
    memRes{memRes_} {
    assert(lod != nullptr && "WithDependenciesFilter: a null base");
}

// DNASchema declares the built-in relations alone, whose ranges settle: the
// unsettled answer is never given.
bool WithDependenciesFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    if (lod != nullptr) {
        return impl::WithDependenciesFilter<format::DNASchema>{&lod->pImpl->filter, n2io::Unsettled::NotNeeded, memRes}
            .isUnitNeeded(unit, context);
    }
    return impl::WithDependenciesFilter<format::DNASchema>{base, n2io::Unsettled::NotNeeded, n2io::Selection::Units, memRes}
        .isUnitNeeded(unit, context);
}

bool WithDependenciesFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    if (lod != nullptr) {
        return impl::WithDependenciesFilter<format::DNASchema>{&lod->pImpl->filter, n2io::Unsettled::NotNeeded, memRes}
            .isUnitRangeNeeded(range, context);
    }
    return impl::WithDependenciesFilter<format::DNASchema>{base, n2io::Unsettled::NotNeeded, n2io::Selection::Units, memRes}
        .isUnitRangeNeeded(range, context);
}

LODFilter::LODFilter(std::uint32_t lod, const n2io::ImageFilter* inner, MemoryResource* memRes) :
    LODFilter{lod, lod, inner, memRes} {
}

LODFilter::LODFilter(std::uint32_t maxDetailLOD,
                     std::uint32_t minDetailLOD,
                     const n2io::ImageFilter* inner,
                     MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes},
                     PolyAllocatorDestroy<Impl>{memRes},
                     maxDetailLOD,
                     minDetailLOD,
                     inner,
                     memRes)} {
}

LODFilter::LODFilter(av::ArrayView<const std::uint32_t> lods, const n2io::ImageFilter* inner, MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, lods, inner, memRes)} {
}

LODFilter::LODFilter(LODFilter&&) noexcept = default;
LODFilter& LODFilter::operator=(LODFilter&&) noexcept = default;
LODFilter::~LODFilter() = default;

bool LODFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    return pImpl->filter.isUnitNeeded(unit, context);
}

bool LODFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    return pImpl->filter.isUnitRangeNeeded(range, context);
}

struct AssetIdListFilter::Impl {
    pma::Vector<n2io::AssetId> assetIds;

    explicit Impl(MemoryResource* memRes) :
        assetIds{PolyAllocator<n2io::AssetId>{memRes}} {
    }

    bool holds(n2io::AssetId assetId) const {
        for (auto a : assetIds) {
            if (a == assetId) {
                return true;
            }
        }
        return false;
    }
};

AssetIdListFilter::AssetIdListFilter(av::ArrayView<const n2io::AssetId> assetIds, MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, memRes)} {
    pImpl->assetIds.reserve(assetIds.size());
    for (auto a : assetIds) {
        pImpl->assetIds.push_back(a);
    }
}

AssetIdListFilter::AssetIdListFilter(AssetIdListFilter&&) noexcept = default;
AssetIdListFilter& AssetIdListFilter::operator=(AssetIdListFilter&&) noexcept = default;
AssetIdListFilter::~AssetIdListFilter() = default;

bool AssetIdListFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* /*context*/) const {
    return pImpl->holds(unit.assetId);
}

bool AssetIdListFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* /*context*/) const {
    return pImpl->holds(range.assetId);
}

struct CompositionFilter::Impl {
    pma::Vector<n2io::AssetId> assetIds;
    const n2io::ImageFilter* inner;

    Impl(const n2io::ImageFilter* inner_, MemoryResource* memRes) :
        assetIds{PolyAllocator<n2io::AssetId>{memRes}},
        inner{inner_} {
    }

    // Whether a unit of `assetId` is kept ahead of the inner filter.
    bool keeps(n2io::AssetId assetId) const {
        bool kept = false;
        for (auto a : assetIds) {
            kept = kept || a == assetId;
        }
        return kept;
    }

    void keep(n2io::AssetId assetId) {
        for (auto a : assetIds) {
            if (a == assetId) {
                return;
            }
        }
        assetIds.push_back(assetId);
    }
};

CompositionFilter::CompositionFilter(const Fragment& owner,
                                     n2io::PersistentId composition,
                                     const n2io::ImageFilter* inner_,
                                     MemoryResource* memRes) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes}, PolyAllocatorDestroy<Impl>{memRes}, inner_, memRes)} {
    const auto compositions = owner.compositions();
    const auto slot = compositions.ids().slot(composition);
    if (slot == n2io::kInvalidSlot) {
        return;
    }
    pImpl->keep(composition.assetId());
    const n2io::Buffer<n2io::Buffer<const n2io::PersistentId>> columns[4] = {compositions.attachmentParentPartIds(),
                                                                             compositions.attachmentChildPartIds(),
                                                                             compositions.followerPartIds(),
                                                                             compositions.providerPartIds()};
    for (const auto& column : columns) {
        if (slot >= column.length()) {
            continue;
        }
        const auto cells = column[slot];
        const auto length = cells.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (!(cells[k] == n2io::PersistentId{})) {
                pImpl->keep(cells[k].assetId());
            }
        }
    }
}

CompositionFilter::CompositionFilter(CompositionFilter&&) noexcept = default;
CompositionFilter& CompositionFilter::operator=(CompositionFilter&&) noexcept = default;
CompositionFilter::~CompositionFilter() = default;

bool CompositionFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    return pImpl->keeps(unit.assetId) && (pImpl->inner == nullptr || n2io::isRequiredUnit<format::DNASchema>(unit.type) ||
                                          pImpl->inner->isUnitNeeded(unit, context));
}

bool CompositionFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    return pImpl->keeps(range.assetId) && (pImpl->inner == nullptr || n2io::isRequiredUnit<format::DNASchema>(range.type) ||
                                           pImpl->inner->isUnitRangeNeeded(range, context));
}

namespace {

// A Derived-flagged unit the Derived units' eviction takes, asked as the
// eviction asks it: an undeclared unit of a type a walked schema states
// Required is never taken for a forged bit. Measured exception: out of
// line, as inlined its frame costs every ask of FragmentFilter::isUnitNeeded
// (a filtered DNA load of 64 fragments, 5,504 entries: 183,112,365
// instructions inlined, 171,147,053 out of line; callgrind, gcc-11 -O3).
N2IO_NO_INLINE bool isLeftOutAsDerived(const n2io::UnitQuery& unit, const n2io::FilterContext* context) {
    const n2io::ResidentImage* changedImage =
        context != nullptr ? static_cast<const impl::FragmentContext*>(context)->changedImage : nullptr;
    if (changedImage == nullptr) {
        return false;
    }
    n2io::Index entry{};
    entry.type = unit.type;
    entry.version = unit.version;
    entry.assetId = unit.assetId;
    entry.fragmentId = unit.fragmentId;
    entry.id = unit.id;
    entry.flags = unit.flags;
    impl::AttachedUnitDeclarations attached{changedImage};
    return impl::isEvictedAsDerived<format::DNASchema>(entry, attached);
}

}  // namespace

FragmentFilter::FragmentFilter(n2io::AssetId assetId_, n2io::FragmentId fragmentId_, const n2io::ImageFilter* inner_) :
    assetId{assetId_},
    fragmentId{fragmentId_},
    inner{inner_} {
}

// By the type alone: a forged id must not defeat the keep (LODFilter's
// singleton exemption keys on id 0), nor a version the schema does not
// declare.
bool FragmentFilter::isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const {
    return unit.assetId == assetId && unit.fragmentId == fragmentId &&
           (inner == nullptr || n2io::isRequiredUnit<format::DNASchema>(unit.type) ||
            (((unit.flags & n2io::flags::Derived) == 0u || !isLeftOutAsDerived(unit, context)) &&
             inner->isUnitNeeded(unit, context)));
}

bool FragmentFilter::isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const {
    return range.assetId == assetId && range.fragmentId == fragmentId &&
           (inner == nullptr || n2io::isRequiredUnit<format::DNASchema>(range.type) || inner->isUnitRangeNeeded(range, context));
}

Outcome evaluate(const n2io::ImageFilter* filter, const Fragment* fragment, const n2io::UnitRangeQuery& range) {
    const impl::FragmentScope scope = fragment != nullptr ? impl::FragmentScope{*fragment, filter}
                                                          : impl::FragmentScope{impl::FragmentContext::Sets::Held, filter};
    const bool kept = filter == nullptr || scope.isUnitRangeNeeded(range, nullptr);
    if (scope.unanswered()) {
        return Outcome::Unheld;
    }
    return kept ? Outcome::Kept : Outcome::Dropped;
}

namespace {

// The schema's Required unit types and those of which `filter`, asked about
// asset 0's fragment 0, keeps a unit at some id, every one under a null
// filter, each once, in declaration order.
struct SchemaUnitTypes {
    n2io::UnitType types[impl::UnitPackLength<format::DNASchema::Units>::value];
    std::size_t length;
    const n2io::ImageFilter* filter;

    template<class TUnit>
    void operator()() {
        const n2io::UnitTypeFilter listed{types, length};
        const n2io::UnitRangeQuery every{TUnit::type(),
                                         TUnit::version(),
                                         n2io::UnitId{0u},
                                         n2io::kLastUnitId,
                                         n2io::AssetId{},
                                         n2io::FragmentId{}};
        const bool kept = TUnit::kRequired || filter == nullptr || filter->isUnitRangeNeeded(every, nullptr);
        if (kept && !listed.isUnitRangeNeeded(every, nullptr)) {
            types[length++] = TUnit::type();
        }
    }
};

SchemaUnitTypes schemaUnitTypes(const n2io::ImageFilter* filter) {
    SchemaUnitTypes collected{};
    collected.filter = filter;
    format::DNASchema::forEachUnit(collected);
    collected.filter = nullptr;
    return collected;
}

}  // namespace

namespace presets {

LODFilter lod(std::uint32_t n) {
    // The filter copies the list; the local only spans the ctor call.
    const std::uint32_t single[1] = {n};
    return LODFilter{av::ArrayView<const std::uint32_t>{single, 1u}};
}

UnitTypeFilter dna() {
    static const SchemaUnitTypes declared = schemaUnitTypes(nullptr);
    return UnitTypeFilter{declared.types, declared.length};
}

UnitTypeFilter required() {
    static const SchemaUnitTypes declared = []() {
        const UnitTypeFilter none{nullptr, 0u};
        return schemaUnitTypes(&none);
    }();
    return UnitTypeFilter{declared.types, declared.length};
}

UnitTypeFilter rdf() {
    static const SchemaUnitTypes imported = []() {
        const n2io::UnitType written[] = {
            units::jointIdTable,
            units::rawControlIdTable,
            units::guiControlIdTable,
            units::guiIdTable,
            units::animatedMapIdTable,
            units::animatedMapMapping,
            units::expressionIdTable,
            units::splitJointIdTable,
            units::psdControlIdTable,
            units::psdDefinitionIdTable,
            units::meshIdTable,
            units::meshGeometry,
            units::jointVisualMetadata,
            units::jointSymmetry,
            units::expressionPhaseMeshDeformation,
            units::meshSymmetry,
            units::splitMapIdTable,
            units::splitMapMask,
            units::textureMapTypeIdTable,
            units::textureMapIdTable,
            units::textureMaskIdTable,
            units::shaderIdTable,
            units::meshShaderAssignment,
            units::twistIdTable,
            units::swingIdTable,
            units::rbfControlIdTable,
            units::rbfPoseIdTable,
            units::rbfSolverIdTable,
            units::mlControlIdTable,
            units::mixRegionIdTable,
            units::skinTransfer,
            units::mixRegionSetIdTable,
            units::expressionPhaseIdTable,
            units::partIdTable,
            units::partMembers,
            units::guiToRawMapping,
        };
        const UnitTypeFilter listed{written, sizeof(written) / sizeof(written[0])};
        return schemaUnitTypes(&listed);
    }();
    return UnitTypeFilter{imported.types, imported.length};
}

UnitTypeFilter runtime() {
    static const SchemaUnitTypes closed = []() {
        const n2io::UnitType compiled[] = {
            units::deltaBlock,
            units::rawControlIdTable,
            units::guiIdTable,
            units::blendShapeChannelIdTable,
            units::animatedMapMapping,
            units::psdControlIdTable,
            units::twistIdTable,
            units::swingIdTable,
            units::rbfSolverIdTable,
            units::mlOperationIdTable,
            units::transformConstraintIdTable,
            units::directionConstraintIdTable,
            units::guiToRawMapping,
        };
        const UnitTypeFilter seeds{compiled, sizeof(compiled) / sizeof(compiled[0])};
        const WithDependenciesFilter closure{&seeds};
        return schemaUnitTypes(&closure);
    }();
    return UnitTypeFilter{closed.types, closed.length};
}

UnitTypeFilter geometry(bool includeBlendTargets) {
    // The targets come last: the list without them is the same list one
    // shorter.
    static const n2io::UnitType listed[] = {
        units::blendShapeChannelIdTable,
        units::meshBlendShapeChannelMapping,
        units::meshIdTable,
        units::meshGeometry,
        units::meshSkin,
        units::jointVisualMetadata,
        units::expressionPhaseMeshDeformation,
        units::meshSymmetry,
        units::splitMapIdTable,
        units::splitMapMask,
        units::uvSetIdTable,
        units::blendShapeTargets,
    };
    static const std::size_t length = sizeof(listed) / sizeof(listed[0]);
    static const SchemaUnitTypes all = []() {
        const UnitTypeFilter filter{listed, length};
        return schemaUnitTypes(&filter);
    }();
    static const SchemaUnitTypes withoutTargets = []() {
        const UnitTypeFilter filter{listed, length - 1u};
        return schemaUnitTypes(&filter);
    }();
    const SchemaUnitTypes& kept = includeBlendTargets ? all : withoutTargets;
    return UnitTypeFilter{kept.types, kept.length};
}

WithDependenciesFilter withDependencies(const n2io::ImageFilter* base, MemoryResource* memRes) {
    return WithDependenciesFilter{base, memRes};
}

WithDependenciesFilter withDependencies(const LODFilter* base, MemoryResource* memRes) {
    return WithDependenciesFilter{base, memRes};
}

AssetIdListFilter assets(av::ArrayView<const n2io::AssetId> assetIds, MemoryResource* memRes) {
    return AssetIdListFilter{assetIds, memRes};
}

}  // namespace presets

}  // namespace filters

}  // namespace dna3
