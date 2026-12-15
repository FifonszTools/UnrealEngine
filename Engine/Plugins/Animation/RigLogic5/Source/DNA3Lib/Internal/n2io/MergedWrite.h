// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Filter.h"
#include "n2io/Flags.h"
#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Macros.h"
#include "n2io/Manifest.h"
#include "n2io/StreamTraits.h"
#include "n2io/TypeDefs.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {
namespace impl {

// Write a filtered merge of one-or-more source Images to `stream` as one
// valid Image blob - the ONE owner of the manifest wire grammar on the write
// side (alignment, Index layout, relative pointers, flags, hashes). Each
// source contributes only its OWN partition's entries, so a zero-copy
// aggregate backing never ships sibling partitions, and one holding no
// manifest contributes none. The manifest is laid out in one allocation,
// then each kept Unit streams verbatim from its source.
// A kept entry that is not Ready (unfetched or pending) has no payload to
// stream: refused before anything is written. NOT atomic on stream-write
// failure: a failed payload write leaves the already-committed manifest in
// the stream; callers write a temp stream and rename on success.
//
// `canonical` recomputes each kept entry's hash, stamps its declared bits
// from TSchema's query of it, strips every runtime flag and zeroes the
// reserved bytes in the emitted manifest (sources untouched: the caller
// cleans Mutable sources first, and an immutable source's unit bytes are
// emitted as they stand, non-zero padding included); otherwise entries keep
// their stored hash, reserved bytes and the runtime bits a load carries
// (kLoadedRuntimeFlagsMask).
//
// Stream layout:
//   [0, sizeof(ImageHeader))             - ImageHeader (caller-supplied)
//   [sizeof(ImageHeader), kManifestHeadSize) - IndexTable struct
//   padding to N2IO_DEFAULT_ALIGNMENT
//   [indicesStart, +N*sizeof(Index))     - kept Index entries, ptr.relOffset
//                                          pointing at each Unit's stream offset
//   padding to N2IO_DEFAULT_ALIGNMENT
//   [firstUnitStart, ...)                - kept Unit payloads back-to-back
//
// `filter`'s queries state TSchema's declarations.
template<class TSchema, class TStream, class TAllocator>
bool writeMergedImage(const ImageHeader& header,
                      ResidentImage* const* sources,
                      std::size_t numSources,
                      const ImageFilter* filter,
                      bool canonical,
                      TStream* stream,
                      const TAllocator& allocator) {
    // Selection rides the per-source SORT INVARIANT instead of gathering and
    // re-sorting: every source IndexTable is identity-sorted (load gate +
    // every mutation path) and partitions are disjoint, so ties across
    // sources are impossible and repeatedly taking the smallest admissible
    // head yields the globally sorted sequence. The walk runs three times
    // (count, entries, payloads) with identical admissibility.
    struct SourceScope {
        const IndexTable* indexTable;
        AssetId assetId;
        FragmentId fragmentId;
        IndexQuery query;
    };
    using ScopeAllocator = typename std::allocator_traits<TAllocator>::template rebind_alloc<SourceScope>;
    std::vector<SourceScope, ScopeAllocator> scopes{ScopeAllocator{allocator}};
    scopes.reserve(numSources);
    for (std::size_t s = 0; s < numSources; ++s) {
        // Const bind: non-const get() on a ReadOnlyImage is a tripwire.
        const auto* sourceImage = const_cast<const ResidentImage*>(sources[s]);
        const auto* imageImpl = static_cast<const ImageImpl*>(sourceImage);
        const IndexTable* const indexTable =
            validation::hasValidIndexLength(sourceImage) ? indexTableOf(static_cast<const Image*>(sourceImage)) : nullptr;
        scopes.push_back(SourceScope{indexTable, imageImpl->assetId(), imageImpl->fragmentId(), IndexQuery{indexTable}});
    }
    auto admissible = [&](std::size_t s, const Index& entry) {
        if (entry.assetId != scopes[s].assetId || entry.fragmentId != scopes[s].fragmentId) {
            return false;
        }
        return filter == nullptr || filter->isUnitNeeded(scopes[s].query.template of<TSchema>(entry), nullptr);
    };
    using CursorAllocator = typename std::allocator_traits<TAllocator>::template rebind_alloc<LengthType>;
    std::vector<LengthType, CursorAllocator> cursors{CursorAllocator{allocator}};
    cursors.assign(numSources, LengthType{0});
    // Advance `cursors[s]` to its next admissible entry; nullptr = drained.
    auto headOf = [&](std::size_t s) -> const Index* {
        const auto* indexTable = scopes[s].indexTable;
        if (indexTable == nullptr) {
            return nullptr;  // a source holding no manifest
        }
        const auto length = indexTable->indices.length();
        while (cursors[s] < length && !admissible(s, indexTable->indices[cursors[s]])) {
            ++cursors[s];
        }
        return cursors[s] < length ? &indexTable->indices[cursors[s]] : nullptr;
    };
    // The source whose head is smallest; kMissing when all are drained.
    const std::size_t kMissing = numSources;
    auto nextSource = [&]() {
        std::size_t best = kMissing;
        const Index* bestEntry = nullptr;
        for (std::size_t s = 0; s < numSources; ++s) {
            const Index* head = headOf(s);
            if (head != nullptr && (bestEntry == nullptr || *head < *bestEntry)) {
                best = s;
                bestEntry = head;
            }
        }
        return best;
    };

    std::size_t numKept = 0;
    for (std::size_t s = 0; s < numSources; ++s) {
        const ImageImpl* const locking = lockedBackingOf(sources[s]);
        for (const Index* head = headOf(s); head != nullptr; head = headOf(s)) {
            if ((locking != nullptr ? locking->status(cursors[s]) : head->status()) != UnitStatus::Ready) {
                return false;
            }
            ++numKept;
            ++cursors[s];
        }
    }

    constexpr std::uint64_t kHeaderSize = sizeof(ImageHeader);
    constexpr std::uint64_t kIndexTableSize = sizeof(IndexTable);
    constexpr std::uint64_t kManifestHeadSize = kHeaderSize + kIndexTableSize;
    const std::uint64_t indicesStart = aligned<std::uint64_t>(kManifestHeadSize, N2IO_DEFAULT_ALIGNMENT);
    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::uint64_t indicesEnd = indicesStart + static_cast<std::uint64_t>(numKept) * sizeof(Index);
    N2IO_IGNORE_USELESS_CAST_POP
    const std::uint64_t firstUnitStart = aligned<std::uint64_t>(indicesEnd, N2IO_DEFAULT_ALIGNMENT);

    using ByteAllocator = typename std::allocator_traits<TAllocator>::template rebind_alloc<char>;
    std::vector<char, ByteAllocator> manifest(static_cast<std::size_t>(firstUnitStart), char{}, ByteAllocator{allocator});
    std::memcpy(manifest.data(), &header, sizeof(header));

    auto* indexTable = reinterpret_cast<IndexTable*>(manifest.data() + kHeaderSize);
    const std::uint64_t indicesFieldStreamOffset = kHeaderSize + offsetof(IndexTable, indices);
    N2IO_IGNORE_NULL_DEREFERENCE_PUSH
    indexTable->indices.numElements = numKept;
    indexTable->indices.relOffset = static_cast<std::int64_t>(indicesStart) - static_cast<std::int64_t>(indicesFieldStreamOffset);
    N2IO_IGNORE_NULL_DEREFERENCE_POP

    cursors.assign(numSources, LengthType{0});
    std::uint64_t unitStreamCursor = firstUnitStart;
    for (std::size_t k = 0; k < numKept; ++k) {
        const std::size_t si = nextSource();
        assert(si != kMissing && "merged write: entry pass diverged from the count pass");
        N2IO_ASSUME_TRUE(si != kMissing);
        const ResidentImage* sourceImage = sources[si];
        const Index& src = scopes[si].indexTable->indices[cursors[si]];
        ++cursors[si];
        const char* unitBytes = sourceImage->get(src.offset(sourceImage->get(0)));
        if (unitBytes == nullptr) {
            return false;
        }
        const auto unitSize = src.size;

        auto* entry = reinterpret_cast<Index*>(manifest.data() + indicesStart + k * sizeof(Index));
        *entry = src;
        entry->flags &= kPersistentMask | kLoadedRuntimeFlagsMask;
        if (canonical) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            const auto computedHash = fnv1a64qword(unitBytes, static_cast<std::size_t>(unitSize));
            N2IO_IGNORE_USELESS_CAST_POP
            entry->flags = (entry->flags & ~(kRuntimeFlagsMask | kDeclaredFlagsMask)) |
                           (scopes[si].query.template of<TSchema>(src).flags & kDeclaredFlagsMask);
            entry->hash = computedHash;
            std::memset(entry->reserved, 0, sizeof(entry->reserved));
        }

        const std::uint64_t thisPtrStreamOffset = indicesStart + k * sizeof(Index) + offsetof(Index, ptr);
        entry->ptr.relOffset = static_cast<std::int64_t>(unitStreamCursor) - static_cast<std::int64_t>(thisPtrStreamOffset);

        unitStreamCursor += unitSize;
    }

    // manifestHash is computed with its own field zeroed.
    {
        auto* headerInManifest = reinterpret_cast<ImageHeader*>(manifest.data());
        headerInManifest->manifestHash = 0;
        headerInManifest->manifestHash = fnv1a64qword(manifest.data(), static_cast<std::size_t>(indicesEnd));
    }

    if (!StreamTraits<TStream>::write(*stream, manifest.data(), manifest.size())) {
        return false;
    }

    cursors.assign(numSources, LengthType{0});
    for (std::size_t k = 0; k < numKept; ++k) {
        const std::size_t si = nextSource();
        assert(si != kMissing && "merged write: payload pass diverged from the count pass");
        N2IO_ASSUME_TRUE(si != kMissing);
        const auto* sourceImage = sources[si];
        const Index& src = scopes[si].indexTable->indices[cursors[si]];
        ++cursors[si];
        const auto unitSize = src.size;
        assert(src.status() == UnitStatus::Ready &&
               "writeMergedImage: kept Unit no longer Ready at emit time - concurrent evict() during save? "
               "save() and evict() must not run concurrently on the same source");
        const char* unitBytes = sourceImage->get(src.offset(sourceImage->get(0)));
        if (unitBytes == nullptr) {
            return false;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (!StreamTraits<TStream>::write(*stream, unitBytes, static_cast<std::size_t>(unitSize))) {
            return false;
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    return true;
}

}  // namespace impl
}  // namespace n2io
