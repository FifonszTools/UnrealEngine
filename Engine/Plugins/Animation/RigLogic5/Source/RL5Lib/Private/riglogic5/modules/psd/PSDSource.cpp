// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/psd/PSDSource.h"

#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace rl5 {

PSDSource::PSDSource(MemoryResource* memRes) :
    nets{memRes},
    outputs{memRes},
    inputs{memRes},
    netsAt{memRes},
    netsAtOffsets{memRes} {
}

Result PSDSource::read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
    constexpr std::size_t kCeiling = std::numeric_limits<std::uint16_t>::max();
    const dna3::LODSet own = resident.setOf(unit);
    if (!holdsALOD(own)) {
        return Status::Ok;
    }
    MemoryResource* memRes = nets.get_allocator().getMemoryResource();
    const auto view = fragment.psdControls(unit);
    const auto ids = view.ids();
    const auto inputControlIds = view.inputControlIds();
    const auto multipliers = view.multipliers();
    if (ids.length() > kCeiling) {
        return Status::ModuleRefused;
    }
    const auto numControls = static_cast<std::uint16_t>(ids.length());
    if ((inputControlIds.length() < numControls) || (multipliers.length() < numControls)) {
        return Status::ModuleRefused;
    }
    // The positions, one per listed input, summed from the lists' lengths before any is taken: each length passes
    // asLength, so no sum wraps 64 bits (at most 65535 terms of 32 bits); lists that alias in an image no layout gate
    // passed are refused only where their sum passes 32 bits.
    std::uint64_t numPositions = 0u;
    for (n2io::LengthType s = 0u; s < numControls; ++s) {
        std::uint32_t listed = 0u;
        if ((multipliers[s].length() < inputControlIds[s].length()) || !asLength(inputControlIds[s].length(), &listed)) {
            return Status::ModuleRefused;
        }
        numPositions += listed;
    }
    std::uint32_t positionsLength = 0u;
    if (!asLength(numPositions, &positionsLength)) {
        return Status::ModuleRefused;
    }
    inputs.trackBehaviorInputs(fragment, resident, unit);
    Vector<Vector<std::uint16_t>> buckets{memRes};
    buckets.resize(static_cast<std::uint32_t>(lodsThrough(spanOf(own)).length()));
    for (std::uint16_t s = 0u; s < numControls; ++s) {
        const auto controls = inputControlIds[s];
        const auto factors = multipliers[s];
        const n2io::LengthType numInputs = controls.length();
        PSDNet net{static_cast<std::uint32_t>(inputs.positions.size()),
                   static_cast<std::uint32_t>(numInputs),
                   (numInputs == 0u) ? 0.0f : 1.0f};
        for (n2io::LengthType i = 0u; i < numInputs; ++i) {
            inputs.add(controls[i]);
            if (inputs.objects.size() > kCeiling) {
                return Status::ModuleRefused;
            }
            // RigLogic 4's fold order: the weight seeded at one, multiplied in row order; PSD parity is bit-exact.
            net.weight *= factors[i];
        }
        nets.push_back(net);
        outputs.push_back(ids[s]);
        for (auto& bucket : buckets) {
            bucket.push_back(s);
        }
    }
    netsAtOffsets.push_back(0u);
    for (const auto& bucket : buckets) {
        netsAt.insert(netsAt.end(), bucket.begin(), bucket.end());
        netsAtOffsets.push_back(static_cast<std::uint32_t>(netsAt.size()));
    }
    return Status::Ok;
}

}  // namespace rl5
