// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/TransformLayout.h"

#include <cstddef>
#include <cstdint>

namespace rl5 {

class ConstraintsComputeUnit;
struct ConstraintsEntry;
struct ConstraintsPathStep;

// Joint constraints, Transform to Transform, over the `transformConstraints` and `directionConstraints` tables of one
// DNA3 unit id: one ComputeUnit per id, compiled as the compilation (fragment, u) from unit u's entries alone and
// serving the LODs 0..u through a Prepare chunk and a chunk per group, each serving them all, the entries active
// there in their groups. An entry writes the attributes it lists of its constrained joint as that joint's local
// transform, replacing the slot's value (`StorePolicy::Overwrite`): DNA3 admits one writer per (joint, attribute)
// across the constraint tables, twist, swing and the ML transform scatters, and no delta block row on a written slot. Every input
// is a Transform slot read in the constrained joint's parent frame through the hierarchy, the path joints' current locals
// composed from the parent down (a driver the integrator feeds, or a joint another writer the plan orders first produces), so no
// world frame exists. Evaluation order within the unit is derived from the data: an entry runs after every entry writing a slot
// its paths read, through a reference or the hierarchy between a target and the parent frame; independent entries of one group
// keep ordinal order (the transform table's entries, then the aim table's); a cycle the entries' reads close, through a reference
// or through the hierarchy, is refused as PortCycle: dna3algo's ConstraintDependencyCycle judges the same relation, and the
// module's refusal is engine self-defence. Refused as well: a joint the rig lacks, a listed scale attribute, an attribute tag
// naming no attribute, and under Euler rotation a descriptor rotation sequence or unit outside the enums.
class ConstraintsComputeModule : public ComputeModule {
public:
    explicit ConstraintsComputeModule(const Configuration& config_);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    Result dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const override;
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

    // Views `unit`'s block and forms over the views what the block does not hold, the unit's kernel table, the two
    // angle scales of its convention and its pool buffer length; compile calls it once the block is laid, and a block moved
    // or copied to `unit` takes it.
    Result makeView(ConstraintsComputeUnit* unit) const;

private:
    Configuration config;
    TransformLayout transformLayout;
    ActiveFeatures features;
};

// One entry while the unit is built: its constrained joint in the hierarchy's numbering and the steps its paths
// walk, hierarchy joints until compile numbers them onto the unit's.
struct EntryBuild {
    std::uint32_t constrainedJoint;  // 4: hierarchy index of the constrained joint
    std::uint32_t stepsOffset;       // 0: steps[0, 3) the entry's paths, its targets' then its up object's
    std::uint32_t numSteps;          // 3
    PersistentId constrained;        // the constrained joint's id
    std::uint32_t source;            // 0: the Source entry
};

// The entries' write-before-read relation by hierarchy joint: an entry r reads what w writes where a path of r steps
// through w's constrained joint (w itself included: a cycle of one), or where r is an aim, w another entry of r's
// joint writing its translation, read as the aim's own and never a path. `writers[writerOffsets[j], writerOffsets[j +
// 1])` the entries constraining joint j and `readers[readerOffsets[j], readerOffsets[j + 1])` the entries a step of
// which reads j, each once, both in ordinal order; `readsOwn[e]` whether a path of e steps through its own joint.
struct ConstraintsDependencies {
    Vector<std::uint32_t> writerOffsets;
    Vector<std::uint32_t> writers;
    Vector<std::uint32_t> readerOffsets;
    Vector<std::uint32_t> readers;
    Vector<std::uint8_t> readsOwn;

    explicit ConstraintsDependencies(MemoryResource* memRes);
};

// `builds`' dependencies over `steps` (hierarchy joints below `numJoints`), in the steps plus the entries and joints.
ConstraintsDependencies dependenciesOf(ConstArrayView<EntryBuild> builds,
                                       ConstArrayView<ConstraintsPathStep> steps,
                                       std::size_t numJoints,
                                       MemoryResource* memRes);

// The entries' evaluation order: Kahn's walk over `dependencies`, the lowest ordinal of the ready entries first, so
// independent entries keep ordinal order whatever the table's entry order; false on a cycle. `entries` give each
// one's type and translation write.
bool orderEntries(const ConstraintsDependencies& dependencies,
                  ConstArrayView<EntryBuild> builds,
                  ConstArrayView<ConstraintsEntry> entries,
                  Vector<std::uint32_t>* order,
                  MemoryResource* memRes);

}  // namespace rl5
