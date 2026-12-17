// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/animatedmaps/AnimatedMapsComputeModule.h"

#include "riglogic5/modules/animatedmaps/AnimatedMapsSource.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledAnimatedMapsUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

AnimatedMapsModule::AnimatedMapsModule(const Configuration& config, MemoryResource* /*unused*/) :
    kernels{conditionalTableKernelsOf(featuresOf(config.cpu))} {
}

ComputeUnit* AnimatedMapsModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<AnimatedMapsUnit>{memRes}.newObject(memRes);
}

void AnimatedMapsModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<AnimatedMapsUnit>{memRes}.deleteObject(static_cast<AnimatedMapsUnit*>(unit));
}

ComputeState* AnimatedMapsModule::createState(const ComputeUnit* unit,
                                              Lane numLanes,
                                              std::uint32_t /*unused*/,
                                              MemoryResource* memRes) const {
    const auto& compiled = *static_cast<const AnimatedMapsUnit*>(unit);
    return createLaneListsState<AnimatedMapsState>(numLanes,
                                                   compiled.laneTiling,
                                                   memRes,
                                                   compiled.numLODs,
                                                   numLanes,
                                                   compiled.laneTiling,
                                                   memRes);
}

void AnimatedMapsModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<AnimatedMapsState>{memRes}.deleteObject(static_cast<AnimatedMapsState*>(state));
}

ModuleMetadata AnimatedMapsModule::metadata() const {
    static constexpr UnitType kUnitTypes[] = {dna3::units::animatedMapMapping};
    return ModuleMetadata{ConstArrayView<UnitType>{kUnitTypes, 1ul},
                          units::compiledAnimatedMaps,
                          1u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

namespace {

// The unit's tables: what the fragment and the reservation decide.
Result compileTables(CompileContext* context, AnimatedMapsUnit* compiled) {
    const Fragment& fragment = context->fragment();
    Ports* ports = context->ports();
    const n2io::UnitId unitId = context->metadata().unitId;
    MemoryResource* memRes = compiled->memRes;
    AnimatedMapsSource source{memRes};
    const Result read = source.read(fragment, CompileContextAccess::units(*context), unitId);
    if (!read) {
        return read;
    }
    const std::size_t rows = source.fromValues.size();
    if (rows == 0ul) {
        return Status::Ok;
    }
    // The table counts rows and outputs as uint16 and would otherwise silently keep the first 65535.
    if ((rows > std::numeric_limits<std::uint16_t>::max()) ||
        (source.outputs.objects.size() > std::numeric_limits<std::uint16_t>::max())) {
        return Status::ModuleRefused;
    }
    const Result declared = impl::declareChunk(ports,
                                               0u,
                                               context->metadata().lods,
                                               AddressSpace::AnimatedMap,
                                               ConstArrayView<PersistentId>{source.inputs.objects},
                                               ConstArrayView<PersistentId>{source.outputs.objects});
    if (!declared) {
        return declared;
    }
    const auto inputSlots = ports->readSlots(0u, AddressSpace::Control);
    const auto outputSlots = ports->writeSlots(0u, AddressSpace::AnimatedMap);
    assert(outputSlots.length() == source.outputs.objects.size());
    const ConstArrayView<std::uint16_t> inputIndices{source.inputs.positions};
    const ConstArrayView<std::uint16_t> outputIndices{source.outputs.positions};
    const ConstArrayView<float> fromValues{source.fromValues};
    const ConstArrayView<float> toValues{source.toValues};
    const ConstArrayView<float> slopeValues{source.slopeValues};
    const ConstArrayView<float> cutValues{source.cutValues};
    const std::uint16_t numRows =
        ConditionalTable::rowsOf(inputIndices, outputIndices, fromValues, toValues, slopeValues, cutValues);
    const Result allocated =
        compiled->allocate(memRes,
                           AnimatedMapsCompiledTables::Lengths{
                               static_cast<std::uint32_t>(inputSlots.length()),
                               ConditionalTable::Lengths{numRows, static_cast<std::uint32_t>(outputSlots.length())}});
    if (!allocated) {
        return allocated;
    }
    std::copy(inputSlots.begin(), inputSlots.end(), compiled->inputSlots.begin());
    std::copy(outputSlots.begin(), outputSlots.end(), compiled->outputSlots.begin());
    compiled->conditionals.assign(inputIndices, outputIndices, fromValues, toValues, slopeValues, cutValues);
    compiled->numLODs = context->metadata().numLODs;
    return Status::Ok;
}

}  // namespace

Result AnimatedMapsModule::compile(CompileContext* context, ComputeUnit* unit) const {
    auto* compiled = static_cast<AnimatedMapsUnit*>(unit);
    const Result tables = compileTables(context, compiled);
    const Result formed = makeView(compiled);
    return tables ? formed : tables;
}

Result AnimatedMapsModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitKey key) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const AnimatedMapsUnit*>(unit);
    // The one chunk's LODs are the span the unit's chunk states: restore declares them again from it.
    const dna3::LODRange lods = ports.configuration(0u).lods;
    const dna3::LODRange span = spanOf(setAt(lodSetsOf(*fragment), key.id));
    const bool dumped = (ports.chunks() == 1u) && (lods.first == span.first) && (lods.last == span.last) &&
                        (impl::dumpCompiledTables<format::CompiledAnimatedMapsUnit>(dna3::ext::image(fragment),
                                                                                    key.id,
                                                                                    source,
                                                                                    ports,
                                                                                    {},
                                                                                    FloatingPointType::Float,
                                                                                    source.memRes) != nullptr);
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::animatedMapMapping};
}

Result AnimatedMapsModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<AnimatedMapsUnit*>(unit);
    const n2io::UnitId unitId = context->metadata().unitId;
    const Result refused{Status::ModuleRefused, dna3::units::animatedMapMapping};
    using Unit = format::CompiledAnimatedMapsUnit;
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(context->fragment(), unitId), &arrays)) {
        return refused;
    }
    const AnimatedMapsCompiledTables::Lengths lengths{
        static_cast<std::uint32_t>(arrays.arrays[7].length),
        ConditionalTable::Lengths{static_cast<std::uint32_t>(arrays.arrays[0].length),
                                  static_cast<std::uint32_t>(arrays.arrays[8].length)}};
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), target, {}, FloatingPointType::Float, target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    if ((target->conditionals.getNumRows() == 0u) || !target->conditionals.bounded(target->inputSlots.size())) {
        return refused;
    }
    target->numLODs = context->metadata().numLODs;
    const Result declared = impl::declareChunk(context->ports(),
                                               0u,
                                               context->metadata().lods,
                                               AddressSpace::AnimatedMap,
                                               ConstArrayView<Slot>{target->inputSlots.data(), target->inputSlots.size()},
                                               ConstArrayView<Slot>{target->outputSlots.data(), target->outputSlots.size()});
    return declared ? makeView(target) : declared;
}

Result AnimatedMapsModule::makeView(AnimatedMapsUnit* unit) const {
    unit->laneTiling = kernels.tiling;
    return unit->view();
}

void AnimatedMapsModule::evaluate(const ComputeUnit* unit,
                                  ComputePoolState* pool,
                                  ComputeState* state,
                                  const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    float* outputs = pool->buffer();
    const auto& compiled = *static_cast<const AnimatedMapsUnit*>(unit);
    const float* controls = instance->values(AddressSpace::Control).data();
    float* maps = instance->values(AddressSpace::AnimatedMap).data();
    const Lane stride = instance->laneStride();
    const Slot* inputSlots = compiled.inputSlots.data();
    const Slot* outputSlots = compiled.outputSlots.data();
    const LaneLists& lists = partitionLanes(instance, chunk.lod, pool->lod(0u), &kernels.tiling, laneListsOf(state));
    if (lists.tiled()) {
        kernels.lanes(compiled.conditionals,
                      controls,
                      inputSlots,
                      maps,
                      outputSlots,
                      stride,
                      lists.tiledLanes(),
                      outputs + paddedToCacheLines<float>(compiled.outputSlots.size()));
    }
    for (std::size_t i = 0ul; i < lists.listed; ++i) {
        calculateForwardLane(compiled.conditionals, controls, inputSlots, maps, outputSlots, stride, lists.laneList[i], outputs);
    }
}

}  // namespace rl5
