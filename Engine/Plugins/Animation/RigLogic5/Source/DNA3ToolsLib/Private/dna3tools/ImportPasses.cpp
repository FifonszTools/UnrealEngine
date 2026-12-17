// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/ImportPasses.h"

#include "dna3tools/DNAConversion.h"
#include "dna3tools/HalfRotations.h"

#include <dna3tools/Convert.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>
#include <dna3/LODSets.h>

#include <dna3algo/LODs.h>
#include <dna3algo/Pipeline.h>

#include <n2io/Macros.h>

#include <pma/MemoryResource.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

ImportConfig settingsOf(const ImportConfig* config) {
    return config != nullptr ? *config : ImportConfig{};
}

}  // namespace

bool importConfigGate(const char* importer, const ImportConfig* config) {
    const ImportConfig settings = settingsOf(config);
    if (settings.rewriteHalfRotationsAsTwists && !halfRotationToleranceValid(settings.halfRotationTolerance)) {
        std::fprintf(stderr, "%s: the half-rotation tolerance must be finite and non-negative; the import refuses\n", importer);
        return false;
    }
    return true;
}

bool importTargetGate(const char* importer, const dna3::Fragment& fragment) {
    const dna3::LODSets sets{fragment.descriptor()};
    const std::size_t numChunks = sets.numChunks();
    if (numChunks == 0u) {
        return true;
    }
    const std::uint32_t numLODs = fragment.descriptor().numLODs();
    // The standard layout states a LOD below chunk 2N alone; a chunk stated
    // past it must state none, as setOf reads every chunk past lodSpans.
    const std::size_t reach = std::max(numChunks, std::size_t{2u} * numLODs);
    bool standard = true;
    for (std::size_t chunk = 0u; standard && chunk < reach; ++chunk) {
        dna3::LODSet set{};
        const dna3::LODRange expected = dna3algo::standardSpanOf(numLODs, static_cast<n2io::UnitId>(chunk));
        standard = sets.setOf(static_cast<n2io::UnitId>(chunk), &set) && set.gaps.size() == 0u &&
                   set.span.first == expected.first && set.span.last == expected.last;
    }
    return standard || passRefused(importer,
                                   "writing each LOD's entries at the chunks of a fragment stating other LOD sets than "
                                   "the standard sets");
}

bool runImportPasses(dna3::Fragment& fragment, const ImportConfig* config, Report& report, pma::MemoryResource* memRes) {
    const ImportConfig settings = settingsOf(config);
    if (settings.rewriteHalfRotationsAsTwists &&
        !rewriteHalfRotations(fragment, settings.halfRotationTolerance, report, memRes)) {
        return false;
    }
    if (settings.pruneDeltas && !static_cast<bool>(dna3algo::pruneDeltas(&fragment, nullptr, nullptr, memRes))) {
        return passRefused("runImportPasses", "pruning the deltas");
    }
    return true;
}

}  // namespace dna3tools
