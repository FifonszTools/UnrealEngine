// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/types/AddressSpace.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

struct ActiveFeatures;
struct ConstraintsTransform;
class ConstraintsComputeUnit;

// What one (instruction set, arm) TU hands the module, chosen by the module's features. `solve` runs the entries of the
// groups [groupBegin, groupEnd) in the unit's order over the `numLanes` lanes of `lanes`, reading and writing the Transform
// values `transforms` (the lanes `stride` apart), reading the weight controls from `controls`, the path joints'
// locals and a solved transform entry's weights built per block of up to `laneWidth` lanes in `scratch`, the
// calling thread's, of the unit's `scratchLength` floats; its range holds one group at least.
struct ConstraintsKernels {
    void (*solve)(const ConstraintsComputeUnit& unit,
                  std::uint32_t groupBegin,
                  std::uint32_t groupEnd,
                  float* transforms,
                  const float* controls,
                  Lane stride,
                  const Lane* lanes,
                  std::size_t numLanes,
                  float* scratch);
    Lane laneWidth;
};

// The table of the instruction set `features` resolved and the floating point model it asks for.
const ConstraintsKernels& constraintsKernels(const ActiveFeatures& features);

namespace constraints {

// One definition per instruction set in every build, each in its own TU under its arm's floating point region.
const ConstraintsKernels& kernelsScalarPrecise();
const ConstraintsKernels& kernelsScalarFast();
const ConstraintsKernels& kernelsSSEPrecise();
const ConstraintsKernels& kernelsSSEFast();
const ConstraintsKernels& kernelsAVXPrecise();
const ConstraintsKernels& kernelsAVXFast();
const ConstraintsKernels& kernelsAVX512Precise();
const ConstraintsKernels& kernelsAVX512Fast();
const ConstraintsKernels& kernelsNEONPrecise();
const ConstraintsKernels& kernelsNEONFast();

// One entry of group `group` with every joint it names at its neutral and the stored weights alone, built in `scratch`,
// of one lane's share of the unit's `scratchLength`, either output skipped where null: `result` receives the entry's
// solve before its post offset and `targetOffsets` (`numTargets` records) the offset of each target under which a
// transform entry's solve, its post offset applied, is the constrained joint's neutral. Compile takes the offsets it
// writes into a block from them, and a block compiled on one machine is attached on another and compared with a fresh
// compile byte for byte: so this is the scalar Precise arm alone, whatever the module's features, in every build and
// compiled with no contraction where the FP regions are on (TRIMD_PRECISE_FP_BEGIN), under the build's own flags where
// they are off.
void neutral(const ConstraintsComputeUnit& unit,
             std::uint32_t group,
             std::uint32_t entry,
             ConstraintsTransform* targetOffsets,
             ConstraintsTransform* result,
             float* scratch);

}  // namespace constraints

}  // namespace rl5
