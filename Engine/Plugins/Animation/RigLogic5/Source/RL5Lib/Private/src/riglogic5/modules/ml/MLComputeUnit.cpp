// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/ml/MLComputeUnit.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/ml/MLKernels.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/modules/ml/MLValidator.h"
#include "riglogic5/sources/IdTables.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/PaddedBlockView.h"

#include <tdm/TDM.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>

namespace rl5 {

MLTableVectors::MLTableVectors(MemoryResource* memRes) :
    valuesLength{0ul},
    transformScatters{memRes},
    operations{memRes},
    chunks{memRes},
    dependencySpans{memRes},
    sumWeights{memRes},
    controlRows{memRes},
    additiveRows{memRes},
    rotationGroups{memRes},
    networks{memRes},
    layers{memRes},
    activationParams{memRes},
    maskSlots{memRes},
    gatherSlots{memRes} {
}

MLCompiledTables MLCompiledTables::layOut(const Lengths& lengths, BlockLayout* layout) {
    // A 64-bit word aligns to 8 bytes or, on i386 System V, to 4; a scatter's basis map holds size_t.
    static_assert(alignof(MLOperationLists) <= 8ul, "the kept operations follow the values");
    static_assert(alignof(PersistentId) <= alignof(MLOperationLists), "the kept lists follow the kept operations");
    static_assert((alignof(MLTransformScatter) <= alignof(PersistentId)) && (alignof(MLTransformScatter) >= 4ul),
                  "the scatters follow the kept lists");
    static_assert(alignof(Slot) == 2ul, "the slots end the block");
    MLCompiledTables tables{};
    tables.values = layout->place<MLValueLine>(lengths.values);
    tables.produced = MLOperationUnit::layOut(lengths.produced, layout);
    tables.transformScatters = layout->place<MLTransformScatter>(lengths.transformScatters);
    tables.operations = layout->place<MLOperation>(lengths.operations);
    tables.chunks = layout->place<MLChunk>(lengths.chunks);
    tables.dependencySpans = layout->place<std::uint32_t>(lengths.dependencySpans);
    tables.sumWeights = layout->place<float>(lengths.sumWeights);
    tables.controlRows = layout->place<MLControlRow>(lengths.controlRows);
    tables.additiveRows = layout->place<MLAdditiveRow>(lengths.additiveRows);
    tables.rotationGroups = layout->place<MLRotationGroup>(lengths.rotationGroups);
    tables.networks = layout->place<MLNetwork>(lengths.networks);
    tables.layers = layout->place<MLLayer>(lengths.layers);
    tables.activationParams = layout->place<float>(lengths.activationParams);
    tables.maskSlots = layout->place<Slot>(lengths.maskSlots);
    tables.gatherSlots = layout->place<Slot>(lengths.gatherSlots);
    return tables;
}

MLComputeUnit::MLComputeUnit(MemoryResource* memRes_) :
    memRes{memRes_},
    unit{},
    numLODs{},
    kernels{},
    laneWidths{},
    laneTiling{},
    rotationType{},
    keeps{},
    convention{tdm::rot_seq::xyz, tdm::rot_sign{tdm::rot_dir::positive, tdm::rot_dir::positive, tdm::rot_dir::positive}, true},
    bufferSize{},
    jointMajors{memRes_} {
}

MLComputeUnit::~MLComputeUnit() {
    release(memRes);
}

// The work buffer, then a mask weight per lane of the tiling's vectors or of the instance, the wider. At several
// lanes the vectors pass the stride by less than a tile and each region's padding is under a cache line.
ComputeUnitMetadata MLComputeUnit::metadata() const {
    const std::size_t line = paddedToCacheLines<float>(1ul);
    const std::size_t rows = lengthOf<float>(std::uint64_t{bufferSize} * laneWidths.sizedStride(1u));
    const std::size_t oneLane =
        paddedToCacheLines<float>(rows) + paddedToCacheLines<float>(std::max(laneTiling.vectorLanes(1u), Lane{1u}));
    return ComputeUnitMetadata{keeps ? ComputeUnitFlags::Kept : ComputeUnitFlags::None,
                               PoolBufferSize{oneLane,
                                              2ul * line + laneTiling.widths.tile,
                                              lengthOf<float>(std::uint64_t{bufferSize} + 1u),
                                              0ul,
                                              0ul,
                                              0ul},
                               0ul};
}

namespace {

static_assert(sizeof(bool) == 1ul, "a record's flag is one byte");

bool inside(std::uint64_t first, std::uint64_t length, std::size_t size) {
    return first + length <= size;
}

// A flag's byte as it lies: a block can hold a 2 there, which no read as bool may meet.
bool isFlag(const bool& flag) {
    std::uint8_t byte = 0u;
    std::memcpy(&byte, &flag, sizeof(bool));
    return byte <= 1u;
}

bool isSign(std::int8_t value) {
    return (value >= -1) && (value <= 1);
}

template<std::size_t N>
bool zeros(const std::uint8_t (&bytes)[N]) {
    return std::all_of(bytes, bytes + N, [](std::uint8_t byte) { return byte == 0u; });
}

// The slots `first` to `first + length` hold, each below kInvalidSlot, in 64 bits.
bool slotsNamed(std::uint64_t first, std::uint64_t length) {
    return first + length <= kInvalidSlot;
}

// Whether `id` is null or names an object of a type whose id table the rig holds in `space`, at an ordinal an id holds.
bool nullOrObjectIn(PersistentId id, AddressSpace space) {
    return (id == PersistentId{}) || ((id.ordinal() <= n2io::kMaxOrdinal) &&
                                      std::any_of(std::begin(kIdTables), std::end(kIdTables), [id, space](const IdTable& table) {
                                          return (table.kind == id.objectType()) && (table.space == space);
                                      }));
}

// Whether each Gather's inputs in `produced.lists` are null or controls and its regions null or mesh regions.
// Precondition: the Gathers' inputs and regions together are the lists' length.
bool keptListsNamed(const MLOperationUnit& produced) {
    std::uint64_t offset = 0u;
    for (const MLOperationLists& op : produced.operations) {
        const MLOperationUnit::Lists lists = produced.listsAt(op, offset);
        offset += MLOperationUnit::numIdsOf(op.type, op.width, op.numRegions);
        if (!std::all_of(lists.inputs.begin(),
                         lists.inputs.end(),
                         [](PersistentId id) { return nullOrObjectIn(id, AddressSpace::Control); }) ||
            !std::all_of(lists.regions.begin(), lists.regions.end(), [](PersistentId id) {
                return nullOrObjectIn(id, AddressSpace::Mask);
            })) {
            return false;
        }
    }
    return true;
}

// What readOperations lays and a dump writes: a producing operation's id, an ML operation's, in ordinal order, its width
// non-zero and, of a Network or WeightedSum, within the Intermediate slots a finer unit's import of it numbers and no
// region; the Gathers' inputs and regions exactly the lists.
bool keptBounded(const MLOperationUnit& produced) {
    std::uint64_t ordinal = 0u;
    std::uint64_t numIds = 0u;
    for (const MLOperationLists& op : produced.operations) {
        const bool producing = (op.type == dna3::MLOperationType::Gather) || (op.type == dna3::MLOperationType::Network) ||
                               (op.type == dna3::MLOperationType::WeightedSum);
        if (!producing || !zeros(op.reserved) || (op.id.objectType() != dna3::objects::MLOperation) ||
            (op.id.ordinal() < ordinal) || (op.width == 0u) ||
            ((op.type != dna3::MLOperationType::Gather) &&
             ((op.numRegions != 0u) || !slotsNamed(0u, roundUp<std::uint64_t>(op.width, kHalfBlock))))) {
            return false;
        }
        ordinal = op.id.ordinal();
        numIds += MLOperationUnit::numIdsOf(op.type, op.width, op.numRegions);
    }
    return (numIds == produced.lists.size()) && keptListsNamed(produced);
}

// A layer's walk: whether packNetwork lays it so, and the offset of the network's values past its biases.
struct Laid {
    bool laid;
    std::uint64_t offset;
};

// `layer`, the network's first where `first`, at the offset `offset` packNetwork reaches before it.
Laid layerLaid(const MLLayer& layer,
               const MLNetwork& net,
               bool first,
               std::uint32_t rowsBefore,
               std::size_t numParams,
               std::uint64_t offset) {
    const std::uint64_t padded = roundUp<std::uint64_t>(layer.outputs, kHalfBlock);
    const std::uint64_t weights = roundUp<std::uint64_t>(offset, kFullBlock);
    const std::uint64_t biases = roundUp<std::uint64_t>(weights + padded * layer.inputs, kFullBlock);
    const bool chained = first ? (layer.inputs == net.inputs) : (layer.inputs <= rowsBefore);
    return Laid{chained && (layer.paddedOutputs == padded) && (layer.weights == weights) && (layer.biases == biases) &&
                    (layer.params < numParams) && ml::writesRows(layer.activation) && zeros(layer.reserved),
                biases + padded};
}

// Its `half` packNetwork's: the widest of its inputs and its layers' padded rows.
bool networkLaid(const MLNetwork& net, const MLCompiledTables& tables) {
    if ((net.numLayers == 0u) || !inside(net.layers, net.numLayers, tables.layers.size())) {
        return false;
    }
    std::uint64_t offset = 0u;
    std::uint32_t rowsBefore = net.inputs;
    std::uint32_t half = net.inputs;
    for (std::uint32_t l = net.layers; l < net.layers + net.numLayers; ++l) {
        const MLLayer& layer = tables.layers[l];
        const Laid laid = layerLaid(layer, net, l == net.layers, rowsBefore, tables.activationParams.size(), offset);
        if (!laid.laid) {
            return false;
        }
        offset = laid.offset;
        rowsBefore = layer.outputs;
        half = std::max(half, layer.paddedOutputs);
    }
    const std::uint32_t inputOffset = ((net.numLayers % 2u) == 1u) ? net.half : 0u;
    return (net.half == half) && (rowsBefore == net.outputs) && (net.inputOffset == inputOffset) && (offset <= net.numValues);
}

bool networksBounded(const MLCompiledTables& tables, FloatingPointType valueType) {
    for (const MLNetwork& net : tables.networks) {
        if (!networkLaid(net, tables)) {
            return false;
        }
    }
    return ml::networkLinesInside(ConstArrayView<MLNetwork>{tables.networks.data(), tables.networks.size()},
                                  valueType,
                                  tables.values.size());
}

bool scatterLaid(const MLTransformScatter& scatter) {
    bool laid = (scatter.numQuaternions <= scatter.numRotations) && isFlag(scatter.flushBefore) && isFlag(scatter.convert) &&
                isFlag(scatter.remap) && isFlag(scatter.degrees) && isSign(scatter.determinant) &&
                (scatter.sequence <= static_cast<std::uint8_t>(tdm::rot_seq::zyx)) && zeros(scatter.reserved);
    for (std::size_t u = 0ul; u < 3ul; ++u) {
        laid = laid && (scatter.targetAxis[u] < 3u) && isSign(scatter.axisSigns[u]) && isSign(scatter.rotationSigns[u]) &&
               isSign(scatter.quaternionSigns[u]) && isSign(scatter.signs[u]);
    }
    return laid;
}

bool scattersBounded(const MLCompiledTables& tables) {
    std::uint64_t additive = 0u;
    std::uint64_t rotations = 0u;
    bool holding = false;
    for (const MLTransformScatter& scatter : tables.transformScatters) {
        if ((scatter.additive != additive) || (scatter.rotations != rotations) || !scatterLaid(scatter) ||
            (scatter.flushBefore && !holding)) {
            return false;
        }
        holding = (holding && !scatter.flushBefore) || (scatter.numRotations != 0u);
        additive += scatter.numAdditives;
        rotations += scatter.numRotations;
    }
    return (additive == tables.additiveRows.size()) && (rotations == tables.rotationGroups.size());
}

// Every slot a scatter writes or a mask reads names one, a rotation group's `rotationSpan` of them.
bool slotsBounded(const MLCompiledTables& tables, Slot rotationSpan) {
    bool named = std::find(tables.maskSlots.begin(), tables.maskSlots.end(), kInvalidSlot) == tables.maskSlots.end();
    for (const MLControlRow& row : tables.controlRows) {
        named = named && slotsNamed(row.slot, 1u);
    }
    for (const MLAdditiveRow& row : tables.additiveRows) {
        named = named && slotsNamed(row.slot, 1u);
    }
    for (const MLRotationGroup& group : tables.rotationGroups) {
        named = named && slotsNamed(group.slot, rotationSpan);
    }
    return named;
}

// The rows of its first producer `op` reads, the one a scatter and a Network reading in place read.
std::uint32_t producerWidth(const MLOperation& op, const MLCompiledTables& tables) {
    return tables.operations[tables.dependencySpans[op.dependencies]].width;
}

bool slotsGathered(const MLCompiledTables& tables, std::uint32_t first, std::uint32_t numRows) {
    if (!inside(first, numRows, tables.gatherSlots.size())) {
        return false;
    }
    const Slot* slots = tables.gatherSlots.data() + first;
    return std::find(slots, slots + numRows, kInvalidSlot) == slots + numRows;
}

// Precondition: `op.first` names a network.
bool networkOperationBounded(const MLOperation& op, const MLCompiledTables& tables) {
    const MLNetwork& net = tables.networks[op.first];
    // The last layer writes the half blocks holding the first `width` rows, its padded rows at most.
    const std::uint32_t written = roundUp(op.width, kHalfBlock);
    const MLLayer& last = tables.layers[net.layers + net.numLayers - 1u];
    if ((written < op.width) || (written > last.paddedOutputs) || ((op.numWrites != 0u) && (written > op.numWrites))) {
        return false;
    }
    if (op.inPlace) {
        return (op.numDependencies != 0u) && (net.inputs <= producerWidth(op, tables));
    }
    // Gathered and copied into the input half, its first layer's inputs at most.
    std::uint64_t rows = op.numInputs;
    for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
        rows += tables.operations[tables.dependencySpans[d]].width;
    }
    return slotsGathered(tables, op.inputSlots, op.numInputs) && (rows <= net.inputs);
}

bool controlScatterBounded(const MLOperation& op, const MLCompiledTables& tables) {
    if ((op.numDependencies == 0u) || !inside(op.first, op.numRows, tables.controlRows.size())) {
        return false;
    }
    const std::uint32_t width = producerWidth(op, tables);
    for (std::uint32_t r = op.first; r < op.first + op.numRows; ++r) {
        const MLControlRow& row = tables.controlRows[r];
        if ((row.source >= width) || (row.reserved != 0u)) {
            return false;
        }
    }
    return true;
}

bool rotationGroupBounded(const MLRotationGroup& group, std::uint32_t width) {
    bool bounded = isFlag(group.quaternion) && (group.reserved == 0u);
    for (const std::int32_t source : group.sources) {
        bounded = bounded && (source >= -1) && ((source < 0) || (static_cast<std::uint32_t>(source) < width));
    }
    return bounded;
}

bool transformScatterBounded(const MLOperation& op, const MLCompiledTables& tables) {
    if ((op.numDependencies == 0u) || (op.first >= tables.transformScatters.size())) {
        return false;
    }
    const std::uint32_t width = producerWidth(op, tables);
    const MLTransformScatter& scatter = tables.transformScatters[op.first];
    for (std::uint32_t r = scatter.additive; r < scatter.additive + scatter.numAdditives; ++r) {
        const MLAdditiveRow& row = tables.additiveRows[r];
        if ((row.source >= width) || (row.reserved != 0u)) {
            return false;
        }
    }
    for (std::uint32_t g = scatter.rotations; g < scatter.rotations + scatter.numRotations; ++g) {
        if (!rotationGroupBounded(tables.rotationGroups[g], width)) {
            return false;
        }
    }
    return true;
}

// A walk: whether it holds, and the rows it reaches: of a record's type, those of its span its kernels reach from its
// `buffer`; of a record, a chunk or the chunks, the rows of the pool buffer from row 0.
struct Reach {
    bool bounded;
    std::uint64_t rows;
};

// The record's type's own lists. A scatter's record holds no rows a consumer could read.
Reach typeBounded(const MLOperation& op, const MLCompiledTables& tables) {
    switch (op.kind) {
    case dna3::MLOperationType::Gather:
        return Reach{slotsGathered(tables, op.first, op.numRows), std::max(op.width, op.numRows)};
    case dna3::MLOperationType::Network:
        if (op.first >= tables.networks.size()) {
            return Reach{false, 0u};
        }
        return Reach{networkOperationBounded(op, tables), 2u * std::uint64_t{tables.networks[op.first].half}};
    case dna3::MLOperationType::WeightedSum:
        return Reach{inside(op.first, op.numRows, tables.sumWeights.size()) &&
                         inside(op.first, op.numDependencies, tables.sumWeights.size()),
                     op.width};
    case dna3::MLOperationType::ControlScatter:
        return Reach{(op.width == 0u) && controlScatterBounded(op, tables), 0u};
    case dna3::MLOperationType::TransformScatter:
        return Reach{(op.width == 0u) && transformScatterBounded(op, tables), 0u};
    case dna3::MLOperationType::Invalid:
        break;
    }
    return Reach{false, 0u};
}

// The Intermediate rows a record of a chunk writes, as bakeWrite lays them: none of a Gather's or a scatter's, of a
// Network all its last layer's padded rows, of a WeightedSum its width; `write` kInvalidSlot exactly where it writes
// none, else its rows inside what a Slot numbers. Precondition: typeBounded holds.
bool writesBounded(const MLOperation& op, const MLCompiledTables& tables) {
    std::uint64_t laid = 0u;
    if (op.kind == dna3::MLOperationType::Network) {
        const MLNetwork& net = tables.networks[op.first];
        laid = tables.layers[net.layers + net.numLayers - 1u].paddedOutputs;
    } else if (op.kind == dna3::MLOperationType::WeightedSum) {
        laid = op.width;
    }
    return ((op.numWrites == 0u) || (op.numWrites == laid)) && ((op.numWrites == 0u) == (op.write == kInvalidSlot)) &&
           slotsNamed(op.write, op.numWrites);
}

// Record `index` of the chunk `chunk`, behind the imports' `imports` records; `later` where it is a Gather's later
// record, which fills rows of its head's span and is packed at none of its own. Its producers are records of its chunk
// ahead of it or imports. Its rows reach the end of its span: what the compile packs it at, a cache line a span, or the
// rows its kernels touch where more.
Reach
operationBounded(const MLCompiledTables& tables, const MLChunk& chunk, std::uint32_t imports, std::uint32_t index, bool later) {
    const MLOperation& op = tables.operations[index];
    if (!isFlag(op.inPlace) || !inside(op.masks, op.numMasks, tables.maskSlots.size()) ||
        !inside(op.dependencies, op.numDependencies, tables.dependencySpans.size())) {
        return Reach{false, 0u};
    }
    for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
        const std::uint32_t producer = tables.dependencySpans[d];
        if ((producer >= index) || ((producer >= imports) && (producer < chunk.first))) {
            return Reach{false, 0u};
        }
    }
    const Reach reach = typeBounded(op, tables);
    if (!reach.bounded || !writesBounded(op, tables)) {
        return Reach{false, 0u};
    }
    const bool packed =
        !later && (op.kind != dna3::MLOperationType::ControlScatter) && (op.kind != dna3::MLOperationType::TransformScatter);
    const std::uint64_t span = packed ? roundUp<std::uint64_t>(reach.rows, kSpanAlignment) : reach.rows;
    return Reach{true, std::uint64_t{op.buffer} + span};
}

// A later record as bakeGather lays it at row `row` of the head's span: a WeightedSum of no term over a stretch of
// null inputs where `cleared`, else a Gather of the named ones under the head's masks; writing no Intermediate row.
bool laterRecordLaid(const MLOperation& later, const MLOperation& head, std::uint64_t row, bool cleared, const Slot* slots) {
    const bool laid = (later.width != 0u) && (row + later.width <= head.width) &&
                      (later.buffer == std::uint64_t{head.buffer} + row) && isFlag(later.inPlace) && !later.inPlace &&
                      (later.numWrites == 0u) && (later.numDependencies == 0u) && (later.numInputs == 0u);
    if (!laid) {
        return false;
    }
    const Slot* stretch = slots + row;
    const bool nulls = std::all_of(stretch, stretch + later.width, [](Slot slot) { return slot == kInvalidSlot; });
    if (cleared) {
        return (later.kind == dna3::MLOperationType::WeightedSum) && nulls && (later.numMasks == 0u) && (later.numRows == 0u);
    }
    return (later.kind == dna3::MLOperationType::Gather) && (later.first == std::uint64_t{head.first} + row) &&
           (later.numRows == later.width) && (later.masks == head.masks) && (later.numMasks == head.numMasks);
}

// The later records behind record `index`, laid as bakeGather lays them: the head gathers the inputs ahead of its
// first null, which stands at `numRows`, and the stretches after it take turns, null and named, the last ending at its
// width, each inside its chunk, which ends at `end`.
struct Behind {
    bool laid;
    std::uint32_t records;
};

Behind laterRecordsLaid(const MLCompiledTables& tables, std::uint32_t index, std::uint32_t end) {
    const MLOperation& head = tables.operations[index];
    if (head.kind != dna3::MLOperationType::Gather) {
        return Behind{true, 0u};
    }
    if ((head.numRows > head.width) || !inside(head.first, head.width, tables.gatherSlots.size())) {
        return Behind{false, 0u};
    }
    const Slot* slots = tables.gatherSlots.data() + head.first;
    if ((head.numRows < head.width) && (slots[head.numRows] != kInvalidSlot)) {
        return Behind{false, 0u};
    }
    std::uint32_t records = 0u;
    bool cleared = false;
    for (std::uint64_t row = head.numRows; row < head.width; row += tables.operations[index + records].width) {
        ++records;
        cleared = !cleared;
        if ((std::uint64_t{index} + records >= end) ||
            !laterRecordLaid(tables.operations[index + records], head, row, cleared, slots)) {
            return Behind{false, 0u};
        }
    }
    return Behind{true, records};
}

// Whether `clear` is the clearing record bakeChunk lays ahead of `network`, a Network of `unfed` unfed rows: a
// WeightedSum of no term, writing no Intermediate row, over exactly those rows of the Network's input half.
// Precondition: typeBounded holds for `network`.
bool clearingRecordLaid(const MLOperation& clear,
                        const MLOperation& network,
                        std::uint32_t unfed,
                        const MLCompiledTables& tables) {
    const MLNetwork& net = tables.networks[network.first];
    return (clear.kind == dna3::MLOperationType::WeightedSum) && !clear.inPlace && (clear.write == kInvalidSlot) &&
           (clear.buffer == std::uint64_t{network.buffer} + net.inputOffset + net.inputs - unfed) && (clear.width == unfed) &&
           (clear.masks == 0u) && (clear.numMasks == 0u) && (clear.dependencies == 0u) && (clear.numDependencies == 0u) &&
           (clear.first == 0u) && (clear.numRows == 0u) && (clear.inputSlots == 0u) && (clear.numInputs == 0u) &&
           (clear.numWrites == 0u);
}

// The rows of the widest of the producers of `op`, whose dependencies lie in `dependencySpans`; 0 where it has none.
std::uint32_t widestProducer(const MLOperation& op, const MLCompiledTables& tables) {
    std::uint32_t widest = 0u;
    for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
        widest = std::max(widest, tables.operations[tables.dependencySpans[d]].width);
    }
    return widest;
}

// A Network fed fewer rows than its first layer reads directly behind its clearing record in its chunk, as bakeChunk
// lays it, the record named by no dependency: the record clearsUnfedRows says clears, which evaluate runs and the
// Jacobian passes over. The clearing record's rows lie in its Network's span, which it raises no row past; a
// WeightedSum of no term ahead of any other record is a sum a LOD selection emptied, packed at its own span. A head
// WeightedSum is as wide as its first named producer (MLSource's numOutputs) and no wider than the widest: a wider one
// is the clearing record of the Network behind it or refused, so that no width stands that no row the unit holds bounds.
Reach chunkBounded(const MLCompiledTables& tables, const MLChunk& chunk, std::uint32_t imports) {
    const std::uint32_t end = chunk.first + chunk.numOperations;
    std::uint32_t head = end;
    std::uint64_t rows = 0u;
    std::uint64_t aheadOfNetwork = 0u;
    // The spans of the chunk's heads, each the size packSpans is handed for it, or more for a clearing record, which
    // it is handed none for: first fit places no span past the sum of the spans placed up to it, so no row reaches past.
    std::uint64_t laid = 0u;
    bool wideAhead = false;
    for (std::uint32_t index = chunk.first; index < end; ++index) {
        const Behind behind = laterRecordsLaid(tables, index, end);
        const MLOperation& op = tables.operations[index];
        const bool clearing = (op.kind == dna3::MLOperationType::WeightedSum) && (op.numRows == 0u) && (index + 1u < end) &&
                              (tables.operations[index + 1u].kind == dna3::MLOperationType::Network);
        const Reach reach = behind.laid ? operationBounded(tables, chunk, imports, index, false) : Reach{false, 0u};
        const bool wide =
            reach.bounded && (op.kind == dna3::MLOperationType::WeightedSum) && (op.width > widestProducer(op, tables));
        if (!reach.bounded || (wide && !clearing)) {
            return Reach{false, 0u};
        }
        laid += reach.rows - op.buffer;
        rows = clearing ? rows : std::max(rows, reach.rows);
        if (op.kind == dna3::MLOperationType::Network) {
            const std::uint32_t unfed = unfedRows(op, tables);
            const bool cleared =
                (unfed != 0u) && (head + 1u == index) && clearingRecordLaid(tables.operations[head], op, unfed, tables);
            if (((unfed != 0u) || wideAhead) && !cleared) {
                return Reach{false, 0u};
            }
            rows = cleared ? rows : std::max(rows, aheadOfNetwork);
        }
        aheadOfNetwork = clearing ? reach.rows : 0u;
        wideAhead = wide;
        head = index;
        for (std::uint32_t records = behind.records; records > 0u; --records) {
            const Reach later = operationBounded(tables, chunk, imports, ++index, true);
            if (!later.bounded) {
                return Reach{false, 0u};
            }
            rows = std::max(rows, later.rows);
        }
    }
    return Reach{rows <= laid, rows};
}

// A producer of the chunk is a record that owns rows of its own: never a Gather's later record, which fills rows of its
// first record's span and holds no row of the Jacobian's, nor a clearing record, which the Jacobian passes over.
// `passedOver`, zero over the chunk's records, takes a mark at each; neither names a producer and every other record
// names records ahead of it, so one walk over the chunk's dependencies reads each producer named once. Precondition:
// chunkBounded holds for `chunk`.
bool producersOwnRows(const MLCompiledTables& tables, const MLChunk& chunk, ArrayView<std::uint8_t> passedOver) {
    const std::uint32_t end = chunk.first + chunk.numOperations;
    for (std::uint32_t index = chunk.first; index < end; ++index) {
        const std::uint32_t later = laterRecords(&tables.operations[index]);
        const bool clearing = (tables.operations[index].kind == dna3::MLOperationType::WeightedSum) && (index + 1u < end) &&
                              clearsUnfedRows(tables, index);
        for (std::uint32_t passed = clearing ? index : index + 1u; passed <= index + later; ++passed) {
            passedOver[passed] = 1u;
        }
        index += later;
    }
    for (std::uint32_t index = chunk.first; index < end; ++index) {
        const MLOperation& op = tables.operations[index];
        for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
            if (passedOver[tables.dependencySpans[d]] != 0u) {
                return false;
            }
        }
    }
    return true;
}

// The imports' records, read by their consumers alone, in their Intermediate slots: `width` rows of the producer's
// span, its width rounded to a half block at most, as a compile lays them; none where it lays no width.
bool importsBounded(const MLCompiledTables& tables, std::uint32_t end) {
    for (std::uint32_t index = 0u; index < end; ++index) {
        const MLOperation& op = tables.operations[index];
        if ((op.kind != dna3::MLOperationType::Invalid) || (op.width > op.numWrites) ||
            (op.numWrites > roundUp<std::uint64_t>(op.width, kHalfBlock)) || (op.buffer != 0u) ||
            ((op.numWrites == 0u) != (op.write == kInvalidSlot)) || !slotsNamed(op.write, op.numWrites)) {
            return false;
        }
    }
    return true;
}

// The Intermediate rows the records write, and those the imports read, each a slot once: what a Slot numbers at most.
bool writesNumbered(const MLCompiledTables& tables, std::uint32_t imports) {
    std::uint64_t read = 0u;
    std::uint64_t written = 0u;
    for (std::uint32_t index = 0u; index < tables.operations.size(); ++index) {
        (index < imports ? read : written) += tables.operations[index].numWrites;
    }
    return slotsNamed(0u, read) && slotsNamed(0u, written);
}

Reach chunksBounded(const MLCompiledTables& tables, MemoryResource* memRes) {
    if (tables.chunks.size() == 0ul) {
        return Reach{tables.operations.size() == 0ul, 0u};
    }
    const std::uint32_t imports = tables.chunks[0].first;
    if ((tables.chunks[0].numOperations != 0u) || (imports > tables.operations.size()) || !importsBounded(tables, imports)) {
        return Reach{false, 0u};
    }
    // Each chunk marks its own records alone, so one zeroed list serves them all.
    Vector<std::uint8_t> passedOver{tables.operations.size(), std::uint8_t{0u}, memRes};
    std::uint64_t end = imports;
    std::uint64_t rows = 0u;
    for (const MLChunk& chunk : tables.chunks) {
        if ((chunk.first != end) || !inside(chunk.first, chunk.numOperations, tables.operations.size())) {
            return Reach{false, 0u};
        }
        const Reach reach = chunkBounded(tables, chunk, imports);
        if (!reach.bounded || !producersOwnRows(tables, chunk, ArrayView<std::uint8_t>{passedOver.data(), passedOver.size()})) {
            return Reach{false, 0u};
        }
        rows = std::max(rows, reach.rows);
        end = std::uint64_t{chunk.first} + chunk.numOperations;
    }
    return Reach{(end == tables.operations.size()) && writesNumbered(tables, imports), rows};
}

bool listsEndWithTheirRecords(const MLCompiledTables& tables) {
    std::uint64_t masks = 0u;
    std::uint64_t dependencies = 0u;
    std::uint64_t gathered = 0u;
    std::uint64_t controls = 0u;
    std::uint64_t weights = 0u;
    const std::size_t first = (tables.chunks.size() == 0ul) ? 0ul : tables.chunks[0].first;
    for (std::size_t index = first; index < tables.operations.size(); ++index) {
        const MLOperation& op = tables.operations[index];
        masks = std::max(masks, std::uint64_t{op.masks} + op.numMasks);
        dependencies = std::max(dependencies, std::uint64_t{op.dependencies} + op.numDependencies);
        gathered = std::max(gathered, std::uint64_t{op.inputSlots} + op.numInputs);
        if (op.kind == dna3::MLOperationType::Gather) {
            gathered = std::max(gathered, std::uint64_t{op.first} + op.width);
        } else if (op.kind == dna3::MLOperationType::ControlScatter) {
            controls = std::max(controls, std::uint64_t{op.first} + op.numRows);
        } else if (op.kind == dna3::MLOperationType::WeightedSum) {
            weights = std::max(weights, std::uint64_t{op.first} + op.numRows);
        }
    }
    std::uint64_t layers = 0u;
    for (const MLNetwork& net : tables.networks) {
        layers = std::max(layers, std::uint64_t{net.layers} + net.numLayers);
    }
    return (masks == tables.maskSlots.size()) && (dependencies == tables.dependencySpans.size()) &&
           (gathered == tables.gatherSlots.size()) && (controls == tables.controlRows.size()) &&
           (weights == tables.sumWeights.size()) && (layers == tables.layers.size());
}

}  // namespace

namespace ml {

bool networkLinesInside(ConstArrayView<MLNetwork> networks, FloatingPointType valueType, std::size_t numLines) {
    const std::uint64_t perLine =
        sizeof(MLValueLine) / ((valueType == FloatingPointType::HalfFloat) ? sizeof(std::uint16_t) : sizeof(float));
    std::uint64_t lines = 0u;
    for (const MLNetwork& net : networks) {
        if (net.values != lines) {
            return false;
        }
        lines += (std::uint64_t{net.numValues} + perLine - 1u) / perLine;
    }
    return lines <= numLines;
}

Bounds bounded(const MLCompiledTables& tables, FloatingPointType valueType, Slot rotationSpan, MemoryResource* memRes) {
    // MLValidator's ceiling on a Source's unrounded spans, and the rows the bake's rounding of each span with a float
    // to a cache line adds: at most one span per float.
    const std::uint64_t ceiling =
        MLValidator::kMaxWorkBufferFloats + (kSpanAlignment - 1u) * std::min(std::uint64_t{tables.operations.size()},
                                                                             std::uint64_t{MLValidator::kMaxWorkBufferFloats});
    // The networks and scatters first: an operation's walk reads their layers and rows.
    if (!keptBounded(tables.produced) || !networksBounded(tables, valueType) || !scattersBounded(tables) ||
        !slotsBounded(tables, rotationSpan)) {
        return Bounds{false, 0u};
    }
    const Reach reach = chunksBounded(tables, memRes);
    if (!reach.bounded || !listsEndWithTheirRecords(tables) || (reach.rows > ceiling)) {
        return Bounds{false, 0u};
    }
    return Bounds{true, static_cast<std::uint32_t>(reach.rows)};
}

bool jointMajor(const MLTransformScatter& scatter, const MLCompiledTables& tables, Slot rotationSpan) {
    bool laid = (rotationSpan == 4u) && (scatter.numRotations != 0u) && (scatter.numQuaternions == scatter.numRotations) &&
                (std::uint64_t{scatter.numAdditives} == 3u * std::uint64_t{scatter.numRotations});
    for (std::uint32_t g = 0u; laid && (g < scatter.numRotations); ++g) {
        const MLRotationGroup& group = tables.rotationGroups[scatter.rotations + g];
        const std::int64_t s = group.sources[0];
        laid = (s >= 3) && (group.sources[1] == s + 1) && (group.sources[2] == s + 2) && (group.sources[3] == s + 3);
        for (std::uint32_t a = 0u; laid && (a < 3u); ++a) {
            const MLAdditiveRow& row = tables.additiveRows[scatter.additive + 3u * g + a];
            const MLAdditiveRow& head = tables.additiveRows[scatter.additive + a];
            laid = (std::int64_t{row.slot} == std::int64_t{group.slot} - 3 + a) && (std::int64_t{row.source} == s - 3 + a) &&
                   (std::memcmp(&row.factor, &head.factor, sizeof(float)) == 0);
        }
    }
    return laid;
}

std::uint32_t chunkSize(const MLChunk& chunk,
                        ConstArrayView<MLOperation> operations,
                        ConstArrayView<MLNetwork> networks,
                        ConstArrayView<MLLayer> layers) {
    std::uint64_t multiplyAdds = 0u;
    for (std::uint32_t index = chunk.first; index < chunk.first + chunk.numOperations; ++index) {
        const MLOperation& op = operations[index];
        if (op.kind != dna3::MLOperationType::Network) {
            continue;
        }
        const MLNetwork& net = networks[op.first];
        for (std::uint32_t layer = net.layers; layer < net.layers + net.numLayers; ++layer) {
            multiplyAdds += std::uint64_t{layers[layer].inputs} * layers[layer].outputs;
        }
    }
    return static_cast<std::uint32_t>(std::min(multiplyAdds, std::uint64_t{std::numeric_limits<std::uint32_t>::max()}));
}

}  // namespace ml

Result layTables(const MLTableVectors& tables, const MLOperationUnit* produced, MLComputeUnit* unit) {
    MLCompiledTables::Lengths lengths{};
    const bool held =
        asLength((produced != nullptr) ? produced->operations.size() : std::size_t{0u}, &lengths.produced.operations) &&
        asLength((produced != nullptr) ? produced->lists.size() : std::size_t{0u}, &lengths.produced.ids) &&
        asLength(tables.valuesLength, &lengths.values) && asLength(tables.transformScatters.size(), &lengths.transformScatters) &&
        asLength(tables.operations.size(), &lengths.operations) && asLength(tables.chunks.size(), &lengths.chunks) &&
        asLength(tables.dependencySpans.size(), &lengths.dependencySpans) &&
        asLength(tables.sumWeights.size(), &lengths.sumWeights) && asLength(tables.controlRows.size(), &lengths.controlRows) &&
        asLength(tables.additiveRows.size(), &lengths.additiveRows) &&
        asLength(tables.rotationGroups.size(), &lengths.rotationGroups) && asLength(tables.networks.size(), &lengths.networks) &&
        asLength(tables.layers.size(), &lengths.layers) && asLength(tables.activationParams.size(), &lengths.activationParams) &&
        asLength(tables.maskSlots.size(), &lengths.maskSlots) && asLength(tables.gatherSlots.size(), &lengths.gatherSlots);
    const Result allocated = held ? unit->allocate(unit->memRes, lengths) : Result{Status::ModuleRefused};
    if (!allocated) {
        return allocated;
    }
    unit->keeps = (produced != nullptr);
    if (produced != nullptr) {
        std::copy(produced->operations.begin(), produced->operations.end(), unit->produced.operations.begin());
        std::copy(produced->lists.begin(), produced->lists.end(), unit->produced.lists.begin());
    }
    std::copy(tables.operations.begin(), tables.operations.end(), unit->operations.begin());
    std::copy(tables.chunks.begin(), tables.chunks.end(), unit->chunks.begin());
    std::copy(tables.dependencySpans.begin(), tables.dependencySpans.end(), unit->dependencySpans.begin());
    std::copy(tables.sumWeights.begin(), tables.sumWeights.end(), unit->sumWeights.begin());
    std::copy(tables.controlRows.begin(), tables.controlRows.end(), unit->controlRows.begin());
    std::copy(tables.additiveRows.begin(), tables.additiveRows.end(), unit->additiveRows.begin());
    std::copy(tables.rotationGroups.begin(), tables.rotationGroups.end(), unit->rotationGroups.begin());
    std::copy(tables.transformScatters.begin(), tables.transformScatters.end(), unit->transformScatters.begin());
    std::copy(tables.networks.begin(), tables.networks.end(), unit->networks.begin());
    std::copy(tables.layers.begin(), tables.layers.end(), unit->layers.begin());
    std::copy(tables.activationParams.begin(), tables.activationParams.end(), unit->activationParams.begin());
    std::copy(tables.maskSlots.begin(), tables.maskSlots.end(), unit->maskSlots.begin());
    std::copy(tables.gatherSlots.begin(), tables.gatherSlots.end(), unit->gatherSlots.begin());
    return Status::Ok;
}

namespace {

template<typename T>
void layOutValues(ConstArrayView<MLSource::Layer> layers,
                  const MLKernels* kernels,
                  const MLNetwork& net,
                  MLCompiledTables* tables) {
    T* values = reinterpret_cast<T*>(tables->values.data() + net.values);
    for (std::size_t i = 0ul; i < layers.size(); ++i) {
        const MLSource::Layer& record = layers[i];
        const MLLayer& layer = tables->layers[net.layers + i];
        if (!ml::writesRows(record.activation)) {
            continue;
        }
        kernels->layOut(record.weights, Extent{layer.outputs, layer.inputs}, values + layer.weights);
        // A bias-free layer is well-formed; its row stays the zeros its block was laid with.
        if (record.biases.size() != 0ul) {
            kernels->layOut(record.biases, Extent{layer.outputs, 1u}, values + layer.biases);
        }
    }
}

}  // namespace

void layValues(ConstArrayView<MLSource::Layer> layers, const MLKernels* kernels, const MLNetwork& net, MLCompiledTables* tables) {
    if (kernels->valueType == FloatingPointType::HalfFloat) {
        layOutValues<std::uint16_t>(layers, kernels, net, tables);
        return;
    }
    layOutValues<float>(layers, kernels, net, tables);
}

void packNetwork(ConstArrayView<MLSource::Layer> layers, const MLKernels* kernels, MLTableVectors* tables, MLNetwork* net) {
    net->layers = static_cast<std::uint32_t>(tables->layers.size());
    net->numLayers = static_cast<std::uint32_t>(layers.size());
    net->inputs = (layers.size() == 0ul) ? 0u : layers[0].inputs;
    net->outputs = (layers.size() == 0ul) ? 0u : layers[layers.size() - 1ul].outputs;
    std::uint32_t half = net->inputs;
    std::uint32_t offset = 0u;
    for (const MLSource::Layer& record : layers) {
        MLLayer layer = ml::zeroed<MLLayer>();
        layer.inputs = record.inputs;
        layer.outputs = record.outputs;
        layer.paddedOutputs = roundUp(record.outputs, kHalfBlock);
        layer.activation = ml::writesRows(record.activation) ? record.activation : dna3::MLActivationFunctionType::Linear;
        layer.params = static_cast<std::uint32_t>(tables->activationParams.size());
        if (record.params.size() == 0ul) {
            tables->activationParams.push_back(0.0f);
        } else {
            tables->activationParams.insert(tables->activationParams.end(), record.params.begin(), record.params.end());
        }
        layer.weights = roundUp(offset, kFullBlock);
        offset = layer.weights + layer.paddedOutputs * layer.inputs;
        layer.biases = roundUp(offset, kFullBlock);
        offset = layer.biases + layer.paddedOutputs;
        half = std::max(half, layer.paddedOutputs);
        tables->layers.push_back(layer);
    }
    net->half = half;
    net->inputOffset = ((layers.size() % 2ul) == 1ul) ? half : 0u;
    const std::size_t perLine =
        sizeof(MLValueLine) / ((kernels->valueType == FloatingPointType::HalfFloat) ? sizeof(std::uint16_t) : sizeof(float));
    net->values = static_cast<std::uint32_t>(tables->valuesLength);
    net->numValues = offset;
    tables->valuesLength += (net->numValues + perLine - 1ul) / perLine;
}

}  // namespace rl5
