// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/RigMotion.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>

#include <arrayview/ArrayView.h>

#include <n2io/PersistentId.h>

#include <cstddef>

namespace dna3algo {
namespace impl {

namespace {

// Whether `joint`'s chain reaches a root through joints of the set, at most
// one step per joint (a longer walk is a cycle); every joint of a chain
// found reaching one joins `reaching`.
bool reachesRoot(n2io::PersistentId joint, const RigHierarchy& hierarchy, PidSet* reaching) {
    const ParentMap& parents = hierarchy.parents;
    auto cursor = parents.find(joint);
    for (std::size_t steps = 0; steps <= parents.size() && cursor != parents.end(); ++steps) {
        if (cursor->second == cursor->first || reaching->count(cursor->first) != 0u) {
            for (auto walked = parents.find(joint); walked != parents.end() && walked != cursor;
                 walked = parents.find(walked->second)) {
                reaching->insert(walked->first);
            }
            return true;
        }
        cursor = parents.find(cursor->second);
    }
    return false;
}

RigHierarchy hierarchyOf(av::ConstArrayView<const dna3::Fragment*> fragments, const pma::PolyAllocator<char>& alloc) {
    RigHierarchy hierarchy{makeHashed<ParentMap>(alloc), true};
    for (std::size_t f = 0; f < fragments.size() && hierarchy.closed; ++f) {
        hierarchy.closed = collectJointParents(*fragments[f], alloc, [](n2io::PersistentId) { return true; }, &hierarchy.parents);
    }
    auto reaching = makeHashed<PidSet>(alloc);
    for (auto entry = hierarchy.parents.begin(); entry != hierarchy.parents.end() && hierarchy.closed; ++entry) {
        hierarchy.closed = reachesRoot(entry->first, hierarchy, &reaching);
    }
    return hierarchy;
}

RigPlan planOver(const RigMotion& motion,
                 av::ConstArrayView<const dna3::Fragment*> fragments,
                 const pma::PolyAllocator<char>& alloc) {
    if (!isRigid(motion)) {
        return RigPlan{motion, RigHierarchy{makeHashed<ParentMap>(alloc), true}};
    }
    return RigPlan{motion, hierarchyOf(fragments, alloc)};
}

}  // namespace

RigPlan planOf(const RigMotion& motion, const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment* const subject = &fragment;
    return planOver(motion, av::ConstArrayView<const dna3::Fragment*>{&subject, 1u}, alloc);
}

RigPlan planOf(const RigMotion& motion, const dna3::DNA& dna, const pma::PolyAllocator<char>& alloc) {
    return planOver(motion, dna.fragments(), alloc);
}

}  // namespace impl
}  // namespace dna3algo
