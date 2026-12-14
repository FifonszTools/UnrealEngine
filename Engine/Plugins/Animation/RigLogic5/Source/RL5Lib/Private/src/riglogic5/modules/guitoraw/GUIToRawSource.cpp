// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/guitoraw/GUIToRawSource.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

namespace rl5 {

namespace {

bool holdsEntryOf(n2io::Buffer<const dna3::GUIToRawMapping> entries, PersistentId set) {
    const dna3::GUIToRawMapping* entry = entries.data();
    return std::any_of(entry, entry + entries.length(), [set](const dna3::GUIToRawMapping& candidate) {
        return candidate.guiId == set;
    });
}

}  // namespace

Result holdsMappingSet(const Fragment& fragment, const ComputeUnit* singleton) {
    using GUIEntries = GUIToRawComputeUnit::GUIEntries;
    const auto* held = static_cast<const GUIToRawComputeUnit*>(singleton);
    if (held != nullptr) {
        return Result{Status::Ok, (held->mappingSet == GUIEntries::Held) ? 1ul : 0ul};
    }
    return fragment.unit(dna3::units::guiIdTable, 0u) ? Result{Status::NotResident} : Result{Status::Ok, 0ul};
}

GUIToRawSource::GUIToRawSource(MemoryResource* memRes) :
    inputs{memRes},
    outputs{memRes},
    inputIndices{memRes},
    outputIndices{memRes},
    fromValues{memRes},
    toValues{memRes},
    slopeValues{memRes},
    cutValues{memRes},
    storesAt{memRes},
    storesAtOffsets{memRes} {
}

N2IO_IGNORE_USELESS_CAST_PUSH
Result GUIToRawSource::read(const Fragment& fragment,
                            ConstArrayView<const ComputeUnit*> published,
                            GUIToRawComputeUnit* captured,
                            PersistentId guiMapping,
                            n2io::UnitId unit) {
    using GUIEntries = GUIToRawComputeUnit::GUIEntries;
    constexpr std::size_t kCeiling = std::numeric_limits<std::uint16_t>::max();
    constexpr UnitType kEntries[] = {dna3::units::guiToRawMapping};
    MemoryResource* memRes = inputs.get_allocator().getMemoryResource();
    const dna3::LODSets sets = lodSetsOf(fragment);
    const dna3::LODSet own = setAt(sets, unit);
    const auto numChunks = static_cast<n2io::UnitId>(std::min<std::size_t>(sets.numChunks(), fragment.unitIdSpan()));
    if ((unit >= numChunks) || !holdsALOD(own)) {
        return Status::Ok;
    }
    const auto entries = fragment.guiToRawMappings(unit).mappings();
    bool mapped = holdsEntryOf(entries, guiMapping);
    if ((captured != nullptr) && fragment.unit(dna3::units::guiToRawMapping, unit)) {
        captured->entries = mapped ? GUIEntries::Held : GUIEntries::None;
    }
    for (n2io::UnitId coarser = 0u; !mapped && (coarser < numChunks); ++coarser) {
        if ((coarser == unit) || !holdsEvery(setAt(sets, coarser), own)) {
            continue;
        }
        const GUIToRawComputeUnit* kept = publishedAt<GUIToRawComputeUnit>(published, coarser);
        const GUIEntries at = (kept != nullptr) ? kept->entries : GUIEntries::Uncaptured;
        if (at != GUIEntries::Uncaptured) {
            mapped = (at == GUIEntries::Held);
        } else if (!unitsReadable(fragment, kEntries, coarser)) {
            return Status::NotResident;
        } else if (fragment.unit(dna3::units::guiToRawMapping, coarser)) {
            mapped = holdsEntryOf(fragment.guiToRawMappings(coarser).mappings(), guiMapping);
        }
    }
    if (!mapped) {
        return Status::Ok;
    }
    const auto ids = fragment.rawControls(unit).ids();
    if (ids.length() > kCeiling) {
        return Status::ModuleRefused;
    }
    const dna3::GUIToRawMapping* entry = entries.data();
    const auto rows = static_cast<std::size_t>(
        std::count_if(entry, entry + entries.length(), [guiMapping](const dna3::GUIToRawMapping& candidate) {
            return (candidate.guiId == guiMapping) && (candidate.rawControlId != PersistentId{});
        }));
    // Refused ahead of every list sized by it.
    if (rows > kCeiling) {
        return Status::ModuleRefused;
    }
    PortObjects inputsOf{memRes};
    PortObjects outputsOf{memRes};
    outputsOf.track(ids, dna3::objects::RawControl, unit);
    outputsOf.place(0ul);
    // Every per-row list sized once.
    inputsOf.objects.reserve(rows);
    inputsOf.positions.reserve(rows);
    inputsOf.lookup.reserve(rows);
    outputsOf.positions.reserve(rows);
    fromValues.reserve(rows);
    toValues.reserve(rows);
    slopeValues.reserve(rows);
    cutValues.reserve(rows);
    // Whether the set's entry ahead of this one is the table's last row.
    bool adjacent = false;
    for (n2io::LengthType e = 0u; e < entries.length(); ++e) {
        if (entry[e].guiId != guiMapping) {
            continue;
        }
        if (entry[e].rawControlId == PersistentId{}) {
            adjacent = false;
            continue;
        }
        const bool parted = !adjacent && !inputsOf.positions.empty() &&
                            (inputsOf.objects[inputsOf.positions.back()] == entry[e].guiControlId) &&
                            (outputsOf.objects[outputsOf.positions.back()] == entry[e].rawControlId);
        if (parted) {
            inputsOf.part(entry[e].guiControlId);
        } else {
            inputsOf.add(entry[e].guiControlId);
        }
        adjacent = true;
        outputsOf.add(entry[e].rawControlId);
        if (outputsOf.objects.size() > kCeiling) {
            return Status::ModuleRefused;
        }
        // Authored bands may run high to low.
        float from = entry[e].fromValue;
        float to = entry[e].toValue;
        if (from > to) {
            std::swap(from, to);
        }
        fromValues.push_back(from);
        toValues.push_back(to);
        slopeValues.push_back(entry[e].slope);
        cutValues.push_back(entry[e].cut);
    }
    inputs = std::move(inputsOf.objects);
    inputIndices = std::move(inputsOf.positions);
    outputs = std::move(outputsOf.objects);
    outputIndices = std::move(outputsOf.positions);
    const auto numOutputs = static_cast<std::uint16_t>(outputs.size());
    const std::uint32_t lodsEnd = spanOf(own).end;
    storesAt.reserve(outputs.size() * std::size_t{lodsEnd});
    storesAtOffsets.push_back(0u);
    for (std::uint32_t lod = 0u; lod < lodsEnd; ++lod) {
        for (std::uint16_t o = 0u; o < numOutputs; ++o) {
            storesAt.push_back(o);
        }
        storesAtOffsets.push_back(static_cast<std::uint32_t>(storesAt.size()));
    }
    return Status::Ok;
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace rl5
