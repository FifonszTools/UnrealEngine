// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationCompositions.h"

#include "dna3algo/Common.h"
#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

bool declaringBefore(const Frame* a, const Frame* b) {
    return sameAsset(*a->fragment, *b->fragment) ? a < b : assetBefore(assetOf(*a->fragment), assetOf(*b->fragment));
}

pma::Vector<const Frame*> collectDeclaringFrames(const Context& ctx) {
    auto declaring = impl::makeVec<const Frame*>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        if (ctx.frames[fx].numLODs != 0u) {
            declaring.push_back(&ctx.frames[fx]);
        }
    }
    std::sort(declaring.begin(), declaring.end(), declaringBefore);
    return declaring;
}

// The first validated fragment of `asset` that declares a numLODs; nullptr
// when none does.
const Frame* declaringFrameOf(const Context& ctx, const AssetKey& asset) {
    const auto& declaring = ctx.declaringFrames();
    const auto before = [](const Frame* frame, const AssetKey& key) { return assetBefore(assetOf(*frame->fragment), key); };
    const auto found = std::lower_bound(declaring.begin(), declaring.end(), asset, before);
    return found != declaring.end() && sameAsset(*(*found)->fragment, asset) ? *found : nullptr;
}

// 0 when no validated fragment of `asset` declares a numLODs.
std::uint32_t declaredLodsOfAsset(const Context& ctx, const AssetKey& asset) {
    const Frame* declaring = declaringFrameOf(ctx, asset);
    return declaring != nullptr ? declaring->numLODs : 0u;
}

bool listedBefore(const ListedAsset& a, const ListedAsset& b) {
    return a.asset != b.asset ? a.asset < b.asset : a.position < b.position;
}

// `listed` = the listed assets beside their positions, sorted by
// listedBefore.
void collectListedAssets(n2io::Buffer<const n2io::AssetId> assets, pma::Vector<ListedAsset>& listed) {
    listed.clear();
    const auto length = assets.length();
    for (LengthType a = 0; a < length; ++a) {
        listed.push_back(ListedAsset{assets[a], a});
    }
    std::sort(listed.begin(), listed.end(), listedBefore);
}

// The first position listing `asset`; `none` where no cell lists it.
LengthType firstListingOf(const pma::Vector<ListedAsset>& listed, n2io::AssetId asset, LengthType none) {
    const auto found = std::lower_bound(listed.begin(), listed.end(), ListedAsset{asset, 0u}, listedBefore);
    return found != listed.end() && found->asset == asset ? found->position : none;
}

Issue lodMapInvalid(const CompositionLodMap& map, const char* field, LengthType at) {
    return compositionIssue(IssueCode::CompositionLodMapInvalid, field, map.composition, map.slot, at);
}

// The entry at `position` of the listing; `memberLods` is its asset's
// declared numLODs, 0 bounding no cell.
struct LodEntry {
    LengthType position;
    n2io::Buffer<const std::uint32_t> cells;
    std::uint32_t memberLods;
};

void checkLodEntryCells(Reporter& reporter, const CompositionLodMap& map, const LodEntry& entry) {
    const auto length = entry.cells.length();
    for (LengthType k = 0; k < length && reporter.keepWalking(); ++k) {
        const bool beyond = entry.memberLods != 0u && entry.cells[k] >= entry.memberLods;
        const bool decreasing = k != 0u && entry.cells[k] < entry.cells[k - 1u];
        if (beyond || decreasing) {
            Issue issue = lodMapInvalid(map, "memberLods", entry.position);
            issue.lod = static_cast<std::uint32_t>(k);
            issue.measure = static_cast<float>(entry.cells[k]);
            reporter.report(issue);
        }
    }
}

// `declaredLods` is the composing asset's.
void checkLodMapListing(const Context& ctx,
                        Reporter& reporter,
                        const CompositionLodMap& map,
                        std::uint32_t declaredLods,
                        const pma::Vector<ListedAsset>& listed) {
    const auto length = map.assets.length();
    for (LengthType a = 0; a < length && reporter.keepWalking(); ++a) {
        const AssetKey member{map.owner->databaseId(), map.assets[a]};
        if (firstListingOf(listed, member.assetId, a) != a || !namesAsset(*map.named, member)) {
            reporter.report(lodMapInvalid(map, "memberAssetIds", a));
        }
        const auto entryLength = map.entries[a].length();
        if (entryLength == 0u) {
            continue;
        }
        if (declaredLods != 0u && entryLength != declaredLods) {
            Issue issue = lodMapInvalid(map, "memberLods", a);
            issue.measure = static_cast<float>(entryLength);
            reporter.report(issue);
        }
        checkLodEntryCells(reporter, map, LodEntry{a, map.entries[a], declaredLodsOfAsset(ctx, member)});
    }
}

void checkLodMapDefaults(const Context& ctx,
                         Reporter& reporter,
                         const CompositionLodMap& map,
                         std::uint32_t declaredLods,
                         LodMapScratch& scratch) {
    if (declaredLods == 0u) {
        return;
    }
    const auto unlisted = map.assets.length();
    pma::Vector<const Frame*>& defaulted = scratch.defaulted;
    defaulted.clear();
    for (std::size_t n = 0; n < map.named->size() && reporter.keepWalking(); ++n) {
        const AssetKey& asset = (*map.named)[n];
        const Frame* declaring = sameDatabase(*map.owner, asset) ? declaringFrameOf(ctx, asset) : nullptr;
        if (declaring == nullptr || declaring->numLODs == declaredLods) {
            continue;
        }
        if (firstListingOf(scratch.listed, asset.assetId, unlisted) == unlisted) {
            defaulted.push_back(declaring);
        }
    }
    std::sort(defaulted.begin(), defaulted.end());
    for (std::size_t d = 0; d < defaulted.size() && reporter.keepWalking(); ++d) {
        reporter.setFrame(*defaulted[d]->fragment);
        Issue issue = compositionIssue(IssueCode::CompositionLodMapDefaulted, "memberLods", map.composition, map.slot, 0u);
        issue.severity = Severity::Warning;
        issue.measure = static_cast<float>(defaulted[d]->numLODs);
        reporter.report(issue);
    }
}

}  // namespace

const pma::Vector<const Frame*>& Context::declaringFrames() const {
    return cachedDeclaringFrames.fill(*this, &collectDeclaringFrames);
}

void checkCompositionLodMap(const Context& ctx, Reporter& reporter, const CompositionLodMap& map, LodMapScratch& scratch) {
    // The UnitLayout gate holds the map's lists parallel per entry but for
    // the absent column beside its anchor: nothing to pair.
    if (map.assets.length() != map.entries.length()) {
        return;
    }
    const auto declaredLods = declaredLodsOfAsset(ctx, assetOf(*map.owner));
    collectListedAssets(map.assets, scratch.listed);
    checkLodMapListing(ctx, reporter, map, declaredLods, scratch.listed);
    checkLodMapDefaults(ctx, reporter, map, declaredLods, scratch);
    reporter.setFrame(*map.owner);
}

}  // namespace validation

}  // namespace dna3algo
