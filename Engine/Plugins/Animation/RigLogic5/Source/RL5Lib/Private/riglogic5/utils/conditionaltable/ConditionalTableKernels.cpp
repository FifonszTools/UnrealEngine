// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/utils/conditionaltable/ConditionalTableKernels.h"

#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/Utils.h"

namespace rl5 {

namespace conditionaltable {

ConditionalTableKernels kernelsScalarPrecise() {
    return ConditionalTableKernels{nullptr, LaneTiling{}};
}

ConditionalTableKernels kernelsSSEPrecise() {
    return ConditionalTableKernels{nullptr, LaneTiling{}};
}

namespace {

using Entry = ConditionalTableKernels (*)();

constexpr InstructionSets<Entry> kPreciseKernels{&conditionaltable::kernelsScalarPrecise,
                                                 &conditionaltable::kernelsSSEPrecise,
                                                 &conditionaltable::kernelsAVXPrecise,
                                                 &conditionaltable::kernelsAVX512Precise,
                                                 &conditionaltable::kernelsNEONPrecise};

}  // namespace

}  // namespace conditionaltable

ConditionalTableKernels conditionalTableKernelsOf(const ActiveFeatures& features) {
    return conditionaltable::kPreciseKernels[features.instructionSet]();
}

}  // namespace rl5
