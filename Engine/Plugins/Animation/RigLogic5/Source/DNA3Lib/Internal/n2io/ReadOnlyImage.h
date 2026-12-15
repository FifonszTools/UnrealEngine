// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Buffer.h"
#include "n2io/Image.h"
#include "n2io/ImageImpl.h"
#include "n2io/Macros.h"
#include "n2io/PersistentId.h"
#include "n2io/Reflection.h"
#include "n2io/Schema.h"
#include "n2io/StreamTraits.h"
#include "n2io/TypeDefs.h"
#include "n2io/Types.h"
#include "n2io/Unit.h"
#include "n2io/Utils.h"
#include "n2io/Validation.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// Wraps an externally-owned byte buffer: no allocation, no copy. Mutation
// verbs refuse by return value; the two whose base signature carries no
// verdict - non-const get() (asserts, returns nullptr) and resize(SizeType)
// (asserts, no-op) - are guards against a bypassed Mutable gate. Only the
// cached identity moves.
template<class TImageSchema>
class ReadOnlyImage : public ImageImpl {
public:
    ReadOnlyImage(DatabaseId databaseId_, AssetId assetId_, FragmentId fragmentId_, const char* data, SizeType size) :
        ImageImpl(0u),
        ptr{data},
        sz{size},
        databaseIdValue{databaseId_},
        assetIdValue{assetId_},
        fragmentIdValue{fragmentId_} {
    }

    // Copies over the same `const char*` could carry divergent identity
    // caches; always held via factory-bound ScopedPtr.
    ReadOnlyImage(const ReadOnlyImage&) = delete;
    ReadOnlyImage& operator=(const ReadOnlyImage&) = delete;
    ReadOnlyImage(ReadOnlyImage&&) = delete;
    ReadOnlyImage& operator=(ReadOnlyImage&&) = delete;
    ~ReadOnlyImage() override = default;

    SizeType size() const override {
        return sz;
    }

    char* get(AbsOffType /*offset*/) override {
        assert(false && "ReadOnlyImage::get non-const called - mutation on a read-only backing");
        return nullptr;
    }

    const char* get(AbsOffType offset) const override {
        assert(offset < sz);
        return ptr + offset;
    }

    CapturedUnit captureUnit(LengthType slot) const override {
        return impl::captureUnitOf(ptr, sz, slot);
    }

    void resize(SizeType /*newSize*/) override {
        assert(false && "ReadOnlyImage::resize - mutation on a read-only backing");
    }

    bool reserve(SizeType /*capacity*/) override {
        return false;
    }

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

    // Writes the bytes verbatim: the caller's bytes must already carry a
    // valid ImageHeader::manifestHash; no rebuild path. False with nothing
    // written on an image holding no manifest.
    template<class TStream>
    bool save(TStream* stream) {
        if (!validation::hasValidIndexLength(this)) {
            return false;
        }
        const auto imageSize = static_cast<std::size_t>(size());
        return StreamTraits<TStream>::write(*stream, static_cast<const ReadOnlyImage*>(this)->get(0), imageSize);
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

    void dirty(AbsOffType /*someOffset*/) override {
    }

    // The bytes never shift, so no handle ever invalidates.
    std::uint64_t generation() const override {
        return 0u;
    }

    const std::uint64_t* generationCell() const override {
        return nullptr;
    }

    const UnitGeneration* unitGenerationCell(AbsOffType /*offset*/) const override {
        return nullptr;
    }

    void nextUnitGenerations(AbsOffType /*from*/, AbsOffType /*to*/) override {
    }

    void nextGeneration() override {
    }

    void enterScope() override {
    }

    void leaveScope() override {
    }

    const UnitGeneration* unitGenerationCellAt(LengthType /*slot*/) const override {
        return nullptr;
    }

    // Caller-owned bytes cannot be evicted: present = Ready (a persisted
    // runtime Pending bit is disregarded, as load strips it), absent =
    // Discarded; the Discarded flag is never stored on the IndexTable bytes.
    UnitStatus status(UnitType type, VersionType version, UnitId id) const override {
        return entryOf(type, version, id) == nullptr ? UnitStatus::Discarded : UnitStatus::Ready;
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

    AbsOffType streamOffset(LengthType slot) const override {
        return impl::captureUnitOf(ptr, sz, slot).offset;
    }

    FlagsType traits() const override {
        return 0u;
    }

    // Always resident.
    FetchStatus fetch(const ImageFilter* /*filter*/, ReadCallback /*cb*/, void* /*userData*/, CancelToken /*token*/) override {
        return FetchStatus::Ready;
    }

    std::size_t evict(const ImageFilter* /*filter*/) override {
        return 0u;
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

    void setDatabaseId(DatabaseId value) override {
        databaseIdValue = value;
    }

    void setAssetId(AssetId value) override {
        assetIdValue = value;
    }

    void setFragmentId(FragmentId value) override {
        fragmentIdValue = value;
    }

private:
    // The entry of a coordinate of this image's partition; null when the
    // table holds none.
    const Index* entryOf(UnitType type, VersionType version, UnitId id) const {
        // The load paths gate isValidHeader + isValidIndexTable before
        // constructing; an undersized buffer here is a caller defect.
        assert(sz >= sizeOf<ImageHeader>() + sizeOf<IndexTable>() &&
               "ReadOnlyImage: a coordinate asked of an uninitialized image");
        return indexTableOf(this)->get(UnitKey{type, version, id}, assetIdValue, fragmentIdValue);
    }

    const char* ptr;
    SizeType sz;
    DatabaseId databaseIdValue;
    AssetId assetIdValue;
    FragmentId fragmentIdValue;
};

}  // namespace n2io
