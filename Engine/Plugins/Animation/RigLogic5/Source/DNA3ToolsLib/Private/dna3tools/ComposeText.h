// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3tools/Compose.h>

#include <dna3algo/Characterization.h>
#include <dna3algo/Names.h>
#include <dna3algo/Types.h>

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/Views.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// What `dna3-compose` prints of one composition: the bindings the resolver
// delivered, kept in delivery order, and the text over them.

namespace dna3tools {

N2IO_IGNORE_WEAK_VTABLES_PUSH

// Appends each binding a delivery hands it and clears nothing: one per call.
struct CollectingBindingEnumerator final : dna3algo::BindingEnumerator {
    bool visit(const dna3algo::Attachment& attachment) override {
        attachments.push_back(attachment);
        return true;
    }

    bool visit(const dna3algo::Following& following) override {
        followers.push_back(following);
        return true;
    }

    std::vector<dna3algo::Attachment> attachments;
    std::vector<dna3algo::Following> followers;
};

N2IO_IGNORE_WEAK_VTABLES_POP

namespace impl {

inline void appendId(std::string& out, const n2io::PersistentId& id) {
    out += std::to_string(id.assetId());
    out += ':';
    out += std::to_string(id.fragmentId());
    out += '/';
    out += std::to_string(id.ordinal());
}

// The object as `asset:fragment/ordinal` and, after a space, its stored
// name when it has one (the first 256 bytes of a longer one).
N2IO_IGNORE_USELESS_CAST_PUSH
inline void appendObject(std::string& out, const dna3::DNA& database, const n2io::PersistentId& object) {
    appendId(out, object);
    const auto name = dna3algo::objectName(database, object);
    const n2io::LengthType length = name.length();
    if (length != 0u) {
        out += ' ';
        out.append(name.data(), static_cast<std::size_t>(length < 256u ? length : 256u));
    }
}
N2IO_IGNORE_USELESS_CAST_POP

inline const char* correspondenceModeName(dna3::CorrespondenceMode mode) {
    switch (mode) {
    case dna3::CorrespondenceMode::Positional:
        return "Positional";
    case dna3::CorrespondenceMode::Role:
        return "Role";
    case dna3::CorrespondenceMode::Invalid:
        break;
    }
    return "Invalid";
}

// `visit(follower, provider, mode)` per follower pair of the composition
// in stored order, while every list of the group holds it; none when no
// loaded fragment keys the composition. Presentation of the cells as
// stored, no judgement: the resolver's verdict says what they are worth.
template<typename TVisit>
void forEachPair(const dna3::DNA& database, const n2io::PersistentId& composition, TVisit&& visit) {
    const dna3::Fragment* owner = database.find(composition.assetId(), composition.fragmentId());
    if (owner == nullptr) {
        return;
    }
    const auto compositions = owner->compositions();
    const auto slot = compositions.ids().slot(composition);
    const auto followers = compositions.followerPartIds();
    const auto providers = compositions.providerPartIds();
    const auto modes = compositions.correspondenceModes();
    if (slot == n2io::kInvalidSlot || slot >= followers.length() || slot >= providers.length() || slot >= modes.length()) {
        return;
    }
    const auto pairFollowers = followers[slot];
    const auto pairProviders = providers[slot];
    const auto pairModes = modes[slot];
    auto numEntries = pairFollowers.length() < pairProviders.length() ? pairFollowers.length() : pairProviders.length();
    numEntries = numEntries < pairModes.length() ? numEntries : pairModes.length();
    for (n2io::LengthType k = 0; k < numEntries; ++k) {
        visit(pairFollowers[k], pairProviders[k], pairModes[k]);
    }
}

inline const char* completenessName(dna3algo::Completeness completeness) {
    switch (completeness) {
    case dna3algo::Completeness::Complete:
        return "Complete";
    case dna3algo::Completeness::Partial:
        return "Partial";
    case dna3algo::Completeness::Broken:
        return "Broken";
    }
    return "Invalid";
}

}  // namespace impl

// Text form: the completeness, one line per attachment, one line per
// follower pair of the composition - its follower and provider parts and
// the stored correspondence mode - one line per following, and the
// resolver's verdict; an object prints as `asset:fragment/ordinal`
// followed by its stored name when it has one.
inline std::string summary(const ComposeReport& report, const dna3::DNA& database, const CollectingBindingEnumerator& collected) {
    std::string out;
    out += "completeness: ";
    out += impl::completenessName(report.completeness);
    out += "\nattachments (";
    out += std::to_string(collected.attachments.size());
    out += "):\n";
    for (const auto& attachment : collected.attachments) {
        out += "  ";
        impl::appendObject(out, database, attachment.childJoint);
        out += " -> ";
        impl::appendObject(out, database, attachment.parentJoint);
        out += '\n';
    }
    std::uint32_t numPairs = 0;
    impl::forEachPair(database,
                      report.composition,
                      [&](const n2io::PersistentId&, const n2io::PersistentId&, dna3::CorrespondenceMode) { ++numPairs; });
    out += "pairs (";
    out += std::to_string(numPairs);
    out += "):\n";
    impl::forEachPair(database,
                      report.composition,
                      [&](const n2io::PersistentId& follower, const n2io::PersistentId& provider, dna3::CorrespondenceMode mode) {
                          out += "  ";
                          impl::appendObject(out, database, follower);
                          out += " -> ";
                          impl::appendObject(out, database, provider);
                          out += ' ';
                          out += impl::correspondenceModeName(mode);
                          out += '\n';
                      });
    out += "followers (";
    out += std::to_string(collected.followers.size());
    out += "):\n";
    for (const auto& following : collected.followers) {
        out += "  ";
        impl::appendObject(out, database, following.followerJoint);
        out += " -> ";
        impl::appendObject(out, database, following.providerJoint);
        out += '\n';
    }
    out += "resolver: ";
    out += dna3algo::statusName(report.bindings.status);
    out += '\n';
    return out;
}

}  // namespace dna3tools
