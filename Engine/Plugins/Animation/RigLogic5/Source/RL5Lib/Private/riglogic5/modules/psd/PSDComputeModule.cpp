// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/psd/PSDComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledPSDUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/modules/psd/LaneKernel.h"
#include "riglogic5/modules/psd/OneLaneKernel.h"
#include "riglogic5/modules/psd/PSDComputeState.h"
#include "riglogic5/modules/psd/PSDComputeUnit.h"
#include "riglogic5/modules/psd/PSDSource.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/Macros.h"

#include <dna3/DNA.h>
#include <dna3/Views.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace {

LaneTiling tilingOf(const psd::Kernels& kernels) {
    if (kernels.lanes == nullptr) {
        return LaneTiling{};
    }
    const LaneWidths widths{kernels.vectorWidth, kernels.narrowWidth};
    const LaneThresholds thresholds{psd::laneThreshold(widths.tile), psd::laneThreshold(widths.tail)};
    return LaneTiling{widths, thresholds};
}

// The last of the span of consecutive LODs from `lod` through `lodsLast` holding the nets `lod` holds.
std::uint32_t runLast(const PSDSource& source, std::uint32_t lod, std::uint32_t lodsLast) {
    const std::uint32_t first = source.netsAtOffsets[lod];
    const std::uint32_t end = source.netsAtOffsets[lod + 1u];
    std::uint32_t last = lod;
    while ((last < lodsLast) && ((source.netsAtOffsets[last + 2u] - source.netsAtOffsets[last + 1u]) == (end - first)) &&
           std::equal(source.netsAt.data() + first,
                      source.netsAt.data() + end,
                      source.netsAt.data() + source.netsAtOffsets[last + 1u])) {
        ++last;
    }
    return last;
}

// A chunk per span of consecutive LODs of the span the unit's chunk states holding the same nets, over the unit's table;
// the unit's block laid, its ports declared and the slot tables filled from the declarations.
Result declareChunks(CompileContext* context, const PSDSource& source, PSDComputeUnit* target) {
    Ports* ports = context->ports();
    PSDComputeUnit& unit = *target;
    const dna3::LODRange span = context->metadata().lods;
    std::uint32_t numChunks = 0u;
    for (std::uint32_t lod = span.first; lod <= span.last; lod = runLast(source, lod, span.last) + 1u) {
        ++numChunks;
    }
    PSDCompiledTables::Lengths lengths{0u, numChunks, 0u, 0u};
    if (!asLength(source.nets.size(), &lengths.nets) || !asLength(source.inputs.objects.size(), &lengths.inputs) ||
        !asLength(source.inputs.positions.size(), &lengths.inputIndices)) {
        return Status::ModuleRefused;
    }
    const std::uint32_t numInputs = lengths.inputs;
    const Result allocated = unit.allocate(unit.memRes, lengths);
    if (!allocated) {
        return allocated;
    }
    std::copy(source.nets.begin(), source.nets.end(), unit.nets.begin());
    std::copy(source.inputs.positions.begin(), source.inputs.positions.end(), unit.inputIndices.begin());
    std::fill(unit.inputSlots.begin(), unit.inputSlots.end(), kInvalidSlot);
    std::fill(unit.outputSlots.begin(), unit.outputSlots.end(), kInvalidSlot);
    Vector<PersistentId> writes{unit.memRes};
    std::uint32_t chunk = 0u;
    for (std::uint32_t lod = span.first; lod <= span.last; ++chunk) {
        const std::uint32_t first = source.netsAtOffsets[lod];
        const std::uint32_t end = source.netsAtOffsets[lod + 1u];
        const std::uint32_t last = runLast(source, lod, span.last);
        const dna3::LODRange lods{lod, last};
        lod = last + 1u;
        const PSDChunk record{0u, end - first, numInputs};
        writes.clear();
        for (std::uint32_t i = first; i < end; ++i) {
            writes.push_back(source.outputs[source.netsAt[i]]);
        }
        const Result declared = impl::declareChunk(ports,
                                                   chunk,
                                                   lods,
                                                   AddressSpace::Control,
                                                   ConstArrayView<PersistentId>{source.inputs.objects.data(), record.numInputs},
                                                   ConstArrayView<PersistentId>{writes});
        if (!declared) {
            return declared;
        }
        const auto readSlots = ports->readSlots(chunk, AddressSpace::Control);
        const auto writeSlots = ports->writeSlots(chunk, AddressSpace::Control);
        assert((readSlots.length() <= unit.inputSlots.size()) && (record.netsOffset <= unit.outputSlots.size()) &&
               (writeSlots.length() <= unit.outputSlots.size() - std::size_t{record.netsOffset}));
        std::copy(readSlots.begin(), readSlots.end(), unit.inputSlots.begin());
        std::copy(writeSlots.begin(),
                  writeSlots.end(),
                  unit.outputSlots.begin() + static_cast<std::ptrdiff_t>(record.netsOffset));
        unit.chunks[chunk] = record;
    }
    return Status::Ok;
}

// Everything of the unit the fragment and the reservation decide.
Result compileTables(CompileContext* context, PSDComputeUnit* target) {
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->metadata().unitId;
    target->unit = unitId;
    target->numLODs = context->metadata().numLODs;
    const dna3::LODRange lods = context->metadata().lods;
    if (lods.first > lods.last) {
        return Status::Ok;
    }
    // The schema permits a LOD without a psdControlIdTable unit of its own.
    const n2io::Unit controls = fragment.unit(dna3::units::psdControlIdTable, unitId);
    if (!controls) {
        return Status::Ok;
    }
    if ((controls.status() != n2io::UnitStatus::Ready) ||
        !context->loaded(ConstArrayView<UnitType>{kBehaviorInputTables, std::extent<decltype(kBehaviorInputTables)>::value})) {
        return Status::NotResident;
    }
    PSDSource source{target->memRes};
    const Result read = source.read(fragment, CompileContextAccess::units(*context), unitId);
    if (!read) {
        return read;
    }
    if (source.nets.empty()) {
        return Status::Ok;
    }
    return declareChunks(context, source, target);
}

// Every index the kernels follow from a chunk of a restored unit's `tables` lies in its table, as a compile lays them:
// a net's inputs in inputIndices, starting where the net before it ends (no overlap, no gap: the walk stays linear in
// the table), each a position below the chunk's numInputs, which inputSlots holds; the chunk's nets in nets and
// outputSlots; the stored ends `lodEnds` rising from `lods.first` to one past `lods.last`, the span the unit's chunk
// states; inputSlots no
// longer than the widest chunk reads, since the unit's `poolBufferSize` is stated from it. The slots themselves are the
// ports' to bound.
bool compiledTablesBounded(const PSDCompiledTables& tables, ConstArrayView<std::uint32_t> lodEnds, dna3::LODRange lods) {
    if ((tables.chunks.size() == 0u) || (lodEnds.size() != tables.chunks.size())) {
        return false;
    }
    std::uint32_t lodEnd = lods.first;
    std::size_t widest = 0u;
    for (std::size_t c = 0u; c < tables.chunks.size(); ++c) {
        const PSDChunk& chunk = tables.chunks[c];
        if ((lodEnds[c] <= lodEnd) || (chunk.numInputs > tables.inputSlots.size()) || (chunk.netsOffset > tables.nets.size()) ||
            (chunk.numNets > tables.nets.size() - chunk.netsOffset)) {
            return false;
        }
        lodEnd = lodEnds[c];
        widest = std::max<std::size_t>(widest, chunk.numInputs);
        for (std::size_t n = chunk.netsOffset; n < std::size_t{chunk.netsOffset} + chunk.numNets; ++n) {
            const PSDNet& net = tables.nets[n];
            const std::size_t start =
                (n == 0u) ? 0u : std::size_t{tables.nets[n - 1u].offset} + std::size_t{tables.nets[n - 1u].size};
            if ((net.offset != start) || (net.offset > tables.inputIndices.size()) ||
                (net.size > tables.inputIndices.size() - net.offset)) {
                return false;
            }
            for (std::size_t i = net.offset; i < std::size_t{net.offset} + net.size; ++i) {
                if (tables.inputIndices[i] >= chunk.numInputs) {
                    return false;
                }
            }
        }
    }
    return (std::uint64_t{lodEnd} == std::uint64_t{lods.last} + 1u) && (tables.inputSlots.size() <= widest);
}

}  // namespace

namespace psd {

Kernels kernelsScalar() {
    return Kernels{nullptr, 0u, 0u};
}

Kernels kernelsSSE() {
    return Kernels{nullptr, 0u, 0u};
}

namespace {

using Entry = Kernels (*)();

constexpr InstructionSets<Entry> kKernels{&kernelsScalar, &kernelsSSE, &kernelsAVX, &kernelsAVX512, &kernelsNEON};

}  // namespace

Kernels kernelsOf(const ActiveFeatures& features) {
    return kKernels[features.instructionSet]();
}

}  // namespace psd

PSDComputeModule::PSDComputeModule(const Configuration& config) :
    kernels{psd::kernelsOf(featuresOf(config.cpu))},
    tiling{tilingOf(kernels)} {
}

ComputeUnit* PSDComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<PSDComputeUnit>{memRes}.newObject(memRes);
}

void PSDComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<PSDComputeUnit>{memRes}.deleteObject(static_cast<PSDComputeUnit*>(unit));
}

ComputeState* PSDComputeModule::createState(const ComputeUnit* unit,
                                            Lane numLanes,
                                            std::uint32_t /*unused*/,
                                            MemoryResource* memRes) const {
    const auto& compiled = *static_cast<const PSDComputeUnit*>(unit);
    return createLaneListsState<PSDComputeState>(numLanes, compiled.tiling, memRes, compiled, numLanes, memRes);
}

void PSDComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<PSDComputeState>{memRes}.deleteObject(static_cast<PSDComputeState*>(state));
}

ModuleMetadata PSDComputeModule::metadata() const {
    static constexpr UnitType kUnitTypes[] = {dna3::units::psdControlIdTable};
    return ModuleMetadata{ConstArrayView<UnitType>{kUnitTypes, 1ul},
                          units::compiledPSD,
                          1u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

Result PSDComputeModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitKey key) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    using Unit = format::CompiledPSDUnit;
    const auto& source = *static_cast<const PSDComputeUnit*>(unit);
    // A chunk's LODs start past the last of the one before, the first chunk's where the span its unit's chunk states does:
    // its end alone is dumped.
    Vector<std::uint32_t> lodEnds{source.memRes};
    for (std::uint32_t chunk = 0u; chunk < ports.chunks(); ++chunk) {
        const dna3::LODRange lods = ports.configuration(chunk).lods;
        if (!lodEnds.empty() && (lods.first != lodEnds.back())) {
            return Result{Status::ModuleRefused, dna3::units::psdControlIdTable};
        }
        lodEnds.push_back(lods.last + 1u);
    }
    const impl::CompiledArrays::Held trailing[] = {
        impl::heldArrayOf(ConstArrayView<std::uint32_t>{lodEnds.data(), lodEnds.size()})};
    const bool assigned = (lodEnds.size() == source.chunks.size()) &&
                          (impl::dumpCompiledTables<Unit>(dna3::ext::image(fragment),
                                                          key.id,
                                                          source,
                                                          ports,
                                                          ConstArrayView<impl::CompiledArrays::Held>{trailing, 1u},
                                                          FloatingPointType::Float,
                                                          source.memRes) != nullptr);
    return assigned ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::psdControlIdTable};
}

Result PSDComputeModule::compile(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<PSDComputeUnit*>(unit);
    const Result compiled = compileTables(context, target);
    const Result formed = makeView(target);
    return compiled ? formed : compiled;
}

Result PSDComputeModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<PSDComputeUnit*>(unit);
    const n2io::UnitId unitId = context->metadata().unitId;
    const Result refused{Status::ModuleRefused, dna3::units::psdControlIdTable};
    using Unit = format::CompiledPSDUnit;
    const ConstArrayView<char> bytes = impl::compiledUnitBytes<Unit>(context->fragment(), unitId);
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(bytes, &arrays)) {
        return refused;
    }
    using Fields = n2io::Reflect<Unit>;
    const PSDCompiledTables::Lengths lengths{arrays.lengthOf<Unit, Fields::Nets>(),
                                             arrays.lengthOf<Unit, Fields::Chunks>(),
                                             arrays.lengthOf<Unit, Fields::InputSlots>(),
                                             arrays.lengthOf<Unit, Fields::InputIndices>()};
    const ConstArrayView<std::uint32_t> heldLODEnds = arrays.view<std::uint32_t>(impl::arrayIndexOf<Unit, Fields::LODEnds>());
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), target, {}, FloatingPointType::Float, target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    target->unit = unitId;
    target->numLODs = context->metadata().numLODs;
    const Vector<std::uint32_t> lodEnds{heldLODEnds.begin(), heldLODEnds.end(), target->memRes};
    const dna3::LODRange span = context->metadata().lods;
    if (!compiledTablesBounded(*target, ConstArrayView<std::uint32_t>{lodEnds.data(), lodEnds.size()}, span)) {
        return refused;
    }
    Ports* ports = context->ports();
    std::uint32_t lodFirst = span.first;
    for (std::uint32_t chunk = 0u; chunk < target->chunks.size(); ++chunk) {
        const PSDChunk& record = target->chunks[chunk];
        const Result declared =
            impl::declareChunk(ports,
                               chunk,
                               dna3::LODRange{lodFirst, lodEnds[chunk] - 1u},
                               AddressSpace::Control,
                               ConstArrayView<Slot>{target->inputSlots.data(), record.numInputs},
                               ConstArrayView<Slot>{target->outputSlots.data() + record.netsOffset, record.numNets});
        if (!declared) {
            return declared;
        }
        lodFirst = lodEnds[chunk];
    }
    return makeView(target);
}

Result PSDComputeModule::makeView(PSDComputeUnit* unit) const {
    unit->tiling = tiling;
    return unit->view();
}

void PSDComputeModule::evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& compiled = *static_cast<const PSDComputeUnit*>(unit);
    if (chunk.begin >= compiled.chunks.size()) {
        return;
    }
    const PSDChunk& record = compiled.chunks[chunk.begin];
    float* clamped = pool->buffer();
    float* controls = instance->values(AddressSpace::Control).data();
    const Lane stride = instance->laneStride();
    const LaneLists& lists = partitionLanes(instance, chunk.lod, pool->lod(0u), &tiling, laneListsOf(state));
    if (lists.tiled()) {
        float* vectors = clamped + paddedToCacheLines<float>(compiled.inputSlots.size());
        kernels.lanes(compiled, record, controls, stride, lists.tiledLanes(), vectors);
    }
    for (std::size_t i = 0ul; i < lists.listed; ++i) {
        psd::evaluateOneLane(compiled, record, controls, lists.laneList[i], stride, clamped);
    }
}

}  // namespace rl5
