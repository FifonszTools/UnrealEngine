// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/psd/OneLaneKernel.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace psd {

// Participating lanes of one vector from which the lane kernel beats the one-lane products run per
// lane; a vector below it is evaluated lane by lane. Pinned on a face rig at LOD 0, 8 lanes: two participating
// lanes read 0.67 of the lane-by-lane time, one is unmeasured; 4 of 16 is scaled, unmeasured
// (riglogic5-init-baseline, "PSD across lanes"). 2 of the 4-lane NEON vector as well: on the
// Cortex-A57 (riglogic5-fzg, two face rigs) two participating lanes read 0.72-0.74, one 1.37-1.42.
inline Lane laneThreshold(Lane vectorWidth) {
    return (vectorWidth >= 16u) ? 4u : 2u;
}

// The chunk's nets over the lanes of whole vectors at once, in place on the Control store: the chunk's
// inputs clamped into `scratch` (one vector per position, aligned for the vectors), each net stored to its slot on
// the vector's lanes by the vector's store form. The clamp is the masked form of `std::max(v, 0)` then
// `std::min(v, 1)` (a NaN passes both, as it passes the comparisons), the cap of `(p < 1) ? p : 1` (a NaN caps to
// one, as `std::min(1, p)` does).
// The chunk's nets over one vector's clamped inputs in `scratch`: each product capped and stored to its slot on the
// vector's lanes, the participating lanes alone where `Participating` (the Masked store form) and the lanes whose
// `lanes` mask is set blended over the others' values otherwise. The choice is the vector's, made once outside the
// nets. `nets`, `inputIndices` and `outputSlots` are the unit's.
template<typename TFVec, bool Participating>
static FORCE_INLINE void storeNets(const PSDNet* nets,
                                   const std::uint16_t* inputIndices,
                                   const Slot* outputSlots,
                                   const PSDChunk& chunk,
                                   float* controls,
                                   Lane laneStride,
                                   Lane laneOffset,
                                   const float* scratch,
                                   const TFVec& lanes) {
    constexpr std::size_t w = TFVec::size();
    const std::uint32_t end = chunk.netsOffset + chunk.numNets;
    const TFVec one{kMaxValue};
    const auto bits = trimd::convert<trimd::Mask<TFVec::size(), typename TFVec::meta>>(lanes);
    for (std::uint32_t n = chunk.netsOffset; n < end; ++n) {
        const PSDNet& net = nets[n];
        TFVec product{net.weight};
        for (std::uint32_t j = net.offset; j < net.offset + net.size; ++j) {
            product *= TFVec::fromAlignedSource(scratch + static_cast<std::size_t>(inputIndices[j]) * w);
        }
        const TFVec below = (product < one);
        product = (product & below) | trimd::andnot(below, one);
        float* dest = controls + static_cast<std::size_t>(outputSlots[n]) * laneStride + laneOffset;
        if (Participating) {
            product.alignedStore(dest, bits);
        } else {
            ((product & lanes) | trimd::andnot(lanes, TFVec::fromAlignedSource(dest))).alignedStore(dest);
        }
    }
}

template<typename TFVec>
RL5_NOINLINE void evaluateLanes(const PSDComputeUnit& unit,
                                const PSDChunk& chunk,
                                float* controls,
                                Lane laneStride,
                                ConstArrayView<Lane> vectorOffsets,
                                const float* mask,
                                const StoreForm* forms,
                                float* scratch) {
    constexpr std::size_t w = TFVec::size();
    const PSDNet* nets = unit.nets.data();
    const std::uint16_t* inputIndices = unit.inputIndices.data();
    const Slot* inputSlots = unit.inputSlots.data();
    const Slot* outputSlots = unit.outputSlots.data();
    const std::uint32_t numInputs = chunk.numInputs;
    const TFVec zero{};
    const TFVec one{kMaxValue};
    for (const Lane laneOffset : vectorOffsets) {
        for (std::uint32_t p = 0u; p < numInputs; ++p) {
            TFVec value = TFVec::fromAlignedSource(controls + static_cast<std::size_t>(inputSlots[p]) * laneStride + laneOffset);
            value = trimd::andnot(value < zero, value);
            const TFVec above = (value > one);
            value = (one & above) | trimd::andnot(above, value);
            value.alignedStore(scratch + p * w);
        }
        const TFVec lanes = TFVec::fromAlignedSource(mask + laneOffset);
        if (forms[laneOffset] == StoreForm::Masked) {
            storeNets<TFVec, true>(nets, inputIndices, outputSlots, chunk, controls, laneStride, laneOffset, scratch, lanes);
        } else {
            storeNets<TFVec, false>(nets, inputIndices, outputSlots, chunk, controls, laneStride, laneOffset, scratch, lanes);
        }
    }
}

template<typename TFVec, typename TNarrow>
void evaluateVectors(const PSDComputeUnit& unit,
                     const PSDChunk& chunk,
                     float* controls,
                     Lane laneStride,
                     const TiledLanes& lanes,
                     float* scratch) {
    evaluateLanes<TFVec>(unit, chunk, controls, laneStride, lanes.vectorOffsets, lanes.mask, lanes.forms, scratch);
    if (lanes.narrowOffset != kNoLane) {
        evaluateLanes<TNarrow>(unit,
                               chunk,
                               controls,
                               laneStride,
                               ConstArrayView<Lane>{&lanes.narrowOffset, 1ul},
                               lanes.mask,
                               lanes.forms,
                               scratch);
    }
}

// The module's lane kernel for one instruction set, chosen once: `lanes` over the tiled vectors and
// the narrow one, null where the set has none, `vectorWidth` and `narrowWidth` its vectors' lanes, zero with it.
struct Kernels {
    void (*lanes)(const PSDComputeUnit& unit,
                  const PSDChunk& chunk,
                  float* controls,
                  Lane laneStride,
                  const TiledLanes& lanes,
                  float* scratch);
    Lane vectorWidth;
    Lane narrowWidth;
};

// One instruction set's kernel over its vectors, the narrow one the tail short of a wide vector runs as.
template<typename TFVec, typename TNarrow>
Kernels kernelsWith() {
    return Kernels{&evaluateVectors<TFVec, TNarrow>, static_cast<Lane>(TFVec::size()), static_cast<Lane>(TNarrow::size())};
}

// A set's kernel over its WidestNativeVec and TailVec.
template<typename ISA>
struct ISAKernels {
    static Kernels of() {
        return kernelsWith<WidestNativeVec<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>,
                           TailVec<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>>();
    }
};

// One definition per instruction set in every build, the scalar and SSE entries the no-lane table in the module's TU, the others
// each in a TU of their own; no arm in the names, the module's products stay a plain TU's.
Kernels kernelsScalar();
Kernels kernelsSSE();
Kernels kernelsAVX();
Kernels kernelsAVX512();
Kernels kernelsNEON();

}  // namespace psd

}  // namespace rl5
