// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/joints/twistswing/TwistSwingComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/compiledunits/CompiledTwistSwingUnit.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingComputeState.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingKernels.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingLocalJacobian.h"
#include "riglogic5/modules/joints/twistswing/TwistSwingSource.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>
#include <tdm/BasisMap.h>
#include <tdm/Types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rl5 {

N2IO_IGNORE_USELESS_CAST_PUSH

namespace twistswing {

template<typename TWeight>
Result listEntries(const TwistSwingSource<TWeight>& source,
                   const Result& verdict,
                   std::uint32_t span,
                   Vector<std::uint32_t>* sourceOf,
                   typename TwistSwingCompiledTables<TWeight>::Lengths* lengths) {
    typename TwistSwingCompiledTables<TWeight>::Lengths listed = *lengths;
    std::uint64_t entries = listed.entries;
    std::uint64_t slots = listed.slots;
    std::uint64_t weights = listed.weights;
    const auto lists = [&source](std::size_t s) {
        return (source.entries[s].driver != PersistentId{}) && (source.entries[s].outputs.length() != 0u);
    };
    std::uint32_t at = 0u;
    for (std::size_t s = 0ul; s < source.entries.size(); ++s) {
        const TwistSwingEntrySource& authored = source.entries[s];
        if (!lists(s)) {
            continue;
        }
        if (!TwistSwingTable<TWeight>::admits(authored.axis)) {
            return Status::ModuleRefused;
        }
        if (!verdict) {
            return verdict;
        }
        // No sum wraps 64 bits: each holds 32 bits before its term, the outputs term holds 32 bits and the slots
        // term, a 32-bit span times at most 2^32, holds 64 bits less 2^32.
        std::uint32_t numOutputs = 0u;
        if (!asLength(authored.outputs.length(), &numOutputs) || !asLength(s, &at)) {
            return Status::ModuleRefused;
        }
        ++entries;
        slots += std::uint64_t{span} * (std::uint64_t{numOutputs} + 1u);
        weights += numOutputs;
        if (!asLength(entries, &listed.entries) || !asLength(slots, &listed.slots) || !asLength(weights, &listed.weights)) {
            return Status::ModuleRefused;
        }
    }
    for (std::size_t s = 0ul; s < source.entries.size(); ++s) {
        if (lists(s) && asLength(s, &at)) {
            sourceOf->push_back(at);
        }
    }
    *lengths = listed;
    return Status::Ok;
}

template Result listEntries<dna3::TwistWeight>(const TwistSwingSource<dna3::TwistWeight>& source,
                                               const Result& verdict,
                                               std::uint32_t span,
                                               Vector<std::uint32_t>* sourceOf,
                                               TwistSwingCompiledTables<dna3::TwistWeight>::Lengths* lengths);
template Result listEntries<float>(const TwistSwingSource<float>& source,
                                   const Result& verdict,
                                   std::uint32_t span,
                                   Vector<std::uint32_t>* sourceOf,
                                   TwistSwingCompiledTables<float>::Lengths* lengths);

}  // namespace twistswing

namespace {

// The entries `sourceOf` lists into the unit's block, each with its slot and weight spans, every slot invalid.
template<class TUnit, typename TWeight>
void fillEntries(const TwistSwingSource<TWeight>& source, ConstArrayView<std::uint32_t> sourceOf, TUnit* unit) {
    const std::uint32_t span = unit->rotationSpan;
    std::uint32_t slots = 0u;
    std::uint32_t weights = 0u;
    for (std::size_t e = 0ul; e < sourceOf.size(); ++e) {
        const TwistSwingEntrySource& authored = source.entries[sourceOf[e]];
        TwistSwingEntry& entry = unit->entries[e];
        entry.axis = authored.axis;
        entry.form = authored.form;
        entry.numOutputs = static_cast<std::uint32_t>(authored.outputs.length());
        entry.driverSlots = slots;
        entry.outputSlots = slots + span;
        entry.outputsFirst = weights;
        for (std::uint32_t i = 0u; i < entry.numOutputs; ++i) {
            unit->weights[weights + i] = source.weights[sourceOf[e]][i];
        }
        slots = entry.outputSlots + span * entry.numOutputs;
        weights += entry.numOutputs;
    }
    std::fill(unit->slots.begin(), unit->slots.end(), kInvalidSlot);
}

// Declares, once for `lods`, the LODs the unit's chunk states, the Prepare chunk and behind it a chunk per entry sized by
// its outputs: `ported(k, e)` declares chunk k's reads (entry e's driver) and writes (its outputs), each a rotation span
// per joint, the writes after the types `writesAfter` names.
template<class TUnit, class TPorted>
Result declareChunks(Ports* ports, dna3::LODRange lods, const TUnit& unit, TPorted&& ported) {
    ChunkConfig chunkConfig{lods};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = ports->configure(0u, chunkConfig);
    chunkConfig.type = ChunkType::Compute;
    for (std::uint32_t e = 0u; declared && (e + 1u < unit.numChunks()); ++e) {
        const std::uint32_t k = 1u + e;
        chunkConfig.size = unit.entries[e].numOutputs;
        declared = ported(k, e);
        if (declared) {
            declared = ports->configure(k, chunkConfig);
        }
    }
    return declared;
}

// The chunks of a compile, by the source's joints, landing their slots in the unit's list.
template<class TUnit, typename TWeight>
Result declareObjectChunks(CompileContext* context,
                           const TwistSwingSource<TWeight>& source,
                           ConstArrayView<std::uint32_t> sourceOf,
                           const TransformLayout& layout,
                           TUnit* unit,
                           MemoryResource* memRes) {
    Ports* ports = context->ports();
    const auto attributes = layout.rotationAttributes();
    const std::size_t span = attributes.size();
    Vector<PersistentId> joints{memRes};
    Vector<JointAttribute> perJoint{memRes};
    const auto declare = [&](PersistentId joint) {
        for (std::size_t a = 0ul; a < span; ++a) {
            joints.push_back(joint);
            perJoint.push_back(attributes[a]);
        }
    };
    return declareChunks(ports, context->metadata().lods, *unit, [&](std::uint32_t k, std::uint32_t e) {
        const TwistSwingEntrySource& authored = source.entries[sourceOf[e]];
        joints.clear();
        perJoint.clear();
        declare(authored.driver);
        Result ported = ports->read(k,
                                    AddressSpace::Transform,
                                    ConstArrayView<PersistentId>{joints},
                                    ConstArrayView<JointAttribute>{perJoint});
        if (!ported) {
            return ported;
        }
        joints.clear();
        perJoint.clear();
        for (n2io::LengthType i = 0u; i < authored.outputs.length(); ++i) {
            declare(authored.outputs[i]);
        }
        ported = ports->write(k,
                              AddressSpace::Transform,
                              ConstArrayView<PersistentId>{joints},
                              ConstArrayView<JointAttribute>{perJoint},
                              TwistSwingTable<TWeight>::writesAfter());
        if (!ported) {
            return ported;
        }
        const auto reads = ports->readSlots(k, AddressSpace::Transform);
        const auto writes = ports->writeSlots(k, AddressSpace::Transform);
        const TwistSwingEntry& entry = unit->entries[e];
        std::copy(reads.begin(),
                  reads.begin() + static_cast<std::ptrdiff_t>(span),
                  unit->slots.begin() + static_cast<std::ptrdiff_t>(entry.driverSlots));
        std::copy(writes.begin(),
                  writes.begin() + static_cast<std::ptrdiff_t>(span * entry.numOutputs),
                  unit->slots.begin() + static_cast<std::ptrdiff_t>(entry.outputSlots));
        return ported;
    });
}

// The chunks of a restore, by the slots of the unit's list a bounds walk passed: each entry's driver span, then its
// outputs' spans.
template<typename TWeight, class TUnit>
Result declareSlotChunks(CompileContext* context, const TUnit& unit) {
    Ports* ports = context->ports();
    const std::size_t span = unit.rotationSpan;
    return declareChunks(ports, context->metadata().lods, unit, [&](std::uint32_t k, std::uint32_t e) {
        const TwistSwingEntry& entry = unit.entries[e];
        const Slot* slots = unit.slots.data();
        const Result ported = ports->read(k, AddressSpace::Transform, ConstArrayView<Slot>{slots + entry.driverSlots, span});
        return ported ? ports->write(k,
                                     AddressSpace::Transform,
                                     ConstArrayView<Slot>{slots + entry.outputSlots, span * entry.numOutputs},
                                     TwistSwingTable<TWeight>::writesAfter())
                      : ported;
    });
}

N2IO_IGNORE_USELESS_CAST_POP

void evaluateChunk(const TwistSwingKernels& kernels,
                   const TwistComputeUnit& unit,
                   const TwistSwingChunk& chunk,
                   float* transforms,
                   Lane stride,
                   const Lane* lanes,
                   std::size_t numLanes) {
    kernels.twist(unit, chunk, transforms, stride, lanes, numLanes);
}

void evaluateChunk(const TwistSwingKernels& kernels,
                   const SwingComputeUnit& unit,
                   const TwistSwingChunk& chunk,
                   float* transforms,
                   Lane stride,
                   const Lane* lanes,
                   std::size_t numLanes) {
    kernels.swing(unit, chunk, transforms, stride, lanes, numLanes);
}

}  // namespace

template<class TUnit>
TwistSwingComputeModule<TUnit>::TwistSwingComputeModule(const Configuration& config_) :
    config{config_},
    transformLayout{config_},
    features{featuresOf(config_.cpu)} {
}

template<class TUnit>
ComputeUnit* TwistSwingComputeModule<TUnit>::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<TUnit>{memRes}.newObject(memRes);
}

template<class TUnit>
void TwistSwingComputeModule<TUnit>::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<TUnit>{memRes}.deleteObject(static_cast<TUnit*>(unit));
}

template<class TUnit>
ComputeState* TwistSwingComputeModule<TUnit>::createState(const ComputeUnit* unit,
                                                          Lane numLanes,
                                                          std::uint32_t /*unused*/,
                                                          MemoryResource* memRes) const {
    return createLaneListsState<TwistSwingComputeState>(numLanes,
                                                        kListEveryLane,
                                                        memRes,
                                                        *static_cast<const TUnit*>(unit),
                                                        numLanes,
                                                        memRes);
}

template<class TUnit>
void TwistSwingComputeModule<TUnit>::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<TwistSwingComputeState>{memRes}.deleteObject(static_cast<TwistSwingComputeState*>(state));
}

template<class TUnit>
ModuleMetadata TwistSwingComputeModule<TUnit>::metadata() const {
    static constexpr UnitType kUnitTypes[] = {TwistSwingTable<typename TUnit::Weight>::unitType};
    return ModuleMetadata{ConstArrayView<UnitType>{kUnitTypes, 1ul},
                          TwistSwingTable<typename TUnit::Weight>::compiledUnitType,
                          2u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

template<class TUnit>
Result TwistSwingComputeModule<TUnit>::compile(CompileContext* context, ComputeUnit* unit) const {
    auto* target = static_cast<TUnit*>(unit);
    const Result compiled = compileTables(context, target);
    const Result formed = makeView(target);
    return compiled ? formed : compiled;
}

template<class TUnit>
Result TwistSwingComputeModule<TUnit>::compileTables(CompileContext* context, TUnit* target) const {
    const Fragment& fragment = context->fragment();
    const n2io::UnitId unitId = context->metadata().unitId;
    using TWeight = typename TUnit::Weight;
    MemoryResource* memRes = target->memRes;
    target->unit = unitId;
    // The number of the rig's LODs from LOD 0 through the last the unit is evaluated at: at most the rig's number of LODs, which
    // DNA3 holds to kMaxNumLODs.
    static_assert(dna3::kMaxNumLODs < std::numeric_limits<std::uint16_t>::max(), "the number of LODs is kept in 16 bits");
    target->numLODs = static_cast<std::uint16_t>(context->metadata().numLODs);
    target->rotationType = transformLayout.rotationType;
    target->rotationSpan = transformLayout.rotationSpan;
    TwistSwingSource<TWeight> source{memRes};
    const Result read = source.read(fragment, CompileContextAccess::units(*context), unitId);
    if (!read) {
        return read;
    }
    const Result convention = conventionOf(fragment, config.rotationType, &target->convention);
    // Made while no block is held, so Ok and viewing nothing: it forms the kernel table the refusal below reads.
    static_cast<void>(makeView(target));
    const Result notSupported{Status::RotationSequenceNotSupported, static_cast<std::size_t>(target->convention.sequence)};
    const Result verdict = !convention ? convention : ((target->kernels.twist == nullptr) ? notSupported : Result{});
    Vector<std::uint32_t> sourceOf{memRes};
    typename TwistSwingCompiledTables<TWeight>::Lengths lengths{};
    const Result listed = twistswing::listEntries(source, verdict, target->rotationSpan, &sourceOf, &lengths);
    if (!listed) {
        return listed;
    }
    if (lengths.entries == 0u) {
        return Status::Ok;
    }
    const ConstArrayView<std::uint32_t> entries{sourceOf};
    const Result allocated = target->allocate(memRes, lengths);
    if (!allocated) {
        return allocated;
    }
    fillEntries(source, entries, target);
    return declareObjectChunks(context, source, entries, transformLayout, target, memRes);
}

template<class TUnit>
Result TwistSwingComputeModule<TUnit>::dump(const ComputeUnit* unit,
                                            const Ports& ports,
                                            Fragment* fragment,
                                            n2io::UnitKey key) const {
    using TWeight = typename TUnit::Weight;
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const TUnit*>(unit);
    const dna3::LODRange span = spanOf(setAt(lodSetsOf(*fragment), key.id));
    bool declaredAgain = (ports.chunks() == source.numChunks());
    for (std::uint32_t k = 0u; declaredAgain && (k < ports.chunks()); ++k) {
        const dna3::LODRange lods = ports.configuration(k).lods;
        declaredAgain = (lods.first == span.first) && (lods.last == span.last);
    }
    const bool dumped =
        declaredAgain && (impl::dumpCompiledTables<format::CompiledTwistSwingUnit<TWeight>>(dna3::ext::image(fragment),
                                                                                            key.id,
                                                                                            source,
                                                                                            ports,
                                                                                            {},
                                                                                            FloatingPointType::Float,
                                                                                            source.memRes) != nullptr);
    return dumped ? Result{Status::Ok} : Result{Status::ModuleRefused, TwistSwingTable<TWeight>::unitType};
}

template<class TUnit>
Result TwistSwingComputeModule<TUnit>::restore(CompileContext* context, ComputeUnit* unit) const {
    using TWeight = typename TUnit::Weight;
    using Unit = format::CompiledTwistSwingUnit<TWeight>;
    auto* target = static_cast<TUnit*>(unit);
    const n2io::UnitId unitId = context->metadata().unitId;
    const Result refused{Status::ModuleRefused, TwistSwingTable<TWeight>::unitType};
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(impl::compiledUnitBytes<Unit>(context->fragment(), unitId), &arrays)) {
        return refused;
    }
    using Fields = n2io::Reflect<Unit>;
    const typename TwistSwingCompiledTables<TWeight>::Lengths lengths{arrays.lengthOf<Unit, typename Fields::Entries>(),
                                                                      arrays.lengthOf<Unit, typename Fields::Weights>(),
                                                                      arrays.lengthOf<Unit, typename Fields::Slots>()};
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), target, {}, FloatingPointType::Float, target->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    if (!target->bounded(transformLayout.rotationSpan)) {
        return refused;
    }
    target->unit = unitId;
    target->numLODs = static_cast<std::uint16_t>(context->metadata().numLODs);
    target->rotationType = transformLayout.rotationType;
    target->rotationSpan = transformLayout.rotationSpan;
    const Result convention = conventionOf(context->fragment(), config.rotationType, &target->convention);
    const Result formed = makeView(target);
    if (!convention || !formed || (target->kernels.twist == nullptr)) {
        return refused;
    }
    return declareSlotChunks<TWeight>(context, *target);
}

template<class TUnit>
Result TwistSwingComputeModule<TUnit>::makeView(TUnit* unit) const {
    unit->angleScale = unit->convention.degrees ? static_cast<float>(tdm::pi() / 180.0) : 1.0f;
    unit->unitScale = unit->convention.degrees ? static_cast<float>(180.0 / tdm::pi()) : 1.0f;
    unit->kernels = twistSwingKernels(features, config.rotationType, unit->convention.sequence);
    return unit->view();
}

template<class TUnit>
void TwistSwingComputeModule<TUnit>::evaluate(const ComputeUnit* unit,
                                              ComputePoolState* pool,
                                              ComputeState* state,
                                              const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    const auto& target = *static_cast<const TUnit*>(unit);
    const std::uint32_t numChunks = target.numChunks();
    if ((chunk.begin >= numChunks) || (chunk.end <= chunk.begin)) {
        return;
    }
    const std::uint32_t begin = chunk.begin;
    const std::uint32_t end = std::min(chunk.end, numChunks);
    ChunkLaneLists* laneLists = laneListsOf(state);
    if (begin == 0u) {
        partitionLanes(instance, chunk.lod, pool->lod(0u), &kListEveryLane, laneLists);
    }
    const LaneLists& lists = listsAt(laneLists, chunk.lod, pool->lod(0u));
    evaluateChunk(target.kernels,
                  target,
                  target.entriesOf(begin, end),
                  instance->values(AddressSpace::Transform).data(),
                  instance->laneStride(),
                  lists.laneList,
                  lists.listed);
}

template<class TUnit>
LocalJacobian* TwistSwingComputeModule<TUnit>::createLocalJacobian(const ComputeUnit* /*unused*/, MemoryResource* memRes) const {
    PolyAllocator<TwistSwingLocalJacobian> alloc{memRes};
    return alloc.newObject(armOf(features,
                                 twistswing::jacobianKernelsPrecise(transformLayout.rotationType),
                                 twistswing::jacobianKernelsFast(transformLayout.rotationType)),
                           alloc.getMemoryResource());
}

template<class TUnit>
void TwistSwingComputeModule<TUnit>::destroyLocalJacobian(LocalJacobian* jacobian, MemoryResource* memRes) const {
    PolyAllocator<TwistSwingLocalJacobian>{memRes}.deleteObject(static_cast<TwistSwingLocalJacobian*>(jacobian));
}

template class TwistSwingComputeModule<TwistComputeUnit>;
template class TwistSwingComputeModule<SwingComputeUnit>;

}  // namespace rl5
