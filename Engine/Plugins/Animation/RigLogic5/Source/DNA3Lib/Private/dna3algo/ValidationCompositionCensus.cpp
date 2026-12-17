// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/ValidationCompositions.h"
#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Objects.h>
#include <dna3/views/PartMemberRoles.h>
#include <dna3/views/PartMembers.h>
#include <dna3/views/PartRoles.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

using PidToRole = pma::UnorderedMap<PersistentId, RoleRead>;

// Each role id a fragment of its asset and fragment keys, read where
// roleOf's slot lookup finds it in the first such frame.
PidToRole collectRoles(const Context& ctx) {
    auto roles = impl::makeHashed<PidToRole>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const dna3::Fragment& f = *ctx.frames[fx].fragment;
        const auto table = f.partRoles();
        const auto ids = table.ids();
        const auto length = ids.length();
        for (std::size_t s = 0; s < length; ++s) {
            const PersistentId role = ids[s];
            if (isNull(role) || f.assetId() != role.assetId() || f.fragmentId() != role.fragmentId() || roles.count(role) != 0u) {
                continue;
            }
            const auto slot = slotOf(ids, role);
            const RoleRead read{true, impl::rowOf(table.names(), slot), cellAt(table.types(), slot)};
            roles.emplace(role, read);
        }
    }
    return roles;
}

// Calls `visit(bindings, member, role)` for each entry of frame `fx`'s
// part member roles giving a Joint member of a part the frame holds a role.
template<class TVisit>
void forEachJointRole(const Context& ctx, CompositionCensus& census, std::size_t fx, TVisit visit) {
    const auto entries = ctx.frames[fx].fragment->partMemberRoles();
    const auto partIds = entries.partIds();
    const auto memberIds = entries.memberIds();
    const auto roleIds = entries.partRoleIds();
    auto numEntries = partIds.length() < memberIds.length() ? partIds.length() : memberIds.length();
    numEntries = roleIds.length() < numEntries ? roleIds.length() : numEntries;
    for (std::size_t e = 0; e < numEntries; ++e) {
        const PersistentId member = memberIds[e];
        const auto part = isNull(partIds[e]) ? ctx.parts().end() : ctx.parts().find(partIds[e]);
        if (part == ctx.parts().end() || part->second.frame != fx || isNull(member) ||
            member.objectType() != dna3::objects::Joint || isNull(roleIds[e])) {
            continue;
        }
        const auto bindings = census.parts.find(part->first);
        if (bindings != census.parts.end()) {
            visit(bindings->second, member, roleIds[e]);
        }
    }
}

// Calls `visit(bindings, list)` for each Joint listing frame `fx` gives a
// part it holds.
template<class TVisit>
void forEachJointListing(const Context& ctx, CompositionCensus& census, std::size_t fx, TVisit visit) {
    const auto members = ctx.frames[fx].fragment->partMembers();
    const auto partIds = members.partIds();
    const auto objectTypes = members.objectTypes();
    const auto lists = members.memberIds();
    auto numEntries = partIds.length() < objectTypes.length() ? partIds.length() : objectTypes.length();
    numEntries = lists.length() < numEntries ? lists.length() : numEntries;
    for (std::size_t e = 0; e < numEntries; ++e) {
        const auto part = isNull(partIds[e]) ? ctx.parts().end() : ctx.parts().find(partIds[e]);
        if (part == ctx.parts().end() || part->second.frame != fx || objectTypes[e] != dna3::objects::Joint) {
            continue;
        }
        const auto bindings = census.parts.find(part->first);
        if (bindings != census.parts.end()) {
            visit(bindings->second, lists[e]);
        }
    }
}

// Places each part's span at the running total of the lengths counted
// into it, its length reset for the fill; returns the total.
template<class TSpanOf>
std::size_t placeSpans(CompositionCensus& census, TSpanOf spanOf) {
    std::size_t total = 0;
    for (auto& part : census.parts) {
        CensusSpan& span = spanOf(part.second);
        span.begin = total;
        total += span.length;
        span.length = 0;
    }
    return total;
}

void collectRoleEntries(const Context& ctx, CompositionCensus& census) {
    const PidToRole roles = collectRoles(ctx);
    const auto count = [](PartBindings& part, PersistentId, PersistentId) { ++part.roles.length; };
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        forEachJointRole(ctx, census, fx, count);
    }
    const std::size_t total = placeSpans(census, [](PartBindings& part) -> CensusSpan& { return part.roles; });
    census.roleEntries.resize(total);
    census.heldOrder.resize(total);
    const auto fill = [&](PartBindings& part, PersistentId member, PersistentId role) {
        const auto found = roles.find(role);
        const RoleRead read =
            found == roles.end() ? RoleRead{false, n2io::Buffer<const char>{}, dna3::PartRoleType::Invalid} : found->second;
        census.roleEntries[part.roles.begin + part.roles.length++] = JointRole{member, read};
    };
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        forEachJointRole(ctx, census, fx, fill);
    }
}

// A list's length as a census count; the cast narrows only where
// std::size_t is 32 bits wide.
std::size_t lengthOf(n2io::Buffer<const PersistentId> list) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto length = static_cast<std::size_t>(list.length());
    N2IO_IGNORE_USELESS_CAST_POP
    return length;
}

void collectListings(const Context& ctx, CompositionCensus& census) {
    const auto count = [](PartBindings& part, n2io::Buffer<const PersistentId> list) { part.listing.length += lengthOf(list); };
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        forEachJointListing(ctx, census, fx, count);
    }
    census.listedJoints.resize(placeSpans(census, [](PartBindings& part) -> CensusSpan& { return part.listing; }));
    const auto fill = [&](PartBindings& part, n2io::Buffer<const PersistentId> list) {
        std::copy(list.data(),
                  list.data() + list.length(),
                  census.listedJoints.begin() + static_cast<std::ptrdiff_t>(part.listing.begin + part.listing.length));
        part.listing.length += lengthOf(list);
    };
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        forEachJointListing(ctx, census, fx, fill);
    }
}

bool endpointUndecided(const CompositionCensus& census, const PartBindings& part) {
    for (std::size_t r = part.roles.begin; r < part.roles.begin + part.roles.length; ++r) {
        const RoleRead& role = census.roleEntries[r].role;
        if (!role.held || role.type == dna3::PartRoleType::ChainEnd) {
            return false;
        }
    }
    std::size_t listed = 0;
    for (std::size_t j = part.listing.begin; j < part.listing.begin + part.listing.length; ++j) {
        listed += isNull(census.listedJoints[j]) ? 0u : 1u;
    }
    return listed != 1u;
}

// Orders the part's held role entries in heldOrder and reads its facts.
void orderRoles(CompositionCensus& census, PartBindings& part) {
    const auto first = census.heldOrder.begin() + static_cast<std::ptrdiff_t>(part.roles.begin);
    part.numHeld = 0;
    part.numPlain = 0;
    for (std::size_t r = part.roles.begin; r < part.roles.begin + part.roles.length; ++r) {
        const RoleRead& role = census.roleEntries[r].role;
        if (role.held) {
            first[static_cast<std::ptrdiff_t>(part.numHeld++)] = r;
            part.numPlain += role.type == dna3::PartRoleType::Plain ? 1u : 0u;
        }
    }
    const auto last = first + static_cast<std::ptrdiff_t>(part.numHeld);
    // Stored order among one role's entries; std::sort, as stable_sort's
    // buffer would come from the default resource.
    std::sort(first, last, [&census](std::size_t a, std::size_t b) {
        const RoleRead& roleA = census.roleEntries[a].role;
        const RoleRead& roleB = census.roleEntries[b].role;
        return roleBefore(roleA, roleB) || (!roleBefore(roleB, roleA) && a < b);
    });
    part.repeatsAPlainRole = std::adjacent_find(first, last, [&census](std::size_t a, std::size_t b) {
                                 const RoleRead& role = census.roleEntries[a].role;
                                 return role.type == dna3::PartRoleType::Plain && !roleBefore(role, census.roleEntries[b].role);
                             }) != last;
    part.endpointUndecided = endpointUndecided(census, part);
}

void collectPartChains(const Context& ctx, CompositionCensus& census) {
    const PidToPart& partOf = ctx.parts();
    const auto parentOf = [&partOf](PersistentId part, PersistentId* parent) {
        const auto found = partOf.find(part);
        if (found == partOf.end() || isNull(found->second.parent)) {
            return false;
        }
        *parent = found->second.parent;
        return true;
    };
    for (const auto& part : partOf) {
        addChain(census.partChains, part.first, parentOf);
    }
    indexChains(census.partChains, ctx.alloc);
}

}  // namespace

bool roleBefore(const RoleRead& a, const RoleRead& b) {
    if (a.type != b.type) {
        return static_cast<std::uint8_t>(a.type) < static_cast<std::uint8_t>(b.type);
    }
    if (a.type != dna3::PartRoleType::Plain) {
        return false;
    }
    return std::lexicographical_compare(a.word.data(),
                                        a.word.data() + a.word.length(),
                                        b.word.data(),
                                        b.word.data() + b.word.length());
}

CompositionCensus makeCompositionCensus(const pma::PolyAllocator<char>& alloc) {
    return CompositionCensus{impl::makeHashed<PidToBindings>(alloc),
                             impl::makeVec<JointRole>(alloc),
                             impl::makeVec<std::size_t>(alloc),
                             impl::makeVec<PersistentId>(alloc),
                             makeChainIndex(alloc)};
}

namespace {

CompositionCensus collectCompositionCensus(const Context& ctx) {
    CompositionCensus census = makeCompositionCensus(ctx.alloc);
    if (selectsAny(ctx.config, {IssueType::Hierarchy, IssueType::Shapes})) {
        const PartBindings unread{CensusSpan{0u, 0u}, 0u, 0u, false, false, CensusSpan{0u, 0u}};
        for (const auto& part : ctx.parts()) {
            census.parts.emplace(part.first, unread);
        }
        collectRoleEntries(ctx, census);
        collectListings(ctx, census);
        for (auto& part : census.parts) {
            orderRoles(census, part.second);
        }
    }
    if (ctx.config.selects(IssueType::Writers)) {
        collectPartChains(ctx, census);
    }
    return census;
}

}  // namespace

const CompositionCensus& Context::compositionCensus() const {
    return cachedCompositionCensus.fill(*this, &collectCompositionCensus);
}

BindingScratch makeBindingScratch(const pma::PolyAllocator<char>& alloc) {
    return BindingScratch{impl::makeHashed<PidToLength>(alloc),
                          makeChainIndex(alloc),
                          impl::makeVec<Hang>(alloc),
                          impl::makeHashed<PidToPid>(alloc)};
}

}  // namespace validation

}  // namespace dna3algo
