// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Private: the DNA pImpl layout. Not installed.

#include "dna3/DNA.h"
#include "dna3/FiltersImpl.h"
#include "dna3/FragmentImpl.h"
#include "dna3/SaveImpl.h"
#include "dna3/Schema.h"
#include "dna3/TypeDefs.h"
#include "dna3/Types.h"

#include <n2io/Image.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/Utils.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <limits>

namespace dna3 {

struct DNA::Impl {
    MemoryResource* memRes;
    // Owned.
    pma::Vector<Fragment*> fragments;

    explicit Impl(MemoryResource* memRes_) :
        memRes{memRes_},
        fragments{PolyAllocator<Fragment*>{memRes_}} {
    }

    // Whether `databaseId` is this DNA's: its first fragment's, any while
    // it holds none.
    bool compatible(n2io::DatabaseId databaseId) const {
        return fragments.empty() || fragments[0]->databaseId() == databaseId;
    }

    static PartitionKey keyOf(const Fragment& frag) {
        const n2io::ResidentImage* image = frag.pImpl->image();
        return PartitionKey{image->assetId(), image->fragmentId()};
    }

    // Whether `searches` among `length` fragments cost less over them sorted
    // than by a scan each: scans read searches x length keys, the sort and
    // its bisections about (length + searches) x log2(length), so the sort
    // pays once the searches outnumber log2(length).
    static bool sortingPays(std::size_t searches, std::size_t length) {
        return length > 1u && (searches >= static_cast<std::size_t>(std::numeric_limits<std::size_t>::digits) ||
                               (std::size_t{1} << searches) > length);
    }

    // Whether the first `length` fragments ascend strictly by key: they hold
    // no twin and bisect in place, so neither a load nor a save constructs a
    // scratch for them.
    bool keysAscend(std::size_t length) const {
        PartitionKey previous = length != 0u ? keyOf(*fragments[0]) : PartitionKey{};
        for (std::size_t k = 1u; k < length; ++k) {
            const PartitionKey key = keyOf(*fragments[k]);
            if (!(previous < key)) {
                return false;
            }
            previous = key;
        }
        return true;
    }

    // The first `length` fragments sorted by key on `scratch`, the one form
    // that brings twins adjacent.
    void sortByKey(std::size_t length, pma::Vector<Fragment*>* scratch) const {
        scratch->assign(fragments.begin(), fragments.begin() + static_cast<std::ptrdiff_t>(length));
        std::sort(scratch->begin(), scratch->end(), [](const Fragment* a, const Fragment* b) { return keyOf(*a) < keyOf(*b); });
    }

    // A giver of load(DNA*), the fragment taking what it holds and that
    // fragment's image as before its load.
    struct Pair {
        Fragment* giver;
        Fragment* receiver;
        Fragment::Impl::Checkpoint checkpoint;
    };

    // One Fragment per partition of the manifest surviving `filter`.
    // Atomic: on Collision / IncompatibleDatabase / a refusing factory
    // (null, with its non-Ok Status in `refusal`) / a non-Ok `acceptAll`
    // over the attached set, the fragments added by this call are destroyed
    // and the DNA is as on entry - which holds because the factory only
    // creates the fragment this call then owns and the acceptor only
    // validates: neither mutates a fragment attached before the call. Ok's
    // `data` sums the extent of the backings this call attached.
    // Takes the IndexTable rather than a schema-bound view so this header
    // stays free of the full typelist.
    template<class TFragmentCreator, class TAcceptAll>
    Result loadPartitions(n2io::DatabaseId blobDbId,
                          const n2io::IndexTable* indexTable,
                          const n2io::ImageFilter* filter,
                          TFragmentCreator createFragment,
                          TAcceptAll acceptAll) {
        const std::size_t numPre = fragments.size();
        auto rollback = [&]() {
            for (std::size_t k = numPre; k < fragments.size(); ++k) {
                Fragment::destroy(fragments[k]);
            }
            fragments.resize(numPre);
        };

        // The table's version-agnostic lookup names no entry among version
        // twins: a fragment over a second identity record of its partition
        // could not answer for its own metadata unit. The gated table holds
        // one version's records in ascending key order; the verdict does not
        // rely on it, the cost does: a span that ascends whole holds no twin,
        // any other is sorted on scratch from `memRes` to bring twins
        // adjacent.
        std::size_t records = 0u;
        bool ascending = true;
        PartitionKey previous{};
        forEachIdentityRecord(*indexTable, [&](const n2io::Index& record) -> bool {
            const PartitionKey key{record.assetId, record.fragmentId};
            ascending = ascending && (records == 0u || previous < key);
            previous = key;
            ++records;
            return true;
        });
        if (!ascending) {
            pma::Vector<PartitionKey> keys{PolyAllocator<PartitionKey>{memRes}};
            keys.reserve(records);
            forEachIdentityRecord(*indexTable, [&](const n2io::Index& record) -> bool {
                keys.push_back(PartitionKey{record.assetId, record.fragmentId});
                return true;
            });
            std::sort(keys.begin(), keys.end());
            if (std::adjacent_find(keys.begin(), keys.end()) != keys.end()) {
                return Result{Status::Collision, 0u};
            }
        }

        if (!compatible(blobDbId)) {
            return Result{Status::IncompatibleDatabase, 0u};
        }

        Result verdict{Status::Ok, 0u};
        // The count is the unfiltered one the twin check took: a filter
        // keeping few records may sort where scans would have sufficed.
        const bool sorted = sortingPays(records, numPre);
        // Null while `fragments` is read by position, as the walk grows it.
        Fragment* const* heldSorted = nullptr;
        const auto heldAt = [&](std::size_t k) { return keyOf(heldSorted == nullptr ? *fragments[k] : *heldSorted[k]); };
        const auto isHeld = [&](PartitionKey key) -> bool {
            if (!sorted) {
                for (std::size_t k = 0u; k < numPre; ++k) {
                    if (keyOf(*fragments[k]) == key) {
                        return true;
                    }
                }
                return false;
            }
            std::size_t lo = 0u;
            std::size_t hi = numPre;
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo) / 2u;
                if (heldAt(mid) < key) {
                    lo = mid + 1u;
                } else {
                    hi = mid;
                }
            }
            return lo < numPre && heldAt(lo) == key;
        };
        // No fragment is installed yet, so survival is first asked under no
        // statement; where a verdict stood on none, the partition is loaded
        // and its survival asked again under the statement it holds, which a
        // verdict standing on none again refuses. A held partition the first
        // ask keeps collides ahead of its load, which would read the stream
        // and may refuse with a code of its own.
        // A keep that stood on no statement is no verdict (the statement may
        // leave the partition out): that partition collides after its load.
        const auto attachEach = [&]() {
            forEachIdentityRecord(*indexTable, [&](const n2io::Index& record) -> bool {
                const PartitionKey key{record.assetId, record.fragmentId};
                const impl::FragmentScope unread{impl::FragmentContext::Sets::Unread, filter};
                bool survives =
                    filter == nullptr || partitionHasSurvivor(*indexTable, unread, record.assetId, record.fragmentId, nullptr);
                if (!survives && !unread.unanswered()) {
                    return true;
                }
                if (survives && !unread.unanswered() && isHeld(key)) {
                    verdict = Result{Status::Collision, 0u};
                    return false;
                }
                Status refusal = Status::LoadFailed;
                Fragment* frag = createFragment(record.assetId, record.fragmentId, refusal);
                if (frag == nullptr) {
                    assert(refusal != Status::Ok && "a refusing factory names its refusal");
                    if (refusal == Status::Ok) {
                        refusal = Status::LoadFailed;
                    }
                    verdict = Result{refusal, 0u};
                    return false;
                }
                if (unread.unanswered()) {
                    const impl::FragmentScope loaded{*frag, filter};
                    survives = partitionHasSurvivor(*indexTable, loaded, record.assetId, record.fragmentId, nullptr);
                    if (loaded.unanswered()) {
                        Fragment::destroy(frag);
                        verdict = Result{Status::UnitNotResident, 0u};
                        return false;
                    }
                    if (survives && isHeld(key)) {
                        Fragment::destroy(frag);
                        verdict = Result{Status::Collision, 0u};
                        return false;
                    }
                }
                if (!survives) {
                    Fragment::destroy(frag);
                    return true;
                }
                frag->pImpl->held = true;
                fragments.push_back(frag);
                return true;
            });
        };
        if (!sorted || keysAscend(numPre)) {
            attachEach();
        } else {
            pma::Vector<Fragment*> heldScratch{PolyAllocator<Fragment*>{memRes}};
            sortByKey(numPre, &heldScratch);
            heldSorted = heldScratch.data();
            attachEach();
        }
        if (!verdict) {
            rollback();
            return verdict;
        }
        const Status accepted = acceptAll();
        if (accepted != Status::Ok) {
            rollback();
            return Result{accepted, 0u};
        }
        // A streaming extent holds what its source claims, so the sum is
        // checked: one that wrapped would report less than one backing.
        n2io::SizeType installed = 0u;
        for (std::size_t k = numPre; k < fragments.size(); ++k) {
            const n2io::SizeType extent = fragments[k]->pImpl->image()->size();
            if (extent > std::numeric_limits<n2io::SizeType>::max() - installed) {
                rollback();
                return Result{Status::LoadFailed, 0u};
            }
            installed += extent;
        }
        return Result{Status::Ok, installed};
    }
};

}  // namespace dna3
