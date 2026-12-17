// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/joints/JointStorage.h"
#include "riglogic5/modules/joints/linear/Kernels.h"
#include "riglogic5/modules/joints/quaternion/Kernels.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/Utils.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

// Both families' kernels for the features, the rig's representation and rotation sequence: the Precise arm's, or
// under the Fast arm every kernel that computes a value the Fast entry's and the layout writers the Precise one's.
struct JointKernels {
    linear::Kernels linear;
    quaternion::Kernels quaternion;
};

JointKernels kernelsOf(const ActiveFeatures& features, RotationType rotationType, tdm::rot_seq sequence, bool prefetch);

// Whether every index a restore's read of a unit's values and formGroups form over its laid groups lies in its tables:
// each record's lengths and type a compile's and its block height one recordBounded decodes, its pairs at most half its columns
// and kMaxMergedPairs, none in a Quaternion group; the groups' values, their walked columns', contiguous at their walks' half
// blocks, the last ending at `valuesLength`; a Linear group's listed elements each one to seven, one short of seven, its
// converted rows no more than its rows, at most three per rotation of the unit 65,535, its write list its rows then a w and the
// absent elements a quad (DeclaredWrites); `rotationElements`, `columnSlots` (the groups' read lists back to back) and
// `writeSlots` (their write lists) exactly as long as the groups read; a quad's four slots consecutive, x first. What a slot
// indexes is the ports' to bound.
bool bounded(ConstArrayView<format::CompiledJointGroup> laid,
             ConstArrayView<std::uint8_t> rotationElements,
             ConstArrayView<Slot> columnSlots,
             ConstArrayView<Slot> writeSlots,
             std::size_t valuesLength,
             const JointKernels& kernels,
             bool quaternionRig);

// Controls to joint attributes over `deltaBlocks`: one ComputeUnit per DNA3 unit u, compiled as the
// compilation (fragment, u) from unit u's rows alone and serving the LODs 0..u through a Prepare chunk
// and a chunk per group at each; a Linear group's rows add, a Quaternion
// group's blend, written in the rig's rotation representation. Nothing is shared between units: a
// retired unit's storage is read by nothing else. The Prepare chunk lists a one-lane instance's nonzero
// columns from every control the unit's Linear groups read, once a control, and every group follows it. A
// rig where a control one kernel group reads follows, through other units, a joint another kernel group of
// the unit writes at the same LOD is planned with the Prepare chunk dispatched again ahead of the one reading;
// one where the control and the joint are one kernel group's is a port cycle, refused at validate and create.
class JointsComputeModule : public ComputeModule {
public:
    explicit JointsComputeModule(const Configuration& config_);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    // Holds `listed` to the block layout `stated`'s instruction set lays (blockLayoutOf), whatever set the module runs:
    // a word differing in kRelaidBlockLayoutFields alone, or values of the other storage type than `stated`'s (into halves
    // where this build holds them), Adapted.
    CompilationStatus validate(const Configuration& stated, const CompiledModuleMetadata& listed) const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitKey key) const override;
    // Refused where a group is of a type the build lays no kernel table of for the rig's rotation sequence, as its
    // compile is.
    Result restore(CompileContext* context, ComputeUnit* unit) const override;
    void evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const override;
    LocalJacobian* createLocalJacobian(const ComputeUnit* unit, MemoryResource* memRes) const override;
    void destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const override;
    Result differentiate(const RigInstance& instance,
                         const ComputeUnit* unit,
                         const ComputeState* state,
                         std::uint32_t chunk,
                         Lane lane,
                         LocalJacobian* out) const override;

private:
    Configuration config;
    ActiveFeatures features;
    std::uint16_t blockLayout;
};

}  // namespace rl5
