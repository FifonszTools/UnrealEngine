// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/SaveImpl.h"
#include "dna3/Filters.h"
#include "dna3/FiltersImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"
#include "dna3/ValidationImpl.h"
#include "dna3/ViewAccess.h"

#include <n2io/Compact.h>
#include <n2io/Flags.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/MergedWrite.h>
#include <n2io/ReadWriteImage.h>
#include <n2io/Schema.h>
#include <n2io/Streaming.h>
#include <n2io/Utils.h>
#include <pma/ScopedPtr.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace dna3 {

namespace {

// Keeps a partition's Required units iff it survives the caller's filter:
// aggregate load discovers partitions from their identity records only, so
// a surviving unit would otherwise reload inaccessible. A partition of
// which the filter keeps no unit is NOT resurrected; Fragment::save's
// composed FragmentFilter keep simply wins.
class PartitionRequiredFilter : public n2io::ImageFilter {
public:
    PartitionRequiredFilter(const n2io::ImageFilter* inner_, const pma::Vector<PartitionKey>* survivors_) :
        inner{inner_},
        survivors{survivors_} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return keepsRequired(unit.type, unit.assetId, unit.fragmentId) || inner->isUnitNeeded(unit, context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        return keepsRequired(range.type, range.assetId, range.fragmentId) || inner->isUnitRangeNeeded(range, context);
    }

private:
    bool keepsRequired(n2io::UnitType type, n2io::AssetId a, n2io::FragmentId f) const {
        if (n2io::isRequiredUnit<format::DNASchema>(type)) {
            for (const auto& p : *survivors) {
                if (p == PartitionKey{a, f}) {
                    return true;
                }
            }
        }
        return false;
    }

    const n2io::ImageFilter* inner;
    const pma::Vector<PartitionKey>* survivors;
};

// Whether `filter` keeps a unit of the partition enumerated. A save holds
// images, no fragment: a unit the base schema does not declare is asked
// with its entry's bits.
struct KeptUnit : n2io::Enumerator {
    const n2io::ImageFilter* filter;
    n2io::AssetId assetId;
    n2io::FragmentId fragmentId;
    n2io::impl::IndexQuery query;
    bool found;

    KeptUnit(const n2io::ImageFilter* filter_, const n2io::ImageImpl* partition) :
        filter{filter_},
        assetId{partition->assetId()},
        fragmentId{partition->fragmentId()},
        query{n2io::indexTableOf(static_cast<const n2io::Image*>(partition))},
        found{false} {
    }

    bool visit(n2io::Unit unit) override {
        n2io::Index entry{};
        entry.type = unit.type();
        entry.version = unit.version();
        entry.assetId = assetId;
        entry.fragmentId = fragmentId;
        entry.id = unit.id();
        entry.flags = unit.flags();
        found = filter->isUnitNeeded(query.of<format::DNASchema>(entry), nullptr);
        return !found;
    }
};

using MutableImage = n2io::ReadWriteImage<format::DNASchema, format::ImageAllocator>;

// The Mutable twins an aggregate Canonical save materialises for the
// immutable sources it writes a unit of; each holds its source's own
// partition, cleaned. The sources' tables are walked for their changed
// partitions once each, not once a twin: the members of one zero-copy DNA
// share one.
class MutableTwins {
public:
    explicit MutableTwins(MemoryResource* memRes) :
        alloc_{memRes},
        twins_{PolyAllocator<Twin>{memRes}},
        walked_{nullptr},
        changed_{nullptr, memRes} {
    }

    MutableTwins(const MutableTwins&) = delete;
    MutableTwins& operator=(const MutableTwins&) = delete;

    // The twin holds the units the save keeps of the source's partition
    // and its Required units: for a source `kept` keeps a unit of,
    // exactly the set the residency check gated, so a streaming source's
    // unfetched, filtered-out units are never emitted.
    n2io::ResidentImage* materialize(n2io::ResidentImage* source, const n2io::ImageFilter* kept) {
        const auto* immutable = const_cast<const n2io::ResidentImage*>(source);
        const auto* impl = static_cast<const n2io::ImageImpl*>(immutable);
        Twin owned{alloc_.newObject(impl->databaseId(), impl->assetId(), impl->fragmentId(), alloc_.getMemoryResource()),
                   pma::PolyAllocatorDestroy<MutableImage>{alloc_.getMemoryResource()}};
        auto* twin = owned.get();
        twins_.push_back(std::move(owned));
        const n2io::IndexTable* table = n2io::indexTableOf(immutable);
        if (kept != nullptr && table != walked_) {
            changed_ = ChangedPartitions{table, alloc_.getMemoryResource()};
            walked_ = table;
        }
        const bool changed = kept != nullptr && changed_.holds(impl->assetId(), impl->fragmentId());
        const filters::FragmentFilter own{impl->assetId(), impl->fragmentId(), kept};
        impl::FragmentScope asked{impl::FragmentContext::Sets::Held, &own, changed ? twin : nullptr};
        const bool loaded = (immutable->traits() & n2io::traits::Reloadable) != 0u ? loadFromEmission(twin, source, &asked)
                                                                                   : loadFromBytes(twin, immutable, &asked);
        if (!loaded) {
            return nullptr;
        }
        n2io::ResidentImage* cleaned = twin;
        cleanMutableSources({&cleaned, 1u}, alloc_.getMemoryResource());
        return twin;
    }

private:
    static bool loadFromBytes(MutableImage* twin, const n2io::ResidentImage* immutable, n2io::ImageFilter* asked) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        BytesStream bytes{immutable->get(0), static_cast<std::size_t>(immutable->size()), 0u};
        N2IO_IGNORE_USELESS_CAST_POP
        return twin->load(&bytes, asked);
    }

    bool loadFromEmission(MutableImage* twin, n2io::ResidentImage* source, n2io::ImageFilter* asked) {
        BytesSink sink{alloc_.getMemoryResource()};
        const auto header = *n2io::viewAs<n2io::ImageHeader>(const_cast<const n2io::ResidentImage*>(source)->get(0));
        if (!n2io::impl::writeMergedImage<format::DNASchema>(header,
                                                             &source,
                                                             1u,
                                                             asked,
                                                             /*canonical=*/false,
                                                             &sink,
                                                             format::ImageAllocator{alloc_.getMemoryResource()})) {
            return false;
        }
        BytesStream bytes{sink.bytes.data(), sink.bytes.size(), 0u};
        return twin->load(&bytes, asked);
    }

    PolyAllocator<MutableImage> alloc_;
    using Twin = pma::ScopedPtr<MutableImage, pma::PolyAllocatorDestroy<MutableImage>>;
    pma::Vector<Twin> twins_;
    const n2io::IndexTable* walked_;
    ChangedPartitions changed_;
};

}  // namespace

ChangedPartitions::ChangedPartitions(const n2io::IndexTable* table, MemoryResource* memRes) :
    partitions{PolyAllocator<PartitionKey>{memRes}} {
    if (table == nullptr) {
        return;
    }
    n2io::impl::IndexQuery query{table};
    for (const auto& idx : *table) {
        if ((idx.flags & n2io::flags::Dirty) != 0u && (query.of<format::DNASchema>(idx).flags & n2io::flags::Derived) == 0u) {
            partitions.push_back(PartitionKey{idx.assetId, idx.fragmentId});
        }
    }
    std::sort(partitions.begin(), partitions.end());
    partitions.erase(std::unique(partitions.begin(), partitions.end()), partitions.end());
}

bool ChangedPartitions::holds(n2io::AssetId assetId, n2io::FragmentId fragmentId) const {
    return std::binary_search(partitions.begin(), partitions.end(), PartitionKey{assetId, fragmentId});
}

void cleanMutableSources(av::ArrayView<n2io::ResidentImage*> sources, MemoryResource* memRes) {
    for (auto* source : sources) {
        if ((source->traits() & n2io::traits::Mutable) == 0u) {
            continue;
        }
        const PolyAllocator<char> alloc{memRes};
        const n2io::UnitFlagsFilter derived{n2io::flags::Derived, n2io::flags::None};
        if (n2io::impl::clean<format::DNASchema>(source, alloc).numChangedUnits != 0u &&
            impl::evictPartitionUnits(source, &derived) != 0u) {
            N2IO_UNUSED(n2io::impl::clean<format::DNASchema>(source, alloc));
        }
    }
}

namespace {

// `fn(i, idx)` for each Dirty entry of the partition of each Mutable source i.
template<class TFn>
void forEachDirtyEntry(av::ArrayView<n2io::ResidentImage*> sources, TFn fn) {
    for (std::size_t i = 0u; i < sources.size(); ++i) {
        n2io::ResidentImage* source = sources[i];
        if ((source->traits() & n2io::traits::Mutable) == 0u) {
            continue;
        }
        const auto* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(source));
        if (indexTable == nullptr) {
            continue;
        }
        for (const auto& idx : *indexTable) {
            if (idx.assetId == source->assetId() && idx.fragmentId == source->fragmentId() &&
                (idx.flags & n2io::flags::Dirty) != 0u) {
                fn(i, idx);
            }
        }
    }
}

}  // namespace

DirtyUnits::DirtyUnits(av::ArrayView<n2io::ResidentImage*> sources_, MemoryResource* memRes) :
    sources{sources_},
    alloc{memRes},
    marked{nullptr},
    numMarked{0u} {
    std::size_t length = 0u;
    forEachDirtyEntry(sources, [&length](std::size_t /*source*/, const n2io::Index& /*idx*/) { ++length; });
    if (length == 0u) {
        return;
    }
    marked = alloc.allocate(length);
    forEachDirtyEntry(sources, [this](std::size_t source, const n2io::Index& idx) {
        marked[numMarked++] = Marked{source, n2io::UnitKey{idx.type, idx.version, idx.id}};
    });
}

DirtyUnits::~DirtyUnits() {
    if (marked != nullptr) {
        alloc.deallocate(marked, numMarked);
    }
}

void DirtyUnits::restore() const {
    for (std::size_t i = 0u; i < numMarked; ++i) {
        n2io::ResidentImage* source = sources[marked[i].source];
        if (n2io::Index* idx = n2io::indexTableOf(source)->get(marked[i].unit, source->assetId(), source->fragmentId())) {
            idx->flags |= n2io::flags::Dirty;
        }
    }
}

bool partitionHasSurvivor(const n2io::IndexTable& indexTable,
                          const n2io::ImageFilter& filter,
                          n2io::AssetId assetId,
                          n2io::FragmentId fragmentId,
                          const n2io::FilterContext* context) {
    n2io::impl::IndexQuery query{&indexTable};
    for (const auto& idx : indexTable) {
        if (idx.assetId != assetId || idx.fragmentId != fragmentId) {
            continue;
        }
        if (filter.isUnitNeeded(query.of<format::DNASchema>(idx), context)) {
            return true;
        }
    }
    return false;
}

Result admitSourceSet(av::ArrayView<n2io::ResidentImage*> sources,
                      const n2io::ImageFilter* filter,
                      SavePolicy policy,
                      pma::Vector<PartitionKey>* survivors) {
    if (policy == SavePolicy::Verbatim && filter != nullptr) {
        return Result{Status::InvalidSavePolicy, 0u};
    }
    for (auto* source : sources) {
        if (policy == SavePolicy::Verbatim && (source->traits() & n2io::traits::Reloadable) != 0u) {
            return Result{Status::InvalidSavePolicy, 0u};
        }
    }
    // Survivor prescan mirrors the merged writer's admissibility: each source
    // contributes only entries matching its own identity tuple, so foreign
    // entries of a zero-copy aggregate backing neither count nor resurrect.
    survivors->clear();
    PartitionRequiredFilter requiredFilter{filter, survivors};
    const n2io::ImageFilter* effectiveFilter = filter;
    if (filter != nullptr) {
        for (auto* source : sources) {
            const auto* sourceImage = const_cast<const n2io::ResidentImage*>(source);
            const auto* impl = static_cast<const n2io::ImageImpl*>(sourceImage);
            const auto assetId = impl->assetId();
            const auto fragmentId = impl->fragmentId();
            const auto* indexTable = n2io::viewAs<n2io::IndexTable>(sourceImage->get(sizeof(n2io::ImageHeader)));
            if (indexTable != nullptr && partitionHasSurvivor(*indexTable, *filter, assetId, fragmentId, nullptr)) {
                survivors->push_back(PartitionKey{assetId, fragmentId});
            }
        }
        effectiveFilter = &requiredFilter;
    }
    for (auto* source : sources) {
        auto* partition = static_cast<n2io::ImageImpl*>(source);
        const auto scope = n2io::validation::partitionOf(partition->assetId(), partition->fragmentId(), effectiveFilter);
        if (!impl::holdsReadyUnits(source, scope)) {
            return Result{Status::UnitNotResident, 0u};
        }
    }
    return Result{};
}

Result saveSourceSet(av::ArrayView<n2io::ResidentImage*> sources,
                     const n2io::ImageFilter* filter,
                     SavePolicy policy,
                     const pma::Vector<PartitionKey>& survivors,
                     BoundedIOStream* stream,
                     MemoryResource* memRes) {
    PartitionRequiredFilter requiredFilter{filter, &survivors};
    const n2io::ImageFilter* effectiveFilter = filter != nullptr ? &requiredFilter : nullptr;
    // The emitter streams payloads verbatim, so a Canonical write is of clean
    // sources or tombstoned SlotMap tails and orphaned pointer targets would
    // ship, diverging from the whole-backing fast path's output. An
    // immutable source - zero-copy or streaming - cannot clean in place: a
    // Mutable twin holding just its partition cleans and stands in for it,
    // unless the filter keeps no unit of the source - nothing of it is
    // written, so no unit of it is read. Verbatim never cleans.
    pma::Vector<n2io::ResidentImage*> emitted{sources.begin(), sources.end(), PolyAllocator<n2io::ResidentImage*>{memRes}};
    MutableTwins twins{memRes};
    if (policy == SavePolicy::Canonical) {
        for (std::size_t i = 0; i < emitted.size(); ++i) {
            auto* source = emitted[i];
            if ((source->traits() & n2io::traits::Mutable) != 0u) {
                continue;
            }
            if (effectiveFilter != nullptr) {
                auto* partition = static_cast<n2io::ImageImpl*>(source);
                KeptUnit kept{effectiveFilter, partition};
                source->enumerate(&kept);
                if (!kept.found) {
                    continue;
                }
            }
            auto* twin = twins.materialize(source, effectiveFilter);
            if (twin == nullptr) {
                return Result{Status::SaveFailed, 0u};
            }
            emitted[i] = twin;
        }
    }
    // The first source's header as emitted: a twin's is its source's, and
    // the writer computes manifestHash itself. Const bind: non-const
    // get(0) on a ReadOnlyImage asserts.
    n2io::ImageHeader header;
    if (emitted.size() == 0u) {
        header = format::DNASchema::expectedHeader();
    } else {
        header = *n2io::viewAs<n2io::ImageHeader>(const_cast<const n2io::ResidentImage*>(emitted[0])->get(0));
    }
    const auto startPos = stream->tell();
    if (!n2io::impl::writeMergedImage<format::DNASchema>(header,
                                                         emitted.data(),
                                                         emitted.size(),
                                                         effectiveFilter,
                                                         policy == SavePolicy::Canonical,
                                                         stream,
                                                         format::ImageAllocator{memRes})) {
        return Result{Status::SaveFailed, 0u};
    }
    return Result{Status::Ok, stream->tell() - startPos};
}

}  // namespace dna3
