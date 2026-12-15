// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Manifest.h"
#include "n2io/TypeDefs.h"

namespace n2io {
namespace impl {

// A UnitKey qualified by the asset and fragment that hold it: one image may
// hold a unit of the same (type, version, id) under several of them, so an
// IndexTable entry is addressed by this five-tuple.
struct QualifiedUnitKey {
    UnitKey key;
    AssetId assetId;
    FragmentId fragmentId;
};

inline bool operator==(const QualifiedUnitKey& a, const QualifiedUnitKey& b) {
    return a.key == b.key && a.assetId == b.assetId && a.fragmentId == b.fragmentId;
}

inline QualifiedUnitKey qualifiedUnitKeyOf(const Index& entry) {
    return QualifiedUnitKey{UnitKey{entry.type, entry.version, entry.id}, entry.assetId, entry.fragmentId};
}

}  // namespace impl
}  // namespace n2io
