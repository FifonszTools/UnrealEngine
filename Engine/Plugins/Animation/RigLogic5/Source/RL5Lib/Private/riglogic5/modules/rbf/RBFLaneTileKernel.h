// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/modules/rbf/RBFMetric.h"
#include "riglogic5/modules/rbf/RBFOneLaneKernel.h"
#include "riglogic5/modules/rbf/RBFSolve.h"
#include "riglogic5/modules/rbf/RBFTables.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace rbf {

// The pass of RBFOneLaneKernel.h over the TF::size() lanes of one vector of the stores, the range `lanes`,
// `conversions` the table's over TF, every buffer lane-major: a store row's vector is read in place
// (`store + slot * stride + lanes.offset`, aligned as the instance's stride is whole vectors of the instruction set's
// width and the stores start on a cache line), the lanes not participating compute along and are left as they are at
// the store. Per lane the arithmetic is the pose form's in the lane form's order, so every lane is its one-lane
// evaluation to the bit.
//
// TF 8 wide at lane 8 of a 16-lane instance, lanes 8..15, lanes 12 and 13 at another LOD (states Foreign): every
// scratch row holds the eight lanes side by side, row r at [8r, 8r + 8), so a Transform row's vector is one aligned
// load at `store + slot * stride + 8` and one aligned store per row; lanes 12 and 13 compute along on whatever their
// stores hold and the final store skips them.
//
//   inputs row 0: [x8 x9 x10 x11 x12 x13 x14 x15]   outputs row 0: [o8 o9 o10 o11 .. .. o14 o15] -> c0
template<typename TF>
RL5_NO_BUILTIN_MEMSET void evaluateLanes(const RBFComputeUnit& unit,
                                         const RBFChunk& chunk,
                                         const RBFChunk& last,
                                         const RBFRotationConversions& conversions,
                                         float* region,
                                         ConstArrayView<float> transforms,
                                         ArrayView<float> controls,
                                         Lane stride,
                                         LaneRange lanes,
                                         const LaneState* states) {
    constexpr std::size_t W = TF::size();
    const ChunkScratch scratch{unit, region, unit.kernels.vectorWidth};
    const float* values = unit.values.data();
    const Slot* outputSlots = unit.outputSlots.data();
    const Slot* quaternionSlots = unit.quaternionSlots.data();
    const Lane base = lanes.offset;
    Lane vectorLanes[W];
    for (std::size_t l = 0ul; l < W; ++l) {
        vectorLanes[l] = static_cast<Lane>(base + l);
    }
    const std::size_t rotationStride = 4ul * W;
    const std::uint32_t numRotations = last.rotationsFirst + last.numRotations - chunk.rotationsFirst;
    if (numRotations != 0u) {
        conversions.rotations(unit,
                              transforms,
                              unit.chunkRotations.data() + chunk.rotationsFirst,
                              numRotations,
                              vectorLanes,
                              W,
                              stride,
                              scratch.rotations + chunk.rotationsFirst * rotationStride,
                              W);
    }
    const std::uint32_t* const solversEnd = unit.chunkSolvers.data() + last.solversFirst + last.numSolvers;
    const bool prefetch = unit.prefetch;
    for (const std::uint32_t* index = unit.chunkSolvers.data() + chunk.solversFirst; index != solversEnd; ++index) {
        const RBFSolver& solver = unit.solvers[*index];
        if (prefetch && (index + 1 != solversEnd)) {
            const auto* next = reinterpret_cast<const char*>(&unit.solvers[index[1]]);
            for (std::size_t line = 0ul; line < sizeof(RBFSolver); line += cacheLineAlignment) {
                TF::prefetchT0(next + line);
            }
        }
        float* inputs = scratch.inputs;
        const float* neutral = values + solver.neutralOffset;
        const std::size_t numInputs = solver.numInputs;
        for (std::size_t r = 0ul; r < numInputs; ++r) {
            TF{neutral[r]}.alignedStore(inputs + r * W);
        }
        const Slot* inputSlots = unit.inputSlots.data() + solver.directFirst;
        const std::uint16_t* inputRows = unit.inputRows.data() + solver.directFirst;
        for (std::size_t i = 0ul; i < solver.numDirect; ++i) {
            TF::fromAlignedSource(transforms.data() + address(inputSlots[i], base, stride))
                .alignedStore(inputs + static_cast<std::size_t>(inputRows[i]) * W);
        }
        if (solver.numConversions != 0u) {
            for (const RBFRotationConversion& conversion : unit.conversionsOf(solver)) {
                const float* converted = scratch.rotations + conversion.entry * rotationStride;
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    if (conversion.rows[c] != kNoRow) {
                        TF::fromAlignedSource(converted + c * W)
                            .alignedStore(inputs + static_cast<std::size_t>(conversion.rows[c]) * W);
                    }
                }
            }
        }
        float* metric = inputs;
        // A rotation metric without rotation rows has no metric vector and no buffer for one; its
        // input vector stands in for the empty one below.
        if (!metricIsInput(solver) && (solver.numMetrics != 0u)) {
            const std::uint16_t* metricRows = unit.metricRows.data() + solver.metricRowsFirst;
            const ConstArrayView<RBFEulerRotation> eulerRotations = unit.eulerRotationsOf(solver);
            for (std::size_t l = 0ul; l < W; ++l) {
                toMetricVector<TF>(solver, metricRows, inputs + l, scratch.metric + l, W);
            }
            if (solver.metricConversions != 0u) {
                conversions.metricRotations(unit.convention, eulerRotations, inputs, scratch.metric, W, W);
            }
            for (const RBFEulerRotation& rotation : eulerRotations) {
                if (rotation.quaternion == kNoRow) {
                    continue;
                }
                const Slot first = quaternionSlots[rotation.quaternion];
                float* quaternion = scratch.metric + static_cast<std::size_t>(rotation.metricQuaternion) * 4ul * W;
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    TF::fromAlignedSource(transforms.data() + address(static_cast<Slot>(first + c), base, stride))
                        .alignedStore(quaternion + c * W);
                }
            }
            metric = scratch.metric;
        }
        for (std::size_t l = 0ul; l < W; ++l) {
            toMetricForm<TF>(solver.distanceMethod, solver.twistAxis, metric + l, solver.numMetrics, W);
        }
        const float* result = laneSolve<TF>(solver, values, metric, scratch.weights, scratch.chords, scratch.outputWeights);
        const std::size_t numOutputs = solver.numOutputs;
        for (std::size_t i = 0ul; i < numOutputs; ++i) {
            TF{}.alignedStore(scratch.outputs + i * W);
        }
        const Slot* poseInputSlots = unit.poseInputSlots.data();
        const std::uint16_t* poseOutputRows = unit.poseOutputRows.data();
        const float* poseWeights = unit.poseOutputWeights.data();
        const RBFPose* poses = unit.solverPoses.data() + solver.posesFirst;
        const std::size_t numPoses = solver.numPoses;
        for (std::size_t t = 0ul; t < numPoses; ++t) {
            const RBFPose& pose = poses[t];
            TF inputWeight{1.0f};
            for (std::size_t i = pose.inputOffset; i < pose.inputOffset + pose.numInputs; ++i) {
                inputWeight *= TF::fromAlignedSource(controls.data() + address(poseInputSlots[i], base, stride));
            }
            // Plain float as the pose form's accumulation, so a toolset that contracts a product
            // and a sum into one rounding contracts both forms alike.
            alignas(TF::alignment()) float multipliers[W];
            inputWeight.alignedStore(multipliers);
            const float* weight = result + t * W;
            for (std::size_t o = pose.outputOffset; o < pose.outputOffset + pose.numOutputs; ++o) {
                float* row = scratch.outputs + static_cast<std::size_t>(poseOutputRows[o]) * W;
                for (std::size_t l = 0ul; l < W; ++l) {
                    row[l] += poseWeights[o] * weight[l] * multipliers[l];
                }
            }
        }
        const std::uint16_t* outputs = unit.outputs.data() + solver.outputsFirst;
        for (std::size_t i = 0ul; i < numOutputs; ++i) {
            float* row = controls.data() + address(outputSlots[outputs[i]], base, stride);
            const float* lanesOut = scratch.outputs + i * W;
            for (std::size_t l = 0ul; l < W; ++l) {
                if (states[base + l] == LaneState::Participating) {
                    row[l] = lanesOut[l];
                }
            }
        }
    }
}

// The six RL5_BUILD_WITH_*_ROTATION_ORDER toggles are the cases: the conversions of the rig's sequence over the vector
// TF, both null for a sequence the build left out.
template<typename TF>
RBFRotationConversions conversionsOf(tdm::rot_seq sequence) {
#ifdef RL5_BUILD_WITH_XYZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xyz) {
        return {&convertRotations<TF, tdm::rot_seq::xyz>, &convertMetricRotations<TF, tdm::rot_seq::xyz>};
    }
#endif  // RL5_BUILD_WITH_XYZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_XZY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::xzy) {
        return {&convertRotations<TF, tdm::rot_seq::xzy>, &convertMetricRotations<TF, tdm::rot_seq::xzy>};
    }
#endif  // RL5_BUILD_WITH_XZY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YXZ_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yxz) {
        return {&convertRotations<TF, tdm::rot_seq::yxz>, &convertMetricRotations<TF, tdm::rot_seq::yxz>};
    }
#endif  // RL5_BUILD_WITH_YXZ_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_YZX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::yzx) {
        return {&convertRotations<TF, tdm::rot_seq::yzx>, &convertMetricRotations<TF, tdm::rot_seq::yzx>};
    }
#endif  // RL5_BUILD_WITH_YZX_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZXY_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zxy) {
        return {&convertRotations<TF, tdm::rot_seq::zxy>, &convertMetricRotations<TF, tdm::rot_seq::zxy>};
    }
#endif  // RL5_BUILD_WITH_ZXY_ROTATION_ORDER
#ifdef RL5_BUILD_WITH_ZYX_ROTATION_ORDER
    if (sequence == tdm::rot_seq::zyx) {
        return {&convertRotations<TF, tdm::rot_seq::zyx>, &convertMetricRotations<TF, tdm::rot_seq::zyx>};
    }
#endif  // RL5_BUILD_WITH_ZYX_ROTATION_ORDER
#if !defined(RL5_BUILD_WITH_XYZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_XZY_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_YXZ_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_YZX_ROTATION_ORDER) &&                                \
    !defined(RL5_BUILD_WITH_ZXY_ROTATION_ORDER) && !defined(RL5_BUILD_WITH_ZYX_ROTATION_ORDER)
    RL5_UNUSED(sequence);
#endif
    return RBFRotationConversions{};
}

// An instruction set's table over its pose vectors alone (no lane form: SSE and the scalar set) or with its lane vector and the
// narrow tail vector a short vector runs as, the conversions of `sequence` over each form's vector.
template<typename TFNarrow, typename TFWide>
RBFKernels kernelsWithoutLanes(tdm::rot_seq sequence) {
    RBFKernels kernels{};
    kernels.vectorWidth = 0u;
    kernels.narrowWidth = 0u;
    kernels.buildTables = &buildTables<TFNarrow, TFWide>;
    kernels.solve = &solveOneLane<TFNarrow, TFWide>;
    kernels.evaluateLane = &evaluateLane<TFNarrow, TFWide>;
    kernels.evaluateLanes = nullptr;
    kernels.evaluateNarrowLanes = nullptr;
    kernels.conversions = conversionsOf<TFWide>(sequence);
    return kernels;
}

template<typename TFNarrow, typename TFWide, typename TFLane, typename TFNarrowLane>
RBFKernels kernelsWithLanes(tdm::rot_seq sequence) {
    RBFKernels kernels = kernelsWithoutLanes<TFNarrow, TFWide>(sequence);
    kernels.vectorWidth = static_cast<Lane>(TFLane::size());
    kernels.narrowWidth = static_cast<Lane>(TFNarrowLane::size());
    kernels.evaluateLanes = &evaluateLanes<TFLane>;
    kernels.evaluateNarrowLanes = &evaluateLanes<TFNarrowLane>;
    kernels.laneConversions = conversionsOf<TFLane>(sequence);
    kernels.narrowLaneConversions = conversionsOf<TFNarrowLane>(sequence);
    return kernels;
}

// A set's table: the lane form on the sets whose vectors tile, the lane vector the native 512-bit one where the set has
// it and the 256-bit one otherwise (NEON's the pair of its 4-wide registers), the narrow tail the TailVec; the pose
// form alone on SSE and the scalar set.
template<typename ISA, bool Lanes = LaneKernelTiles<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>::value>
struct ISAKernels {
    static RBFKernels of(tdm::rot_seq sequence) {
        using LaneVec = typename std::
            conditional<IsSynthesizedWidth<typename ISA::TF512>::value, typename ISA::TF256, typename ISA::TF512>::type;
        return kernelsWithLanes<typename ISA::TF128,
                                typename ISA::TF256,
                                LaneVec,
                                TailVec<typename ISA::TF512, typename ISA::TF256, typename ISA::TF128>>(sequence);
    }
};

template<typename ISA>
struct ISAKernels<ISA, false> {
    static RBFKernels of(tdm::rot_seq sequence) {
        return kernelsWithoutLanes<typename ISA::TF128, typename ISA::TF256>(sequence);
    }
};

}  // namespace rbf

}  // namespace rl5
