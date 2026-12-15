// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/RigMotion.h"

#include <dna3/Fragment.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/TransformConstraints.h>

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

namespace {

// What a joint list names: InvalidSource for a joint outside the set, else
// Unrepresentable for a root, else Ok.
Status jointsVerdict(n2io::Buffer<const n2io::PersistentId> joints, const RigHierarchy& hierarchy) {
    if (namesOutside(joints, hierarchy)) {
        return Status::InvalidSource;
    }
    return namesRoot(joints, hierarchy) ? Status::Unrepresentable : Status::Ok;
}

// A transform scatter op's translation output on a root is a delta in the
// root's parent frame - the world - which no stored value rotates.
Status scatterVerdict(const n2io::Proxy<const dna3::MLTransformScatter>& scatter, const RigHierarchy& hierarchy) {
    const auto joints = scatter.outputJointIds();
    const auto attributes = scatter.outputAttributes();
    const auto length = joints.length() < attributes.length() ? joints.length() : attributes.length();
    bool writesRoot = false;
    for (n2io::LengthType i = 0; i < length; ++i) {
        if (!familyHolds(kTranslationFamily, attributes[i])) {
            continue;
        }
        if (isOutside(hierarchy, joints[i])) {
            return Status::InvalidSource;
        }
        writesRoot = writesRoot || isRoot(hierarchy, joints[i]);
    }
    return writesRoot ? Status::Unrepresentable : Status::Ok;
}

Status constraintVerdict(const dna3::Fragment& fragment,
                         const RigHierarchy& hierarchy,
                         const pma::Vector<std::uint32_t>& residentIds) {
    for (const auto chunk : residentIds) {
        const Status transform = jointsVerdict(fragment.transformConstraints(chunk).constrainedJointIds(), hierarchy);
        if (transform != Status::Ok) {
            return transform;
        }
        const Status direction = jointsVerdict(fragment.directionConstraints(chunk).constrainedJointIds(), hierarchy);
        if (direction != Status::Ok) {
            return direction;
        }
    }
    return Status::Ok;
}

Status chunkRotationVerdict(const dna3::Fragment& fragment, const RigHierarchy& hierarchy, std::uint32_t chunk) {
    const auto scatters = fragment.mlTransformScatters(chunk).transformScatters();
    for (n2io::LengthType s = 0; s < scatters.length(); ++s) {
        const Status scatter = scatterVerdict(scatters[s], hierarchy);
        if (scatter != Status::Ok) {
            return scatter;
        }
    }
    return Status::Ok;
}

Status rotationVerdict(const dna3::Fragment& fragment,
                       const RigHierarchy& hierarchy,
                       const pma::Vector<std::uint32_t>& residentIds) {
    for (const auto unitId : residentIds) {
        const Status chunk = chunkRotationVerdict(fragment, hierarchy, unitId);
        if (chunk != Status::Ok) {
            return chunk;
        }
    }
    return Status::Ok;
}

}  // namespace

Status checkRigMeaning(const dna3::Fragment& fragment, const RigPlan& plan, const pma::Vector<std::uint32_t>& residentIds) {
    if (plan.motion.scales && anyScatterRowOf(fragment, residentIds, kTranslationFamily)) {
        return Status::Unrepresentable;
    }
    if (isRigid(plan.motion)) {
        const Status constraints = constraintVerdict(fragment, plan.hierarchy, residentIds);
        if (constraints != Status::Ok) {
            return constraints;
        }
    }
    return plan.motion.rotates ? rotationVerdict(fragment, plan.hierarchy, residentIds) : Status::Ok;
}

}  // namespace impl
}  // namespace dna3algo
