// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/riglogic/RigValidator.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMetadataCheck.h"
#include "riglogic5/riglogic/ConfigurationValidator.h"
#include "riglogic5/riglogic/Slots.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/TransformLayout.h"

#include <dna3/Views.h>
#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

Result validateRig(const DNA& dna, const Configuration& config, MemoryResource* memRes) {
    Vector<AssetId> members{memRes};
    if (config.composition != PersistentId{}) {
        memberAssetsOf(*dna.find(config.composition.assetId(), config.composition.fragmentId()), config.composition, &members);
    }
    const TransformLayout transformLayout{config};
    const impl::RigLODMaps lodMaps{dna, config.composition, memRes};
    // Fragments, their resident unit ids the rig holds (layoutLodOf) ascending (a sum per space, as large in the
    // coarsest-first order boot and reserve assign in), the id tables in order, a
    // Transform table's span before its WorldTransform block and a RestGeometry table's before its
    // skinned geometry, each table against the ceiling of the space it lands in.
    std::uint64_t lengths[kNumAddressSpaces] = {};
    const auto assign = [&lengths](AddressSpace space, std::uint64_t capacity) {
        const std::size_t s = spaceIndex(space);
        lengths[s] += capacity;
        return (lengths[s] > kInvalidSlot) ? Result{Status::SlotCeilingExceeded, s} : Result{Status::Ok};
    };
    Vector<std::uint32_t> widths{memRes};
    for (const Fragment* fragment : dna.fragments()) {
        const bool onAxis = onRigAxis(config.composition, fragment->assetId());
        // A fragment of an asset the composition does not name is not read.
        if (!onAxis && (std::find(members.begin(), members.end(), fragment->assetId()) == members.end())) {
            continue;
        }
        const ResidentUnits resident{*fragment, memRes};
        if (!resident.descriptorReadable()) {
            continue;
        }
        if (resident.setsRefused()) {
            return Status::UnknownLOD;
        }
        const impl::FragmentLODMap lods = lodMaps.of(fragment->assetId(), resident.numLODs());
        const Vector<std::uint8_t>& ready = resident.ready();
        for (std::uint32_t id = 0u; id < ready.size(); ++id) {
            if ((ready[id] == 0u) || (impl::layoutLodOf(lods, resident.setOf(id)) == UINT32_MAX)) {
                continue;
            }
            for (const auto& table : kIdTables) {
                const n2io::Unit unit = fragment->unit(table.unitType, id);
                if (!unit || (unit.status() != n2io::UnitStatus::Ready)) {
                    continue;
                }
                const auto ids = idsOf(*fragment, table.kind, id);
                widths.clear();
                // A table whose widths wait takes no slot.
                if ((table.widths != nullptr) && !table.widths->read(*fragment, resident, {}, id, &widths)) {
                    continue;
                }
                std::uint64_t capacity =
                    (table.space == AddressSpace::Transform) ? ids.length() * transformLayout.stride : ids.length();
                if (!widths.empty()) {
                    capacity = 0u;
                    for (const std::uint32_t width : widths) {
                        capacity += width;
                    }
                }
                Result reserved = assign(table.space, capacity);
                if (reserved && (table.space == AddressSpace::Transform)) {
                    reserved = assign(AddressSpace::WorldTransform, ids.length());
                } else if (reserved && (table.space == AddressSpace::RestGeometry)) {
                    reserved = assign(AddressSpace::SkinnedGeometry, ids.length());
                }
                if (!reserved) {
                    return reserved;
                }
            }
        }
    }
    return Status::Ok;
}

}  // namespace rl5
