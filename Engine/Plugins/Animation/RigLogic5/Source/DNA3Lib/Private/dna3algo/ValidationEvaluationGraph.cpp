// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationEvaluationGraph.h"

#include "dna3algo/Common.h"
#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>
#include <dna3/LODSets.h>
#include <dna3/Types.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/DirectionConstraints.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>
#include <dna3/views/PSDControls.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/Swings.h>
#include <dna3/views/TransformConstraints.h>
#include <dna3/views/Twists.h>

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <array>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

using Role = EvaluationNode::Role;

// Whether `node` is `reference` or reaches it through relays alone. Called
// from a solver's or a constraint's slots alone: three relays at most lie
// ahead of an entry there - a pose's multipliers, a control, a pose's
// outputs - or a ChainTransforms relay's exponent and its joint's component.
bool reachesThroughRelays(const EvaluationEdges& edges, const EvaluationNode& node, const EvaluationNode& reference) {
    if (node.entry()) {
        return node == reference;
    }
    const auto adjacent = edges.find(node);
    if (adjacent == edges.end()) {
        return false;
    }
    return std::any_of(adjacent->second.begin(), adjacent->second.end(), [&](const EvaluationNode& next) {
        return reachesThroughRelays(edges, next, reference);
    });
}

// The first slot `object` reads that reaches `reference` through relays.
EvaluationNode readSlotOf(const EvaluationEdges& edges, const EvaluationNode& object, const EvaluationNode& reference) {
    const auto& slots = edges.find(object)->second;
    const auto found = std::find_if(slots.begin(), slots.end(), [&](const EvaluationNode& slot) {
        return reachesThroughRelays(edges, slot, reference);
    });
    return found != slots.end() ? *found : slots.front();
}

// The finding's `unit` and `field`: the table of `object` and the column
// it reads through the slot `readSlot()` returns, asked of a solver and a
// constraint alone, whose column the slot decides.
template<class TReadSlot>
void stampReadSite(Issue& issue, const EvaluationNode& object, TReadSlot readSlot) {
    switch (object.role) {
    case Role::RBFSolver: {
        const bool joint = readSlot().role == Role::Component;
        issue.unit = joint ? "rbfSolvers" : "rbfPoses";
        issue.field = joint ? "jointIds" : "inputControlIds";
        return;
    }
    case Role::Twist:
        issue.unit = "twists";
        issue.field = "inputJointIds";
        return;
    case Role::Swing:
        issue.unit = "swings";
        issue.field = "inputJointIds";
        return;
    case Role::TransformConstraint:
    case Role::DirectionConstraint:
        issue.unit = object.role == Role::TransformConstraint ? "transformConstraints" : "directionConstraints";
        issue.field = readSlot().role == Role::Control ? "targetWeightControlIds" : "constrainedJointIds";
        return;
    case Role::MLOperation:
        issue.unit = "mlGathers";
        issue.field = "inputControlIds";
        return;
    case Role::PSDControl:
        issue.unit = "psdControls";
        issue.field = "inputControlIds";
        return;
    case Role::DeltaBlock:
    case Role::Control:
    case Role::Component:
    case Role::ChainTransforms:
    case Role::PoseMultipliers:
    case Role::PoseOutputs:
    case Role::GatheredControls:
    case Role::ControlWritersBefore:
    case Role::ControlWritersFrom:
        issue.unit = "deltaBlocks";
        issue.field = "controlIds";
        return;
    }
}

// Per LOD below dna3::kMaxNumLODs, whether a cycle may first stand there:
// where some entry's active range starts, as the intersection of the
// members' sets, when not empty, starts where one of theirs does. A LOD at
// or past the format's limit is no asset's - a span reaching it is
// LODSetBeyondDeclared's - so the walk per LOD runs kMaxNumLODs times at
// most, however many chunks state their own spans.
using RangeStarts = std::array<bool, dna3::kMaxNumLODs>;

RangeStarts rangeStartsOf(const EvaluationGraph& graph) {
    RangeStarts starts{};
    const auto mark = [&starts](std::uint32_t lod) {
        if (lod < dna3::kMaxNumLODs) {
            starts[lod] = true;
        }
    };
    for (const auto& placed : graph.activity) {
        const dna3::LODSet& set = placed.second;
        mark(set.span.first);
        for (const dna3::LODRange& gap : set.gaps) {
            if (gap.last < set.span.last) {
                mark(gap.last + 1u);
            }
        }
    }
    return starts;
}

// The graph's edges among the entries active at `lod` and the relays, read
// in place: an entry active elsewhere reads nothing, so a walk entering it
// leaves it at once.
struct EdgesAt {
    using key_type = EvaluationNode;
    using hasher = EvaluationNodeHash;

    const EvaluationGraph& graph;
    std::uint32_t lod;

    EvaluationEdges::const_iterator find(const EvaluationNode& node) const {
        return graph.activeAt(node, lod) ? graph.edges.find(node) : graph.edges.end();
    }

    EvaluationEdges::const_iterator end() const {
        return graph.edges.end();
    }
};

// The walks per LOD of a graph holding a cycle. `reported` the entries each
// entry was reported as depending on: two slots between one pair of
// entries, two LODs, or two walks entering one cycle at different members
// are two back edges. `walkedSets` the entry sets already walked, as
// activity flags in the map's order, kMaxNumLODs at most: a LOD whose set
// was walked closes no pair a walk has not reported. `active` the flags of
// the LOD at hand.
struct CyclesByLOD {
    const EvaluationGraph& graph;
    Reporter& reporter;
    pma::UnorderedMap<PersistentId, PidSet> reported;
    pma::Vector<pma::Vector<bool>> walkedSets;
    pma::Vector<bool> active;

    // Whether the entry set active at `lod` is one no walk has taken,
    // noted as taken.
    bool firstWalkOf(std::uint32_t lod) {
        active.clear();
        for (const auto& placed : graph.activity) {
            active.push_back(placed.second.activeAt(lod));
        }
        if (std::find(walkedSets.begin(), walkedSets.end(), active) != walkedSets.end()) {
            return false;
        }
        walkedSets.push_back(active);
        return true;
    }

    void walkAt(std::uint32_t lod, const pma::PolyAllocator<char>& alloc) {
        detectCycles(
            reporter,
            graph.seeds,
            EdgesAt{graph, lod},
            [](const EvaluationNode& node) { return node.entry(); },
            [&](const EvaluationNode& object, const EvaluationNode& reference) {
                const auto reverse = reported.find(reference.id);
                const bool reversed = reverse != reported.end() && reverse->second.count(object.id) != 0u;
                if (reversed || !reported[object.id].insert(reference.id).second) {
                    return;
                }
                Issue issue = makeIssue(IssueCode::EvaluationDependencyCycle, 0u, nullptr);
                stampReadSite(issue, object, [&] { return readSlotOf(graph.edges, object, reference); });
                issue.lod = lod;
                issue.object = object.id;
                issue.reference = reference.id;
                reporter.report(issue);
            },
            alloc);
    }
};

// Calls `visit(frame, index, chunk)` per chunk of each frame stating some
// LOD, `index` the frame's.
template<class TVisit>
void forEachEntryChunk(const Context& ctx, TVisit visit) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            if (activeAnywhere(frame, chunk)) {
                visit(frame, static_cast<std::uint32_t>(fx), chunk);
            }
        }
    }
}

void seed(EvaluationGraph& graph, const EvaluationNode& entry) {
    if (graph.edges.count(entry) != 0u) {
        graph.seeds.push_back(entry);
    }
}

// Seeds the entries a key column `ids` holds at `site`'s frame, chunk and
// role, in slot order.
template<class TIds>
void seedKeyed(EvaluationGraph& graph, const TIds& ids, EvaluationNode site) {
    for (LengthType s = 0; s < ids.length(); ++s) {
        site.id = ids[s];
        seed(graph, site);
    }
}

// Seeds the scatter entries of `rows` at `site`'s frame and chunk, in slot
// order.
template<class TRows>
void seedScatters(EvaluationGraph& graph, const TRows& rows, EvaluationNode site) {
    for (LengthType s = 0; s < rows.length(); ++s) {
        site.id = rows[s].mlOperationId();
        seed(graph, site);
    }
}

void addSeeds(const Context& ctx, EvaluationGraph& graph) {
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        seedKeyed(graph, frame.fragment->rbfSolvers(chunk).ids(), EvaluationNode{PersistentId{}, index, chunk, Role::RBFSolver});
    });
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        seedKeyed(graph, frame.fragment->twists(chunk).ids(), EvaluationNode{PersistentId{}, index, chunk, Role::Twist});
        seedKeyed(graph, frame.fragment->swings(chunk).ids(), EvaluationNode{PersistentId{}, index, chunk, Role::Swing});
    });
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        seedKeyed(graph,
                  frame.fragment->transformConstraints(chunk).ids(),
                  EvaluationNode{PersistentId{}, index, chunk, Role::TransformConstraint});
        seedKeyed(graph,
                  frame.fragment->directionConstraints(chunk).ids(),
                  EvaluationNode{PersistentId{}, index, chunk, Role::DirectionConstraint});
    });
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        const EvaluationNode site{PersistentId{}, index, chunk, Role::MLOperation};
        seedScatters(graph, frame.fragment->mlControlScatters(chunk).controlScatters(), site);
        seedScatters(graph, frame.fragment->mlTransformScatters(chunk).transformScatters(), site);
    });
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        seedKeyed(graph,
                  frame.fragment->psdControls(chunk).ids(),
                  EvaluationNode{PersistentId{}, index, chunk, Role::PSDControl});
    });
    forEachEntryChunk(ctx, [&graph](const Frame& frame, std::uint32_t index, std::uint32_t chunk) {
        const auto blocks = frame.fragment->deltaBlocks(chunk).blocks();
        for (LengthType b = 0; b < blocks.length(); ++b) {
            seed(graph, deltaBlockNode(blocks[b].deltaGroupId(), index, chunk));
        }
    });
}

// One LOD-free pass first: a graph without a cycle has none at any LOD, and
// only a graph with one pays the walk per LOD.
void reportCycles(const Context& ctx, Reporter& reporter, const EvaluationGraph& graph) {
    if (graph.seeds.empty()) {
        return;
    }
    bool cyclic = false;
    detectCycles(
        reporter,
        graph.seeds,
        graph.edges,
        [](const EvaluationNode& node) { return node.entry(); },
        [&](const EvaluationNode&, const EvaluationNode&) { cyclic = true; },
        ctx.alloc);
    if (!cyclic) {
        return;
    }
    CyclesByLOD cycles{graph,
                       reporter,
                       impl::makeHashed<pma::UnorderedMap<PersistentId, PidSet>>(ctx.alloc),
                       impl::makeVec<pma::Vector<bool>>(ctx.alloc),
                       impl::makeVec<bool>(ctx.alloc)};
    cycles.active.reserve(graph.activity.size());
    const RangeStarts starts = rangeStartsOf(graph);
    for (std::uint32_t lod = 0u; lod < dna3::kMaxNumLODs && reporter.keepWalking(); ++lod) {
        if (starts[lod] && cycles.firstWalkOf(lod)) {
            cycles.walkAt(lod, ctx.alloc);
        }
    }
}

}  // namespace

void checkEvaluationDependencyCycles(const Context& ctx, Reporter& reporter) {
    if (!reporter.keepWalking()) {
        return;
    }
    EvaluationGraph graph{ctx.alloc};
    const ChunkClosureReads closureReads = addEvaluationEdges(ctx, graph);
    addSeeds(ctx, graph);
    reportCycles(ctx, reporter, graph);
    if (!closureReads.numbered) {
        reporter.clearFrame();
        reporter.report(makeIssue(IssueCode::NumMLScatterReach, 0u, "dependencyOperationIds"));
    }
    if (closureReads.numReads > kMaxNumMLChunkClosureReads) {
        reporter.setFrame(*ctx.frames[closureReads.frame].fragment);
        Issue issue = makeIssue(IssueCode::NumMLChunkClosureReads, closureReads.chunk, "inputControlIds");
        issue.subIndex = static_cast<LengthType>(closureReads.numReads);
        issue.measure = static_cast<float>(kMaxNumMLChunkClosureReads);
        reporter.report(issue);
    }
}

}  // namespace validation

}  // namespace dna3algo
