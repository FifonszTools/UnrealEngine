// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataReader.h"
#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/Aliases.h"

#include <dna3/ExtensionImpl.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/Manifest.h>
#include <n2io/TypeDefs.h>
#include <n2io/Validation.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace impl {

// The flags the units a rig dumps in the storage type `floatingPointType` need: HalfFloats where it is HalfFloat.
format::CompiledMetadataFlags compiledBuildNeeds(FloatingPointType floatingPointType);

// Whether the writers below may write `image`: a Mutable backing alone. A null `image` may not. A compiled unit the
// image held before the writers' first call is trusted only as far as its manifest entry: one a Mutable load brought
// is written safely only behind n2io's unit layout gate over it, which heldUnitLaidOut runs.
inline bool writableCompiledImage(const n2io::ResidentImage* image) {
    return (image != nullptr) && ((image->traitsCached() & n2io::traits::Mutable) != 0u);
}

// The unit of `TUnit`'s type at `id` of the Mutable `image`, inserted where it holds none; null where `image` is not
// writable, the insert refuses, or the unit held there is not one heldUnitLaidOut admits. Valid until the next change
// of the image's layout: a resize of any of its arrays moves it.
template<class TUnit>
TUnit* compiledUnitAt(n2io::ResidentImage* image, n2io::UnitId id) {
    if (!writableCompiledImage(image)) {
        return nullptr;
    }
    const n2io::Index* entry = n2io::indexTableOf(image)->get(TUnit::type(), id, image->assetId(), image->fragmentId());
    if (entry == nullptr) {
        // Inserted at the unit version the header's file version selects.
        const n2io::UnitKey key{TUnit::type(), n2io::viewAs<n2io::ImageHeader>(image->get(0))->version, id};
        if (static_cast<n2io::ImageImpl*>(image)->onUnitsMissing(&key, 1u) != n2io::UnitInsertStatus::Inserted) {
            return nullptr;
        }
        entry = n2io::indexTableOf(image)->get(TUnit::type(), id, image->assetId(), image->fragmentId());
    }
    if ((entry == nullptr) || !heldUnitLaidOut<TUnit>(image, *entry)) {
        return nullptr;
    }
    const n2io::AbsOffType offset = entry->offset(image->get(0));
    n2io::impl::markDirty(image, offset);
    return n2io::viewAs<TUnit>(image->get(offset));
}

// Replaces the array at `Offset` of `TUnit`'s unit at `id` of the Mutable `image` with `values` (which views no byte
// of `image`), inserting the unit where it holds none. False where `image` is not writable, the unit held is not the
// one `compiledUnitAt` hands out, or the insert or the resize refuses: the array then holds what it held.
template<class TUnit, std::size_t Offset, typename T>
bool assignCompiledArray(n2io::ResidentImage* image, n2io::UnitId id, ConstArrayView<T> values) {
    if (compiledUnitAt<TUnit>(image, id) == nullptr) {
        return false;
    }
    auto array = n2io::bufferOf<T, n2io::MemberOf<TUnit, Offset>>(image, id, n2io::traits::Mutable);
    if (!array || !array.resize(values.size())) {
        return false;
    }
    if (values.size() != 0u) {
        std::memcpy(array.data(), values.data(), values.size() * sizeof(T));
    }
    return true;
}

// Writes the compiled-metadata unit of the Mutable `image`: the flags its units need, the properties of `config` and the
// four lists, replacing the one held. False where a writer above refuses.
inline bool writeCompiledMetadata(n2io::ResidentImage* image,
                                  const Configuration& config,
                                  ConstArrayView<format::CompiledModule> modules,
                                  ConstArrayView<format::CompiledSource> sources,
                                  ConstArrayView<format::CompiledUnitlessId> unitlessIds,
                                  ConstArrayView<format::CompiledSlotTable> slotTables) {
    using Unit = format::CompiledMetadataUnit;
    if (!assignCompiledArray<Unit, offsetof(Unit, modules)>(image, 0u, modules) ||
        !assignCompiledArray<Unit, offsetof(Unit, sources)>(image, 0u, sources) ||
        !assignCompiledArray<Unit, offsetof(Unit, unitlessIds)>(image, 0u, unitlessIds) ||
        !assignCompiledArray<Unit, offsetof(Unit, slotTables)>(image, 0u, slotTables)) {
        return false;
    }
    Unit* unit = compiledUnitAt<Unit>(image, 0u);
    if (unit == nullptr) {
        return false;
    }
    unit->flags = compiledBuildNeeds(config.cpu.floatingPointType);
    unit->translationPruningThreshold = config.translationPruningThreshold;
    unit->rotationPruningThreshold = config.rotationPruningThreshold;
    unit->scalePruningThreshold = config.scalePruningThreshold;
    unit->rotationType = config.rotationType;
    std::memset(unit->padding, 0, sizeof(unit->padding));
    unit->guiMapping = config.guiMapping;
    return true;
}

}  // namespace impl

}  // namespace rl5
