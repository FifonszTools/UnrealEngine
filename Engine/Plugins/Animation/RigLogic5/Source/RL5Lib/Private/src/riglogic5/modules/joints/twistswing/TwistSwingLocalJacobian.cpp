// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingLocalJacobian.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeModule.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/types/AddressSpace.h"

#include <cstdint>

namespace rl5 {

TwistSwingLocalJacobian::TwistSwingLocalJacobian(const twistswing::JacobianKernels& kernels_, MemoryResource* memRes) :
    LocalJacobian{memRes},
    kernels(kernels_) {
}

TwistSwingLocalJacobian::~TwistSwingLocalJacobian() = default;

namespace {

Result differentiateChunk(const twistswing::JacobianKernels& kernels,
                          const TwistComputeUnit& unit,
                          const TwistSwingChunk& chunk,
                          const float* transforms,
                          Lane stride,
                          Lane lane,
                          LocalJacobian* out) {
    return kernels.twist(unit, chunk, transforms, stride, lane, out);
}

Result differentiateChunk(const twistswing::JacobianKernels& kernels,
                          const SwingComputeUnit& unit,
                          const TwistSwingChunk& chunk,
                          const float* transforms,
                          Lane stride,
                          Lane lane,
                          LocalJacobian* out) {
    return kernels.swing(unit, chunk, transforms, stride, lane, out);
}

// The driver is read as the lane holds it: the plan runs the chunk after every other step writing it.
template<class TUnit>
Result
differentiateUnit(const RigInstance& instance, const ComputeUnit* unit, std::uint32_t chunk, Lane lane, LocalJacobian* out) {
    const auto& compiled = *static_cast<const TUnit*>(unit);
    // A Prepare chunk writes no slot.
    if ((chunk == 0u) || (chunk >= compiled.numChunks())) {
        return Status::Ok;
    }
    return differentiateChunk(static_cast<const TwistSwingLocalJacobian*>(out)->kernels,
                              compiled,
                              compiled.entriesOf(chunk, chunk + 1u),
                              instance.values(AddressSpace::Transform).data(),
                              instance.laneStride(),
                              lane,
                              out);
}

}  // namespace

template<>
Result TwistSwingComputeModule<TwistComputeUnit>::differentiate(const RigInstance& instance,
                                                                const ComputeUnit* unit,
                                                                const ComputeState* /*unused*/,
                                                                std::uint32_t chunk,
                                                                Lane lane,
                                                                LocalJacobian* out) const {
    return differentiateUnit<TwistComputeUnit>(instance, unit, chunk, lane, out);
}

template<>
Result TwistSwingComputeModule<SwingComputeUnit>::differentiate(const RigInstance& instance,
                                                                const ComputeUnit* unit,
                                                                const ComputeState* /*unused*/,
                                                                std::uint32_t chunk,
                                                                Lane lane,
                                                                LocalJacobian* out) const {
    return differentiateUnit<SwingComputeUnit>(instance, unit, chunk, lane, out);
}

}  // namespace rl5
