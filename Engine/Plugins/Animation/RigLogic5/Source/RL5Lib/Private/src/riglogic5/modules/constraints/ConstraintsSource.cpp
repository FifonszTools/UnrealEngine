// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/constraints/ConstraintsSource.h"

#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/types/EulerConvention.h"
#include "riglogic5/types/JointAttributes.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/Unit.h>
#include <tdm/Computations.h>
#include <tdm/Quat.h>
#include <tdm/Types.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

namespace {

static_assert(sizeof(dna3::TransformOffset) == 10ul * sizeof(float), "ConstraintsSource reads every field of the offset record");

dna3::TransformOffset identityOffset() {
    return {tdm::fvec3{}, tdm::fvec4{}, tdm::fvec3{}};
}

bool ready(const Fragment& fragment, UnitType unitType, n2io::UnitId unit) {
    const n2io::Unit table = fragment.unit(unitType, unit);
    return table && (table.status() == n2io::UnitStatus::Ready);
}

// The tag a stored record's slot resolves to: the stored tag, or the slot's canonical component when Invalid.
JointAttribute slotTag(JointAttribute tag, JointAttribute familyX, std::uint32_t slot) {
    if ((tag != JointAttribute::Invalid) || (slot >= 3u)) {
        return tag;
    }
    return attributeAt(familyX, static_cast<std::uint8_t>(slot));
}

// A stored vector record in canonical component order by its tags; a slot naming no component of the family is dropped.
tdm::fvec3 decodeRecord(const tdm::fvec3& stored, const dna3::JointAttribute3& tags, JointAttribute familyX) {
    tdm::fvec3 canonical{};
    for (std::uint32_t k = 0u; k < 3u; ++k) {
        const auto c = static_cast<std::uint32_t>(slotTag(tags.values[k], familyX, k)) - static_cast<std::uint32_t>(familyX);
        if (c < 3u) {
            canonical[static_cast<tdm::dim_t>(c)] = stored[static_cast<tdm::dim_t>(k)];
        }
    }
    return canonical;
}

// A stored rotation record as a unit quaternion: a quaternion record (the first tag's family) in its tags' order,
// an Euler record's angles in the rig's unit through its convention.
tdm::fquat decodeRotation(const tdm::fvec4& stored,
                          const dna3::JointAttribute4& tags,
                          const EulerConvention& convention,
                          float angleScale) {
    const auto first = static_cast<std::uint32_t>(slotTag(tags.values[0], JointAttribute::EulerX, 0u));
    const bool quaternion = (first >= static_cast<std::uint32_t>(JointAttribute::QuaternionX)) &&
                            (first <= static_cast<std::uint32_t>(JointAttribute::QuaternionW));
    const JointAttribute familyX = quaternion ? JointAttribute::QuaternionX : JointAttribute::EulerX;
    const std::uint32_t span = quaternion ? 4u : 3u;
    tdm::fvec4 canonical{};
    for (std::uint32_t k = 0u; k < 4u; ++k) {
        const JointAttribute tag = slotTag(tags.values[k], JointAttribute::EulerX, k);
        if (tag == JointAttribute::Invalid) {
            continue;
        }
        const auto c = static_cast<std::uint32_t>(tag) - static_cast<std::uint32_t>(familyX);
        if (c < span) {
            canonical[static_cast<tdm::dim_t>(c)] = stored[static_cast<tdm::dim_t>(k)];
        }
    }
    if (quaternion) {
        return unitQuaternionOf(canonical);
    }
    const tdm::rad3<float> angles{tdm::rad<float>{canonical[0] * angleScale},
                                  tdm::rad<float>{canonical[1] * angleScale},
                                  tdm::rad<float>{canonical[2] * angleScale}};
    return tdm::fquat{angles, convention.sequence, convention.signs};
}

// n2io lengths are 64-bit where size_t may not be: the casts are needed on one platform and useless on another.
N2IO_IGNORE_USELESS_CAST_PUSH

// The columns both tables share, `TView` either; the targets' rows appended and the entry's target span set.
template<class TView>
Result readShared(const TView& view,
                  n2io::LengthType s,
                  ConstraintEntrySource* entry,
                  Vector<ConstraintTargetSource>* targets,
                  n2io::Buffer<n2io::Buffer<const dna3::TransformOffset>> targetOffsets,
                  bool hasTargetOffsets) {
    const auto joints = view.targetJointIds()[s];
    const auto weights = view.targetWeights()[s];
    const auto controls = view.targetWeightControlIds();
    if (weights.length() < joints.length()) {
        return Status::ModuleRefused;
    }
    entry->constrained = view.constrainedJointIds()[s];
    entry->attributes = view.attributes()[s];
    entry->offsetSource = view.offsetSources()[s];
    const auto offsets = view.offsets();
    entry->offset = (s < offsets.length()) ? offsets[s] : identityOffset();
    entry->targetsFirst = static_cast<std::uint32_t>(targets->size());
    entry->numTargets = static_cast<std::uint32_t>(joints.length());
    const bool hasControls = (s < controls.length());
    const bool hasOffsets = hasTargetOffsets && (s < targetOffsets.length());
    for (n2io::LengthType k = 0u; k < joints.length(); ++k) {
        ConstraintTargetSource target{};
        target.joint = joints[k];
        target.weight = weights[k];
        target.weightControl = (hasControls && (k < controls[s].length())) ? controls[s][k] : PersistentId{};
        target.offset = (hasOffsets && (k < targetOffsets[s].length())) ? targetOffsets[s][k] : identityOffset();
        targets->push_back(target);
    }
    return Status::Ok;
}

template<class TView>
bool sharedColumnsShort(const TView& view, n2io::LengthType numIds) {
    return (view.constrainedJointIds().length() < numIds) || (view.attributes().length() < numIds) ||
           (view.targetJointIds().length() < numIds) || (view.targetWeights().length() < numIds) ||
           (view.offsetSources().length() < numIds);
}

// The target spans address the concatenated targets of both tables in 32 bits; a total past them is a defect
// of this reader's shape, not a fact of the fragment, and is refused rather than wrapped.
constexpr std::uint64_t kTargetOffsetCeiling = std::numeric_limits<std::uint32_t>::max();

// A weights row shorter than its joints row, or the targets so far past the spans, refuses the table; `total`
// accumulates the rows' joints.
template<class TView>
bool targetRowsRefused(const TView& view, n2io::LengthType numIds, std::uint64_t* total) {
    for (n2io::LengthType s = 0u; s < numIds; ++s) {
        const std::uint64_t joints = view.targetJointIds()[s].length();
        if ((view.targetWeights()[s].length() < joints) || (joints > kTargetOffsetCeiling - *total)) {
            return true;
        }
        *total += joints;
    }
    return false;
}

}  // namespace

ConstraintsSource::ConstraintsSource(MemoryResource* memRes) :
    entries{memRes},
    targets{memRes} {
}

Result ConstraintsSource::read(const Fragment& fragment, const ResidentUnits& resident, n2io::UnitId unit) {
    constexpr UnitType kTables[] = {dna3::units::transformConstraintIdTable,
                                    dna3::units::directionConstraintIdTable,
                                    dna3::units::jointIdTable};
    dna3::LODSet set{};
    if (!resident.sets().setOf(unit, &set) || !holdsALOD(set)) {
        return Status::Ok;
    }
    if (!resident.unitsReadable(kTables, unit) || !resident.unitsReadable(kBehaviorInputTables, unit)) {
        return Status::NotResident;
    }
    const bool transforms = ready(fragment, dna3::units::transformConstraintIdTable, unit);
    const bool aims = ready(fragment, dna3::units::directionConstraintIdTable, unit);
    std::uint64_t targetTotal = 0u;
    if (transforms) {
        const auto view = fragment.transformConstraints(unit);
        const n2io::LengthType numIds = view.ids().length();
        if (sharedColumnsShort(view, numIds) || (view.interpolationModes().length() < numIds) ||
            targetRowsRefused(view, numIds, &targetTotal)) {
            return Status::ModuleRefused;
        }
    }
    if (aims) {
        const auto view = fragment.directionConstraints(unit);
        const n2io::LengthType numIds = view.ids().length();
        if (sharedColumnsShort(view, numIds) || (view.aimVectors().length() < numIds) || (view.upVectors().length() < numIds) ||
            (view.worldUpModes().length() < numIds) || (view.upObjectJointIds().length() < numIds) ||
            targetRowsRefused(view, numIds, &targetTotal)) {
            return Status::ModuleRefused;
        }
    }
    if (transforms) {
        const auto view = fragment.transformConstraints(unit);
        const n2io::LengthType numIds = view.ids().length();
        entries.reserve(static_cast<std::size_t>(numIds));
        for (n2io::LengthType s = 0u; s < numIds; ++s) {
            ConstraintEntrySource entry{};
            entry.aim = false;
            const Result shared = readShared(view, s, &entry, &targets, view.targetOffsets(), true);
            if (!shared) {
                return shared;
            }
            entry.interpolation = view.interpolationModes()[s];
            entry.upMode = dna3::WorldUpMode::Invalid;
            entries.push_back(entry);
        }
    }
    if (aims) {
        const auto view = fragment.directionConstraints(unit);
        const n2io::LengthType numIds = view.ids().length();
        entries.reserve(entries.size() + static_cast<std::size_t>(numIds));
        const auto worldUps = view.worldUpVectors();
        for (n2io::LengthType s = 0u; s < numIds; ++s) {
            ConstraintEntrySource entry{};
            entry.aim = true;
            const Result shared = readShared(view, s, &entry, &targets, {}, false);
            if (!shared) {
                return shared;
            }
            entry.interpolation = dna3::InterpolationMode::Invalid;
            entry.upMode = view.worldUpModes()[s];
            entry.upObject = view.upObjectJointIds()[s];
            entry.aimVector = view.aimVectors()[s];
            entry.upVector = view.upVectors()[s];
            entry.worldUpVector = (s < worldUps.length()) ? worldUps[s] : tdm::fvec3{};
            entries.push_back(entry);
        }
    }
    return Status::Ok;
}

ConstraintsTransform identityTransform() {
    return {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f}};
}

tdm::fquat unitQuaternionOf(const tdm::fvec4& r) {
    bool zero = true;
    for (tdm::dim_t c = 0u; c < 4u; ++c) {
        zero = zero && (r[c] == 0.0f);
    }
    if (zero) {
        return tdm::fquat{0.0f, 0.0f, 0.0f, 1.0f};
    }
    return tdm::normalize<tdm::scale_policy::any>(tdm::fquat{r[0], r[1], r[2], r[3]});
}

ConstraintsJointColumns jointColumnsOf(const Fragment& fragment, n2io::UnitId unit) {
    const auto view = fragment.joints(unit);
    return {viewOf(view.ids()),
            viewOf(view.parentIds()),
            viewOf(view.neutralTranslations()),
            viewOf(view.neutralRotations()),
            viewOf(view.neutralScales()),
            viewOf(view.neutralTranslationAttributes()),
            viewOf(view.neutralRotationAttributes()),
            viewOf(view.neutralScaleAttributes())};
}

ConstraintsHierarchyJoint readConstraintsJoint(const ConstraintsJointColumns& columns,
                                               std::size_t slot,
                                               const EulerConvention& convention,
                                               float angleScale) {
    ConstraintsHierarchyJoint joint{columns.ids[slot], identityTransform()};
    if ((slot < columns.parents.size()) && (columns.parents[slot] != PersistentId{})) {
        joint.parent = columns.parents[slot];
    }
    if (slot < columns.translations.size()) {
        store(decodeRecord(columns.translations[slot],
                           (slot < columns.translationTags.size()) ? columns.translationTags[slot] : dna3::JointAttribute3{},
                           JointAttribute::TranslationX),
              &joint.neutral.translation);
    }
    if (slot < columns.rotations.size()) {
        store(decodeRotation(columns.rotations[slot],
                             (slot < columns.rotationTags.size()) ? columns.rotationTags[slot] : dna3::JointAttribute4{},
                             convention,
                             angleScale),
              &joint.neutral.rotation);
    }
    if (slot < columns.scales.size()) {
        store(decodeRecord(columns.scales[slot],
                           (slot < columns.scaleTags.size()) ? columns.scaleTags[slot] : dna3::JointAttribute3{},
                           JointAttribute::ScaleX),
              &joint.neutral.scale);
    }
    return joint;
}

float angleScaleOf(const EulerConvention& convention) {
    return convention.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f;
}

void readConstraintsJoints(const Fragment& fragment, n2io::UnitId unit, ArrayView<ConstraintsHierarchyJoint> hierarchy) {
    const auto descriptor = fragment.descriptor();
    const bool degrees = (descriptor.rotationMeasure() == dna3::RotationMeasure::Degree);
    const EulerConvention convention{descriptor.rotationSequence(), descriptor.rotationSigns(), degrees};
    const float angleScale = angleScaleOf(convention);
    const ConstraintsJointColumns columns = jointColumnsOf(fragment, unit);
    const std::size_t joints = std::min(columns.ids.size(), hierarchy.size());
    for (std::size_t slot = 0ul; slot < joints; ++slot) {
        hierarchy[slot] = readConstraintsJoint(columns, slot, convention, angleScale);
    }
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace rl5
