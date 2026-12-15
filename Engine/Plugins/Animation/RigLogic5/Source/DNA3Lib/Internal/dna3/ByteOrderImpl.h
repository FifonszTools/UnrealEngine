// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/ByteOrderImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/ByteOrder.h"
#include "dna3/Defs.h"
#include "dna3/Types.h"

#include <n2io/ByteOrderSwap.h>
#include <n2io/TypeDefs.h>

#include <cstddef>

namespace dna3 {
namespace impl {

inline Status statusOf(n2io::ByteOrderSwapStatus status) {
    switch (status) {
    case n2io::ByteOrderSwapStatus::Ok:
        return Status::Ok;
    case n2io::ByteOrderSwapStatus::InvalidHeader:
        return Status::InvalidHeader;
    case n2io::ByteOrderSwapStatus::CorruptManifest:
        return Status::CorruptManifest;
    case n2io::ByteOrderSwapStatus::UnknownUnit:
        return Status::UnknownUnit;
    case n2io::ByteOrderSwapStatus::CorruptUnit:
        return Status::CorruptUnit;
    }
    return Status::ConversionFailed;  // unreachable; keeps -Wreturn-type quiet
}

inline n2io::SwapDirection swapDirectionTo(ByteOrder target) {
    return target == ByteOrder::Native ? n2io::SwapDirection::ToNative : n2io::SwapDirection::ToForeign;
}

// One schema of a swap: `n2io::swapUnitByteOrder<TSchema>` and
// `n2io::unitMetadataOf<TSchema>`.
struct SchemaSwap {
    n2io::ByteOrderSwapStatus (*swapUnit)(n2io::UnitType, n2io::VersionType, char*, std::size_t, n2io::SwapDirection);
    bool (*unitMetadataOf)(n2io::UnitType, n2io::VersionType, n2io::UnitMetadata*);
};

// A Unit the base schema does not declare, offered to each schema in order
// until one declares it; none declaring it is UnknownUnit, and false from
// unitMetadataOf.
class DNA3API_TYPE UnitSwapSequence final : public n2io::UnitByteOrderSwap {
public:
    DNA3API_MEMBER UnitSwapSequence(const SchemaSwap* schemas, std::size_t length);

    DNA3API_MEMBER n2io::ByteOrderSwapStatus swapUnit(n2io::UnitType type,
                                                      n2io::VersionType version,
                                                      char* unit,
                                                      std::size_t size,
                                                      n2io::SwapDirection direction) override;

    DNA3API_MEMBER bool unitMetadataOf(n2io::UnitType type, n2io::VersionType version, n2io::UnitMetadata* declaration) override;

private:
    const SchemaSwap* schemas_;
    std::size_t length_;
};

// The public `dna3::swapByteOrder` forms over the base schema with
// `undeclared` (may be null) taking every Unit it does not declare: the one
// walk the base-only and the schema-composing forms run.
DNA3API Result swapByteOrder(av::ArrayView<char> bytes, n2io::UnitByteOrderSwap* undeclared);
DNA3API Result swapByteOrder(av::ConstArrayView<char> bytes,
                             BoundedIOStream* output,
                             n2io::UnitByteOrderSwap* undeclared,
                             MemoryResource* memRes);

}  // namespace impl
}  // namespace dna3

namespace dna3 {
namespace ext {

// One Unit TSchema declares, in place, into `target` order (Native: the
// bytes arrive foreign; Foreign: they arrive native): Ok; UnknownUnit when
// TSchema does not declare (type, version); CorruptUnit when an interior
// offset escapes [unit, unit + size).
template<class TSchema>
inline Status swapUnitByteOrder(n2io::UnitType type, n2io::VersionType version, char* unit, std::size_t size, ByteOrder target) {
    return impl::statusOf(n2io::swapUnitByteOrder<TSchema>(type, version, unit, size, impl::swapDirectionTo(target)));
}

// The public `dna3::swapByteOrder` forms over the base schema composed
// with TSchemas: a Unit the base schema does not declare is swapped by the
// first schema in the pack declaring it - an extension's full schema or
// its delta, a nested extension's parent beside it - and a Unit no schema
// in the pack declares refuses UnknownUnit, nothing written, unless the
// public forms evict it. Statuses, eviction, alignment and the in-place
// form's partial-garbage caveat as the public forms'. The trailing null
// keeps the empty pack's table a real array.
template<class... TSchemas>
inline Result swapByteOrder(av::ConstArrayView<char> bytes, BoundedIOStream* output, MemoryResource* memRes = nullptr) {
    static const impl::SchemaSwap schemas[] = {{&n2io::swapUnitByteOrder<TSchemas>, &n2io::unitMetadataOf<TSchemas>}...,
                                               {nullptr, nullptr}};
    impl::UnitSwapSequence undeclared{schemas, sizeof...(TSchemas)};
    return impl::swapByteOrder(bytes, output, &undeclared, memRes);
}

template<class... TSchemas>
inline Result swapByteOrder(av::ArrayView<char> bytes) {
    static const impl::SchemaSwap schemas[] = {{&n2io::swapUnitByteOrder<TSchemas>, &n2io::unitMetadataOf<TSchemas>}...,
                                               {nullptr, nullptr}};
    impl::UnitSwapSequence undeclared{schemas, sizeof...(TSchemas)};
    return impl::swapByteOrder(bytes, &undeclared);
}

}  // namespace ext
}  // namespace dna3
