// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Buffer.h"
#include "n2io/ByteStore.h"
#include "n2io/Filter.h"
#include "n2io/Flags.h"
#include "n2io/Hash.h"
#include "n2io/Image.h"
#include "n2io/Macros.h"
#include "n2io/Manifest.h"
#include "n2io/PersistentId.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Unit.h"
#include "n2io/Utils.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

namespace validation {

inline bool hasValidIndexLength(const Image* image);

}  // namespace validation

// Compile-time field reference (`offsetof(TUnit, member)`) threaded
// through bufferOf's variadic dispatch.
template<typename TUnit, std::size_t Offset>
struct MemberOf {
    using Unit = TUnit;

    static constexpr AbsOffType offset() {
        return Offset;
    }
};

// Pairs (data, slot-map) MemberOf descriptors for bufferOf's slot-mapped
// overload; a misordered flat `Data, Map, ...` shape becomes an arity error
// instead of a silent mis-bind.
template<typename TDataMember, typename TMapMember>
struct SlotMapBinding {
    using Data = TDataMember;
    using Map = TMapMember;
};

// Derived SlotMapBindings for a DECLARED table: the map member is the
// declared key's `ordinalToSlot`, so accessors cannot mis-pair a column with
// a foreign slot map; an undeclared unit is a compile error. SlotMap<OTV>'s
// layout is OTV-independent, so an arbitrary instantiation serves as the
// offsetof archetype for every key.
template<class TUnit>
using TableIdsOf =
    SlotMapBinding<MemberOf<TUnit, ParallelColumnsOf<TUnit>::kKeyOffset + offsetof(SlotMap<std::uint16_t{0u}>, ids)>,
                   MemberOf<TUnit, ParallelColumnsOf<TUnit>::kKeyOffset + offsetof(SlotMap<std::uint16_t{0u}>, ordinalToSlot)>>;

template<class TUnit, std::size_t ColumnOffset>
using TableColumnOf =
    SlotMapBinding<MemberOf<TUnit, ColumnOffset>,
                   MemberOf<TUnit, ParallelColumnsOf<TUnit>::kKeyOffset + offsetof(SlotMap<std::uint16_t{0u}>, ordinalToSlot)>>;

// A copy of one unit's facts as its backing holds them. It judges nothing:
// whoever reads it checks the status, the null block and the offset.
struct CapturedUnit {
    UnitStatus status;
    // The unit's first byte; null for a unit that is not Ready, whatever
    // block the backing keeps for it, and for one whose offset lies past
    // the image's extent.
    const char* bytes;
    // Where the image addresses the unit; zero where the entry alone names it
    // and stores no block.
    AbsOffType offset;
};

// Extends Image with the schema-aware mutation hooks. Internal so public
// callers see Image only.

N2IO_IGNORE_WEAK_VTABLES_PUSH
class ImageImpl : public ResidentImage {
protected:
    explicit ImageImpl(FlagsType resolvedTraits) :
        ResidentImage(resolvedTraits) {
    }

public:
    // Schema-supplied ordinal source: next free ordinal for ObjectType,
    // advancing the counter; called by the resize-grow loop once per fresh
    // PersistentId assigned into a SlotMap's `ids`. `kInvalidOrdinal` on
    // exhaustion / no source wired - the cascade bails and new slots stay
    // default-constructed.
    using NextOrdinalFn = std::uint32_t (*)(ResidentImage*, ObjectType);

    // Preflight for the resize cascade: can the per-ObjectType counter still
    // assign `numOrdinals` ordinals? Runs before any byte mutation; false refuses
    // the resize wholesale. Without it partial assignment would commit
    // `numElements = newLength` with zero-init tail slots, violating
    // PersistentId::make's uniqueness.
    using HasNextOrdinalsFn = bool (*)(ResidentImage*, ObjectType, std::uint32_t);

    // Unit creation: the units `units[0, numUnits)` name, all or none, in one
    // IndexTable growth and one byte move. ReadWriteImage forwards to
    // insert<TSchema> through its dispatcher chain; ReadOnly / Streaming
    // answer NotMutable. bufferOf's unit-lookup miss is a list of one.
    virtual UnitInsertStatus onUnitsMissing(const UnitKey* units, LengthType numUnits) = 0;

    virtual void nextGeneration() = 0;

    // One public operation (its cascades and re-entrant maintenance
    // included) is one scope: per-unit advances inside it merge into one
    // logical edit.
    // Nested entries nest; the outermost opens the scope.
    virtual void enterScope() = 0;

    virtual void leaveScope() = 0;

    // The cell of the unit at IndexTable slot `slot`, a slot the table
    // holds. The engine's, not public: bufferOf, which holds the unit's
    // entry when it roots a handle, takes the cell in about 11 instructions
    // where the search behind Image::unitGenerationCell runs about 180,
    // and a slot is no consumer's to keep - every unit insertion and
    // eviction re-slots the table. Null when the backing keeps no per-unit
    // generations or no cell for the slot.
    virtual const UnitGeneration* unitGenerationCellAt(LengthType slot) const = 0;

    // The unit at IndexTable slot `slot`, a slot the table holds: what
    // status(slot) and get(offset) answer apart, the status and the block,
    // from ONE read - one lock on a Streaming backing, so a reader beside a
    // completion or an eviction sees both as one read left them; none on
    // the other backings, which no other thread writes. The engine's, not
    // public.
    virtual CapturedUnit captureUnit(LengthType slot) const = 0;

    // An image holding no table holds no Ready unit.
    std::uint64_t residentSize() const override {
        std::uint64_t total = 0u;
        if (validation::hasValidIndexLength(static_cast<const Image*>(this))) {
            for (const Index& idx : indexTableOf(static_cast<const Image*>(this))->indices) {
                total += idx.status() == UnitStatus::Ready ? std::uint64_t{idx.size} : std::uint64_t{0u};
            }
        }
        return total;
    }

    // Identity cache stamp only: the ImageHeader::databaseId byte and the
    // per-Index (assetId, fragmentId) tags are the caller's responsibility
    // (Fragment construction, remap after it rewrites the wire bytes).
    // Calls from anywhere else desync the wire bytes from the cache. A
    // stamp is followed by nextUnitGenerations(0, max) before any handle
    // holder regains control: a keyed handle compares ids against the
    // space it captured at acquisition, so a handle that stayed valid
    // across a stamp would admit the ids of the retired space.
    virtual void setDatabaseId(DatabaseId) = 0;
    virtual void setAssetId(AssetId) = 0;
    virtual void setFragmentId(FragmentId) = 0;

    void setNextOrdinalFn(NextOrdinalFn fn) {
        nextFn = fn;
    }

    std::uint32_t nextOrdinal(ObjectType ot) {
        return nextFn != nullptr ? nextFn(this, ot) : kInvalidOrdinal;
    }

    // A null hook refuses any growth, mirroring nextOrdinal's
    // kInvalidOrdinal on the unwired case, so the cascade never half-assigns.
    void setHasNextOrdinalsFn(HasNextOrdinalsFn fn) {
        hasNextFn = fn;
    }

    bool hasNextOrdinals(ObjectType ot, std::uint32_t numOrdinals) {
        return hasNextFn != nullptr ? hasNextFn(this, ot, numOrdinals) : false;
    }

    void installSchemaDispatch(SchemaDispatch* dispatch) override {
        assert(dispatch != nullptr && dispatch->installedOn == nullptr && "installed elsewhere");
        dispatch->installedOn = this;
        dispatch->nextInstalled = nullptr;
        if (installedTail == nullptr) {
            installedHead = dispatch;
        } else {
            installedTail->nextInstalled = dispatch;
        }
        installedTail = dispatch;
    }

    void uninstallSchemaDispatch(SchemaDispatch* dispatch) override {
        assert(dispatch != nullptr && (dispatch->installedOn == this || dispatch->installedOn == nullptr) &&
               "installed elsewhere");
        SchemaDispatch* previous = nullptr;
        SchemaDispatch* current = installedHead;
        while (current != nullptr && current != dispatch) {
            previous = current;
            current = current->nextInstalled;
        }
        if (current == nullptr) {
            return;
        }
        if (previous == nullptr) {
            installedHead = current->nextInstalled;
        } else {
            previous->nextInstalled = current->nextInstalled;
        }
        if (installedTail == current) {
            installedTail = previous;
        }
        current->nextInstalled = nullptr;
        current->installedOn = nullptr;
    }

    bool enumerateSchemaDispatches(SchemaDispatchSink* sink) const override {
        if (sink == nullptr) {
            return false;
        }
        for (auto* current = installedHead; current != nullptr;) {
            // Read ahead: `visit` may uninstall `current`.
            auto* next = current->nextInstalled;
            if (!sink->visit(current)) {
                return true;
            }
            current = next;
        }
        return true;
    }

protected:
    // The installed chain for the dispatch loops, in install order.
    SchemaDispatch* installedSchemaDispatches() const {
        return installedHead;
    }

    static SchemaDispatch* nextInstalledSchemaDispatch(const SchemaDispatch* dispatch) {
        return dispatch->nextInstalled;
    }

private:
    NextOrdinalFn nextFn{nullptr};
    HasNextOrdinalsFn hasNextFn{nullptr};
    SchemaDispatch* installedHead{nullptr};
    SchemaDispatch* installedTail{nullptr};
};
N2IO_IGNORE_WEAK_VTABLES_POP

namespace impl {

// captureUnit of a backing whose image is the `extent` bytes at `base`, read with no virtual call.
inline CapturedUnit captureUnitOf(const char* base, SizeType extent, LengthType slot) {
    const Index& idx = indexTableOf(base)->indices[slot];
    if (idx.ptr.isNull()) {
        return CapturedUnit{idx.status(), nullptr, AbsOffType{0}};
    }
    // Integer arithmetic over a relOffset no gate has judged yet: the pointer is formed only inside the image.
    const AbsOffType offset = idx.offset(base);
    return CapturedUnit{UnitStatus::Ready, offset <= extent ? base + offset : nullptr, offset};
}

inline Index entryKeyOf(const UnitKey& key, AssetId aid, FragmentId fid) {
    Index entry{};
    entry.type = key.type;
    entry.version = key.version;
    entry.assetId = aid;
    entry.fragmentId = fid;
    entry.id = key.id;
    return entry;
}

struct SlotSpan {
    LengthType from;
    LengthType to;
    // The key range is one key: the span holds its entry or none.
    bool oneKey;
};

// The query a loop over the entries of one table asks with: the table is
// stated once, an entry's fields are written into it per entry, and the
// declaration of a span of entries of one (type, version) is looked up once
// (this is the forUnit callback of the walk's schema; on a miss, one of the
// type's through forEachUnit). Measured under gcc-11: a
// query constructed per entry costs a filtered streaming walk 10
// instructions an entry. Until a declaration is stated, the span's is none.
class IndexQuery {
public:
    explicit IndexQuery(const IndexTable* table) :
        query{UnitType{}, VersionType{}, UnitId{}, AssetId{}, FragmentId{}, FlagsType{}, nullptr, table},
        declaration{},
        idFlagsMask{},
        idFlagsSet{},
        spanKey{},
        spanned{false} {
        stateDeclaration(nullptr, VersionType{});
    }

    // The span's declaration: TUnit's, of the span's (type, version).
    template<class TUnit>
    void operator()() {
        declaration = walk::unitMetadataOf<TUnit>();
        stateDeclaration(&declaration, declaration.version);
    }

    // `entry` under TSchema's declaration of its (type, version), or where
    // TSchema declares the type at other versions alone, one of the type's;
    // looked up where that differs from the entry asked before.
    template<class TSchema>
    N2IO_FORCE_INLINE const UnitQuery& of(const Index& entry) {
        std::uint64_t key;
        std::memcpy(&key, &entry.type, sizeof(key));
        if (!spanned || key != spanKey) {
            spanKey = key;
            spanned = true;
            if (!TSchema::forUnit(entry.type, entry.version, *this)) {
                TypeDeclaration lookup{entry.type, &declaration, false};
                TSchema::forEachUnit(lookup);
                stateDeclaration(lookup.found ? &declaration : nullptr, entry.version);
            }
        }
        return of(entry);
    }

    // `entry` under the span's declaration. (type, version, assetId,
    // fragmentId) is copied as one block, the id and the bits as one word
    // under a mask laid out as they are: written apart, gcc-11 packs them
    // through vector registers, 3 instructions an entry more.
    N2IO_FORCE_INLINE const UnitQuery& of(const Index& entry) {
        std::memcpy(&query.type, &entry.type, kKeyBytes);
        std::uint64_t idFlags;
        std::memcpy(&idFlags, &entry.id, sizeof(idFlags));
        idFlags = (idFlags & idFlagsMask) | idFlagsSet;
        std::memcpy(&query.id, &idFlags, sizeof(idFlags));
        return query;
    }

private:
    struct IdFlags {
        UnitId id;
        FlagsType flags;
    };

    // A declaration of `type`, any one: the query reads its Partitioned and
    // Required alone.
    struct TypeDeclaration {
        UnitType type;
        UnitMetadata* declaration;
        bool found;

        template<class TUnit>
        void operator()() {
            if (!found && TUnit::type() == type) {
                *declaration = walk::unitMetadataOf<TUnit>();
                found = true;
            }
        }
    };

    // UnitQuery's constructor keeps or sets each bit whatever the others: its
    // bits of an entry of no bit are those it sets, of every bit those it
    // keeps or sets. `version`: the span's.
    void stateDeclaration(const UnitMetadata* declared, VersionType version) {
        const UnitQuery none{UnitType{}, version, UnitId{}, AssetId{}, FragmentId{}, FlagsType{0u}, declared, nullptr};
        const UnitQuery every{UnitType{}, version, UnitId{}, AssetId{}, FragmentId{}, ~FlagsType{0u}, declared, nullptr};
        const IdFlags kept{~UnitId{}, every.flags};
        const IdFlags set{UnitId{}, none.flags};
        std::memcpy(&idFlagsMask, &kept, sizeof(idFlagsMask));
        std::memcpy(&idFlagsSet, &set, sizeof(idFlagsSet));
    }

    static constexpr std::size_t kKeyBytes = sizeof(UnitType) + sizeof(VersionType) + sizeof(AssetId) + sizeof(FragmentId);
    static_assert(offsetof(Index, type) == offsetof(UnitQuery, type) &&
                      offsetof(Index, version) == offsetof(UnitQuery, version) &&
                      offsetof(Index, assetId) == offsetof(UnitQuery, assetId) &&
                      offsetof(Index, fragmentId) == offsetof(UnitQuery, fragmentId) &&
                      offsetof(Index, id) == offsetof(UnitQuery, id) && offsetof(Index, flags) == offsetof(UnitQuery, flags) &&
                      offsetof(Index, type) == 0u && offsetof(Index, version) == sizeof(UnitType) &&
                      sizeof(UnitType) + sizeof(VersionType) == sizeof(std::uint64_t) && offsetof(Index, id) == kKeyBytes &&
                      offsetof(Index, flags) == kKeyBytes + sizeof(UnitId) && sizeof(IdFlags) == sizeof(std::uint64_t),
                  "IndexQuery: an entry and a query lay their first fields out alike");

    UnitQuery query;
    // The span's declaration, or one of its type's, where one is stated.
    UnitMetadata declaration;
    std::uint64_t idFlagsMask;
    std::uint64_t idFlagsSet;
    // The (type, version) of the span whose declaration is held, as stored.
    std::uint64_t spanKey;
    bool spanned;
};

// The slots [from, to) holding every entry of the partition (aid, fid) whose
// key lies in `range`: the table orders a partition's entries by their key
// behind (type, version), so the range's two keys bound them. The keys are
// comparison keys alone: both ends are slots of the table's own length
// whatever the keys, and a reversed range holds none.
// Force-inlined, measured under gcc-11: called, it costs a filtered partition
// walk 31 to 117 instructions; a return per key range form costs a filtered
// every-key walk 14 and a one-type walk 10.
N2IO_FORCE_INLINE SlotSpan slotsOfKeyRange(const IndexTable& table, AssetId aid, FragmentId fid, const UnitKeyRange& range) {
    const LengthType length = table.indices.length();
    const Index first = entryKeyOf(range.first, aid, fid);
    const LengthType from = table.lowerBound(first, length);
    const bool oneKey = range.first == range.last;
    const LengthType to = oneKey ? (from < length && !(first < table.indices[from]) ? from + 1u : from)
                                 : table.upperBound(entryKeyOf(range.last, aid, fid), from, length);
    return SlotSpan{from, to, oneKey};
}

// Whether `filter`, asked under TSchema's declarations as the walk it guards
// asks, refuses every entry of the partition (aid, fid) outside the slots
// [from, to).
template<class TSchema>
bool refusesOutside(const IndexTable& table,
                    AssetId aid,
                    FragmentId fid,
                    const ImageFilter* filter,
                    LengthType from,
                    LengthType to) {
    IndexQuery query{&table};
    for (LengthType i = 0; i < table.indices.length(); ++i) {
        const Index& idx = table.indices[i];
        if ((from <= i && i < to) || idx.assetId != aid || idx.fragmentId != fid) {
            continue;
        }
        if (filter->isUnitNeeded(query.of<TSchema>(idx), nullptr)) {
            return false;
        }
    }
    return true;
}

// The span of `filter`'s keyRange(); an entry of the partition outside is
// refused unasked. Null `filter`: every slot.
template<class TSchema>
N2IO_FORCE_INLINE SlotSpan slotsOfKeyRange(const IndexTable& table, AssetId aid, FragmentId fid, const ImageFilter* filter) {
    if (filter == nullptr) {
        return SlotSpan{0u, table.indices.length(), false};
    }
    const SlotSpan span = slotsOfKeyRange(table, aid, fid, filter->keyRange());
    assert(refusesOutside<TSchema>(table, aid, fid, filter, span.from, span.to) &&
           "slotsOfKeyRange: a filter needs a unit outside its keyRange()");
    return span;
}

// Bridges from the cascade's type-erased `Image*`. The downcast is sound -
// every concrete backing derives from ImageImpl.
inline std::uint32_t nextOrdinal(Image* image, ObjectType ot) {
    return static_cast<ImageImpl*>(image)->nextOrdinal(ot);
}

inline bool hasNextOrdinals(Image* image, ObjectType ot, std::uint32_t numOrdinals) {
    return static_cast<ImageImpl*>(image)->hasNextOrdinals(ot, numOrdinals);
}

inline void nextGeneration(Image* image) {
    static_cast<ImageImpl*>(image)->nextGeneration();
}

// The backing behind `image` where an entry's residency is the image's to
// answer, by slot and under its lock - a Reloadable one - and null where
// the entry answers: asked once a call, so a backing that is not
// Reloadable pays this test alone, no virtual call and no lock.
inline const ImageImpl* lockedBackingOf(const Image* image) {
    const auto* backing = static_cast<const ImageImpl*>(image);
    return (backing->traitsCached() & traits::Reloadable) != 0u ? backing : nullptr;
}

// A whole-unit edit of `cell` (a start shift, an eviction, a whole-store
// relayout, a clean's re-hash): every entry of its frontier folds into ONE
// bottom entry over every offset, whatever range the edit reported, so
// every older capture refuses wherever it is bound - the unit was re-based
// or dropped, so no earlier frame's offsets describe it any more, and a
// zero-size unit's own range would hold no byte at all.
inline void advanceWhole(UnitGeneration& cell, std::uint64_t scope) {
    ++cell.generation;
    cell.frontier[0] = FrontierEdit{cell.generation, 0u, std::numeric_limits<AbsOffType>::max()};
    cell.numAdvances = 1u;
    cell.scope = scope;
}

// Per-unit generations by IndexTable slot, of a backing that advances a
// generation: the cell at slot i serves whatever unit stands there, and
// the cells past the table's length are parked. Cells are never freed, so
// a handle reads its cell whatever became of its unit, and the arena - byte
// stores sized once, whose bytes the growth of their list never moves - is
// bounded by twice the longest table the image has held.
template<class TAllocator>
class UnitGenerationCells {
public:
    explicit UnitGenerationCells(const TAllocator& alloc) :
        arena{TBlockAlloc{alloc}},
        cells{TSlotAlloc{alloc}} {
    }

    std::size_t length() const {
        return cells.size();
    }

    // Null past the slots covered.
    UnitGeneration* at(LengthType slot) const {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return slot < cells.size() ? cells[static_cast<std::size_t>(slot)] : nullptr;
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // The cells of slots [first, last) whole, a parked one too - it must
    // retire its handles as well - each under `scope`.
    void advanceWholeAt(LengthType first, LengthType last, std::uint64_t scope) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        for (LengthType slot = first; slot < last && slot < cells.size(); ++slot) {
            impl::advanceWhole(*cells[static_cast<std::size_t>(slot)], scope);
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }

    // Covers the slots below `tableLength` with a cell, the parked ones
    // first. Called wherever a table's length is set. The cells a table
    // outgrows come as one block, at least as long as the cells held - a
    // load allocates once, units inserted one at a time a logarithm of
    // times; the price of readers that write nothing is one UnitGeneration
    // and one pointer per slot, its unit resident or not, bytes no
    // residentSize counts. Cells are bytes of the image's allocator, as its
    // store is, so no block is longer than its max_size: a ceiling splits
    // the block, and one below a single cell is the one refusal here - it
    // leaves every slot without a cell. Out of line: the allocating path,
    // away from the edits that reach it.
    N2IO_NO_INLINE void ensure(std::size_t tableLength) {
        const std::size_t held = cells.size();
        if (held >= tableLength) {
            return;
        }
        const TAllocator alloc{arena.get_allocator()};
        const std::size_t blockCeiling = ByteStore<TAllocator>{alloc}.max_size() / sizeof(UnitGeneration);
        if (blockCeiling == 0u) {
            return;
        }
        std::size_t owed = std::max(tableLength - held, held);
        cells.reserve(held + owed);
        while (owed != 0u) {
            const std::size_t block = std::min(owed, blockCeiling);
            arena.emplace_back(alloc);
            auto& store = arena.back();
            store.resize(block * sizeof(UnitGeneration));
            assert(reinterpret_cast<std::uintptr_t>(store.data()) % alignof(UnitGeneration) == 0u &&
                   "the image's allocator must align its bytes as operator new does");
            for (std::size_t i = 0u; i < block; ++i) {
                void* place = store.data() + i * sizeof(UnitGeneration);
                cells.push_back(::new (place) UnitGeneration{0u, 0u, {}, 0u});
            }
            owed -= block;
        }
    }

private:
    using TBlock = ByteStore<TAllocator>;
    using TBlockAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<TBlock>;
    using TSlotAlloc = typename std::allocator_traits<TAllocator>::template rebind_alloc<UnitGeneration*>;

    std::vector<TBlock, TBlockAlloc> arena;
    std::vector<UnitGeneration*, TSlotAlloc> cells;
};

inline const UnitGeneration* unitGenerationCellAt(const ResidentImage* image, LengthType slot) {
    return image != nullptr && !immutable(image) ? static_cast<const ImageImpl*>(image)->unitGenerationCellAt(slot) : nullptr;
}

struct OperationScope {
    ImageImpl* image;

    explicit OperationScope(Image* image_) :
        image(static_cast<ImageImpl*>(image_)) {
        image->enterScope();
    }

    ~OperationScope() {
        image->leaveScope();
    }

    OperationScope(const OperationScope&) = delete;
    OperationScope& operator=(const OperationScope&) = delete;
};

// The handle an enumeration hands out: read-only over a const image.
inline Unit enumeratedUnit(ImageImpl* self, std::uint32_t slot, FlagsType overlay) {
    return Unit{self, slot, overlay};
}

inline Unit enumeratedUnit(const ImageImpl* self, std::uint32_t slot, FlagsType overlay) {
    return Unit{const_cast<ImageImpl*>(self), slot, overlay}.asReadOnly();
}

// The one body of unit enumeration: this image's partition, each entry's
// query formed under TImageSchema for the `flags::Unknown` overlay. An entry
// TImageSchema does not declare, and only such an entry, is put to
// `declaredBeside(idx)`: whether a schema layered beside TImageSchema
// declares it, which keeps the overlay off. Const-get keeps ReadOnly's
// mutation tripwire armed; an image holding no manifest - an empty
// Streaming backing among them - has no unit to visit.
template<class TImageSchema, class TImage, class TDeclaredBeside>
inline void enumerate(TImage self, Enumerator& sink, TDeclaredBeside& declaredBeside) {
    if (!validation::hasValidIndexLength(self)) {
        return;
    }
    const auto* indexTable = indexTableOf(static_cast<const ImageImpl*>(self));
    const AssetId aid = self->assetId();
    const FragmentId fid = self->fragmentId();
#ifndef NDEBUG
    // A Mutable backing is held to its generation. A Streaming backing's
    // advances where a visit evicts a unit that has no cell, which moves no
    // byte of the manifest, so it is held to its manifest's base.
    const bool guarded = (self->traits() & traits::Mutable) != 0u;
    const std::uint64_t generation = guarded ? self->generation() : std::uint64_t{0};
    const char* const base = static_cast<const ImageImpl*>(self)->get(0);
#endif
    IndexQuery query{indexTable};
    for (LengthType i = 0; i < indexTable->indices.length(); ++i) {
        const auto& idx = indexTable->indices[i];
        if (idx.assetId != aid || idx.fragmentId != fid) {
            continue;
        }
        const bool known = (query.of<TImageSchema>(idx).flags & flags::Unknown) == 0u || declaredBeside(idx);
        const FlagsType overlay = known ? FlagsType{0u} : flags::Unknown;
        if (!sink.visit(enumeratedUnit(self, static_cast<std::uint32_t>(i), overlay))) {
            return;
        }
        assert((guarded ? self->generation() == generation : static_cast<const ImageImpl*>(self)->get(0) == base) &&
               "Enumerator::visit mutated the image under enumeration");
    }
}

struct NoSchemaBeside {
    bool operator()(const Index&) const {
        return false;
    }
};

// Every `Image::enumerate(sink)` override: no schema is layered beside the
// image's own.
template<class TImageSchema>
inline void enumerate(ImageImpl* self, Enumerator& sink) {
    NoSchemaBeside none;
    enumerate<TImageSchema>(self, sink, none);
}

// The entries of a gated manifest that `admit` passes, in table order, as a
// loader takes them over: each goes to `keep` beside the offset of its unit
// in the manifest's stream, its runtime flags stripped to those a load
// carries. The entry is a copy whose `ptr` names nothing: its taker sets
// it. Answers whether a flag was stripped.
template<class TAdmit, class TKeep>
inline bool keepEntries(const char* manifest, TAdmit&& admit, TKeep&& keep) {
    const auto& indices = indexTableOf(manifest)->indices;
    const Index* const entries = indices.data();
    const LengthType length = indices.length();
    bool stripped = false;
    for (LengthType i = 0; i < length; ++i) {
        if (!admit(entries[i])) {
            continue;
        }
        Index entry = entries[i];
        stripped = stripped || (entry.flags & ~(kPersistentMask | kLoadedRuntimeFlagsMask)) != 0u;
        entry.flags &= kPersistentMask | kLoadedRuntimeFlagsMask;
        keep(entry, entries[i].offset(manifest));
    }
    return stripped;
}

// bufferOf: schema-driven Buffer<T> resolution over a version chain -
// "try this Unit type, then this older fallback" - so one accessor reads
// either layout version.

// `TImage` is templated so one recursion serves mutable and read-only call
// sites; ConstAsImage pushes the image pointer's const-ness INSIDE the wire
// wrappers (Buffer / Proxy) with no explicit const_casts.
template<typename TElement, typename TImage>
using ConstAsImage = n2io::ConstAs<TElement, typename std::remove_pointer<TImage>::type>;

// Peels one head per step. A `MemberOf` head is PLAIN (`get(id, image)`), a
// `SlotMapBinding` head is SLOT-MAPPED (`get(id, image, ot)`); a chain is
// either all-MemberOf or all-SlotMapBinding.
//
// The schema is deliberately NOT a template parameter: threading the full
// schema typelist through bloats every consumer TU's debug-symbol stream
// (risking the 4 GiB COFF image limit at link time). The runtime only needs
// the IndexTable, at a fixed offset after ImageHeader.
template<typename TElement, typename... THeads>
struct BufferOf;

template<typename TElement>
struct BufferOf<TElement> {
    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> get(UnitId /*id*/, TImage /*image*/) {
        return Buffer<ConstAsImage<TElement, TImage>>();
    }

    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> get(UnitId /*id*/, TImage /*image*/, ObjectType /*ot*/) {
        return Buffer<ConstAsImage<TElement, TImage>>();
    }
};

template<typename TElement, typename TMember, typename... TRest>
struct BufferOf<TElement, TMember, TRest...> {
    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> get(UnitId id, TImage image) {
        auto* const base = image->get(0);
        assert(base != nullptr && "bufferOf on an image without a manifest - init/load first");
        auto* indexTable = indexTableOf(base);
        const auto* index =
            indexTable->get(UnitKey{TMember::Unit::type(), TMember::Unit::version(), id}, image->assetId(), image->fragmentId());
        if (index == nullptr) {
            return BufferOf<TElement, TRest...>::get(id, image);
        }
        const auto slot = static_cast<LengthType>(index - indexTable->indices.data());
        const ImageImpl* const locking = impl::lockedBackingOf(image);
        if ((locking != nullptr ? locking->status(slot) : index->status()) != UnitStatus::Ready) {
            return Buffer<ConstAsImage<TElement, TImage>>();  // not resident: no older version stands in
        }
        return at(impl::unitGenerationCellAt(image, slot), image, index->offset(base));
    }

    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> at(const UnitGeneration* cell, TImage image, AbsOffType unitAbsOff) {
        return impl::handleThroughCell<Buffer<ConstAsImage<TElement, TImage>>>(cell, image, unitAbsOff + TMember::offset());
    }
};

// Partial ordering picks this over the MemberOf head for SlotMapBinding chains.
// The map member is addressed from the data member's unit, so both must
// name one unit - refused here, on every acquisition path, since deducing
// the binding's members never completes the binding itself.
template<typename TElement, typename TDataMember, typename TMapMember, typename... TRest>
struct BufferOf<TElement, SlotMapBinding<TDataMember, TMapMember>, TRest...> {
    static_assert(std::is_same<typename TDataMember::Unit, typename TMapMember::Unit>::value,
                  "a slot map's ids and ordinalToSlot live in one unit; a keyed handle gates on that unit's cell");

    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> get(UnitId id, TImage image, ObjectType ot) {
        using TResultElem = ConstAsImage<TElement, TImage>;
        auto* const base = image->get(0);
        assert(base != nullptr && "bufferOf on an image without a manifest - init/load first");
        auto* indexTable = indexTableOf(base);
        const auto* dataIdx = indexTable->get(UnitKey{TDataMember::Unit::type(), TDataMember::Unit::version(), id},
                                              image->assetId(),
                                              image->fragmentId());
        if (dataIdx == nullptr) {
            return BufferOf<TElement, TRest...>::get(id, image, ot);
        }
        const auto slot = static_cast<LengthType>(dataIdx - indexTable->indices.data());
        const ImageImpl* const locking = impl::lockedBackingOf(image);
        if ((locking != nullptr ? locking->status(slot) : dataIdx->status()) != UnitStatus::Ready) {
            return Buffer<TResultElem>();
        }
        return at(impl::unitGenerationCellAt(image, slot), image, dataIdx->offset(base), ot);
    }

    // The handle over a Ready unit its caller has resolved already: `cell`
    // its generation cell, `unitAbsOff` its first byte.
    template<typename TImage>
    static Buffer<ConstAsImage<TElement, TImage>> at(const UnitGeneration* cell,
                                                     TImage image,
                                                     AbsOffType unitAbsOff,
                                                     ObjectType ot) {
        return impl::handleThroughCell<Buffer<ConstAsImage<TElement, TImage>>>(cell,
                                                                               image,
                                                                               unitAbsOff + TDataMember::offset(),
                                                                               unitAbsOff + TMapMember::offset(),
                                                                               ot);
    }
};

}  // namespace impl

// Mutable plain Buffer. No Ready entry in the chain triggers onUnitsMissing
// (insert of the newest TMember version, a no-op for an identity already
// present) and a retry - only when `effectiveTraits` carries
// traits::Mutable; otherwise an empty Buffer comes back. A refused insert
// leaves no unit, so the retry's empty Buffer is the handle tier's verdict:
// the reason (the store ceiling, an undeclared type) is the list form's.
template<typename TElement, typename TMember, typename... TRest>
inline Buffer<TElement> bufferOf(ResidentImage* image, UnitId id, FlagsType effectiveTraits) {
    auto buf = impl::BufferOf<TElement, TMember, TRest...>::get(id, image);
    if (!buf) {
        if ((effectiveTraits & traits::Mutable) == 0u) {
            return buf;
        }
        const auto* header = viewAs<ImageHeader>(image->get(0));
        const UnitKey unit{TMember::Unit::type(), header->version, id};
        static_cast<ImageImpl*>(image)->onUnitsMissing(&unit, 1u);
        return impl::BufferOf<TElement, TMember, TRest...>::get(id, image);
    }
    return buf;
}

// Read-only plain Buffer: a chain-wide miss is an empty Buffer.
template<typename TElement, typename TMember, typename... TRest>
inline Buffer<ConstAs<TElement, const ResidentImage>> bufferOf(const ResidentImage* image, UnitId id) {
    return impl::BufferOf<TElement, TMember, TRest...>::get(id, image);
}

template<typename TElement, typename TMember, typename... TRest>
Buffer<TElement> bufferOf(ResidentImage* image, UnitId id) = delete;

// Mutable slot-mapped Buffer over TPack's unit. Ensure creates the unit
// only for the NEWEST version, only when the chain yields nothing - on a
// Mutable backing every present unit is Ready, so that is a whole-chain
// miss (the fallback chain reads older blobs, it never picks a creation
// target).
// Single mutation point, so no held Index pointer is dangled by a later ensure.
template<typename TElement, typename TPack, typename... TRest>
inline Buffer<TElement> bufferOf(ResidentImage* image, UnitId id, ObjectType ot, FlagsType effectiveTraits) {
    auto buf = impl::BufferOf<TElement, TPack, TRest...>::get(id, image, ot);
    if (!buf) {
        if ((effectiveTraits & traits::Mutable) == 0u) {
            return buf;
        }
        const auto* header = viewAs<ImageHeader>(image->get(0));
        const UnitKey unit{TPack::Data::Unit::type(), header->version, id};
        static_cast<ImageImpl*>(image)->onUnitsMissing(&unit, 1u);
        return impl::BufferOf<TElement, TPack, TRest...>::get(id, image, ot);
    }
    return buf;
}

// Read-only slot-mapped Buffer.
template<typename TElement, typename TPack, typename... TRest>
inline Buffer<ConstAs<TElement, const ResidentImage>> bufferOf(const ResidentImage* image, UnitId id, ObjectType ot) {
    return impl::BufferOf<TElement, TPack, TRest...>::get(id, image, ot);
}

template<typename TElement, typename TPack, typename... TRest>
Buffer<TElement> bufferOf(ResidentImage* image, UnitId id, ObjectType ot) = delete;

}  // namespace n2io

// After ImageImpl: the gates read units through it, and its members call the gates' index-length check.
#include "n2io/Validation.h"
