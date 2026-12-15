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

// Whether `n` nodes, or edges, fit the graph's 32-bit numbering.
bool numbered(std::uint64_t n) {
    return n < kNoChunk;
}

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

// The entries of Gather `gather`'s list naming an operation of its chunk.
void collectGatherListEdges(ControlWalk* walk, std::uint32_t gather, n2io::Buffer<const PersistentId> list) {
    ControlGraph& graph = walk->graph;
    const auto numEntries = list.length();
    for (LengthType k = 0; k < numEntries; ++k) {
        const std::uint32_t named = graph.operationNodeOf(list[k]);
        if (carries(graph, named) && graph.chunkOf[named] == graph.chunkOf[gather]) {
            graph.gatherListEdges.push_back(GraphEdge{named, gather});
        }
    }
}

// The edges of the lists of the Networks, WeightedSums and scatters, each
// copy of a Gather another chunk names numbered on the way; a Gather's
// list carries nothing, its entries naming its own chunk's operations kept
// for the step edges.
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
        if (!carries(graph, n)) {
            continue;
        }
        const auto list = dependenciesAt(walk->ctx, at);
        if (operationTypeAt(walk->ctx, at) == dna3::MLOperationType::Gather) {
            collectGatherListEdges(walk, n, list);
            continue;
        }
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

// Per node whether it is an operation or copy reaching a ControlScatter of
// its chunk through the lists of that chunk, walked once each by an explicit
// stack: a node met again on the walk counts as not reaching, so a list
// cycle (MLOperationDependencyCycle's) may leave a reaching node out.
pma::Vector<std::uint8_t> liveNodes(const ControlGraph& graph, const pma::PolyAllocator<char>& alloc) {
    enum : std::uint8_t {
        Unseen,
        OnWalk,
        Done
    };
    auto state = impl::makeVec<std::uint8_t>(alloc);
    state.assign(graph.numNodes(), Unseen);
    auto live = impl::makeVec<std::uint8_t>(alloc);
    live.assign(graph.numNodes(), 0u);
    auto walk = impl::makeVec<Components::WalkStep>(alloc);
    for (std::uint32_t root = graph.numControls; root < graph.copiesEnd; ++root) {
        if (state[root] != Unseen) {
            continue;
        }
        state[root] = OnWalk;
        walk.push_back(Components::WalkStep{root, 0u});
        while (!walk.empty()) {
            const std::uint32_t at = walk.back().node;
            const std::uint32_t next = graph.behindAt(at, walk.back().edge, false);
            if (next == kNoComponent) {
                walk.pop_back();
                state[at] = Done;
                if (!walk.empty() && live[at] != 0u) {
                    live[walk.back().node] = 1u;
                }
                continue;
            }
            ++walk.back().edge;
            if (next < graph.numControls) {
                live[at] = 1u;
            } else if (next < graph.copiesEnd && graph.chunkOf[next] == graph.chunkOf[at]) {
                if (state[next] == Unseen) {
                    state[next] = OnWalk;
                    walk.push_back(Components::WalkStep{next, 0u});
                } else if (live[next] != 0u) {
                    live[at] = 1u;
                }
            }
        }
    }
    return live;
}

// The graph's own edges.
struct OwnEdges {
    const ControlWalk* walk;

    template<class TVisit>
    void operator()(TVisit visit) const {
        visitEdges(*walk, visit);
    }
};

// The step edges between live nodes.
struct StepEdges {
    const ControlGraph* graph;
    const pma::Vector<std::uint8_t>* live;

    template<class TVisit>
    void operator()(TVisit visit) const {
        const ControlGraph& g = *graph;
        const pma::Vector<std::uint8_t>& isLive = *live;
        for (const GraphEdge& edge : g.listEdges) {
            if (isLive[edge.from] != 0u && isLive[edge.to] != 0u && g.chunkOf[edge.from] == g.chunkOf[edge.to]) {
                visit(edge.to, edge.from);
            }
        }
        for (const GraphEdge& edge : g.gatherListEdges) {
            if (isLive[edge.from] != 0u && isLive[edge.to] != 0u) {
                visit(edge.to, edge.from);
                visit(edge.from, edge.to);
            }
        }
        for (std::uint32_t scatter = g.numControls; scatter < g.operationsEnd; ++scatter) {
            for (auto next = g.behindBegin(scatter); next != g.behindEnd(scatter); ++next) {
                if (*next < g.numControls) {
                    visitReadsOfItsChunk(g, isLive, scatter, *next, visit);
                }
            }
        }
    }

    // Each live Gather of `scatter`'s chunk reading `control`, a step edge
    // to `scatter` once.
    template<class TVisit>
    static void visitReadsOfItsChunk(const ControlGraph& g,
                                     const pma::Vector<std::uint8_t>& isLive,
                                     std::uint32_t scatter,
                                     std::uint32_t control,
                                     TVisit visit) {
        const auto begin = g.behindBegin(control);
        for (auto inputs = begin; inputs != g.behindEnd(control); ++inputs) {
            const std::uint32_t gather = g.gatherOf[*inputs - g.operationsEnd];
            const bool again = inputs != begin && *inputs == *(inputs - 1);
            if (!again && isLive[gather] != 0u && g.chunkOf[gather] == g.chunkOf[scatter]) {
                visit(gather, scatter);
            }
        }
    }
};

// The edges `edges(visit)` calls `visit(from, to)` for, laid out per node
// into `offset` and `behind` in the order they are met: one pass counting
// them, one placing them; false, nothing placed, where they do not fit the
// numbering.
template<class TEdges>
bool layOut(std::uint32_t numNodes, TEdges edges, pma::Vector<std::uint32_t>* offset, pma::Vector<std::uint32_t>* behind) {
    offset->assign(std::size_t{numNodes} + 1u, 0u);
    std::uint64_t numEdges = 0u;
    edges([offset, &numEdges](std::uint32_t from, std::uint32_t) {
        ++(*offset)[from + 1u];
        ++numEdges;
    });
    if (!numbered(numEdges)) {
        return false;
    }
    for (std::uint32_t n = 0u; n < numNodes; ++n) {
        (*offset)[n + 1u] += (*offset)[n];
    }
    behind->assign((*offset)[numNodes], 0u);
    edges([offset, behind](std::uint32_t from, std::uint32_t to) { (*behind)[(*offset)[from]++] = to; });
    for (std::uint32_t n = numNodes; n > 0u; --n) {
        (*offset)[n] = (*offset)[n - 1u];
    }
    (*offset)[0] = 0u;
    return true;
}

// The graph's own edges and then its step edges laid out; false where they
// do not fit the numbering.
bool linkEdges(ControlWalk* walk) {
    ControlGraph& graph = walk->graph;
    if (!numbered(graph.idOf.size()) || !layOut(graph.numNodes(), OwnEdges{walk}, &graph.behindOffset, &graph.behind)) {
        return false;
    }
    const auto live = liveNodes(graph, walk->ctx.alloc);
    return layOut(graph.numNodes(), StepEdges{&graph, &live}, &graph.stepOffset, &graph.stepBehind);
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
