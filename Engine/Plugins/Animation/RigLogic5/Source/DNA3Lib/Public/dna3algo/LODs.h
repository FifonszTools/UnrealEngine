// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Defs.h"
#include "dna3algo/Types.h"

#include <dna3/Fragment.h>
#include <dna3/LODSets.h>

#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3algo {

// The span chunk `chunk` states in the standard layout of `numLODs` (N)
// LODs, a pure function of N whatever the unit type: chunk c below N states
// [0, c]; chunk N states dna3::kNoLOD (the objects no LOD uses keep their
// id); chunk N + l states [l, l] for 0 < l < N; a chunk past those is past
// the stated chunks and states dna3::kNoLOD, as dna3::LODSets::setOf reads
// it. The standard layout states no gap.
inline dna3::LODRange standardSpanOf(std::uint32_t numLODs, n2io::UnitId chunk) {
    if (chunk < numLODs) {
        return dna3::LODRange{0u, chunk};
    }
    if (chunk - numLODs < numLODs && chunk != numLODs) {
        return dna3::LODRange{chunk - numLODs, chunk - numLODs};
    }
    return dna3::kNoLOD;
}

// Writes `numLODs` (N) and the four LOD columns of `fragment`'s descriptor,
// creating the unit, in the standard layout: chunk c below 2N, and chunk 0
// where N = 0, states standardSpanOf(N, c), the gap columns written empty,
// the packed form of a pool holding none. Chunk N, the chunk of no LOD, is
// stated for every N: the objects of a rig of no LOD sit at chunk 0. It
// overwrites: whatever sets the fragment stated, it states these after the
// call; any other ranges, stating no chunk included, are written through the
// raw columns of dna3::Descriptor. Ok with `data` the chunks stated, 2N or 1
// where N = 0; NullArgument for a null `fragment`, ImmutableBacking on a
// backing that is not Mutable and InvalidTarget for N past
// dna3::kMaxNumLODs, nothing written; ResizeFailed where a column cannot be
// resized, the descriptor then partly written.
DNA3ALGO_API Result setLODRanges(dna3::Fragment* fragment, std::uint32_t numLODs);

// The one order of chunks by the LODs they state, coarsest first: whether
// chunk `aId` stating `a` orders before chunk `bId` stating `b`. A set
// reaching the higher last LOD first, then the one whose first LOD is
// higher, then the higher unit id; a set stating no LOD after every set
// stating one, among themselves by unit id alone. The gaps take no part. A
// strict weak ordering over (set, unit id) pairs.
inline bool coarser(const dna3::LODSet& a, n2io::UnitId aId, const dna3::LODSet& b, n2io::UnitId bId) {
    const bool aAny = a.span.first <= a.span.last;
    const bool bAny = b.span.first <= b.span.last;
    if (aAny != bAny) {
        return aAny;
    }
    if (aAny && a.span.last != b.span.last) {
        return a.span.last > b.span.last;
    }
    if (aAny && a.span.first != b.span.first) {
        return a.span.first > b.span.first;
    }
    return aId > bId;
}

}  // namespace dna3algo
