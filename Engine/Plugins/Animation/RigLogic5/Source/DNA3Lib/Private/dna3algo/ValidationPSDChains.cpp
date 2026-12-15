// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/ValidationContext.h"

#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/PSDControls.h>

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/TypeDefs.h>

#include <cstddef>
#include <cstdint>

namespace dna3algo {

namespace validation {

namespace {

// Where each PSD control of the set is active, once per chunk defining it.
using PSDControlActivities = pma::UnorderedMap<PersistentId, pma::Vector<dna3::LODSet>>;

PSDControlActivities collectPSDControlActivities(const Context& ctx) {
    auto activities = impl::makeHashed<PSDControlActivities>(ctx.alloc);
    for (std::size_t fx = 0; fx < ctx.frames.size(); ++fx) {
        const Frame& frame = ctx.frames[fx];
        for (const auto chunk : frame.chunkIds) {
            const dna3::LODSet active = entryActivity(frame, chunk);
            if (!impl::anyLOD(active)) {
                continue;
            }
            const auto ids = frame.fragment->psdControls(chunk).ids();
            const auto length = ids.length();
            for (LengthType i = 0; i < length; ++i) {
                if (!isNull(ids[i])) {
                    activities[ids[i]].push_back(active);
                }
            }
        }
    }
    return activities;
}

// One PSD control among a net's inputs against the PSD controls of the
// set. `activities` is collected at the first such cell (`collected` then
// set), so a set without one never builds it.
void checkPSDControlChainCell(const Context& ctx,
                              Reporter& reporter,
                              PSDControlActivities& activities,
                              bool& collected,
                              const dna3::LODSet& active,
                              std::uint32_t chunk,
                              n2io::Buffer<const PersistentId> ids,
                              LengthType i,
                              LengthType k,
                              PersistentId input) {
    if (!collected) {
        activities = collectPSDControlActivities(ctx);
        collected = true;
    }
    const auto fed = activities.find(input);
    if (fed == activities.end()) {
        return;
    }
    bool together = false;
    for (const dna3::LODSet& other : fed->second) {
        together = together || impl::coActive(other, active);
    }
    if (!together) {
        return;
    }
    Issue issue = makeIssue(IssueCode::PSDControlDependencyChain, chunk, "inputControlIds");
    issue.object = ids[i];
    issue.reference = input;
    issue.index = i;
    issue.subIndex = k;
    reporter.report(issue);
}

void checkPSDControlChainsFrame(const Context& ctx,
                                Reporter& reporter,
                                const Frame& frame,
                                PSDControlActivities& activities,
                                bool& collected) {
    const dna3::Fragment& f = *frame.fragment;
    for (const auto chunk : frame.chunkIds) {
        if (!(reporter.keepWalking())) {
            break;
        }
        if (!unitAdmitted(ctx, frame, dna3::units::psdControlIdTable, chunk)) {
            continue;
        }
        const auto controls = f.psdControls(chunk);
        const auto ids = controls.ids();
        const auto inputLists = controls.inputControlIds();
        const dna3::LODSet active = entryActivity(frame, chunk);
        if (!impl::anyLOD(active)) {
            continue;
        }
        forEachAdmittedSlot(ctx, reporter, ids, ids.length(), [&](LengthType i) {
            const auto inputs = impl::rowOf(inputLists, i);
            const auto numInputs = inputs.length();
            const PersistentId* cells = inputs.data();
            for (LengthType k = 0; k < numInputs && reporter.keepWalking(); ++k) {
                if (cells[k].objectType() == dna3::objects::PSDControl) {
                    checkPSDControlChainCell(ctx, reporter, activities, collected, active, chunk, ids, i, k, cells[k]);
                }
            }
        });
    }
}

}  // namespace

void checkPSDControlChains(const Context& ctx, Reporter& reporter) {
    auto activities = impl::makeHashed<PSDControlActivities>(ctx.alloc);
    bool collected = false;
    for (std::size_t fx = 0; fx < ctx.frames.size() && reporter.keepWalking(); ++fx) {
        reporter.setFrame(*ctx.frames[fx].fragment);
        checkPSDControlChainsFrame(ctx, reporter, ctx.frames[fx], activities, collected);
    }
}

}  // namespace validation

}  // namespace dna3algo
