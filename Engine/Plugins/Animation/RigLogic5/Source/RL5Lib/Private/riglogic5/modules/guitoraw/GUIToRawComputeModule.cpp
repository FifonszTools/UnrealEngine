// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/guitoraw/GUIToRawComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledGUIToRawSingletonUnit.h"
#include "riglogic5/compiledunits/CompiledGUIToRawUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/compiledunits/CompiledUnitWriter.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeState.h"
#include "riglogic5/modules/guitoraw/GUIToRawComputeUnit.h"
#include "riglogic5/modules/guitoraw/GUIToRawSource.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/utils/conditionaltable/ConditionalTable.h"

#include <dna3/DNA.h>
#include <dna3/Views.h>
#include <n2io/Unit.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace rl5 {

namespace {

// The last of the span of consecutive LODs from `lod` through `lodsLast` storing the outputs `lod` stores.
std::uint32_t runLast(const GUIToRawSource& source, std::uint32_t lod, std::uint32_t lodsLast) {
    const std::uint32_t first = source.storesAtOffsets[lod];
    const std::uint32_t end = source.storesAtOffsets[lod + 1u];
    std::uint32_t last = lod;
    while ((last < lodsLast) && ((source.storesAtOffsets[last + 2u] - source.storesAtOffsets[last + 1u]) == (end - first)) &&
           std::equal(source.storesAt.data() + first,
                      source.storesAt.data() + end,
                      source.storesAt.data() + source.storesAtOffsets[last + 1u])) {
        ++last;
    }
    return last;
}

// A chunk per span of consecutive LODs of the span the unit's chunk states storing the same outputs, its ports declared,
// then the unit's block laid and filled from the declarations and the source's rows.
Result declareChunks(CompileContext* context, const GUIToRawSource& source, GUIToRawComputeUnit* target) {
    Ports* ports = context->ports();
    GUIToRawComputeUnit& unit = *target;
    const std::size_t numOutputs = source.outputs.size();
    const dna3::LODRange span = context->metadata().lods;
    Vector<PersistentId> writes{unit.memRes};
    std::uint32_t numChunks = 0u;
    for (std::uint32_t lod = span.first; lod <= span.last;) {
        const std::uint32_t first = source.storesAtOffsets[lod];
        const std::uint32_t end = source.storesAtOffsets[lod + 1u];
        const std::uint32_t last = runLast(source, lod, span.last);
        const dna3::LODRange lods{lod, last};
        lod = last + 1u;
        if (first == end) {
            continue;
        }
        writes.clear();
        for (std::uint32_t i = first; i < end; ++i) {
            writes.push_back(source.outputs[source.storesAt[i]]);
        }
        const Result declared = impl::declareChunk(ports,
                                                   numChunks++,
                                                   lods,
                                                   AddressSpace::Control,
                                                   ConstArrayView<PersistentId>{source.inputs},
                                                   ConstArrayView<PersistentId>{writes});
        if (!declared) {
            return declared;
        }
    }
    const auto readSlots = (numChunks != 0u) ? ports->readSlots(0u, AddressSpace::Control) : SlotList{};
    const ConstArrayView<std::uint16_t> inputIndices{source.inputIndices};
    const ConstArrayView<std::uint16_t> outputIndices{source.outputIndices};
    const ConstArrayView<float> fromValues{source.fromValues};
    const ConstArrayView<float> toValues{source.toValues};
    const ConstArrayView<float> slopeValues{source.slopeValues};
    const ConstArrayView<float> cutValues{source.cutValues};
    const std::uint16_t numRows =
        ConditionalTable::rowsOf(inputIndices, outputIndices, fromValues, toValues, slopeValues, cutValues);
    const Result allocated = unit.allocate(
        unit.memRes,
        GUIToRawCompiledTables::Lengths{static_cast<std::uint32_t>(readSlots.length()),
                                        numChunks,
                                        ConditionalTable::Lengths{numRows, static_cast<std::uint32_t>(numOutputs)}});
    if (!allocated) {
        return allocated;
    }
    std::copy(readSlots.begin(), readSlots.end(), unit.inputSlots.begin());
    std::fill(unit.outputSlots.begin(), unit.outputSlots.end(), kInvalidSlot);
    unit.table.assign(inputIndices, outputIndices, fromValues, toValues, slopeValues, cutValues);
    std::uint32_t chunk = 0u;
    for (std::uint32_t lod = span.first; lod <= span.last;) {
        const std::uint32_t first = source.storesAtOffsets[lod];
        const std::uint32_t end = source.storesAtOffsets[lod + 1u];
        lod = runLast(source, lod, span.last) + 1u;
        if (first == end) {
            continue;
        }
        const auto writeSlots = ports->writeSlots(chunk, AddressSpace::Control);
        Slot* outputSlots = unit.outputSlots.data() + static_cast<std::size_t>(chunk) * numOutputs;
        for (std::uint32_t i = first; i < end; ++i) {
            outputSlots[source.storesAt[i]] = writeSlots[i - first];
        }
        ++chunk;
    }
    return Status::Ok;
}

}  // namespace

GUIToRawComputeModule::GUIToRawComputeModule(const Configuration& config, MemoryResource* /*unused*/) :
    guiMapping{config.guiMapping},
    kernels{conditionalTableKernelsOf(featuresOf(config.cpu))} {
}

ComputeUnit* GUIToRawComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<GUIToRawComputeUnit>{memRes}.newObject(memRes);
}

void GUIToRawComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<GUIToRawComputeUnit>{memRes}.deleteObject(static_cast<GUIToRawComputeUnit*>(unit));
}

ComputeState* GUIToRawComputeModule::createState(const ComputeUnit* unit,
                                                 Lane numLanes,
                                                 std::uint32_t /*unused*/,
                                                 MemoryResource* memRes) const {
    const auto& compiled = *static_cast<const GUIToRawComputeUnit*>(unit);
    return createLaneListsState<GUIToRawComputeState>(numLanes, compiled.tiling, memRes, compiled, numLanes, memRes);
}

void GUIToRawComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<GUIToRawComputeState>{memRes}.deleteObject(static_cast<GUIToRawComputeState*>(state));
}

// The set's table, then the types an id reads its entries for.
constexpr UnitType kGUIToRawUnitTypes[] = {dna3::units::guiIdTable, dna3::units::rawControlIdTable, dna3::units::guiToRawMapping};
constexpr std::size_t kFirstEntriesReader = 1ul;
constexpr UnitType kGUIToRawSingletonUnitTypes[] = {dna3::units::guiIdTable};

ModuleMetadata GUIToRawComputeModule::metadata() const {
    return ModuleMetadata{ConstArrayView<UnitType>{kGUIToRawUnitTypes, 3ul},
                          units::compiledGUIToRaw,
                          2u,
                          0u,
                          ConstArrayView<UnitType>{kGUIToRawSingletonUnitTypes, 1ul},
                          units::compiledGUIToRawSingleton};
}

Result GUIToRawComputeModule::compileTables(CompileContext* context, GUIToRawComputeUnit* unit) const {
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->metadata().unitId;
    const ModuleUnits& published = CompileContextAccess::published(*context);
    auto& target = *unit;
    target.unit = unitId;
    target.numLODs = context->metadata().numLODs;
    const dna3::LODRange lods = context->metadata().lods;
    if (lods.first > lods.last) {
        return Status::Ok;
    }
    // A chunk listing neither raw controls nor entries compiles nothing and still answers for the set, as the Singleton
    // unit holds it, waiting while that is not published. Elsewhere not compiled until loaded: the rawControlIdTable unit at
    // this chunk where it lists one and the GUI control table at this chunk. Every chunk keeps what it reads of its entries
    // where another chunk whose set its own holds every LOD of lists raw controls or entries.
    const Result held = holdsMappingSet(fragment, context->published(units::compiledGUIToRawSingleton, 0u));
    if (!held) {
        return held;
    }
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    const n2io::Unit controls = fragment.unit(dna3::units::rawControlIdTable, unitId);
    if (!controls && !fragment.unit(dna3::units::guiToRawMapping, unitId)) {
        return held;
    }
    // A fragment listing no mapping set shares in the configured one through its entries alone: with none listed at
    // this chunk or at one whose stated set holds every LOD of its own it waits for no unit.
    const dna3::LODSet own = resident.setOf(unitId);
    bool entriesListed = false;
    for (n2io::UnitId listed = 0u; !entriesListed && (listed < resident.numChunks()); ++listed) {
        entriesListed = ((listed == unitId) || holdsEvery(resident.setOf(listed), own)) &&
                        static_cast<bool>(fragment.unit(dna3::units::guiToRawMapping, listed));
    }
    if (!fragment.unit(dna3::units::guiIdTable, 0u) && !entriesListed) {
        return Status::Ok;
    }
    constexpr UnitType kEntriesAndInputs[] = {dna3::units::guiToRawMapping, dna3::units::guiControlIdTable};
    if ((controls && (controls.status() != n2io::UnitStatus::Ready)) ||
        !context->loaded(ConstArrayView<UnitType>{kEntriesAndInputs, std::extent<decltype(kEntriesAndInputs)>::value})) {
        return Status::NotResident;
    }
    const bool entriesReadFiner =
        resident.listedFiner(ConstArrayView<UnitType>{kGUIToRawUnitTypes + kFirstEntriesReader, 2ul}, unitId);
    GUIToRawSource source{target.memRes};
    const Result read = source.read(fragment, published, entriesReadFiner ? &target : nullptr, guiMapping, unitId);
    if (!read) {
        return read;
    }
    if (source.outputs.empty()) {
        return held;
    }
    const Result declared = declareChunks(context, source, &target);
    return declared ? held : declared;
}

Result GUIToRawComputeModule::compileSingleton(const Fragment& fragment, GUIToRawComputeUnit* unit) const {
    unit->unit = 0u;
    const n2io::Unit table = fragment.unit(dna3::units::guiIdTable, 0u);
    if (!table) {
        return Status::Ok;
    }
    if (table.status() != n2io::UnitStatus::Ready) {
        return Status::NotResident;
    }
    const bool holds = fragment.guis().ids().has(guiMapping);
    unit->mappingSet = holds ? GUIToRawComputeUnit::GUIEntries::Held : GUIToRawComputeUnit::GUIEntries::None;
    return Result{Status::Ok, holds ? 1ul : 0ul};
}

Result GUIToRawComputeModule::compile(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<GUIToRawComputeUnit*>(unit);
    const Result tables = (context->unitType() == units::compiledGUIToRawSingleton)
                              ? compileSingleton(context->fragment(), target)
                              : compileTables(context, target);
    const Result formed = makeView(target);
    return (tables && !formed) ? formed : tables;
}

namespace {

Result dumpSingleton(const GUIToRawComputeUnit& source, Fragment* fragment) {
    auto* dumped = impl::compiledUnitAt<format::CompiledGUIToRawSingletonUnit>(dna3::ext::image(fragment), 0u);
    if (dumped == nullptr) {
        return Result{Status::ModuleRefused, dna3::units::guiIdTable};
    }
    dumped->mappingSet = static_cast<std::uint32_t>(source.mappingSet);
    dumped->tailPadding = 0u;
    return Status::Ok;
}

}  // namespace

Result GUIToRawComputeModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitKey key) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const GUIToRawComputeUnit*>(unit);
    if (key.type == units::compiledGUIToRawSingleton) {
        return dumpSingleton(source, fragment);
    }
    const Result refused{Status::ModuleRefused, dna3::units::guiToRawMapping};
    Vector<std::uint32_t> firsts{source.memRes};
    Vector<std::uint32_t> lengths{source.memRes};
    for (std::uint32_t chunk = 0u; chunk < ports.chunks(); ++chunk) {
        const dna3::LODRange lods = ports.configuration(chunk).lods;
        firsts.push_back(lods.first);
        lengths.push_back(static_cast<std::uint32_t>(lods.length()));
    }
    const impl::CompiledArrays::Held trailing[] = {
        impl::heldArrayOf(ConstArrayView<std::uint32_t>{firsts.data(), firsts.size()}),
        impl::heldArrayOf(ConstArrayView<std::uint32_t>{lengths.data(), lengths.size()})};
    format::CompiledGUIToRawUnit* dumped =
        (firsts.size() == source.outputSlots.size() / std::max<std::size_t>(source.table.getNumOutputs(), 1u))
            ? impl::dumpCompiledTables<format::CompiledGUIToRawUnit>(dna3::ext::image(fragment),
                                                                     key.id,
                                                                     source,
                                                                     ports,
                                                                     ConstArrayView<impl::CompiledArrays::Held>{trailing, 2u},
                                                                     FloatingPointType::Float,
                                                                     source.memRes)
            : nullptr;
    if (dumped == nullptr) {
        return refused;
    }
    dumped->entries = static_cast<std::uint32_t>(source.entries);
    dumped->tailPadding = 0u;
    return Status::Ok;
}

namespace {

// Whether `value` is one of GUIToRawComputeUnit::GUIEntries.
bool entriesOf(std::uint32_t value, GUIToRawComputeUnit::GUIEntries* entries) {
    if (value > static_cast<std::uint32_t>(GUIToRawComputeUnit::GUIEntries::Held)) {
        return false;
    }
    *entries = static_cast<GUIToRawComputeUnit::GUIEntries>(value);
    return true;
}

// The chunks of `target` over the LODs `firsts` and `lengths` state, one entry a chunk: each past the one before and
// none outside `lods`, the span the unit's chunk states, each reading every input slot and writing its outputSlots row
// whole, the table's output o at the row's o-th write, where the local Jacobian adds o's entries. A compile stores every
// output at every chunk: an output of no slot, which the ports refuse, is damage. False where a chunk covers no LOD or
// writes nothing, or a declaration is refused.
Result declareRestoredChunks(Ports* ports,
                             const GUIToRawComputeUnit& target,
                             dna3::LODRange lods,
                             ConstArrayView<std::uint32_t> firsts,
                             ConstArrayView<std::uint32_t> lengths) {
    const Result refused{Status::ModuleRefused, dna3::units::guiToRawMapping};
    const std::size_t numOutputs = target.table.getNumOutputs();
    const ConstArrayView<Slot> inputs{target.inputSlots.data(), target.inputSlots.size()};
    std::uint64_t next = lods.first;
    for (std::uint32_t chunk = 0u; chunk < firsts.size(); ++chunk) {
        const std::uint64_t last = std::uint64_t{firsts[chunk]} + lengths[chunk] - 1u;
        if ((numOutputs == 0u) || (lengths[chunk] == 0u) || (firsts[chunk] < next) || (last > lods.last)) {
            return refused;
        }
        next = last + 1u;
        const Result declared =
            impl::declareChunk(ports,
                               chunk,
                               dna3::LODRange{firsts[chunk], static_cast<std::uint32_t>(last)},
                               AddressSpace::Control,
                               inputs,
                               ConstArrayView<Slot>{target.outputSlots.data() + std::size_t{chunk} * numOutputs, numOutputs});
        if (!declared) {
            return declared;
        }
    }
    return Status::Ok;
}

}  // namespace

Result GUIToRawComputeModule::restoreSingleton(const Fragment& fragment, GUIToRawComputeUnit* unit) const {
    using Unit = format::CompiledGUIToRawSingletonUnit;
    const ConstArrayView<char> bytes = impl::compiledUnitBytes<Unit>(fragment, 0u);
    impl::CompiledArrays arrays;
    GUIToRawComputeUnit::GUIEntries mappingSet{};
    if (!impl::readCompiledArrays<Unit>(bytes, &arrays)) {
        return Result{Status::ModuleRefused, dna3::units::guiIdTable};
    }
    const Unit& head = *reinterpret_cast<const Unit*>(bytes.data());
    if ((head.tailPadding != 0u) || !entriesOf(head.mappingSet, &mappingSet) ||
        (mappingSet == GUIToRawComputeUnit::GUIEntries::Uncaptured)) {
        return Result{Status::ModuleRefused, dna3::units::guiIdTable};
    }
    unit->unit = 0u;
    unit->mappingSet = mappingSet;
    const Result formed = makeView(unit);
    return formed ? Result{Status::Ok, (mappingSet == GUIToRawComputeUnit::GUIEntries::Held) ? 1ul : 0ul} : formed;
}

Result GUIToRawComputeModule::restore(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<GUIToRawComputeUnit*>(unit);
    const n2io::UnitId unitId = context->metadata().unitId;
    if (context->unitType() == units::compiledGUIToRawSingleton) {
        return restoreSingleton(context->fragment(), target);
    }
    const Result held = holdsMappingSet(context->fragment(), context->published(units::compiledGUIToRawSingleton, 0u));
    if (!held) {
        return held;
    }
    const Result refused{Status::ModuleRefused, dna3::units::guiToRawMapping};
    using Unit = format::CompiledGUIToRawUnit;
    const ConstArrayView<char> bytes = impl::compiledUnitBytes<Unit>(context->fragment(), unitId);
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(bytes, &arrays)) {
        return refused;
    }
    const Unit& head = *reinterpret_cast<const Unit*>(bytes.data());
    const std::uint32_t heldEntries = head.entries;
    const std::uint32_t tailPadding = head.tailPadding;
    const ConstArrayView<std::uint32_t> heldFirsts = arrays.view<std::uint32_t>(9u);
    const ConstArrayView<std::uint32_t> heldLengths = arrays.view<std::uint32_t>(10u);
    const Vector<std::uint32_t> firsts{heldFirsts.begin(), heldFirsts.end(), target->memRes};
    const Vector<std::uint32_t> lengths{heldLengths.begin(), heldLengths.end(), target->memRes};
    const std::size_t numChunks = firsts.size();
    const std::size_t numOutputSlots = arrays.arrays[8].length;
    // A unit of no chunk holds no output slot to tell its outputs by; its rows, of no output, the table's bounds refuse.
    const bool shaped =
        (lengths.size() == numChunks) && ((numChunks == 0u) ? (numOutputSlots == 0u) : ((numOutputSlots % numChunks) == 0u));
    GUIToRawComputeUnit::GUIEntries entries{};
    if (!shaped || (tailPadding != 0u) || !entriesOf(heldEntries, &entries)) {
        return refused;
    }
    const GUIToRawCompiledTables::Lengths tableLengths{
        static_cast<std::uint32_t>(arrays.arrays[7].length),
        static_cast<std::uint32_t>(numChunks),
        ConditionalTable::Lengths{static_cast<std::uint32_t>(arrays.arrays[0].length),
                                  static_cast<std::uint32_t>((numChunks == 0u) ? 0u : numOutputSlots / numChunks)}};
    const Result restored =
        impl::restoreCompiledTables(arrays, tableLengths, context->ports(), target, {}, FloatingPointType::Float, target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    if (!target->table.bounded(target->inputSlots.size())) {
        return refused;
    }
    target->unit = unitId;
    target->numLODs = context->metadata().numLODs;
    target->entries = entries;
    const Result declared = declareRestoredChunks(context->ports(),
                                                  *target,
                                                  context->metadata().lods,
                                                  ConstArrayView<std::uint32_t>{firsts.data(), firsts.size()},
                                                  ConstArrayView<std::uint32_t>{lengths.data(), lengths.size()});
    if (!declared) {
        return declared;
    }
    const Result formed = makeView(target);
    return formed ? held : formed;
}

Result GUIToRawComputeModule::makeView(GUIToRawComputeUnit* unit) const {
    unit->tiling = kernels.tiling;
    return unit->view();
}

void GUIToRawComputeModule::evaluate(const ComputeUnit* unit,
                                     ComputePoolState* pool,
                                     ComputeState* state,
                                     const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& compiled = *static_cast<const GUIToRawComputeUnit*>(unit);
    if ((std::size_t{chunk.begin} + 1ul) * compiled.table.getNumOutputs() > compiled.outputSlots.size()) {
        return;
    }
    float* outputs = pool->buffer();
    float* controls = instance->values(AddressSpace::Control).data();
    const Lane stride = instance->laneStride();
    const Slot* inputSlots = compiled.inputSlots.data();
    const Slot* outputSlots =
        compiled.outputSlots.data() + static_cast<std::size_t>(chunk.begin) * compiled.table.getNumOutputs();
    const LaneLists& lists = partitionLanes(instance, chunk.lod, pool->lod(0u), &compiled.tiling, laneListsOf(state));
    if (lists.tiled()) {
        kernels.lanes(compiled.table,
                      controls,
                      inputSlots,
                      controls,
                      outputSlots,
                      stride,
                      lists.tiledLanes(),
                      outputs + paddedToCacheLines<float>(compiled.table.getNumOutputs()));
    }
    for (std::size_t i = 0ul; i < lists.listed; ++i) {
        calculateForwardLane(compiled.table, controls, inputSlots, controls, outputSlots, stride, lists.laneList[i], outputs);
    }
}

}  // namespace rl5
