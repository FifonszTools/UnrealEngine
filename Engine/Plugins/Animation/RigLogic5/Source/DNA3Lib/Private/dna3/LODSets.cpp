// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3/LODSets.h"

#include "dna3/FragmentImpl.h"

#include "dna3/Schema.h"
#include "dna3/Types.h"
#include "dna3/views/Descriptor.h"

#include <n2io/Macros.h>
#include <n2io/Schema.h>

#include <arrayview/ArrayView.h>

#include <cstddef>
#include <cstdint>

namespace dna3 {

namespace {

template<class TElement>
av::ConstArrayView<TElement> elementsOf(const n2io::Array<TElement>& array) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto length = static_cast<std::size_t>(array.length());
    N2IO_IGNORE_USELESS_CAST_POP
    return av::ConstArrayView<TElement>{array.data(), length};
}

}  // namespace

LODSets::LODSets(const Descriptor<ReadOnly>& descriptor) {
    const format::DescriptorUnit* unit = impl::readyDescriptorOf(descriptor.image_);
    if (unit == nullptr) {
        return;
    }
    lodSpans_ = elementsOf(unit->lodSpans);
    lodGapOffsets_ = elementsOf(unit->lodGapOffsets);
    lodGapLengths_ = elementsOf(unit->lodGapLengths);
    // setOf reads lodGaps only past a non-empty lodGapLengths.
    if (lodGapLengths_.size() != 0u) {
        lodGaps_ = elementsOf(unit->lodGaps);
    }
}

}  // namespace dna3
