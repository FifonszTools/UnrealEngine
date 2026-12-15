// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#ifndef DNA3_EXTENSION_AUTHOR
    #error "<dna3/ValidationImpl.h> is for extension AUTHORS only. Link the DNA3::extension_api CMake target to opt in."
#endif

#include "dna3/Defs.h"
#include "dna3/Schema.h"
#include "dna3/Types.h"

#include <n2io/Columns.h>
#include <n2io/Image.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>
#include <n2io/TypeList.h>
#include <n2io/Types.h>
#include <n2io/Unit.h>
#include <n2io/Utils.h>
#include <n2io/Validation.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <array>
N2IO_IGNORE_STDLIB_WARNINGS_POP
#include <cstddef>
#include <cstdint>
#include <type_traits>

// The OrdinalCounters tier's implementation and remap's identity-carry
// gate, instantiated over the base schema and every extension's delta. The
// templates reduce a schema to its key-column layouts.
namespace dna3 {
namespace impl {

// One declared unit's key column, from the schema's constants: the Key (a
// SlotMap of `keyAlign`, a power of two, and `keySize`) at `keyOffset`, its
// ids Array header at `idsOffset`, the unit's aligned struct prefix
// `payloadStart`. A keyless unit carries `keyed` false and zeros.
struct KeyColumnLayout {
    n2io::UnitType type;
    n2io::VersionType version;
    bool keyed;
    n2io::SizeType keyOffset;
    n2io::SizeType keySize;
    n2io::SizeType keyAlign;
    n2io::SizeType idsOffset;
    n2io::SizeType payloadStart;
};

// Whether `layout` orders before (type, version): by type, then version.
inline bool precedes(const KeyColumnLayout& layout, n2io::UnitType type, n2io::VersionType version) {
    return layout.type < type || (layout.type == type && layout.version < version);
}

// Whether the `numLayouts` layouts ascend strictly by (type, version).
inline bool isSorted(const KeyColumnLayout* layouts, std::size_t numLayouts) {
    for (std::size_t i = 1u; i < numLayouts; ++i) {
        if (!precedes(layouts[i - 1u], layouts[i].type, layouts[i].version)) {
            return false;
        }
    }
    return true;
}

// Whether every unit of `scope` that its filter names is Ready, checked over
// the span the n2io gates check: the payload gates' and save's
// UnitNotResident ahead of those gates, which refuse a cold entry without
// saying why.
DNA3API bool holdsReadyUnits(const n2io::ResidentImage* image, n2io::validation::EntryScope scope);

// ValidationTier::OrdinalCounters over the partition (assetId, fragmentId)
// of `image`, its units described by `layouts` (strictly ascending by
// (type, version), as LayoutTable builds it: any other table is a caller
// defect, which a lookup can miss - its key columns unchecked, or its unit
// UnknownUnit at a version the table declares - and which only a Debug
// build asserts), the key columns checked those of the units
// `filter` names (null: every one). The partition's ordinal source is the
// persisted next-ordinal cells of its metadata unit, read whatever
// `filter` names; every load admits a partition only through
// that record (partitions are counted by it at any version) and no backing
// evicts it, so a version-exact miss is the record at a version this build
// does not declare (UnknownUnit), as is any checked unit of a type `layouts`
// names at another version; the metadata unit or a checked key column not
// Ready is UnitNotResident; cells or a key column the unit cannot carry
// are CorruptUnit (the layout gate's answer on the same bytes); a manifest
// without an index table is the IndexTable gate's CorruptManifest. The
// counters are the engine's ordinal source and every assignment trusts
// them: an own-tagged id that the cell of ITS OWN kind does not cover - at
// or past that cell, or of a kind the array carries no cell for - is the
// next grow's duplicate of that kind, in whatever table it is stored
// (OrdinalCounterBehind). Units no layout names are not validated.
DNA3API Status validateOrdinalCounters(const n2io::ResidentImage* image,
                                       n2io::AssetId assetId,
                                       n2io::FragmentId fragmentId,
                                       const n2io::ImageFilter* filter,
                                       const KeyColumnLayout* layouts,
                                       std::size_t numLayouts);

// Remap's identity-carry gate over the partition (assetId, fragmentId) of
// `image` against the target triple: a stored key-column id already
// carrying the triple would be indistinguishable, once retagged, from one
// this fragment's counter assigned (RemapFailed); a reference carrying the
// triple merely re-points. `layouts` strictly ascending by (type,
// version): out of that order a lookup can miss a unit's key column, whose
// ids then pass unchecked, and only a Debug build asserts. UnknownUnit,
// UnitNotResident, CorruptUnit and CorruptManifest as for
// validateOrdinalCounters over every unit: remap runs on Mutable backings,
// which are always resident.
DNA3API Status validateIdentityCarry(const n2io::ResidentImage* image,
                                     n2io::AssetId assetId,
                                     n2io::FragmentId fragmentId,
                                     n2io::DatabaseId targetDatabaseId,
                                     n2io::AssetId targetAssetId,
                                     n2io::FragmentId targetFragmentId,
                                     const KeyColumnLayout* layouts,
                                     std::size_t numLayouts);

template<class TList>
struct UnitPackLength;

template<class... TUnits>
struct UnitPackLength<n2io::TypeList<TUnits...>> : std::integral_constant<std::size_t, sizeof...(TUnits)> {};

// A schema's key-column layouts, one per declared unit, filled from the
// schema's constants on construction and sorted by (type, version), the
// order the key-column gates require: a pack need not declare its units in
// that order (an extension's FourCC types seldom do). The key-column gates'
// own table (the ordinal counters', remap's identity carry), read by
// offset: validation parallel to the schema walk, never deduplicated
// against it, its type-declared answer included.
template<class TSchema>
struct LayoutTable {
    std::array<KeyColumnLayout, UnitPackLength<typename TSchema::Units>::value> layouts;

    LayoutTable() :
        layouts(declaredLayouts(typename TSchema::Units{})) {
        for (std::size_t i = 1u; i < layouts.size(); ++i) {
            const KeyColumnLayout layout = layouts[i];
            std::size_t at = i;
            for (; at > 0u && precedes(layout, layouts[at - 1u].type, layouts[at - 1u].version); --at) {
                layouts[at] = layouts[at - 1u];
            }
            layouts[at] = layout;
        }
    }

    template<class... TUnits>
    static std::array<KeyColumnLayout, sizeof...(TUnits)> declaredLayouts(n2io::TypeList<TUnits...> /*units*/) {
        return {{describe<TUnits>(std::integral_constant<bool, n2io::IsKeyedTable<TUnits>::value>{})...}};
    }

    template<class TUnit>
    static KeyColumnLayout describe(std::false_type /*keyed*/) {
        return KeyColumnLayout{TUnit::type(), TUnit::version(), false, 0u, 0u, 0u, 0u, 0u};
    }

    template<class TUnit>
    static KeyColumnLayout describe(std::true_type /*keyed*/) {
        using Key = typename n2io::ColumnsOf<TUnit>::KeyField::Value;
        const n2io::SizeType keyOffset = n2io::ColumnsOf<TUnit>::kKeyOffset;
        return KeyColumnLayout{TUnit::type(),
                               TUnit::version(),
                               true,
                               keyOffset,
                               n2io::SizeType{sizeof(Key)},
                               n2io::alignOf<Key>(),
                               keyOffset + offsetof(Key, ids),
                               n2io::aligned<n2io::SizeType>(sizeof(TUnit), N2IO_DEFAULT_ALIGNMENT)};
    }
};

template<class TSchema>
Status validateOrdinalCounters(const n2io::ResidentImage* image,
                               n2io::AssetId assetId,
                               n2io::FragmentId fragmentId,
                               const n2io::ImageFilter* filter) {
    const LayoutTable<TSchema> table;
    return validateOrdinalCounters(image, assetId, fragmentId, filter, table.layouts.data(), table.layouts.size());
}

template<class TSchema>
Status validateIdentityCarry(const n2io::ResidentImage* image,
                             n2io::AssetId assetId,
                             n2io::FragmentId fragmentId,
                             n2io::DatabaseId targetDatabaseId,
                             n2io::AssetId targetAssetId,
                             n2io::FragmentId targetFragmentId) {
    const LayoutTable<TSchema> table;
    return validateIdentityCarry(image,
                                 assetId,
                                 fragmentId,
                                 targetDatabaseId,
                                 targetAssetId,
                                 targetFragmentId,
                                 table.layouts.data(),
                                 table.layouts.size());
}

}  // namespace impl
}  // namespace dna3
