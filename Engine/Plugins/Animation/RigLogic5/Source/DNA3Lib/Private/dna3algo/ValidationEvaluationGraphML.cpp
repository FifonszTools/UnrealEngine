// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationEvaluationGraph.h"

#include "dna3algo/Common.h"
#include "dna3algo/ValidationContext.h"
#include "dna3algo/ValidationML.h"

#include <dna3/Fragment.h>
#include <dna3/LODSets.h>
#include <dna3/Types.h>
#include <dna3/views/MLControlScatterProxy.h>
#include <dna3/views/MLControlScatters.h>
#include <dna3/views/MLGatherProxy.h>
#include <dna3/views/MLGathers.h>
#include <dna3/views/MLTransformScatterProxy.h>
#include <dna3/views/MLTransformScatters.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

using Role = EvaluationNode::Role;
using ControlScatterRow = n2io::Proxy<const dna3::MLControlScatter>;
using TransformScatterRow = n2io::Proxy<const dna3::MLTransformScatter>;

constexpr std::uint32_t kEveryStep = ~std::uint32_t{0u};

EvaluationNode stepOf(const EvaluationNode& entry) {
    return EvaluationNode{PersistentId{}, entry.frame, entry.detail, Role::MLOperation};
}

// A component the search enters from `parent`, kNoComponent for the
// entry's own; `leaving` once its lists are walked.
struct ClosureVisit {
    std::uint32_t component;
    std::uint32_t parent;
    bool leaving;
};

// One step's search of its scatters' closures, each component once a step,
// depth first: `marks` per component the last step entering it, numbered
// `serial`; `reaches` per component entered under `serial` whether its
// closure holds a Gather input the step writes, final once it is left. The
// sets form no cycle, so a set entered by an earlier scatter of the step
// was left before.
struct ClosureSearch {
    pma::Vector<std::size_t> marks;
    pma::Vector<std::uint8_t> reaches;
    pma::Vector<ClosureVisit> visits;
    std::size_t serial;
};

// One step's writers of a control, positions `first` to ahead of `past` of
// its writer list: addMLOperationWrites, the one writer of ML operations,
// enters a step's scatters together.
struct StepWriters {
    std::size_t first;
    std::size_t past;
};

using StepWritersMap = impl::Map<EvaluationNode, StepWriters, EvaluationNodeHash>;

// The relays of the scatters' reads, each entered once: `set` the LODs of
// the scatter entry whose relays are entered, `step` the frame and chunk
// keying them. `writingSteps` the chunks an ML operation of which writes a
// control a Gather of the reach reads, `stepWriters` their writers of each
// such control, keyed by the control at their frame and chunk; `ownReads`
// per relay keyed by such a chunk and searched under the ceiling whether it
// reaches a control the chunk writes.
struct GatheredReads {
    const Context& ctx;
    EvaluationGraph& graph;
    const OperationReach& reach;
    EvaluationNodeSet entered;
    EvaluationNodeSet writingSteps;
    StepWritersMap stepWriters;
    impl::Map<EvaluationNode, bool, EvaluationNodeHash> ownReads;
    pma::Vector<std::uint32_t> pending;
    ClosureSearch search;
    ChunkClosureReads closureReads;
    dna3::LODSet set;
    EvaluationNode step;

    EvaluationNode relayOf(std::uint32_t component) const {
        const PersistentId first = reach.graph.idOf[reach.members[reach.memberOffset[component]]];
        return EvaluationNode{first, step.frame, step.detail, Role::GatheredControls};
    }

    // Calls `visit(control)` per input of the Gather numbered `node` of the
    // reach; none for another operation.
    template<class TVisit>
    void forEachGatherInput(std::uint32_t node, TVisit visit) const {
        if (operationTypeAt(ctx, reach.slots[node]) != dna3::MLOperationType::Gather) {
            return;
        }
        const ObjectSlot* gather = configurationOf(ctx.mlIndex(), reach.graph.idOf[node], dna3::MLOperationType::Gather);
        if (gather == nullptr) {
            return;
        }
        const auto rows = ctx.frames[gather->frame].fragment->mlGathers(gather->unitId).gathers();
        const auto inputs = rows[gather->ordinal].inputControlIds();
        for (LengthType k = 0; k < inputs.length(); ++k) {
            visit(inputs[k]);
        }
    }

    // Calls `visit(other)` per component `list`, the walkedDependenciesAt of
    // a member of `component` of frame `frame`, names, itself excluded.
    template<class TVisit>
    void forEachNamedComponent(std::uint32_t component,
                               n2io::Buffer<const PersistentId> list,
                               std::uint32_t frame,
                               TVisit visit) const {
        forEachNamedOperation(ctx, list, frame, [&](PersistentId named, const ObjectSlot&) {
            const std::uint32_t other = reach.componentOf(named);
            if (other != component) {
                visit(other);
            }
        });
    }

    void noteWritingSteps() {
        auto seen = impl::makeHashed<EvaluationNodeSet>(ctx.alloc);
        for (std::uint32_t node = 0u; node < reach.graph.numNodes(); ++node) {
            forEachGatherInput(node, [&](PersistentId control) {
                const auto found = graph.edges.find(controlNode(control));
                if (found == graph.edges.end() || !seen.insert(found->first).second) {
                    return;
                }
                noteWriters(control, found->second);
            });
        }
    }

    void noteWriters(PersistentId control, const pma::Vector<EvaluationNode>& writers) {
        for (std::size_t w = 0u; w < writers.size(); ++w) {
            if (writers[w].role != Role::MLOperation) {
                continue;
            }
            writingSteps.insert(stepOf(writers[w]));
            const EvaluationNode key{control, writers[w].frame, writers[w].detail, Role::Control};
            const StepWriters fresh{w, w};
            StepWriters& run = stepWriters.emplace(key, fresh).first->second;
            assert(run.past == w);
            run.past = w + 1u;
        }
    }

    // Walks from `component` each set the search of `step` has not entered,
    // counting into `closureReads` each Gather input and list entry of a set
    // it enters, the entries naming the set itself or no operation of its
    // frame included; false where the count passed the ceiling, `reaches`
    // then not final.
    bool searchFrom(std::uint32_t component) {
        search.visits.push_back(ClosureVisit{component, kNoComponent, false});
        while (!search.visits.empty()) {
            const ClosureVisit at = search.visits.back();
            search.visits.pop_back();
            if (at.leaving || search.marks[at.component] == search.serial) {
                passUp(at);
            } else if (!enterSearched(at)) {
                search.visits.clear();
                return false;
            }
        }
        return true;
    }

    void passUp(const ClosureVisit& at) {
        if (at.parent != kNoComponent && search.reaches[at.component] != 0u) {
            search.reaches[at.parent] = 1u;
        }
    }

    // Enters `at`'s set: whether one of its Gathers reads a control `step`
    // writes, and the sets its lists name queued ahead of leaving it; false
    // where the count passed the ceiling.
    bool enterSearched(const ClosureVisit& at) {
        const std::uint32_t component = at.component;
        search.marks[component] = search.serial;
        search.reaches[component] = 0u;
        search.visits.push_back(ClosureVisit{component, at.parent, true});
        bool walking = true;
        for (std::uint32_t m = reach.memberOffset[component]; m < reach.memberOffset[component + 1u] && walking; ++m) {
            const std::uint32_t node = reach.members[m];
            const ObjectSlot& slot = reach.slots[node];
            const auto list = walkedDependenciesAt(ctx, slot);
            forEachGatherInput(node, [&](PersistentId control) {
                walking = walking && take(1u);
                if (walking && writersOfStep(control) != nullptr) {
                    search.reaches[component] = 1u;
                }
            });
            walking = walking && take(list.length());
            if (walking) {
                forEachNamedComponent(component, list, slot.frame, [&](std::uint32_t other) {
                    search.visits.push_back(ClosureVisit{other, component, false});
                });
            }
        }
        return walking;
    }

    // Counts `cells` more, as one by one to the first past the ceiling,
    // where the count stops.
    bool take(std::uint64_t cells) {
        closureReads.numReads = std::min(closureReads.numReads + cells, std::uint64_t{kMaxNumMLChunkClosureReads} + 1u);
        return !pastCeiling();
    }

    // `step`'s writers of `control`, a Gather input of the reach; null
    // where it writes none.
    const StepWriters* writersOfStep(PersistentId control) const {
        const auto found = stepWriters.find(EvaluationNode{control, step.frame, step.detail, Role::Control});
        return found == stepWriters.end() ? nullptr : &found->second;
    }

    // `relay` -> `control` where relays of every step read it or no ML
    // operation of `step` writes it, else -> the relays of its writers
    // ahead of `step`'s and from past them on.
    void readControl(const EvaluationNode& relay, PersistentId control) {
        const auto found = graph.edges.find(controlNode(control));
        if (found == graph.edges.end()) {
            return;
        }
        const StepWriters* own = writersOfStep(control);
        if (own == nullptr) {
            graph.reads(relay, set, controlNode(control));
            return;
        }
        const std::size_t numWriters = found->second.size();
        if (own->first != 0u) {
            graph.reads(relay, set, graph.writersBefore(control, own->first, set));
        }
        if (own->past != numWriters) {
            graph.reads(relay, set, graph.writersFrom(control, own->past, set));
        }
    }

    bool pastCeiling() const {
        return closureReads.numReads > kMaxNumMLChunkClosureReads;
    }

    // Searches, while `closureReads` stays under the ceiling, the closure of
    // `entry`'s operation for a control its chunk writes where the chunk
    // writes a control a Gather of the reach reads, the answer into
    // `ownReads`. A chunk's scatters come together.
    void searchClosure(const EvaluationNode& entry) {
        if (pastCeiling() || operationIn(ctx.mlIndex(), entry.id, entry.frame) == nullptr) {
            return;
        }
        if (!(stepOf(entry) == step)) {
            step = stepOf(entry);
            ++search.serial;
        }
        if (writingSteps.count(step) == 0u) {
            return;
        }
        const std::uint32_t component = reach.componentOf(entry.id);
        closureReads.frame = entry.frame;
        closureReads.chunk = entry.detail;
        if (searchFrom(component)) {
            const EvaluationNode relay = relayOf(component);
            ownReads[relay] = search.reaches[component] != 0u;
        }
    }

    // `entry` -> the relay of its operation's component, entering every
    // relay it reaches first, where its relay reads something.
    void read(const EvaluationNode& entry, const dna3::LODSet& entrySet) {
        if (operationIn(ctx.mlIndex(), entry.id, entry.frame) == nullptr) {
            return;
        }
        set = entrySet;
        step = stepOf(entry);
        const std::uint32_t component = reach.componentOf(entry.id);
        if (!keyRelays(component)) {
            return;
        }
        enter(component);
        while (!pending.empty()) {
            const std::uint32_t next = pending.back();
            pending.pop_back();
            addRelayEdges(next);
        }
        if (graph.edges.count(relayOf(component)) != 0u) {
            graph.reads(entry, set, relayOf(component));
        }
    }

    // Whether the relays of `component` are entered for `step`: keyed by
    // `step` where its closure reaches a control the step writes, else by
    // every step; none where the step writes a control a Gather of the
    // reach reads and the ceiling stopped its search or its closure reaches
    // such a control past the ceiling.
    bool keyRelays(std::uint32_t component) {
        if (writingSteps.count(step) != 0u) {
            const auto found = ownReads.find(relayOf(component));
            if (found == ownReads.end() || (found->second && pastCeiling())) {
                return false;
            }
            if (found->second) {
                return true;
            }
        }
        step.frame = kEveryStep;
        step.detail = kEveryStep;
        return true;
    }

    void enter(std::uint32_t component) {
        if (entered.insert(relayOf(component)).second) {
            pending.push_back(component);
        }
    }

    // The relay of `component` -> each control its Gathers read, and the
    // relay of each other component its members' lists name.
    void addRelayEdges(std::uint32_t component) {
        const EvaluationNode relay = relayOf(component);
        for (std::uint32_t m = reach.memberOffset[component]; m < reach.memberOffset[component + 1u]; ++m) {
            const ObjectSlot& at = reach.slots[reach.members[m]];
            forEachGatherInput(reach.members[m], [&](PersistentId control) { readControl(relay, control); });
            forEachNamedComponent(component, walkedDependenciesAt(ctx, at), at.frame, [&](std::uint32_t other) {
                graph.reads(relay, set, relayOf(other));
                enter(other);
            });
        }
    }
};

// Calls `visitControls(entry, set, row)` per ControlScatter entry and
// `visitTransforms(entry, set, row)` per TransformScatter entry of each
// chunk stating some LOD, the entry keyed by its operation.
template<class TControls, class TTransforms>
void forEachMLScatter(const Context& ctx, TControls visitControls, TTransforms visitTransforms) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const auto index = static_cast<std::uint32_t>(fx);
        for (const auto chunk : frame.chunkIds) {
            if (!activeAnywhere(frame, chunk)) {
                continue;
            }
            const dna3::LODSet set = entryActivity(frame, chunk);
            const auto controls = frame.fragment->mlControlScatters(chunk).controlScatters();
            for (LengthType s = 0; s < controls.length(); ++s) {
                visitControls(EvaluationNode{controls[s].mlOperationId(), index, chunk, Role::MLOperation}, set, controls[s]);
            }
            const auto transforms = frame.fragment->mlTransformScatters(chunk).transformScatters();
            for (LengthType s = 0; s < transforms.length(); ++s) {
                visitTransforms(EvaluationNode{transforms[s].mlOperationId(), index, chunk, Role::MLOperation},
                                set,
                                transforms[s]);
            }
        }
    }
}

// Whether a Gather reads a control some entry writes: else no scatter reads
// one, and no list is walked.
bool anyGatherReadsAWrittenControl(const Context& ctx, const EvaluationGraph& graph) {
    if (!graph.controlWritten || ctx.mlIndex().gathers.empty()) {
        return false;
    }
    for (const Frame& frame : ctx.frames) {
        for (const auto chunk : frame.chunkIds) {
            const auto gathers = frame.fragment->mlGathers(chunk).gathers();
            for (LengthType g = 0; g < gathers.length(); ++g) {
                const auto inputs = gathers[g].inputControlIds();
                for (LengthType k = 0; k < inputs.length(); ++k) {
                    if (graph.written(controlNode(inputs[k]))) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

}  // namespace

void addMLOperationWrites(const Context& ctx, EvaluationGraph& graph) {
    const MLIndex& index = ctx.mlIndex();
    if (index.controlScatters.empty() && index.transformScatters.empty()) {
        return;
    }
    const auto writesControls = [&](const EvaluationNode& entry, const dna3::LODSet& set, const ControlScatterRow& row) {
        const auto outputs = row.outputMLControlIds();
        for (LengthType k = 0; k < outputs.length(); ++k) {
            graph.writes(entry, set, controlNode(outputs[k]));
        }
    };
    const auto writesComponents = [&](const EvaluationNode& entry, const dna3::LODSet& set, const TransformScatterRow& row) {
        const auto joints = row.outputJointIds();
        const auto attributes = row.outputAttributes();
        const auto numRows = std::min(joints.length(), attributes.length());
        for (LengthType r = 0; r < numRows; ++r) {
            const EvaluationNode component = componentNode(joints[r], attributes[r]);
            if (graph.read.count(component) != 0u) {
                graph.writes(entry, set, component);
            }
        }
    };
    forEachMLScatter(ctx, writesControls, writesComponents);
}

ChunkClosureReads addMLOperationReads(const Context& ctx, EvaluationGraph& graph) {
    const MLIndex& index = ctx.mlIndex();
    if ((index.controlScatters.empty() && index.transformScatters.empty()) || !anyGatherReadsAWrittenControl(ctx, graph)) {
        return ChunkClosureReads{0u, 0u, 0u, true};
    }
    OperationReach reach{ctx.alloc};
    const auto entersReach = [&](const EvaluationNode& entry) {
        const ObjectSlot* at = operationIn(index, entry.id, entry.frame);
        if (at != nullptr) {
            enterReach(ctx, &reach, entry.id, *at);
        }
    };
    forEachMLScatter(
        ctx,
        [&](const EvaluationNode& entry, const dna3::LODSet&, const ControlScatterRow&) { entersReach(entry); },
        [&](const EvaluationNode& entry, const dna3::LODSet&, const TransformScatterRow&) { entersReach(entry); });
    if (!numberReach(ctx, &reach)) {
        return ChunkClosureReads{0u, 0u, 0u, false};
    }
    GatheredReads reads{ctx,
                        graph,
                        reach,
                        impl::makeHashed<EvaluationNodeSet>(ctx.alloc),
                        impl::makeHashed<EvaluationNodeSet>(ctx.alloc),
                        impl::makeHashed<StepWritersMap>(ctx.alloc),
                        impl::makeHashed<impl::Map<EvaluationNode, bool, EvaluationNodeHash>>(ctx.alloc),
                        impl::makeVec<std::uint32_t>(ctx.alloc),
                        ClosureSearch{impl::makeVec<std::size_t>(ctx.alloc),
                                      impl::makeVec<std::uint8_t>(ctx.alloc),
                                      impl::makeVec<ClosureVisit>(ctx.alloc),
                                      1u},
                        ChunkClosureReads{0u, 0u, 0u, true},
                        dna3::LODSet{},
                        EvaluationNode{}};
    reads.noteWritingSteps();
    if (!reads.writingSteps.empty()) {
        reads.search.marks.assign(reach.components.chunkOf.size(), 0u);
        reads.search.reaches.assign(reach.components.chunkOf.size(), 0u);
        forEachMLScatter(
            ctx,
            [&](const EvaluationNode& entry, const dna3::LODSet&, const ControlScatterRow&) { reads.searchClosure(entry); },
            [&](const EvaluationNode& entry, const dna3::LODSet&, const TransformScatterRow&) { reads.searchClosure(entry); });
    }
    forEachMLScatter(
        ctx,
        [&](const EvaluationNode& entry, const dna3::LODSet& set, const ControlScatterRow&) { reads.read(entry, set); },
        [&](const EvaluationNode& entry, const dna3::LODSet& set, const TransformScatterRow&) { reads.read(entry, set); });
    return reads.closureReads;
}

}  // namespace validation

}  // namespace dna3algo
