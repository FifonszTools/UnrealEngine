// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3/Fragment.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/MemoryResource.h>

namespace dna3tools {

// An empty fragment under the asset and fragment ids the transcoders author
// under; the import assigns the database id.
inline dna3::ScopedPtr<dna3::Fragment> makeEmptyFragment(pma::MemoryResource* memRes) {
    return dna3::makeScoped<dna3::Fragment>(n2io::DatabaseId{0u}, n2io::AssetId{1u}, n2io::FragmentId{0u}, memRes);
}

// Remap a fragment holding no unit to the database id `databaseName`
// derives; its asset and fragment ids stay. No id is assigned yet, so none
// is rewritten.
inline bool remapToDatabaseIdOf(dna3::Fragment& fragment, av::ConstArrayView<char> databaseName) {
    const auto databaseId = n2io::databaseIdOf(databaseName.data(), databaseName.size());
    return databaseId == fragment.databaseId() ||
           static_cast<bool>(fragment.remap(databaseId, fragment.assetId(), fragment.fragmentId()));
}

namespace impl {

// The whole-id order: two ids of one ordinal - another object type's,
// another fragment's - order too, so equal lists sort to equal sequences.
inline bool pidBefore(n2io::PersistentId a, n2io::PersistentId b) {
    return a.hi != b.hi ? a.hi < b.hi : a.lo < b.lo;
}

inline bool isNull(const n2io::PersistentId& id) {
    return id == n2io::PersistentId{};
}

}  // namespace impl
}  // namespace dna3tools
