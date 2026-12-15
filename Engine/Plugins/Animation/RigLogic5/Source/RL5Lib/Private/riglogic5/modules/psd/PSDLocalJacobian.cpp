// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/psd/OneLaneKernel.h"
#include "riglogic5/modules/psd/PSDComputeModule.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/types/AddressSpace.h"

#include <tdm/Computations.h>

#include <cstdint>

namespace rl5 {

// A net is the weight times its clamped inputs, capped at one: over each input the weight times the other inputs,
// clamped as the kernel clamps them, and zero under ClampSlope::Zero where a clamp holds the input or the cap the
// product. The cap holds a NaN product too, as the kernel caps it to one. The write list is the chunk's nets and the
// read list its positions, as declared.
Result PSDComputeModule::differentiate(const RigInstance& instance,
                                       const ComputeUnit* unit,
                                       const ComputeState* /*unused*/,
                                       std::uint32_t chunk,
                                       Lane lane,
                                       LocalJacobian* out) const {
    const auto& compiled = *static_cast<const PSDComputeUnit*>(unit);
    if (chunk >= compiled.chunks.size()) {
        return Status::Ok;
    }
    const PSDChunk& record = compiled.chunks[chunk];
    const float* controls = instance.values(AddressSpace::Control).data();
    const Lane stride = instance.laneStride();
    const bool keeps = (out->options().clampSlope == ClampSlope::Keep);
    const auto input = [&compiled, controls, lane, stride](std::uint32_t j) {
        return controls[address(compiled.inputSlots[compiled.inputIndices[j]], lane, stride)];
    };
    for (std::uint32_t n = 0u; n < record.numNets; ++n) {
        const PSDNet& net = compiled.nets[record.netsOffset + n];
        const std::uint32_t end = net.offset + net.size;
        float product = net.weight;
        for (std::uint32_t j = net.offset; j < end; ++j) {
            product *= tdm::clamp(input(j), psd::kMinValue, psd::kMaxValue);
        }
        const bool capped = !keeps && !(product <= psd::kMaxValue);
        for (std::uint32_t j = net.offset; j < end; ++j) {
            const float value = input(j);
            float others = 0.0f;
            if (!capped && (keeps || !((value < psd::kMinValue) || (psd::kMaxValue < value)))) {
                others = net.weight;
                for (std::uint32_t k = net.offset; k < end; ++k) {
                    if (k != j) {
                        others *= tdm::clamp(input(k), psd::kMinValue, psd::kMaxValue);
                    }
                }
            }
            const Result added = out->add(n, compiled.inputIndices[j], others);
            if (!added) {
                return added;
            }
        }
    }
    return Status::Ok;
}

}  // namespace rl5
