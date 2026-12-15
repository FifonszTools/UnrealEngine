// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/modules/joints/twistswing/TwistSwingComputeUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingSource.h"
#include "riglogic5/riglogic/Configuration.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/Aliases.h"
#include "riglogic5/types/TransformLayout.h"

#include <cstdint>

namespace rl5 {

namespace twistswing {

// The entries with a driver and outputs, `sourceOf[e]` entry e's row of the Source, and the lengths of their tables,
// `span` slots a joint, added to `lengths`. `verdict` is what the first such entry is refused with:
// an Euler rig's unreadable convention, or a sequence whose kernels the build left out; a unit without one compiles
// under either. Lengths past what their fields hold are refused (ModuleRefused), summed before any entry is listed;
// `sourceOf` and `lengths` are written only where every entry is listed.
template<typename TWeight>
Result listEntries(const TwistSwingSource<TWeight>& source,
                   const Result& verdict,
                   std::uint32_t span,
                   Vector<std::uint32_t>* sourceOf,
                   typename TwistSwingCompiledTables<TWeight>::Lengths* lengths);

extern template Result listEntries<dna3::TwistWeight>(const TwistSwingSource<dna3::TwistWeight>& source,
                                                      const Result& verdict,
                                                      std::uint32_t span,
                                                      Vector<std::uint32_t>* sourceOf,
                                                      TwistSwingCompiledTables<dna3::TwistWeight>::Lengths* lengths);
extern template Result listEntries<float>(const TwistSwingSource<float>& source,
                                          const Result& verdict,
                                          std::uint32_t span,
                                          Vector<std::uint32_t>* sourceOf,
                                          TwistSwingCompiledTables<float>::Lengths* lengths);

}  // namespace twistswing

// Driver rotation to twist and swing helper joints, Transform to Transform, over `twistIdTable`
// (TwistComputeUnit) or `swingIdTable` (SwingComputeUnit): one ComputeUnit per DNA3 unit u, compiled as
// the compilation (fragment, u) from unit u's entries alone and serving the LODs 0..u through a Prepare chunk
// and a chunk per entry, each serving them all, an entry's chunk reading its driver joint's rotation and writing its
// output joints', so the plan orders it after whatever writes a driver, a chunk of another unit of the type included,
// and composes a joint another module writes (a joint group) in plan order. The driver value is the Transform space's:
// the delta from the joint's neutral, the quantity RigLogic 4 read from the driver's raw controls. The fragment passed
// dna3algo::validate: no entry's driver is a joint another entry writes and no two entries write one joint, so no
// entry's chunk reads or writes a slot another entry's chunk of the unit writes. Refused, each over an entry with a
// driver and outputs alone, as no other entry is compiled: a joint the rig lacks, a twist's axis outside X..Z and,
// under Euler rotation, a descriptor rotation sequence or unit outside the enums.
template<class TUnit>
class TwistSwingComputeModule : public ComputeModule {
public:
    explicit TwistSwingComputeModule(const Configuration& config_);

    ComputeUnit* createUnit(MemoryResource* memRes) const override;
    void destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const override;
    ComputeState* createState(const ComputeUnit* unit,
                              Lane numLanes,
                              std::uint32_t numThreads,
                              MemoryResource* memRes) const override;
    void destroyState(ComputeState* state, MemoryResource* memRes) const override;
    ModuleMetadata metadata() const override;
    Result compile(CompileContext* context, ComputeUnit* unit) const override;
    // Refused (ModuleRefused) where a chunk's LODs are other than the span of the set the fragment states for `unitId`:
    // restore declares them again.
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

    // Forms `unit`'s kernel table and its two angle scales from its convention and views its block; compile's last
    // call, and the one a block moved or copied to `unit` takes.
    Result makeView(TUnit* unit) const;

private:
    // Everything of the unit the fragment and the reservation decide.
    Result compileTables(CompileContext* context, TUnit* target) const;

    Configuration config;
    TransformLayout transformLayout;
    ActiveFeatures features;
};

using TwistComputeModule = TwistSwingComputeModule<TwistComputeUnit>;
using SwingComputeModule = TwistSwingComputeModule<SwingComputeUnit>;

template<>
Result TwistSwingComputeModule<TwistComputeUnit>::differentiate(const RigInstance& instance,
                                                                const ComputeUnit* unit,
                                                                const ComputeState* state,
                                                                std::uint32_t chunk,
                                                                Lane lane,
                                                                LocalJacobian* out) const;
template<>
Result TwistSwingComputeModule<SwingComputeUnit>::differentiate(const RigInstance& instance,
                                                                const ComputeUnit* unit,
                                                                const ComputeState* state,
                                                                std::uint32_t chunk,
                                                                Lane lane,
                                                                LocalJacobian* out) const;

extern template class TwistSwingComputeModule<TwistComputeUnit>;
extern template class TwistSwingComputeModule<SwingComputeUnit>;

}  // namespace rl5
