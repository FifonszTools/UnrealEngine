// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

Issue compositionIssue(IssueCode code, const char* field, PersistentId composition, LengthType slot, LengthType at);

using impl::AssetKey;
using impl::assetOf;

inline bool assetBefore(const AssetKey& a, const AssetKey& b) {
    return a.databaseId != b.databaseId ? a.databaseId < b.databaseId : a.assetId < b.assetId;
}

// Whether `assets`, sorted by assetBefore, hold `asset`.
inline bool namesAsset(const pma::Vector<AssetKey>& assets, const AssetKey& asset) {
    const auto found = std::lower_bound(assets.begin(), assets.end(), asset, assetBefore);
    return found != assets.end() && *found == asset;
}

// One composition's LOD correspondence as the walk hands it: `owner` is
// the composing fragment, `named` the assets the composition's non-null
// cells name, each once, sorted by assetBefore.
struct CompositionLodMap {
    const dna3::Fragment* owner;
    PersistentId composition;
    LengthType slot;
    const pma::Vector<AssetKey>* named;
    n2io::Buffer<const n2io::AssetId> assets;
    n2io::Buffer<n2io::Buffer<const n2io::UnitId>> entries;
};

// A listed asset beside its position in memberAssetIds.
struct ListedAsset {
    n2io::AssetId asset;
    LengthType position;
};

// checkCompositionLodMap's scratch.
struct LodMapScratch {
    pma::Vector<ListedAsset> listed;
    pma::Vector<const Frame*> defaulted;
};

// CompositionLodMapInvalid's and CompositionLodMapDefaulted's checks
// of one composition; the reporter is left on `owner`.
void checkCompositionLodMap(const Context& ctx, Reporter& reporter, const CompositionLodMap& map, LodMapScratch& scratch);

}  // namespace validation

}  // namespace dna3algo
