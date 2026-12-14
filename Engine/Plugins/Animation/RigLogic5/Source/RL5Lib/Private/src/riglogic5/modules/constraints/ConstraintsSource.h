// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/constraints/ConstraintsComputeUnit.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/Status.h"

#include <dna3/Types.h>
#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>
#include <tdm/Quat.h>
#include <tdm/Vec.h>

#include <cstddef>
#include <cstdint>

namespace rl5 {

// One target as authored: the joint, its stored weight, the control multiplying it (null for none) and its
// pre-blend offset record (the identity where the row lacks one; an aim's targets carry none).
struct ConstraintTargetSource {
    PersistentId joint;
    PersistentId weightControl;
    float weight;
    dna3::TransformOffset offset;
};

// One entry of either table as authored, the views valid inside the compile that reads them; the aim settings
// are read from the aim table alone and the interpolation mode from the transform table alone.
struct ConstraintEntrySource {
    bool aim;
    PersistentId constrained;
    n2io::Buffer<const JointAttribute> attributes;
    std::uint32_t targetsFirst;
    std::uint32_t numTargets;
    dna3::OffsetSource offsetSource;
    dna3::TransformOffset offset;
    dna3::InterpolationMode interpolation;
    dna3::WorldUpMode upMode;
    PersistentId upObject;
    tdm::fvec3 aimVector;
    tdm::fvec3 upVector;
    tdm::fvec3 worldUpVector;
};

// One unit id's transformConstraints entries then its directionConstraints entries, each in ordinal order, their
// targets back to back in `targets`. `read` answers NotResident while either table, the jointIdTable or a control
// table at `unit` is listed but not loaded, Ok with no entries where the id has no unit of a table or its chunk
// states no LOD, and
// refuses (ModuleRefused), before any entry of either table is read, a required column shorter than a table's ids,
// a target weights row shorter than its joints row (n2io's Buffer indexes without a bound in release, and DNA3's
// UnitLayout gate admits a declared column absent beside populated rows) and more targets across both tables than
// the 32-bit target spans address; the optional offset and weight control columns and rows read the identity and
// null past their length.
struct ConstraintsSource {
    Vector<ConstraintEntrySource> entries;
    Vector<ConstraintTargetSource> targets;

    explicit ConstraintsSource(MemoryResource* memRes);

    Result read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit);
};

ConstraintsTransform identityTransform();

// A stored rotation record as the unit quaternion of its direction at any finite scale; a record with no direction
// (all zero) is the identity.
tdm::fquat unitQuaternionOf(const tdm::fvec4& r);

// The columns of a jointIdTable unit a hierarchy joint is read from, viewed once for every joint read of the unit
// inside one compile; empty ids for a unit not viewed (a viewed unit holding no joint answers no slot).
struct ConstraintsJointColumns {
    ConstArrayView<PersistentId> ids;
    ConstArrayView<PersistentId> parents;
    ConstArrayView<tdm::fvec3> translations;
    ConstArrayView<tdm::fvec4> rotations;
    ConstArrayView<tdm::fvec3> scales;
    ConstArrayView<dna3::JointAttribute3> translationTags;
    ConstArrayView<dna3::JointAttribute4> rotationTags;
    ConstArrayView<dna3::JointAttribute3> scaleTags;
};

ConstraintsJointColumns jointColumnsOf(const Fragment& fragment, n2io::UnitId unit);

// An angle in `convention`'s unit times this is in radians: pi / 180 under degrees, else 1.
float angleScaleOf(const EulerConvention& convention);

// The joint at `slot` of `columns`, each record's components read by tag, a rotation under `convention`, the
// fragment's, its angles times `angleScale` in radians.
ConstraintsHierarchyJoint readConstraintsJoint(const ConstraintsJointColumns& columns,
                                               std::size_t slot,
                                               const EulerConvention& convention,
                                               float angleScale);
// Reads into `hierarchy` the joints of the jointIdTable unit at `unit` it has room for, in its ids' order, under the
// fragment's convention with angles in degrees where its measure is Degree, else radians.
void readConstraintsJoints(const Fragment& fragment, n2io::UnitId unit, ArrayView<ConstraintsHierarchyJoint> hierarchy);

}  // namespace rl5
