// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/LODs.h"

#include "dna3algo/Common.h"

#include <dna3/Types.h>
#include <dna3/views/Descriptor.h>

#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3algo {

namespace {

std::uint32_t standardChunksOf(std::uint32_t numLODs) {
    return numLODs == 0u ? 1u : 2u * numLODs;
}

// The gap columns emptied ahead of the spans: a resize of a later column
// leaves the values written to an earlier one in place.
bool writeStandardColumns(const dna3::Descriptor<dna3::ReadWrite>& descriptor, std::uint32_t numLODs) {
    if (!descriptor.lodGaps().resize(0u, n2io::Propagation::Off) ||
        !descriptor.lodGapOffsets().resize(0u, n2io::Propagation::Off) ||
        !descriptor.lodGapLengths().resize(0u, n2io::Propagation::Off)) {
        return false;
    }
    const std::uint32_t numChunks = standardChunksOf(numLODs);
    auto spans = descriptor.lodSpans();
    if (!spans.resize(n2io::LengthType{numChunks}, n2io::Propagation::Off)) {
        return false;
    }
    for (std::uint32_t chunk = 0u; chunk < numChunks; ++chunk) {
        spans[n2io::LengthType{chunk}] = standardSpanOf(numLODs, chunk);
    }
    return true;
}

}  // namespace

Result setLODRanges(dna3::Fragment* fragment, std::uint32_t numLODs) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    if (numLODs > dna3::kMaxNumLODs) {
        return Result{Status::InvalidTarget, 0u};
    }
    auto descriptor = fragment->descriptor();
    if (!descriptor.setNumLODs(numLODs) || !writeStandardColumns(descriptor, numLODs)) {
        return Result{Status::ResizeFailed, 0u};
    }
    return Result{Status::Ok, standardChunksOf(numLODs)};
}

}  // namespace dna3algo
