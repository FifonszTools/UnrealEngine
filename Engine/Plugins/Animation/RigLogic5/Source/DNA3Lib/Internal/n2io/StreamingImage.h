// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/ByteStore.h"
#include "n2io/Filter.h"
#include "n2io/Flags.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Macros.h"
#include "n2io/Schema.h"
#include "n2io/Streaming.h"
#include "n2io/TypeDefs.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace impl {

// TAllocator for a container that takes every T in a node, a block of its
// own: its max_size() is the count of T such a container may hold, where
// TAllocator's is the elements of its longest block. The std::list of MSVC
// refuses an insert at max_size() by an exception. Allocate, deallocate and
// equality alone go to TAllocator: construct is the allocator_traits
// default, so a T that needs its allocator takes it explicitly.
template<class T, class TAllocator>
class NodeAllocator {
public:
    using value_type = T;

    explicit NodeAllocator(const TAllocator& alloc) :
        base(alloc) {
    }

    template<class U>
    NodeAllocator(const NodeAllocator<U, TAllocator>& other) :
        base(other.base) {
    }

    T* allocate(std::size_t n) {
        return std::allocator_traits<TBase>::allocate(base, n);
    }

    void deallocate(T* p, std::size_t n) {
        std::allocator_traits<TBase>::deallocate(base, p, n);
    }

    std::size_t max_size() const {
        return std::numeric_limits<std::size_t>::max() / sizeof(T);
    }

    bool operator==(const NodeAllocator& other) const {
        return base == other.base;
    }

    bool operator!=(const NodeAllocator& other) const {
        return !(base == other.base);
    }

private:
    template<class, class>
    friend class NodeAllocator;

    using TBase = typename std::allocator_traits<TAllocator>::template rebind_alloc<T>;

    TBase base;
};

}  // namespace impl

// Header + IndexTable always resident, in a block of their own (seeded from
// a caller-provided manifest via `init`); each Unit's payload in a block of
// its own, fetched lazily through the RangedByteSource's async `fetch`
// unless `init` took it from the caller's bytes.
// n2io never reads payload bytes from `source` synchronously (init queries
// its `size()` once): a unit that is not resident answers nullptr and
// callers must `fetch` and wait via their own primitive. Mutation
// unsupported.
//
// The image's offsets are its own: the manifest at 0, then the units in
// entry order (`unitOffsets`). A Ready entry's `ptr` names its unit's
// offset there and `get` resolves an offset to the block that holds it, so
// no two blocks need be adjacent.
//
// Threading: n2io carries NO threading primitives - synchronization happens
// exclusively through the caller-supplied `Mutex` trampoline. Two regimes
// write the image, both serialized via `ScopedLock{&callbackMutex}`:
//   1. Owner surface (init/fetch/evict/release/destruction): one owning
//      thread at a time per instance - the trampoline serializes them
//      against completions, not against each other. The image passes to
//      another owning thread only across a hand-over that orders the two
//      (a task's launch and its completion), no other thread calling the
//      owner surface meanwhile.
//   2. Completion path (`onSlotComplete`): any thread the source dispatches
//      on. The user callback fires OUTSIDE the lock so a source that
//      completes INLINE on the owner thread may re-enter the owner surface
//      (fetch again) without deadlocking a non-reentrant primitive.
// The lock covers the index entries' residency (ptr, status), the requests
// and the members guarded by the trampoline - never a unit's block, nor an
// entry's key and flags word, which init alone writes and a reader may read
// with no lock. `Mutex{}` costs two null-checks per ScopedLock.
//
// Readers: no const member writes the image, so reads overlap reads on any
// number of threads, under `Mutex{}` too, while nothing fetches, evicts,
// inits or destroys the image and no completion lands. Under a real Mutex
// other threads may read Ready units - through
// `get`, `status`, `flags`, `size`, handles each thread acquires for
// itself, and a walk, a gate, the padding scan or a save, which read the
// units their scope admits - while the owning thread fetches and evicts
// OTHER units and completions land. A unit is evicted, and init is called,
// only while no other thread reads it: an entry answered Ready is written
// again by its unit's eviction or by init alone, so its `ptr` is read as
// it stands. A Full hash gate reads every unit's entry, whatever its
// scope: no unit is evicted beside it.
//
// The allocator is called by the owning thread alone: fetch and init take a
// unit's block, fetch, evict, init and destruction return one, and a completion
// writes an entry under the lock and neither allocates nor releases.
// Across a hand-over a block may return on another thread than the one
// that took it: the allocator must allow that.
//
// Pointer stability: no byte of the image moves. A `get()` pointer into
// the manifest stays valid until init or destruction, one into a unit
// until that unit's eviction.
template<class TImageSchema, class TAllocator>
class StreamingImage : public ImageImpl {
public:
    StreamingImage(DatabaseId databaseId_,
                   AssetId assetId_,
                   FragmentId fragmentId_,
                   RangedByteSource* source_,
                   Mutex callbackMutex_,
                   const TAllocator& alloc) :
        ImageImpl(n2io::traits::Reloadable),
        source{source_},
        manifest{alloc},
        streamOffsets{TOffsetAlloc{alloc}},
        unitOffsets{TOffsetAlloc{alloc}},
        slots{TSlotAlloc{alloc}},
        unitGenerations{alloc},
        evictedInFlight{TWordAlloc{alloc}},
        requests{TRequestAlloc{alloc}},
        settledRequests{TRequestAlloc{alloc}},
        databaseIdValue{databaseId_},
        assetIdValue{assetId_},
        fragmentIdValue{fragmentId_},
        callbackMutex{callbackMutex_} {
    }

    // A read in flight holds the address of a slot, which holds the address
    // of this object's mutex: the image is neither copied nor moved. Always
    // held via factory-bound ScopedPtr.
    StreamingImage(const StreamingImage&) = delete;
    StreamingImage& operator=(const StreamingImage&) = delete;
    StreamingImage(StreamingImage&&) = delete;
    StreamingImage& operator=(StreamingImage&&) = delete;

    ~StreamingImage() override {
        // Caller contract: no read in flight at destruction - its answer
        // points at Slot* userData that would land in freed memory, and the
        // source may still be writing the unit's block. CancelToken alone
        // is NOT sufficient (a read already shipped must still answer, with
        // Cancelled). Locked read: in the violating scenario the completion
        // thread is concurrently mutating `requests`. Members are destroyed
        // AFTER this body, so `callbackMutex` is still alive.
        {
            ScopedLock guard{&callbackMutex};
            assert(requests.empty() && "StreamingImage destroyed with a read in flight; the caller waits until "
                                       "no Unit reports Pending before destroying the owning Fragment");
        }
        // A destructor has no refusal path: a violating caller's late
        // completion locks through Slot::parentMutex - a pointer at this
        // object's own callbackMutex - so the failure mode is use-after-free
        // on the lock itself. There is no runtime backstop.
        returnBlocks();
    }

    std::uint64_t generation() const override {
        ScopedLock guard{&callbackMutex};
        return generationCounter;
    }

    const std::uint64_t* generationCell() const override {
        return nullptr;
    }

    // No lock: the offsets and the cells' column are init's alone to write.
    const UnitGeneration* unitGenerationCell(AbsOffType offset) const override {
        if (unitOffsets.empty() || offset < unitOffsets.front() || offset >= unitOffsets.back()) {
            return nullptr;
        }
        return unitGenerations.at(unitAt(offset));
    }

    void nextUnitGenerations(AbsOffType /*from*/, AbsOffType /*to*/) override {
    }

    void nextGeneration() override {
    }

    void enterScope() override {
    }

    void leaveScope() override {
    }

    const UnitGeneration* unitGenerationCellAt(LengthType slot) const override {
        assert((slot < unitGenerations.length() || manifest.max_size() < sizeof(UnitGeneration)) &&
               "an IndexTable slot without a generation cell");
        return unitGenerations.at(slot);
    }

    void dirty(AbsOffType /*someOffset*/) override {
    }

    SizeType size() const override {
        ScopedLock guard{&callbackMutex};
        return unitOffsets.empty() ? SizeType{0} : unitOffsets.back();
    }

    // An offset of the manifest or of a Ready unit; nullptr for any other.
    char* get(AbsOffType offset) override {
        return const_cast<char*>(static_cast<const StreamingImage*>(this)->get(offset));
    }

    const char* get(AbsOffType offset) const override {
        ScopedLock guard{&callbackMutex};
        if (offset < manifest.size()) {
            return manifest.data() + offset;
        }
        if (unitOffsets.empty() || offset >= unitOffsets.back()) {
            return nullptr;
        }
        const std::size_t unit = unitAt(offset);
        if (indexTableOf(manifest.data())->indices.data()[unit].ptr.isNull()) {
            return nullptr;
        }
        return slots[unit].bytes + (offset - unitOffsets[unit]);
    }

    CapturedUnit captureUnit(LengthType slot) const override {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto at = static_cast<std::size_t>(slot);
        N2IO_IGNORE_USELESS_CAST_POP
        ScopedLock guard{&callbackMutex};
        assert(at < slots.size() && "a slot the IndexTable does not hold");
        const Index& idx = entryAt(slot);
        return CapturedUnit{statusOf(at, idx), idx.ptr.isNull() ? nullptr : slots[at].bytes, unitOffsets[at]};
    }

    void resize(SizeType /*newSize*/) override {
        assert(false && "StreamingImage::resize is not supported");
    }

    bool reserve(SizeType /*capacity*/) override {
        return false;
    }

    // The edit operations refuse, as on a read-only backing: a
    // streaming image is a resident view of a stream, not an editable one.
    OperationResult resize(AbsOffType offset,
                           const LengthType* /*lengths*/,
                           LengthType /*numLengths*/,
                           Propagation /*propagation*/ = Propagation::On) override {
        return OperationResult{false, offset};
    }

    OperationResult insert(AbsOffType offset,
                           LengthType /*index*/,
                           LengthType /*numElements*/,
                           Propagation /*propagation*/ = Propagation::On) override {
        return OperationResult{false, offset};
    }

    OperationResult remove(AbsOffType offset,
                           LengthType /*index*/,
                           LengthType /*numElements*/,
                           Propagation /*propagation*/ = Propagation::On) override {
        return OperationResult{false, offset};
    }

    OperationResult move(AbsOffType /*srcOffset*/,
                         LengthType /*srcIndex*/,
                         AbsOffType dstOffset,
                         LengthType /*dstIndex*/,
                         LengthType /*numElements*/,
                         Propagation /*propagation*/ = Propagation::On) override {
        return OperationResult{false, dstOffset};
    }

    OperationResult copy(AbsOffType /*srcOffset*/,
                         LengthType /*srcIndex*/,
                         AbsOffType dstOffset,
                         LengthType /*dstIndex*/,
                         LengthType /*numElements*/,
                         Propagation /*propagation*/ = Propagation::On) override {
        return OperationResult{false, dstOffset};
    }

    OperationResult deallocate(AbsOffType pointerOffset) override {
        return OperationResult{false, pointerOffset};
    }

    OperationResult allocate(AbsOffType pointerOffset, SizeType /*bytes*/) override {
        return OperationResult{false, pointerOffset};
    }

    UnitInsertStatus onUnitsMissing(const UnitKey* /*units*/, LengthType /*numUnits*/) override {
        return UnitInsertStatus::NotMutable;
    }

    DatabaseId databaseId() const override {
        return databaseIdValue;
    }

    AssetId assetId() const override {
        return assetIdValue;
    }

    FragmentId fragmentId() const override {
        return fragmentIdValue;
    }

    // The identity caches double as init()'s partition filter, the
    // database it takes, the by-coordinate lookup key and the key fetch
    // and evict bisect by, so they must match the manifest's header and
    // tags;
    // remap - the only writer - never admits a streaming backing (Mutable
    // gate).
    void setDatabaseId(DatabaseId value) override {
        databaseIdValue = value;
    }

    void setAssetId(AssetId value) override {
        assetIdValue = value;
    }

    void setFragmentId(FragmentId value) override {
        fragmentIdValue = value;
    }

    // Seeds the image from the caller's manifest bytes, which it reads for
    // the call and neither keeps nor writes: the sibling images of their
    // stream are seeded from the same bytes, unchanged for as long as a
    // call reads them. They are gated where they lie - a buffer that is not
    // aligned for ImageHeader fails the header gate - and the store takes
    // the manifest of this image alone:
    // [header | IndexTable | pad | kept entries], the header the stream's,
    // its manifest hash with it. Kept are the entries of (assetIdValue,
    // fragmentIdValue) that `userFilter` (may be null) passes, so the
    // image's offsets, `size()` among them, count this partition's entries
    // and never the stream's. n2io NEVER reads `source` to harvest the
    // manifest. A manifest whose header names another database than the
    // image was constructed for is refused: its ids would not be the
    // image's. A partition whose entries the allocator cannot hold in one
    // block, or holds in a block it did not align, is refused. Every call
    // gates and scans the whole table: the images of one stream pay its
    // length each.
    //
    // The bytes are the stream's first `sharedSize`, the manifest and what
    // the caller holds behind it: a kept unit of a type the schema declares
    // Required that lies whole inside them is Ready when init returns,
    // copied from them into a block of its own, and no read is issued for
    // it. One the bytes cut, one past the allocator's ceiling and one whose
    // block the allocator did not align stay Unfetched, as every unit of
    // another type does: none of them refuses the init.
    bool init(const char* sharedManifest, std::size_t sharedSize, const ImageFilter* userFilter) {
        // Caller contract: no read in flight at re-init - it returns every
        // unit's block and rewrites the slots, so a read still in flight
        // would write a freed block and its Slot* userData would dangle
        // (CancelToken alone is NOT sufficient). Locked so the
        // read does not race the completion thread's splice. UNLIKE the
        // failure paths below, this backstop does NOT clear state: clearing
        // is what causes the UAF the assert defends against.
        {
            ScopedLock guard{&callbackMutex};
            assert(requests.empty() && "StreamingImage::init called with a read in flight; the caller waits until "
                                       "no Unit reports Pending before re-init");
            if (!requests.empty()) {
                return false;
            }
        }

        // The lock spans the whole body so a concurrent reader cannot observe
        // a half-populated image. Inside it use `manifest.data()`, not
        // `get(0)` - get() re-takes the (possibly non-recursive) mutex.
        ScopedLock guard{&callbackMutex};

        // Failure invariant: every refusal below leaves the image uniformly
        // empty and advances the generation and every unit's cell - a
        // failing re-init must not leave the previous manifest stale nor
        // its handles valid.
        unitGenerations.advanceWholeAt(0u, unitGenerations.length(), 0u);
        returnBlocks();
        manifest.resize(0u);
        slots.clear();
        evictedInFlight.clear();
        streamOffsets.clear();
        unitOffsets.clear();
        residentBytes = 0u;
        auto refuse = [this]() {
            // A refused image holds no block for a manifest.
            manifest.relocate(0u);
            streamOffsets.clear();
            unitOffsets.clear();
            ++generationCounter;
            return false;
        };
        if (sharedManifest == nullptr || sharedSize < sizeof(ImageHeader)) {
            return refuse();
        }
        // The mandatory manifest-only memory-safety tier, enforced here as
        // in ReadWriteImage::load() so a caller reaching init() without
        // pre-validating cannot drive fetch()/get() off unchecked fields.
        // Nothing is sized by a count the gates have not judged.
        if (!validation::isValidHeader<TImageSchema>(sharedManifest, sharedSize)) {
            return refuse();
        }
        if (viewAs<ImageHeader>(sharedManifest)->databaseId != databaseIdValue) {
            return refuse();
        }
        const std::uint64_t backingSize = source != nullptr ? source->size() : std::uint64_t{sharedSize};
        if (!validation::isValidIndexTable(sharedManifest, sharedSize, backingSize)) {
            return refuse();
        }

        // An entry is a whole number of alignments, so the kept entries end
        // where the first unit starts and every unit keeps, in the image's
        // offsets, the alignment its own offsets carry (unit sizes are
        // multiples of it) - at or ahead of its place in the stream: the
        // stream's first unit lies at or behind the kept entries' end, and
        // the IndexTable gate found every unit behind the one before it and
        // inside the source's size. So no extent passes the offsets' range,
        // whatever size a source claims.
        static_assert(sizeof(TImageSchema) == sizeof(ImageHeader) + sizeof(IndexTable) &&
                          sizeof(Index) % N2IO_DEFAULT_ALIGNMENT == 0u,
                      "the stream's first unit lies at or behind the kept entries' end only where the manifest's "
                      "prefix is the two structs the gates bound and an entry is a whole number of alignments");
        // The store is sized by the partition's entries ahead of the pass
        // that asks `userFilter`, once per entry.
        const auto ofPartition = [this](const Index& entry) {
            return entry.assetId == assetIdValue && entry.fragmentId == fragmentIdValue;
        };
        const auto& sharedIndices = indexTableOf(sharedManifest)->indices;
        const auto ownLength = static_cast<std::size_t>(std::count_if(sharedIndices.begin(), sharedIndices.end(), ofPartition));
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto entriesStart = static_cast<std::size_t>(impl::kManifestPrefixSize);
        N2IO_IGNORE_USELESS_CAST_POP
        if (entriesStart + ownLength * sizeof(Index) > manifest.max_size()) {
            return refuse();
        }
        manifest.reserve(entriesStart + ownLength * sizeof(Index));
        // Typed views cast the store's first byte as the header gate cast
        // the caller's.
        const auto storeIsAligned = [this]() {
            return reinterpret_cast<std::uintptr_t>(manifest.data()) % alignof(ImageHeader) == 0u;
        };
        if (!storeIsAligned()) {
            return refuse();
        }
        // The stream's prefix rides along as a load carries it: where the
        // stream's entries lie behind it, its pad is under the stream's
        // manifest hash.
        manifest.resize(entriesStart);
        const bool padIsTheStreams =
            offsetOf(sharedManifest, sharedIndices) + static_cast<AbsOffType>(sharedIndices.offset()) >= entriesStart;
        std::memset(manifest.data(), 0, entriesStart);
        std::memcpy(manifest.data(), sharedManifest, padIsTheStreams ? entriesStart : sizeof(ImageHeader));
        streamOffsets.reserve(ownLength);

        // Filtered-out entries leave no Index behind, so lookups return
        // nullptr instead of stale entries whose bytes nobody fetched. A
        // kept entry's `ptr` is null, the Unfetched sentinel, and its unit's
        // place in the stream goes to `streamOffsets`.
        impl::IndexQuery query{indexTableOf(sharedManifest)};
        impl::keepEntries(
            sharedManifest,
            [&ofPartition, userFilter, &query](const Index& entry) {
                if (!ofPartition(entry)) {
                    return false;
                }
                return userFilter == nullptr || userFilter->isUnitNeeded(query.of<TImageSchema>(entry), nullptr);
            },
            [this](Index& entry, AbsOffType unitStreamOffset) {
                entry.ptr.set(static_cast<const char*>(nullptr));
                const std::size_t at = manifest.size();
                manifest.resize(at + sizeof(Index));
                std::memcpy(manifest.data() + at, &entry, sizeof(Index));
                streamOffsets.push_back(unitStreamOffset);
            });
        const std::size_t numKept = streamOffsets.size();
        // The store and the stream offsets hold the kept entries and no
        // more: those `userFilter` dropped give their capacity back.
        if (manifest.capacity() != manifest.size()) {
            manifest.relocate(manifest.size());
            if (!storeIsAligned()) {
                return refuse();
            }
        }
        streamOffsets.shrink_to_fit();
        auto& indices = indexTableOf(manifest.data())->indices;
        N2IO_IGNORE_USELESS_CAST_PUSH
        indices.relOffset = static_cast<RelOffType>(entriesStart - offsetOf(manifest.data(), indices));
        indices.numElements = static_cast<LengthType>(numKept);
        N2IO_IGNORE_USELESS_CAST_POP

        // Per kept entry: its unit follows, in the image's offsets, the
        // unit of the entry before it.
        const Index* const entries = indices.data();
        unitOffsets.reserve(numKept + 1u);
        N2IO_IGNORE_USELESS_CAST_PUSH
        AbsOffType unitOffset = static_cast<AbsOffType>(manifest.size());
        N2IO_IGNORE_USELESS_CAST_POP
        for (std::size_t i = 0u; i < numKept; ++i) {
            assert(unitOffset <= streamOffsets[i] && "a unit behind its place in the stream");
            unitOffsets.push_back(unitOffset);
            unitOffset += entries[i].size;
        }
        unitOffsets.push_back(unitOffset);
        unitGenerations.ensure(numKept);
        slots.assign(numKept, Slot{nullptr, nullptr, &callbackMutex, kNoTarget});
        evictedInFlight.assign(bitColumnLength(numKept), std::uint64_t{0});

        for (std::size_t i = 0u; i < numKept; ++i) {
            const AbsOffType unitStreamOffset = streamOffsets[i];
            const SizeType unitSize = entries[i].size;
            if (unitStreamOffset > sharedSize || unitSize > sharedSize - unitStreamOffset) {
                break;
            }
            if (!isRequiredUnit<TImageSchema>(entries[i].type) || !fitsOneBlock(unitSize)) {
                continue;
            }
            if (char* const block = takeBlock(i)) {
                std::memcpy(block, sharedManifest + unitStreamOffset, blockSizeAt(i));
                publish(i);
            }
        }

        ++generationCounter;  // handles from a previous init's state must self-invalidate
        return true;
    }

    // One readAsync per Unfetched slot passing `filter` (may be null), each
    // into a block of the unit's size taken here. A read answering Done
    // short of the bytes asked counts as Failed. Null `cb` is
    // fire-and-forget: the caller observes via status(). A unit the
    // allocator cannot hold in one block - its ceiling bounds each block,
    // not their sum, and a size past what the host addresses is past it -
    // refuses the fetch with nothing read: never requested truncated and
    // published whole. A refused fetch reads nothing and leaves each unit's
    // status and each eviction's mark as it was.
    FetchStatus fetch(const ImageFilter* filter, ReadCallback cb, void* userData, CancelToken token) override {
        Request* request = nullptr;
        std::size_t target = kNoTarget;
        // Snapshot `source` under the lock for symmetry with release(): the
        // owner-thread contract already rules out a concurrent release(); the
        // lock keeps a future completion-path reader from silently losing
        // protection.
        RangedByteSource* src;
        {
            // Completions of a previous fetch may be writing entries.
            ScopedLock guard{&callbackMutex};
            src = source;
            if (manifest.empty()) {
                return FetchStatus::Refused;
            }
            const IndexTable* const table = indexTableOf(manifest.data());
            const Index* const entries = table->indices.data();
            const impl::SlotSpan asked = impl::slotsOfKeyRange<TImageSchema>(*table, assetIdValue, fragmentIdValue, filter);
            std::size_t last = kNoTarget;
            bool refused = false;
            bool pending = false;
            // An admitted unit in flight that an eviction named: its mark
            // is lifted once the fetch is not refused.
            bool marked = false;
            impl::IndexQuery query{table};
            for (std::size_t i = 0u; i < slots.size(); ++i) {
                const Index& idx = entries[i];
                const UnitStatus unitStatus = statusOf(i, idx);
                if (unitStatus == UnitStatus::Ready) {
                    continue;
                }
                const bool admitted = filter == nullptr || (asked.from <= i && i < asked.to &&
                                                            filter->isUnitNeeded(query.of<TImageSchema>(idx), nullptr));
                if (unitStatus == UnitStatus::Pending) {
                    pending = pending || admitted;
                    marked = marked || (admitted && bitAt(evictedInFlight, i));
                    continue;
                }
                if (!admitted) {
                    returnBlock(i);
                    continue;
                }
                if (refused || !fitsOneBlock(idx.size)) {
                    // Refused: the scan goes on for the blocks the units
                    // behind this one return.
                    refused = true;
                    continue;
                }
                if (request == nullptr) {
                    request = takeRequest(cb, userData);
                }
                // Pending from its selection, inside the lock hold that
                // selects: a fetch re-entered while this one issues its
                // reads selects no unit of it.
                Slot& slot = slots[i];
                slot.pendingRequest = request;
                slot.nextTarget = kNoTarget;
                if (last == kNoTarget) {
                    target = i;
                } else {
                    slots[last].nextTarget = i;
                }
                last = i;
                ++request->numPending;
            }
            if (refused || (src == nullptr && request != nullptr)) {
                // No read is issued: the units selected return to Unfetched.
                for (std::size_t i = target; i != kNoTarget; i = slots[i].nextTarget) {
                    slots[i].pendingRequest = nullptr;
                }
                if (request != nullptr) {
                    settledRequests.splice(settledRequests.end(), requests, request->selfIter);
                }
                return FetchStatus::Refused;
            }
            if (marked) {
                for (std::size_t i = static_cast<std::size_t>(asked.from); i < asked.to; ++i) {
                    const Index& idx = entries[i];
                    if (bitAt(evictedInFlight, i) &&
                        (filter == nullptr || filter->isUnitNeeded(query.of<TImageSchema>(idx), nullptr))) {
                        clearBitAt(evictedInFlight, i);
                    }
                }
            }
            if (request == nullptr) {
                return pending ? FetchStatus::Pending : FetchStatus::Ready;
            }
        }

        // No lock is held: a sync source completes inline and re-enters
        // through onSlotComplete, which takes the (non-recursive) mutex,
        // and what the loop reads is the owning thread's alone or fixed by
        // init. The next unit is read ahead of the issue: a completion's
        // callback may fetch the unit issued here again. Nothing reads the
        // image behind the issue of the last read: with it no unit of this
        // fetch need read Pending any longer, and a callback fired inside
        // it may destroy or init the image.
        for (std::size_t i = target; i != kNoTarget;) {
            Slot& slot = slots[i];
            const std::size_t next = slot.nextTarget;
            if (char* const block = takeBlock(i)) {
                src->readAsync(static_cast<std::uint64_t>(streamOffsets[i]),
                               block,
                               blockSizeAt(i),
                               &StreamingImage::onSlotComplete,
                               &slot,
                               token);
            } else {
                // Its unit fails as a read would.
                onSlotComplete(&slot, {ReadResult::Status::Failed, 0});
            }
            i = next;
        }
        return FetchStatus::Issued;
    }

    UnitStatus status(UnitType type, VersionType version, UnitId id) const override {
        // The polling API while reads are in flight: completions settle
        // them on the completion thread.
        ScopedLock guard{&callbackMutex};
        const Index* idx = entryOf(type, version, id);
        return idx == nullptr ? UnitStatus::Discarded : statusOf(unitOf(idx), *idx);
    }

    FlagsType flags(UnitType type, VersionType version, UnitId id) const override {
        ScopedLock guard{&callbackMutex};
        const Index* idx = entryOf(type, version, id);
        return idx == nullptr ? FlagsType{0u} : flagsOf(unitOf(idx), *idx);
    }

    UnitStatus status(LengthType slot) const override {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto at = static_cast<std::size_t>(slot);
        N2IO_IGNORE_USELESS_CAST_POP
        ScopedLock guard{&callbackMutex};
        assert(at < slots.size() && "a slot the IndexTable does not hold");
        return statusOf(at, entryAt(slot));
    }

    FlagsType flags(LengthType slot) const override {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto at = static_cast<std::size_t>(slot);
        N2IO_IGNORE_USELESS_CAST_POP
        ScopedLock guard{&callbackMutex};
        assert(at < slots.size() && "a slot the IndexTable does not hold");
        return flagsOf(at, entryAt(slot));
    }

    // No lock: the stream offsets are init's alone to write.
    AbsOffType streamOffset(LengthType slot) const override {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto at = static_cast<std::size_t>(slot);
        N2IO_IGNORE_USELESS_CAST_POP
        assert(at < streamOffsets.size() && "a slot the IndexTable does not hold");
        return streamOffsets[at];
    }

    FlagsType traits() const override {
        return n2io::traits::Reloadable;
    }

    // Drop the source; resident bytes stay accessible. Does NOT wait for in-flight reads (late callbacks still find
    // their slots and blocks alive) and does not improve destruction safety.
    void release() override {
        // No completion-thread code reads `source` today; the lock keeps a
        // future completion path from silently losing protection.
        ScopedLock guard{&callbackMutex};
        source = nullptr;
    }

    bool enumerate(Enumerator* sink) override {
        if (sink == nullptr) {
            return false;
        }
        impl::enumerate<TImageSchema>(this, *sink);
        return true;
    }

    // Drop every resident Unit passing `filter` (null == every Ready): its
    // block returns to the allocator here. A Pending entry passing it keeps
    // its block: the source is writing it.
    std::size_t evict(const ImageFilter* filter) override {
        ScopedLock guard{&callbackMutex};
        if (manifest.empty()) {
            return 0;
        }
        IndexTable* const table = indexTableOf(manifest.data());
        Index* const entries = table->indices.data();
        const impl::SlotSpan asked = impl::slotsOfKeyRange<TImageSchema>(*table, assetIdValue, fragmentIdValue, filter);
        impl::IndexQuery query{table};
        std::size_t evicted = 0;
        for (std::size_t i = 0u; i < slots.size(); ++i) {
            Index& idx = entries[i];
            const UnitStatus unitStatus = statusOf(i, idx);
            if (unitStatus != UnitStatus::Unfetched) {
                if (filter != nullptr &&
                    (i < asked.from || asked.to <= i || !filter->isUnitNeeded(query.of<TImageSchema>(idx), nullptr))) {
                    continue;
                }
                if (unitStatus == UnitStatus::Pending) {
                    setBitAt(evictedInFlight, i);
                    continue;
                }
                // Back to Unfetched, not Discarded: an evicted unit is a
                // fetch's to read again.
                idx.ptr.set(static_cast<const char*>(nullptr));
                residentBytes -= idx.size;
                if (UnitGeneration* const unitGeneration = unitGenerations.at(i)) {
                    impl::advanceWhole(*unitGeneration, 0u);
                } else {
                    ++generationCounter;
                }
                ++evicted;
            }
            returnBlock(i);
        }
        return evicted;
    }

    std::uint64_t residentSize() const override {
        ScopedLock guard{&callbackMutex};
        return residentBytes;
    }

private:
    struct Request;
    struct Slot;

    // The entry of a coordinate of this image's partition, under the lock;
    // null when the manifest holds none or the image holds no manifest.
    const Index* entryOf(UnitType type, VersionType version, UnitId id) const {
        if (manifest.size() < sizeOf<ImageHeader>() + sizeOf<IndexTable>()) {
            return nullptr;
        }
        return indexTableOf(manifest.data())->get(UnitKey{type, version, id}, assetIdValue, fragmentIdValue);
    }

    std::size_t unitOf(const Index* entry) const {
        return static_cast<std::size_t>(entry - indexTableOf(manifest.data())->indices.data());
    }

    const Index& entryAt(LengthType slot) const {
        return indexTableOf(manifest.data())->indices.data()[slot];
    }

    // Under the lock, of `entry`, the entry at `slot`.
    UnitStatus statusOf(std::size_t slot, const Index& entry) const {
        if (!entry.ptr.isNull()) {
            return UnitStatus::Ready;
        }
        return slots[slot].pendingRequest != nullptr ? UnitStatus::Pending : UnitStatus::Unfetched;
    }

    // Under the lock, of `entry`, the entry at `slot`: its word and the
    // Pending bit its read in flight states.
    FlagsType flagsOf(std::size_t slot, const Index& entry) const {
        return entry.flags | (slots[slot].pendingRequest != nullptr ? n2io::flags::Pending : n2io::flags::None);
    }

    using TOffsetAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<AbsOffType>;
    using TSlotAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<Slot>;
    using TRequestAlloc = impl::NodeAllocator<Request, TAllocator>;
    using TWordAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<std::uint64_t>;

    static const std::size_t kNoTarget = ~std::size_t{0};

    // One per Index entry, at the entry's position, made by init.
    struct Slot {
        // The unit's block: of a Ready unit its bytes, of a Pending one the
        // destination of its read, of an Unfetched one the block a read
        // that did not land left. Written by the owning thread alone, a
        // fetch writing it with no lock held; any other thread reads it
        // under the lock and behind a Ready entry alone.
        char* bytes;
        // The fetch reading the unit, from its selection to its read's
        // completion; null otherwise. The unit is Pending while it is set:
        // no entry stores the bit, so init alone writes an entry's flags
        // word and an ask reads it with no lock.
        Request* pendingRequest;
        Mutex* parentMutex;
        // The next unit the fetch that selected this one selected, or
        // kNoTarget: a fetch issues its reads along this chain.
        std::size_t nextTarget;
    };

    // One per fetch() that selects a unit to read; fires the user callback
    // once when the last of its reads settles.
    struct Request {
        Request() :
            self{nullptr},
            userCb{nullptr},
            userData{nullptr},
            numPending{0u},
            totalBytesRead{0u},
            aggregate{ReadResult::Status::Done} {
        }

        StreamingImage* self;
        ReadCallback userCb;
        void* userData;
        std::size_t numPending;
        std::uint64_t totalBytesRead;
        ReadResult::Status aggregate;
        typename std::list<Request, TRequestAlloc>::iterator selfIter;
    };

    // A settled request's callback and its answer, copied under the lock
    // and fired outside it.
    struct Verdict {
        ReadCallback cb;
        void* userData;
        ReadResult result;

        void fire() const {
            if (cb != nullptr) {
                cb(userData, result);
            }
        }
    };

    // A fetch's Request, in `requests`: the node a settled fetch left, or a
    // fresh one when none is at hand. It counts nothing yet: the scan that
    // takes it counts every read the fetch selects inside its own lock hold,
    // so no completion settles the request while one of its reads is
    // unissued.
    Request* takeRequest(ReadCallback cb, void* userData) {
        if (settledRequests.empty()) {
            requests.emplace_back();
        } else {
            requests.splice(requests.end(), settledRequests, settledRequests.begin());
        }
        Request& request = requests.back();
        request.self = this;
        request.userCb = cb;
        request.userData = userData;
        request.numPending = 0u;
        request.totalBytesRead = 0u;
        request.aggregate = ReadResult::Status::Done;
        request.selfIter = std::prev(requests.end());
        return &request;
    }

    // Under the lock: `request`, each of its reads settled, leaves
    // `requests` for `settledRequests`.
    Verdict settle(Request* request) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const Verdict verdict{request->userCb,
                              request->userData,
                              ReadResult{request->aggregate, static_cast<std::size_t>(request->totalBytesRead)}};
        N2IO_IGNORE_USELESS_CAST_POP
        settledRequests.splice(settledRequests.end(), requests, request->selfIter);
        return verdict;
    }

    // One read of `request` settled with `unitStatus`: the first that did
    // not land is the request's answer. True when it was the last.
    static bool settleUnit(Request* request, ReadResult::Status unitStatus) {
        if (unitStatus != ReadResult::Status::Done && request->aggregate == ReadResult::Status::Done) {
            request->aggregate = unitStatus;
        }
        return --request->numPending == 0u;
    }

    // Of a column that reaches `unit`.
    static bool bitAt(const std::vector<std::uint64_t, TWordAlloc>& bits, std::size_t unit) {
        return ((bits[unit / 64u] >> (unit % 64u)) & 1u) != 0u;
    }

    // The words of a column of `units` bits.
    static std::size_t bitColumnLength(std::size_t units) {
        return (units + 63u) / 64u;
    }

    // Of a column that reaches `unit`.
    static void setBitAt(std::vector<std::uint64_t, TWordAlloc>& bits, std::size_t unit) {
        bits[unit / 64u] |= std::uint64_t{1} << (unit % 64u);
    }

    // Of a column that reaches `unit`: true when the bit was set.
    static bool clearBitAt(std::vector<std::uint64_t, TWordAlloc>& bits, std::size_t unit) {
        std::uint64_t& word = bits[unit / 64u];
        const std::uint64_t bit = std::uint64_t{1} << (unit % 64u);
        const bool held = (word & bit) != 0u;
        word &= ~bit;
        return held;
    }

    // The entry whose unit holds `offset`, an offset of a unit.
    std::size_t unitAt(AbsOffType offset) const {
        return static_cast<std::size_t>(std::upper_bound(unitOffsets.begin(), unitOffsets.end(), offset) - unitOffsets.begin()) -
               1u;
    }

    // Whether the allocator holds a unit of `unitSize` bytes in one block;
    // neither a fetch nor an init takes a block for a unit that does not.
    bool fitsOneBlock(SizeType unitSize) const {
        return unitSize <= static_cast<std::uint64_t>(manifest.max_size());
    }

    // A unit's size as its block's: a unit that holds one fits one block, so
    // its size fits std::size_t.
    std::size_t blockSizeAt(std::size_t unit) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return static_cast<std::size_t>(indexTableOf(manifest.data())->indices.data()[unit].size);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // The block of a unit that fits one block, taken where the
    // unit holds none. Typed views cast the block's first byte as they do
    // the manifest's, whose alignment init gates: a block the allocator did
    // not align returns to it, and the answer is null.
    char* takeBlock(std::size_t unit) {
        Slot& slot = slots[unit];
        if (slot.bytes == nullptr) {
            TAllocator alloc{manifest.get_allocator()};
            slot.bytes = std::allocator_traits<TAllocator>::allocate(alloc, blockSizeAt(unit));
        }
        if (reinterpret_cast<std::uintptr_t>(slot.bytes) % alignof(ImageHeader) != 0u) {
            returnBlock(unit);
        }
        return slot.bytes;
    }

    void returnBlock(std::size_t unit) {
        Slot& slot = slots[unit];
        if (slot.bytes != nullptr) {
            TAllocator alloc{manifest.get_allocator()};
            std::allocator_traits<TAllocator>::deallocate(alloc, slot.bytes, blockSizeAt(unit));
            slot.bytes = nullptr;
        }
    }

    // Under the lock: `unit`, whose block holds its bytes whole, is Ready.
    void publish(std::size_t unit) {
        Index& idx = indexTableOf(manifest.data())->indices.data()[unit];
        idx.ptr.relOffset = static_cast<RelOffType>(unitOffsets[unit] - offsetOf(manifest.data(), idx.ptr));
        residentBytes += idx.size;
    }

    void returnBlocks() {
        for (std::size_t i = 0u; i < slots.size(); ++i) {
            returnBlock(i);
        }
    }

    // `userData` is the target Slot*. A unit that lands is Ready, its
    // entry's `ptr` set to the unit's offset in the image; one that does not
    // - a Done short of the request among them, which left the rest of the
    // block unwritten - returns to Unfetched. The unit's outcome settles the
    // fetch that read it, the one request a completion answers; the last of
    // its reads fires its callback as the completion's last act, OUTSIDE the
    // lock, from a copy on the completing thread's stack: nothing of the
    // image is read behind the unlock.
    static void onSlotComplete(void* userDataRaw, ReadResult result) {
        auto* slot = static_cast<Slot*>(userDataRaw);
        Verdict verdict{nullptr, nullptr, ReadResult{}};
        {
            // `parentMutex` is set ONCE at slot creation and is the only
            // field safe to read pre-lock.
            ScopedLock guard{slot->parentMutex};
            Request* r = slot->pendingRequest;
            // Catches a second answer only while no fetch has selected the
            // unit again.
            assert(r != nullptr && "a source answered one read twice");
            if (r == nullptr) {
                return;
            }
            slot->pendingRequest = nullptr;
            StreamingImage* const self = r->self;
            const auto unit = static_cast<std::size_t>(slot - self->slots.data());
            const Index& idx = indexTableOf(self->manifest.data())->indices.data()[unit];

            ReadResult::Status unitStatus = ReadResult::Status::Done;
            if (clearBitAt(self->evictedInFlight, unit)) {
                unitStatus = ReadResult::Status::Cancelled;
            } else if (result.status == ReadResult::Status::Done && result.bytesRead == idx.size) {
                self->publish(unit);
                N2IO_IGNORE_USELESS_CAST_PUSH
                r->totalBytesRead += static_cast<std::uint64_t>(result.bytesRead);
                N2IO_IGNORE_USELESS_CAST_POP
            } else {
                unitStatus = result.status == ReadResult::Status::Done ? ReadResult::Status::Failed : result.status;
            }

            if (settleUnit(r, unitStatus)) {
                verdict = self->settle(r);
            }
        }
        verdict.fire();
    }

    // RAII guard over the Mutex trampoline; an empty Mutex makes both calls
    // no-ops. Contract: both fn-ptrs set OR neither - a mismatch would
    // deadlock or imbalance unlock.
    struct ScopedLock {
        const Mutex* mu;
        explicit ScopedLock(const Mutex* m) :
            mu{m} {
            if (mu != nullptr) {
                assert(((mu->lock == nullptr) == (mu->unlock == nullptr)) &&
                       "Mutex trampoline must set both `lock` and `unlock`, or neither");
            }
            if (mu != nullptr && mu->lock != nullptr) {
                mu->lock(mu->userData);
            }
        }
        ~ScopedLock() {
            if (mu != nullptr && mu->unlock != nullptr) {
                mu->unlock(mu->userData);
            }
        }
        ScopedLock(const ScopedLock&) = delete;
        ScopedLock& operator=(const ScopedLock&) = delete;
    };

    RangedByteSource* source;  // non-owning
    // The manifest init laid: empty before the first and after a refused
    // one.
    impl::ByteStore<TAllocator> manifest;
    // Source-side stream offsets parallel to IndexTable.indices; read-only
    // after init().
    std::vector<AbsOffType, TOffsetAlloc> streamOffsets;
    // Each entry's unit in the image's offsets, parallel to
    // IndexTable.indices, and behind the last the image's extent: the first
    // unit at the manifest's size, each next one a unit's size further.
    // Read-only after init().
    std::vector<AbsOffType, TOffsetAlloc> unitOffsets;
    std::vector<Slot, TSlotAlloc> slots;
    // Written by the owning thread alone.
    impl::UnitGenerationCells<TAllocator> unitGenerations;
    // A bit per entry: an eviction named the unit while its read was in
    // flight. Guarded by the trampoline.
    std::vector<std::uint64_t, TWordAlloc> evictedInFlight;
    // Stable-iterator lists. A fetch in flight is in `requests`; the
    // completion that settles it splices its node to `settledRequests`,
    // where the next fetch takes its node.
    std::list<Request, TRequestAlloc> requests;
    std::list<Request, TRequestAlloc> settledRequests;
    // Guarded by the trampoline.
    std::uint64_t residentBytes{0u};
    // Guarded by the trampoline. Starts at 1 to differ from a read-only
    // backing's 0.
    std::uint64_t generationCounter{1u};
    DatabaseId databaseIdValue;
    AssetId assetIdValue;
    FragmentId fragmentIdValue;
    Mutex callbackMutex;  // default = no synchronization
};

}  // namespace n2io
