// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/constraints/ConstraintsKernels.h"

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace constraints {

namespace {

using Entry = const ConstraintsKernels& (*)();

constexpr InstructionSets<Entry> kPreciseKernels{&constraints::kernelsScalarPrecise,
                                                 &constraints::kernelsSSEPrecise,
                                                 &constraints::kernelsAVXPrecise,
                                                 &constraints::kernelsAVX512Precise,
                                                 &constraints::kernelsNEONPrecise};
constexpr InstructionSets<Entry> kFastKernels{&constraints::kernelsScalarFast,
                                              &constraints::kernelsSSEFast,
                                              &constraints::kernelsAVXFast,
                                              &constraints::kernelsAVX512Fast,
                                              &constraints::kernelsNEONFast};

}  // namespace

}  // namespace constraints

const ConstraintsKernels& constraintsKernels(const ActiveFeatures& features) {
    return armOf(features, constraints::kPreciseKernels, constraints::kFastKernels)[features.instructionSet]();
}

}  // namespace rl5
