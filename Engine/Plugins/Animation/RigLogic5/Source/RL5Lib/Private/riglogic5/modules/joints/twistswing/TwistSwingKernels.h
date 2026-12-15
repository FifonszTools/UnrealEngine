// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/types/AddressSpace.h"

#include <tdm/Types.h>

#include <cstddef>

namespace rl5 {

struct ActiveFeatures;
struct TwistSwingChunk;
class TwistComputeUnit;
class SwingComputeUnit;

// What one (instruction set, arm) TU hands the module for the rig's rotation family and sequence, chosen for a unit
// where its views are made: the twist and the swing law over one chunk's entries for the `numLanes` lanes of `lanes`, read from
// and composed onto the Transform store `transforms`, the lanes `stride` apart. Both null for an Euler rig of a sequence the
// build left out.
struct TwistSwingKernels {
    void (*twist)(const TwistComputeUnit& unit,
                  const TwistSwingChunk& chunk,
                  float* transforms,
                  Lane stride,
                  const Lane* lanes,
                  std::size_t numLanes);
    void (*swing)(const SwingComputeUnit& unit,
                  const TwistSwingChunk& chunk,
                  float* transforms,
                  Lane stride,
                  const Lane* lanes,
                  std::size_t numLanes);
};

// The table of the instruction set `features` resolved and the floating point model it asks for, over the rotation
// family the Transform space holds and, under Euler angles, the rig's sequence.
TwistSwingKernels twistSwingKernels(const ActiveFeatures& features, RotationType rotationType, tdm::rot_seq sequence);

namespace twistswing {

// One definition per instruction set in every build, each in its own TU under its arm's floating point region.
TwistSwingKernels kernelsScalarPrecise(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsScalarFast(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsSSEPrecise(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsSSEFast(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsAVXPrecise(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsAVXFast(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsAVX512Precise(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsAVX512Fast(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsNEONPrecise(RotationType rotationType, tdm::rot_seq sequence);
TwistSwingKernels kernelsNEONFast(RotationType rotationType, tdm::rot_seq sequence);

}  // namespace twistswing

}  // namespace rl5
