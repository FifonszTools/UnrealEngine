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

template<class TGathers>
bool readsMLControl(TGathers gathers) {
    const auto numGathers = gathers.length();
    for (LengthType s = 0; s < numGathers; ++s) {
        const auto inputs = gathers[s].inputControlIds();
        const auto numInputs = inputs.length();
        for (LengthType k = 0; k < numInputs; ++k) {
            if (inputs[k].objectType() == dna3::objects::MLControl) {
                return true;
            }
        }
    }
    return false;
}

// Whether the frame holds a ControlScatter entry and a Gather entry reading an
// ML control: no other frame holds a pair the check reports.
bool gathersMLControls(const Frame& frame) {
    const dna3::Fragment& f = *frame.fragment;
    bool scattered = false;
    for (std::size_t c = 0; c < frame.chunkIds.size() && !scattered; ++c) {
        scattered = f.mlControlScatters(frame.chunkIds[c]).controlScatters().length() != 0u;
    }
    if (!scattered) {
        return false;
    }
    for (const auto unitId : frame.chunkIds) {
        if (readsMLControl(f.mlGathers(unitId).gathers())) {
            return true;
        }
    }
    return false;
}

// The nodes of the components of the whole graph that span chunks and
// hold a control: every cycle of operations crossing chunks through a read
// at any LOD lies inside them. Empty where there is none.
pma::Vector<std::uint8_t> closedNodes(const ControlGraph& graph, const pma::PolyAllocator<char>& alloc) {
    auto inside = impl::makeVec<std::uint8_t>(alloc);
    inside.assign(graph.numNodes(), 1u);
    Components components{alloc};
    components.number(graph, inside);
    auto closed = impl::makeVec<std::uint8_t>(alloc);
    closed.assign(components.chunkOf.size(), 0u);
    bool anyClosed = false;
    for (std::uint32_t x = 0u; x < graph.numControls; ++x) {
        const std::uint32_t at = components.component[x];
        if (components.spans(at)) {
            closed[at] = 1u;
            anyClosed = true;
        }
    }
    if (!anyClosed) {
        return impl::makeVec<std::uint8_t>(alloc);
    }
    for (std::uint32_t n = 0u; n < graph.numNodes(); ++n) {
        inside[n] = closed[components.component[n]];
    }
    return inside;
}

// The LODs of the fragment's declared ones the check walks the closed
// nodes at: each where the set of the chunks holding such a node active
// differs from the previous LOD's and holds one; one pass per declared LOD
// at most.
pma::Vector<std::uint32_t> passLODs(const Frame& frame,
                                    const ControlGraph& graph,
                                    const pma::Vector<std::uint8_t>& inside,
                                    const pma::PolyAllocator<char>& alloc) {
    auto holding = impl::makeVec<std::uint8_t>(alloc);
    holding.assign(frame.chunkIds.size(), 0u);
    for (std::uint32_t n = graph.numControls; n < graph.numNodes(); ++n) {
        if (inside[n] != 0u && graph.chunkOf[n] != kNoChunk) {
            holding[graph.chunkOf[n]] = 1u;
        }
    }
    auto lods = impl::makeVec<std::uint32_t>(alloc);
    auto active = impl::makeVec<std::uint8_t>(alloc);
    auto previous = impl::makeVec<std::uint8_t>(alloc);
    for (std::uint32_t lod = 0u; lod < frame.numLODs; ++lod) {
        active.assign(frame.chunkIds.size(), 0u);
        for (std::uint32_t c = 0u; c < frame.chunkIds.size(); ++c) {
            active[c] = static_cast<std::uint8_t>(holding[c] != 0u && entryActivity(frame, frame.chunkIds[c]).activeAt(lod));
        }
        if (active != previous && std::find(active.begin(), active.end(), std::uint8_t{1u}) != active.end()) {
            lods.push_back(lod);
        }
        previous.swap(active);
    }
    return lods;
}

// One pass of the check: the closed nodes of the chunks active at its LOD
// in components of operations.
struct ControlPass {
    Components components;
    pma::Vector<std::uint8_t> chunkActive;
    pma::Vector<std::uint8_t> atLOD;

    explicit ControlPass(const pma::PolyAllocator<char>& alloc) :
        components{alloc},
        chunkActive{impl::makeVec<std::uint8_t>(alloc)},
        atLOD{impl::makeVec<std::uint8_t>(alloc)} {
    }

    void number(const Frame& frame, const ControlGraph& graph, const pma::Vector<std::uint8_t>& inside, std::uint32_t lod) {
        chunkActive.assign(frame.chunkIds.size(), 0u);
        for (std::uint32_t c = 0u; c < frame.chunkIds.size(); ++c) {
            chunkActive[c] = static_cast<std::uint8_t>(entryActivity(frame, frame.chunkIds[c]).activeAt(lod));
        }
        atLOD.assign(graph.numNodes(), 0u);
        for (std::uint32_t n = 0u; n < graph.numNodes(); ++n) {
            const std::uint32_t c = graph.chunkOf[n];
            atLOD[n] = static_cast<std::uint8_t>(inside[n] != 0u && (c == kNoChunk || chunkActive[c] != 0u));
        }
        components.number(graph, atLOD);
    }

    // Whether `node` lies in a component holding operations of two chunks
    // or more.
    bool spansChunks(std::uint32_t node) const {
        return components.spans(components.component[node]);
    }

    // Whether the read of control `control` through inputs node `inputs`
    // closes a cycle across chunks: both lie in one component holding
    // operations of two chunks or more, where a way back from the read
    // passes through each of them, the read's Gather or a copy among them.
    bool closes(std::uint32_t control, std::uint32_t inputs) const {
        const std::uint32_t at = components.component[control];
        return components.spans(at) && components.component[inputs] == at;
    }
};

// The (scatter, Gather) pairs reported so far, each with the pass it first
// closed at, held only where more than one pass runs: a read is reported
// once, at every position of its entry, at the first pass it closes at.
struct ReportedReads {
    pma::UnorderedMap<std::uint64_t, std::uint32_t> firstPass;
    std::uint32_t pass;
    bool held;

    // Whether the read through `inputs` of `scatter`'s write closing at the
    // current pass closed at no earlier one.
    bool firstAt(std::uint32_t scatter, std::uint32_t inputs) {
        if (!held) {
            return true;
        }
        const std::uint64_t pair = (std::uint64_t{scatter} << 32u) | inputs;
        const auto known = firstPass.find(pair);
        if (known != firstPass.end()) {
            return known->second == pass;
        }
        firstPass.emplace(pair, pass);
        return true;
    }
};

// The read through inputs node `inputs` of `write`: one finding naming the
// Gather as stored, its own chunk the `measure`, however many of its copies
// the cycle holds.
Issue controlCycleIssue(const ControlWalk& walk, const ControlWrite& write, std::uint32_t inputs) {
    const Frame& frame = walk.ctx.frames[walk.frameIndex];
    const ControlGraph& graph = walk.graph;
    const std::uint32_t gather = graph.gatherOf[inputs - graph.operationsEnd];
    Issue issue = makeIssue(IssueCode::MLOperationControlCycle,
                            frame.chunkIds[graph.chunkOf[write.scatter]],
                            "mlControlScatters.outputMLControlIds");
    issue.object = graph.idOf[write.scatter];
    issue.reference = graph.idOf[gather];
    issue.index = write.entry;
    issue.subIndex = write.position;
    issue.measure = static_cast<float>(frame.chunkIds[graph.chunkOf[gather]]);
    return issue;
}

// The reads of the frame closing a cycle, pass by pass. `writes` holds the
// configuring ControlScatter entries whose scatter lies inside the closed
// components, in chunk and entry order: the one set of entries a pass walks.
// Per written control `closingOf` holds the span of `readers` of its
// readers closing at the current pass, filled where first asked, and
// `freshOf` the span of `fresh` of those no earlier pass reported for the
// write of the entry `writes` holds at `filledFor`, filled where that
// entry first asks. `readers` holds each control's readers once a pass and
// `fresh` the readers of each control one entry writes: both fewer than
// the graph's edges.
struct CycleReport {
    struct ReaderSpan {
        std::uint32_t filledFor;
        std::uint32_t begin;
        std::uint32_t end;
    };

    const ControlWalk& walk;
    ReportedReads reported;
    pma::Vector<ControlWrite> writes;
    pma::Vector<ReaderSpan> closingOf;
    pma::Vector<ReaderSpan> freshOf;
    pma::Vector<std::uint32_t> readers;
    pma::Vector<std::uint32_t> fresh;

    // The reads closing a cycle at pass `at` reported, in chunk, entry,
    // position and reader order: an entry whose scatter lies in no component
    // spanning chunks at the pass is left before its positions.
    void reportPass(Reporter& reporter, const ControlPass& at) {
        closingOf.assign(walk.graph.numControls, ReaderSpan{kNoComponent, 0u, 0u});
        freshOf.assign(walk.graph.numControls, ReaderSpan{kNoComponent, 0u, 0u});
        readers.clear();
        const auto numWrites = static_cast<std::uint32_t>(writes.size());
        for (std::uint32_t w = 0u; w < numWrites && reporter.keepWalking(); ++w) {
            if (at.spansChunks(writes[w].scatter)) {
                reportEntry(reporter, at, w);
            }
        }
    }

    // A scatter outside the component of a control it writes closes no read
    // of it.
    void reportEntry(Reporter& reporter, const ControlPass& at, std::uint32_t w) {
        ControlWrite write = writes[w];
        fresh.clear();
        const auto outputs = outputsOf(walk, write);
        const auto numOutputs = outputs.length();
        for (LengthType r = 0; r < numOutputs && reporter.keepWalking(); ++r) {
            const std::uint32_t control = walk.graph.controlNodeOf(outputs[r]);
            if (control == kNoComponent || at.components.component[write.scatter] != at.components.component[control]) {
                continue;
            }
            const ReaderSpan span = freshReaders(at, w, control);
            write.position = r;
            for (std::uint32_t k = span.begin; k < span.end && reporter.keepWalking(); ++k) {
                reporter.report(controlCycleIssue(walk, write, fresh[k]));
            }
        }
    }

    ReaderSpan freshReaders(const ControlPass& at, std::uint32_t w, std::uint32_t control) {
        ReaderSpan& span = freshOf[control];
        if (span.filledFor == w) {
            return span;
        }
        const ReaderSpan closing = closingReaders(at, control);
        span = ReaderSpan{w, static_cast<std::uint32_t>(fresh.size()), 0u};
        for (std::uint32_t k = closing.begin; k < closing.end; ++k) {
            if (reported.firstAt(writes[w].scatter, readers[k])) {
                fresh.push_back(readers[k]);
            }
        }
        span.end = static_cast<std::uint32_t>(fresh.size());
        return span;
    }

    ReaderSpan closingReaders(const ControlPass& at, std::uint32_t control) {
        ReaderSpan& span = closingOf[control];
        if (span.filledFor == control) {
            return span;
        }
        const ControlGraph& graph = walk.graph;
        span = ReaderSpan{control, static_cast<std::uint32_t>(readers.size()), 0u};
        const auto begin = graph.behindBegin(control);
        for (auto next = begin; next != graph.behindEnd(control); ++next) {
            // A Gather's inputs naming the control again stand next to its first.
            const bool again = next != begin && *next == *(next - 1);
            if (!again && at.closes(control, *next)) {
                readers.push_back(*next);
            }
        }
        span.end = static_cast<std::uint32_t>(readers.size());
        return span;
    }
};

// The report of a frame whose closed nodes `inside` holds, over `numPasses`
// passes.
CycleReport cycleReportOf(const ControlWalk& walk, const pma::Vector<std::uint8_t>& inside, std::size_t numPasses) {
    const pma::PolyAllocator<char>& alloc = walk.ctx.alloc;
    CycleReport report{
        walk,
        ReportedReads{impl::makeHashed<pma::UnorderedMap<std::uint64_t, std::uint32_t>>(alloc), 0u, numPasses > 1u},
        impl::makeVec<ControlWrite>(alloc),
        impl::makeVec<CycleReport::ReaderSpan>(alloc),
        impl::makeVec<CycleReport::ReaderSpan>(alloc),
        impl::makeVec<std::uint32_t>(alloc),
        impl::makeVec<std::uint32_t>(alloc)};
    for (std::uint32_t c = 0u; c < walk.ctx.frames[walk.frameIndex].chunkIds.size(); ++c) {
        visitChunkScatters(walk, c, [&inside, &report](const ControlWrite& write) {
            if (inside[write.scatter] != 0u) {
                report.writes.push_back(write);
            }
        });
    }
    return report;
}

// The filters run cheapest first. A fragment the check walks pays a read of
// its ControlScatter tables' lengths; one holding an entry pays one pass over
// the Gather inputs, reading object types alone. One whose Gather reads an
// ML control pays the numbered written controls and a lookup per Gather
// input; one holding a Gather that reads a written control, the graph and
// one pass over it. Only one whose graph holds a component of operations
// crossing chunks through a read pays a pass per declared LOD where the
// chunks of such components active change, each numbering the graph once,
// linear in the graph and in the positions of the ControlScatter entries
// writing inside such a component: the readers of a control walked once a
// pass, those closing asked once per entry writing it whether an earlier
// pass reported them, and one step per finding at each position, a read
// reported at its first pass alone.
void checkMLControlCyclesFrame(const Context& ctx, Reporter& reporter, std::uint32_t frameIndex) {
    const Frame& frame = ctx.frames[frameIndex];
    if (!gathersMLControls(frame)) {
        return;
    }
    ControlWalk walk{ctx, frameIndex, ControlGraph{ctx.alloc}};
    if (!buildGraph(&walk)) {
        return;
    }
    const auto inside = closedNodes(walk.graph, ctx.alloc);
    if (inside.empty()) {
        return;
    }
    const auto lods = passLODs(frame, walk.graph, inside, ctx.alloc);
    CycleReport report = cycleReportOf(walk, inside, lods.size());
    ControlPass at{ctx.alloc};
    for (std::uint32_t p = 0u; p < lods.size() && reporter.keepWalking(); ++p) {
        report.reported.pass = p;
        at.number(frame, walk.graph, inside, lods[p]);
        report.reportPass(reporter, at);
    }
}

}  // namespace

void checkMLControlCycles(const Context& ctx, Reporter& reporter) {
    const MLIndex& index = ctx.mlIndex();
    if (index.controlScatters.empty() || index.gathers.empty()) {
        return;
    }
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        reporter.setFrame(*ctx.frames[fx].fragment);
        checkMLControlCyclesFrame(ctx, reporter, static_cast<std::uint32_t>(fx));
    }
}

}  // namespace validation

}  // namespace dna3algo
