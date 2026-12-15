// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

struct ActiveFeatures;

// Participating lanes of one vector from which the lane kernel beats the one-lane table run per
// lane; a vector below it is evaluated lane by lane. Measured pinned on a face rig (GUIToRaw) and
// an ML face rig (AnimatedMaps) at LOD 0 (riglogic5-init-baseline, "conditional table lane kernel"); 2
// of the 4-lane NEON vector as well: on the Cortex-A57 (riglogic5-fzg; GUIToRaw on two face rigs,
// AnimatedMaps on those and an ML face rig) two participating lanes read 0.75-0.83, one 1.44-1.60.
inline Lane conditionalTableLaneThreshold(Lane vectorWidth) {
    return (vectorWidth >= 16u) ? 4u : 2u;
}

// The conditional table in place on the slot-major values: the table's input i is the row
// `inputs + inputSlots[i] * laneStride`, its output o is stored into the row `outputs + outputSlots[o] * laneStride`,
// or computed and dropped where that slot is kInvalidSlot, every output starting from zero and clamped to [0, 1].
// Every (row, lane) runs the one-lane table's operations in its order (calculateForward's), so a lane's outputs are
// that table's to the bit.
//
// The vector form runs the lanes of the tiled vectors at once, each vector's outputs stored by its store form.
// `scratch` holds table.getNumOutputs() * width floats, aligned for the vectors. `lanes` is null, and `tiling` fits
// no lane count, on an instruction set that does not tile (the scalar set and SSE's 4-lane vector, measured as a
// wash in InstructionSets.h).
struct ConditionalTableKernels {
    void (*lanes)(const ConditionalTable& table,
                  const float* inputs,
                  const Slot* inputSlots,
                  float* outputs,
                  const Slot* outputSlots,
                  Lane laneStride,
                  const TiledLanes& lanes,
                  float* scratch);
    LaneTiling tiling;  // the vector and narrow lane widths: {8, 4} on AVX; fits no lane count where `lanes` is null
};

// The kernels of the instruction set `features` resolved.
ConditionalTableKernels conditionalTableKernelsOf(const ActiveFeatures& features);

namespace conditionaltable {

// One definition per instruction set in every build, each in its own TU under the Precise region; the scalar and SSE entries,
// the no-lane table, sit in the selector's TU.
ConditionalTableKernels kernelsScalarPrecise();
ConditionalTableKernels kernelsSSEPrecise();
ConditionalTableKernels kernelsAVXPrecise();
ConditionalTableKernels kernelsAVX512Precise();
ConditionalTableKernels kernelsNEONPrecise();

}  // namespace conditionaltable

// The one-lane form, the same contract for `lane` alone; `scratch` holds table.getNumOutputs() floats. Reading and
// storing in place at the lane, rather than gathering the inputs and scattering the outputs around calculateForward,
// is where the GUI-to-raw step's one-lane cost over RigLogic 4 was (riglogic5-34lh: gather + scatter 0.16 us of a
// 0.75 us frame step of a face rig on a Zen 4).
void calculateForwardLane(const ConditionalTable& table,
                          const float* inputs,
                          const Slot* inputSlots,
                          float* outputs,
                          const Slot* outputSlots,
                          Lane laneStride,
                          Lane lane,
                          float* scratch);

}  // namespace rl5
