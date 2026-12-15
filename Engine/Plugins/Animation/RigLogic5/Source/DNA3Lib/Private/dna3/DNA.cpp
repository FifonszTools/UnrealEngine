// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/Backing.h"
#include "dna3/DNAImpl.h"
#include "dna3/Filters.h"
#include "dna3/FragmentImpl.h"
#include "dna3/Introspect.h"
#include "dna3/IntrospectImpl.h"
#include "dna3/SaveImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"

#include <n2io/Buffer.h>
#include <n2io/Compact.h>
#include <n2io/Convert.h>
#include <n2io/Hash.h>
#include <n2io/ImageImpl.h>
#include <n2io/Introspect.h>
#include <n2io/Schema.h>
#include <n2io/Streaming.h>
#include <n2io/Types.h>
#include <n2io/Utils.h>
#include <n2io/Validation.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace dna3 {

DNA::DNA(MemoryResource* memRes_) :
    pImpl{makeScoped(PolyAllocatorCreate<Impl>{memRes_}, PolyAllocatorDestroy<Impl>{memRes_}, memRes_)} {
}

DNA* DNA::create(MemoryResource* memRes) {
    PolyAllocator<DNA> alloc{memRes};
    DNA* instance = alloc.allocateObject(1);
    new (instance) DNA(memRes);
    return instance;
}

DNA* DNA::create(const DNA& source, MemoryResource* memRes) {
    auto copy = makeScoped<DNA>(memRes);
    for (const auto* fragment : source.fragments()) {
        const n2io::ResidentImage* backing = fragment->pImpl->image();
        Fragment* twin = nullptr;
        if ((backing->traits() & n2io::traits::Mutable) != 0u) {
            twin = Fragment::create(*fragment, memRes);
        } else if (n2io::impl::immutable(backing)) {
            twin = Fragment::Impl::viewOf(*fragment, memRes);
        }
        ScopedPtr<Fragment, FactoryDestroy<Fragment>> member{twin, FactoryDestroy<Fragment>{}};
        if (!member || !copy->attach(std::move(member))) {
            return nullptr;
        }
    }
    return copy.release();
}

void DNA::destroy(const DNA* instance) {
    if (instance == nullptr) {
        return;
    }
    auto* mutableInstance = const_cast<DNA*>(instance);
    auto* memRes = mutableInstance->pImpl->memRes;
    for (auto* frag : mutableInstance->pImpl->fragments) {
        Fragment::destroy(frag);
    }
    PolyAllocator<DNA> alloc{memRes};
    instance->~DNA();
    alloc.deallocateObject(mutableInstance, 1);
}

Result DNA::validate(ValidationTier tiers, const n2io::ImageFilter* filter) const {
    for (const auto* frag : fragments()) {
        if (filter != nullptr) {
            const auto* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(frag->pImpl->image()));
            // A fragment left out on answers that stood on no statement is
            // validated: its validate refuses them.
            const impl::FragmentScope scope{*frag, filter};
            if (indexTable != nullptr &&
                !partitionHasSurvivor(*indexTable, scope, frag->assetId(), frag->fragmentId(), nullptr) && !scope.unanswered()) {
                continue;
            }
        }
        const auto result = frag->validate(tiers, filter);
        if (!result) {
            return result;
        }
    }
    return Result{Status::Ok, 0u};
}

Result DNA::convert(FileVersion target) {
    if (!convertible(target)) {
        return Result{Status::ConversionFailed, 0u};
    }
    // Every backing is checked before the first capture: a checkpoint
    // restore writes through the image, which a non-Mutable backing refuses.
    for (const auto* frag : pImpl->fragments) {
        if ((frag->pImpl->image()->traits() & n2io::traits::Mutable) == 0u || !convertible(frag->fileVersion())) {
            return Result{Status::ConversionFailed, 0u};
        }
    }

    // Rolls back every Fragment and extension on any failure; the publication
    // itself is sequential, so no reader may run mid-operation.
    pma::Vector<Fragment::Impl::Checkpoint> checkpoints{PolyAllocator<Fragment::Impl::Checkpoint>{pImpl->memRes}};
    checkpoints.reserve(pImpl->fragments.size());
    for (auto* frag : pImpl->fragments) {
        checkpoints.emplace_back(PolyAllocator<char>{pImpl->memRes});
        checkpoints.back().capture(frag->pImpl->image());
    }

    auto rollback = [&]() {
        for (std::size_t i = 0; i < pImpl->fragments.size(); ++i) {
            checkpoints[i].restore(pImpl->fragments[i]->pImpl->image());
        }
    };

    for (auto* frag : pImpl->fragments) {
        const auto converted = frag->pImpl->convert(target);
        if (!converted) {
            rollback();
            return converted;
        }
    }

    return Result{Status::Ok, 0u};
}

Result DNA::clean() {
    for (const auto* frag : pImpl->fragments) {
        if (!cleanable(frag->pImpl->image()) && frag->pImpl->hasExtensions()) {
            return Result{Status::ImmutableBacking, 0u};
        }
    }
    n2io::SizeType total = 0u;
    for (auto* frag : pImpl->fragments) {
        if (!cleanable(frag->pImpl->image())) {
            continue;
        }
        const auto result = frag->clean();
        if (!result) {
            return result;
        }
        total += result.data;
    }
    return Result{Status::Ok, total};
}

Result DNA::compact(CompactInfo* info) {
    n2io::SizeType total = 0u;
    CompactInfo summed{};
    for (auto* frag : pImpl->fragments) {
        CompactInfo one{};
        const auto result = frag->compact(info != nullptr ? &one : nullptr);
        if (!result) {
            if (info != nullptr) {
                *info = CompactInfo{};
            }
            return result;
        }
        total += result.data;
        summed.undeclaredUnits += one.undeclaredUnits;
    }
    if (info != nullptr) {
        *info = summed;
    }
    return Result{Status::Ok, total};
}

Result DNA::attach(ScopedPtr<Fragment, FactoryDestroy<Fragment>>&& fragment) {
    if (fragment.get() == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const auto dbId = fragment->databaseId();
    const auto aid = fragment->assetId();
    const auto fid = fragment->fragmentId();
    if (!pImpl->compatible(dbId)) {
        return Result{Status::IncompatibleDatabase, 0u};
    }
    for (const auto* loaded : pImpl->fragments) {
        if (loaded->assetId() == aid && loaded->fragmentId() == fid) {
            return Result{Status::Collision, 0u};
        }
    }
    fragment->pImpl->held = true;
    pImpl->fragments.push_back(fragment.release());
    return Result{Status::Ok, 0u};
}

ScopedPtr<Fragment, FactoryDestroy<Fragment>> DNA::detach(n2io::AssetId assetId, n2io::FragmentId fragmentId) {
    for (auto it = pImpl->fragments.begin(); it != pImpl->fragments.end(); ++it) {
        Fragment* frag = *it;
        if (frag->assetId() == assetId && frag->fragmentId() == fragmentId) {
            pImpl->fragments.erase(it);
            frag->pImpl->held = false;
            return ScopedPtr<Fragment, FactoryDestroy<Fragment>>{frag, FactoryDestroy<Fragment>{}};
        }
    }
    return ScopedPtr<Fragment, FactoryDestroy<Fragment>>{nullptr, FactoryDestroy<Fragment>{}};
}

av::ArrayView<Fragment*> DNA::fragments() {
    return {pImpl->fragments.data(), pImpl->fragments.size()};
}

av::ArrayView<const Fragment* const> DNA::fragments() const {
    return {pImpl->fragments.data(), pImpl->fragments.size()};
}

Fragment* DNA::find(n2io::AssetId assetId, n2io::FragmentId fragmentId) {
    for (auto* frag : pImpl->fragments) {
        if (frag->assetId() == assetId && frag->fragmentId() == fragmentId) {
            return frag;
        }
    }
    return nullptr;
}

const Fragment* DNA::find(n2io::AssetId assetId, n2io::FragmentId fragmentId) const {
    for (const auto* frag : pImpl->fragments) {
        if (frag->assetId() == assetId && frag->fragmentId() == fragmentId) {
            return frag;
        }
    }
    return nullptr;
}

namespace {

// The caller's filter asked, about a unit of a partition, with the context
// of the one fragment the save writes that partition from: the save's one
// pass over twins - fragments under one partition. Of twins the save writes
// the first the filter keeps a unit of, else the first, where it does not
// collide; the writer asks by partition, so the others are no source of the
// save (each writes nothing under its own context) and no unit is asked
// with another fragment's context. Fragments ascending by key hold no twin
// and are asked of in place; else they are asked of sorted by key.
class SourceScopes final : public n2io::ImageFilter {
public:
    SourceScopes(const pma::Vector<Fragment*>& fragments, const n2io::ImageFilter* filter_, MemoryResource* memRes) :
        filter{filter_},
        scopes{PolyAllocator<impl::FragmentScope>{memRes}},
        keys{PolyAllocator<PartitionKey>{memRes}},
        writers{PolyAllocator<std::size_t>{memRes}},
        writes{PolyAllocator<bool>{memRes}},
        collision{false} {
        retake(fragments);
        keys.reserve(fragments.size());
        writers.reserve(fragments.size());
        bool ascend = true;
        for (std::size_t i = 0u; i < fragments.size(); ++i) {
            keys.push_back(PartitionKey{fragments[i]->assetId(), fragments[i]->fragmentId()});
            writers.push_back(i);
            ascend = ascend && (i == 0u || keys[i - 1u] < keys[i]);
        }
        writes.assign(fragments.size(), true);
        if (!ascend) {
            std::sort(writers.begin(), writers.end(), [this](std::size_t x, std::size_t y) {
                return keys[x] < keys[y] || (keys[x] == keys[y] && x < y);
            });
            chooseAmongTwins(fragments);
        }
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        const impl::FragmentScope* scope = scopeOf(unit.assetId, unit.fragmentId);
        return scope != nullptr && scope->isUnitNeeded(unit, context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        const impl::FragmentScope* scope = scopeOf(range.assetId, range.fragmentId);
        return scope != nullptr && scope->isUnitRangeNeeded(range, context);
    }

    // The scope of the partition's writer, null where none writes it.
    const impl::FragmentScope* scopeOf(n2io::AssetId a, n2io::FragmentId f) const {
        const PartitionKey key{a, f};
        const auto at = std::lower_bound(keys.begin(), keys.end(), key);
        return at != keys.end() && *at == key ? &scopes[writers[static_cast<std::size_t>(at - keys.begin())]] : nullptr;
    }

    // The scopes read again from `fragments`, the fragments it was built
    // over, the twins chosen kept: a compaction or a clean moves the
    // Descriptors their statements read.
    void retake(const pma::Vector<Fragment*>& fragments) {
        scopes.clear();
        scopes.reserve(fragments.size());
        for (const Fragment* frag : fragments) {
            scopes.emplace_back(*frag, filter);
        }
    }

    bool collides() const {
        return collision;
    }

    // Whether the save writes from the `i`th fragment it was built over.
    bool writesFrom(std::size_t i) const {
        return writes[i];
    }

    // The dry ask of each source in `fragments`, the fragments it was built over.
    bool answersUnheld(const pma::Vector<Fragment*>& fragments) const {
        for (std::size_t i = 0u; i < scopes.size(); ++i) {
            if (scopes[i].answersUnheld(*fragments[i])) {
                return true;
            }
        }
        return false;
    }

private:
    // Over each run of twins in `writers`, sorted by key and then by
    // position: the one writer kept, the collision found.
    void chooseAmongTwins(const pma::Vector<Fragment*>& fragments) {
        const n2io::UnitTypeFilter required = filters::presets::required();
        std::size_t lead = 0u;
        while (lead < writers.size()) {
            std::size_t end = lead + 1u;
            while (end < writers.size() && keys[writers[end]] == keys[writers[lead]]) {
                ++end;
            }
            if (end - lead > 1u) {
                std::size_t writer = writers[lead];
                std::size_t kept = 0u;
                std::size_t written = 0u;
                for (std::size_t k = lead; k < end; ++k) {
                    const std::size_t i = writers[k];
                    const bool keeps = keepsAUnitOf(*fragments[i], scopes[i]);
                    writer = keeps && kept == 0u ? i : writer;
                    kept += keeps ? 1u : 0u;
                    written += keeps || keepsAUnitOf(*fragments[i], required) ? 1u : 0u;
                    writes[i] = false;
                }
                writes[writer] = true;
                collision = collision || (kept != 0u && written > 1u);
            }
            lead = end;
        }
        writers.erase(std::remove_if(writers.begin(), writers.end(), [this](std::size_t i) { return !writes[i]; }),
                      writers.end());
        pma::Vector<PartitionKey> byKey{keys.get_allocator()};
        byKey.reserve(writers.size());
        for (const std::size_t i : writers) {
            byKey.push_back(keys[i]);
        }
        keys.swap(byKey);
    }

    static bool keepsAUnitOf(const Fragment& fragment, const n2io::ImageFilter& asked) {
        const auto* indexTable = n2io::indexTableOf(static_cast<const n2io::Image*>(ext::Backing::image(&fragment)));
        return indexTable != nullptr &&
               partitionHasSurvivor(*indexTable, asked, fragment.assetId(), fragment.fragmentId(), nullptr);
    }

    const n2io::ImageFilter* filter;
    pma::Vector<impl::FragmentScope> scopes;
    // The fragments the save writes from, ascending by key, and their keys:
    // the fragments' own keys while the twins are sought.
    pma::Vector<PartitionKey> keys;
    pma::Vector<std::size_t> writers;
    pma::Vector<bool> writes;
    bool collision;
};

}  // namespace

Result DNA::save(BoundedIOStream* stream, SavePolicy policy, const n2io::ImageFilter* filter) const {
    if (stream == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (policy == SavePolicy::Canonical) {
        for (const auto* frag : pImpl->fragments) {
            if (cleanable(frag->pImpl->image())) {
                return Result{Status::InvalidSavePolicy, 0u};
            }
        }
    }
    // What is left writes into no fragment; one implementation backs both
    // access paths.
    return const_cast<DNA*>(this)->save(stream, policy, filter);
}

Result DNA::save(BoundedIOStream* stream, SavePolicy policy, const n2io::ImageFilter* filter) {
    if (stream == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    const auto& held = pImpl->fragments;
    if (policy == SavePolicy::Verbatim) {
        if (filter != nullptr) {
            return Result{Status::InvalidSavePolicy, 0u};
        }
        for (const auto* frag : held) {
            if ((frag->pImpl->image()->traits() & n2io::traits::Reloadable) != 0u) {
                return Result{Status::InvalidSavePolicy, 0u};
            }
        }
    }
    const auto checkSources = [this, policy]() -> Result {
        if (policy == SavePolicy::Canonical) {
            for (const auto* frag : pImpl->fragments) {
                if (!cleanable(frag->pImpl->image()) && frag->pImpl->hasExtensions()) {
                    return Result{Status::ImmutableBacking, 0u};
                }
            }
        }
        // The image's one header takes the first fragment's file version,
        // and no unit converts on the way out.
        for (const auto* frag : pImpl->fragments) {
            if (frag->fileVersion() != pImpl->fragments[0]->fileVersion()) {
                return Result{Status::MixedFileVersions, 0u};
            }
        }
        return Result{};
    };
    // Each member the save writes a unit of alone - every member under a
    // null `scopes` - its extensions compacted, then its Mutable source
    // cleaned through the base schema: a member left out keeps its changed
    // state. `survivors` are admitSourceSet's under `scopes`.
    const auto compactAndClean = [this, policy](const SourceScopes* scopes,
                                                const pma::Vector<PartitionKey>& survivors) -> Result {
        const auto writes = [this, scopes, &survivors](std::size_t i) {
            return scopes == nullptr ||
                   (scopes->writesFrom(i) &&
                    std::find(survivors.begin(), survivors.end(), Impl::keyOf(*pImpl->fragments[i])) != survivors.end());
        };
        if (policy == SavePolicy::Canonical) {
            for (std::size_t i = 0u; i < pImpl->fragments.size(); ++i) {
                if (writes(i)) {
                    const auto compacted = pImpl->fragments[i]->pImpl->compactExtensions();
                    if (!compacted) {
                        return compacted;
                    }
                }
            }
            for (std::size_t i = 0u; i < pImpl->fragments.size(); ++i) {
                n2io::ResidentImage* image = pImpl->fragments[i]->pImpl->image();
                if (writes(i)) {
                    cleanMutableSources({&image, 1u}, pImpl->memRes);
                }
            }
        }
        return Result{};
    };
    if (filter != nullptr) {
        SourceScopes scopes{held, filter, pImpl->memRes};
        if (scopes.collides()) {
            return Result{Status::Collision, 0u};
        }
        const Result checked = checkSources();
        if (!checked) {
            return checked;
        }
        if (scopes.answersUnheld(held)) {
            return Result{Status::UnitNotResident, 0u};
        }
        pma::Vector<n2io::ResidentImage*> sources{PolyAllocator<n2io::ResidentImage*>{pImpl->memRes}};
        sources.reserve(held.size());
        for (std::size_t i = 0u; i < held.size(); ++i) {
            if (scopes.writesFrom(i)) {
                sources.push_back(held[i]->pImpl->image());
            }
        }
        pma::Vector<PartitionKey> survivors{PolyAllocator<PartitionKey>{pImpl->memRes}};
        const Result admitted = admitSourceSet({sources.data(), sources.size()}, &scopes, policy, &survivors);
        if (!admitted) {
            return admitted;
        }
        const DirtyUnits marked{{sources.data(), sources.size()}, pImpl->memRes};
        const Result cleaned = compactAndClean(&scopes, survivors);
        if (!cleaned) {
            return cleaned;
        }
        scopes.retake(held);
        const Result written = saveSourceSet({sources.data(), sources.size()}, &scopes, policy, survivors, stream, pImpl->memRes);
        if (!written) {
            marked.restore();
        }
        return written;
    }
    // A scan of every pair reads about held/2 keys per fragment and a sort's
    // comparison two, so the scan counts as held/4 searches (measured: 16
    // held scan cheaper, 24 sort cheaper).
    if (!Impl::sortingPays(held.size() / 4u, held.size())) {
        for (std::size_t later = 1u; later < held.size(); ++later) {
            const auto key = Impl::keyOf(*held[later]);
            for (std::size_t earlier = 0u; earlier < later; ++earlier) {
                if (Impl::keyOf(*held[earlier]) == key) {
                    return Result{Status::Collision, 0u};
                }
            }
        }
    } else if (!pImpl->keysAscend(held.size())) {
        pma::Vector<Fragment*> sorted{PolyAllocator<Fragment*>{pImpl->memRes}};
        pImpl->sortByKey(held.size(), &sorted);
        for (std::size_t later = 1u; later < sorted.size(); ++later) {
            if (Impl::keyOf(*sorted[later - 1u]) == Impl::keyOf(*sorted[later])) {
                return Result{Status::Collision, 0u};
            }
        }
    }
    const Result checked = checkSources();
    if (!checked) {
        return checked;
    }
    // Fragment::save's whole-backing fast path avoids the merged writer's
    // manifest allocation and drives the fragment's own extensions.
    if (pImpl->fragments.size() == 1u) {
        Fragment* frag = pImpl->fragments[0];
        if ((frag->pImpl->image()->traits() & n2io::traits::Reloadable) == 0u) {
            return frag->save(stream, policy);
        }
    }
    pma::Vector<n2io::ResidentImage*> sources{PolyAllocator<n2io::ResidentImage*>{pImpl->memRes}};
    sources.reserve(held.size());
    for (auto* frag : held) {
        sources.push_back(frag->pImpl->image());
    }
    pma::Vector<PartitionKey> survivors{PolyAllocator<PartitionKey>{pImpl->memRes}};
    const Result admitted = admitSourceSet({sources.data(), sources.size()}, nullptr, policy, &survivors);
    if (!admitted) {
        return admitted;
    }
    const DirtyUnits marked{
        {policy == SavePolicy::Canonical ? sources.data() : nullptr, policy == SavePolicy::Canonical ? sources.size() : 0u},
        pImpl->memRes};
    const Result cleaned = compactAndClean(nullptr, survivors);
    if (!cleaned) {
        return cleaned;
    }
    const Result written = saveSourceSet({sources.data(), sources.size()}, nullptr, policy, survivors, stream, pImpl->memRes);
    if (!written) {
        marked.restore();
    }
    return written;
}

Result DNA::load(const char* buffer, std::size_t size) {
    if (buffer == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (!n2io::validation::isValidHeader<format::DNASchema>(buffer, size)) {
        return Result{Status::InvalidHeader, 0u};
    }
    if (!n2io::validation::isValidIndexTable(buffer, size, size)) {
        return Result{Status::CorruptManifest, 0u};
    }

    const auto* view = n2io::viewAs<format::DNASchema>(buffer);
    const auto numPre = pImpl->fragments.size();
    const auto result = pImpl->loadPartitions(
        view->header.databaseId,
        &view->indexTable,
        nullptr,
        [&](n2io::AssetId assetId, n2io::FragmentId fragmentId, Status& refusal) -> Fragment* {
            Fragment* fragment = Fragment::create(pImpl->memRes);
            if (!fragment->pImpl->load(view->header.databaseId, assetId, fragmentId, buffer, size)) {
                Fragment::destroy(fragment);
                refusal = Status::LoadFailed;
                return nullptr;
            }
            return fragment;
        },
        []() { return Status::Ok; });
    if (!result) {
        return result;
    }
    // Every partition views the one buffer: counted once, not per fragment.
    return loadVerdict(view->header.version, pImpl->fragments.size() > numPre ? size : std::size_t{0});
}

Result DNA::load(BoundedIOStream* stream, const n2io::ImageFilter* filter) {
    if (stream == nullptr) {
        return Result{Status::NullArgument, 0u};
    }

    pma::Vector<char, format::ImageAllocator> manifest{format::ImageAllocator{pImpl->memRes}};
    {
        const auto peeked = peekManifest(stream, manifest);
        if (!peeked) {
            return peeked;
        }
    }

    const auto* view = n2io::viewAs<format::DNASchema>(manifest.data());
    const ChangedPartitions changed{filter != nullptr ? &view->indexTable : nullptr, pImpl->memRes};
    const auto result = pImpl->loadPartitions(
        view->header.databaseId,
        &view->indexTable,
        filter,
        [&](n2io::AssetId assetId, n2io::FragmentId fragmentId, Status& refusal) -> Fragment* {
            Fragment* fragment = Fragment::create(pImpl->memRes);
            const Status loaded = fragment->pImpl->load(view->header.databaseId, assetId, fragmentId, stream, changed, filter);
            if (loaded != Status::Ok) {
                Fragment::destroy(fragment);
                refusal = loaded;
                return nullptr;
            }
            // A fragment this call creates has no extension attached: the
            // base schema's gate alone.
            const auto validated = fragment->pImpl->validateOrdinalCounters();
            if (!validated) {
                Fragment::destroy(fragment);
                refusal = validated.status;
                return nullptr;
            }
            return fragment;
        },
        []() { return Status::Ok; });
    if (!result) {
        return result;
    }
    return loadVerdict(view->header.version, result.data);
}

namespace {

// The schema walk of the extensions a giver carries, folded against its
// receiver: whether an extension attached to the receiver declares every
// unit walked.
struct DeclaredByReceiver final : n2io::SchemaVisitor {
    explicit DeclaredByReceiver(const Fragment& receiver) :
        attached{receiver},
        all{true} {
    }

    void onUnitBegin(const n2io::UnitMetadata& metadata) override {
        all = all && attached.declares(metadata.type, metadata.version);
    }

    impl::AttachedUnitDeclarations attached;
    bool all;
};

}  // namespace

Result DNA::load(DNA* source) {
    if (source == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (source == this) {
        return Result{Status::LoadFailed, 0u};
    }
    auto& members = source->pImpl->fragments;
    pma::Vector<Impl::Pair> pairs{PolyAllocator<Impl::Pair>{pImpl->memRes}};
    pairs.reserve(members.size());
    for (auto* giver : members) {
        if ((giver->traits() & n2io::traits::Mutable) == 0u) {
            continue;
        }
        Fragment* receiver = find(giver->assetId(), giver->fragmentId());
        if (receiver == nullptr || !giver->pImpl->ownsExtensions()) {
            return Result{Status::LoadFailed, 0u};
        }
        for (const auto& ahead : pairs) {
            if (ahead.receiver == receiver) {
                return Result{Status::LoadFailed, 0u};
            }
        }
        DeclaredByReceiver declared{*receiver};
        if (!impl::introspect(*giver, declared, impl::Pass::Delta) || !declared.all) {
            return Result{Status::LoadFailed, 0u};
        }
        const auto taking = receiver->pImpl->requireTakeable(*giver->pImpl);
        if (!taking) {
            return taking;
        }
        pairs.push_back(Impl::Pair{giver, receiver, Fragment::Impl::Checkpoint{PolyAllocator<char>{receiver->pImpl->memRes}}});
    }
    for (const auto& pair : pairs) {
        const auto given = pair.giver->databaseId();
        if (given != pairs[0].giver->databaseId() || (!pImpl->compatible(given) && pairs.size() != pImpl->fragments.size())) {
            return Result{Status::IncompatibleDatabase, 0u};
        }
    }

    Result loaded{Status::Ok, pairs.size()};
    for (std::size_t i = 0u; i < pairs.size(); ++i) {
        const auto taken = pairs[i].receiver->pImpl->take(*pairs[i].giver->pImpl, pairs[i].checkpoint);
        if (!taken.supported()) {
            for (std::size_t ahead = 0u; ahead < i; ++ahead) {
                pairs[ahead].checkpoint.restore(pairs[ahead].receiver->pImpl->image());
            }
            return taken;
        }
        loaded = foldLoadVerdict(loaded, taken);
    }

    // `pairs` lists the givers in `members`' order.
    std::size_t kept = 0u;
    std::size_t ended = 0u;
    for (std::size_t i = 0u; i < members.size(); ++i) {
        if (ended < pairs.size() && pairs[ended].giver == members[i]) {
            Fragment::destroy(members[i]);
            ++ended;
        } else {
            members[kept++] = members[i];
        }
    }
    members.resize(kept);
    return loaded;
}

Result DNA::load(const char* manifest,
                 std::size_t manifestSize,
                 n2io::RangedByteSource* source,
                 const n2io::ImageFilter* filter,
                 n2io::Mutex completionMutex) {
    if (manifest == nullptr || source == nullptr) {
        return Result{Status::NullArgument, 0u};
    }

    if (!n2io::validation::isValidHeader<format::DNASchema>(manifest, manifestSize)) {
        return Result{Status::InvalidHeader, 0u};
    }
    if (!n2io::validation::isValidIndexTable(manifest, manifestSize, source->size())) {
        return Result{Status::CorruptManifest, 0u};
    }

    const auto* view = n2io::viewAs<format::DNASchema>(manifest);
    const ChangedPartitions changed{filter != nullptr ? &view->indexTable : nullptr, pImpl->memRes};
    const auto result = pImpl->loadPartitions(
        view->header.databaseId,
        &view->indexTable,
        filter,
        [&](n2io::AssetId assetId, n2io::FragmentId fragmentId, Status& refusal) -> Fragment* {
            Fragment* fragment = Fragment::create(pImpl->memRes);
            const Status loaded = fragment->pImpl->load(view->header.databaseId,
                                                        assetId,
                                                        fragmentId,
                                                        manifest,
                                                        manifestSize,
                                                        source,
                                                        changed,
                                                        filter,
                                                        completionMutex);
            if (loaded != Status::Ok) {
                Fragment::destroy(fragment);
                refusal = loaded;
                return nullptr;
            }
            return fragment;
        },
        []() { return Status::Ok; });
    if (!result) {
        return result;
    }
    return loadVerdict(view->header.version, result.data);
}

}  // namespace dna3
