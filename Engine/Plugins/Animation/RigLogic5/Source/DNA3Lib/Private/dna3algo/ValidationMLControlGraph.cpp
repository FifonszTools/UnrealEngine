// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationML.h"

#include "dna3algo/Common.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Objects.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLGatherProxy.h>
#include <dna3/views/MLGathers.h>
#include <dna3/views/MLNetworkProxy.h>
#include <dna3/views/MLNetworks.h>
#include <dna3/views/MLOperations.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/MLWeightedSumProxy.h>
#include <dna3/views/MLWeightedSums.h>

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

bool configures(const Context& ctx, const MLIndex& index, PersistentId op, dna3::MLOperationType type, const ObjectSlot& row) {
    const auto found = index.operations.find(op);
    if (found == index.operations.end() || operationTypeAt(ctx, found->second) != type) {
        return false;
    }
    const ObjectSlot* own = configurationOf(index, op, type);
    return own != nullptr && own->frame == row.frame && own->unitId == row.unitId && own->ordinal == row.ordinal;
}

bool carries(const ControlGraph& graph, std::uint32_t node) {
    return node != kNoComponent && graph.numEntries[node] <= 1u;
}

namespace {

// The ML controls configuring ControlScatter entries write, numbered.
void numberWrittenControls(ControlWalk* walk) {
    const Frame& frame = walk->ctx.frames[walk->frameIndex];
    const MLIndex& index = walk->ctx.mlIndex();
    for (const auto unitId : frame.chunkIds) {
        const auto entries = frame.fragment->mlControlScatters(unitId).controlScatters();
        const auto numEntries = entries.length();
        for (LengthType s = 0; s < numEntries; ++s) {
            const ObjectSlot at{walk->frameIndex, unitId, s};
            if (!configures(walk->ctx, index, entries[s].mlOperationId(), dna3::MLOperationType::ControlScatter, at)) {
                continue;
            }
            const auto outputs = entries[s].outputMLControlIds();
            const auto numOutputs = outputs.length();
            for (LengthType r = 0; r < numOutputs; ++r) {
                if (outputs[r].objectType() == dna3::objects::MLControl && walk->graph.nodes.count(outputs[r]) == 0u) {
                    walk->graph.add(outputs[r], kNoChunk);
                }
            }
        }
    }
    walk->graph.numControls = walk->graph.numNodes();
}

// Calls `visit(gather, input)` for each input of each configuring Gather
// entry of the frame naming a written control, `gather` the entry's
// operation; stops where `visit` returns false.
template<class TVisit>
void visitReads(const ControlWalk& walk, TVisit visit) {
    const Frame& frame = walk.ctx.frames[walk.frameIndex];
    const MLIndex& index = walk.ctx.mlIndex();
    for (const auto unitId : frame.chunkIds) {
        const auto entries = frame.fragment->mlGathers(unitId).gathers();
        const auto numEntries = entries.length();
        for (LengthType s = 0; s < numEntries; ++s) {
            const auto inputs = entries[s].inputControlIds();
            const auto numInputs = inputs.length();
            bool configured = false;
            for (LengthType k = 0; k < numInputs; ++k) {
                const std::uint32_t control = walk.graph.controlNodeOf(inputs[k]);
                if (control == kNoComponent) {
                    continue;
                }
                const PersistentId gather = entries[s].mlOperationId();
                if (!configured &&
                    !configures(walk.ctx, index, gather, dna3::MLOperationType::Gather, ObjectSlot{walk.frameIndex, unitId, s})) {
                    break;
                }
                configured = true;
                if (!visit(gather, control)) {
                    return;
                }
            }
        }
    }
}

// Per operation node of chunk `c` the entries of `entries` configuring it,
// counted up to two.
template<class TEntries>
void countEntries(ControlGraph* graph, std::uint32_t c, TEntries entries) {
    const auto length = entries.length();
    for (LengthType s = 0; s < length; ++s) {
        const std::uint32_t node = graph->operationNodeOf(entries[s].mlOperationId());
        if (node != kNoComponent && graph->chunkOf[node] == c && graph->numEntries[node] < 2u) {
            ++graph->numEntries[node];
        }
    }
}

// The operations of the frame added behind the controls, in chunk and
// table order; returned, per later slot of the frame holding the id of one,
// its node.
pma::Vector<std::uint32_t> addOperations(ControlWalk* walk) {
    const Frame& frame = walk->ctx.frames[walk->frameIndex];
    const MLIndex& index = walk->ctx.mlIndex();
    ControlGraph& graph = walk->graph;
    auto heldTwice = impl::makeVec<std::uint32_t>(walk->ctx.alloc);
    for (std::uint32_t c = 0u; c < frame.chunkIds.size(); ++c) {
        const std::uint32_t unitId = frame.chunkIds[c];
        const auto ids = frame.fragment->mlOperations(unitId).ids();
        const auto length = ids.length();
        for (LengthType i = 0; i < length; ++i) {
            const auto op = index.operations.find(ids[i]);
            if (op == index.operations.end() || op->second.frame != walk->frameIndex) {
                continue;
            }
            if (op->second.unitId == unitId && op->second.ordinal == i) {
                graph.add(ids[i], c);
            } else if (graph.operationNodeOf(ids[i]) != kNoComponent) {
                heldTwice.push_back(graph.operationNodeOf(ids[i]));
            }
        }
    }
    return heldTwice;
}

// The operations numbered behind the controls, each with the entries of its
// chunk configuring it: a slot holding an id whose operation is another
// slot's names nothing; false where the nodes do not fit the numbering.
bool numberOperations(ControlWalk* walk) {
    const Frame& frame = walk->ctx.frames[walk->frameIndex];
    ControlGraph& graph = walk->graph;
    const auto heldTwice = addOperations(walk);
    if (!numbered(graph.idOf.size())) {
        return false;
    }
    graph.operationsEnd = graph.numNodes();
    graph.numEntries.assign(graph.operationsEnd, 0u);
    for (const std::uint32_t node : heldTwice) {
        graph.numEntries[node] = 2u;
    }
    graph.inputsOf.assign(graph.operationsEnd, kNoComponent);
    for (std::uint32_t c = 0u; c < frame.chunkIds.size(); ++c) {
        const dna3::Fragment& f = *frame.fragment;
        countEntries(&graph, c, f.mlGathers(frame.chunkIds[c]).gathers());
        countEntries(&graph, c, f.mlNetworks(frame.chunkIds[c]).networks());
        countEntries(&graph, c, f.mlWeightedSums(frame.chunkIds[c]).weightedSums());
        countEntries(&graph, c, f.mlControlScatters(frame.chunkIds[c]).controlScatters());
        countEntries(&graph, c, f.mlTransformScatters(frame.chunkIds[c]).transformScatters());
    }
    return true;
}

using ChunkPairs = pma::UnorderedMap<std::uint64_t, std::uint8_t>;

// Whether chunk `holder`'s set holds every LOD of chunk `namer`'s, a set
// stating a LOD: where an operation of `namer` finds one of `holder`.
bool resolves(const Frame& frame, std::uint32_t namer, std::uint32_t holder, ChunkPairs* memo) {
    const std::uint64_t pair = (std::uint64_t{namer} << 32u) | holder;
    const auto known = memo->find(pair);
    if (known != memo->end()) {
        return known->second != 0u;
    }
    const dna3::LODSet own = entryActivity(frame, frame.chunkIds[namer]);
    std::uint32_t outside = 0u;
    const bool held = impl::anyLOD(own) && !impl::lowestLODOutside(own, entryActivity(frame, frame.chunkIds[holder]), &outside);
    const auto heldByte = static_cast<std::uint8_t>(held);
    memo->emplace(pair, heldByte);
    return held;
}

// Per Gather of another chunk the copy of chunk `chunk`, numbered where
// first named: `lastChunk` and `lastCopy` per operation node.
struct CopyIndex {
    pma::Vector<std::uint32_t> lastChunk;
    pma::Vector<std::uint32_t> lastCopy;

    std::uint32_t copyOf(ControlGraph* graph, std::uint32_t gather, std::uint32_t chunk) {
        if (lastChunk[gather] != chunk) {
            lastChunk[gather] = chunk;
            lastCopy[gather] = graph->addFor(gather, chunk);
        }
        return lastCopy[gather];
    }
};

// The walk of the lists: the copies numbered so far and which chunk's set
// holds another's.
struct ListWalk {
    ControlWalk* walk;
    CopyIndex copies;
    ChunkPairs memo;

    // The node an entry of operation `consumer`'s list naming `named` runs
    // behind, kNoComponent where the entry carries nothing.
    std::uint32_t producerOf(std::uint32_t consumer, PersistentId named) {
        ControlGraph& graph = walk->graph;
        const std::uint32_t producer = graph.operationNodeOf(named);
        if (!carries(graph, producer)) {
            return kNoComponent;
        }
        const std::uint32_t chunk = graph.chunkOf[consumer];
        if (graph.chunkOf[producer] == chunk) {
            return producer;
        }
        if (!resolves(walk->ctx.frames[walk->frameIndex], chunk, graph.chunkOf[producer], &memo)) {
            return kNoComponent;
        }
        const auto at = walk->ctx.mlIndex().operations.find(named)->second;
        if (operationTypeAt(walk->ctx, at) != dna3::MLOperationType::Gather) {
            return producer;
        }
        return copies.copyOf(&graph, producer, chunk);
    }
};

// The edges of the lists of the Networks, WeightedSums and scatters, each
// copy of a Gather another chunk names numbered on the way; a Gather's
// list carries nothing.
void collectListEdges(ControlWalk* walk) {
    ControlGraph& graph = walk->graph;
    const MLIndex& index = walk->ctx.mlIndex();
    ListWalk lists{walk,
                   CopyIndex{impl::makeVec<std::uint32_t>(walk->ctx.alloc), impl::makeVec<std::uint32_t>(walk->ctx.alloc)},
                   impl::makeHashed<ChunkPairs>(walk->ctx.alloc)};
    lists.copies.lastChunk.assign(graph.operationsEnd, kNoChunk);
    lists.copies.lastCopy.assign(graph.operationsEnd, kNoComponent);
    for (std::uint32_t n = graph.numControls; n < graph.operationsEnd; ++n) {
        const ObjectSlot& at = index.operations.find(graph.idOf[n])->second;
        if (!carries(graph, n) || operationTypeAt(walk->ctx, at) == dna3::MLOperationType::Gather) {
            continue;
        }
        const auto list = dependenciesAt(walk->ctx, at);
        const auto numEntries = list.length();
        for (LengthType k = 0; k < numEntries; ++k) {
            const std::uint32_t producer = lists.producerOf(n, list[k]);
            if (producer != kNoComponent) {
                graph.listEdges.push_back(GraphEdge{producer, n});
            }
        }
    }
    graph.copiesEnd = graph.numNodes();
}

// Per Gather reading a written control its inputs node.
void numberInputs(ControlWalk* walk) {
    ControlGraph& graph = walk->graph;
    visitReads(*walk, [&graph](PersistentId gather, std::uint32_t) {
        const std::uint32_t node = graph.operationNodeOf(gather);
        if (carries(graph, node) && graph.inputsOf[node] == kNoComponent) {
            graph.inputsOf[node] = graph.addFor(node, kNoChunk);
        }
        return true;
    });
}

// Calls `visit(from, to)` for each edge of the graph.
template<class TVisit>
void visitEdges(const ControlWalk& walk, TVisit visit) {
    const ControlGraph& graph = walk.graph;
    for (const GraphEdge& edge : graph.listEdges) {
        visit(edge.from, edge.to);
    }
    for (std::uint32_t c = 0u; c < walk.ctx.frames[walk.frameIndex].chunkIds.size(); ++c) {
        visitChunkScatters(walk, c, [&walk, &visit](const ControlWrite& write) {
            const auto outputs = outputsOf(walk, write);
            const auto numOutputs = outputs.length();
            for (LengthType r = 0; r < numOutputs; ++r) {
                const std::uint32_t control = walk.graph.controlNodeOf(outputs[r]);
                if (control != kNoComponent) {
                    visit(write.scatter, control);
                }
            }
        });
    }
    visitReads(walk, [&graph, &visit](PersistentId gather, std::uint32_t control) {
        const std::uint32_t node = graph.operationNodeOf(gather);
        if (node != kNoComponent && graph.inputsOf[node] != kNoComponent) {
            visit(control, graph.inputsOf[node]);
        }
        return true;
    });
    for (std::uint32_t n = graph.operationsEnd; n < graph.numNodes(); ++n) {
        const std::uint32_t inputs = graph.inputsOf[graph.gatherOf[n - graph.operationsEnd]];
        if (n >= graph.copiesEnd) {
            visit(n, graph.gatherOf[n - graph.operationsEnd]);
        } else if (inputs != kNoComponent) {
            visit(inputs, n);
        }
    }
}

// The graph's own edges.
struct OwnEdges {
    const ControlWalk* walk;

    template<class TVisit>
    void operator()(TVisit visit) const {
        visitEdges(*walk, visit);
    }
};

// The graph's edges laid out; false where they do not fit the numbering.
bool linkEdges(ControlWalk* walk) {
    ControlGraph& graph = walk->graph;
    return numbered(graph.idOf.size()) && layOut(graph.numNodes(), OwnEdges{walk}, &graph.behindOffset, &graph.behind);
}

}  // namespace

n2io::Buffer<const PersistentId> outputsOf(const ControlWalk& walk, const ControlWrite& write) {
    const Frame& frame = walk.ctx.frames[walk.frameIndex];
    return frame.fragment->mlControlScatters(frame.chunkIds[write.chunk]).controlScatters()[write.entry].outputMLControlIds();
}

bool buildGraph(ControlWalk* walk) {
    numberWrittenControls(walk);
    bool read = false;
    visitReads(*walk, [&read](PersistentId, std::uint32_t) {
        read = true;
        return false;
    });
    if (!read || !numberOperations(walk)) {
        return false;
    }
    collectListEdges(walk);
    numberInputs(walk);
    return linkEdges(walk);
}

}  // namespace validation

}  // namespace dna3algo
