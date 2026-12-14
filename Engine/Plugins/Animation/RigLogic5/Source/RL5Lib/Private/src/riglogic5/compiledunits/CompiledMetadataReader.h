// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/compiledunits/CompiledMetadataUnit.h"
#include "riglogic5/compiledunits/CompiledUnitsSchema.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/Aliases.h"

#include <dna3/ExtensionImpl.h>

#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

namespace impl {

// The compiled-metadata unit read in place: its fixed head and its four arrays.
// Zero-copy: no fetch, eviction or edit of the fragment runs between its read and its last use.
struct CompiledMetadataView {
    const format::CompiledMetadataUnit* unit;
    ConstArrayView<format::CompiledModule> modules;
    ConstArrayView<format::CompiledSource> sources;
    ConstArrayView<format::CompiledUnitlessId> unitlessIds;
    ConstArrayView<format::CompiledSlotTable> slotTables;
};

// Reads the unit `bytes` holds (its manifest entry's bytes, from the unit's first) by offset, under its own bounds:
// the unit is Derived and Ready on any backing, whatever gate its load ran, so nothing of it is trusted before this.
// False, `*view` untouched, where the head passes the end of `bytes`, the head lies off its alignment, an array's
// bytes lie outside `bytes` past the head or off its element's alignment, or a padding member is not zero. An empty
// array is read as empty wherever it points. Parallel to n2io's layout gate by the rule on hostile input.
bool readCompiledMetadata(ConstArrayView<char> bytes, CompiledMetadataView* view);

// How a module reads a listing: at the block layout it lays (ModuleMetadata::blockLayout's form), a dumped word that
// differs from it in `adaptedFields` alone laid again by its restore (0: none), its rig storing typed values as
// `floatingPointType`, typed values of the other storage type laid again by its restore in the rig's where
// `adaptedStorage`.
struct ModuleReading {
    std::uint16_t laid;
    std::uint16_t adaptedFields;
    FloatingPointType floatingPointType;
    bool adaptedStorage;
};

// The rule a module's `validate` holds a listing to, the module stating `stated` and reading as `reading`: Damaged at
// another compiledFormat; where `stated.compiledUnitType` holds typed values (compiledTypedValues) in another storage
// type than the reading's that the module does not adapt (`adaptedStorage`; into halves only where this build holds
// them), Build where this build lacks the one `listed` states, else Configuration, ahead of the block layout (a re-cook
// at the reader's layout would still not restore); else the blockLayoutStatus of `listed`'s block layout under the
// reading, Adapted where it is Ok and the values are adapted. `stated.blockLayout` is not read: the reading states the
// layout.
CompilationStatus compiledModuleStatus(const ModuleMetadata& stated,
                                       const ModuleReading& reading,
                                       const CompiledModuleMetadata& listed);

// Of units dumped at the block layout `dumped`, read as `read`: Ok where `dumped` is `read.laid`; Adapted where the two
// differ in `read.adaptedFields` alone; else BlockLayout.
CompilationStatus blockLayoutStatus(std::uint16_t dumped, const ModuleReading& read);

// In `*elements` the elements of `T` the array at `fieldOffset` of the TUnit `bytes` holds names: false, `*elements`
// untouched, where they do not lie inside `bytes` behind TUnit's head at `T`'s alignment. `bytes` holds TUnit's head.
template<class TUnit, typename T>
bool readCompiledArray(ConstArrayView<char> bytes, std::size_t fieldOffset, ConstArrayView<T>* elements) {
    n2io::RelOffType relOffset = 0;
    n2io::LengthType numElements = 0u;
    std::memcpy(&relOffset, bytes.data() + fieldOffset + offsetof(n2io::Array<T>, relOffset), sizeof(relOffset));
    std::memcpy(&numElements, bytes.data() + fieldOffset + offsetof(n2io::Array<T>, numElements), sizeof(numElements));
    if (numElements == 0u) {
        *elements = ConstArrayView<T>{};
        return true;
    }
    // The start relative to the unit, refused before any sum leaves the unit's bytes.
    if ((relOffset < 0) || (static_cast<std::uint64_t>(relOffset) > bytes.size() - fieldOffset)) {
        return false;
    }
    const std::size_t start = fieldOffset + static_cast<std::size_t>(relOffset);
    if ((start < sizeof(TUnit)) || (numElements > (bytes.size() - start) / sizeof(T))) {
        return false;
    }
    const char* first = bytes.data() + start;
    if ((reinterpret_cast<std::uintptr_t>(first) % alignof(T)) != 0u) {
        return false;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    *elements = ConstArrayView<T>{reinterpret_cast<const T*>(first), static_cast<std::size_t>(numElements)};
    N2IO_IGNORE_USELESS_CAST_POP
    return true;
}

// The compiled units' declarations beside DNA3's.
using CompiledUnitsDelta = n2io::DeltaSchema<format::CompiledUnitsSchema, dna3::format::DNASchema>;

// Whether the unit `entry` of `image` names is Ready, at unit version `version`, holds its head of `headSize` bytes and
// lays its arrays inside its bytes in declared order: n2io's unit layout gate, which bounds a held unit no load gate
// walked, ahead of a read of it in place or a write resizing its arrays where they stand.
bool heldUnitLaidOut(const n2io::ResidentImage* image, const n2io::Index& entry, n2io::VersionType version, std::size_t headSize);

// heldUnitLaidOut at `TUnit`'s unit version and head.
template<class TUnit>
bool heldUnitLaidOut(const n2io::ResidentImage* image, const n2io::Index& entry) {
    return heldUnitLaidOut(image, entry, TUnit::version(), sizeof(TUnit));
}

// The bytes of `fragment`'s unit of `TUnit`'s type at `id`, read in place: empty where it lists none at TUnit's unit
// version or heldUnitLaidOut refuses it. Valid while the unit stays Ready and the image's layout unchanged.
template<class TUnit>
ConstArrayView<char> compiledUnitBytes(const Fragment& fragment, n2io::UnitId id) {
    const n2io::ResidentImage* image = dna3::ext::image(&fragment);
    const n2io::Index* entry = n2io::indexTableOf(image)->get(n2io::UnitKey{TUnit::type(), TUnit::version(), id},
                                                              fragment.assetId(),
                                                              fragment.fragmentId());
    if ((entry == nullptr) || !heldUnitLaidOut<TUnit>(image, *entry)) {
        return {};
    }
    return ConstArrayView<char>{image->get(entry->offset(image->get(0))), static_cast<std::size_t>(entry->size)};
}

}  // namespace impl

}  // namespace rl5
