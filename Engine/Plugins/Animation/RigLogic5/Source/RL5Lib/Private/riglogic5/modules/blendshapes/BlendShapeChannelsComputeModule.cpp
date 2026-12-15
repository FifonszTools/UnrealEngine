// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeModule.h"

#include "riglogic5/modules/blendshapes/BlendShapeChannelsSource.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledBlendShapeChannelsUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rl5 {

ComputeUnit* BlendShapeChannelsModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<BlendShapeChannelsUnit>{memRes}.newObject(memRes);
}

void BlendShapeChannelsModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<BlendShapeChannelsUnit>{memRes}.deleteObject(static_cast<BlendShapeChannelsUnit*>(unit));
}

ComputeState* BlendShapeChannelsModule::createState(const ComputeUnit* unit,
                                                    Lane numLanes,
                                                    std::uint32_t /*unused*/,
                                                    MemoryResource* memRes) const {
    return createLaneListsState<BlendShapeChannelsState>(numLanes,
                                                         blendShapeChannelsLaneTiling,
                                                         memRes,
                                                         static_cast<const BlendShapeChannelsUnit*>(unit)->numLODs,
                                                         numLanes,
                                                         memRes);
}

void BlendShapeChannelsModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<BlendShapeChannelsState>{memRes}.deleteObject(static_cast<BlendShapeChannelsState*>(state));
}

ModuleMetadata BlendShapeChannelsModule::metadata() const {
    static constexpr UnitType kUnitTypes[] = {dna3::units::blendShapeChannelIdTable};
    return ModuleMetadata{ConstArrayView<UnitType>{kUnitTypes, 1ul},
                          units::compiledBlendShapeChannels,
                          1u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

namespace {

// The distinct slots of `rows` in the order they first appear: the order the compile declares its objects in. `marks`
// holds a zero at every slot of `rows`, and holds them again on return.
void distinctSlots(ConstArrayView<Slot> rows, Vector<std::uint8_t>* marks, Vector<Slot>* slots) {
    slots->clear();
    for (const Slot slot : rows) {
        if ((*marks)[slot] == 0u) {
            (*marks)[slot] = 1u;
            slots->push_back(slot);
        }
    }
    for (const Slot slot : *slots) {
        (*marks)[slot] = 0u;
    }
}

// The unit's tables: what the fragment and the reservation decide.
Result compileTables(CompileContext* context, BlendShapeChannelsUnit* compiled) {
    const Fragment& fragment = context->fragment();
    Ports* ports = context->ports();
    const n2io::UnitId unitId = context->unitId();
    MemoryResource* memRes = compiled->memRes;
    BlendShapeChannelsSource source{memRes};
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    const Result read = source.read(fragment, resident, unitId);
    if (!read) {
        return read;
    }
    const std::size_t rows = source.inputs.size();
    if (rows == 0ul) {
        // No chunk declared: the core drops the unit.
        return Status::Ok;
    }
    BlendShapeChannelsCompiledTables::Lengths lengths{};
    if (!asLength(rows, &lengths.rows)) {
        return Status::ModuleRefused;
    }
    PortObjects inputs{memRes};
    inputs.trackBehaviorInputs(fragment, resident, unitId);
    PortObjects outputs{memRes};
    outputs.track(fragment, resident, dna3::objects::BlendShapeChannel, unitId);
    for (std::size_t row = 0ul; row < rows; ++row) {
        inputs.add(source.inputs[row]);
        outputs.add(source.outputs[row]);
    }
    const Result declared = impl::declareChunk(ports,
                                               0u,
                                               context->lods(),
                                               AddressSpace::BlendShapeWeight,
                                               ConstArrayView<PersistentId>{inputs.objects},
                                               ConstArrayView<PersistentId>{outputs.objects});
    if (!declared) {
        return declared;
    }
    const auto inputSlots = ports->readSlots(0u, AddressSpace::Control);
    const auto outputSlots = ports->writeSlots(0u, AddressSpace::BlendShapeWeight);
    compiled->numLODs = context->metadata().numLODs;
    const Result allocated = compiled->allocate(memRes, lengths);
    if (!allocated) {
        return allocated;
    }
    for (std::size_t row = 0ul; row < rows; ++row) {
        compiled->inputSlots[row] = inputSlots[inputs.positions[row]];
        compiled->outputSlots[row] = outputSlots[outputs.positions[row]];
    }
    return Status::Ok;
}

}  // namespace

// `lod` is the unit id: the core compiles a per-unit module once per blendShapeChannelIdTable unit.
Result BlendShapeChannelsModule::compile(CompileContext* context, ComputeUnit* unit) const {
    auto* compiled = static_cast<BlendShapeChannelsUnit*>(unit);
    const Result tables = compileTables(context, compiled);
    const Result formed = makeView(compiled);
    return tables ? formed : tables;
}

Result BlendShapeChannelsModule::dump(const ComputeUnit* unit,
                                      const Ports& ports,
                                      Fragment* fragment,
                                      n2io::UnitId unitId) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const BlendShapeChannelsUnit*>(unit);
    // The one chunk's LODs are the span the unit's chunk states: restore declares them again from it.
    const LODRange lods = ports.configuration(0u).lods;
    const LODRange span = spanOf(setAt(lodSetsOf(*fragment), unitId));
    const bool dumped = (ports.chunks() == 1u) && (lods.first == span.first) && (lods.end == span.end) &&
                        impl::dumpCompiledTables<format::CompiledBlendShapeChannelsUnit>(dna3::ext::image(fragment),
                                                                                         unitId,
                                                                                         source,
                                                                                         ports,
                                                                                         {},
                                                                                         FloatingPointType::Float,
                                                                                         source.memRes) != nullptr;
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::blendShapeChannelIdTable};
}

Result BlendShapeChannelsModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<BlendShapeChannelsUnit*>(unit);
    const n2io::UnitId unitId = context->unitId();
    const Result refused{Status::ModuleRefused, dna3::units::blendShapeChannelIdTable};
    using Unit = format::CompiledBlendShapeChannelsUnit;
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(context->fragment(), unitId), &arrays)) {
        return refused;
    }
    const BlendShapeChannelsCompiledTables::Lengths lengths{static_cast<std::uint32_t>(arrays.arrays[0].length)};
    if (lengths.rows == 0u) {
        return refused;
    }
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), target, {}, FloatingPointType::Float, target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    target->numLODs = context->metadata().numLODs;
    MemoryResource* memRes = target->memRes;
    // A mark per slot up to the highest the rows name.
    Slot highest = 0u;
    for (const Slot slot : target->inputSlots) {
        highest = std::max(highest, slot);
    }
    for (const Slot slot : target->outputSlots) {
        highest = std::max(highest, slot);
    }
    Vector<std::uint8_t> marks(static_cast<std::size_t>(highest) + 1u, std::uint8_t{0u}, memRes);
    Vector<Slot> inputs{memRes};
    Vector<Slot> outputs{memRes};
    distinctSlots(ConstArrayView<Slot>{target->inputSlots.data(), target->inputSlots.size()}, &marks, &inputs);
    distinctSlots(ConstArrayView<Slot>{target->outputSlots.data(), target->outputSlots.size()}, &marks, &outputs);
    const Result declared = impl::declareChunk(context->ports(),
                                               0u,
                                               context->lods(),
                                               AddressSpace::BlendShapeWeight,
                                               ConstArrayView<Slot>{inputs},
                                               ConstArrayView<Slot>{outputs});
    return declared ? makeView(target) : declared;
}

Result BlendShapeChannelsModule::makeView(BlendShapeChannelsUnit* unit) const {
    return unit->view();
}

// Assignment, one row per channel. The groups whose every lane participates copy as one per row; the
// other participating lanes copy within the row.
// 16 lanes, lanes 0..7 and 9, 10, 12, 13 at this chunk's LOD, rows r0 (slot 4 -> 2), r1 (5 -> 3):
//   group {0}:            r0 memcpy controls[4*16 + 0..7] -> weights[2*16 + 0..7], r1 the same from 5*16 to 3*16
//   listed {9,10,12,13}:  four lanes share each row's two pointers, lane by lane within the row
// Three listed lanes and no group instead: lane by lane over the rows, a strided address per copy.
void BlendShapeChannelsModule::evaluate(const ComputeUnit* unit,
                                        ComputePoolState* pool,
                                        ComputeState* state,
                                        const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& compiled = *static_cast<const BlendShapeChannelsUnit*>(unit);
    const float* controls = instance->values(AddressSpace::Control).data();
    float* weights = instance->values(AddressSpace::BlendShapeWeight).data();
    const Lane stride = instance->laneStride();
    const Slot* inputSlots = compiled.inputSlots.data();
    const Slot* outputSlots = compiled.outputSlots.data();
    const std::size_t rows = compiled.inputSlots.size();
    const LaneLists& lists =
        partitionLanes(instance, chunk.lod, pool->lod(0u), &blendShapeChannelsLaneTiling, laneListsOf(state));
    const ConstArrayView<Lane> groups = lists.vectors();
    const Lane* laneList = lists.laneList;
    const std::size_t listed = lists.listed;
    // From four listed lanes on they share each row's two pointers; up to three copy as the lane-by-lane
    // path does, a row's pointers per listed lane costing more than its strided address (pinned on a face rig
    // at 8 lanes against that path: 1.33 at one listed lane, 1.13 at two, 1.04 at three, 0.83 at four).
    const bool sharesRows = (listed >= 4ul);
    const std::size_t shared = sharesRows ? listed : 0ul;
    if ((groups.size() != 0ul) || sharesRows) {
        for (std::size_t row = 0ul; row < rows; ++row) {
            const float* source = controls + static_cast<std::size_t>(inputSlots[row]) * stride;
            float* dest = weights + static_cast<std::size_t>(outputSlots[row]) * stride;
            for (const Lane group : groups) {
                std::memcpy(dest + group, source + group, blendShapeChannelsLaneTiling.widths.tile * sizeof(float));
            }
            for (std::size_t l = 0ul; l < shared; ++l) {
                dest[laneList[l]] = source[laneList[l]];
            }
        }
    }
    if (!sharesRows) {
        for (std::size_t l = 0ul; l < listed; ++l) {
            const Lane lane = laneList[l];
            for (std::size_t row = 0ul; row < rows; ++row) {
                weights[address(outputSlots[row], lane, stride)] = controls[address(inputSlots[row], lane, stride)];
            }
        }
    }
}

}  // namespace rl5
