// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/ValidationContext.h"

#include <dna3/Types.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

// An op's stored type; Invalid past the column.
dna3::MLOperationType operationTypeAt(const Context& ctx, const ObjectSlot& at);

// The op's dependency list (empty past the column).
n2io::Buffer<const PersistentId> dependenciesAt(const Context& ctx, const ObjectSlot& at);

// The configuration row of `op` in the unit `type` selects; null when no row
// names it.
const ObjectSlot* configurationOf(const MLIndex& index, PersistentId op, dna3::MLOperationType type);

constexpr std::uint32_t kNoComponent = ~std::uint32_t{0u};

constexpr std::uint32_t kNoChunk = ~std::uint32_t{0u} - 1u;

using PidToNode = pma::UnorderedMap<PersistentId, std::uint32_t>;

// An edge of the graph: `to` runs behind `from`.
struct GraphEdge {
    std::uint32_t from;
    std::uint32_t to;
};

// The graph the check walks, its nodes numbered in this order: the ML
// controls a configuring ControlScatter entry writes; the frame's
// operations, each the slot of its id in its chunk's table; per (naming
// chunk, Gather of another chunk) a copy, of the naming chunk; per Gather
// reading a written control its inputs node, of no chunk. Per node the
// nodes behind it: behind a control the inputs nodes of the Gathers reading
// it, once per input; behind an inputs node its Gather and the Gather's
// copies; behind an operation each control it writes, once per position,
// and the operations whose lists name it, a copy for a Gather of another
// chunk. One node per written control, operation, Gather and (chunk,
// Gather) named across, one edge per list entry, scatter position, Gather
// input, copy and inputs node at most: 4 bytes each, beside `listEdges` (8 bytes per
// list entry), the map numbering the nodes and the one memoizing which
// chunk's set holds another's. Nodes and edges are numbered in 32 bits, the
// last two values reserved: a frame whose nodes or edges do not fit is
// left unchecked before a number past them indexes an array or the edges
// size one.
struct ControlGraph {
    pma::Vector<PersistentId> idOf;
    pma::Vector<std::uint32_t> chunkOf;
    // Per node past the operations: the Gather's node.
    pma::Vector<std::uint32_t> gatherOf;
    // Per operation node: its inputs node, and the entries of its chunk
    // configuring it, counted up to two, two where another slot holds its id.
    pma::Vector<std::uint32_t> inputsOf;
    pma::Vector<std::uint8_t> numEntries;
    pma::Vector<GraphEdge> listEdges;
    pma::Vector<std::uint32_t> behindOffset;
    pma::Vector<std::uint32_t> behind;
    PidToNode nodes;
    std::uint32_t numControls;
    std::uint32_t operationsEnd;
    std::uint32_t copiesEnd;

    explicit ControlGraph(const pma::PolyAllocator<char>& alloc) :
        idOf{impl::makeVec<PersistentId>(alloc)},
        chunkOf{impl::makeVec<std::uint32_t>(alloc)},
        gatherOf{impl::makeVec<std::uint32_t>(alloc)},
        inputsOf{impl::makeVec<std::uint32_t>(alloc)},
        numEntries{impl::makeVec<std::uint8_t>(alloc)},
        listEdges{impl::makeVec<GraphEdge>(alloc)},
        behindOffset{impl::makeVec<std::uint32_t>(alloc)},
        behind{impl::makeVec<std::uint32_t>(alloc)},
        nodes{impl::makeHashed<PidToNode>(alloc)},
        numControls{0u},
        operationsEnd{0u},
        copiesEnd{0u} {
    }

    std::uint32_t numNodes() const {
        return static_cast<std::uint32_t>(idOf.size());
    }

    // The node of the operation `id`, kNoComponent where none.
    std::uint32_t operationNodeOf(PersistentId id) const {
        const auto found = nodes.find(id);
        return found == nodes.end() || found->second < numControls ? kNoComponent : found->second;
    }

    // The node of the written control `id`, kNoComponent where none.
    std::uint32_t controlNodeOf(PersistentId id) const {
        const auto found = nodes.find(id);
        return found == nodes.end() || found->second >= numControls ? kNoComponent : found->second;
    }

    pma::Vector<std::uint32_t>::const_iterator behindBegin(std::uint32_t node) const {
        return behind.begin() + static_cast<std::ptrdiff_t>(behindOffset[node]);
    }

    pma::Vector<std::uint32_t>::const_iterator behindEnd(std::uint32_t node) const {
        return behind.begin() + static_cast<std::ptrdiff_t>(behindOffset[node + 1u]);
    }

    // The node `k`-th behind `node`; kNoComponent past them.
    std::uint32_t behindAt(std::uint32_t node, std::uint32_t k) const {
        const std::uint32_t own = behindOffset[node + 1u] - behindOffset[node];
        return k < own ? behind[behindOffset[node] + k] : kNoComponent;
    }

    void add(PersistentId id, std::uint32_t chunk) {
        nodes[id] = numNodes();
        idOf.push_back(id);
        chunkOf.push_back(chunk);
    }

    std::uint32_t addFor(std::uint32_t gather, std::uint32_t chunk) {
        const std::uint32_t added = numNodes();
        idOf.push_back(idOf[gather]);
        chunkOf.push_back(chunk);
        gatherOf.push_back(gather);
        return added;
    }
};

// Whether `n` nodes, or edges, fit the graph's 32-bit numbering.
inline bool numbered(std::uint64_t n) {
    return n < kNoChunk;
}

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

// The frame the check walks and its graph.
struct ControlWalk {
    const Context& ctx;
    std::uint32_t frameIndex;
    ControlGraph graph;
};

// A position of a ControlScatter entry: the write a finding names, `scatter`
// the entry's operation node, `chunk` the chunk holding the entry.
struct ControlWrite {
    std::uint32_t scatter;
    std::uint32_t chunk;
    LengthType entry;
    LengthType position;
};

// Tarjan's strongly connected components of the nodes `inside` holds,
// numbered into `component`
// (kNoComponent outside), walked by an explicit stack whose depth is the
// number of nodes at most. `chunkOf` of the result: per component the chunk
// of its operations, or kNoComponent where they span two chunks or more.
struct Components {
    struct WalkStep {
        std::uint32_t node;
        std::uint32_t edge;
    };

    pma::Vector<std::uint32_t> component;
    pma::Vector<std::uint32_t> chunkOf;
    pma::Vector<std::uint32_t> order;
    pma::Vector<std::uint32_t> low;
    pma::Vector<std::uint32_t> held;
    pma::Vector<WalkStep> walk;
    std::uint32_t numOrdered;

    explicit Components(const pma::PolyAllocator<char>& alloc) :
        component{impl::makeVec<std::uint32_t>(alloc)},
        chunkOf{impl::makeVec<std::uint32_t>(alloc)},
        order{impl::makeVec<std::uint32_t>(alloc)},
        low{impl::makeVec<std::uint32_t>(alloc)},
        held{impl::makeVec<std::uint32_t>(alloc)},
        walk{impl::makeVec<WalkStep>(alloc)},
        numOrdered{0u} {
    }

    void number(const ControlGraph& graph, const pma::Vector<std::uint8_t>& inside) {
        const std::uint32_t numNodes = graph.numNodes();
        component.assign(numNodes, kNoComponent);
        order.assign(numNodes, kNoComponent);
        low.assign(numNodes, 0u);
        chunkOf.clear();
        held.clear();
        numOrdered = 0u;
        for (std::uint32_t root = 0u; root < numNodes; ++root) {
            if (inside[root] != 0u && order[root] == kNoComponent) {
                walkFrom(graph, inside, root);
            }
        }
    }

    // Whether component `at` holds operations of two chunks or more.
    bool spans(std::uint32_t at) const {
        return at != kNoComponent && chunkOf[at] == kNoComponent;
    }

private:
    void walkFrom(const ControlGraph& graph, const pma::Vector<std::uint8_t>& inside, std::uint32_t root) {
        enter(root);
        while (!walk.empty()) {
            const std::uint32_t at = walk.back().node;
            const std::uint32_t next = graph.behindAt(at, walk.back().edge);
            if (next != kNoComponent) {
                ++walk.back().edge;
                step(inside, at, next);
                continue;
            }
            walk.pop_back();
            if (!walk.empty()) {
                low[walk.back().node] = std::min(low[walk.back().node], low[at]);
            }
            if (low[at] == order[at]) {
                close(graph, at);
            }
        }
    }

    void step(const pma::Vector<std::uint8_t>& inside, std::uint32_t at, std::uint32_t next) {
        if (inside[next] == 0u) {
            return;
        }
        if (order[next] == kNoComponent) {
            enter(next);
        } else if (component[next] == kNoComponent) {
            low[at] = std::min(low[at], order[next]);
        }
    }

    void enter(std::uint32_t at) {
        order[at] = numOrdered;
        low[at] = numOrdered;
        ++numOrdered;
        held.push_back(at);
        walk.push_back(WalkStep{at, 0u});
    }

    void close(const ControlGraph& graph, std::uint32_t root) {
        const auto numbered = static_cast<std::uint32_t>(chunkOf.size());
        std::uint32_t chunk = kNoChunk;
        std::uint32_t member = kNoComponent;
        while (member != root) {
            member = held.back();
            held.pop_back();
            component[member] = numbered;
            const std::uint32_t own = graph.chunkOf[member];
            if (own != kNoChunk && chunk != kNoComponent) {
                chunk = (chunk == kNoChunk || chunk == own) ? own : kNoComponent;
            }
        }
        chunkOf.push_back(chunk);
    }
};

// The operation `op` of frame `frame`; null where the asset holds none there.
const ObjectSlot* operationIn(const MLIndex& index, PersistentId op, std::uint32_t frame);

// The list of the operation at `at` the list walks read: none for a
// Gather, whose own list carries nothing.
inline n2io::Buffer<const PersistentId> walkedDependenciesAt(const Context& ctx, const ObjectSlot& at) {
    return operationTypeAt(ctx, at) == dna3::MLOperationType::Gather ? n2io::Buffer<const PersistentId>{}
                                                                     : dependenciesAt(ctx, at);
}

// Calls `visit(named, slot)` per entry of `list`, the walkedDependenciesAt
// of an operation of frame `frame`, naming an operation of that frame.
template<class TVisit>
void forEachNamedOperation(const Context& ctx, n2io::Buffer<const PersistentId> list, std::uint32_t frame, TVisit visit) {
    for (LengthType k = 0; k < list.length(); ++k) {
        const ObjectSlot* named = operationIn(ctx.mlIndex(), list[k], frame);
        if (named != nullptr) {
            visit(list[k], *named);
        }
    }
}

// The operations the list walks from the scatters' own operations enter,
// as a ControlGraph of operations alone numbered in walk order, each
// behind the operations whose lists name it, with Tarjan's components of
// it, a component's members contiguous in `members`.
struct OperationReach {
    ControlGraph graph;
    pma::Vector<ObjectSlot> slots;
    Components components;
    pma::Vector<std::uint32_t> memberOffset;
    pma::Vector<std::uint32_t> members;

    explicit OperationReach(const pma::PolyAllocator<char>& alloc) :
        graph{alloc},
        slots{impl::makeVec<ObjectSlot>(alloc)},
        components{alloc},
        memberOffset{impl::makeVec<std::uint32_t>(alloc)},
        members{impl::makeVec<std::uint32_t>(alloc)} {
    }

    // The component of `op`, an operation the reach holds.
    std::uint32_t componentOf(PersistentId op) const;
};

// Numbers into `reach`, never null, `op`, at `at`, and every operation the
// walk of the lists from it enters, depth first.
void enterReach(const Context& ctx, OperationReach* reach, PersistentId op, const ObjectSlot& at);

// Writes `reach`, never null: `graph.behind` of its numbered operations,
// then their components and each component's members; false, components
// unnumbered, where its nodes or edges do not fit the numbering.
bool numberReach(const Context& ctx, OperationReach* reach);

// Whether `row` is the configuration row of `op`, an operation of `type`.
bool configures(const Context& ctx, const MLIndex& index, PersistentId op, dna3::MLOperationType type, const ObjectSlot& row);

// Whether `node` is an operation `numEntries` holds below two: the engine
// reads the last of two entries, dna3algo the first, and the engine
// resolves an id two slots hold in the naming chunk's own table first,
// dna3algo to the first slot, so an operation of two carries nothing
// (MLOperationConfigurationDuplicate's, DuplicateDefinition's).
bool carries(const ControlGraph& graph, std::uint32_t node);

// The outputs of the ControlScatter entry `write` names.
n2io::Buffer<const PersistentId> outputsOf(const ControlWalk& walk, const ControlWrite& write);

// The graph of the frame where a Gather reads a written control; false
// where none does, or where the graph does not fit its numbering.
bool buildGraph(ControlWalk* walk);

// Calls `visit(write)` for each configuring ControlScatter entry of chunk `c`
// whose operation carries, `write.position` 0.
template<class TVisit>
void visitChunkScatters(const ControlWalk& walk, std::uint32_t c, TVisit visit) {
    const Frame& frame = walk.ctx.frames[walk.frameIndex];
    const std::uint32_t unitId = frame.chunkIds[c];
    const auto entries = frame.fragment->mlControlScatters(unitId).controlScatters();
    const auto numEntries = entries.length();
    for (LengthType s = 0; s < numEntries; ++s) {
        const PersistentId op = entries[s].mlOperationId();
        const std::uint32_t scatter = walk.graph.operationNodeOf(op);
        const ObjectSlot at{walk.frameIndex, unitId, s};
        if (carries(walk.graph, scatter) &&
            configures(walk.ctx, walk.ctx.mlIndex(), op, dna3::MLOperationType::ControlScatter, at)) {
            visit(ControlWrite{scatter, c, s, 0u});
        }
    }
}

}  // namespace validation

}  // namespace dna3algo
