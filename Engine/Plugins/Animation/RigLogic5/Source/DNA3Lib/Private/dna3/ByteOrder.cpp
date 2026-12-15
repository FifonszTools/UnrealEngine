// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// Every dna3 wire leaf (tdm composites included) is Reflect-visible, so
// n2io's default swapper covers the whole schema; this TU contributes only
// the undeclared-unit hand-off and the public call shapes.

#include "dna3/ByteOrder.h"

#include "dna3/ByteOrderImpl.h"
#include "dna3/Schema.h"
#include "dna3/SchemaTypeList.h"

#include <n2io/ByteOrderSwap.h>
#include <n2io/Macros.h>
#include <n2io/StreamTraits.h>

#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3 {

namespace {

using Schema = dna3::format::DNASchema;

Result swapImage(char* bytes, std::size_t size, n2io::UnitByteOrderSwap* undeclared) {
    const auto swapped = n2io::swapImageByteOrder<Schema>(bytes, size, undeclared);
    if (swapped.status != n2io::ByteOrderSwapStatus::Ok) {
        return {impl::statusOf(swapped.status), 0u};
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    return {Status::Ok, static_cast<n2io::SizeType>(swapped.size)};
    N2IO_IGNORE_USELESS_CAST_POP
}

}  // namespace

namespace impl {

UnitSwapSequence::UnitSwapSequence(const SchemaSwap* schemas, std::size_t length) :
    schemas_{schemas},
    length_{length} {
}

n2io::ByteOrderSwapStatus UnitSwapSequence::swapUnit(n2io::UnitType type,
                                                     n2io::VersionType version,
                                                     char* unit,
                                                     std::size_t size,
                                                     n2io::SwapDirection direction) {
    for (std::size_t i = 0; i < length_; ++i) {
        const auto status = schemas_[i].swapUnit(type, version, unit, size, direction);
        if (status != n2io::ByteOrderSwapStatus::UnknownUnit) {
            return status;
        }
    }
    return n2io::ByteOrderSwapStatus::UnknownUnit;
}

bool UnitSwapSequence::unitMetadataOf(n2io::UnitType type, n2io::VersionType version, n2io::UnitMetadata* declaration) {
    for (std::size_t i = 0; i < length_; ++i) {
        if (schemas_[i].unitMetadataOf(type, version, declaration)) {
            return true;
        }
    }
    return false;
}

Result swapByteOrder(av::ArrayView<char> bytes, n2io::UnitByteOrderSwap* undeclared) {
    return swapImage(bytes.data(), bytes.size(), undeclared);
}

Result swapByteOrder(av::ConstArrayView<char> bytes,
                     BoundedIOStream* output,
                     n2io::UnitByteOrderSwap* undeclared,
                     MemoryResource* memRes) {
    if (output == nullptr) {
        return {Status::NullArgument, 0u};
    }
    pma::Vector<char, format::ImageAllocator> image{bytes.begin(), bytes.end(), format::ImageAllocator{memRes}};
    const auto swapped = swapImage(image.data(), image.size(), undeclared);
    if (!swapped) {
        return swapped;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto written = static_cast<std::size_t>(swapped.data);
    N2IO_IGNORE_USELESS_CAST_POP
    if (written != 0u && !n2io::StreamTraits<BoundedIOStream>::write(*output, image.data(), written)) {
        return {Status::SaveFailed, 0u};
    }
    return swapped;
}

}  // namespace impl

ByteOrder detectByteOrder(av::ConstArrayView<char> bytes) {
    switch (n2io::detectImageByteOrder(bytes.data(), bytes.size())) {
    case n2io::HeaderStatus::Valid:
        return ByteOrder::Native;
    case n2io::HeaderStatus::EndianMismatch:
        return ByteOrder::Foreign;
    case n2io::HeaderStatus::Invalid:
        break;
    }
    return ByteOrder::Invalid;
}

Result swapByteOrder(av::ArrayView<char> bytes) {
    return impl::swapByteOrder(bytes, nullptr);
}

Result swapByteOrder(av::ConstArrayView<char> bytes, BoundedIOStream* output, MemoryResource* memRes) {
    return impl::swapByteOrder(bytes, output, nullptr, memRes);
}

}  // namespace dna3
