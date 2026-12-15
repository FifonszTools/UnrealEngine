// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace twistswing {

namespace {

using Entry = TwistSwingKernels (*)(RotationType, tdm::rot_seq);

constexpr InstructionSets<Entry> kPreciseKernels{&twistswing::kernelsScalarPrecise,
                                                 &twistswing::kernelsSSEPrecise,
                                                 &twistswing::kernelsAVXPrecise,
                                                 &twistswing::kernelsAVX512Precise,
                                                 &twistswing::kernelsNEONPrecise};
constexpr InstructionSets<Entry> kFastKernels{&twistswing::kernelsScalarFast,
                                              &twistswing::kernelsSSEFast,
                                              &twistswing::kernelsAVXFast,
                                              &twistswing::kernelsAVX512Fast,
                                              &twistswing::kernelsNEONFast};

}  // namespace

}  // namespace twistswing

TwistSwingKernels twistSwingKernels(const ActiveFeatures& features, RotationType rotationType, tdm::rot_seq sequence) {
    return armOf(features, twistswing::kPreciseKernels, twistswing::kFastKernels)[features.instructionSet](rotationType,
                                                                                                           sequence);
}

}  // namespace rl5
