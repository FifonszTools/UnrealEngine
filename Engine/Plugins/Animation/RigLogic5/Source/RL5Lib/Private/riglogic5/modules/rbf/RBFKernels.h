// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"

#include <tdm/Types.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

struct ActiveFeatures;
struct EulerConvention;
struct RBFChunk;
struct RBFCompiledTables;
class RBFComputeUnit;
struct RBFEulerRotation;
struct RBFSolver;

// The scratch of the table builder, grown once over the solvers of a compile.
struct RBFTableScratch {
    Vector<float> rows;
    Vector<float> matrix;
    Vector<float> column;
    Vector<float> scale;
    Vector<std::size_t> permute;
    AlignedVector<float> distances;
    AlignedVector<float> chords;

    explicit RBFTableScratch(MemoryResource* memRes) :
        rows{memRes},
        matrix{memRes},
        column{memRes},
        scale{memRes},
        permute{memRes},
        distances{memRes},
        chords{memRes} {
    }
};

// The rig's rotation sequence's conversions between the rotation families over one pass's vector, chosen once at
// compile with the table: `rotations` the chunk's unit rotations into the other family, `metricRotations` a solver's
// Euler triples (`rotations`, its range of the unit's) into the metric's quaternions. Both null for a sequence the build
// left out.
struct RBFRotationConversions {
    void (*rotations)(const RBFComputeUnit& unit,
                      ConstArrayView<float> transforms,
                      const std::uint16_t* rotations,
                      std::size_t numRotations,
                      const Lane* lanes,
                      std::size_t numLanes,
                      Lane stride,
                      float* out,
                      std::size_t outStride);
    void (*metricRotations)(const EulerConvention& convention,
                            ConstArrayView<RBFEulerRotation> rotations,
                            const float* inputs,
                            float* metric,
                            std::size_t numLanes,
                            std::size_t stride);
};

// What one instruction set's TU hands the module for the rig's rotation sequence, chosen with the unit's views:
// `solve` one lane's solve of the metric's vector `metric`, taken into the metric's form in place, the pose form over the
// solver's tables (the kernel tests' entry); `evaluateLane` one lane's pass over a span of one LOD's chunks, `chunk` to `last`,
// through the pose form, `evaluateLanes` the same pass over the `vectorWidth` lanes of one vector of the stores (`lanes`) through
// the lane form, writing the participating lanes (`states`), `evaluateNarrowLanes` that pass over the `narrowWidth` lanes of the
// narrow tail vector (the 8-wide one under a 16-wide `vectorWidth`, the wide entry where `narrowWidth` is
// `vectorWidth`), each pass handed the sequence's conversions over its vector (`conversions` the pose form's wide
// vector, `laneConversions` the lane vector's, `narrowLaneConversions` the narrow tail's). The lane entries are null
// and the widths zero where the set has no lane form; `scratch` is the calling thread's part of the state's.
struct RBFKernels {
    Lane vectorWidth;  // 8 on AVX and NEON (two 4-wide registers), 16 on AVX512, 0 on SSE and the scalar set
    Lane narrowWidth;  // 8 on AVX512 and 4 on NEON (the tail), vectorWidth elsewhere, 0 without a lane form
    float* (
        *solve)(const RBFSolver& solver, const float* values, float* metric, float* weights, float* chords, float* outputWeights);
    void (*evaluateLane)(const RBFComputeUnit& unit,
                         const RBFChunk& chunk,
                         const RBFChunk& last,
                         const RBFRotationConversions& conversions,
                         float* scratch,
                         ConstArrayView<float> transforms,
                         ArrayView<float> controls,
                         Lane stride,
                         Lane lane);
    void (*evaluateLanes)(const RBFComputeUnit& unit,
                          const RBFChunk& chunk,
                          const RBFChunk& last,
                          const RBFRotationConversions& conversions,
                          float* scratch,
                          ConstArrayView<float> transforms,
                          ArrayView<float> controls,
                          Lane stride,
                          LaneRange lanes,
                          const LaneState* states);
    void (*evaluateNarrowLanes)(const RBFComputeUnit& unit,
                                const RBFChunk& chunk,
                                const RBFChunk& last,
                                const RBFRotationConversions& conversions,
                                float* scratch,
                                ConstArrayView<float> transforms,
                                ArrayView<float> controls,
                                Lane stride,
                                LaneRange lanes,
                                const LaneState* states);
    RBFRotationConversions conversions;
    RBFRotationConversions laneConversions;
    RBFRotationConversions narrowLaneConversions;
};

// The table of the instruction set `features` resolved over the rig's rotation sequence, under either floating point
// model: the RBF module has no Fast arm. The Interpolative solve amplifies a contraction's rounding beyond any derivable
// bound (the inverse kernel matrix's row sums reach 10-22 on the suite's solvers, the output weight sum is unbounded
// below under AlwaysNormalize): forgone so that the Fast model's RBF controls are the Precise model's bits.
RBFKernels rbfKernels(const ActiveFeatures& features, tdm::rot_seq sequence);

namespace rbf {

// A solver's tables, its lists those `tables` hold, into the unit's `values`: one routine, the scalar set's, whatever set
// evaluates, so that a compiled unit's bytes are the same on every set under any floating point model of the build.
void buildTables(RBFSolver* solver,
                 const RBFCompiledTables& tables,
                 const EulerConvention& convention,
                 ConstArrayView<float> targets,
                 ConstArrayView<float> scales,
                 bool automaticRadius,
                 float* values,
                 RBFTableScratch* scratch);

// One definition per instruction set in every build, each in its own TU under the Precise floating point region.
RBFKernels kernelsScalarPrecise(tdm::rot_seq sequence);
RBFKernels kernelsSSEPrecise(tdm::rot_seq sequence);
RBFKernels kernelsAVXPrecise(tdm::rot_seq sequence);
RBFKernels kernelsAVX512Precise(tdm::rot_seq sequence);
RBFKernels kernelsNEONPrecise(tdm::rot_seq sequence);

}  // namespace rbf

}  // namespace rl5
