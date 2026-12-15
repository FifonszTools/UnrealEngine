// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/compiledunits/CompiledMetadataReader.h"

#include <n2io/Macros.h>
#include <n2io/Validation.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

namespace rl5 {

namespace impl {

bool heldUnitLaidOut(const n2io::ResidentImage* image,
                     const n2io::Index& entry,
                     n2io::VersionType version,
                     std::size_t headSize) {
    if ((entry.status() != n2io::UnitStatus::Ready) || (entry.version != version) || (entry.size < headSize)) {
        return false;
    }
    const n2io::AbsOffType offset = entry.offset(image->get(0));
    n2io::validation::UnitLayoutDispatch<CompiledUnitsDelta> layout{image->get(offset),
                                                                    offset,
                                                                    offset + static_cast<n2io::AbsOffType>(entry.size),
                                                                    entry.id};
    return CompiledUnitsDelta::forUnit(entry.type, entry.version, layout) && layout.ok;
}

bool readCompiledMetadata(ConstArrayView<char> bytes, CompiledMetadataView* view) {
    using Unit = format::CompiledMetadataUnit;
    if ((bytes.data() == nullptr) || (bytes.size() < sizeof(Unit)) ||
        ((reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(Unit)) != 0u)) {
        return false;
    }
    const auto* unit = reinterpret_cast<const Unit*>(bytes.data());
    if (std::any_of(std::begin(unit->padding), std::end(unit->padding), [](std::uint8_t byte) { return byte != 0u; })) {
        return false;
    }
    CompiledMetadataView read{unit, {}, {}, {}, {}};
    if (!readCompiledArray<Unit>(bytes, offsetof(Unit, modules), &read.modules) ||
        !readCompiledArray<Unit>(bytes, offsetof(Unit, sources), &read.sources) ||
        !readCompiledArray<Unit>(bytes, offsetof(Unit, unitlessIds), &read.unitlessIds) ||
        !readCompiledArray<Unit>(bytes, offsetof(Unit, slotTables), &read.slotTables)) {
        return false;
    }
    for (const format::CompiledSource& source : read.sources) {
        if (source.padding != 0u) {
            return false;
        }
    }
    for (const format::CompiledSlotTable& table : read.slotTables) {
        if ((table.padding != 0u) || (table.tailPadding != 0u)) {
            return false;
        }
    }
    *view = read;
    return true;
}

}  // namespace impl

}  // namespace rl5
