// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationEvaluationGraph.h"

#include "dna3algo/Common.h"
#include "dna3algo/ValidationContext.h"

#include <dna3/Fragment.h>
#include <dna3/LODSets.h>
#include <dna3/Types.h>
#include <dna3/types/Objects.h>
#include <dna3/views/DeltaBlockProxy.h>
#include <dna3/views/DeltaBlocks.h>
#include <dna3/views/PSDControls.h>
#include <dna3/views/RBFSolvers.h>
#include <dna3/views/Swings.h>
#include <dna3/views/Twists.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3algo {

namespace validation {

namespace {

using Role = EvaluationNode::Role;

// Each solver -> each driver row's component, whatever its poses resolve
// to: a solver reads its driver joints however few of its poses a frame
// holds.
void addRBFSolverDriverReads(EvaluationGraph& graph, const Frame& frame, const EntryChunk& placed) {
    const auto solvers = frame.fragment->rbfSolvers(placed.chunk);
    const auto ids = solvers.ids();
    const auto jointIds = solvers.jointIds();
    const auto attributes = solvers.attributes();
    for (LengthType s = 0; s < ids.length(); ++s) {
        if (isNull(ids[s])) {
            continue;
        }
        const EvaluationNode lister = placed.entryOf(ids[s], Role::RBFSolver);
        const auto joints = impl::rowOf(jointIds, s);
        const auto rows = impl::rowOf(attributes, s);
        const auto numRows = std::min(joints.length(), rows.length());
        for (LengthType r = 0; r < numRows; ++r) {
            graph.reads(lister, placed.set, componentNode(joints[r], rows[r]));
        }
    }
}

// Solver -> the multipliers of each pose it lists -> each control they
// name; control -> the outputs of each pose writing it -> each solver
// listing that pose. A pose's cells enter at its first listing and every
// later listing is one edge each way, so the graph is linear in the
// listings and the cells however many solvers share a pose.
void addRBFSolverEdges(const Context& ctx, EvaluationGraph& graph) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const auto index = static_cast<std::uint32_t>(fx);
        for (const auto chunk : frame.chunkIds) {
            if (!activeAnywhere(frame, chunk)) {
                continue;
            }
            const EntryChunk placed{index, chunk, entryActivity(frame, chunk)};
            addRBFSolverDriverReads(graph, frame, placed);
            const dna3::LODSet& set = placed.set;
            forEachListedPose(ctx, frame, chunk, [&](PersistentId solver, LengthType, LengthType, const ListedPose& pose) {
                const EvaluationNode lister = placed.entryOf(solver, Role::RBFSolver);
                const auto holder = static_cast<std::uint32_t>(frameIndexOf(ctx, *pose.holder));
                const EvaluationNode multiplied{pose.id, holder, 0u, Role::PoseMultipliers};
                const EvaluationNode writing{pose.id, holder, 0u, Role::PoseOutputs};
                if (!graph.written(writing)) {
                    const auto outputs = impl::rowOf(pose.outputRBFControlIds, pose.slot);
                    for (LengthType k = 0; k < outputs.length(); ++k) {
                        graph.writes(writing, set, controlNode(outputs[k]));
                    }
                    const auto inputs = impl::rowOf(pose.inputControlIds, pose.slot);
                    for (LengthType k = 0; k < inputs.length(); ++k) {
                        graph.reads(multiplied, set, controlNode(inputs[k]));
                    }
                }
                graph.reads(lister, set, multiplied);
                graph.writes(lister, set, writing);
                return true;
            });
        }
    }
}

Role roleOf(const dna3::Twists<dna3::ReadOnly>&) {
    return Role::Twist;
}

Role roleOf(const dna3::Swings<dna3::ReadOnly>&) {
    return Role::Swing;
}

// Each entry -> its driver's rotation; each output's rotation -> the entry.
template<class TView>
void addTwistSwingTableEdges(EvaluationGraph& graph, const TView& view, const EntryChunk& placed) {
    const auto ids = view.ids();
    const auto inputs = view.inputJointIds();
    const auto outputs = view.outputJointIds();
    const auto length = ids.length();
    for (LengthType t = 0; t < length; ++t) {
        if (isNull(ids[t])) {
            continue;
        }
        const EvaluationNode entry = placed.entryOf(ids[t], roleOf(view));
        const auto out = impl::rowOf(outputs, t);
        for (LengthType r = 0; r < out.length(); ++r) {
            graph.writes(entry, placed.set, componentNode(out[r], dna3::JointAttribute::EulerX));
        }
        const auto in = impl::rowOf(inputs, t);
        for (LengthType k = 0; k < in.length(); ++k) {
            graph.reads(entry, placed.set, componentNode(in[k], dna3::JointAttribute::EulerX));
        }
    }
}

// A twist and a swing read their driver's rotation and write their outputs'.
void addTwistSwingEdges(const Context& ctx, EvaluationGraph& graph) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            if (!activeAnywhere(frame, chunk)) {
                continue;
            }
            const EntryChunk placed{static_cast<std::uint32_t>(fx), chunk, entryActivity(frame, chunk)};
            addTwistSwingTableEdges(graph, frame.fragment->twists(chunk), placed);
            addTwistSwingTableEdges(graph, frame.fragment->swings(chunk), placed);
        }
    }
}

// Calls `visit(entry, set, inputs)` per PSD control of each chunk stating
// some LOD: a PSD control is its own net, the entry keyed by its id.
template<class TVisit>
void forEachPSDControl(const Context& ctx, TVisit visit) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        const auto index = static_cast<std::uint32_t>(fx);
        for (const auto chunk : frame.chunkIds) {
            if (!activeAnywhere(frame, chunk)) {
                continue;
            }
            const dna3::LODSet set = entryActivity(frame, chunk);
            const auto controls = frame.fragment->psdControls(chunk);
            const auto ids = controls.ids();
            const auto inputs = controls.inputControlIds();
            for (LengthType s = 0; s < ids.length(); ++s) {
                if (!isNull(ids[s])) {
                    visit(EvaluationNode{ids[s], index, chunk, Role::PSDControl}, set, impl::rowOf(inputs, s));
                }
            }
        }
    }
}

// Each PSD control reading a control another module writes: its own control
// -> the PSD control. A PSD control reads controls alone, and one reading
// another is PSDControlDependencyChain's, so one reading none another
// module writes closes no cycle.
void addPSDControlWrites(const Context& ctx, EvaluationGraph& graph) {
    forEachPSDControl(ctx,
                      [&graph](const EvaluationNode& entry, const dna3::LODSet& set, n2io::Buffer<const PersistentId> inputs) {
                          for (LengthType k = 0; k < inputs.length(); ++k) {
                              if (inputs[k].objectType() != dna3::objects::PSDControl && graph.written(controlNode(inputs[k]))) {
                                  graph.writes(entry, set, controlNode(entry.id));
                                  return;
                              }
                          }
                      });
}

// PSD control -> each control it reads that another module's entry writes.
void addPSDControlReads(const Context& ctx, EvaluationGraph& graph) {
    forEachPSDControl(ctx,
                      [&graph](const EvaluationNode& entry, const dna3::LODSet& set, n2io::Buffer<const PersistentId> inputs) {
                          for (LengthType k = 0; k < inputs.length(); ++k) {
                              const EvaluationNode control = controlNode(inputs[k]);
                              if (inputs[k].objectType() != dna3::objects::PSDControl && graph.written(control)) {
                                  graph.reads(entry, set, control);
                              }
                          }
                      });
}

// Block -> each control it reads that another entry writes; each component
// another entry reads -> the block writing it, where it reads one. A block
// reading nothing another entry writes closes no cycle: its rows are not
// walked.
void addDeltaBlockEdges(const Context& ctx, EvaluationGraph& graph) {
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            if (!activeAnywhere(frame, chunk)) {
                continue;
            }
            const dna3::LODSet set = entryActivity(frame, chunk);
            const auto blocks = frame.fragment->deltaBlocks(chunk).blocks();
            const auto numBlocks = blocks.length();
            for (LengthType b = 0; b < numBlocks; ++b) {
                const auto block = blocks[b];
                const EvaluationNode node = deltaBlockNode(block.deltaGroupId(), static_cast<std::uint32_t>(fx), chunk);
                const auto controls = block.controlIds();
                const auto numControls = controls.length();
                bool reads = false;
                for (LengthType k = 0; k < numControls; ++k) {
                    const EvaluationNode control = controlNode(controls[k]);
                    if (graph.written(control)) {
                        graph.reads(node, set, control);
                        reads = true;
                    }
                }
                if (!reads) {
                    continue;
                }
                const auto joints = block.jointIds();
                const auto attributes = block.attributes();
                const auto numRows = std::min(joints.length(), attributes.length());
                for (LengthType r = 0; r < numRows; ++r) {
                    const EvaluationNode component = componentNode(joints[r], attributes[r]);
                    if (graph.read.count(component) != 0u) {
                        graph.writes(node, set, component);
                    }
                }
            }
        }
    }
}

}  // namespace

ChunkClosureReads addEvaluationEdges(const Context& ctx, EvaluationGraph& graph) {
    addRBFSolverEdges(ctx, graph);
    addTwistSwingEdges(ctx, graph);
    addConstraintEdges(ctx, graph);
    addMLOperationWrites(ctx, graph);
    if (graph.controlWritten) {
        addPSDControlWrites(ctx, graph);
    }
    const ChunkClosureReads closureReads = addMLOperationReads(ctx, graph);
    if (graph.controlWritten) {
        addPSDControlReads(ctx, graph);
    }
    if (graph.controlWritten) {
        addDeltaBlockEdges(ctx, graph);
    }
    return closureReads;
}

}  // namespace validation

}  // namespace dna3algo
