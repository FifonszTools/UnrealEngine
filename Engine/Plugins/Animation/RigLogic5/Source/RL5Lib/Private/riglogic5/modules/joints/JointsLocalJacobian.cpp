// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/JointsLocalJacobian.h"

#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/JointsComputeModule.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace {

// A Linear group's rows add its weights times its columns, so its entries are the weights, the same at every value:
// read a column at a time through the group's own kernel over that column alone at an input of one, which answers
// the stored weights in the storage's value type and block layout. A Linear group's added value r is its row r; one
// converting no rotation adds every row.
Result differentiateAdded(const JointsComputeUnit& unit, const JointGroup& group, JointsLocalJacobian* out) {
    const GroupView& view = group.view;
    JointsLocalJacobian& scratch = *out;
    const std::uint16_t* dense = unit.dense.data();
    const std::uint32_t rows = view.region.rows.size;
    const std::uint32_t walked = view.region.columns.size;
    for (std::uint32_t c = 0u; c < walked; ++c) {
        const auto column = static_cast<std::uint16_t>(c);
        unit.linear.oneLaneActive(view, dense, dense, unit.conversion, &column, 1u, scratch.ones.data(), scratch.weights.data());
        // The column's weights are the derivative of each read it sums.
        for (std::uint32_t read = c, next = secondReadOf(walked, group.view.numMergedPairs, c); read != kNoRead;
             read = next, next = kNoRead) {
            for (std::uint32_t r = 0u; r < rows; ++r) {
                // A weight of zero is zero at every value: no entry.
                if (scratch.weights[r] == 0.0f) {
                    continue;
                }
                const Result added = out->add(r, read, scratch.weights[r]);
                if (!added) {
                    return added;
                }
            }
        }
    }
    return Status::Ok;
}

}  // namespace

JointsLocalJacobian::JointsLocalJacobian(const JointsComputeUnit& unit,
                                         const joints::JacobianKernels& kernels_,
                                         MemoryResource* memRes) :
    LocalJacobian{memRes},
    ones{unit.dense.size(), 1.0f, memRes},
    weights{unit.dense.size(), 0.0f, memRes},
    inputs{unit.dense.size(), 0.0f, memRes},
    values{unit.dense.size(), 0.0f, memRes},
    quadSlopes{memRes},
    deltas{memRes},
    blends{memRes},
    blended{memRes},
    kernels(kernels_) {
    std::size_t rotations = 0ul;
    std::size_t deltaLength = 0ul;
    std::size_t columns = 0ul;
    for (const JointGroup& group : unit.storage.groups) {
        if (group.kind == JointGroupKind::Linear) {
            rotations = std::max<std::size_t>(rotations, group.view.rotations);
        } else {
            deltaLength = std::max(deltaLength, lengthOf<float>(group.view.region.rows.size, group.view.region.columns.size));
            columns = std::max<std::size_t>(columns, group.view.region.columns.size);
        }
    }
    quadSlopes.resize(12ul * rotations);
    deltas.resize(deltaLength);
    blends.resize(8ul * columns);
    blended.resize(4ul * columns);
}

JointsLocalJacobian::~JointsLocalJacobian() = default;

LocalJacobian* JointsComputeModule::createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<JointsLocalJacobian> alloc{memRes};
    return alloc.newObject(*static_cast<const JointsComputeUnit*>(unit),
                           armOf(features, joints::jacobianKernelsPrecise(), joints::jacobianKernelsFast()),
                           alloc.getMemoryResource());
}

void JointsComputeModule::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<JointsLocalJacobian>{memRes}.deleteObject(static_cast<JointsLocalJacobian*>(jacobian));
}

// The lists are the chunk's group's, its columns as read and its writes as declared (DeclaredWrites): its rows, then a w
// and the absent elements per rotation a quaternion rig's Linear group converts, or four per joint a Quaternion group
// blends; a Prepare chunk writes no slot. A rotation's rows are of the value the group computes, the rotation it stores
// where the chunk is exclusive (`overwrites`) and multiplies in otherwise.
Result JointsComputeModule::differentiate(const RigInstance& instance,
                                          const ComputeUnit* unit,
                                          const ComputeState* /*unused*/,
                                          std::uint32_t chunk,
                                          Lane lane,
                                          LocalJacobian* out) const {
    const auto& source = *static_cast<const JointsComputeUnit*>(unit);
    // A Prepare chunk writes no slot.
    if ((chunk == 0u) || (chunk > source.storage.groups.size())) {
        return Status::Ok;
    }
    const std::uint32_t g = chunk - 1u;
    const JointGroup& group = source.storage.groups[g];
    const bool quaternionRig = (config.rotationType == RotationType::Quaternions);
    auto& scratch = *static_cast<JointsLocalJacobian*>(out);
    const bool linearGroup = (group.kind == JointGroupKind::Linear);
    if (linearGroup && (group.view.rotations == 0u)) {
        return differentiateAdded(source, group, &scratch);
    }
    const float* controls = instance.values(AddressSpace::Control).data();
    const Lane laneStride = instance.laneStride();
    gatherInputs(source, group, controls, scratch.inputs.data(), lane, laneStride);
    return linearGroup ? scratch.kernels.linear(source, group, &scratch)
                       : scratch.kernels.quaternion(source, group, quaternionRig, &scratch);
}

}  // namespace rl5
