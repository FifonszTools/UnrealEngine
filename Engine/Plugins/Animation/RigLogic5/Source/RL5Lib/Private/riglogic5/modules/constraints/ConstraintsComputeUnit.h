// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/types/TransformLayout.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/Types.h>
#include <n2io/TypeDefs.h>
#include <tdm/Quat.h>
#include <tdm/Vec.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

struct ConstraintsKernels;

constexpr std::uint32_t kNoConstraintJoint = ~0u;
constexpr std::uint32_t kNoConstraintGroup = ~0u;

namespace constraints {

// The floats a joint's local takes per lane in a thread's scratch.
constexpr std::size_t kLocalFloats = 13ul;

}  // namespace constraints

// A joint's local transform: translation, rotation and scale in its parent's frame; a neutral one from the
// jointIdTable. An offset record's scale field goes unread; the member holds the unit scale.
struct ConstraintsTransform {
    float translation[3];  // (0, 10, 0)
    float rotation[4];     // (0, 0, 0, 1): x, y, z, w
    float scale[3];        // (1, 1, 1)
};

// The records of a unit's block are laid in it as they are, each byte a member's: a byte no member names copies as
// indeterminate, so where alignment asks for one a zero `padding` member names it. Every member is a scalar, an enum or
// an array of them, each a leaf n2io's walks admit; a flag is a byte holding 0 or 1, as no bool can hold another value
// a block's bytes may.
static_assert(sizeof(ConstraintsTransform) == 10ul * sizeof(float), "a ConstraintsTransform is laid in a unit's block as it is");

namespace constraints {

// A record's vector or quaternion in every element of TF; float the record's own. Quaternions compose as tdm multiplies
// them, `b * a` applying a first; a vector rotates as q v q^-1.
template<typename TF>
FORCE_INLINE tdm::vec3<TF> broadcast(const float (&v)[3]) {
    return {TF{v[0]}, TF{v[1]}, TF{v[2]}};
}

template<typename TF>
FORCE_INLINE tdm::quat<TF> broadcast(const float (&q)[4]) {
    return {TF{q[0]}, TF{q[1]}, TF{q[2]}, TF{q[3]}};
}

}  // namespace constraints

inline void store(const tdm::fvec3& value, float (*v)[3]) {
    (*v)[0] = value[0];
    (*v)[1] = value[1];
    (*v)[2] = value[2];
}

inline void store(const tdm::fquat& value, float (*q)[4]) {
    (*q)[0] = value.x;
    (*q)[1] = value.y;
    (*q)[2] = value.z;
    (*q)[3] = value.w;
}

// A joint as a constraints compile reads it: its parent, a root's itself, and its neutral local. Decoded, as the rig's neutral
// transforms cannot serve: an Euler rig holds a quaternion record round-tripped through Euler angles, a quaternion rig an Euler
// record unnormalized, and an unauthored rotation measure reads as degrees there and as radians here.
struct ConstraintsHierarchyJoint {
    PersistentId parent;
    ConstraintsTransform neutral;
};

static_assert(sizeof(ConstraintsHierarchyJoint) == sizeof(PersistentId) + sizeof(ConstraintsTransform),
              "a ConstraintsHierarchyJoint is laid in a unit's block as it is");

// One joint on a constraint's path, read whole from the Transform space: its slot span and its neutral, the
// current local being neutral composed with the slots' deltas (translation and scale added, the rotation delta
// applied first in the joint's own frame, `neutral.rotation * delta`).
struct ConstraintsJoint {
    Slot first;                    // 90: slots[90, 90 + stride) the joint's span in the layout's slot order
    std::uint16_t padding;         // 0
    ConstraintsTransform neutral;  // the jointIdTable's record
};

static_assert(sizeof(ConstraintsJoint) == 44ul, "a ConstraintsJoint is laid in a unit's block as it is");

// One step of a path from the constrained joint's parent frame to a target or up object: the joint's local
// composed forward (a joint below the common ancestor on the target's side) or inverted (one on the parent's
// side), the steps walked from the target up to the ancestor, then down to the parent.
struct ConstraintsPathStep {
    std::uint32_t joint;      // 3: joints[3]
    std::uint8_t inverse;     // 0
    std::uint8_t padding[3];  // 0
};

static_assert(sizeof(ConstraintsPathStep) == 8ul, "a ConstraintsPathStep is laid in a unit's block as it is");

// One target of an entry: its path, its stored weight and the control multiplying it, and the offset in its own
// frame composed before the blend (unread by an aim).
struct ConstraintsTarget {
    std::uint32_t pathFirst;      // 0: steps[0, 2) the two steps to the parent frame
    std::uint32_t numPathSteps;   // 2
    float weight;                 // 0.55
    Slot weightControl;           // kInvalidSlot: the stored weight alone
    std::uint16_t padding;        // 0
    ConstraintsTransform offset;  // translation (12.4, 0, 0)
};

static_assert(sizeof(ConstraintsTarget) == 56ul, "a ConstraintsTarget is laid in a unit's block as it is");

enum class ConstraintKind : std::uint8_t {
    Transform,
    Aim
};

// One entry of either table as the kernel solves it: the attributes it writes as the constrained joint's slots in
// the layout's slot order (kInvalidSlot where unlisted; never a scale slot), the constrained joint's neutral, the
// post-solve offset and the aim's settings. `constrained` is the unit joint the entry writes when a later entry's
// path reads it, kNoConstraintJoint otherwise, so the kernel builds that joint's local from the values behind the
// write.
struct ConstraintsEntry {
    ConstraintKind type;                    // Transform
    dna3::InterpolationMode interpolation;  // Shortest
    dna3::WorldUpMode upMode;               // Object
    std::uint8_t padding;                   // 0
    std::uint32_t targetsFirst;             // 0: targets[0, 2)
    std::uint32_t numTargets;               // 2
    std::uint32_t upPathFirst;              // 0: steps of the up object's path under Object and ObjectRotation
    std::uint32_t numUpPathSteps;           // 0
    std::uint32_t constrained;              // kNoConstraintJoint
    Slot writes[kWidestTransformStride];    // [12 13 14 15 16 17 - - -]: translation and Euler rotation listed
    Slot constrainedTranslation[3];         // [90 91 92]: the aim's read of its own joint's translation; a transform
                                            // entry reads none, kInvalidSlot
    std::uint8_t writesTranslation;         // 1
    std::uint8_t writesRotation;            // 1
    ConstraintsTransform neutral;           // the constrained joint's record
    ConstraintsTransform offset;            // identity
    float aimBasis[3][3];                   // aim, up orthonormal to it, their cross: the local frame aimed; the
                                            // swing's vector and its antipode's axis
    float worldUp[3];                       // (0, 1, 0): the up direction in the up object's frame under ObjectRotation
};

static_assert(sizeof(ConstraintsEntry) == 180ul, "a ConstraintsEntry is laid in a unit's block as it is");

// One joint a group's paths read: `listedBy` is the nearest earlier group listing the joint, kNoConstraintGroup where none
// does, and the group itself where an entry of the group writes the joint. A range of groups gathers, ahead of all its
// entries, the local of every joint its groups list whose `listedBy` is no group of the range: a joint two groups of the
// range list is gathered once, and a joint a group writes is built behind its write alone, nothing reading its local
// ahead of the writes.
struct ConstraintsGroupJoint {
    std::uint32_t joint;     // 3: joints[3]
    std::uint32_t listedBy;  // kNoConstraintGroup
};

// One group of the unit's evaluation, the same at every LOD: a smallest set of the entries that no entry outside it is
// linked to, two entries linked where one's paths read the joint the other writes, where an aim reads its own joint's
// translation the other writes, or where both write one slot, its entries in evaluation order and the groups in the
// order of their first entries; and the joints the group's paths read, each once. No group reads or writes a slot
// another writes: a group is a chunk, and another unit's step may stand between any two groups.
struct ConstraintsGroup {
    std::uint32_t entriesFirst;  // 0: groupEntries[0, 3)
    std::uint32_t numEntries;    // 3
    std::uint32_t jointsFirst;   // 0: groupJoints[0, 7)
    std::uint32_t numJoints;     // 7
};

static_assert((sizeof(ConstraintsGroupJoint) == 8ul) && (sizeof(ConstraintsGroup) == 16ul),
              "the group records are laid in a unit's block as they are");
static_assert((alignof(ConstraintsEntry) == 4ul) && (alignof(ConstraintsTarget) == 4ul) && (alignof(ConstraintsJoint) == 4ul) &&
                  (alignof(ConstraintsGroup) == 4ul) && (alignof(ConstraintsGroupJoint) == 4ul) &&
                  (alignof(ConstraintsPathStep) == 4ul) && ((32ul % alignof(ConstraintsHierarchyJoint)) == 0ul) &&
                  (alignof(ConstraintsHierarchyJoint) >= 4ul),
              "a unit's block lays its arrays in falling alignment behind its Lengths");

// A Constraints unit's tables, in the order of its block.
struct ConstraintsCompiledTables {
    struct Lengths {
        std::uint32_t hierarchy;     // [0]
        std::uint32_t entries;       // [3]
        std::uint32_t targets;       // [5]
        std::uint32_t joints;        // [7]
        std::uint32_t groups;        // [2]
        std::uint32_t groupJoints;   // [8]
        std::uint32_t steps;         // [9]
        std::uint32_t groupEntries;  // [3]
    };

    static ConstraintsCompiledTables layOut(const Lengths& lengths, BlockLayout* layout);

    // Of the jointIdTable unit at this id, parallel to its ids, where it holds a joint and a finer id lists a constraints
    // table: what the finer compiles read of it.
    ArrayView<ConstraintsHierarchyJoint> hierarchy;
    ArrayView<ConstraintsEntry> entries;           // in the tables' order
    ArrayView<ConstraintsTarget> targets;          // the entries' targets back to back
    ArrayView<ConstraintsJoint> joints;            // every joint a path reads
    ArrayView<ConstraintsGroup> groups;            // in the order of their first entries
    ArrayView<ConstraintsGroupJoint> groupJoints;  // the groups' joints back to back, a joint once per group reading it
    ArrayView<ConstraintsPathStep> steps;          // the targets' and up objects' paths back to back
    ArrayView<std::uint32_t> groupEntries;         // the groups' entry indices back to back
};

static_assert((sizeof(ConstraintsCompiledTables::Lengths) == 32ul) && (alignof(ConstraintsCompiledTables::Lengths) == 4ul),
              "Lengths are laid in a unit's block as they are");

// One DNA3 unit id's transformConstraints and directionConstraints entries and their groups over the evaluation order
// compile derives (an entry after every entry writing a slot its paths read); built by compile and immutable afterwards.
// The unit declares, once for every LOD it serves, a Prepare chunk, which lists the lanes at the LOD, and a chunk per
// group behind it.
class ConstraintsComputeUnit : public ComputeUnit, public UnitTables<ConstraintsCompiledTables> {
public:
    explicit ConstraintsComputeUnit(MemoryResource* memRes_);
    ~ConstraintsComputeUnit() override;

    // A dispatch's pool buffer: `scratchLength` floats, at any number of lanes.
    ComputeUnitMetadata metadata() const override;

    MemoryResource* memRes;             // the unit's, for its tables and its compile's scratch
    n2io::UnitId unit;                  // 1: the DNA3 unit id, the chunk whose set the unit is active at
    TransformLayout layout;             // the Transform span under the rig's rotation type
    EulerConvention convention;         // the rig's sequence, signs and unit
    float angleScale;                   // 0.017453: a stored angle to radians, 1 under radians
    float unitScale;                    // 57.296: radians to the stored unit
    std::uint32_t numLODs;              // 2
    const ConstraintsKernels* kernels;  // the module's (instruction set, arm) table
    // 752: floats of one thread's scratch: a local per joint of a block of the kernels' widest vector and, behind them,
    // a lane vector per target of the transform entry of most targets, the weights of the entry a block is solving.
    std::uint64_t scratchLength;

    // The chunks the unit declares: its Prepare chunk and its groups'.
    std::uint32_t numChunks() const {
        return static_cast<std::uint32_t>(groups.size()) + 1u;
    }

    // 9: the size of group `group`'s chunk, its entries, joints and path steps: its solves, locals and frame maps of a
    // block, summed in 64 bits and held to the largest uint32. Read of tables whose spans lie within their lists.
    std::uint32_t groupSize(std::uint32_t group) const;

    // Whether every index the kernels and the declaration by slot follow lies in the tables as compile lays them under
    // `layout`, each sum in 64 bits: every record's spans within their lists, its enums and flag bytes (0 or 1) in
    // range and its padding zero; the targets back to back over the entries and the steps over their paths in entry
    // order, every joint some step's; the groups back to back over their lists, each entry in exactly one group, each
    // joint a group lists once in it with its `listedBy`; every path step's joint and every written joint listed by the
    // entry's group, a joint listed by its own group written by an entry of it and written behind no read of it; a
    // listed joint's span and an aim's translation a span below kInvalidSlot, a transform entry's translation no slot,
    // and no scale position of `writes` a slot. Its marks are made of `memRes`.
    bool bounded() const;
};

}  // namespace rl5
