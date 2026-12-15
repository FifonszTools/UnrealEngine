// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/modules/rbf/RBFMetric.h"
#include "riglogic5/modules/rbf/RBFSolve.h"
#include "riglogic5/system/simd/TDM.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Ang.h>
#include <tdm/Quat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace rbf {

// A caller's pool buffer as the kernels address it at `width` floats a row: the kernel buffers and the rotation rows of a LOD.
struct ChunkScratch {
    float* inputs;
    float* metric;
    float* weights;
    float* chords;
    float* outputWeights;
    float* outputs;
    float* rotations;

    // Inlined by force: an out-of-line copy is one COMDAT across the kernel TUs of every instruction set.
    FORCE_INLINE ChunkScratch(const RBFComputeUnit& unit, float* region, std::size_t width) {
        const RBFScratchLayout layout{unit, width};
        inputs = region + layout.inputs;
        metric = region + layout.metric;
        weights = region + layout.weights;
        chords = region + layout.chords;
        outputWeights = region + layout.outputWeights;
        outputs = region + layout.outputs;
        rotations = region + layout.rotations;
    }
};

// Three Euler rows in the rig's unit, TF::size() rotations, to four quaternion rows through tdm's conversion of the
// sequence Order over the lane vector. The unit scale is one vector multiply, by one under radians.
template<typename TF, tdm::rot_seq Order>
void eulerRowsToQuaternionRows(const EulerConvention& convention, const float (&in)[4][TF::size()], float (&out)[4][TF::size()]) {
    const TF toRadians{convention.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f};
    const tdm::rad3<TF> angles{tdm::rad<TF>{toRadians * TF::fromAlignedSource(in[0])},
                               tdm::rad<TF>{toRadians * TF::fromAlignedSource(in[1])},
                               tdm::rad<TF>{toRadians * TF::fromAlignedSource(in[2])}};
    const tdm::quat<TF> q = tdm::quat<TF>::template from_euler<Order>(angles, convention.signs);
    q.x.alignedStore(out[0]);
    q.y.alignedStore(out[1]);
    q.z.alignedStore(out[2]);
    q.w.alignedStore(out[3]);
}

// Four component rows of TF::size() rotations (a rotation per lane, or a lane's rotations) converted through tdm's
// conversions of the sequence Order over the lane vector into the other family: Euler rows in the rig's unit to
// quaternion rows, quaternion rows to Euler rows in the rig's unit and a zero fourth.
template<typename TF, tdm::rot_seq Order>
void convertRows(const RBFComputeUnit& unit, const float (&in)[4][TF::size()], float (&out)[4][TF::size()]) {
    const EulerConvention& convention = unit.convention;
    if (unit.rotationType == RotationType::EulerAngles) {
        eulerRowsToQuaternionRows<TF, Order>(convention, in, out);
        return;
    }
    const tdm::quat<TF> q{TF::fromAlignedSource(in[0]),
                          TF::fromAlignedSource(in[1]),
                          TF::fromAlignedSource(in[2]),
                          TF::fromAlignedSource(in[3])};
    const TF toUnit{convention.degrees ? static_cast<float>(180.0 / tdm::pi()) : 1.0f};
    const tdm::rad3<TF> e = q.template euler<Order>(convention.signs);
    (toUnit * e[0].value).alignedStore(out[0]);
    (toUnit * e[1].value).alignedStore(out[1]);
    (toUnit * e[2].value).alignedStore(out[2]);
    TF{}.alignedStore(out[3]);
}

// The other family's components of the unit rotations `rotations[0, numRotations)` for the `numLanes` lanes of `lanes`,
// four rows each at the rotation's list index in `out`, a rotation's rows four of `outStride` floats (the region's
// row width: the lane block's, 1 for one lane): a lane block fills the vector with the lanes of one
// rotation, one lane fills it with its rotations, so neither form converts padding but the last block's.
template<typename TF, tdm::rot_seq Order>
void convertRotations(const RBFComputeUnit& unit,
                      ConstArrayView<float> transforms,
                      const std::uint16_t* rotations,
                      std::size_t numRotations,
                      const Lane* lanes,
                      std::size_t numLanes,
                      Lane stride,
                      float* out,
                      std::size_t outStride) {
    constexpr std::size_t width = TF::size();
    const Slot* slots = unit.rotationSlots.data();
    const std::size_t components = unit.rotationSpan;
    const std::size_t rotationStride = 4ul * outStride;
    alignas(TF::alignment()) float in[4][width];
    alignas(TF::alignment()) float converted[4][width];
    if (numLanes == 1ul) {
        for (std::size_t first = 0ul; first < numRotations; first += width) {
            const std::size_t block = std::min(width, numRotations - first);
            std::memset(in, 0, sizeof(in));
            for (std::size_t r = 0ul; r < block; ++r) {
                for (std::size_t c = 0ul; c < components; ++c) {
                    in[c][r] = transforms[address(static_cast<Slot>(slots[rotations[first + r]] + c), lanes[0], stride)];
                }
            }
            convertRows<TF, Order>(unit, in, converted);
            for (std::size_t r = 0ul; r < block; ++r) {
                float* dest = out + (first + r) * rotationStride;
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    dest[c * outStride] = converted[c][r];
                }
            }
        }
        return;
    }
    for (std::size_t r = 0ul; r < numRotations; ++r) {
        std::memset(in, 0, sizeof(in));
        for (std::size_t c = 0ul; c < components; ++c) {
            for (std::size_t l = 0ul; l < numLanes; ++l) {
                in[c][l] = transforms[address(static_cast<Slot>(slots[rotations[r]] + c), lanes[l], stride)];
            }
        }
        convertRows<TF, Order>(unit, in, converted);
        float* dest = out + r * rotationStride;
        for (std::size_t c = 0ul; c < 4ul; ++c) {
            for (std::size_t l = 0ul; l < numLanes; ++l) {
                dest[c * outStride + l] = converted[c][l];
            }
        }
    }
}

// The metric's quaternions of a solver's Euler rotations `eulerRotations` the unit's quaternion reads do not carry (no
// `quaternion`): their rows of `inputs` converted over the lane vector into `metric`, both lane-major with
// `numLanes` lanes and rows `stride` apart. A lane block fills the vector with the lanes of one rotation, one lane
// with its rotations.
template<typename TF, tdm::rot_seq Order>
void convertMetricRotations(const EulerConvention& convention,
                            ConstArrayView<RBFEulerRotation> eulerRotations,
                            const float* inputs,
                            float* metric,
                            std::size_t numLanes,
                            std::size_t stride) {
    constexpr std::size_t width = TF::size();
    alignas(TF::alignment()) float in[4][width];
    alignas(TF::alignment()) float out[4][width];
    const RBFEulerRotation* rotations = eulerRotations.data();
    const std::size_t numRotations = eulerRotations.size();
    if (numLanes == 1ul) {
        const RBFEulerRotation* packed[width];
        std::size_t numPacked = 0ul;
        const auto flush = [&]() {
            for (std::size_t p = numPacked; p < width; ++p) {
                in[0][p] = in[1][p] = in[2][p] = 0.0f;
            }
            eulerRowsToQuaternionRows<TF, Order>(convention, in, out);
            for (std::size_t p = 0ul; p < numPacked; ++p) {
                float* quaternion = metric + static_cast<std::size_t>(packed[p]->metricQuaternion) * 4ul;
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    quaternion[c] = out[c][p];
                }
            }
            numPacked = 0ul;
        };
        for (std::size_t r = 0ul; r < numRotations; ++r) {
            const RBFEulerRotation& rotation = rotations[r];
            if (rotation.quaternion != kNoRow) {
                continue;
            }
            for (std::size_t c = 0ul; c < 3ul; ++c) {
                in[c][numPacked] = (rotation.rows[c] == kNoRow) ? 0.0f : inputs[rotation.rows[c]];
            }
            packed[numPacked++] = &rotation;
            if (numPacked == width) {
                flush();
            }
        }
        if (numPacked != 0ul) {
            flush();
        }
        return;
    }
    for (std::size_t r = 0ul; r < numRotations; ++r) {
        const RBFEulerRotation& rotation = rotations[r];
        if (rotation.quaternion != kNoRow) {
            continue;
        }
        std::memset(in, 0, sizeof(in));
        for (std::size_t c = 0ul; c < 3ul; ++c) {
            if (rotation.rows[c] == kNoRow) {
                continue;
            }
            const float* row = inputs + static_cast<std::size_t>(rotation.rows[c]) * stride;
            for (std::size_t l = 0ul; l < numLanes; ++l) {
                in[c][l] = row[l];
            }
        }
        eulerRowsToQuaternionRows<TF, Order>(convention, in, out);
        float* quaternion = metric + static_cast<std::size_t>(rotation.metricQuaternion) * 4ul * stride;
        for (std::size_t c = 0ul; c < 4ul; ++c) {
            for (std::size_t l = 0ul; l < numLanes; ++l) {
                quaternion[c * stride + l] = out[c][l];
            }
        }
    }
}

// One lane's solve of the metric's vector `metric`, taken into the metric's form in place, through the pose form.
// Forced inline, toMetricForm too: left to clang on AArch64 they were two call levels per solver (14 cycles on
// Cortex-A57).
template<typename TFNarrow, typename TFWide>
FORCE_INLINE float*
solveOneLane(const RBFSolver& solver, const float* values, float* metric, float* weights, float* chords, float* outputWeights) {
    toMetricForm<TFWide>(solver.distanceMethod, solver.twistAxis, metric, solver.numMetrics, 1ul);
    return poseSolve<TFNarrow, TFWide>(solver, values, metric, weights, chords, outputWeights);
}

// One lane's pass over a span of one LOD's chunks, `chunk` its first and `last` its last, one chunk both: the span's
// rotations converted once through `conversions` (the table's, of the rig's sequence over the pose form's wide vector;
// a span or solver that converts nothing calls neither entry, so an unbuilt sequence's null entries are never reached),
// then each solver in turn gathers its input vector, solves it through the pose form and stores its outputs. The lane form
// (RBFLaneTileKernel.h) is the same stages over one lane vector and stays its own function: one body templated over the lane
// count measured 1-4 percent slower at 8 and 64 lanes and 6-9 percent at one lane (a body rig, AVX, pinned).
//
// A chunk of one SwingAngle solver whose four rows are joint J's quaternion, under Euler output, two poses
// writing controls c0 and c1, pose 1 scaled by multiplier m:
//
//   1. convertRotations: J's Euler angles at its three Transform slots -> the quaternion rows of the
//      state's rotation rows, J's place in chunkRotations       rotations: [qx qy qz qw]
//   2. inputs = the neutral row                                  inputs:    [0 0 0 1]
//      direct rows from Transform (none here), then the conversion's rows        [qx qy qz qw]
//   3. metric: the input's quaternion, swing form in place (toMetricForm)         [sx sy sz sw]
//   4. poseSolve: distances to the two targets, kernel weights, scales, cut-off   weights [w0 w1 pad pad]
//   5. outputs rows reset, then pose 0 adds w0 * weight, pose 1 adds w1 * weight * m
//   6. the rows published onto c0 and c1 at this lane
template<typename TFNarrow, typename TFWide>
RL5_NO_BUILTIN_MEMSET void evaluateLane(const RBFComputeUnit& unit,
                                        const RBFChunk& chunk,
                                        const RBFChunk& last,
                                        const RBFRotationConversions& conversions,
                                        float* region,
                                        ConstArrayView<float> transforms,
                                        ArrayView<float> controls,
                                        Lane stride,
                                        Lane lane) {
    const ChunkScratch scratch{unit, region, 1ul};
    const float* values = unit.values.data();
    const Slot* outputSlots = unit.outputSlots.data();
    const Slot* quaternionSlots = unit.quaternionSlots.data();
    const std::size_t rotationStride = 4ul;
    const std::uint32_t numRotations = last.rotationsFirst + last.numRotations - chunk.rotationsFirst;
    if (numRotations != 0u) {
        conversions.rotations(unit,
                              transforms,
                              unit.chunkRotations.data() + chunk.rotationsFirst,
                              numRotations,
                              &lane,
                              1ul,
                              stride,
                              scratch.rotations + chunk.rotationsFirst * rotationStride,
                              1ul);
    }
    const std::uint32_t* const solversEnd = unit.chunkSolvers.data() + last.solversFirst + last.numSolvers;
    const bool prefetch = unit.prefetch;
    const RBFRotationConversion* const conversionPool = unit.conversions.data();
    for (const std::uint32_t* index = unit.chunkSolvers.data() + chunk.solversFirst; index != solversEnd; ++index) {
        const RBFSolver& solver = unit.solvers[*index];
        // The next record's lines: its address is a load away (`chunkSolvers`), so no hardware prefetcher sees it
        // coming; the miss cost 34 cycles per solver on Cortex-A57. The toggle is a branch here, not Joints' second
        // kernel instantiation: a second table would instantiate both chunk passes twice per instruction set for one
        // predictable branch per solver.
        if (prefetch && (index + 1 != solversEnd)) {
            const auto* next = reinterpret_cast<const char*>(&unit.solvers[index[1]]);
            for (std::size_t line = 0ul; line < sizeof(RBFSolver); line += cacheLineAlignment) {
                TFWide::prefetchT0(next + line);
            }
        }
        float* inputs = scratch.inputs;
        // Whole wide vectors of the neutral row, zero past its inputs: no memmove call per solver, and the input buffer
        // is padded to the wide pose vector.
        const float* neutral = values + solver.neutralOffset;
        for (std::size_t r = 0ul; r < solver.numInputs; r += TFWide::size()) {
            TFWide::fromAlignedSource(neutral + r).alignedStore(inputs + r);
        }
        const Slot* inputSlots = unit.inputSlots.data() + solver.directFirst;
        const std::uint16_t* inputRows = unit.inputRows.data() + solver.directFirst;
        for (std::size_t i = 0ul; i < solver.numDirect; ++i) {
            inputs[inputRows[i]] = transforms[address(inputSlots[i], lane, stride)];
        }
        const RBFRotationConversion* conversion = conversionPool + solver.conversionsFirst;
        for (const RBFRotationConversion* const conversionsEnd = conversion + solver.numConversions; conversion != conversionsEnd;
             ++conversion) {
            const float* converted = scratch.rotations + conversion->entry * rotationStride;
            for (std::size_t c = 0ul; c < 4ul; ++c) {
                if (conversion->rows[c] != kNoRow) {
                    inputs[conversion->rows[c]] = converted[c];
                }
            }
        }
        float* metric = inputs;
        if (!metricIsInput(solver) && (solver.numMetrics != 0u)) {
            const ConstArrayView<RBFEulerRotation> eulerRotations = unit.eulerRotationsOf(solver);
            toMetricVector<TFWide>(solver, unit.metricRows.data() + solver.metricRowsFirst, inputs, scratch.metric, 1ul);
            if (solver.metricConversions != 0u) {
                conversions.metricRotations(unit.convention, eulerRotations, inputs, scratch.metric, 1ul, 1ul);
            }
            for (const RBFEulerRotation& rotation : eulerRotations) {
                if (rotation.quaternion == kNoRow) {
                    continue;
                }
                const Slot first = quaternionSlots[rotation.quaternion];
                float* quaternion = scratch.metric + static_cast<std::size_t>(rotation.metricQuaternion) * 4ul;
                for (std::size_t c = 0ul; c < 4ul; ++c) {
                    quaternion[c] = transforms[address(static_cast<Slot>(first + c), lane, stride)];
                }
            }
            metric = scratch.metric;
        }
        const float* result =
            solveOneLane<TFNarrow, TFWide>(solver, values, metric, scratch.weights, scratch.chords, scratch.outputWeights);
        // Vector stores, not std::fill or a scalar loop: MSVC turns either into a memset call per solver, and clang
        // turns this loop into one as well unless the function is RL5_NO_BUILTIN_MEMSET; the call's wide stores
        // stalled the pose loop's loads behind them (41 cycles per solver on Cortex-A57).
        const std::size_t numOutputs = solver.numOutputs;
        for (std::size_t i = 0ul; i < numOutputs; i += TFNarrow::size()) {
            TFNarrow{}.alignedStore(scratch.outputs + i);
        }
        const Slot* poseInputSlots = unit.poseInputSlots.data();
        const std::uint16_t* poseOutputRows = unit.poseOutputRows.data();
        const float* poseWeights = unit.poseOutputWeights.data();
        const RBFPose* poses = unit.solverPoses.data() + solver.posesFirst;
        const std::size_t numPoses = solver.numPoses;
        for (std::size_t t = 0ul; t < numPoses; ++t) {
            const RBFPose& pose = poses[t];
            float inputWeight = 1.0f;
            for (std::size_t i = pose.inputOffset; i < pose.inputOffset + pose.numInputs; ++i) {
                inputWeight *= controls[address(poseInputSlots[i], lane, stride)];
            }
            // The product order is RigLogic 4's: (pose weight * solver weight) * multipliers.
            for (std::size_t o = pose.outputOffset; o < pose.outputOffset + pose.numOutputs; ++o) {
                scratch.outputs[poseOutputRows[o]] += poseWeights[o] * result[t] * inputWeight;
            }
        }
        const std::uint16_t* outputs = unit.outputs.data() + solver.outputsFirst;
        for (std::size_t i = 0ul; i < numOutputs; ++i) {
            controls[address(outputSlots[outputs[i]], lane, stride)] = scratch.outputs[i];
        }
    }
}

}  // namespace rbf

}  // namespace rl5
