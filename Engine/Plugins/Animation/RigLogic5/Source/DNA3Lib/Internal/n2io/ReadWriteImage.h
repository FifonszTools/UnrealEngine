// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Buffer.h"
#include "n2io/ByteStore.h"
#include "n2io/Compact.h"
#include "n2io/Filter.h"
#include "n2io/Flags.h"
#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Insert.h"
#include "n2io/Layout.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Reflection.h"
#include "n2io/Resize.h"
#include "n2io/Schema.h"
#include "n2io/StreamTraits.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Unit.h"
#include "n2io/UnitSplice.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <utility>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// Stale-pointer detector: the byte store MOVES on every size change and on
// every reserve that succeeds, so a raw pointer held across a resize cascade
// or a reservation deterministically dereferences freed memory (ASan / debug
// heaps) instead of happening to still work. On wherever NDEBUG is not
// defined; a target compiled with N2IO_ENABLE_FORCED_RELOCATION (meant for
// fuzz and sanitizer builds) has it under NDEBUG too, and every translation
// unit of one program compiles alike, as for NDEBUG. Elsewhere the store
// moves only when it must grow. ANY resize or reserve invalidates raw
// pointers into the image either way.
#if !defined(NDEBUG) && !defined(N2IO_ENABLE_FORCED_RELOCATION)
    #define N2IO_ENABLE_FORCED_RELOCATION
#endif

namespace n2io {

class GatedManifest;

template<class TImageSchema>
bool gateManifest(const char* bytes, SizeType size, SizeType streamSize, GatedManifest* gated);

// A manifest [header | IndexTable | padding | indices] the header and
// IndexTable gates passed against a stream of streamSize() bytes; only
// gateManifest makes a non-empty one, of the size() bytes it judged. The
// bytes stay the caller's and outside every image loading from them, and
// the whole judged length - the header, the IndexTable and every entry - is
// unchanged from the gate until the last load from them has ended: a caller
// that changes it in between has left this contract, and every bound the
// gate judged is void. A move empties the source; each gate of the same
// bytes makes a handle of its own.
class GatedManifest {
public:
    GatedManifest() = default;
    GatedManifest(const GatedManifest&) = delete;
    GatedManifest& operator=(const GatedManifest&) = delete;

    GatedManifest(GatedManifest&& rhs) noexcept :
        bytes{rhs.bytes},
        judgedSize{rhs.judgedSize},
        gatedStreamSize{rhs.gatedStreamSize} {
        rhs.bytes = nullptr;
        rhs.judgedSize = 0u;
        rhs.gatedStreamSize = 0u;
    }

    GatedManifest& operator=(GatedManifest&& rhs) noexcept {
        if (this != &rhs) {
            bytes = rhs.bytes;
            judgedSize = rhs.judgedSize;
            gatedStreamSize = rhs.gatedStreamSize;
            rhs.bytes = nullptr;
            rhs.judgedSize = 0u;
            rhs.gatedStreamSize = 0u;
        }
        return *this;
    }

    ~GatedManifest() = default;

    const char* data() const {
        return bytes;
    }

    SizeType size() const {
        return judgedSize;
    }

    SizeType streamSize() const {
        return gatedStreamSize;
    }

private:
    const char* bytes = nullptr;
    SizeType judgedSize = 0u;
    SizeType gatedStreamSize = 0u;

    template<class TImageSchema>
    friend bool gateManifest(const char* bytes, SizeType size, SizeType streamSize, GatedManifest* gated);
};

// Refuses (`gated` untouched) a manifest whose header or IndexTable fails its
// gate, a `size` past this host's addresses (cut to its low bits it would
// judge fewer bytes than it names), null `bytes` and a null `gated`.
template<class TImageSchema>
bool gateManifest(const char* bytes, SizeType size, SizeType streamSize, GatedManifest* gated) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto judged = static_cast<std::size_t>(size);
    if (gated == nullptr || bytes == nullptr || static_cast<SizeType>(judged) != size ||
        size < sizeOf<ImageHeader>() + sizeOf<IndexTable>() ||
        !validation::isValidHeader<TImageSchema>(bytes, static_cast<std::size_t>(sizeOf<ImageHeader>())) ||
        !validation::isValidIndexTable(bytes, judged, streamSize)) {
        return false;
    }
    N2IO_IGNORE_USELESS_CAST_POP
    gated->judgedSize = size;
    gated->bytes = bytes;
    gated->gatedStreamSize = streamSize;
    return true;
}

// The heap-resident mutable backing; TImageSchema drives compile-time
// visitor dispatch via forUnit / forEachUnit.
template<class TImageSchema, class TAllocator>
class ReadWriteImage : public ImageImpl {
public:
    ReadWriteImage(DatabaseId databaseId_, AssetId assetId_, FragmentId fragmentId_, const TAllocator& alloc) :
        ImageImpl(n2io::traits::Mutable),
        bytes{alloc},
        databaseIdValue{databaseId_},
        assetIdValue{assetId_},
        fragmentIdValue{fragmentId_},
        unitGenerations{alloc} {
    }

    // Installed dispatchers link back to this object, which any copy or
    // move would relocate. Always held via factory-bound ScopedPtr.
    ReadWriteImage(const ReadWriteImage&) = delete;
    ReadWriteImage& operator=(const ReadWriteImage&) = delete;
    ReadWriteImage(ReadWriteImage&&) = delete;
    ReadWriteImage& operator=(ReadWriteImage&&) = delete;
    ~ReadWriteImage() override = default;

    SizeType size() const override {
        assert(bytes.size() <= std::numeric_limits<SizeType>::max());
        return static_cast<SizeType>(bytes.size());
    }

    char* get(AbsOffType offset) override {
        assert(offset < bytes.size());
        return bytes.data() + offset;
    }

    const char* get(AbsOffType offset) const override {
        return const_cast<ReadWriteImage*>(this)->get(offset);
    }

    CapturedUnit captureUnit(LengthType slot) const override {
        return impl::captureUnitOf(bytes.data(), ReadWriteImage::size(), slot);
    }

    void resize(SizeType newSize) override {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto oldSize = static_cast<SizeType>(bytes.size());
        resizeDefaultInit(newSize);
        if (newSize > oldSize) {
            std::memset(bytes.data() + oldSize, 0, static_cast<std::size_t>(newSize - oldSize));
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // Grown bytes stay uninitialized: call directly only when the whole grown
    // region is overwritten before any read (load payload).
    void resizeDefaultInit(SizeType newSize) {
        nextGeneration();
        N2IO_IGNORE_USELESS_CAST_PUSH
#if defined(N2IO_ENABLE_FORCED_RELOCATION)
        if (newSize != static_cast<SizeType>(bytes.size())) {
            bytes.relocate(static_cast<std::size_t>(newSize));
        }
#endif
        bytes.resize(static_cast<std::size_t>(newSize));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // The store's own ceiling AND the offset domain: every byte must stay
    // addressable through RelOffType, so a 2^63 request never reaches the
    // allocator. The sizes a stream or manifest supplies (reserve's
    // request, load's manifest extent) are checked against this before
    // narrowing to std::size_t, so a 64-bit stream extent on a 32-bit host
    // refuses instead of truncating; resize takes the engine's own sizes.
    SizeType addressable() const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return std::min(static_cast<SizeType>(bytes.max_size()), static_cast<SizeType>(std::numeric_limits<RelOffType>::max()));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // The allocation boundary of every mutation of the store, amortised by
    // doubling; the generation cells of the slots a table outgrows are
    // allocated apart (ensureUnitGenerationCells).
    // The forced relocation is an allocation of its own AFTER the headers
    // were patched, so intact-on-failure holds only without it.
    bool reserve(SizeType capacity) override {
        const auto ceiling = addressable();
        if (capacity > ceiling) {
            return false;
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto current = static_cast<SizeType>(bytes.capacity());
        if (capacity > current) {
            const SizeType doubled = current > ceiling / 2u ? ceiling : current * 2u;
            bytes.reserve(static_cast<std::size_t>(std::max(capacity, doubled)));
            // The store relocated: every cached element base is stale even
            // though no offset moved.
            nextGeneration();
        }
#if defined(N2IO_ENABLE_FORCED_RELOCATION)
        else {
            bytes.relocate(static_cast<std::size_t>(current));
            nextGeneration();
        }
#endif
        N2IO_IGNORE_USELESS_CAST_POP
        return true;
    }

    // Unclaimed targets outside every known Unit fall to the
    // IndexTable indices bootstrap. Same default as Image::resize: defaults
    // bind by static type, so a concretely-typed caller must see the
    // identical value.
    OperationResult resize(AbsOffType targetOffset,
                           const LengthType* lengths,
                           LengthType numLengths,
                           Propagation propagation = Propagation::On) override {
        // A stream inside this store would be read after reserve and the
        // region rebuild moved it: refused before any side effect.
        if (numLengths > 1u && aliasesStore(lengths, numLengths)) {
            return OperationResult{false, targetOffset};
        }
        const impl::OperationScope scope{this};
        nextGeneration();
        // Dirty BEFORE the cascade: it can relocate the byte store. Targets
        // outside any Unit data range (the indices bootstrap) no-op safely.
        dirty(targetOffset);
        const OperationResult dispatched =
            dispatch([&](SchemaDispatch& d) { return d.onResize(this, targetOffset, lengths, numLengths, propagation); });
        if (dispatched.applied) {
            return dispatched;
        }
        if (numLengths != 1u) {
            return OperationResult{false, targetOffset};  // stream form on an unrecognised target: refuse
        }
        // Indices growth is a CROSS-UNIT shift: every unit payload past the
        // indices region moves and every Index::ptr must track it.
        const auto indexTableOffset = sizeOf<ImageHeader>();
        // containingEnd = image end: the IndexTable never takes the region
        // rebuild (Index entries own no intra-table payload; the stream form
        // is refused), so the boundary fallback is never consulted.
        const LengthType heldLength = bytes.empty() ? LengthType{0} : indexTableOf(this)->indices.length();
        const auto result =
            impl::resizeArrayWithin<IndexTable>(this, indexTableOffset, size(), targetOffset, lengths, numLengths);
        if (result.applied && result.shiftDelta != 0) {
            // The pipeline commits its own delta when it ran growing slot-map
            // maintenance - repeating shiftIndicesAfter would double-shift.
            if (!result.committed) {
                // Every unit sits behind the IndexTable: all of them moved;
                // advanced on pre-patch offsets, as commitUnitDelta does, through the
                // pre-edit store end (the bytes are already spliced).
                nextUnitGenerations(indexTableOffset,
                                    static_cast<AbsOffType>(static_cast<RelOffType>(size()) - result.shiftDelta));
                indexTableOf(this)->shiftIndicesAfter(targetOffset, result.shiftDelta, get(0));
            }
            nextGeneration();
        }
        if (result.applied) {
            nextUnitGenerationsAt(indexTableOf(this)->indices.length(), heldLength);
            ensureUnitGenerationCells();
        }
        // A refusal covers both an unrecognised target AND a schema-side
        // refusal (the slot-map assignment preflight): no payload mutated
        // either way.
        return OperationResult{result.applied, targetOffset};
    }

    // Positional element edits: same claim contract as resize; unclaimed
    // mutates no payload. No IndexTable bootstrap fallback - the indices
    // array is reshaped by unit insertion/eviction only. A refused edit
    // leaves a spurious generation advance, which is benign.
    OperationResult insert(AbsOffType targetOffset,
                           LengthType index,
                           LengthType numElements,
                           Propagation propagation = Propagation::On) override {
        const impl::OperationScope scope{this};
        nextGeneration();
        dirty(targetOffset);
        return dispatch([&](SchemaDispatch& d) { return d.onInsert(this, targetOffset, index, numElements, propagation); });
    }

    OperationResult remove(AbsOffType targetOffset,
                           LengthType index,
                           LengthType numElements,
                           Propagation propagation = Propagation::On) override {
        const impl::OperationScope scope{this};
        nextGeneration();
        dirty(targetOffset);
        return dispatch([&](SchemaDispatch& d) { return d.onRemove(this, targetOffset, index, numElements, propagation); });
    }

    OperationResult move(AbsOffType srcOffset,
                         LengthType srcIndex,
                         AbsOffType dstOffset,
                         LengthType dstIndex,
                         LengthType numElements,
                         Propagation propagation = Propagation::On) override {
        const impl::OperationScope scope{this};
        nextGeneration();
        dirty(srcOffset);
        dirty(dstOffset);
        return dispatch([&](SchemaDispatch& d) {
            return d.onMove(this, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
        });
    }

    OperationResult copy(AbsOffType srcOffset,
                         LengthType srcIndex,
                         AbsOffType dstOffset,
                         LengthType dstIndex,
                         LengthType numElements,
                         Propagation propagation = Propagation::On) override {
        const impl::OperationScope scope{this};
        nextGeneration();
        dirty(srcOffset);
        dirty(dstOffset);
        return dispatch([&](SchemaDispatch& d) {
            return d.onCopy(this, srcOffset, srcIndex, dstOffset, dstIndex, numElements, propagation);
        });
    }

    // Unclaimed (unknown unit type) mutates no payload.
    OperationResult deallocate(AbsOffType pointerOffset) override {
        // The generation advance rides on the byte mover (deleteUnitBytes),
        // so an applied no-op leaves handles valid.
        const impl::OperationScope scope{this};
        dirty(pointerOffset);
        return dispatch([&](SchemaDispatch& d) { return d.onDeallocate(this, pointerOffset); });
    }

    // The layer declaring the unit places the target in declared order,
    // links the Pointer and initialises the new region; a unit no layer
    // declares is appended at the unit end and linked here, and a compact
    // under a schema declaring it lays the unit out in declared order.
    OperationResult allocate(AbsOffType pointerOffset, SizeType nBytes) override {
        // A zero-extent target would link the Pointer to bytes it does not
        // own (its sibling's payload, or the unit end): refused.
        const OperationResult refused{false, pointerOffset};
        if (nBytes == 0u) {
            return refused;
        }
        const impl::OperationScope scope{this};
        const OperationResult placed = dispatch([&](SchemaDispatch& d) { return d.onAllocate(this, pointerOffset, nBytes); });
        if (placed.applied) {
            dirty(pointerOffset);
            return placed;
        }
        const AbsOffType appended = extendUnit(this, pointerOffset, nBytes);
        if (appended == 0) {
            return refused;  // unaddressable growth or a Pointer outside every unit; nothing mutated
        }
        linkPointer(this, pointerOffset, appended);
        dirty(pointerOffset);
        return OperationResult{true, pointerOffset};
    }

    UnitInsertStatus onUnitsMissing(const UnitKey* units, LengthType numUnits) override {
        const impl::OperationScope scope{this};
        UnitInsertStatus outcome = UnitInsertStatus::UnknownType;
        UnitInsertStatus verdict = outcome;
        const OperationResult placed = dispatch([&](SchemaDispatch& d) {
            verdict = d.onUnitsMissing(this, units, numUnits);
            if (verdict == UnitInsertStatus::Inserted || verdict == UnitInsertStatus::Present ||
                verdict == UnitInsertStatus::Unordered || verdict == UnitInsertStatus::NotMutable ||
                verdict == UnitInsertStatus::Unaddressable) {
                return OperationResult{
                    true,
                    0u};  // placed, or a dispatcher that declares the units and cannot place them: the chain ends
            }
            if (verdict == UnitInsertStatus::PredatesDeclaration) {
                outcome = verdict;
            }
            return OperationResult{false, 0u};
        });
        return placed.applied ? verdict : outcome;
    }

private:
    // The storage schema's own dispatcher first, then the installed chain
    // in install order.
    template<class TOperation>
    OperationResult dispatch(TOperation operation) {
        OperationResult result = operation(selfDispatch);
        if (result.applied) {
            return result;
        }
        for (auto* installed = installedSchemaDispatches(); installed != nullptr && !result.applied;
             installed = nextInstalledSchemaDispatch(installed)) {
            result = operation(*installed);
        }
        return result;
    }

    bool aliasesStore(const LengthType* lengths, LengthType numLengths) const {
        const auto storeBegin = reinterpret_cast<std::uintptr_t>(bytes.data());
        const auto storeEnd = storeBegin + bytes.size();
        const auto streamBegin = reinterpret_cast<std::uintptr_t>(lengths);
        const auto streamEnd = streamBegin + numLengths * sizeof(LengthType);
        return streamBegin < storeEnd && storeBegin < streamEnd;
    }

public:
    std::uint64_t generation() const override {
        return generationCounter;
    }

    // Stable for the image's lifetime: ReadWriteImage is non-movable.
    const std::uint64_t* generationCell() const override {
        return &generationCounter;
    }

    void nextGeneration() override {
        ++generationCounter;
    }

    const UnitGeneration* unitGenerationCell(AbsOffType offset) const override {
        if (bytes.empty()) {
            return nullptr;
        }
        const auto* indexTable = indexTableOf(this);
        const Index* entry = indexTable->get(offset, get(0));
        if (entry == nullptr) {
            return nullptr;
        }
        return ReadWriteImage::unitGenerationCellAt(static_cast<LengthType>(entry - indexTable->indices.data()));
    }

    // An edit inside the store advances EXISTING cells only - never an
    // allocation, so it may run past an edit's reservation; a whole-store
    // relayout (from == 0) allocates the cells its table outgrew where the
    // store holds a manifest - a checkpoint restores one that holds none.
    // Otherwise the first unit ending past `from` is found by binary search
    // (null-sentinel entries ride at the tail) and the walk stops at the
    // first unit starting at or past `to`.
    void nextUnitGenerations(AbsOffType from, AbsOffType to) override {
        if (from > to) {
            return;
        }
        if (from == 0u && to > 0u) {
            nextUnitGenerationsAt(0u, unitGenerations.length());
            if (validation::hasValidIndexLength(this)) {
                ensureUnitGenerationCells();
            }
            return;
        }
        if (bytes.empty()) {
            return;
        }
        auto* indexTable = indexTableOf(this);
        if (indexTable == nullptr) {
            return;
        }
        const char* base = get(0);
        const LengthType length = indexTable->indices.length();
        // Read once: the walk writes the cells, which live in their own arena,
        // and this->scopeCounter, never the store, so the table stays put; read
        // through `indices` per entry, a cell store the compiler cannot prove
        // misses the table's relOffset re-derives the base every entry.
        const Index* const entries = indexTable->indices.data();
        // A zero-size unit owns no byte of the range, but a splice at or
        // before its start re-bases it (a unit insertion shifts the entries
        // sorted after the new one; insertUnitBytes re-points the unit
        // starting exactly at the splice): one whose start lies in the
        // CLOSED [from, to] is advanced whole, through an otherwise empty
        // range too. lowerBound stops after the zero-size units at `from`,
        // so the walk steps back over them. The cached unit covering `from`
        // IS that lower bound: no earlier unit ends past `from`.
        LengthType i = cachedUnitCovers(*indexTable, from, base) ? cachedUnitSlot : indexTable->lowerBound(from, base);
        while (i > 0u && !entries[i - 1u].ptr.isNull() && entries[i - 1u].size == 0u && entries[i - 1u].offset(base) == from) {
            --i;
        }
        for (; i < length; ++i) {
            const Index& entry = entries[i];
            if (entry.ptr.isNull()) {
                break;
            }
            const AbsOffType start = entry.offset(base);
            if (entry.size == 0u) {
                if (start > to) {
                    break;
                }
                if (auto* cell = unitGenerations.at(i)) {
                    advance(*cell, start, start, true);
                }
                continue;
            }
            if (start >= to || from == to) {
                break;  // an otherwise empty range reaches zero-size units at `from` only
            }
            if (auto* cell = unitGenerations.at(i)) {
                N2IO_IGNORE_USELESS_CAST_PUSH
                const AbsOffType end = start + static_cast<AbsOffType>(entry.size);
                N2IO_IGNORE_USELESS_CAST_POP
                advance(*cell, std::max(from, start), std::min(to, end), from <= start && to >= end);
            }
        }
    }

    void enterScope() override {
        if (operationDepth++ == 0u) {
            ++scopeCounter;
        }
    }

    void leaveScope() override {
        --operationDepth;
    }

    // Null past the slots covered. A slot left uncovered by an allocator
    // that holds a cell is a table grown around the image's own verbs: a
    // defect, armed here.
    const UnitGeneration* unitGenerationCellAt(LengthType slot) const override {
        assert((slot < unitGenerations.length() || bytes.max_size() < sizeof(UnitGeneration)) &&
               "an IndexTable slot without a generation cell: the table grew around the image");
        return unitGenerations.at(slot);
    }

    // Offsets outside any unit data range (manifest, indices array) no-op:
    // those regions ride manifestHash. Every verb marks BEFORE dispatch, so
    // a refused verb still leaves the containing entry Dirty-marked - a
    // spurious re-hash at clean (persisted only by a Verbatim save), never a
    // payload change.
    void dirty(AbsOffType someOffset) override {
        if (bytes.empty()) {
            return;
        }
        auto* indexTable = indexTableOf(this);
        if (indexTable == nullptr) {
            return;
        }
        const char* base = get(0);
        auto* idx = cachedUnitCovers(*indexTable, someOffset, base) ? &indexTable->indices[cachedUnitSlot]
                                                                    : indexTable->get(someOffset, base);
        if (idx != nullptr) {
            idx->flags |= n2io::flags::Dirty;
            cachedUnitSlot = static_cast<LengthType>(idx - indexTable->indices.data());
        }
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

    void setDatabaseId(DatabaseId value) override {
        databaseIdValue = value;
    }

    FlagsType traits() const override {
        return n2io::traits::Mutable;
    }

    UnitStatus status(UnitType type, VersionType version, UnitId id) const override {
        const Index* idx = entryOf(type, version, id);
        return idx == nullptr ? UnitStatus::Discarded : idx->status();
    }

    FlagsType flags(UnitType type, VersionType version, UnitId id) const override {
        const Index* idx = entryOf(type, version, id);
        return idx == nullptr ? FlagsType{0u} : idx->flags;
    }

    UnitStatus status(LengthType slot) const override {
        return indexTableOf(this)->indices[slot].status();
    }

    FlagsType flags(LengthType slot) const override {
        return indexTableOf(this)->indices[slot].flags;
    }

    AbsOffType streamOffset(LengthType /*slot*/) const override {
        return 0u;
    }

    // Always resident.
    FetchStatus fetch(const ImageFilter* /*filter*/, ReadCallback /*cb*/, void* /*userData*/, CancelToken /*token*/) override {
        return FetchStatus::Ready;
    }

    void release() override {
    }

    bool enumerate(Enumerator* sink) override {
        if (sink == nullptr) {
            return false;
        }
        impl::enumerate<TImageSchema>(this, *sink);
        return true;
    }

    // Physically drop every Unit of this image's partition matching `filter`
    // (all when nullptr), in one pass over the bytes and one over the
    // entries: a survivor behind a dropped unit moves down by the bytes
    // dropped before it and its entry by the slots, so a span of survivors
    // between two dropped units moves as one block. Every entry is asked
    // about ahead of the first entry move, so an ask reads the table whole
    // and in order. Identity-tuple and payload-offset order hold by
    // construction, so no sort() is needed; the vacated tail slots are
    // zeroed - dead bytes compact reclaims.
    std::size_t evict(const ImageFilter* filter) override {
        if (!validation::hasValidIndexLength(this)) {
            return 0u;  // nothing to evict
        }
        const impl::OperationScope scope{this};
        const SizeType dropped = dropUnitBytes(filter);
        auto* indexTable = indexTableOf(this);
        const LengthType length = indexTable->indices.length();
        const LengthType kept = closeUpEntries(indexTable);
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (kept == length) {
            return 0u;
        }
        for (LengthType i = kept; i < length; ++i) {
            indexTable->indices[i] = Index{};
        }
        impl::FieldFill::setLength(indexTable->indices, kept);
        resize(static_cast<SizeType>(size() - dropped));
        // The Hash gate validates the rebuilt manifest.
        impl::refreshManifestHash(this);
        return static_cast<std::size_t>(length - kept);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    void setAssetId(AssetId value) override {
        assetIdValue = value;
    }

    void setFragmentId(FragmentId value) override {
        fragmentIdValue = value;
    }

    // Fresh image: expected header, empty IndexTable with its indices array
    // pointed at end-of-image.
    void init() {
        // Whole-image reset: per-unit cells must not survive a layout they
        // no longer describe.
        const impl::OperationScope scope{this};
        nextUnitGenerationsAt(0u, unitGenerations.length());
        resize(aligned<SizeType>(sizeOf<TImageSchema>(), N2IO_DEFAULT_ALIGNMENT));

        // Zero the whole prefix, not just the header: on a re-init (load's
        // refusal path) the region retains what the load copied in - a
        // header and IndexTable struct this image refused, plus padding that
        // would leak into the next save's byte-exact output.
        std::memset(get(0), 0, static_cast<std::size_t>(size()));
        const auto header = TImageSchema::expectedHeader();
        std::memcpy(get(0), &header, sizeof(header));

        auto& indexTable = *indexTableOf(this);
        impl::FieldFill::setOffset(indexTable.indices, static_cast<RelOffType>(size() - offsetOf(this, indexTable.indices)));
    }

    // Load, optionally filtered: the manifest is read from `stream`, gated by
    // gateManifest and loaded by the form below.
    template<class TStream>
    bool load(TStream* stream, ImageFilter* filter) {
        const auto refuse = [this]() {
            init();
            return false;
        };
        // Spelled out: MSVC x86 leaves a local of an 8-aligned type 4-aligned,
        // an address the header gate refuses.
        alignas(ImageHeader) ImageHeader header{};
        IndexTable table{};
        N2IO_IGNORE_USELESS_CAST_PUSH
        if (!StreamTraits<TStream>::read(*stream,
                                         reinterpret_cast<char*>(&header),
                                         static_cast<std::size_t>(sizeOf<ImageHeader>()))) {
            return refuse();
        }
        if (!validation::isValidHeader<TImageSchema>(reinterpret_cast<const char*>(&header),
                                                     static_cast<std::size_t>(sizeOf<ImageHeader>()))) {
            return refuse();
        }
        if (!StreamTraits<TStream>::read(*stream,
                                         reinterpret_cast<char*>(&table),
                                         static_cast<std::size_t>(sizeOf<IndexTable>()))) {
            return refuse();
        }
        N2IO_IGNORE_USELESS_CAST_POP

        // Bounds BEFORE the manifest is sized: an attacker-controlled
        // numOriginalIndices or relOffset must never drive the allocation.
        // The indices data does NOT immediately follow the IndexTable struct
        // - the header region is aligned, so padding sits between.
        const auto numOriginalIndices = table.indices.length();
        const auto indicesRelOffset = table.indices.offset();
        if (indicesRelOffset < 0) {
            return refuse();
        }
        // The `offsetof` term is 0 today (indices is the sole member) but
        // matters if IndexTable grows a leading field.
        const auto indicesStreamOffset = sizeOf<ImageHeader>() + offsetof(IndexTable, indices) +
                                         static_cast<SizeType>(static_cast<RelOffType>(indicesRelOffset));
        // A crafted small relOffset pulling the indices INSIDE the fixed
        // manifest prefix would size the manifest below the prefix the
        // memcpys write - a heap overflow on attacker bytes.
        if (indicesStreamOffset < sizeOf<ImageHeader>() + sizeOf<IndexTable>()) {
            return refuse();
        }
        const auto streamSize = StreamTraits<TStream>::size(*stream);
        // Division form avoids overflow on numElements * sizeof(Index).
        if (streamSize < indicesStreamOffset || numOriginalIndices > (streamSize - indicesStreamOffset) / sizeOf<Index>()) {
            return refuse();
        }
        const auto indicesSize = static_cast<SizeType>(numOriginalIndices) * sizeOf<Index>();
        const auto manifestEnd = indicesStreamOffset + indicesSize;
        if (manifestEnd > addressable()) {
            return refuse();
        }
        // C++11 has no vector(count, alloc) ctor: fill-value form.
        std::vector<char, TAllocator> manifest(static_cast<std::size_t>(manifestEnd), char{}, byteAllocator());
        // The manifest holds the header and the table, so its block is never empty: stated for gcc 11.2.1 (Rocky 8),
        // which reports -Wnull-dereference on the memcpys where DNA3's save inlines this load.
        char* const manifestBytes = manifest.data();
        N2IO_ASSUME_TRUE(manifestBytes != nullptr);
        N2IO_IGNORE_USELESS_CAST_PUSH
        std::memcpy(manifestBytes, &header, static_cast<std::size_t>(sizeOf<ImageHeader>()));
        std::memcpy(manifestBytes + sizeOf<ImageHeader>(), &table, static_cast<std::size_t>(sizeOf<IndexTable>()));
        N2IO_IGNORE_USELESS_CAST_POP
        if (!StreamTraits<TStream>::seek(*stream, indicesStreamOffset)) {
            return refuse();
        }
        if (!StreamTraits<TStream>::read(*stream, manifestBytes + indicesStreamOffset, static_cast<std::size_t>(indicesSize))) {
            return refuse();
        }
        GatedManifest gated;
        if (!gateManifest<TImageSchema>(manifestBytes, static_cast<SizeType>(manifest.size()), streamSize, &gated)) {
            return refuse();
        }
        return load(stream, gated, filter);
    }

    // Load, optionally filtered, from `manifest`, the manifest of `stream`
    // gated ahead of the call: its header, IndexTable and indices are taken,
    // none of them is read from `stream` and the IndexTable is not gated
    // again; `stream` supplies the padding behind the IndexTable and the
    // units. Refuses a stream shorter than the one `manifest` was gated
    // against, indices past its size() or at a negative offset, and a header
    // this image's schema or store refuses or of another database than this
    // image's. The loaded image is COMPACT: kept units lie contiguously after
    // the kept-entries region, each Index ptr rewritten (unit-internal
    // relOffsets are self-relative and stay valid).
    //
    // Refusal contract, of both load forms: a failed load leaves the image
    // EMPTY (init() state), never half-loaded. The header and IndexTable
    // struct are copied in before they are judged against this image;
    // without the reset a refusal would leave that manifest live behind
    // assert-only read bounds.
    template<class TStream>
    bool load(TStream* stream, const GatedManifest& manifest, ImageFilter* filter) {
        const auto refuse = [this]() {
            init();
            return false;
        };
        // Whole-image replacement: every cell advances whole - a slot's
        // cell must not read as unmoved over freshly loaded bytes.
        const impl::OperationScope scope{this};
        nextUnitGenerationsAt(0u, unitGenerations.length());
        resize(aligned<SizeType>(sizeOf<TImageSchema>(), N2IO_DEFAULT_ALIGNMENT));
        if (manifest.data() == nullptr || StreamTraits<TStream>::size(*stream) < manifest.streamSize()) {
            return refuse();
        }
        N2IO_IGNORE_USELESS_CAST_PUSH
        std::memcpy(get(0), manifest.data(), static_cast<std::size_t>(sizeOf<ImageHeader>() + sizeOf<IndexTable>()));
        // The header gate again, over this store: its alignment, and the
        // schema a manifest gated for another schema names.
        if (!validation::isValidHeader<TImageSchema>(get(0), static_cast<std::size_t>(sizeOf<ImageHeader>()))) {
            return refuse();
        }
        N2IO_IGNORE_USELESS_CAST_POP
        // Coherence gate: the ctor-supplied databaseId must match the header
        // (validated, not re-cached). A foreign-database reload would split
        // identity - cached databaseId vs loaded ids and every id assigned
        // after.
        if (viewAs<ImageHeader>(get(0))->databaseId != databaseIdValue) {
            return refuse();
        }
        const auto& indicesArray = indexTableOf(this)->indices;
        const auto numOriginalIndices = indicesArray.length();
        const auto indicesRelOffset = indicesArray.offset();
        if (indicesRelOffset < 0) {
            return refuse();
        }
        const auto indicesStreamOffset = sizeOf<ImageHeader>() + offsetof(IndexTable, indices) +
                                         static_cast<SizeType>(static_cast<RelOffType>(indicesRelOffset));
        if (manifest.size() < indicesStreamOffset ||
            numOriginalIndices > (manifest.size() - indicesStreamOffset) / sizeOf<Index>()) {
            return refuse();
        }
        // The bytes between the IndexTable struct and the aligned prefix ride
        // along verbatim: the stored manifestHash covers them, so a whole
        // load of a packed blob stays byte-identical and hash-valid.
        {
            const auto manifestHead = sizeOf<ImageHeader>() + sizeOf<IndexTable>();
            const auto prefixEnd = size();
            if (indicesStreamOffset >= prefixEnd && prefixEnd > manifestHead) {
                if (!StreamTraits<TStream>::seek(*stream, manifestHead)) {
                    return refuse();
                }
                N2IO_IGNORE_USELESS_CAST_PUSH
                if (!StreamTraits<TStream>::read(*stream,
                                                 get(manifestHead),
                                                 static_cast<std::size_t>(prefixEnd - manifestHead))) {
                    return refuse();
                }
                N2IO_IGNORE_USELESS_CAST_POP
            }
        }

        // Each kept entry is paired with its ORIGINAL stream offset.
        using TIndexAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<Index>;
        using TOffsetAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<SizeType>;
        std::vector<Index, TIndexAlloc> kept(TIndexAlloc{byteAllocator()});
        std::vector<SizeType, TOffsetAlloc> originalOffsets(TOffsetAlloc{byteAllocator()});
        kept.reserve(static_cast<std::size_t>(numOriginalIndices));
        originalOffsets.reserve(static_cast<std::size_t>(numOriginalIndices));
        impl::IndexQuery query{indexTableOf(manifest.data())};
        const bool strippedRuntime = impl::keepEntries(
            manifest.data(),
            [filter, &query](const Index& entry) {
                return filter == nullptr || filter->isUnitNeeded(query.of<TImageSchema>(entry), nullptr);
            },
            [&kept, &originalOffsets](const Index& entry, AbsOffType originalUnitOffset) {
                kept.push_back(entry);
                originalOffsets.push_back(originalUnitOffset);
            });
        const auto keptLength = static_cast<LengthType>(kept.size());

        // The kept-Index region starts at the current end-of-image (the
        // aligned manifest prefix); captured before the grow.
        const auto keptIndicesStart = size();
        const auto keptIndicesAligned = aligned<SizeType>(keptLength * sizeOf<Index>(), N2IO_DEFAULT_ALIGNMENT);
        const auto unitsStartOffset = keptIndicesStart + keptIndicesAligned;
        SizeType totalUnitBytes = 0;
        for (std::size_t i = 0; i < keptLength; ++i) {
            totalUnitBytes += kept[i].size;
        }
        // One up-front allocation for the whole loaded image, refused past
        // the store's ceiling.
        if (!reserve(unitsStartOffset + totalUnitBytes)) {
            return refuse();
        }
        // The kept-Index region's alignment-padding tail must stay zero for
        // byte-exact round-trip; the payload is fully overwritten below, so
        // it grows without the redundant zero-fill.
        resize(unitsStartOffset);
        resizeDefaultInit(unitsStartOffset + totalUnitBytes);

        // Re-point the indices array at the kept-Index region. Its offset is
        // the manifest's, a stream offset; left stale, the patched entries
        // below would be written through it past the resized allocation.
        bool repacked = indicesStreamOffset != keptIndicesStart;
        auto& keptIndices = indexTableOf(this)->indices;
        impl::FieldFill::setLength(keptIndices, keptLength);
        impl::FieldFill::setOffset(keptIndices, static_cast<RelOffType>(keptIndicesStart - offsetOf(this, keptIndices)));

        // Kept units still adjacent in the source fuse into one read, so an
        // unfiltered load copies the whole payload in a single memcpy.
        std::vector<SizeType, TOffsetAlloc> newOffsets(TOffsetAlloc{byteAllocator()});
        newOffsets.reserve(static_cast<std::size_t>(keptLength));
        SizeType cursor = unitsStartOffset;
        for (std::size_t i = 0; i < keptLength;) {
            const auto spanOriginal = originalOffsets[i];
            const auto spanNew = cursor;
            SizeType spanBytes = 0;
            std::size_t j = i;
            for (; j < keptLength && originalOffsets[j] == spanOriginal + spanBytes; ++j) {
                newOffsets.push_back(cursor);
                repacked = repacked || cursor != originalOffsets[j];
                cursor += kept[j].size;
                spanBytes += kept[j].size;
            }
            if (!StreamTraits<TStream>::seek(*stream, spanOriginal)) {
                return refuse();
            }
            N2IO_IGNORE_USELESS_CAST_PUSH
            if (!StreamTraits<TStream>::read(*stream, get(spanNew), static_cast<std::size_t>(spanBytes))) {
                return refuse();
            }
            N2IO_IGNORE_USELESS_CAST_POP
            i = j;
        }

        // Write the kept entries, re-pointing each ptr from its final in-image
        // address. keptLength guard: a zero-unit image's empty indices region
        // resolves to get(size()), which trips get()'s bound.
        if (keptLength > 0) {
            auto& imgIndices = indexTableOf(this)->indices;
            char* dst = get(offsetOf(this, imgIndices) + static_cast<AbsOffType>(imgIndices.offset()));
            for (std::size_t i = 0; i < keptLength; ++i) {
                N2IO_IGNORE_USELESS_CAST_PUSH
                std::memcpy(dst + i * sizeOf<Index>(), &kept[i], static_cast<std::size_t>(sizeOf<Index>()));
                N2IO_IGNORE_USELESS_CAST_POP
                auto* inImage = reinterpret_cast<Index*>(dst + i * sizeOf<Index>());
                inImage->ptr.set(get(newOffsets[i]));
            }
        }

        // The stored manifestHash covered the SOURCE manifest; entries
        // dropped, a runtime flag stripped or a re-packed layout (indices
        // moved to the aligned prefix, unit gaps closed - evict leaves such
        // slack and re-hashes over it) leave a manifest it no longer
        // describes. A whole load of a packed blob keeps it byte-identical.
        if (keptLength != numOriginalIndices || strippedRuntime || repacked) {
            impl::refreshManifestHash(this);
        }

        ensureUnitGenerationCells();
        return true;
    }

    // The byte store and the identity caches change places with `other`'s
    // and no gate runs - the caller judges both images first - so the swap
    // cannot refuse, and it is its own inverse. Each object keeps its
    // dispatcher chain, its ordinal source and its generation cells, and
    // both advance every generation as after a load: every Buffer,
    // OptionalProxy and entry Proxy acquired from either before the call
    // refuses. A Unit is not gated - it names its slot in whatever table
    // its image holds - nor is a raw pointer, which the other image's store
    // now owns. An image that receives a table longer than its generation
    // cells cover allocates cells for it; nothing else is allocated.
    // `other` null, a store of another allocator and a call from inside an
    // operation of either image are defects, asserted; `other == this`
    // changes nothing. Of the Mutable backing alone: a ReadOnly image owns
    // no store and a Streaming one fills its own from its source.
    void swap(ReadWriteImage* other) {
        assert(other != nullptr && "swap with a null image");
        if (other == this) {
            return;
        }
        assert(operationDepth == 0u && other->operationDepth == 0u && "swap inside an operation");
        const impl::OperationScope scope{this};
        const impl::OperationScope otherScope{other};
        bytes.swap(other->bytes);
        std::swap(databaseIdValue, other->databaseIdValue);
        std::swap(assetIdValue, other->assetIdValue);
        std::swap(fragmentIdValue, other->fragmentIdValue);
        nextGeneration();
        nextUnitGenerations(0u, std::numeric_limits<AbsOffType>::max());
        other->nextGeneration();
        other->nextUnitGenerations(0u, std::numeric_limits<AbsOffType>::max());
    }

    // Canonicalize in place WITHOUT serializing - exactly save's side effect
    // (save == clean + verbatim write). Only Dirty entries are re-hashed;
    // inherited hashes are unverified wire data and the Hash gate is
    // strictly opt-in, so `validate(Hash)` passes after save PROVIDED the
    // source's stored hashes were valid.
    CleanResult clean() {
        return impl::clean<TImageSchema>(this, byteAllocator());
    }

    // False with nothing written on an image holding no manifest.
    template<class TStream>
    bool save(TStream* stream) {
        if (!validation::hasValidIndexLength(this)) {
            return false;
        }
        clean();
        const auto imageSize = static_cast<std::size_t>(size());
        return StreamTraits<TStream>::write(*stream, get(0), imageSize);
    }

private:
    // The entry of a coordinate of this image's partition; null when the
    // table holds none or the image holds no table.
    const Index* entryOf(UnitType type, VersionType version, UnitId id) const {
        if (bytes.empty()) {
            return nullptr;
        }
        return indexTableOf(this)->get(UnitKey{type, version, id}, assetIdValue, fragmentIdValue);
    }

    TAllocator byteAllocator() const {
        return bytes.get_allocator();
    }

    // evict's pass over the bytes: asks about every entry, moves the units
    // left down by the bytes dropped ahead of them and nulls a dropped
    // entry's `ptr` - the one write to the table, which no ask reads.
    // Returns the bytes dropped.
    SizeType dropUnitBytes(const ImageFilter* filter) {
        IndexTable* const indexTable = indexTableOf(this);
        char* base = get(0);
        const LengthType length = indexTable->indices.length();
        N2IO_IGNORE_USELESS_CAST_PUSH
        LengthType kept = 0u;
        SizeType dropped = 0u;
        AbsOffType spanStart = 0u;
        impl::IndexQuery query{indexTable};
        for (LengthType i = 0u; i < length; ++i) {
            Index& idx = indexTable->indices[i];
            assert(!idx.ptr.isNull() && "evict: a resident table holds no null entry");
            const bool inPartition = (idx.assetId == assetIdValue && idx.fragmentId == fragmentIdValue);
            const bool wanted = inPartition && (filter == nullptr || filter->isUnitNeeded(query.of<TImageSchema>(idx), nullptr));
            const AbsOffType unitOffset = idx.offset(base);
            const AbsOffType unitEnd = unitOffset + static_cast<AbsOffType>(idx.size);
            // A unit left moves (a zero-size one is re-based) or its slot
            // does - behind dropped zero-size units the slot alone: whole, as
            // a splice at or before its start advances it. A dropped one's
            // cell folds whole: held handles refuse from now on, whatever its
            // bytes.
            if (wanted || dropped != 0u || kept != i) {
                if (auto* cell = unitGenerations.at(i)) {
                    advance(*cell, unitOffset, unitEnd, true);
                }
            }
            if (!wanted) {
                ++kept;
                continue;
            }
            if (dropped != 0u && unitOffset > spanStart) {
                std::memmove(base + (spanStart - dropped), base + spanStart, static_cast<std::size_t>(unitOffset - spanStart));
            }
            dropped += idx.size;
            spanStart = unitEnd;
            idx.ptr.set(static_cast<const char*>(nullptr));
        }
        const AbsOffType end = size();
        if (dropped != 0u && end > spanStart) {
            std::memmove(base + (spanStart - dropped), base + spanStart, static_cast<std::size_t>(end - spanStart));
        }
        N2IO_IGNORE_USELESS_CAST_POP
        return dropped;
    }

    // evict's pass over the entries: those dropUnitBytes left close up in
    // order, each `ptr` re-aimed at its unit's new place. Returns how many.
    static LengthType closeUpEntries(IndexTable* indexTable) {
        const LengthType length = indexTable->indices.length();
        LengthType kept = 0u;
        SizeType dropped = 0u;
        N2IO_IGNORE_USELESS_CAST_PUSH
        for (LengthType i = 0u; i < length; ++i) {
            const Index idx = indexTable->indices[i];
            if (idx.ptr.isNull()) {
                dropped += idx.size;
                continue;
            }
            if (kept != i || dropped != 0u) {
                indexTable->indices[kept] = idx;
                indexTable->indices[kept].ptr.shiftBy(static_cast<RelOffType>((i - kept) * sizeof(Index)) -
                                                      static_cast<RelOffType>(dropped));
            }
            ++kept;
        }
        N2IO_IGNORE_USELESS_CAST_POP
        return kept;
    }

    impl::ByteStore<TAllocator> bytes;
    DatabaseId databaseIdValue;
    AssetId assetIdValue;
    FragmentId fragmentIdValue;
    // Starts at 1 so a fresh mutable image differs from a read-only
    // backing's 0 - handles can tell "captured from mutable" from
    // "captured from read-only" before any mutation.
    std::uint64_t generationCounter{1u};
    // Auto-installed first, so extension dispatchers see only the calls the
    // storage schema did not claim.
    SchemaDispatchFor<TImageSchema> selfDispatch;

    // The cells of slots [first, last) whole, as one scope. init and load
    // pass every cell, ahead of the bytes they replace - the table there is
    // not theirs to read. Out of line so the ranged advancer keeps
    // `advance` within the inliner's budget.
    N2IO_NO_INLINE void nextUnitGenerationsAt(LengthType first, LengthType last) {
        if (operationDepth == 0u) {
            ++scopeCounter;
        }
        unitGenerations.advanceWholeAt(first, last, scopeCounter);
    }

    // Covers every IndexTable slot with a cell where the store holds a
    // table: the growth of its indices, a load, a whole-store relayout.
    void ensureUnitGenerationCells() {
        if (bytes.empty()) {
            return;
        }
        const auto* indexTable = indexTableOf(this);
        if (indexTable == nullptr) {
            return;
        }
        unitGenerations.ensure(static_cast<std::size_t>(indexTable->indices.length()));
    }

    // Every edit moves `generation`, so a capture taken mid-operation never
    // equals the cell after a later edit of that operation; under the open
    // scope the edit widens the top entry to the operation's whole range.
    // The operation's range pops every older entry it covers - a capture
    // that missed a covered edit also missed the covering operation, whose
    // range contains it, so the verdict is unchanged and stays exact.
    // Pops run on the push and again on each widening, since a kernel
    // reports one operation as several edits (a shrink drops its entries,
    // then shifts the bytes behind them) and only their union covers. A
    // new operation pushes its own entry, merging the two oldest entries
    // above the bottom when the frontier is still full.
    void advance(UnitGeneration& cell, AbsOffType from, AbsOffType to, bool wholeUnit) {
        if (operationDepth == 0u) {
            ++scopeCounter;
        }
        if (wholeUnit) {
            impl::advanceWhole(cell, scopeCounter);
            return;
        }
        ++cell.generation;
        if (cell.scope == scopeCounter && cell.numAdvances > 0u) {
            FrontierEdit top = cell.frontier[cell.numAdvances - 1u];
            top.generation = cell.generation;
            top.from = std::min(top.from, from);
            top.to = std::max(top.to, to);
            --cell.numAdvances;
            popCovered(cell, top.from, top.to);
            cell.frontier[cell.numAdvances] = top;
            ++cell.numAdvances;
            return;
        } else {
            popCovered(cell, from, to);
        }
        cell.scope = scopeCounter;
        if (cell.numAdvances == kFrontierDepth) {
            cell.frontier[1].generation = cell.frontier[2].generation;
            cell.frontier[1].from = std::min(cell.frontier[1].from, cell.frontier[2].from);
            cell.frontier[1].to = std::max(cell.frontier[1].to, cell.frontier[2].to);
            for (std::uint32_t i = 2u; i + 1u < cell.numAdvances; ++i) {
                cell.frontier[i] = cell.frontier[i + 1u];
            }
            --cell.numAdvances;
        }
        cell.frontier[cell.numAdvances] = FrontierEdit{cell.generation, from, to};
        ++cell.numAdvances;
    }

    static void popCovered(UnitGeneration& cell, AbsOffType from, AbsOffType to) {
        std::uint32_t kept = 0u;
        for (std::uint32_t i = 0u; i < cell.numAdvances; ++i) {
            if (from <= cell.frontier[i].from && cell.frontier[i].to <= to) {
                continue;
            }
            cell.frontier[kept] = cell.frontier[i];
            ++kept;
        }
        cell.numAdvances = kept;
    }

    impl::UnitGenerationCells<TAllocator> unitGenerations;
    // The slot of the unit the last Dirty mark landed on. A handle's mark,
    // the edit it issues and that edit's advances name one unit: the mark
    // finds it, the others take it from here without a search. Written by
    // the marks and read by the edits alone - no const path touches it. A
    // hit is the live entry at the slot covering the offset, whatever the
    // table became since the mark.
    LengthType cachedUnitSlot{0u};

    bool cachedUnitCovers(const IndexTable& indexTable, AbsOffType offset, const char* base) const {
        if (cachedUnitSlot >= indexTable.indices.length()) {
            return false;
        }
        const Index& entry = indexTable.indices[cachedUnitSlot];
        if (entry.ptr.isNull()) {
            return false;
        }
        const AbsOffType start = entry.offset(base);
        N2IO_IGNORE_USELESS_CAST_PUSH
        return offset >= start && offset < start + static_cast<AbsOffType>(entry.size);
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // Scope 0 never matches a cell: enterScope and advance both increment
    // the counter before any comparison, so the first live scope is 1.
    std::uint64_t scopeCounter{0u};
    std::uint32_t operationDepth{0u};
};

}  // namespace n2io
