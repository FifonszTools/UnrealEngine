// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// The whole-rig transform as its rewrite reads it, the set its rigid part
// is checked on, and its verdict on one fragment.

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/FrameColumns.h"
#include "dna3algo/Types.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>

#include <tdm/Quat.h>
#include <tdm/Transforms.h>
#include <tdm/Types.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

// The transform split as the rewrite applies it: lengths scale about the
// origin first (the length columns), then the rigid part maps a scaled
// point y to R * (y - scale * pivot) + pivot + translation and a direction
// v to R * v.
struct RigMotion {
    float scale;
    tdm::fquat rotation;  // normalized
    tdm::fvec3 scaledPivot;
    tdm::fvec3 landing;  // pivot + translation
    tdm::fvec3 shift;    // the rigid part's point offset where nothing rotates: (pivot - scaledPivot) + translation
    bool scales;
    bool rotates;
    bool moves;  // where nothing rotates, the rigid part shifts a point
};

// False for values InvalidConfig refuses.
bool motionOf(const tdm::fvec3& translation,
              const tdm::fvec4& rotation,
              const tdm::fvec3& scale,
              const tdm::fvec3& pivot,
              RigMotion* motion);

inline bool isRigid(const RigMotion& motion) {
    return motion.rotates || motion.moves;
}

inline bool isIdentity(const RigMotion& motion) {
    return !motion.scales && !isRigid(motion);
}

inline tdm::fvec3 rotated(const tdm::fvec3& v, const RigMotion& motion) {
    return motion.rotates ? tdm::rotate(v, motion.rotation) : v;
}

// A point already scaled about the origin, through the rigid part.
inline tdm::fvec3 placed(const tdm::fvec3& y, const RigMotion& motion) {
    return motion.rotates ? tdm::rotate(y - motion.scaledPivot, motion.rotation) + motion.landing : y + motion.shift;
}

// The joints of the transformed set with their parents, and whether the
// hierarchy closes in the set: no joint is defined twice, every joint that
// is no root has a joint of the set for its parent and its chain reaches a
// root - a joint hanging from anything else, or in a cycle, would not move
// with its hierarchy.
struct RigHierarchy {
    ParentMap parents;
    bool closed;
};

inline bool isRoot(const RigHierarchy& hierarchy, n2io::PersistentId joint) {
    const auto entry = hierarchy.parents.find(joint);
    return entry != hierarchy.parents.end() && entry->second == joint;
}

// A non-null id naming no joint of the set: whether it is a root is
// unknown, so a rotation cannot tell what it would have to rewrite of it.
inline bool isOutside(const RigHierarchy& hierarchy, n2io::PersistentId joint) {
    return !isNull(joint) && hierarchy.parents.count(joint) == 0u;
}

inline bool namesRoot(n2io::Buffer<const n2io::PersistentId> joints, const RigHierarchy& hierarchy) {
    for (n2io::LengthType i = 0; i < joints.length(); ++i) {
        if (isRoot(hierarchy, joints[i])) {
            return true;
        }
    }
    return false;
}

inline bool namesOutside(n2io::Buffer<const n2io::PersistentId> joints, const RigHierarchy& hierarchy) {
    for (n2io::LengthType i = 0; i < joints.length(); ++i) {
        if (isOutside(hierarchy, joints[i])) {
            return true;
        }
    }
    return false;
}

// The transform and what it reads of the set it moves, once. Only the rigid
// part reads the hierarchy - under a motion that is not rigid it is empty
// and closed.
struct RigPlan {
    RigMotion motion;
    RigHierarchy hierarchy;
};

RigPlan planOf(const RigMotion& motion, const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);
RigPlan planOf(const RigMotion& motion, const dna3::DNA& dna, const pma::PolyAllocator<char>& alloc);

// The transform's verdict on one fragment, nothing written: Ok with data 1
// where it would rewrite the fragment, Ok with data 0 where it would
// rewrite nothing of it, else its refusal.
Result checkTransform(const dna3::Fragment& fragment, const RigPlan& plan, const pma::PolyAllocator<char>& alloc);

// The transform of one fragment, ImmutableBacking where it cannot be
// written, and of the fragments of a set, under the plan made over them.
Result transformFragment(dna3::Fragment* fragment, const RigPlan& plan, const pma::PolyAllocator<char>& alloc);
Result transformSet(dna3::DNA* dna, const RigPlan& plan, dna3::MemoryResource* memRes);

// The refusals outside the row tables, checked on the data: Unrepresentable,
// or InvalidSource for a joint outside the set.
Status checkRigMeaning(const dna3::Fragment& fragment, const RigPlan& plan, const pma::Vector<std::uint32_t>& residentIds);

// One sparse row table of its shape - a delta block's, one solver's - less
// its cells.
struct RowTable {
    n2io::Buffer<const n2io::PersistentId> jointIds;
    n2io::Buffer<const dna3::JointAttribute> attributes;
    n2io::LengthType numColumns;
    RowReading reading;
};

// Whether the table holds a row a rotation rewrites: a root's translation
// row.
bool rotatesRootRow(const RowTable& table, const RigHierarchy& hierarchy);

// Whether the rotation can rewrite the root rows of the table whose cells
// are `deltas`: Ok, Unrepresentable, or InvalidSource for a translation row
// naming a joint outside the set.
Status checkRootRows(const RowTable& table,
                     n2io::Buffer<const float> deltas,
                     const RigPlan& plan,
                     const pma::PolyAllocator<char>& alloc);

// The table's root translation rows rotated in `deltas` - a table
// checkRootRows passed.
void rotateRootRows(const RowTable& table,
                    n2io::Buffer<float> deltas,
                    const RigPlan& plan,
                    const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3algo
