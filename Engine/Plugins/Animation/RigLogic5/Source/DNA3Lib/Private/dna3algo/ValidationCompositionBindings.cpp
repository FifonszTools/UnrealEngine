// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Common.h"
#include "dna3algo/ValidationCompositions.h"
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

namespace {

// A part cell of the composition with the validated fragment keying it;
// `fragment` null for a cell naming no member (impl::namesMember) and for
// a part no validated fragment holds.
struct HeldPart {
    const dna3::Fragment* fragment;
    PersistentId id;
};

HeldPart heldPart(const BindingCheck& check, PersistentId cell) {
    const auto& partOf = check.ctx.parts();
    const auto found = impl::namesMember(check.composition, cell) ? partOf.find(cell) : partOf.end();
    return HeldPart{found == partOf.end() ? nullptr : check.ctx.frames[found->second.frame].fragment, cell};
}

// A pair's two parts as heldPart reads them.
struct PairParts {
    HeldPart follower;
    HeldPart provider;
};

const PartBindings& bindingsOf(const BindingCheck& check, const HeldPart& part) {
    return check.ctx.compositionCensus().parts.find(part.id)->second;
}

void collectFirstPairs(const CompositionCells& cells, PidToLength& firstPair) {
    firstPair.clear();
    const auto numPairs = cells.followers.length();
    for (LengthType k = 0; k < numPairs; ++k) {
        if (!isNull(cells.followers[k])) {
            firstPair.emplace(cells.followers[k], k);
        }
    }
}

// Whether pair `k` is the first pair of its non-null follower.
bool firstOfItsFollower(const BindingCheck& check, LengthType k) {
    const auto found = check.scratch.firstPair.find(check.cells.followers[k]);
    return found != check.scratch.firstPair.end() && found->second == k;
}

// The chains from each first pair's provider to the provider of the first
// pair it follows in, and on; a part following in no pair ends one.
void collectFollowerChains(const BindingCheck& check) {
    ChainIndex& chains = check.scratch.followerChains;
    clearChains(chains);
    const auto providerOf = [&check](PersistentId part, PersistentId* provider) {
        const auto found = check.scratch.firstPair.find(part);
        if (found == check.scratch.firstPair.end()) {
            return false;
        }
        *provider = check.cells.providers[found->second];
        return true;
    };
    const auto numPairs = check.cells.followers.length();
    for (LengthType k = 0; k < numPairs; ++k) {
        if (firstOfItsFollower(check, k)) {
            addChain(chains, check.cells.providers[k], providerOf);
        }
    }
    indexChains(chains, check.ctx.alloc);
}

// The first held role entry of `part` giving `role`; nullptr when none.
const JointRole* firstInRole(const CompositionCensus& census, const PartBindings& part, const RoleRead& role) {
    const auto first = census.heldOrder.begin() + static_cast<std::ptrdiff_t>(part.roles.begin);
    const auto last = first + static_cast<std::ptrdiff_t>(part.numHeld);
    const auto found = std::lower_bound(first, last, role, [&census](std::size_t entry, const RoleRead& sought) {
        return roleBefore(census.roleEntries[entry].role, sought);
    });
    if (found == last || roleBefore(role, census.roleEntries[*found].role)) {
        return nullptr;
    }
    return &census.roleEntries[*found];
}

// Records `follower` copying `provider`; false when it already copies
// another joint.
bool follow(PidToPid& followed, PersistentId follower, PersistentId provider) {
    if (isNull(follower) || isNull(provider)) {
        return true;
    }
    const auto placed = followed.emplace(follower, provider);
    return placed.second || placed.first->second == provider;
}

// Whether every Plain role of `of` is one `on` gives.
bool plainRolesGiven(const CompositionCensus& census, const PartBindings& of, const PartBindings& on) {
    for (std::size_t r = of.roles.begin; r < of.roles.begin + of.roles.length; ++r) {
        const RoleRead& role = census.roleEntries[r].role;
        if (role.type == dna3::PartRoleType::Plain && firstInRole(census, on, role) == nullptr) {
            return false;
        }
    }
    return true;
}

// Whether the Role pair's two sides correspond: no held Plain role
// repeated within a side and, both sides' roles held, the two sides giving
// one set of Plain roles, not empty; its followings recorded. With no
// repeat, a side giving each Plain role of the other and as many gives the
// same set.
bool rolesCorrespond(BindingCheck& check, const PairParts& pair) {
    const CompositionCensus& census = check.ctx.compositionCensus();
    const PartBindings& follower = bindingsOf(check, pair.follower);
    const PartBindings& provider = bindingsOf(check, pair.provider);
    if (follower.repeatsAPlainRole || provider.repeatsAPlainRole) {
        return false;
    }
    if (follower.numHeld != follower.roles.length || provider.numHeld != provider.roles.length) {
        return true;
    }
    if (follower.numPlain == 0u || follower.numPlain != provider.numPlain || !plainRolesGiven(census, follower, provider)) {
        return false;
    }
    bool single = true;
    for (std::size_t r = follower.roles.begin; r < follower.roles.begin + follower.roles.length && single; ++r) {
        const JointRole* provided = firstInRole(census, provider, census.roleEntries[r].role);
        single = provided == nullptr || follow(check.scratch.followed, census.roleEntries[r].joint, provided->joint);
    }
    return single;
}

// Whether the Positional pair's two listings are one length; its
// followings recorded rank for rank.
bool ranksCorrespond(BindingCheck& check, const PairParts& pair) {
    const CompositionCensus& census = check.ctx.compositionCensus();
    const CensusSpan follower = bindingsOf(check, pair.follower).listing;
    const CensusSpan provider = bindingsOf(check, pair.provider).listing;
    if (follower.length != provider.length) {
        return false;
    }
    bool single = true;
    for (std::size_t rank = 0; rank < follower.length && single; ++rank) {
        single = follow(check.scratch.followed,
                        census.listedJoints[follower.begin + rank],
                        census.listedJoints[provider.begin + rank]);
    }
    return single;
}

void checkFollowerCycles(const BindingCheck& check) {
    collectFollowerChains(check);
    const auto numPairs = check.cells.followers.length();
    for (LengthType k = 0; k < numPairs && check.reporter.keepWalking(); ++k) {
        const auto follower = check.cells.followers[k];
        if (!firstOfItsFollower(check, k) || !chainHolds(check.scratch.followerChains, check.cells.providers[k], follower)) {
            continue;
        }
        Issue issue = compositionIssue(IssueCode::CompositionFollowerCycle, "providerPartIds", check.composition, check.slot, k);
        issue.reference = follower;
        check.reporter.report(issue);
    }
}

bool hangBefore(const Hang& a, const Hang& b) {
    if (a.parent.hi != b.parent.hi) {
        return a.parent.hi < b.parent.hi;
    }
    if (a.parent.lo != b.parent.lo) {
        return a.parent.lo < b.parent.lo;
    }
    return a.enter < b.enter;
}

// The edges whose child the composition names as a member and some part
// chain holds, by parent and enter; a hang inside another of its parent
// dropped: the spans of one forest nest or part, so the rest part.
void collectHangs(const BindingCheck& check) {
    const ChainIndex& chains = check.ctx.compositionCensus().partChains;
    pma::Vector<Hang>& hangs = check.scratch.hangs;
    hangs.clear();
    const auto numEdges = check.cells.parents.length();
    for (LengthType e = 0; e < numEdges; ++e) {
        const auto child = check.cells.children[e];
        const auto node = impl::namesMember(check.composition, child) ? chains.nodeOf.find(child) : chains.nodeOf.end();
        if (node != chains.nodeOf.end()) {
            hangs.push_back(Hang{check.cells.parents[e], chains.enter[node->second], chains.leave[node->second]});
        }
    }
    std::sort(hangs.begin(), hangs.end(), hangBefore);
    std::size_t kept = 0;
    for (std::size_t h = 0; h < hangs.size(); ++h) {
        const bool inside = kept != 0u && hangs[kept - 1u].parent == hangs[h].parent && hangs[h].enter < hangs[kept - 1u].leave;
        if (!inside) {
            hangs[kept++] = hangs[h];
        }
    }
    hangs.resize(kept);
}

// Whether an edge whose parent is `pair`'s provider hangs a subtree holding
// its follower.
bool hangsUnder(const BindingCheck& check, const PairParts& pair) {
    const ChainIndex& chains = check.ctx.compositionCensus().partChains;
    const auto follower = chains.nodeOf.find(pair.follower.id);
    if (follower == chains.nodeOf.end()) {
        return false;
    }
    const std::size_t at = chains.enter[follower->second];
    const Hang sought{pair.provider.id, at, at};
    const auto& hangs = check.scratch.hangs;
    const auto above = std::upper_bound(hangs.begin(), hangs.end(), sought, hangBefore);
    if (above == hangs.begin()) {
        return false;
    }
    const Hang& hang = *(above - 1);
    return hang.parent == pair.provider.id && at < hang.leave;
}

void checkDoubleTransforms(const BindingCheck& check) {
    collectHangs(check);
    const auto numPairs = check.cells.followers.length();
    for (LengthType k = 0; k < numPairs && check.reporter.keepWalking(); ++k) {
        const PairParts pair{heldPart(check, check.cells.followers[k]), HeldPart{nullptr, check.cells.providers[k]}};
        if (pair.follower.fragment == nullptr || !impl::namesMember(check.composition, pair.provider.id) ||
            !hangsUnder(check, pair)) {
            continue;
        }
        Issue issue =
            compositionIssue(IssueCode::CompositionDoubleTransform, "followerPartIds", check.composition, check.slot, k);
        issue.reference = pair.follower.id;
        check.reporter.report(issue);
    }
}

void checkEndpoints(BindingCheck& check) {
    const auto numEdges = check.cells.parents.length();
    for (LengthType e = 0; e < numEdges && check.reporter.keepWalking(); ++e) {
        const HeldPart parent = heldPart(check, check.cells.parents[e]);
        if (parent.fragment == nullptr || !impl::namesMember(check.composition, check.cells.children[e]) ||
            !bindingsOf(check, parent).endpointUndecided) {
            continue;
        }
        Issue issue = compositionIssue(IssueCode::CompositionEndpointUndecided,
                                       "attachmentParentPartIds",
                                       check.composition,
                                       check.slot,
                                       e);
        issue.reference = parent.id;
        check.reporter.report(issue);
    }
}

// Whether pair `k` corresponds under its mode; an Invalid mode is
// CompositionCorrespondenceInvalid's and corresponds here.
bool pairCorresponds(BindingCheck& check, const PairParts& pair, LengthType k) {
    if (check.cells.modes[k] == dna3::CorrespondenceMode::Role) {
        return rolesCorrespond(check, pair);
    }
    if (check.cells.modes[k] == dna3::CorrespondenceMode::Positional) {
        return ranksCorrespond(check, pair);
    }
    return true;
}

void checkCorrespondences(BindingCheck& check) {
    check.scratch.followed.clear();
    const auto numPairs = check.cells.followers.length();
    for (LengthType k = 0; k < numPairs && check.reporter.keepWalking(); ++k) {
        const PairParts pair{heldPart(check, check.cells.followers[k]), heldPart(check, check.cells.providers[k])};
        if (pair.follower.fragment == nullptr || pair.provider.fragment == nullptr || !firstOfItsFollower(check, k) ||
            pairCorresponds(check, pair, k)) {
            continue;
        }
        Issue issue =
            compositionIssue(IssueCode::CompositionFollowerCorrespondence, "followerPartIds", check.composition, check.slot, k);
        issue.reference = pair.follower.id;
        check.reporter.report(issue);
    }
}

}  // namespace

void checkCompositionBindings(BindingCheck& check) {
    const ValidationConfig& config = check.ctx.config;
    if (selectsAny(config, {IssueType::Graphs, IssueType::Shapes})) {
        collectFirstPairs(check.cells, check.scratch.firstPair);
    }
    if (config.selects(IssueType::Graphs)) {
        checkFollowerCycles(check);
    }
    if (config.selects(IssueType::Writers)) {
        checkDoubleTransforms(check);
    }
    if (config.selects(IssueType::Hierarchy)) {
        checkEndpoints(check);
    }
    if (config.selects(IssueType::Shapes)) {
        checkCorrespondences(check);
    }
}

}  // namespace validation

}  // namespace dna3algo
