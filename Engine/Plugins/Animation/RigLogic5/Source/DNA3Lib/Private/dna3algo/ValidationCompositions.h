// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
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

// One composition's edge and pair columns, the inner lists of its slot:
// parents / children one length, followers / providers / modes another.
struct CompositionCells {
    n2io::Buffer<const PersistentId> parents;
    n2io::Buffer<const PersistentId> children;
    n2io::Buffer<const PersistentId> followers;
    n2io::Buffer<const PersistentId> providers;
    n2io::Buffer<const dna3::CorrespondenceMode> modes;
};

// Orders held roles by type, a Plain role then by its word: two roles
// neither orders before the other are one role.
bool roleBefore(const RoleRead& a, const RoleRead& b);

// An edge whose parent is `parent` hanging the parts whose part chains'
// enter `[enter, leave)` holds.
struct Hang {
    PersistentId parent;
    std::size_t enter;
    std::size_t leave;
};

// checkCompositionBindings' scratch; `firstPair` maps each non-null
// follower cell to the first pair holding it, `followerChains` each
// part's chain through the providers of the first pairs it follows in,
// `hangs` the composition's edges by parent with no hang inside another,
// `followed` each follower joint of the composition's checked pairs to the
// provider joint it copies.
struct BindingScratch {
    PidToLength firstPair;
    ChainIndex followerChains;
    pma::Vector<Hang> hangs;
    PidToPid followed;
};

BindingScratch makeBindingScratch(const pma::PolyAllocator<char>& alloc);

// One composition as the binding checks read it: the reporter left on its
// fragment, `slot` its slot there.
struct BindingCheck {
    const Context& ctx;
    Reporter& reporter;
    PersistentId composition;
    LengthType slot;
    const CompositionCells& cells;
    BindingScratch& scratch;
};

// The checks of what binds one composition's members:
// CompositionFollowerCycle, CompositionDoubleTransform,
// CompositionEndpointUndecided, CompositionFollowerCorrespondence.
void checkCompositionBindings(BindingCheck& check);

}  // namespace validation

}  // namespace dna3algo
