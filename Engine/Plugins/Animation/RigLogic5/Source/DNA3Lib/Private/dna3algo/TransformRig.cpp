// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/TransformRig.h"

#include "dna3algo/Analysis.h"
#include "dna3algo/Angles.h"
#include "dna3algo/Common.h"
#include "dna3algo/FrameColumns.h"
#include "dna3algo/MeasureColumns.h"
#include "dna3algo/RigMotion.h"

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/views/Joints.h>
#include <dna3/views/MeshGeometryProxy.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/Quat.h>
#include <tdm/Transforms.h>
#include <tdm/Types.h>

#include <cmath>
#include <cstdint>

namespace dna3algo {

namespace {

bool finite(const tdm::fvec3& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool isZero(const tdm::fvec3& v) {
    return v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f;
}

// What the rigid part rewrites, kind by kind, for the walk that answers
// whether it rewrites anything and the walk that rewrites alike.
struct RigidColumns {
    const impl::RigPlan& plan;

    explicit RigidColumns(const impl::RigPlan& plan_) :
        plan(plan_) {
    }

    bool rewrites(impl::RigPoints) const {
        return true;
    }

    bool rewrites(impl::RigDirections) const {
        return plan.motion.rotates;
    }

    bool rewrites(impl::JointDirections) const {
        return false;
    }

    bool rewrites(impl::TwistAxes) const {
        return false;
    }

    bool rewrites(impl::ListedAttributes) const {
        return false;
    }

    bool rewrites(impl::Offsets) const {
        return false;
    }

    template<typename TIds>
    bool rewrites(impl::JointTranslations, TIds ids) const {
        return impl::namesRoot(ids(), plan.hierarchy);
    }

    template<typename TIds>
    bool rewrites(impl::JointRotations, TIds ids) const {
        return plan.motion.rotates && impl::namesRoot(ids(), plan.hierarchy);
    }

    template<typename TIds>
    bool rewrites(impl::JointScales, TIds) const {
        return false;
    }

    // R composes left of a root's neutral; a split record sits right of it.
    template<typename TIds>
    bool rewrites(impl::SplitJointRotations, TIds) const {
        return false;
    }

    // A table with no column holds no cell to rotate.
    template<typename TJoints>
    bool rewritesRows(impl::RowReading reading,
                      n2io::Buffer<const dna3::JointAttribute> attributes,
                      n2io::LengthType numColumns,
                      TJoints joints) const {
        return plan.motion.rotates && numColumns != 0u &&
               impl::rotatesRootRow(impl::RowTable{joints(), attributes, numColumns, reading}, plan.hierarchy);
    }

    template<typename TShape>
    bool shape(TShape) const {
        return true;
    }

    template<typename TAcquire>
    bool twistWeights(n2io::Buffer<const dna3::TwistAxis>, n2io::Buffer<n2io::Buffer<const dna3::TwistWeight>>, TAcquire) const {
        return true;
    }

    template<typename TAcquire>
    bool faces(const n2io::Proxy<const dna3::MeshGeometry>&, TAcquire) const {
        return true;
    }
};

// Stops the walk at the first column holding something the motion rewrites.
struct FirstRigidColumn : RigidColumns {
    explicit FirstRigidColumn(const impl::RigPlan& plan_) :
        RigidColumns(plan_) {
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind kind, TAcquire) const {
        return !rewrites(kind);
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind kind, TIds ids, TTags, TAcquire) const {
        return !rewrites(kind, ids);
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading reading,
              n2io::Buffer<const dna3::JointAttribute> attributes,
              n2io::LengthType numColumns,
              TJoints joints,
              TTable) const {
        return !rewritesRows(reading, attributes, numColumns, joints);
    }
};

// Stops the walk at what a rotation refuses before it writes: a row table
// off its shape (`checked` says the scale's check passed them all), or one
// whose root rows it cannot rewrite. `refusal` says which.
struct RotationPreflight : RigidColumns {
    const pma::PolyAllocator<char>& alloc;
    bool checked;
    Status* refusal;

    RotationPreflight(const impl::RigPlan& plan_, const pma::PolyAllocator<char>& alloc_, bool checked_, Status* refusal_) :
        RigidColumns(plan_),
        alloc(alloc_),
        checked(checked_),
        refusal(refusal_) {
    }

    template<typename TShape>
    bool shape(TShape valid) const {
        if (checked || valid()) {
            return true;
        }
        *refusal = Status::InvalidDeltaRow;
        return false;
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind, TAcquire) const {
        return true;
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind, TIds, TTags, TAcquire) const {
        return true;
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading reading,
              n2io::Buffer<const dna3::JointAttribute> attributes,
              n2io::LengthType numColumns,
              TJoints joints,
              TTable table) const {
        if (numColumns == 0u) {
            return true;
        }
        *refusal = impl::checkRootRows(impl::RowTable{joints(), attributes, numColumns, reading}, table().deltas(), plan, alloc);
        return *refusal == Status::Ok;
    }
};

// Rewrites in place what it is handed and never stops the walk; a column
// holding nothing the motion rewrites is not fetched.
struct MoveColumns : RigidColumns {
    const impl::RotationConvention& convention;
    const pma::PolyAllocator<char>& alloc;

    MoveColumns(const impl::RigPlan& plan_, const impl::RotationConvention& convention_, const pma::PolyAllocator<char>& alloc_) :
        RigidColumns(plan_),
        convention(convention_),
        alloc(alloc_) {
    }

    // A root's neutral rotation composed with the motion's: a quaternion
    // record q as R * q (the all-zero record is the identity), a Euler record
    // through the convention, its unused fourth slot carried.
    tdm::fvec4 composeRootRotation(const tdm::fvec4& stored, const dna3::JointAttribute4& tags) const {
        const auto canonical = impl::decodeRotation(stored, tags);
        if (impl::storesQuaternion(tags)) {
            const bool zero = canonical[0] == 0.0f && canonical[1] == 0.0f && canonical[2] == 0.0f && canonical[3] == 0.0f;
            const tdm::fquat neutral = zero ? tdm::fquat{} : tdm::fquat{canonical[0], canonical[1], canonical[2], canonical[3]};
            const tdm::fquat q = plan.motion.rotation * neutral;
            return impl::encodeRotation(tdm::fvec4{q.x, q.y, q.z, q.w}, tags);
        }
        const auto angles = impl::toRadians(tdm::fvec3{canonical[0], canonical[1], canonical[2]}, convention.unit);
        const auto composed = tdm::euler2mat(angles, convention.sequence, convention.signs) * tdm::quat2mat(plan.motion.rotation);
        const auto euler = impl::fromRadians(tdm::mat2euler(composed, convention.sequence, convention.signs), convention.unit);
        return impl::encodeRotation(tdm::fvec4{euler[0], euler[1], euler[2], canonical[3]}, tags);
    }

    template<typename TKind, typename TAcquire>
    bool column(TKind kind, TAcquire) const {
        N2IO_UNUSED(rewrites(kind));
        return true;
    }

    template<typename TAcquire>
    bool column(impl::RigPoints, TAcquire acquire) const {
        auto values = acquire();
        for (n2io::LengthType i = 0; i < values.length(); ++i) {
            values[i] = impl::placed(values[i], plan.motion);
        }
        return true;
    }

    template<typename TAcquire>
    bool column(impl::RigDirections kind, TAcquire acquire) const {
        if (!rewrites(kind)) {
            return true;
        }
        auto values = acquire();
        for (n2io::LengthType i = 0; i < values.length(); ++i) {
            values[i] = impl::rotated(values[i], plan.motion);
        }
        return true;
    }

    template<typename TKind, typename TIds, typename TTags, typename TAcquire>
    bool tagged(TKind kind, TIds ids, TTags, TAcquire) const {
        N2IO_UNUSED(rewrites(kind, ids));
        return true;
    }

    template<typename TIds, typename TTags, typename TAcquire>
    bool tagged(impl::JointTranslations kind, TIds ids, TTags tags, TAcquire acquire) const {
        if (!rewrites(kind, ids)) {
            return true;
        }
        const n2io::Buffer<const n2io::PersistentId> joints = ids();
        auto translations = acquire();
        for (n2io::LengthType i = 0; i < joints.length() && i < translations.length(); ++i) {
            if (impl::isRoot(plan.hierarchy, joints[i])) {
                const auto t = impl::decodeRecord(translations[i], impl::tagsAt(tags, i), dna3::JointAttribute::TranslationX);
                translations[i] =
                    impl::encodeRecord(impl::placed(t, plan.motion), impl::tagsAt(tags, i), dna3::JointAttribute::TranslationX);
            }
        }
        return true;
    }

    template<typename TIds, typename TTags, typename TAcquire>
    bool tagged(impl::JointRotations kind, TIds ids, TTags tags, TAcquire acquire) const {
        if (!rewrites(kind, ids)) {
            return true;
        }
        const n2io::Buffer<const n2io::PersistentId> joints = ids();
        auto rotations = acquire();
        for (n2io::LengthType i = 0; i < joints.length() && i < rotations.length(); ++i) {
            if (impl::isRoot(plan.hierarchy, joints[i])) {
                rotations[i] = composeRootRotation(rotations[i], impl::tagsAt(tags, i));
            }
        }
        return true;
    }

    template<typename TJoints, typename TTable>
    bool rows(impl::RowReading reading,
              n2io::Buffer<const dna3::JointAttribute> attributes,
              n2io::LengthType numColumns,
              TJoints joints,
              TTable table) const {
        if (rewritesRows(reading, attributes, numColumns, joints)) {
            impl::rotateRootRows(impl::RowTable{joints(), attributes, numColumns, reading}, table().deltas(), plan, alloc);
        }
        return true;
    }
};

// InvalidSource for a root the rigid part cannot move: its neutral
// translation (or, under a rotation, rotation) lies past its column - it
// reads as the default, which the rewrite has no cell to move - or, under a
// rotation, its Euler neutral stands beside an unknown rotation convention.
Status checkRootRecords(const dna3::Fragment& fragment,
                        const impl::RigPlan& plan,
                        const impl::RotationConvention& convention,
                        const pma::Vector<std::uint32_t>& residentIds) {
    const bool rotates = plan.motion.rotates;
    for (const auto unitId : residentIds) {
        const auto joints = fragment.joints(unitId);
        const auto ids = joints.ids();
        for (n2io::LengthType i = 0; i < ids.length(); ++i) {
            if (!impl::isRoot(plan.hierarchy, ids[i])) {
                continue;
            }
            const bool held = i < joints.neutralTranslations().length() && (!rotates || i < joints.neutralRotations().length());
            const bool readable = !rotates || convention.known || impl::storesQuaternion(joints.neutralRotationAttributes(), i);
            if (!held || !readable) {
                return Status::InvalidSource;
            }
        }
    }
    return Status::Ok;
}

// Whether the motion rewrites a column of the fragment, which checkTransform
// passed.
bool rewrites(const dna3::Fragment& fragment, const impl::RigPlan& plan, const pma::Vector<std::uint32_t>& residentIds) {
    return (plan.motion.scales && !impl::forEachLengthColumn(fragment, residentIds, impl::FirstLengthColumn{})) ||
           (impl::isRigid(plan.motion) && !impl::forEachFrameColumn(fragment, residentIds, FirstRigidColumn{plan}));
}

// One fragment's transform; every refusal is decided before the first
// write.
Result transformMutable(dna3::Fragment& fragment, const impl::RigPlan& plan, const pma::PolyAllocator<char>& alloc) {
    const Result verdict = impl::checkTransform(fragment, plan, alloc);
    if (verdict.status != Status::Ok || verdict.data == 0u) {
        return verdict;
    }
    const auto residentIds = impl::chunkIds(fragment, alloc);
    if (plan.motion.scales) {
        N2IO_UNUSED(impl::forEachLengthColumn(fragment, residentIds, impl::ScaleColumns{plan.motion.scale}));
    }
    if (impl::isRigid(plan.motion)) {
        const auto convention = impl::rotationConventionOf(fragment);
        N2IO_UNUSED(impl::forEachFrameColumn(fragment, residentIds, MoveColumns{plan, convention, alloc}));
    }
    return verdict;
}

}  // namespace

namespace impl {

bool motionOf(const tdm::fvec3& translation,
              const tdm::fvec4& rotation,
              const tdm::fvec3& scale,
              const tdm::fvec3& pivot,
              RigMotion* motion) {
    const auto& q = rotation;
    const float norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    const bool uniform = scale[0] == scale[1] && scale[1] == scale[2];
    const float factor = scale[0];
    if (!uniform || !std::isfinite(factor) || !(factor > 0.0f) || !std::isfinite(norm) || !(std::fabs(norm - 1.0f) <= 1e-3f) ||
        !finite(translation) || !finite(pivot)) {
        return false;
    }
    motion->scale = factor;
    motion->rotation = tdm::fquat{q[0] / norm, q[1] / norm, q[2] / norm, q[3] / norm};
    motion->scales = factor != 1.0f;
    motion->rotates = !(q[0] == 0.0f && q[1] == 0.0f && q[2] == 0.0f);
    motion->scaledPivot = pivot * factor;
    motion->landing = pivot + translation;
    motion->shift = (pivot - motion->scaledPivot) + translation;
    motion->moves = !isZero(motion->shift);
    return finite(motion->scaledPivot) && finite(motion->landing) && finite(motion->shift);
}

Result checkTransform(const dna3::Fragment& fragment, const RigPlan& plan, const pma::PolyAllocator<char>& alloc) {
    const RigMotion& motion = plan.motion;
    if (isIdentity(motion)) {
        return Result{};
    }
    if (!plan.hierarchy.closed) {
        return Result{Status::InvalidSource, 0u};
    }
    if (motion.scales && !rowTablesRescalable(fragment, DistanceSpace::Length, alloc)) {
        return Result{Status::InvalidDeltaRow, 0u};
    }
    const auto residentIds = chunkIds(fragment, alloc);
    Status refusal = checkRigMeaning(fragment, plan, residentIds);
    if (refusal == Status::Ok && isRigid(motion)) {
        refusal = checkRootRecords(fragment, plan, rotationConventionOf(fragment), residentIds);
    }
    if (refusal == Status::Ok && motion.rotates) {
        N2IO_UNUSED(forEachFrameColumn(fragment, residentIds, RotationPreflight{plan, alloc, motion.scales, &refusal}));
    }
    if (refusal != Status::Ok) {
        return Result{refusal, 0u};
    }
    return Result{Status::Ok, rewrites(fragment, plan, residentIds) ? 1u : 0u};
}

Result transformFragment(dna3::Fragment* fragment, const RigPlan& plan, const pma::PolyAllocator<char>& alloc) {
    if (!isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    return transformMutable(*fragment, plan, alloc);
}

Result transformSet(dna3::DNA* dna, const RigPlan& plan, dna3::MemoryResource* memRes) {
    return convertAcrossSet(
        dna,
        memRes,
        [&plan](const dna3::Fragment& fragment, const pma::PolyAllocator<char>& checkAlloc) {
            return checkTransform(fragment, plan, checkAlloc);
        },
        [&plan](dna3::Fragment& fragment, const pma::PolyAllocator<char>& convertAlloc) {
            return transformMutable(fragment, plan, convertAlloc);
        });
}

}  // namespace impl

Result transformRig(dna3::Fragment* fragment,
                    tdm::fvec3 translation,
                    tdm::fvec4 rotation,
                    tdm::fvec3 scale,
                    tdm::fvec3 pivot,
                    dna3::MemoryResource* memRes) {
    if (fragment == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::RigMotion motion;
    if (!impl::motionOf(translation, rotation, scale, pivot, &motion)) {
        return Result{Status::InvalidConfig, 0u};
    }
    if (!impl::isMutable(*fragment)) {
        return Result{Status::ImmutableBacking, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    return impl::transformFragment(fragment, impl::planOf(motion, *fragment, alloc), alloc);
}

Result transformRig(dna3::DNA* dna,
                    tdm::fvec3 translation,
                    tdm::fvec4 rotation,
                    tdm::fvec3 scale,
                    tdm::fvec3 pivot,
                    dna3::MemoryResource* memRes) {
    if (dna == nullptr) {
        return Result{Status::NullArgument, 0u};
    }
    impl::RigMotion motion;
    if (!impl::motionOf(translation, rotation, scale, pivot, &motion)) {
        return Result{Status::InvalidConfig, 0u};
    }
    const pma::PolyAllocator<char> alloc{memRes};
    return impl::transformSet(dna, impl::planOf(motion, *dna, alloc), memRes);
}

}  // namespace dna3algo
