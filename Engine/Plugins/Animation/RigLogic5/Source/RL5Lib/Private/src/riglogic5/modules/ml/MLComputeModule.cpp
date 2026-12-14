// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "riglogic5/modules/ml/MLComputeModule.h"

#include "riglogic5/TypeDefs.h"
#include "riglogic5/compiledunits/CompiledMLUnit.h"
#include "riglogic5/compiledunits/CompiledTables.h"
#include "riglogic5/modules/Joints.h"
#include "riglogic5/modules/Swing.h"
#include "riglogic5/modules/Twist.h"
#include "riglogic5/modules/ml/MLComputeState.h"
#include "riglogic5/modules/ml/MLComputeUnit.h"
#include "riglogic5/modules/ml/MLSource.h"
#include "riglogic5/modules/ml/MLValidator.h"
#include "riglogic5/modules/ml/operations/Operations.h"
#include "riglogic5/riglogic/RigInstance.h"
#include "riglogic5/sources/PortObjects.h"
#include "riglogic5/sources/ResidentUnits.h"
#include "riglogic5/system/simd/InstructionSets.h"
#include "riglogic5/system/simd/LaneWidths.h"
#include "riglogic5/system/simd/Utils.h"
#include "riglogic5/types/AddressSpace.h"
#include "riglogic5/types/Extent.h"
#include "riglogic5/types/FloatArray.h"
#include "riglogic5/types/JointAttributes.h"
#include "riglogic5/types/PaddedBlockView.h"
#include "riglogic5/utils/BitCount.h"
#include "riglogic5/utils/Components.h"

#include <dna3/DNA.h>
#include <dna3/LODSets.h>
#include <dna3/Views.h>
#include <tdm/TDM.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <type_traits>

namespace rl5 {

namespace {

static_assert(MLValidator::kMaxWorkBufferFloats * kSpanAlignment <= 0xFFFFFFFFu, "a unit's work buffer rows sum in 32 bits");

std::uint8_t tagOf(JointAttribute attribute) {
    return static_cast<std::uint8_t>(attribute);
}

bool isTranslation(JointAttribute attribute) {
    return (attribute >= JointAttribute::TranslationX) && (attribute <= JointAttribute::TranslationZ);
}

bool isScale(JointAttribute attribute) {
    return (attribute >= JointAttribute::ScaleX) && (attribute <= JointAttribute::ScaleZ);
}

// A transform scatter's convention against the rig's, the fields of its MLTransformScatter and the
// factors of its additive rows. The map is built on the sequence the operation's remaps to, so its axes
// and signs are the matrix's whatever the rig's sequence.
struct Convention {
    bool convert;              //                                                  [true]
    bool remap;                //                                                  [false]
    tdm::basis_map basisMap;   //                                                  [x->y, y->-z, z->x, det -1]
    tdm::fmat3 changeOfBasis;  //                                                  [0 1 0; 0 0 -1; 1 0 0]
    bool degrees;              // its Euler rows are degrees, else radians         [true]
    float translationFactor;   // a translation row into the rig's measure        [0.01]
    float eulerFactor;         // an Euler row into the rig's measure              [1.0]
};

Convention conventionOf(const MLSource::TransformScatter& record, const MLSource& source) {
    Convention convention{};
    convention.degrees = source.inDegrees(record);
    convention.translationFactor = source.translationFactor(record);
    convention.eulerFactor = source.eulerFactor(record);
    convention.convert =
        !((record.coordinateSystem == source.coordinateSystem) && (record.rotationSequence == source.rotationSequence) &&
          (record.rotationSigns == source.rotationSigns));
    convention.changeOfBasis = tdm::change_of_basis<float>(record.coordinateSystem, source.coordinateSystem);
    const tdm::rot_seq remapped =
        tdm::detect_rotation_sequence<float>(record.coordinateSystem, record.rotationSequence, source.coordinateSystem);
    convention.remap = (remapped == source.rotationSequence);
    convention.basisMap =
        tdm::basis_map{convention.changeOfBasis, record.rotationSequence, remapped, record.rotationSigns, source.rotationSigns};
    return convention;
}

// The rig attribute an additive row lands on and the factor it carries there: translation axes
// permuted, signed and in the rig's measure, scale axes permuted (a signed delta keeps its own sign), an
// Euler angle of the rig's convention in the rig's measure.
JointAttribute landing(JointAttribute attribute, const Convention* convention, float* factor) {
    *factor = 1.0f;
    if (isTranslation(attribute)) {
        *factor = convention->translationFactor;
    } else if (isEulerFamily(attribute)) {
        *factor = convention->eulerFactor;
    }
    if (!convention->convert) {
        return attribute;
    }
    const tdm::basis_map& map = convention->basisMap;
    if (isTranslation(attribute)) {
        const auto axis = static_cast<std::uint8_t>(tagOf(attribute) - tagOf(JointAttribute::TranslationX));
        if (map.axis_signs[axis] == tdm::sign::negative) {
            *factor = -*factor;
        }
        return attributeAt(JointAttribute::TranslationX, static_cast<std::uint8_t>(map.target_axis[axis]));
    }
    if (isScale(attribute)) {
        const auto axis = static_cast<std::uint8_t>(tagOf(attribute) - tagOf(JointAttribute::ScaleX));
        return attributeAt(JointAttribute::ScaleX, static_cast<std::uint8_t>(map.target_axis[axis]));
    }
    return attribute;
}

// One list of operation indices per operation, every list contiguous in `items`.
struct OperationLists {
    Vector<std::uint32_t> offsets;
    Vector<std::uint32_t> items;

    explicit OperationLists(MemoryResource* memRes) :
        offsets{memRes},
        items{memRes} {
    }

    std::uint32_t length() const {
        return static_cast<std::uint32_t>(offsets.size() - 1ul);
    }

    ConstArrayView<std::uint32_t> of(std::uint32_t operation) const {
        return ConstArrayView<std::uint32_t>{items.data() + offsets[operation], offsets[operation + 1u] - offsets[operation]};
    }
};

// The dependency graph resolved: each operation's producers and consumers as indices into the Source's
// operations, how many consumers each has, the topological order (ties by table order, the Source's:
// the ready operation with the smallest index goes next) and the Gathers folded into their one consumer.
struct Graph {
    OperationLists producers;
    OperationLists consumers;
    Vector<std::uint32_t> numConsumersPerOperation;
    Vector<std::uint32_t> order;
    Vector<std::uint8_t> fusedGather;

    explicit Graph(MemoryResource* memRes) :
        producers{memRes},
        consumers{memRes},
        numConsumersPerOperation{memRes},
        order{memRes},
        fusedGather{memRes} {
    }

    // The one Gather folded into `consumer`, kUnresolved where it has none.
    std::uint32_t fusedGatherOf(std::uint32_t consumer) const {
        const auto list = producers.of(consumer);
        return ((list.size() == 1ul) && (fusedGather[list[0]] != 0u)) ? list[0] : kUnresolved;
    }
};

// False when a dependency names no operation.
bool resolveProducers(const MLSource* source, Graph* graph) {
    std::size_t dependencies = 0ul;
    for (const MLSource::Operation& op : source->operations) {
        dependencies += op.dependencies.size();
    }
    graph->producers.offsets.reserve(source->operations.size() + 1ul);
    graph->producers.items.reserve(dependencies);
    graph->producers.offsets.push_back(0u);
    graph->numConsumersPerOperation.assign(source->operations.size(), 0u);
    for (const MLSource::Operation& op : source->operations) {
        for (const auto dependency : op.dependencies) {
            if (dependency == PersistentId{}) {
                continue;
            }
            const std::uint32_t producer = source->indexOf(dependency);
            if (producer == kUnresolved) {
                return false;
            }
            graph->producers.items.push_back(producer);
            ++graph->numConsumersPerOperation[producer];
        }
        graph->producers.offsets.push_back(static_cast<std::uint32_t>(graph->producers.items.size()));
    }
    return true;
}

// False on a cycle.
bool deriveOrder(Graph* graph, MemoryResource* memRes) {
    const OperationLists& producers = graph->producers;
    const std::uint32_t numOperations = producers.length();
    Vector<std::uint32_t> remaining{numOperations, 0u, memRes};
    OperationLists& consumers = graph->consumers;
    consumers.offsets.assign(static_cast<std::size_t>(numOperations) + 1ul, 0u);
    for (const std::uint32_t producer : producers.items) {
        ++consumers.offsets[producer + 1u];
    }
    for (std::uint32_t i = 0u; i < numOperations; ++i) {
        consumers.offsets[i + 1u] += consumers.offsets[i];
    }
    consumers.items.resize(producers.items.size());
    Vector<std::uint32_t> cursor{consumers.offsets.begin(), consumers.offsets.end() - 1, memRes};
    for (std::uint32_t i = 0u; i < numOperations; ++i) {
        remaining[i] = static_cast<std::uint32_t>(producers.of(i).size());
        for (const std::uint32_t producer : producers.of(i)) {
            consumers.items[cursor[producer]++] = i;
        }
    }
    Vector<std::uint32_t> ready{memRes};
    ready.reserve(numOperations);
    for (std::uint32_t i = 0u; i < numOperations; ++i) {
        if (remaining[i] == 0u) {
            ready.push_back(i);
        }
    }
    std::greater<std::uint32_t> smallestFirst;
    std::make_heap(ready.begin(), ready.end(), smallestFirst);
    graph->order.reserve(numOperations);
    while (!ready.empty()) {
        std::pop_heap(ready.begin(), ready.end(), smallestFirst);
        const std::uint32_t next = ready.back();
        ready.pop_back();
        graph->order.push_back(next);
        for (const std::uint32_t consumer : consumers.of(next)) {
            if (--remaining[consumer] == 0u) {
                ready.push_back(consumer);
                std::push_heap(ready.begin(), ready.end(), smallestFirst);
            }
        }
    }
    return graph->order.size() == numOperations;
}

// A span of the work buffer in use through operation `until`.
struct LiveSpan {
    std::uint32_t offset;
    std::uint32_t size;
    std::uint32_t until;
};

// `sizes` the floats of the chunk's operations `[first, first + sizes.size())`, zero for a scatter;
// first fit, lowest offset first. Returns the chunk's floats, the high-water mark.
std::uint32_t packSpans(ArrayView<MLOperation> operations,
                        ConstArrayView<std::uint32_t> dependencies,
                        std::uint32_t first,
                        ConstArrayView<std::uint32_t> sizes,
                        MemoryResource* memRes) {
    const auto numOperations = static_cast<std::uint32_t>(sizes.size());
    Vector<std::uint32_t> lastConsumer{numOperations, 0u, memRes};
    for (std::uint32_t k = 0u; k < numOperations; ++k) {
        lastConsumer[k] = first + k;
        const MLOperation& op = operations[first + k];
        for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
            // An import's record sits before the chunk's operations and holds no span.
            if (dependencies[d] >= first) {
                lastConsumer[dependencies[d] - first] = first + k;
            }
        }
    }
    // Disjoint, ascending by offset.
    Vector<LiveSpan> live{memRes};
    std::uint32_t high = 0u;
    for (std::uint32_t k = 0u; k < numOperations; ++k) {
        const std::uint32_t index = first + k;
        live.erase(std::remove_if(live.begin(), live.end(), [index](const LiveSpan& span) { return span.until < index; }),
                   live.end());
        const std::uint32_t size = sizes[k];
        if (size == 0u) {
            continue;
        }
        std::uint32_t offset = 0u;
        auto gap = live.begin();
        for (; gap != live.end(); ++gap) {
            if ((gap->offset - offset) >= size) {
                break;
            }
            offset = gap->offset + gap->size;
        }
        MLOperation& op = operations[index];
        op.buffer = offset;
        high = std::max(high, offset + size);
        const std::uint32_t outputs = std::min(size, roundUp(op.width, kSpanAlignment));
        if (size > outputs) {
            gap = live.insert(gap, LiveSpan{offset + outputs, size - outputs, index});
        }
        if (outputs != 0u) {
            live.insert(gap, LiveSpan{offset, outputs, lastConsumer[k]});
        }
    }
    return high;
}

// What one compile carries between its phases: the Source and its graph, the conventions of the
// transform scatters, the joints and controls the scatters write (`joints.positions` and
// `controls.positions` give each record row its index, `jointRows`/`controlRows` each record's first
// row), the operations of each chunk, the same at every LOD the unit serves (an operation of a unit is
// needed wherever the unit is: which LOD a reader of another unit is active at is that unit's fact), and
// per operation the Intermediate rows it writes (`writeWidths`: every Network and WeightedSum of a unit
// of which ml::finerListsOperations at the width its record gives, the reserve's, ml::operationWidths) and the rows a consumer
// may read (`readRows`: every row of one living in Intermediate, else the highest a consumer of the unit reads; a Network's last
// layer is walked to it). One network crossing from unit 1 to unit 0, per lane:
//
//   unit 1's chunk                         Intermediate            unit 0's chunk
//   netA's last layer, rows 0..3 (its 4 outputs) --> slots 2..5 <--in place-- csB, its rows 0..3
//   writeWidths[netA] = 4                  netA's width 4          imports[k].width = 4
//
// the plan running unit 1's chunk before unit 0's by the slots, and the import a record of unit 0's
// chunk no step runs, whose rows are the slots: csB, a Network or a WeightedSum reads them there.
struct Compile {
    const MLSource& source;                         // the tables read
    Graph graph;                                    // producers, consumer counts, order, folded gathers
    Vector<Convention> conventions;                 // per transform scatter record                        [2]
    PortObjects joints;                             // the joints the scatters write, with their positions
    Vector<std::uint32_t> jointRows;                // per transform scatter record: its first row          [0 5]
    PortObjects controls;                           // the controls the scatters write
    Vector<std::uint32_t> controlRows;              // per control scatter record: its first row            [0 2]
    Vector<Vector<std::uint32_t>> chunkOperations;  // per chunk of one LOD: its item's operations        [[0 1 2] [3 4]]
    Vector<std::uint32_t> writeWidths;              // per operation: its Intermediate rows, 0 without      [4 0 0]
    Vector<std::uint32_t> readRows;                 // per operation: the rows a consumer may read          [4 1 0]
    bool gathersWrittenControl;                     // a Gather reads a control a ControlScatter of the unit writes [false]
    std::uint32_t unit;                             // the DNA3 operation unit compiled                     [1]
    const TransformLayout& transformLayout;  // the rig's joint span                                 [EulerAngles, stride 9]

    Compile(const MLSource& source_, const TransformLayout& transformLayout_, std::uint32_t unit_, MemoryResource* memRes) :
        source{source_},
        graph{memRes},
        conventions{memRes},
        joints{memRes},
        jointRows{memRes},
        controls{memRes},
        controlRows{memRes},
        chunkOperations{memRes},
        writeWidths{memRes},
        readRows{memRes},
        gathersWrittenControl{},
        unit{unit_},
        transformLayout{transformLayout_} {
    }

    // Euler rows of an operation in the rig's convention add into an Euler rig row by row.
    bool additiveEuler(std::uint32_t index, JointAttribute attribute) const {
        return isEulerFamily(attribute) && (transformLayout.rotationType == RotationType::EulerAngles) &&
               !conventions[source.targets[index]].convert;
    }

    // A Network reads its one producer's rows where they live when they cover its first layer's inputs:
    // an import's Intermediate slots, an operation's span or slots; a folded Gather's Control slots are not
    // consecutive and are gathered.
    bool readsInPlace(std::uint32_t index) const {
        const auto producers = graph.producers.of(index);
        if ((source.operations[index].type != dna3::MLOperationType::Network) || source.operations[index].imported ||
            (producers.size() != 1ul) || (graph.fusedGather[producers[0]] != 0u)) {
            return false;
        }
        const auto layers = source.layersOf(source.targets[index]);
        return (layers.size() != 0ul) && (source.widthOf(producers[0]) >= layers[0].inputs);
    }
};

// The joints the transform scatters write and the controls the control scatters write, indexed once
// for the unit.
Result indexWrites(const Fragment& fragment, const ResidentUnits& resident, Compile* c) {
    const MLSource& source = c->source;
    c->conventions.reserve(source.transformScatters.size());
    for (const auto& record : source.transformScatters) {
        c->conventions.push_back(conventionOf(record, source));
    }
    c->joints.track(fragment, resident, dna3::objects::Joint, c->unit);
    c->jointRows.reserve(source.transformScatters.size());
    for (const MLSource::TransformScatter& record : source.transformScatters) {
        c->jointRows.push_back(static_cast<std::uint32_t>(c->joints.positions.size()));
        for (const auto joint : record.joints) {
            c->joints.add(joint);
        }
    }
    c->controls.trackBehaviorInputs(fragment, resident, c->unit);
    c->controlRows.reserve(source.controlScatters.size());
    for (const MLSource::ControlScatter& record : source.controlScatters) {
        c->controlRows.push_back(static_cast<std::uint32_t>(c->controls.positions.size()));
        for (const auto control : record.outputs) {
            c->controls.add(control);
        }
    }
    return Status::Ok;
}

// The rows a consumer reads of one producer's outputs: a scatter its highest source row + 1, a Network or a
// WeightedSum every row, a Gather none - what a Gather names only places it in the derived order.
std::uint32_t rowsReadBy(std::uint32_t consumer, const MLSource& source) {
    const MLSource::Operation& op = source.operations[consumer];
    const std::uint32_t target = source.targets[consumer];
    ConstArrayView<std::uint32_t> sources{};
    if (op.type == dna3::MLOperationType::TransformScatter) {
        sources = source.transformScatters[target].sources;
    } else if (op.type == dna3::MLOperationType::ControlScatter) {
        sources = source.controlScatters[target].sources;
    } else {
        return (op.type == dna3::MLOperationType::Gather) ? 0u : ml::kEveryRow;
    }
    std::uint32_t rows = 0u;
    for (const std::uint32_t row : sources) {
        rows = std::max(rows, (row == ml::kEveryRow) ? ml::kEveryRow : row + 1u);
    }
    return rows;
}

// The operations of the unit's chunks: its own and the coarser units' they depend on, less every scatter
// that reads no row and every producer neither stored in Intermediate nor named by an active consumer that
// reads rows (the consumers are judged before it, in the reverse of the order; a producer of no width stays
// for the consumer that copies its zero rows).
void activeOperations(Compile* c, Vector<std::uint8_t>* active) {
    const MLSource& source = c->source;
    const Graph& graph = c->graph;
    active->assign(source.operations.size(), 1u);
    for (std::size_t k = graph.order.size(); k > 0ul; --k) {
        const std::uint32_t index = graph.order[k - 1ul];
        const dna3::MLOperationType type = source.operations[index].type;
        if ((type == dna3::MLOperationType::ControlScatter) || (type == dna3::MLOperationType::TransformScatter)) {
            if (rowsReadBy(index, source) == 0u) {
                (*active)[index] = 0u;
            }
            continue;
        }
        std::uint32_t rows = (c->writeWidths[index] != 0u) ? ml::kEveryRow : 0u;
        for (const std::uint32_t consumer : graph.consumers.of(index)) {
            if ((*active)[consumer] != 0u) {
                rows = std::max(rows, rowsReadBy(consumer, source));
            }
        }
        c->readRows[index] = std::min(rows, source.widthOf(index));
        if (rows == 0u) {
            (*active)[index] = 0u;
        }
    }
}

void claimWriter(std::uint32_t op, std::uint32_t* writer, Components* components) {
    if (*writer == kUnresolved) {
        *writer = op;
    } else {
        components->unite(op, *writer);
    }
}

// The unit's chunks, the same at every LOD it serves: one per item. An item is a weakly connected component
// of the dependency graph - an active operation with every operation it names, in the chunk or not -, merged
// where two write one slot and where a Gather reads a control a scatter of the unit writes: nothing one item
// computes or writes is read by another, so items run in any order, at once, and another unit's step between
// any two. The items go in the order their first operation runs, one that reads and writes nothing left out
// (no step to be); a chunk's operations are its item's in evaluation order.
void formChunks(ConstArrayView<std::uint8_t> active, Compile* c, MemoryResource* memRes) {
    const MLSource& source = c->source;
    const Graph& graph = c->graph;
    const auto numOperations = static_cast<std::uint32_t>(source.operations.size());
    const auto numJoints = static_cast<std::uint32_t>(c->joints.objects.size());
    const auto numControls = static_cast<std::uint32_t>(c->controls.objects.size());
    const ConstArrayView<JointAttribute> rotationAttributes = c->transformLayout.rotationAttributes();
    Components components{numOperations, memRes};
    Vector<std::uint32_t> controlWriter{numControls, kUnresolved, memRes};
    // Per (joint, attribute tag): the operation writing it; a rotation record claims the rig's whole
    // rotation family, the slots declareOperationPorts declares for it.
    Vector<std::uint32_t> transformWriter{numJoints * dna3::kNumJointAttributes, kUnresolved, memRes};
    for (std::uint32_t i = 0u; i < numOperations; ++i) {
        if (active[i] == 0u) {
            continue;
        }
        const MLSource::Operation& op = source.operations[i];
        for (const std::uint32_t producer : graph.producers.of(i)) {
            components.unite(i, producer);
        }
        if (op.type == dna3::MLOperationType::ControlScatter) {
            const MLSource::ControlScatter& record = source.controlScatters[source.targets[i]];
            const std::uint32_t first = c->controlRows[source.targets[i]];
            for (std::size_t r = 0ul; r < record.outputs.size(); ++r) {
                claimWriter(i, &controlWriter[c->controls.positions[first + r]], &components);
            }
        } else if (op.type == dna3::MLOperationType::TransformScatter) {
            const MLSource::TransformScatter& record = source.transformScatters[source.targets[i]];
            const Convention& convention = c->conventions[source.targets[i]];
            const std::uint32_t first = c->jointRows[source.targets[i]];
            for (std::size_t r = 0ul; r < record.joints.size(); ++r) {
                const JointAttribute attribute = record.attributes[r];
                std::uint32_t* writers = transformWriter.data() + c->joints.positions[first + r] * dna3::kNumJointAttributes;
                if (isRotationFamily(attribute) && !c->additiveEuler(i, attribute)) {
                    for (const JointAttribute rotation : rotationAttributes) {
                        claimWriter(i, writers + tagOf(rotation), &components);
                    }
                } else {
                    float factor = 1.0f;
                    claimWriter(i, writers + tagOf(landing(attribute, &convention, &factor)), &components);
                }
            }
        }
    }
    for (std::uint32_t i = 0u; i < numOperations; ++i) {
        const MLSource::Operation& op = source.operations[i];
        if ((active[i] == 0u) || (op.type != dna3::MLOperationType::Gather) || op.imported) {
            continue;
        }
        for (const auto input : source.gathers[source.targets[i]].inputs) {
            const std::uint16_t written = c->controls.positionOf(input);
            if ((written != kNoPosition) && (controlWriter[written] != kUnresolved)) {
                components.unite(i, controlWriter[written]);
                c->gathersWrittenControl = true;
            }
        }
    }
    Vector<std::uint32_t> componentOf{numOperations, kUnresolved, memRes};
    Vector<std::uint8_t> declaring{memRes};
    for (const std::uint32_t index : graph.order) {
        if (active[index] == 0u) {
            continue;
        }
        std::uint32_t& component = componentOf[components.rootOf(index)];
        if (component == kUnresolved) {
            component = static_cast<std::uint32_t>(declaring.size());
            declaring.push_back(0u);
        }
        const MLSource::Operation& op = source.operations[index];
        const std::uint32_t target = source.targets[index];
        bool declares = (op.regions.size() != 0ul) || (c->writeWidths[index] != 0u);
        if (op.type == dna3::MLOperationType::Gather) {
            declares = declares || (source.widthOf(index) != 0u);
        } else if (op.type == dna3::MLOperationType::ControlScatter) {
            declares = declares || (source.controlScatters[target].outputs.size() != 0ul);
        } else if (op.type == dna3::MLOperationType::TransformScatter) {
            declares = declares || (source.transformScatters[target].joints.size() != 0ul);
        }
        if (declares) {
            declaring[component] = 1u;
        }
    }
    // The declaring components numbered densely as the items, a chunk each.
    Vector<std::uint32_t> itemOf{declaring.size(), kUnresolved, memRes};
    std::uint32_t numItems = 0u;
    for (std::size_t k = 0ul; k < declaring.size(); ++k) {
        if (declaring[k] != 0u) {
            itemOf[k] = numItems++;
        }
    }
    c->chunkOperations.resize(numItems, Vector<std::uint32_t>{memRes});
    for (const std::uint32_t index : graph.order) {
        if (active[index] == 0u) {
            continue;
        }
        const std::uint32_t item = itemOf[componentOf[components.rootOf(index)]];
        if (item != kUnresolved) {
            c->chunkOperations[item].push_back(index);
        }
    }
}

// A Gather is folded into its one consumer when it is unmasked (a masked Gather zeroes its rows under
// its own weight, which no consumer reproduces), it is that consumer's only dependency, the consumer is
// a Network, which gathers the slots into its input half itself, one copy instead of two, it lists no null
// input, whose row no slot fills, and no
// ControlScatter writes a control it reads between the two in the derived order: the Network gathers where
// it runs, behind that write, and the Gather ahead of it; the Gather is then no operation of the chunk.
void markFusedGathers(Compile* c, MemoryResource* memRes) {
    const MLSource& source = c->source;
    Graph& graph = c->graph;
    const std::uint32_t numOperations = graph.producers.length();
    graph.fusedGather.assign(numOperations, 0u);
    // Per operation its place in the order and per written control the place of its latest writer so far.
    Vector<std::uint32_t> places{memRes};
    Vector<std::uint32_t> writtenAt{memRes};
    if (c->gathersWrittenControl) {
        places.resize(numOperations);
        writtenAt.assign(c->controls.objects.size(), 0u);
    }
    for (std::uint32_t place = 0u; place < numOperations; ++place) {
        const std::uint32_t consumer = graph.order[place];
        const dna3::MLOperationType type = source.operations[consumer].type;
        if (c->gathersWrittenControl) {
            places[consumer] = place;
            if (type == dna3::MLOperationType::ControlScatter) {
                const std::uint32_t target = source.targets[consumer];
                const std::uint32_t first = c->controlRows[target];
                for (std::size_t r = 0ul; r < source.controlScatters[target].outputs.size(); ++r) {
                    writtenAt[c->controls.positions[first + r]] = place;
                }
            }
        }
        const auto producers = graph.producers.of(consumer);
        if ((producers.size() != 1ul) || (type != dna3::MLOperationType::Network)) {
            continue;
        }
        const std::uint32_t gather = producers[0];
        const MLSource::Operation& op = source.operations[gather];
        if ((op.type != dna3::MLOperationType::Gather) || op.imported || (op.regions.size() != 0ul) ||
            (graph.numConsumersPerOperation[gather] != 1u)) {
            continue;
        }
        const ConstArrayView<PersistentId> inputs = source.gathers[source.targets[gather]].inputs;
        bool unfolded = (std::find(inputs.begin(), inputs.end(), PersistentId{}) != inputs.end());
        if (c->gathersWrittenControl) {
            for (const auto input : inputs) {
                const std::uint16_t position = c->controls.positionOf(input);
                unfolded = unfolded || ((position != kNoPosition) && (writtenAt[position] > places[gather]));
            }
        }
        graph.fusedGather[gather] = unfolded ? 0u : 1u;
    }
}

// The bounds between operations, which MLValidator, validating the Source ahead of the graph, cannot hold: they
// take the producers, the active operations and the folded gathers. Every producer of an active operation that
// bakes its dependencies is active (a scatter that reads no row is not, and holds no record for a dependency to
// index; a Gather bakes none), the rows a Network gathers or copies into its input half are its first layer's at
// most (one reading in place copies none), and a scatter reads its first dependency's rows and none past them.
// A Network fed fewer rows than its first layer reads is in bounds, those rows being its span's.
bool readsInBounds(const Compile& c, ConstArrayView<std::uint8_t> active) {
    const MLSource& source = c.source;
    for (std::uint32_t index = 0u; index < active.size(); ++index) {
        if (active[index] == 0u) {
            continue;
        }
        const MLSource::Operation& op = source.operations[index];
        const std::uint32_t target = source.targets[index];
        const auto producers = c.graph.producers.of(index);
        if (op.type != dna3::MLOperationType::Gather) {
            for (const std::uint32_t producer : producers) {
                if (active[producer] == 0u) {
                    return false;
                }
            }
        }
        if ((op.type == dna3::MLOperationType::Network) && !c.readsInPlace(index)) {
            std::uint64_t rows = 0u;
            for (const std::uint32_t producer : producers) {
                rows += source.widthOf(producer);
            }
            const std::uint32_t inputs = source.layersOf(target)[0].inputs;
            if (rows > inputs) {
                return false;
            }
        } else if ((op.type == dna3::MLOperationType::ControlScatter) || (op.type == dna3::MLOperationType::TransformScatter)) {
            if (producers.size() == 0ul) {
                return false;
            }
            const std::uint32_t width = source.widthOf(producers[0]);
            const ConstArrayView<std::uint32_t> sources = (op.type == dna3::MLOperationType::ControlScatter)
                                                              ? source.controlScatters[target].sources
                                                              : source.transformScatters[target].sources;
            for (const std::uint32_t row : sources) {
                if (row >= width) {
                    return false;
                }
            }
        }
    }
    return true;
}

// One chunk's ports and the positions of its writes: per joint its written attributes as bits by tag
// and its first slot in the chunk's Transform port, where its attributes follow in tag order, per
// control its position in the Control port, and per operation its first slot in the chunk's
// Intermediate read port (`importFirst`, an import's producer rows) and write port (`writeFirst`, its
// own rows there). A stamp names the chunk that last touched an entry, so no table is reset
// between chunks.
struct OperationPorts {
    PortObjects inputs;                     // the chunk's gathered controls, in declaration order
    PortObjects regions;                    // the chunk's mask regions, in declaration order
    Vector<std::uint32_t> jointStamp;       // per joint: the chunk that last touched it, 0 none          [1 1 0]
    Vector<std::uint32_t> jointBits;        // per joint: its written attributes, a bit per tag            [0b1110]
    Vector<std::uint32_t> jointBase;        // per joint: its first slot in the chunk's Transform port     [0 3 6]
    Vector<Slot> jointSlot;                 // per joint: its first slot in Transform                      [10 0 20]
    Vector<std::uint32_t> touched;          // the joints this chunk writes, by rising `jointSlot`          [1 0]
    Vector<std::uint32_t> controlStamp;     // per control: the chunk that last touched it, 0 none        [1 0]
    Vector<std::uint32_t> controlPosition;  // per control: its position in the chunk's Control port       [0 1]
    Vector<PersistentId> portJoints;        // the Transform port's joints, one entry per attribute
    Vector<JointAttribute> portAttributes;  // the Transform port's attributes, beside `portJoints`
    Vector<PersistentId> portControls;      // the Control write port's controls
    Vector<PersistentId> importIds;         // the Intermediate read port's producers, in declaration order
    Vector<std::uint32_t> importFirst;      // per operation: its import's first slot in that port          [0 4]
    Vector<PersistentId> writeIds;          // the Intermediate write port's operations, in declaration order
    Vector<std::uint32_t> writeFirst;       // per operation: its first slot in that port                   [0 4]
    SlotList inputSlots;                    // the resolved ports, one slot per declared object or attribute
    SlotList regionSlots;                   //
    SlotList outputSlots;                   //
    SlotList transformSlots;                //
    SlotList importSlots;                   //
    SlotList intermediateSlots;             //

    OperationPorts(const Fragment& fragment, const ResidentUnits& resident, const Compile& c, MemoryResource* memRes) :
        inputs{memRes},
        regions{memRes},
        jointStamp{c.joints.objects.size(), 0u, memRes},
        jointBits{c.joints.objects.size(), 0u, memRes},
        jointBase{c.joints.objects.size(), 0u, memRes},
        jointSlot{c.joints.objects.size(), kInvalidSlot, memRes},
        touched{memRes},
        controlStamp{c.controls.objects.size(), 0u, memRes},
        controlPosition{c.controls.objects.size(), 0u, memRes},
        portJoints{memRes},
        portAttributes{memRes},
        portControls{memRes},
        importIds{memRes},
        importFirst{c.source.operations.size(), 0u, memRes},
        writeIds{memRes},
        writeFirst{c.source.operations.size(), 0u, memRes} {
        // The behavior-input tables `indexWrites` tracked for the control scatters.
        inputs.track(c.controls.tables);
        regions.track(fragment, resident, dna3::objects::MeshRegion, c.unit);
    }

    std::uint32_t positionOf(std::uint32_t joint, JointAttribute attribute) const {
        return jointBase[joint] + numSetBits(jointBits[joint] & ((1u << tagOf(attribute)) - 1u));
    }
};

// The chunk's reads (its gathers' controls, the coarser units' operations its imports read from
// Intermediate, its masks) and writes (its scatters' controls and attributes, its operations'
// Intermediate rows) declared through the Ports and resolved to slots, `operations` the chunk's. A
// transform scatter composes onto its attributes and takes nothing from what they hold, so they are
// no read.
Result declareOperationPorts(Ports* ports,
                             std::uint32_t chunk,
                             ConstArrayView<std::uint32_t> operations,
                             const Compile* c,
                             OperationPorts* p) {
    const MLSource& source = c->source;
    const auto stamp = chunk + 1u;
    const std::uint32_t rotationBits = ((1u << c->transformLayout.rotationSpan) - 1u)
                                       << tagOf(c->transformLayout.rotationAttributes()[0]);
    p->inputs.clear();
    p->regions.clear();
    p->touched.clear();
    p->portJoints.clear();
    p->portAttributes.clear();
    p->portControls.clear();
    p->importIds.clear();
    p->writeIds.clear();
    std::uint32_t imported = 0u;
    std::uint32_t written = 0u;
    for (const std::uint32_t index : operations) {
        const MLSource::Operation& op = source.operations[index];
        const std::uint32_t target = source.targets[index];
        for (const auto region : op.regions) {
            p->regions.add(region);
        }
        if (c->writeWidths[index] != 0u) {
            p->writeFirst[index] = written;
            written += c->writeWidths[index];
            p->writeIds.push_back(op.id);
        }
        if (op.imported) {
            p->importFirst[index] = imported;
            imported += source.imports[target].span;
            p->importIds.push_back(op.id);
        } else if (op.type == dna3::MLOperationType::Gather) {
            // A null input names no control.
            for (const auto input : source.gathers[target].inputs) {
                if (input != PersistentId{}) {
                    p->inputs.add(input);
                }
            }
        } else if (op.type == dna3::MLOperationType::ControlScatter) {
            const MLSource::ControlScatter& record = source.controlScatters[target];
            const std::uint32_t first = c->controlRows[target];
            for (std::size_t r = 0ul; r < record.outputs.size(); ++r) {
                const std::uint32_t control = c->controls.positions[first + r];
                if (p->controlStamp[control] == stamp) {
                    continue;
                }
                p->controlStamp[control] = stamp;
                p->controlPosition[control] = static_cast<std::uint32_t>(p->portControls.size());
                p->portControls.push_back(c->controls.objects[control]);
            }
        } else if (op.type == dna3::MLOperationType::TransformScatter) {
            const MLSource::TransformScatter& record = source.transformScatters[target];
            const Convention& convention = c->conventions[target];
            const std::uint32_t first = c->jointRows[target];
            for (std::size_t r = 0ul; r < record.joints.size(); ++r) {
                const JointAttribute attribute = record.attributes[r];
                const std::uint32_t joint = c->joints.positions[first + r];
                if (p->jointStamp[joint] != stamp) {
                    p->jointStamp[joint] = stamp;
                    p->jointBits[joint] = 0u;
                    p->jointSlot[joint] = ports->slotOf(AddressSpace::Transform, c->joints.objects[joint]);
                    p->touched.push_back(joint);
                }
                if (isRotationFamily(attribute) && !c->additiveEuler(index, attribute)) {
                    p->jointBits[joint] |= rotationBits;
                } else {
                    float factor = 1.0f;
                    p->jointBits[joint] |= 1u << tagOf(landing(attribute, &convention, &factor));
                }
            }
        }
    }
    // A joint's attributes follow in tag order, which is their slot order: the port lists its slots rising, as a
    // restore declares them from the compiled unit, which keeps slots and not the order the scatters reach them in.
    // A joint the reservation does not hold (kInvalidSlot) sorts last, to be refused by the declaration.
    std::sort(p->touched.begin(), p->touched.end(), [p](std::uint32_t a, std::uint32_t b) {
        return (p->jointSlot[a] < p->jointSlot[b]) || ((p->jointSlot[a] == p->jointSlot[b]) && (a < b));
    });
    for (const std::uint32_t joint : p->touched) {
        p->jointBase[joint] = static_cast<std::uint32_t>(p->portJoints.size());
        for (std::uint8_t tag = 1u; tag < dna3::kNumJointAttributes; ++tag) {
            if ((p->jointBits[joint] & (1u << tag)) != 0u) {
                p->portJoints.push_back(c->joints.objects[joint]);
                p->portAttributes.push_back(static_cast<JointAttribute>(tag));
            }
        }
    }
    Result declared = Status::Ok;
    if (declared && !p->inputs.objects.empty()) {
        declared = ports->read(chunk, AddressSpace::Control, ConstArrayView<PersistentId>{p->inputs.objects});
    }
    if (declared && !p->importIds.empty()) {
        declared = ports->read(chunk, AddressSpace::Intermediate, ConstArrayView<PersistentId>{p->importIds});
    }
    if (declared && !p->writeIds.empty()) {
        declared = ports->write(chunk, AddressSpace::Intermediate, ConstArrayView<PersistentId>{p->writeIds});
    }
    if (declared && !p->regions.objects.empty()) {
        declared = ports->read(chunk, AddressSpace::Mask, ConstArrayView<PersistentId>{p->regions.objects});
    }
    if (declared && !p->portControls.empty()) {
        declared = ports->write(chunk, AddressSpace::Control, ConstArrayView<PersistentId>{p->portControls});
    }
    if (declared && !p->portJoints.empty()) {
        declared = ports->write(chunk,
                                AddressSpace::Transform,
                                ConstArrayView<PersistentId>{p->portJoints},
                                ConstArrayView<JointAttribute>{p->portAttributes},
                                after<modules::Joints, modules::Twist, modules::Swing>());
    }
    if (!declared) {
        return declared;
    }
    p->inputSlots = ports->readSlots(chunk, AddressSpace::Control);
    p->regionSlots = ports->readSlots(chunk, AddressSpace::Mask);
    p->outputSlots = ports->writeSlots(chunk, AddressSpace::Control);
    p->transformSlots = ports->writeSlots(chunk, AddressSpace::Transform);
    p->importSlots = ports->readSlots(chunk, AddressSpace::Intermediate);
    p->intermediateSlots = ports->writeSlots(chunk, AddressSpace::Intermediate);
    // An object's slots are its width at its unit's reserve; the Source's widths are the same records'.
    if ((p->importSlots.length() != imported) || (p->intermediateSlots.length() != written)) {
        return Status::ModuleRefused;
    }
    // Each import's rows start at its object's first slot: with the sum above, its kept width is its span's, so a width
    // restored while its object held no span is held to that span here.
    for (const std::uint32_t index : operations) {
        const MLSource::Operation& op = source.operations[index];
        if (op.imported && (source.imports[source.targets[index]].span != 0u) &&
            (ports->slotOf(AddressSpace::Intermediate, op.id) != p->importSlots[p->importFirst[index]])) {
            return Status::ModuleRefused;
        }
    }
    return Status::Ok;
}

// Whether two transform scatter records convert their rotations alike: `conventionOf`'s rotation fields are
// a function of the record's coordinate system, sequence, signs and rotation measure against the rig's.
// Judged on the records, whatever their rows: two scatters of quaternion records alone, which read neither
// sequence, signs nor measure, are flushed apart where those differ.
bool sameConvention(const Compile* c, std::uint32_t targetA, std::uint32_t targetB) {
    const MLSource::TransformScatter& a = c->source.transformScatters[targetA];
    const MLSource::TransformScatter& b = c->source.transformScatters[targetB];
    return (a.coordinateSystem == b.coordinateSystem) && (a.rotationSequence == b.rotationSequence) &&
           (a.rotationSigns == b.rotationSigns) && (c->conventions[targetA].degrees == c->conventions[targetB].degrees);
}

// The one-lane path's held rotation groups simulated over the scatters of a LOD's chunks in order, for
// the flag `MLTransformScatter::flushBefore`: `stamp[joint] == epoch` while a group of the joint has been
// held since the last flagged scatter, `target` the record whose convention the held groups are under. A
// span of chunks holds no more than the simulation at any scatter, so the flags serve every span.
struct HeldRotations {
    Vector<std::uint32_t> stamp;  // per joint: the epoch it was last held in                           [1 1 0]
    std::uint32_t epoch;          // advanced by every flagged scatter                                  [1]
    std::uint32_t target;         // the record of the held convention, kUnresolved when none is held   [2]

    HeldRotations(std::size_t joints, MemoryResource* memRes) :
        stamp{joints, 0u, memRes},
        epoch{1u},
        target{kUnresolved} {
    }
};

// The transform scatter's rows and rotation groups onto the chunk's Transform slots.
void bakeTransformScatter(std::uint32_t index,
                          const Compile* c,
                          const OperationPorts* p,
                          MLTableVectors* tables,
                          std::uint32_t* scatterStamp,
                          Vector<std::uint32_t>* groupStamp,
                          Vector<std::uint32_t>* groupAt,
                          HeldRotations* held) {
    const MLSource& source = c->source;
    const std::uint32_t target = source.targets[index];
    const MLSource::TransformScatter& record = source.transformScatters[target];
    const Convention& convention = c->conventions[target];
    const std::uint32_t first = c->jointRows[target];
    MLTransformScatter scatter = ml::zeroed<MLTransformScatter>();
    scatter.additive = static_cast<std::uint32_t>(tables->additiveRows.size());
    scatter.rotations = static_cast<std::uint32_t>(tables->rotationGroups.size());
    if (held->target != kUnresolved) {
        bool flush = !sameConvention(c, held->target, target);
        for (std::size_t r = 0ul; !flush && (r < record.joints.size()); ++r) {
            flush = isRotationFamily(record.attributes[r]) && (held->stamp[c->joints.positions[first + r]] == held->epoch);
        }
        if (flush) {
            scatter.flushBefore = true;
            ++held->epoch;
            held->target = kUnresolved;
        }
    }
    scatter.convert = convention.convert;
    scatter.remap = convention.remap;
    ml::setConvention(convention.basisMap, convention.changeOfBasis, record.rotationSequence, record.rotationSigns, &scatter);
    scatter.degrees = convention.degrees;
    ++*scatterStamp;
    for (std::size_t r = 0ul; r < record.joints.size(); ++r) {
        const JointAttribute attribute = record.attributes[r];
        const std::uint32_t joint = c->joints.positions[first + r];
        if (isRotationFamily(attribute) && !c->additiveEuler(index, attribute)) {
            const bool quaternion = isQuaternionFamily(attribute);
            const auto component = static_cast<std::uint8_t>(
                tagOf(attribute) - tagOf(quaternion ? JointAttribute::QuaternionX : JointAttribute::EulerX));
            if ((*groupStamp)[joint] != *scatterStamp) {
                (*groupStamp)[joint] = *scatterStamp;
                (*groupAt)[joint] = static_cast<std::uint32_t>(tables->rotationGroups.size());
                MLRotationGroup group = ml::zeroed<MLRotationGroup>();
                group.slot = p->transformSlots[p->positionOf(joint, c->transformLayout.rotationAttributes()[0])];
                std::fill(std::begin(group.sources), std::end(group.sources), -1);
                group.quaternion = quaternion;
                tables->rotationGroups.push_back(group);
            }
            tables->rotationGroups[(*groupAt)[joint]].sources[component] = static_cast<std::int32_t>(record.sources[r]);
            held->stamp[joint] = held->epoch;
            held->target = target;
        } else {
            float factor = 1.0f;
            const JointAttribute rigAttribute = landing(attribute, &convention, &factor);
            MLAdditiveRow row = ml::zeroed<MLAdditiveRow>();
            row.slot = p->transformSlots[p->positionOf(joint, rigAttribute)];
            row.source = record.sources[r];
            row.factor = factor;
            tables->additiveRows.push_back(row);
        }
    }
    scatter.numAdditives = static_cast<std::uint32_t>(tables->additiveRows.size()) - scatter.additive;
    scatter.numRotations = static_cast<std::uint32_t>(tables->rotationGroups.size()) - scatter.rotations;
    const auto groups = tables->rotationGroups.begin() + static_cast<std::ptrdiff_t>(scatter.rotations);
    const auto eulers = std::stable_partition(groups, tables->rotationGroups.end(), [](const MLRotationGroup& group) {
        return group.quaternion;
    });
    scatter.numQuaternions = static_cast<std::uint32_t>(eulers - groups);
    tables->transformScatters.push_back(scatter);
}

// The Intermediate rows the operation writes, its output storage.
void bakeWrite(std::uint32_t index, const Compile* c, const OperationPorts* p, MLOperation* record) {
    const std::uint32_t width = c->writeWidths[index];
    record->write = kInvalidSlot;
    if (width == 0u) {
        return;
    }
    record->write = p->intermediateSlots[p->writeFirst[index]];
    record->numWrites = width;
}

// The records of an unfolded Gather, appended to the unit's; returns how many. Its slots stand at `head.first`, one
// per row. `head` gathers the named inputs ahead of the first null into its span. Behind it stands a record for
// each stretch of the rows left: of named inputs a Gather of those rows alone, under the head's masks; of nulls a
// WeightedSum of no term, the rows it clears.
std::uint32_t bakeGather(MLOperation head, MLTableVectors* tables) {
    const auto headAt = static_cast<std::uint32_t>(tables->operations.size());
    const std::uint32_t rows = head.width;
    const auto isNull = [tables, &head](std::uint32_t row) { return tables->gatherSlots[head.first + row] == kInvalidSlot; };
    std::uint32_t end = 0u;
    while ((end < rows) && !isNull(end)) {
        ++end;
    }
    head.numRows = end;
    tables->operations.push_back(head);
    for (std::uint32_t begin = end; begin < rows; begin = end) {
        const bool cleared = isNull(begin);
        while ((end < rows) && (isNull(end) == cleared)) {
            ++end;
        }
        MLOperation later = ml::zeroed<MLOperation>();
        later.kind = cleared ? dna3::MLOperationType::WeightedSum : dna3::MLOperationType::Gather;
        later.write = kInvalidSlot;
        later.width = end - begin;
        if (!cleared) {
            later.first = head.first + begin;
            later.numRows = later.width;
            later.masks = head.masks;
            later.numMasks = head.numMasks;
        }
        tables->operations.push_back(later);
    }
    return static_cast<std::uint32_t>(tables->operations.size()) - headAt;
}

// The chunk's operations onto the unit's records, each with its slots, rows and span; an import it reads
// onto the record the unit holds for it (`operationAt`, set by the compile). The spans are packed into
// rows of the chunk's own, from row 0 of the work buffer, the head of the caller's pool buffer; `bufferSize` raised to
// them.
void bakeChunk(ConstArrayView<std::uint32_t> operations,
               const Compile* c,
               const OperationPorts* p,
               const MLKernels* kernels,
               Vector<std::uint32_t>* operationAt,
               HeldRotations* held,
               MLTableVectors* tables,
               std::uint32_t* bufferSize,
               MemoryResource* memRes) {
    const MLSource& source = c->source;
    const Graph& graph = c->graph;
    std::size_t inputCursor = 0ul;
    std::size_t regionCursor = 0ul;
    std::uint32_t scatterStamp = 0u;
    Vector<std::uint32_t> groupStamp{c->joints.objects.size(), 0u, memRes};
    Vector<std::uint32_t> groupAt{c->joints.objects.size(), 0u, memRes};
    // A folded Gather's slots in `gatherSlots`, by its index in the Source.
    Vector<std::uint32_t> fusedFirst{source.operations.size(), 0u, memRes};
    Vector<std::uint32_t> spanSizes{memRes};
    // The clearing records, by their index in `operations`, each holding its row in its Network's span.
    Vector<std::uint32_t> clears{memRes};
    MLChunk baked{static_cast<std::uint32_t>(tables->operations.size()), 0u};
    for (const std::uint32_t index : operations) {
        const MLSource::Operation& op = source.operations[index];
        const std::uint32_t target = source.targets[index];
        if (op.imported) {
            MLOperation& importedOperation = tables->operations[(*operationAt)[index]];
            importedOperation.write = (importedOperation.numWrites == 0u) ? kInvalidSlot : p->importSlots[p->importFirst[index]];
            continue;
        }
        if (op.type == dna3::MLOperationType::Gather) {
            const std::uint32_t rows = source.widthOf(index);
            const auto first = static_cast<std::uint32_t>(tables->gatherSlots.size());
            for (const auto input : source.gathers[target].inputs) {
                tables->gatherSlots.push_back((input == PersistentId{}) ? kInvalidSlot
                                                                        : p->inputSlots[p->inputs.positions[inputCursor++]]);
            }
            if (graph.fusedGather[index] != 0u) {
                fusedFirst[index] = first;
                continue;
            }
            MLOperation gather = ml::zeroed<MLOperation>();
            gather.kind = dna3::MLOperationType::Gather;
            gather.write = kInvalidSlot;
            gather.first = first;
            gather.width = rows;
            gather.masks = static_cast<std::uint32_t>(tables->maskSlots.size());
            gather.numMasks = static_cast<std::uint32_t>(op.regions.size());
            for (std::size_t r = 0ul; r < op.regions.size(); ++r) {
                tables->maskSlots.push_back(p->regionSlots[p->regions.positions[regionCursor++]]);
            }
            gather.dependencies = static_cast<std::uint32_t>(tables->dependencySpans.size());
            (*operationAt)[index] = static_cast<std::uint32_t>(tables->operations.size());
            const std::uint32_t records = bakeGather(gather, tables);
            spanSizes.push_back(roundUp(gather.width, kSpanAlignment));
            spanSizes.resize(spanSizes.size() + records - 1u, 0u);
            baked.numOperations += records;
            continue;
        }
        MLOperation record = ml::zeroed<MLOperation>();
        record.kind = op.type;
        record.masks = static_cast<std::uint32_t>(tables->maskSlots.size());
        record.numMasks = static_cast<std::uint32_t>(op.regions.size());
        for (std::size_t r = 0ul; r < op.regions.size(); ++r) {
            tables->maskSlots.push_back(p->regionSlots[p->regions.positions[regionCursor++]]);
        }
        record.dependencies = static_cast<std::uint32_t>(tables->dependencySpans.size());
        const auto producers = graph.producers.of(index);
        const std::uint32_t fused = graph.fusedGatherOf(index);
        if (fused != kUnresolved) {
            record.inputSlots = fusedFirst[fused];
            record.numInputs = source.widthOf(fused);
        } else {
            record.numDependencies = static_cast<std::uint32_t>(producers.size());
            for (const std::uint32_t producer : producers) {
                tables->dependencySpans.push_back((*operationAt)[producer]);
            }
        }
        std::uint32_t floats = 0u;
        MLOperation clear = ml::zeroed<MLOperation>();
        if (op.type == dna3::MLOperationType::Network) {
            record.first = static_cast<std::uint32_t>(tables->networks.size());
            MLNetwork network{};
            packNetwork(source.layersOf(target), kernels, tables, &network);
            tables->networks.push_back(network);
            record.width = c->readRows[index];
            record.inPlace = c->readsInPlace(index);
            floats = 2u * network.half;
            const std::uint32_t unfed = unfedRows(record, *tables);
            if (unfed != 0u) {
                clear.kind = dna3::MLOperationType::WeightedSum;
                clear.write = kInvalidSlot;
                clear.buffer = network.inputOffset + network.inputs - unfed;
                clear.width = unfed;
            }
        } else if (op.type == dna3::MLOperationType::WeightedSum) {
            const auto& sum = source.weightedSums[target];
            record.first = static_cast<std::uint32_t>(tables->sumWeights.size());
            for (std::size_t k = 0ul; k < op.dependencies.size(); ++k) {
                if (op.dependencies[k] != PersistentId{}) {
                    tables->sumWeights.push_back(sum.weights[k]);
                }
            }
            record.numRows = static_cast<std::uint32_t>(tables->sumWeights.size()) - record.first;
            record.width = sum.numOutputs;
            floats = record.width;
        } else if (op.type == dna3::MLOperationType::ControlScatter) {
            const auto& scatter = source.controlScatters[target];
            const std::uint32_t first = c->controlRows[target];
            record.first = static_cast<std::uint32_t>(tables->controlRows.size());
            for (std::size_t r = 0ul; r < scatter.outputs.size(); ++r) {
                MLControlRow row = ml::zeroed<MLControlRow>();
                row.slot = p->outputSlots[p->controlPosition[c->controls.positions[first + r]]];
                row.source = scatter.sources[r];
                row.defaultValue = scatter.defaults[r];
                tables->controlRows.push_back(row);
            }
            record.numRows = static_cast<std::uint32_t>(tables->controlRows.size()) - record.first;
        } else {
            record.first = static_cast<std::uint32_t>(tables->transformScatters.size());
            bakeTransformScatter(index, c, p, tables, &scatterStamp, &groupStamp, &groupAt, held);
        }
        bakeWrite(index, c, p, &record);
        if (clear.width != 0u) {
            clears.push_back(static_cast<std::uint32_t>(tables->operations.size()));
            tables->operations.push_back(clear);
            spanSizes.push_back(0u);
            ++baked.numOperations;
        }
        spanSizes.push_back(roundUp(floats, kSpanAlignment));
        (*operationAt)[index] = static_cast<std::uint32_t>(tables->operations.size());
        tables->operations.push_back(record);
        ++baked.numOperations;
    }
    const std::uint32_t rows = packSpans(ArrayView<MLOperation>{tables->operations},
                                         ConstArrayView<std::uint32_t>{tables->dependencySpans},
                                         baked.first,
                                         ConstArrayView<std::uint32_t>{spanSizes},
                                         memRes);
    for (std::uint32_t index = baked.first; index < baked.first + baked.numOperations; ++index) {
        const MLOperation& head = tables->operations[index];
        std::uint32_t row = head.numRows;
        for (std::uint32_t behind = laterRecords(&head); behind > 0u; --behind) {
            MLOperation& later = tables->operations[++index];
            later.buffer = head.buffer + row;
            row += later.width;
        }
    }
    // A clearing record stands ahead of its Network, where the walk above, from a head to the records behind it, does
    // not place it: its rows are placed by a walk of their own.
    for (const std::uint32_t at : clears) {
        tables->operations[at].buffer += tables->operations[at + 1u].buffer;
    }
    *bufferSize = std::max(*bufferSize, rows);
    tables->chunks.push_back(baked);
}

}  // namespace

MLComputeModule::MLComputeModule(const Configuration& config) :
    features{featuresOf(config.cpu)},
    laneWidths{laneWidthsOf(features)},
    prefetch{config.cpu.prefetch},
    transformLayout{config} {
}

ComputeUnit* MLComputeModule::createUnit(MemoryResource* memRes) const {
    return PolyAllocator<MLComputeUnit>{memRes}.newObject(memRes);
}

void MLComputeModule::destroyUnit(ComputeUnit* unit, MemoryResource* memRes) const {
    PolyAllocator<MLComputeUnit>{memRes}.deleteObject(static_cast<MLComputeUnit*>(unit));
}

ComputeState* MLComputeModule::createState(const ComputeUnit* unit,
                                           Lane numLanes,
                                           std::uint32_t numThreads,
                                           MemoryResource* memRes) const {
    return PolyAllocator<MLComputeState>{memRes}.newObject(*static_cast<const MLComputeUnit*>(unit),
                                                           numLanes,
                                                           numThreads,
                                                           memRes);
}

void MLComputeModule::destroyState(ComputeState* state, MemoryResource* memRes) const {
    PolyAllocator<MLComputeState>{memRes}.deleteObject(static_cast<MLComputeState*>(state));
}

ModuleMetadata MLComputeModule::metadata() const {
    static constexpr UnitType kUnitTypes[] = {dna3::units::mlOperationIdTable};
    return ModuleMetadata{ConstArrayView<UnitType>{kUnitTypes, 1ul},
                          units::compiledML,
                          2u,
                          0u,
                          ConstArrayView<UnitType>{},
                          UnitType{}};
}

CompilationStatus MLComputeModule::validate(const Configuration& stated, const CompiledModuleMetadata& listed) const {
    const ModuleMetadata own = metadata();
    return impl::compiledModuleStatus(own, impl::ModuleReading{own.blockLayout, 0u, stated.cpu.floatingPointType, true}, listed);
}

namespace {

// The kept block of the entries of `produced` that `marks`, parallel to them, holds, with their lists, into `filtered`.
void copyKept(const MLOperationUnit& produced, ConstArrayView<std::uint8_t> marks, MLOperationUnit* filtered) {
    std::size_t entry = 0ul;
    const PersistentId* listed = produced.lists.data();
    PersistentId* copied = filtered->lists.data();
    for (std::size_t e = 0ul; e < produced.operations.size(); ++e) {
        const MLOperationLists& op = produced.operations[e];
        const std::uint64_t numIds = MLOperationUnit::numIdsOf(op.type, op.width, op.numRegions);
        if (marks[e] != 0u) {
            filtered->operations[entry++] = op;
            copied = std::copy(listed, listed + numIds, copied);
        }
        listed += numIds;
    }
}

// `source`'s tables with the kept entries `marks`, parallel to `source.produced.operations`, holds alone, in a block of
// `filtered`'s, where `marks` leaves one out; nothing held where it leaves none. False, nothing held, where the block
// refuses.
bool filterKept(const MLComputeUnit& source, ConstArrayView<std::uint8_t> marks, UnitTables<MLCompiledTables>* filtered) {
    if (std::all_of(marks.begin(), marks.end(), [](std::uint8_t mark) { return mark != 0u; })) {
        return true;
    }
    MLCompiledTables::Lengths lengths{};
    std::memcpy(&lengths, source.block.data(), sizeof(lengths));
    PlacedArray from[impl::kMostCompiledArrays];
    BlockLayout sourceLayout{nullptr,
                             sizeof(lengths),
                             source.block.size(),
                             ArrayView<PlacedArray>{from, impl::kMostCompiledArrays}};
    MLCompiledTables::layOut(lengths, &sourceLayout);
    std::uint64_t numIds = 0u;
    for (std::size_t e = 0ul; e < marks.size(); ++e) {
        const MLOperationLists& op = source.produced.operations[e];
        numIds += (marks[e] != 0u) ? MLOperationUnit::numIdsOf(op.type, op.width, op.numRegions) : 0u;
    }
    lengths.produced = MLOperationUnit::Lengths{static_cast<std::uint32_t>(std::count(marks.begin(), marks.end(), 1u)),
                                                static_cast<std::uint32_t>(numIds)};
    if (!filtered->allocate(source.memRes, lengths, BlockFill::Written)) {
        return false;
    }
    PlacedArray to[impl::kMostCompiledArrays];
    BlockLayout layout{nullptr, sizeof(lengths), filtered->block.size(), ArrayView<PlacedArray>{to, impl::kMostCompiledArrays}};
    MLCompiledTables::layOut(lengths, &layout);
    // The kept entries' arrays, the only ones shorter in `filtered`, take a prefix here that copyKept writes over whole.
    for (std::size_t i = 0u; i < sourceLayout.placed(); ++i) {
        std::memcpy(filtered->block.data() + to[i].offset,
                    source.block.data() + from[i].offset,
                    std::min(from[i].length, to[i].length) * from[i].elementSize);
    }
    copyKept(source.produced, marks, &filtered->produced);
    return true;
}

// Whether `ports` configure as many chunks as `source` holds, each at `span`.
bool dumpsWhole(const MLComputeUnit& source, const Ports& ports, LODRange span) {
    bool whole = (ports.chunks() == source.chunks.size());
    for (std::uint32_t chunk = 0u; whole && (chunk < ports.chunks()); ++chunk) {
        const LODRange lods = ports.configuration(chunk).lods;
        whole = (lods.first == span.first) && (lods.end == span.end);
    }
    return whole;
}

}  // namespace

Result MLComputeModule::dump(const ComputeUnit* unit, const Ports& ports, Fragment* fragment, n2io::UnitId unitId) const {
    if (fragment == nullptr) {
        return Status::NullArgument;
    }
    const auto& source = *static_cast<const MLComputeUnit*>(unit);
    const Fragment* compiledFrom = PortsAccess::source(ports);
    if (compiledFrom == nullptr) {
        return Result{Status::ModuleRefused, dna3::units::mlOperationIdTable};
    }
    // Read from the fragment the rig compiled from, ahead of any write: `fragment` may be a twin holding no source unit.
    const Vector<std::uint8_t> marks = source.produced.finerNamedGathers(*compiledFrom, unitId, source.memRes);
    UnitTables<MLCompiledTables> filtered;
    if (!filterKept(source, ConstArrayView<std::uint8_t>{marks}, &filtered)) {
        return Result{Status::ModuleRefused, dna3::units::mlOperationIdTable};
    }
    const UnitTables<MLCompiledTables>& written =
        (filtered.block.data() != nullptr) ? filtered : static_cast<const UnitTables<MLCompiledTables>&>(source);
    // Every chunk states the span the unit's chunk states: restore declares it again from that.
    const LODRange span = spanOf(setAt(lodSetsOf(*fragment), unitId));
    const bool whole = (source.unit == unitId) && dumpsWhole(source, ports, span);
    format::CompiledMLUnit* dumped = whole ? impl::dumpCompiledTables<format::CompiledMLUnit>(dna3::ext::image(fragment),
                                                                                              unitId,
                                                                                              written,
                                                                                              ports,
                                                                                              {},
                                                                                              source.kernels.valueType,
                                                                                              source.memRes)
                                           : nullptr;
    filtered.release(source.memRes);
    if (dumped == nullptr) {
        return Result{Status::ModuleRefused, dna3::units::mlOperationIdTable};
    }
    dumped->keeps = source.keeps ? 1u : 0u;
    dumped->tailPadding = 0u;
    return Status::Ok;
}

namespace {

// The lists of one chunk's declaration, a bit each in `SlotMarks::marks`.
enum class DeclaredList : std::uint8_t {
    Gathered = 1u,
    Masks = 2u,
    Controls = 4u,
    Transforms = 8u
};

// Per slot the lists of the chunk being declared that hold it, one entry a slot up to the highest the restored unit
// names: every entry zero between two chunks.
struct SlotMarks {
    Vector<std::uint8_t> marks;

    // `slot` appended to `slots`, the list `list` marks, where that list holds it not yet; false, and nothing appended,
    // where it names no slot: a compile hands it none such, every gathered slot it reads standing ahead of a null input.
    bool addOnce(Slot slot, DeclaredList list, Vector<Slot>* slots) {
        if (slot == kInvalidSlot) {
            return false;
        }
        const auto bit = static_cast<std::uint8_t>(list);
        if ((marks[slot] & bit) == 0u) {
            marks[slot] = static_cast<std::uint8_t>(marks[slot] | bit);
            slots->push_back(slot);
        }
        return true;
    }

    void clear(const Vector<Slot>& slots) {
        for (const Slot slot : slots) {
            marks[slot] = 0u;
        }
    }
};

// One entry past the highest slot `unit`'s gathers, masks and scatters name, kInvalidSlot aside. Precondition:
// ml::bounded holds.
std::size_t markedLength(const MLComputeUnit& unit, std::uint32_t rotationSpan) {
    std::size_t length = 0ul;
    const auto reach = [&length](Slot slot, std::uint32_t span) {
        if (slot != kInvalidSlot) {
            length = std::max(length, std::size_t{slot} + span);
        }
    };
    for (const Slot slot : unit.maskSlots) {
        reach(slot, 1u);
    }
    for (const Slot slot : unit.gatherSlots) {
        reach(slot, 1u);
    }
    for (const MLControlRow& row : unit.controlRows) {
        reach(row.slot, 1u);
    }
    for (const MLAdditiveRow& row : unit.additiveRows) {
        reach(row.slot, 1u);
    }
    for (const MLRotationGroup& group : unit.rotationGroups) {
        reach(group.slot, rotationSpan);
    }
    return length;
}

// The slots `chunk` of the restored `unit` reads and writes, declared by slot through `ports` in the order
// declareOperationPorts declares a compile's: the Control slots its gathers read, the Intermediate rows of the imports it
// reads, its own Intermediate rows, its masks, the controls and the Transform attributes it writes. Each list holds a
// slot once, a chunk's gathered and mask slots in the order its records name them, its imports in record order, its
// Transform slots rising; a rotation group's slot is the first of `rotationSpan`. `slotMarks` is as long as markedLength
// tells, every entry zero, and is left so. Precondition: ml::bounded holds.
Result declareRestoredChunk(Ports* ports,
                            std::uint32_t chunk,
                            const MLComputeUnit& unit,
                            std::uint32_t rotationSpan,
                            SlotMarks* slotMarks,
                            MemoryResource* memRes) {
    const MLChunk& at = unit.chunks[chunk];
    const std::uint32_t firstOwn = unit.chunks[0].first;
    Vector<Slot> gathered{memRes};
    Vector<std::uint32_t> imports{memRes};
    Vector<Slot> importRows{memRes};
    Vector<Slot> ownRows{memRes};
    Vector<Slot> masks{memRes};
    Vector<Slot> controls{memRes};
    Vector<Slot> transforms{memRes};
    bool named = true;
    for (std::uint32_t index = at.first; index < at.first + at.numOperations; ++index) {
        const MLOperation& op = unit.operations[index];
        for (std::uint32_t m = op.masks; m < op.masks + op.numMasks; ++m) {
            named = slotMarks->addOnce(unit.maskSlots[m], DeclaredList::Masks, &masks) && named;
        }
        if (op.kind == dna3::MLOperationType::Gather) {
            for (std::uint32_t row = op.first; row < op.first + op.numRows; ++row) {
                named = slotMarks->addOnce(unit.gatherSlots[row], DeclaredList::Gathered, &gathered) && named;
            }
        }
        for (std::uint32_t row = op.inputSlots; row < op.inputSlots + op.numInputs; ++row) {
            named = slotMarks->addOnce(unit.gatherSlots[row], DeclaredList::Gathered, &gathered) && named;
        }
        for (std::uint32_t d = op.dependencies; d < op.dependencies + op.numDependencies; ++d) {
            const std::uint32_t producer = unit.dependencySpans[d];
            if ((producer < firstOwn) && (std::find(imports.begin(), imports.end(), producer) == imports.end())) {
                imports.push_back(producer);
            }
        }
        for (std::uint32_t row = 0u; row < op.numWrites; ++row) {
            ownRows.push_back(static_cast<Slot>(op.write + row));
        }
        if (op.kind == dna3::MLOperationType::ControlScatter) {
            for (std::uint32_t row = op.first; row < op.first + op.numRows; ++row) {
                named = slotMarks->addOnce(unit.controlRows[row].slot, DeclaredList::Controls, &controls) && named;
            }
        } else if (op.kind == dna3::MLOperationType::TransformScatter) {
            const MLTransformScatter& scatter = unit.transformScatters[op.first];
            for (std::uint32_t row = scatter.additive; row < scatter.additive + scatter.numAdditives; ++row) {
                named = slotMarks->addOnce(unit.additiveRows[row].slot, DeclaredList::Transforms, &transforms) && named;
            }
            for (std::uint32_t group = scatter.rotations; group < scatter.rotations + scatter.numRotations; ++group) {
                for (std::uint32_t component = 0u; component < rotationSpan; ++component) {
                    named = slotMarks->addOnce(static_cast<Slot>(unit.rotationGroups[group].slot + component),
                                               DeclaredList::Transforms,
                                               &transforms) &&
                            named;
                }
            }
        }
    }
    std::sort(imports.begin(), imports.end());
    for (const std::uint32_t importIndex : imports) {
        const MLOperation& record = unit.operations[importIndex];
        for (std::uint32_t row = 0u; row < record.numWrites; ++row) {
            importRows.push_back(static_cast<Slot>(record.write + row));
        }
    }
    slotMarks->clear(gathered);
    slotMarks->clear(masks);
    slotMarks->clear(controls);
    slotMarks->clear(transforms);
    std::sort(transforms.begin(), transforms.end());
    Result declared = named ? Result{Status::Ok} : Result{Status::ModuleRefused, dna3::units::mlOperationIdTable};
    if (declared && !gathered.empty()) {
        declared = ports->read(chunk, AddressSpace::Control, ConstArrayView<Slot>{gathered});
    }
    if (declared && !importRows.empty()) {
        declared = ports->read(chunk, AddressSpace::Intermediate, ConstArrayView<Slot>{importRows});
    }
    if (declared && !ownRows.empty()) {
        declared = ports->write(chunk, AddressSpace::Intermediate, ConstArrayView<Slot>{ownRows});
    }
    if (declared && !masks.empty()) {
        declared = ports->read(chunk, AddressSpace::Mask, ConstArrayView<Slot>{masks});
    }
    if (declared && !controls.empty()) {
        declared = ports->write(chunk, AddressSpace::Control, ConstArrayView<Slot>{controls});
    }
    if (declared && !transforms.empty()) {
        declared = ports->write(chunk,
                                AddressSpace::Transform,
                                ConstArrayView<Slot>{transforms},
                                after<modules::Joints, modules::Twist, modules::Swing>());
    }
    return declared;
}

// Whether each kept Network and WeightedSum of `produced` is as wide as the span `reserved` gave its object in
// Intermediate: a finer compile from source imports it at its kept width and reads that many rows from the span's
// first slot. A Gather's width is bounded by its lists. A Network's span is its width rounded up to a half block, so
// its kept width is held to that block alone: another width in the same block reads inside the span, and the finer
// compile over it is then not the twin of one over the true width. Where `own`, the unit's own operation table, null
// where none is reserved, is reserved by the length its compiled form lists, its objects not assigned, its own
// operations have no span: an operation without one is passed, and one whose id names an object that holds a span is
// held to it; the finer compile's import holds each width to its span once the table is assigned.
bool keptWidthsReserved(const MLOperationUnit& produced, const CompileFrame* reserved, const SlotBase* own) {
    const bool pending = (own != nullptr) && own->pending;
    for (const MLOperationLists& op : produced.operations) {
        if (op.type == dna3::MLOperationType::Gather) {
            continue;
        }
        const SlotRange span = (reserved == nullptr) ? SlotRange{AddressSpace::Intermediate, kInvalidSlot, kInvalidSlot}
                                                     : reserved->slots->spanOf(AddressSpace::Intermediate, op.id);
        if (span.first == kInvalidSlot) {
            if (pending) {
                continue;
            }
            return false;
        }
        if (std::uint32_t{span.last} - span.first != ml::intermediateWidth(op.type, op.width)) {
            return false;
        }
    }
    return true;
}

// Whether the kept widths of `produced` together fill `own`, the unit's own operation table, where it is reserved by
// the length its compiled form lists: the one length they fill (ml::operationWidths), since the listing and the unit's
// own entry of the table are bytes a forger writes alike. A unit that keeps nothing is never asked: a cook keeps nothing
// where no finer compile reads its operations (ml::finerListsOperations), and over one that keeps nothing elsewhere a finer
// compile from source reads that unit's source, never these widths.
bool keptWidthsFill(const MLOperationUnit& produced, const SlotBase* own) {
    if ((own == nullptr) || !own->pending) {
        return true;
    }
    std::uint64_t filled = 0u;
    for (const MLOperationLists& op : produced.operations) {
        if (op.type != dna3::MLOperationType::Gather) {
            filled += ml::intermediateWidth(op.type, op.width);
        }
    }
    return filled == own->length;
}

constexpr std::uint32_t kHalvesPerLine = static_cast<std::uint32_t>(sizeof(MLValueLine) / sizeof(std::uint16_t));
constexpr std::uint32_t kFloatsPerLine = static_cast<std::uint32_t>(sizeof(MLValueLine) / sizeof(float));

std::uint64_t linesOf(std::uint32_t numValues, std::uint32_t perLine) {
    return (std::uint64_t{numValues} + perLine - 1u) / perLine;
}

std::uint32_t valuesPerLine(FloatingPointType type) {
    return (type == FloatingPointType::HalfFloat) ? kHalvesPerLine : kFloatsPerLine;
}

// The index in a CompiledMLUnit's arrays of its values of `type`.
std::size_t valuesArrayOf(FloatingPointType type) {
    using Unit = format::CompiledMLUnit;
    using Descriptors = n2io::Reflect<Unit>;
    return (type == FloatingPointType::HalfFloat) ? impl::arrayIndexOf<Unit, Descriptors::HalfValues>()
                                                  : impl::arrayIndexOf<Unit, Descriptors::Values>();
}

// The value lines a restore's block places, `bounded` false where none can be placed.
struct PlacedLines {
    std::uint32_t numLines;
    bool bounded;
};

// The cook's side of a restore, the values a unit holds, `stored` of `storedType`, beside the rig's, its `kernels`
// (never null), whose value type the block holds them in: laid again where the two types differ.
struct LayingAgain {
    impl::CompiledArrays::Held stored;
    FloatingPointType storedType;
    const MLKernels* kernels;
};

std::size_t linesHeld(const impl::CompiledArrays::Held& held) {
    return held.length * held.elementSize / sizeof(MLValueLine);
}

// The lines of the rig's value type `laying`'s values are laid again in, read off the unit's `networks` as the image
// holds them: each network's values in lines of its own. Not bounded where the stored values hold a part of a line or
// fewer lines than the networks' together (so the block placed is at most twice the lines held, ahead of the copies
// linesLaidAgain reads), or the lines laid pass the 32 bits of a block's Lengths.
PlacedLines laidLinesOf(const impl::CompiledArrays::Held& networks, const LayingAgain& laying) {
    const std::size_t bytes = laying.stored.length * laying.stored.elementSize;
    const std::size_t numStoredLines = linesHeld(laying.stored);
    std::uint64_t numStored = 0u;
    std::uint64_t numLines = 0u;
    for (std::size_t n = 0u; n < networks.length; ++n) {
        MLNetwork net;
        std::memcpy(static_cast<void*>(&net), networks.data + n * sizeof(MLNetwork), sizeof(MLNetwork));
        numStored += linesOf(net.numValues, valuesPerLine(laying.storedType));
        if (numStored > numStoredLines) {
            return PlacedLines{0u, false};
        }
        numLines += linesOf(net.numValues, valuesPerLine(laying.kernels->valueType));
    }
    const bool bounded = ((bytes % sizeof(MLValueLine)) == 0u) && (numLines <= std::numeric_limits<std::uint32_t>::max());
    return PlacedLines{bounded ? static_cast<std::uint32_t>(numLines) : 0u, bounded};
}

// Whether the copied networks of `tables` take the stored lines of `laying` inside those the unit holds, as a restore in
// the stored type bounds them, and in lines of the rig's value type exactly its `values`: the copies a laying again
// reads alone.
bool linesLaidAgain(const MLCompiledTables& tables, const LayingAgain& laying) {
    const ConstArrayView<MLNetwork> networks{tables.networks.data(), tables.networks.size()};
    std::uint64_t numLines = 0u;
    for (const MLNetwork& net : networks) {
        numLines += linesOf(net.numValues, valuesPerLine(laying.kernels->valueType));
    }
    return ml::networkLinesInside(networks, laying.storedType, linesHeld(laying.stored)) && (numLines == tables.values.size());
}

// Lays the `numValues` values of `net` that `laying` holds from its stored line `values` again in the rig's value type
// from the line `laid` on, value for value (a network's values sit at offsets its value type does not move: only the
// values a line differ), the rest of their last line zero. A half line's values at a time: its whole lines read (inside
// the network's), as the floats they are, the values past `numValues` zeroed, then written as floats or by
// MLKernels::layOut, so that a half rounds as a compile rounds it.
void layNetworkAgain(const LayingAgain& laying, const MLNetwork& net, MLValueLine* laidLine) {
    const char* first = laying.stored.data + std::size_t{net.values} * sizeof(MLValueLine);
    auto* laid = reinterpret_cast<unsigned char*>(laidLine);
    const MLKernels& kernels = *laying.kernels;
    // Counted in half lines, never by an offset that would wrap past a 32-bit numValues: each line's offset is below it.
    const std::uint64_t numHalfLines = linesOf(net.numValues, kHalvesPerLine);
    for (std::uint64_t halfLine = 0u; halfLine < numHalfLines; ++halfLine) {
        const auto offset = static_cast<std::uint32_t>(halfLine * kHalvesPerLine);
        const std::uint32_t numRead = std::min(kHalvesPerLine, net.numValues - offset);
        const bool twoFloatLines = numRead > kFloatsPerLine;
        float floats[kHalvesPerLine];
        if (laying.storedType == FloatingPointType::HalfFloat) {
            std::uint16_t halves[kHalvesPerLine];
            std::memcpy(halves, first + std::size_t{offset} * sizeof(std::uint16_t), sizeof(MLValueLine));
            for (std::uint32_t k = 0u; k < kHalvesPerLine; ++k) {
                floats[k] = halfToFloat(halves[k]);
            }
        } else {
            const char* read = first + std::size_t{offset} * sizeof(float);
            std::memcpy(floats, read, sizeof(MLValueLine));
            std::memcpy(floats + kFloatsPerLine, twoFloatLines ? read + sizeof(MLValueLine) : read, sizeof(MLValueLine));
        }
        if (numRead < kHalvesPerLine) {
            std::fill(floats + numRead, floats + kHalvesPerLine, 0.0f);
        }
        if (kernels.valueType == FloatingPointType::HalfFloat) {
            kernels.layOut(ConstArrayView<float>{floats, kHalvesPerLine},
                           Extent{kHalvesPerLine, 1u},
                           laid + std::size_t{offset} * sizeof(std::uint16_t));
        } else {
            unsigned char* written = laid + std::size_t{offset} * sizeof(float);
            std::memcpy(written, floats, sizeof(MLValueLine));
            if (twoFloatLines) {
                std::memcpy(written + sizeof(MLValueLine), floats + kFloatsPerLine, sizeof(MLValueLine));
            }
        }
    }
}

// Lays the values `laying` holds again in the rig's value type into `tables`' values, each network's in lines of its
// own back to back from the first, as a compile places them, and points each network at its first line.
// Precondition: linesLaidAgain.
void layValuesAgain(const LayingAgain& laying, MLCompiledTables* tables) {
    std::uint32_t line = 0u;
    for (MLNetwork& net : tables->networks) {
        layNetworkAgain(laying, net, tables->values.data() + line);
        net.values = line;
        line += static_cast<std::uint32_t>(linesOf(net.numValues, valuesPerLine(laying.kernels->valueType)));
    }
}

// The LayingAgain of the unit `arrays` reads under a rig of `kernels`: a unit holding values of the other storage type
// is read in it where its listing's status, `listedStatus`, is Adapted (validate's verdict of a listing in the other
// type); else it is read in the rig's storage type, a unit of the other refused (spanHeldOf).
LayingAgain layingOf(const impl::CompiledArrays& arrays, CompilationStatus listedStatus, const MLKernels& kernels) {
    const FloatingPointType otherType =
        (kernels.valueType == FloatingPointType::HalfFloat) ? FloatingPointType::Float : FloatingPointType::HalfFloat;
    const bool otherRead = (arrays.arrays[valuesArrayOf(otherType)].length != 0u) && (listedStatus == CompilationStatus::Adapted);
    const FloatingPointType storedType = otherRead ? otherType : kernels.valueType;
    return LayingAgain{arrays.arrays[valuesArrayOf(storedType)], storedType, &kernels};
}

// The lines the block of the unit `arrays` places for the values `laying` holds: those it holds in the rig's storage
// type, else those they are laid again in.
PlacedLines placedLinesOf(const impl::CompiledArrays& arrays, const LayingAgain& laying) {
    using Unit = format::CompiledMLUnit;
    using Descriptors = n2io::Reflect<Unit>;
    if (laying.storedType == laying.kernels->valueType) {
        return PlacedLines{static_cast<std::uint32_t>(linesHeld(laying.stored)), true};
    }
    return laidLinesOf(arrays.arrays[impl::arrayIndexOf<Unit, Descriptors::Networks>()], laying);
}

}  // namespace

Result MLComputeModule::restore(CompileContext* context, ComputeUnit* computeUnit) const {
    auto* unit = static_cast<MLComputeUnit*>(computeUnit);
    const n2io::UnitId unitId = context->unitId();
    const Result refused{Status::ModuleRefused, dna3::units::mlOperationIdTable};
    using Unit = format::CompiledMLUnit;
    const ConstArrayView<char> bytes = impl::compiledUnitBytes<Unit>(context->fragment(), unitId);
    impl::CompiledArrays arrays;
    if (!impl::readCompiledArrays<Unit>(bytes, &arrays)) {
        return refused;
    }
    // The image's bytes may move after they are read: every index and length a check reads comes from the copies.
    const Unit& head = *reinterpret_cast<const Unit*>(bytes.data());
    const std::uint32_t keeps = head.keeps;
    const std::uint32_t tailPadding = head.tailPadding;
    const auto descriptor = context->fragment().descriptor();
    const EulerConvention convention{descriptor.rotationSequence(),
                                     descriptor.rotationSigns(),
                                     descriptor.rotationMeasure() != dna3::RotationMeasure::Radian};
    const MLKernels kernels = kernelsOf(features, prefetch, convention.sequence);
    const FloatingPointType valueType = kernels.valueType;
    using Descriptors = n2io::Reflect<Unit>;
    const CompileFrame* reserved = PortsAccess::frame(*context->ports());
    const LayingAgain laying = layingOf(arrays, (reserved == nullptr) ? CompilationStatus::Ok : reserved->listedStatus, kernels);
    const PlacedLines placed = placedLinesOf(arrays, laying);
    const bool laysAgain = (laying.storedType != valueType);
    if ((keeps > 1u) || (tailPadding != 0u) || !placed.bounded) {
        return refused;
    }
    // Values laid again are read from the unit's array, never copied: the block holds them in the rig's type alone.
    if (laysAgain) {
        arrays.arrays[valuesArrayOf(laying.storedType)].length = 0u;
    }
    const MLCompiledTables::Lengths lengths{placed.numLines,
                                            MLOperationUnit::Lengths{arrays.lengthOf<Unit, Descriptors::ProducedOperations>(),
                                                                     arrays.lengthOf<Unit, Descriptors::ProducedLists>()},
                                            arrays.lengthOf<Unit, Descriptors::TransformScatters>(),
                                            arrays.lengthOf<Unit, Descriptors::Operations>(),
                                            arrays.lengthOf<Unit, Descriptors::Chunks>(),
                                            arrays.lengthOf<Unit, Descriptors::DependencySpans>(),
                                            arrays.lengthOf<Unit, Descriptors::SumWeights>(),
                                            arrays.lengthOf<Unit, Descriptors::ControlRows>(),
                                            arrays.lengthOf<Unit, Descriptors::AdditiveRows>(),
                                            arrays.lengthOf<Unit, Descriptors::RotationGroups>(),
                                            arrays.lengthOf<Unit, Descriptors::Networks>(),
                                            arrays.lengthOf<Unit, Descriptors::Layers>(),
                                            arrays.lengthOf<Unit, Descriptors::ActivationParams>(),
                                            arrays.lengthOf<Unit, Descriptors::MaskSlots>(),
                                            arrays.lengthOf<Unit, Descriptors::GatherSlots>()};
    const Result restored =
        impl::restoreCompiledTables(arrays, lengths, context->ports(), unit, {}, laying.storedType, unit->memRes);
    if (!restored) {
        return (restored.status == Status::NotResident) ? restored : refused;
    }
    if (laysAgain && !linesLaidAgain(*unit, laying)) {
        return refused;
    }
    if (laysAgain) {
        layValuesAgain(laying, unit);
    }
    const ml::Bounds bounds = ml::bounded(*unit, valueType, transformLayout.rotationSpan, unit->memRes);
    const SlotBase* own = (reserved == nullptr)
                              ? nullptr
                              : reservedTable(*reserved->bases,
                                              FragmentKey{context->fragment().assetId(), context->fragment().fragmentId()},
                                              unitId,
                                              dna3::objects::MLOperation,
                                              AddressSpace::Intermediate);
    if (!bounds.bounded || !keptWidthsReserved(unit->produced, reserved, own) ||
        ((keeps != 0u) && !keptWidthsFill(unit->produced, own))) {
        return refused;
    }
    unit->unit = unitId;
    unit->numLODs = context->metadata().numLODs;
    unit->rotationType = transformLayout.rotationType;
    unit->convention = convention;
    unit->keeps = (keeps != 0u);
    unit->bufferSize = bounds.bufferSize;
    const Result formed = makeView(unit);
    if (!formed) {
        return formed;
    }
    if ((unit->rotationGroups.size() != 0u) && (unit->kernels.scatterRotations == nullptr)) {
        return refused;
    }
    Ports* ports = context->ports();
    const auto numChunks = static_cast<std::uint32_t>(unit->chunks.size());
    ChunkConfig chunkConfig{context->lods()};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = (numChunks == 0u) ? Result{Status::Ok} : ports->configure(0u, chunkConfig);
    chunkConfig.type = ChunkType::Compute;
    SlotMarks slotMarks{Vector<std::uint8_t>{markedLength(*unit, transformLayout.rotationSpan), std::uint8_t{0u}, unit->memRes}};
    for (std::uint32_t chunk = 1u; declared && (chunk < numChunks); ++chunk) {
        declared = declareRestoredChunk(ports, chunk, *unit, transformLayout.rotationSpan, &slotMarks, unit->memRes);
        chunkConfig.size = ml::chunkSize(unit->chunks[chunk],
                                         ConstArrayView<MLOperation>{unit->operations},
                                         ConstArrayView<MLNetwork>{unit->networks},
                                         ConstArrayView<MLLayer>{unit->layers});
        declared = declared ? ports->configure(chunk, chunkConfig) : declared;
    }
    return declared;
}

Result MLComputeModule::compile(CompileContext* context, ComputeUnit* computeUnit) const {
    auto* unit = static_cast<MLComputeUnit*>(computeUnit);
    Captured<MLOperationUnit> produced;
    const Result compiled = compileTables(context, unit, &produced);
    produced.release(unit->memRes);
    const Result formed = makeView(unit);
    return compiled ? formed : compiled;
}

Result MLComputeModule::makeView(MLComputeUnit* unit) const {
    unit->laneWidths = laneWidths;
    unit->kernels = kernelsOf(features, prefetch, unit->convention.sequence);
    unit->laneTiling = LaneTiling{};
    if (unit->kernels.vectorWidth != 0u) {
        const LaneWidths widths{unit->kernels.vectorWidth, unit->kernels.narrowWidth};
        const LaneThresholds thresholds{ml::laneCrowdThreshold(widths.tile), ml::laneCrowdThreshold(widths.tail)};
        unit->laneTiling = LaneTiling{widths, thresholds};
    }
    const Result viewed = unit->view();
    const Slot rotationSpan = span(unit->rotationType);
    unit->jointMajors.resize(unit->transformScatters.size());
    for (std::size_t s = 0u; viewed && (s < unit->transformScatters.size()); ++s) {
        unit->jointMajors[s] = ml::jointMajor(unit->transformScatters[s], *unit, rotationSpan) ? 1u : 0u;
    }
    return viewed;
}

Result MLComputeModule::compileTables(CompileContext* context, MLComputeUnit* unit, Captured<MLOperationUnit>* produced) const {
    const Fragment& fragment = context->fragment();
    Ports* ports = context->ports();
    const n2io::UnitId unitId = context->unitId();
    const ConstArrayView<const ComputeUnit*> published = context->published();
    MemoryResource* memRes = unit->memRes;
    MLSource source{memRes};
    MLTableVectors tables{memRes};
    const ResidentUnits& resident = CompileContextAccess::units(*context);
    const Result read = source.read(fragment, resident, published, produced, unitId, memRes);
    if (!read) {
        return read;
    }
    unit->convention = EulerConvention{source.rotationSequence, source.rotationSigns, source.inDegrees()};
    const MLKernels kernels = kernelsOf(features, prefetch, source.rotationSequence);
    if (source.operations.empty()) {
        return layTables(tables, produced->get(), unit);
    }
    if (!MLValidator::validate(source, resident.setOf(unitId))) {
        return Status::ModuleRefused;
    }
    Compile c{source, transformLayout, unitId, memRes};
    if (!resolveProducers(&source, &c.graph) || !deriveOrder(&c.graph, memRes)) {
        return Status::ModuleRefused;
    }
    c.writeWidths.assign(source.operations.size(), 0u);
    c.readRows.assign(source.operations.size(), 0u);
    if (ml::finerListsOperations(resident, unitId)) {
        for (std::size_t index = 0ul; index < source.own; ++index) {
            const dna3::MLOperationType type = source.operations[index].type;
            if ((type == dna3::MLOperationType::Network) || (type == dna3::MLOperationType::WeightedSum)) {
                c.writeWidths[index] = ml::intermediateWidth(type, source.widthOf(index));
            }
        }
    }
    const Result indexed = indexWrites(fragment, resident, &c);
    if (!indexed) {
        return indexed;
    }
    Vector<std::uint8_t> active{memRes};
    activeOperations(&c, &active);
    formChunks(ConstArrayView<std::uint8_t>{active}, &c, memRes);
    markFusedGathers(&c, memRes);
    if (!readsInBounds(c, ConstArrayView<std::uint8_t>{active})) {
        return Status::ModuleRefused;
    }

    unit->unit = unitId;
    unit->numLODs = context->metadata().numLODs;
    unit->rotationType = transformLayout.rotationType;
    OperationPorts p{fragment, resident, c, memRes};
    Vector<std::uint32_t> operationAt{source.operations.size(), kUnresolved, memRes};
    // The records of the imports the chunks read lead the unit's, before every chunk's operations.
    for (const Vector<std::uint32_t>& operations : c.chunkOperations) {
        for (const std::uint32_t index : operations) {
            if (!source.operations[index].imported) {
                continue;
            }
            const MLSource::Import& importEntry = source.imports[source.targets[index]];
            MLOperation record = ml::zeroed<MLOperation>();
            record.kind = dna3::MLOperationType::Invalid;
            record.write = kInvalidSlot;
            record.width = importEntry.width;
            record.numWrites = importEntry.span;
            operationAt[index] = static_cast<std::uint32_t>(tables.operations.size());
            tables.operations.push_back(record);
        }
    }
    // The Prepare chunk and a chunk per item, each at every LOD the unit's chunk states.
    const auto numItems = static_cast<std::uint32_t>(c.chunkOperations.size());
    // A unit of no item declares no chunk: the rig holds no unit of it.
    if (numItems == 0u) {
        return layTables(tables, produced->get(), unit);
    }
    const auto firstOperation = static_cast<std::uint32_t>(tables.operations.size());
    HeldRotations held{c.joints.objects.size(), memRes};
    ChunkConfig chunkConfig{context->lods()};
    chunkConfig.type = ChunkType::Prepare;
    Result declared = ports->configure(0u, chunkConfig);
    if (!declared) {
        return declared;
    }
    chunkConfig.type = ChunkType::Compute;
    tables.chunks.push_back(MLChunk{firstOperation, 0u});
    for (std::uint32_t k = 0u; k < numItems; ++k) {
        const ConstArrayView<std::uint32_t> operations{c.chunkOperations[k]};
        declared = declareOperationPorts(ports, 1u + k, operations, &c, &p);
        if (!declared) {
            return declared;
        }
        bakeChunk(operations, &c, &p, &kernels, &operationAt, &held, &tables, &unit->bufferSize, memRes);
        chunkConfig.size = ml::chunkSize(tables.chunks.back(),
                                         ConstArrayView<MLOperation>{tables.operations},
                                         ConstArrayView<MLNetwork>{tables.networks},
                                         ConstArrayView<MLLayer>{tables.layers});
        declared = ports->configure(1u + k, chunkConfig);
        if (!declared) {
            return declared;
        }
    }
    if (!tables.rotationGroups.empty() && (kernels.scatterRotations == nullptr)) {
        return Result{Status::RotationSequenceNotSupported, static_cast<std::size_t>(source.rotationSequence)};
    }
    const Result laid = layTables(tables, produced->get(), unit);
    if (!laid) {
        return laid;
    }
    for (const Vector<std::uint32_t>& operations : c.chunkOperations) {
        for (const std::uint32_t index : operations) {
            const MLSource::Operation& op = source.operations[index];
            if (!op.imported && (op.type == dna3::MLOperationType::Network)) {
                const MLNetwork& net = unit->networks[unit->operations[operationAt[index]].first];
                layValues(source.layersOf(source.targets[index]), &kernels, net, unit);
            }
        }
    }
    return Status::Ok;
}

void MLComputeModule::evaluate(const ComputeUnit* unit, ComputePoolState* pool, ComputeState* state, const Chunk& chunk) const {
    RigInstance* instance = pool->instance();
    float* const poolBuffer = pool->buffer();
    const std::uint32_t thread = pool->thread();
    const MLComputeUnit& compiled = *static_cast<const MLComputeUnit*>(unit);
    MLComputeState& working = *static_cast<MLComputeState*>(state);
    const auto end = static_cast<std::uint32_t>(std::min(std::size_t{chunk.end}, compiled.chunks.size()));
    if (chunk.begin >= end) {
        return;
    }
    // The span as one chunk: the operations from its first chunk's to its last chunk's end, over the LOD's lanes.
    const MLChunk& first = compiled.chunks[chunk.begin];
    const MLChunk& last = compiled.chunks[end - 1u];
    if (first.numOperations == 0u) {
        partitionLanes(instance, chunk.lod, pool->lod(0u), &compiled.laneTiling, &working.laneLists);
        if (last.numOperations == 0u) {
            return;
        }
    }
    const LaneLists& lists = listsAt(&working.laneLists, chunk.lod, pool->lod(0u));
    const Lane stride = instance->laneStride();
    MLEvaluation e{};
    e.unit = &compiled;
    e.first = first.first;
    e.end = last.first + last.numOperations;
    e.lists = &lists;
    e.controls = instance->values(AddressSpace::Control).data();
    e.transforms = instance->values(AddressSpace::Transform).data();
    e.intermediate = instance->values(AddressSpace::Intermediate).data();
    e.masks = instance->values(AddressSpace::Mask).data();
    const std::size_t bufferLength = mlBufferLength(compiled, stride);
    e.buffer = poolBuffer;
    e.weights = e.buffer + bufferLength;
    e.held = working.rotationBlocks.empty() ? nullptr
                                            : working.rotationBlocks.data() + static_cast<std::size_t>(thread) * working.lanes;
    e.stride = stride;
    compiled.kernels.evaluateOperations(e);
}

}  // namespace rl5
