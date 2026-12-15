// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Extent.h"

#include <tdm/Types.h>

#include <cstdint>

namespace rl5 {

struct ActiveFeatures;
struct EulerConvention;
struct MLAdditiveRow;
struct MLCompiledTables;
struct MLControlRow;
struct MLEvaluation;
struct MLLayer;
struct MLNetwork;
struct MLRotationBlock;
struct MLRotationGroup;
struct MLTransformScatter;

// What one (instruction set, arm) TU hands the module for the rig's rotation sequence, chosen where a unit's views are formed:
// the loop of a dispatch's operations (`evaluateOperations`, the light kernels inlined into it), the network kernel in
// its one-lane form (`evaluateNetwork`, over one lane's column of the lane-indexed work buffer; at a stride of one
// `evaluateNetworkContiguous`) and its lane tile (`evaluateNetworkLanes`, null without one: SSE, the scalar set, where
// `vectorWidth` is 0), both reading the network's values, layers and activation parameters from its unit's `tables`
// (one argument for the three: two more went on the System V stack, 1 percent of a one-lane step's instructions),
// and the first layer's input rows at `inputs`, and walking the last layer to `rows`,
// the operation's `width`, `layOut` one matrix into the
// block layout in the kernels' value type, and the graph's per-lane arithmetic over lane ranges; the one-lane form
// prefetches its weights where `prefetch` asks and WeightsPrefetchBytes is nonzero for the set's weight vector. A
// one-lane form strides by one on a one-lane instance, whose rows are contiguous, and takes its dense walk there
// (`Strided` false: the operations' loop, the network walk, RigLogic 4's contiguous one, the rotation groups, the
// gather, the additive scatter and the weighted-sum term loop, which the compiler vectorizes only at a constant stride
// and only spelled `at = Strided ? r * laneStride : r` - a folded `r * step` fails MSVC's dependence analysis); a
// listed lane of a crowded instance takes the strided one.
// A form over a lane range writes no Foreign lane of it (`states`) into the Intermediate, Control and Transform rows,
// which another LOD's plan reads and writes; `states` is null over the step's own rows.
// The one-lane rotation form holds a scatter's groups in the lane's MLRotationBlock (`held`, the chunk's by lane),
// `rotationBlockWidth` groups a block (the table's TF256's lanes), and `flushRotations` writes what it holds; the
// lane-vector forms hold nothing. `scatterRotations` and `flushRotations` convert through the rig's sequence's bodies
// and are null for a sequence the build left out, so a unit without rotation groups never calls them.
// `scatterJoints` writes a scatter MLComputeUnit::jointMajors marks at one lane and stride 1, holding nothing; it is
// null in a table whose model may fuse a product and its sum (Fast; every table of a build without the models'
// regions), whose operations' loop takes the general path. The lane-vector form of each kernel that has a
// one-lane form is out of line (`RL5_NOINLINE`), so a one-lane call pays the prologue of its own small loop and not
// the vector form's (12 non-volatile saves on MSVC, 142 calls on an ML rig's one-lane steps). Function pointers, no
// allocation.
struct MLKernels {
    Lane vectorWidth;
    Lane narrowWidth;
    Lane rotationBlockWidth;
    FloatingPointType valueType;  // what `layOut` writes and the network kernels read: a unit's `values` hold it
    void (*layOut)(ConstArrayView<float> rowMajor, Extent dimensions, void* dest);
    void (*evaluateNetwork)(const MLNetwork& net,
                            const MLCompiledTables& tables,
                            const float* inputs,
                            float* buffer,
                            float* outputs,
                            std::uint32_t rows,
                            Lane laneStride,
                            Lane lane);
    void (*evaluateNetworkLanes)(const MLNetwork& net,
                                 const MLCompiledTables& tables,
                                 const float* inputs,
                                 float* buffer,
                                 float* outputs,
                                 std::uint32_t rows,
                                 Lane laneStride,
                                 const TiledLanes& lanes);
    void (*maskWeights)(const float* masks,
                        const Slot* slots,
                        std::uint32_t numSlots,
                        Lane laneStride,
                        LaneRange lanes,
                        float* weights);
    void (*gather)(const Slot* slots,
                   std::uint32_t numSlots,
                   const float* controls,
                   float* span,
                   Lane laneStride,
                   LaneRange lanes,
                   const float* weights);
    void (*scale)(float* outputs,
                  std::uint32_t rows,
                  Lane laneStride,
                  LaneRange lanes,
                  const float* weights,
                  const LaneState* states);
    void (*accumulate)(const float* term,
                       float sumWeight,
                       std::uint32_t rows,
                       float* span,
                       Lane laneStride,
                       LaneRange lanes,
                       const float* weights,
                       const LaneState* states);
    void (*scatterControls)(const MLControlRow* rows,
                            std::uint32_t numRows,
                            const float* outputs,
                            float* controls,
                            Lane laneStride,
                            LaneRange lanes,
                            const float* weights,
                            const LaneState* states);
    void (*scatterAdditive)(const MLAdditiveRow* rows,
                            std::uint32_t numRows,
                            const float* outputs,
                            float* transforms,
                            Lane laneStride,
                            LaneRange lanes,
                            const float* weights,
                            const LaneState* states);
    void (*scatterRotations)(const MLTransformScatter& scatter,
                             const MLRotationGroup* groups,
                             RotationType rotationType,
                             const EulerConvention& convention,
                             const float* outputs,
                             float* transforms,
                             Lane laneStride,
                             LaneRange lanes,
                             const float* weights,
                             const LaneState* states,
                             MLRotationBlock* held);
    void (*flushRotations)(MLRotationBlock* held, RotationType rotationType, const EulerConvention& convention, Lane laneStride);
    void (*scatterJoints)(const MLTransformScatter& scatter,
                          const MLRotationGroup* groups,
                          const MLAdditiveRow* rows,
                          const float* outputs,
                          float* transforms);
    void (*evaluateNetworkContiguous)(const MLNetwork& net,
                                      const MLCompiledTables& tables,
                                      const float* inputs,
                                      float* buffer,
                                      float* outputs,
                                      std::uint32_t rows);
    void (*evaluateOperations)(const MLEvaluation& e);
};

// The kernels for the features and the rig's rotation sequence: the entry of the instruction set `getActiveFeatures`
// resolved, of the arm the features ask for.
MLKernels kernelsOf(const ActiveFeatures& features, bool prefetch, tdm::rot_seq sequence);

namespace ml {

// Participating lanes of one vector from which the tile beats the one-lane network kernel run per
// lane; a vector below it is evaluated lane by lane. Measured pinned on an ML rig at LOD 0
// (riglogic5-init-baseline, "ML lane tile"): 5 of 8 (4 participating lanes run 13 percent slower
// tiled, 5 run 9 percent faster); the 16-lane value is that ratio scaled, unmeasured. The 4-lane NEON
// vector tiles only whole: on the Cortex-A57 (riglogic5-fzg, an ML face rig) a whole vector reads 0.86 /
// 0.94 / 0.91 of lane by lane at LOD 0 / 1 / 3 and one with a lane out 1.07 / 1.08 / 1.19.
inline Lane laneCrowdThreshold(Lane vectorWidth) {
    return (vectorWidth >= 16u) ? 10u : (vectorWidth >= 8u) ? 5u : 4u;
}

// One definition per instruction set in every build, each in its own TU under its arm's floating point region.
MLKernels kernelsScalarPrecise(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsSSEPrecise(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsAVXPrecise(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsAVX512Precise(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsNEONPrecise(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsScalarFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsSSEFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsAVXFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsAVX512Fast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsNEONFast(FloatingPointType type, bool prefetch, tdm::rot_seq sequence);
// The SSE set's half-float kernels, in a TU of their own, which kernelsSSE<Model> hands a HalfFloat request to; the
// Fast one exists where the build has the floating point regions.
MLKernels kernelsSSEHalfPrecise(bool prefetch, tdm::rot_seq sequence);
MLKernels kernelsSSEHalfFast(bool prefetch, tdm::rot_seq sequence);

}  // namespace ml

}  // namespace rl5
