// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationCompositions.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/Compositions.h>
#include <dna3/views/Parts.h>
#include <dna3/views/Vocabularies.h>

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

namespace {

bool sameText(n2io::Buffer<const char> a, n2io::Buffer<const char> b) {
    if (a.length() != b.length()) {
        return false;
    }
    const auto length = a.length();
    for (LengthType i = 0; i < length; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

// A loaded list's identity; `loaded` false for a null id or one no frame
// of the set holds.
struct ListIdentity {
    n2io::Buffer<const char> name;
    n2io::Buffer<const char> version;
    bool loaded;
};

ListIdentity listIdentityOf(const Context& ctx, PersistentId list) {
    for (std::size_t fx = 0; fx < ctx.frames.size() && !isNull(list); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        if (f.assetId() != list.assetId() || f.fragmentId() != list.fragmentId()) {
            continue;
        }
        const auto lists = f.vocabularies();
        const auto slot = slotOf(lists.ids(), list);
        if (slot == n2io::kInvalidSlot) {
            continue;
        }
        return ListIdentity{impl::rowOf(lists.names(), slot), impl::rowOf(lists.versions(), slot), true};
    }
    return ListIdentity{n2io::Buffer<const char>{}, n2io::Buffer<const char>{}, false};
}

// The usual composition names a few assets in turn: a list up to this
// long is scanned for the asset before it is appended, so it holds each
// once; a longer one takes an asset once per span of its cells.
constexpr std::size_t kScannedAssets = 64u;

// Appends the assets the non-null cells of `column` name.
void collectNamedAssets(n2io::Buffer<const PersistentId> column, pma::Vector<AssetKey>& assets) {
    const auto length = column.length();
    const PersistentId* cells = column.data();
    for (LengthType k = 0; k < length; ++k) {
        if (isNull(cells[k])) {
            continue;
        }
        const AssetKey key{cells[k].databaseId(), cells[k].assetId()};
        if (!assets.empty() && assets.back() == key) {
            continue;
        }
        if (assets.size() <= kScannedAssets && std::find(assets.begin(), assets.end(), key) != assets.end()) {
            continue;
        }
        assets.push_back(key);
    }
}

// The part the parent chain of `part` enters the closure through: the
// first child at or above it; else the parent no frame holds, where the
// chain leaves the frames; else null - a null parent, a chain returning
// on itself, or a first child that is its own ancestor. Memoised in
// `rootOf`, which holds each child without a parent as its own answer,
// for every part walked: each is marked null as it is met, so a chain
// returning to one ends there and a part is walked once per composition.
// `children` tells a child with a parent among the parts walked - the
// closure, every other member of which is memoised before it is admitted
// and so ends a walk - and is null where no child has one. `walk` is
// scratch.
PersistentId rootAbove(const PidToPart& partOf,
                       const PidSet* children,
                       const PidToPart::value_type& part,
                       PidToPid& rootOf,
                       pma::Vector<PidToPid::value_type*>& walk) {
    walk.clear();
    PersistentId current = part.first;
    const PartRecord* record = &part.second;
    PersistentId result{};
    bool met = false;
    for (;;) {
        const auto memo = rootOf.find(current);
        if (memo != rootOf.end()) {
            result = memo->second;
            met = isNull(result);
            break;
        }
        if (record == nullptr) {
            const auto found = partOf.find(current);
            if (found == partOf.end()) {
                result = current;
                break;
            }
            record = &found->second;
        }
        if (isNull(record->parent)) {
            break;
        }
        walk.push_back(&*rootOf.emplace(current, result).first);
        current = record->parent;
        record = nullptr;
    }
    // A null met at a part of this walk is the mark it left: the walk from
    // that part on is a cycle, whose parts keep the null.
    std::size_t under = walk.size();
    for (std::size_t i = 0; met && i < under; ++i) {
        under = walk[i]->first == current ? i : under;
    }
    for (std::size_t i = under; i-- > 0u;) {
        if (children != nullptr && children->count(walk[i]->first) != 0u) {
            result = walk[i]->first;
        }
        walk[i]->second = result;
    }
    return result;
}

// `closure` = the resident children, every resident part whose parent
// chain reaches one that is not its own ancestor, and - on a part of its
// asset, where `children` name that asset - every resident part whose
// chain leaves the frames, above which it may reach one: empty, no part
// walked, where no child is resident and `children` name the asset of no
// frame that is a part of it. `rootOf`, `walk` and `assets` are scratch.
void collectClosure(const Context& ctx,
                    const PidToPart& partOf,
                    n2io::Buffer<const PersistentId> children,
                    PidSet& closure,
                    PidToPid& rootOf,
                    pma::Vector<PidToPid::value_type*>& walk,
                    pma::Vector<AssetKey>& assets) {
    if (partOf.empty()) {
        return;
    }
    rootOf.clear();
    bool parented = false;
    const auto length = children.length();
    for (LengthType k = 0; k < length; ++k) {
        const auto child = isNull(children[k]) ? partOf.end() : partOf.find(children[k]);
        if (child == partOf.end()) {
            continue;
        }
        closure.insert(child->first);
        if (isNull(child->second.parent)) {
            rootOf.emplace(child->first, child->first);
        } else {
            parented = true;
        }
    }
    bool named = false;
    const auto reachesOutside = [&](std::size_t frame) {
        if (holdsWholeAsset(ctx, frame)) {
            return false;
        }
        if (!named) {
            assets.clear();
            collectNamedAssets(children, assets);
            std::sort(assets.begin(), assets.end(), assetBefore);
            named = true;
        }
        return namesAsset(assets, assetOf(*ctx.frames[frame].fragment));
    };
    bool reachable = !closure.empty();
    for (std::size_t fx = 0; !reachable && fx < ctx.frames.size(); ++fx) {
        reachable = reachesOutside(fx);
    }
    if (!reachable) {
        return;
    }
    for (const auto& entry : partOf) {
        if (closure.count(entry.first) != 0u) {
            continue;
        }
        const auto root = rootAbove(partOf, parented ? &closure : nullptr, entry, rootOf, walk);
        if (isNull(root)) {
            continue;
        }
        if (partOf.count(root) == 0u && !reachesOutside(entry.second.frame)) {
            continue;
        }
        closure.insert(entry.first);
    }
}

// The composed chains from the parent of each edge naming a parent and a
// child: from a part its authored parent, from a root the parent of the
// first edge attaching it; a part no frame holds or a root no edge
// attaches ends one. `attachedBy` is scratch.
void collectComposedChains(const Context& ctx, const CompositionCells& cells, ChainIndex& chains, PidToLength& attachedBy) {
    clearChains(chains);
    attachedBy.clear();
    const PidToPart& partOf = ctx.parts();
    const auto numEdges = cells.parents.length();
    for (LengthType e = 0; e < numEdges; ++e) {
        if (!isNull(cells.parents[e])) {
            attachedBy.emplace(cells.children[e], e);
        }
    }
    const auto parentOf = [&](PersistentId part, PersistentId* parent) {
        const auto found = partOf.find(part);
        if (found == partOf.end()) {
            return false;
        }
        if (!isNull(found->second.parent)) {
            *parent = found->second.parent;
            return true;
        }
        const auto edge = attachedBy.find(part);
        if (edge == attachedBy.end()) {
            return false;
        }
        *parent = cells.parents[edge->second];
        return true;
    };
    for (LengthType e = 0; e < numEdges; ++e) {
        if (!isNull(cells.parents[e]) && !isNull(cells.children[e])) {
            addChain(chains, cells.parents[e], parentOf);
        }
    }
    indexChains(chains, ctx.alloc);
}

void checkCompositionEdges(const Context& ctx,
                           Reporter& reporter,
                           const ChainIndex& composedChains,
                           PersistentId composition,
                           LengthType slot,
                           n2io::Buffer<const PersistentId> parents,
                           n2io::Buffer<const PersistentId> children,
                           const PidSet& closure) {
    const bool references = ctx.config.selects(IssueType::References);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const bool hierarchy = ctx.config.selects(IssueType::Hierarchy);
    const bool conventions = ctx.config.selects(IssueType::Conventions);
    const PidToPart& partOf = ctx.parts();
    const auto length = parents.length();
    ListIdentity followed{n2io::Buffer<const char>{}, n2io::Buffer<const char>{}, false};
    for (LengthType k = 0; k < length && reporter.keepWalking(); ++k) {
        const auto child = children[k];
        const auto parent = parents[k];
        if (uniqueness && !isNull(child)) {
            for (LengthType j = 0; j < k; ++j) {
                if (children[j] == child) {
                    Issue issue =
                        compositionIssue(IssueCode::CompositionChildDuplicate, "attachmentChildPartIds", composition, slot, k);
                    issue.reference = child;
                    reporter.report(issue);
                    break;
                }
            }
        }
        const auto childPart = (hierarchy || conventions) && !isNull(child) ? partOf.find(child) : partOf.end();
        if (childPart != partOf.end()) {
            if (hierarchy && !isNull(childPart->second.parent)) {
                Issue issue =
                    compositionIssue(IssueCode::CompositionChildNotRoot, "attachmentChildPartIds", composition, slot, k);
                issue.reference = child;
                reporter.report(issue);
            }
            const ListIdentity list =
                conventions ? listIdentityOf(ctx,
                                             idAt(ctx.frames[childPart->second.frame].fragment->parts().vocabularyIds(),
                                                  childPart->second.slot))
                            : followed;
            if (conventions && list.loaded) {
                if (!followed.loaded) {
                    followed = list;
                } else if (!sameText(followed.name, list.name) || !sameText(followed.version, list.version)) {
                    Issue issue = compositionIssue(IssueCode::CompositionVocabularyMismatch,
                                                   "attachmentChildPartIds",
                                                   composition,
                                                   slot,
                                                   k);
                    issue.severity = Severity::Warning;
                    issue.reference = child;
                    reporter.report(issue);
                }
            }
        }
        if (isNull(parent)) {
            continue;
        }
        if (references && partOf.find(parent) != partOf.end() && closure.count(parent) == 0u) {
            Issue issue = compositionIssue(IssueCode::CompositionParentOutside, "attachmentParentPartIds", composition, slot, k);
            issue.reference = parent;
            reporter.report(issue);
        }
        if (hierarchy && !isNull(child) && chainHolds(composedChains, parent, child)) {
            Issue issue = compositionIssue(IssueCode::CompositionCycle, "attachmentParentPartIds", composition, slot, k);
            issue.reference = child;
            reporter.report(issue);
        }
    }
}

void checkCompositionPairs(const Context& ctx,
                           Reporter& reporter,
                           const PidToPart& partOf,
                           PersistentId composition,
                           LengthType slot,
                           n2io::Buffer<const PersistentId> followers,
                           n2io::Buffer<const PersistentId> providers,
                           n2io::Buffer<const dna3::CorrespondenceMode> modes,
                           const PidSet& closure) {
    const bool references = ctx.config.selects(IssueType::References);
    const bool values = ctx.config.selects(IssueType::Values);
    const bool uniqueness = ctx.config.selects(IssueType::Uniqueness);
    const auto length = followers.length();
    for (LengthType k = 0; k < length && reporter.keepWalking(); ++k) {
        const auto follower = followers[k];
        const auto provider = providers[k];
        if (values && modes[k] != dna3::CorrespondenceMode::Positional && modes[k] != dna3::CorrespondenceMode::Role) {
            reporter.report(
                compositionIssue(IssueCode::CompositionCorrespondenceInvalid, "correspondenceModes", composition, slot, k));
        }
        if (!isNull(follower)) {
            for (LengthType j = 0; uniqueness && j < k; ++j) {
                if (followers[j] == follower) {
                    Issue issue =
                        compositionIssue(IssueCode::CompositionFollowerDuplicate, "followerPartIds", composition, slot, k);
                    issue.reference = follower;
                    reporter.report(issue);
                    break;
                }
            }
            if (references && partOf.find(follower) != partOf.end() && closure.count(follower) == 0u) {
                Issue issue = compositionIssue(IssueCode::CompositionFollowerOutside, "followerPartIds", composition, slot, k);
                issue.reference = follower;
                reporter.report(issue);
            }
        }
        if (references && !isNull(provider) && partOf.find(provider) != partOf.end() && closure.count(provider) == 0u) {
            Issue issue = compositionIssue(IssueCode::CompositionProviderOutside, "providerPartIds", composition, slot, k);
            issue.reference = provider;
            reporter.report(issue);
        }
    }
}

void collectNamedAssets(const CompositionCells& cells, pma::Vector<AssetKey>& named) {
    named.clear();
    collectNamedAssets(cells.parents, named);
    collectNamedAssets(cells.children, named);
    collectNamedAssets(cells.followers, named);
    collectNamedAssets(cells.providers, named);
    std::sort(named.begin(), named.end(), assetBefore);
    named.erase(std::unique(named.begin(), named.end()), named.end());
}

// The resident fragments of the assets the composition's cells name agree
// on their conventions, in frame order against the first authoring one.
void checkCompositionConventions(const Context& ctx,
                                 Reporter& reporter,
                                 PersistentId composition,
                                 LengthType slot,
                                 const pma::Vector<AssetKey>& named) {
    ConventionReferences references;
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        if (!namesAsset(named, assetOf(*frame.fragment))) {
            continue;
        }
        reporter.setFrame(*frame.fragment);
        checkConventions(frame, references, nullptr, [&](const char* field) {
            reporter.report(compositionIssue(IssueCode::DescriptorMismatch, field, composition, slot, 0u));
        });
    }
}

}  // namespace

Issue compositionIssue(IssueCode code, const char* field, PersistentId composition, LengthType slot, LengthType at) {
    Issue issue = makeIssue(code, 0u, field);
    issue.object = composition;
    issue.index = slot;
    issue.subIndex = at;
    return issue;
}

void checkCompositions(const Context& ctx, Reporter& reporter) {
    const bool references = ctx.config.selects(IssueType::References);
    const bool lodClosure = ctx.config.selects(IssueType::LODClosure);
    const bool conventions = ctx.config.selects(IssueType::Conventions);
    const bool hierarchy = ctx.config.selects(IssueType::Hierarchy);
    // Built only while a code reading it is selected.
    auto closure = impl::makeHashed<PidSet>(ctx.alloc);
    auto rootOf = impl::makeHashed<PidToPid>(ctx.alloc);
    auto walk = impl::makeVec<PidToPid::value_type*>(ctx.alloc);
    auto named = impl::makeVec<AssetKey>(ctx.alloc);
    LodMapScratch lodMap{impl::makeVec<ListedAsset>(ctx.alloc), impl::makeVec<const Frame*>(ctx.alloc)};
    BindingScratch bindings = makeBindingScratch(ctx.alloc);
    ChainIndex composedChains = makeChainIndex(ctx.alloc);
    auto attachedBy = impl::makeHashed<PidToLength>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        reporter.setFrame(f);
        if (!unitAdmitted(ctx, ctx.frames[fx], dna3::units::compositionIdTable, 0u)) {
            continue;
        }
        const PidToPart& partOf = ctx.parts();
        const auto compositions = f.compositions();
        const auto ids = compositions.ids();
        const auto parentLists = compositions.attachmentParentPartIds();
        const auto childLists = compositions.attachmentChildPartIds();
        const auto followerLists = compositions.followerPartIds();
        const auto providerLists = compositions.providerPartIds();
        const auto modeLists = compositions.correspondenceModes();
        const auto assetLists = compositions.memberAssetIds();
        const auto lodLists = compositions.memberLods();
        forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType i) {
            if (isNull(ids[i])) {
                return;
            }
            const auto parents = parentLists[i];
            const auto children = childLists[i];
            const auto followers = followerLists[i];
            const auto providers = providerLists[i];
            const auto modes = modeLists[i];
            if (parents.length() != children.length() || followers.length() != providers.length() ||
                followers.length() != modes.length()) {
                return;
            }
            closure.clear();
            if (references) {
                collectClosure(ctx, partOf, children, closure, rootOf, walk, named);
            }
            const CompositionCells cells{parents, children, followers, providers, modes};
            if (hierarchy) {
                collectComposedChains(ctx, cells, composedChains, attachedBy);
            }
            checkCompositionEdges(ctx, reporter, composedChains, ids[i], i, parents, children, closure);
            checkCompositionPairs(ctx, reporter, partOf, ids[i], i, followers, providers, modes, closure);
            BindingCheck check{ctx, reporter, ids[i], i, cells, bindings};
            checkCompositionBindings(check);
            if (conventions || lodClosure) {
                collectNamedAssets(cells, named);
            }
            if (conventions) {
                checkCompositionConventions(ctx, reporter, ids[i], i, named);
                reporter.setFrame(f);
            }
            if (lodClosure) {
                checkCompositionLodMap(ctx,
                                       reporter,
                                       CompositionLodMap{&f, ids[i], i, &named, assetLists[i], lodLists[i]},
                                       lodMap);
            }
        });
    }
}

}  // namespace validation

}  // namespace dna3algo
