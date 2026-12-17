// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Column resolution over the sparse delta matrices - delta block rows and
// RBF solver driver rows - and the family walks over a row table's tags, a
// transform scatter's rows included, shared by the unit / coordinate-system
// conversions and the semantic validation.
//
// A block's rows and columns are resolved per block, on the chunk at hand.
//
// A solver's driver rows are (jointIds[r], attributes[r]) with its rbfPoseIds
// as the columns, all on the solver's own chunk.

#include "dna3algo/Common.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DeltaGroups.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/RBFSolvers.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {
namespace impl {

inline bool anyRowOf(n2io::Buffer<const dna3::JointAttribute> attributes, std::uint32_t family) {
    const auto numRows = attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (familyHolds(family, attributes[row])) {
            return true;
        }
    }
    return false;
}

// Whether `check` (bool(const n2io::Proxy<const dna3::MLTransformScatter>&))
// passes a transform scatter op of the chunks.
template<class TCheck>
bool anyTransformScatter(const dna3::Fragment& fragment, const pma::Vector<std::uint32_t>& chunkIds, TCheck check) {
    for (const auto chunk : chunkIds) {
        const auto scatters = fragment.mlTransformScatters(chunk).transformScatters();
        const auto numScatters = scatters.length();
        for (n2io::LengthType s = 0; s < numScatters; ++s) {
            if (check(scatters[s])) {
                return true;
            }
        }
    }
    return false;
}

// Whether a transform scatter op of the chunks that `admits` passes (a
// check) writes a row of `family`.
template<class TAdmits>
bool anyScatterRowOf(const dna3::Fragment& fragment,
                     const pma::Vector<std::uint32_t>& chunkIds,
                     std::uint32_t family,
                     TAdmits admits) {
    return anyTransformScatter(fragment, chunkIds, [family, &admits](const n2io::Proxy<const dna3::MLTransformScatter>& scatter) {
        return admits(scatter) && anyRowOf(scatter.outputAttributes(), family);
    });
}

inline bool anyScatterRowOf(const dna3::Fragment& fragment, const pma::Vector<std::uint32_t>& chunkIds, std::uint32_t family) {
    return anyScatterRowOf(fragment, chunkIds, family, [](const n2io::Proxy<const dna3::MLTransformScatter>&) { return true; });
}

// One joint's rotation rows in one table are one family: a Euler row
// beside a quaternion row (either order) is the mixed family validation
// reports.
inline bool mixesRotationFamilies(std::uint32_t slotsSeen, std::uint32_t family) {
    return (family == kEulerFamily && (slotsSeen & familySlots(kQuaternionFamily)) != 0u) ||
           (family == kQuaternionFamily && (slotsSeen & familySlots(kEulerFamily)) != 0u);
}

// The slot of a block's group in the delta group table; n2io::kInvalidSlot
// for a block naming no group it holds (the reference finding's subject).
inline n2io::LengthType groupSlotOf(const dna3::Fragment& fragment, const n2io::Proxy<const dna3::DeltaBlock>& block) {
    return fragment.deltaGroups().ids().slot(block.deltaGroupId());
}

// The first column of `controls` naming what column `k` names: `k` itself
// unless an earlier column repeats it. Read through the resolved ids: the
// handle tests its data cache on every index.
inline n2io::LengthType firstNamingOf(n2io::Buffer<const n2io::PersistentId> controls, n2io::LengthType k) {
    const n2io::PersistentId* ids = controls.data();
    const n2io::PersistentId named = ids[k];
    if (named == n2io::PersistentId{}) {
        return k;
    }
    for (n2io::LengthType earlier = 0; earlier < k; ++earlier) {
        // The ordinal half alone in the loop: a fragment's controls share the high half (measured: high first doubles the loop).
        if (ids[earlier].lo != named.lo) {
            continue;
        }
        if (ids[earlier].hi == named.hi) {
            return earlier;
        }
    }
    return k;
}

// A block is numRows jointIds x numRows attributes with a numRows *
// numColumns delta matrix - a conversion that skipped a malformed block
// would publish the new convention over unconverted rows - and its rows are
// those of a group of the table: a block holding no row is checked by its
// shape alone, whatever group it names.
inline bool deltaBlockShapesValid(const dna3::Fragment& fragment, const n2io::Proxy<const dna3::DeltaBlock>& block) {
    const auto numRows = block.attributes().length();
    return block.jointIds().length() == numRows && block.deltas().length() == numRows * block.controlIds().length() &&
           (numRows == 0u || groupSlotOf(fragment, block) != n2io::kInvalidSlot);
}

inline bool deltaBlockShapesValid(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const auto residentIds = chunkIds(fragment, alloc);
    for (const auto chunk : residentIds) {
        const auto blocks = fragment.deltaBlocks(chunk).blocks();
        const auto numBlocks = blocks.length();
        for (n2io::LengthType b = 0; b < numBlocks; ++b) {
            if (!deltaBlockShapesValid(fragment, blocks[b])) {
                return false;
            }
        }
    }
    return true;
}

// Row `index` of a nested column, empty past the authored outer length.
template<typename T>
n2io::Buffer<const T> rowOf(n2io::Buffer<n2io::Buffer<const T>> column, n2io::LengthType index) {
    return index < column.length() ? column[index] : n2io::Buffer<const T>{};
}

// A solver holding rows and poses beside absent deltas states no driver
// values: a definition of the solver, valid, which no evaluator reads and
// whose matrix no walk visits.
inline bool withoutDeltas(n2io::LengthType numRows, n2io::LengthType numPoses, n2io::LengthType numCells) {
    return numCells == 0u && numRows != 0u && numPoses != 0u;
}

// Every per-solver column of one chunk's table is parallel to the solver
// ids - a diverged table (a row past the ids is one no walk by ids reaches)
// fails the UnitLayout gate, which no conversion runs - and every solver's
// rows are one jointIds entry per attributes entry and rows * numPoses
// delta cells or none (withoutDeltas): a conversion that skipped a
// malformed solver would publish the new convention over unconverted rows.
inline bool parallelToIds(n2io::LengthType columnLength, n2io::LengthType numIds) {
    return columnLength == numIds;
}

inline bool driverRowShapesValid(const dna3::RBFSolvers<dna3::ReadOnly>& solvers) {
    const auto numSolvers = solvers.ids().length();
    if (!parallelToIds(solvers.jointIds().length(), numSolvers) || !parallelToIds(solvers.attributes().length(), numSolvers) ||
        !parallelToIds(solvers.rbfPoseIds().length(), numSolvers) || !parallelToIds(solvers.deltas().length(), numSolvers)) {
        return false;
    }
    for (n2io::LengthType s = 0; s < numSolvers; ++s) {
        const auto numRows = rowOf(solvers.attributes(), s).length();
        const auto numPoses = rowOf(solvers.rbfPoseIds(), s).length();
        const auto numCells = rowOf(solvers.deltas(), s).length();
        if (rowOf(solvers.jointIds(), s).length() != numRows ||
            (numCells != numRows * numPoses && !withoutDeltas(numRows, numPoses, numCells))) {
            return false;
        }
    }
    return true;
}

inline bool driverRowShapesValid(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const auto residentIds = chunkIds(fragment, alloc);
    for (const auto chunk : residentIds) {
        if (!driverRowShapesValid(fragment.rbfSolvers(chunk))) {
            return false;
        }
    }
    return true;
}

}  // namespace impl
}  // namespace dna3algo
