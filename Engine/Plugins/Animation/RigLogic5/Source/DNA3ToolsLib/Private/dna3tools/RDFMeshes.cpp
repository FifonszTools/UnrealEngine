// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/RDFMeshes.h"

#include "dna3tools/Activity.h"
#include "dna3tools/FormatSchema.h"
#include "dna3tools/RDFMeshUnit.h"

#include <dna3/Access.h>
#include <dna3/Backing.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>

#include <arrayview/ArrayView.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

using format::RDFMeshUnit;

n2io::Buffer<n2io::PersistentId> meshIdsOf(dna3::Fragment& fragment) {
    return columnOf<RDFMeshUnit, n2io::PersistentId, offsetof(RDFMeshUnit, meshIds)>(dna3::ext::image(&fragment));
}

n2io::Buffer<const n2io::PersistentId> meshIdsOf(const dna3::Fragment& fragment) {
    return columnOf<RDFMeshUnit, n2io::PersistentId, offsetof(RDFMeshUnit, meshIds)>(dna3::ext::image(&fragment));
}

n2io::Buffer<std::uint32_t> countsOf(dna3::Fragment& fragment) {
    return columnOf<RDFMeshUnit, std::uint32_t, offsetof(RDFMeshUnit, numBlendShapeChannels)>(dna3::ext::image(&fragment));
}

n2io::Buffer<const std::uint32_t> countsOf(const dna3::Fragment& fragment) {
    return columnOf<RDFMeshUnit, std::uint32_t, offsetof(RDFMeshUnit, numBlendShapeChannels)>(dna3::ext::image(&fragment));
}

// The mesh's entry, or n2io::kInvalidSlot.
n2io::LengthType entryOf(const dna3::Fragment& fragment, n2io::PersistentId mesh) {
    const auto meshIds = meshIdsOf(fragment);
    for (n2io::LengthType i = 0; i < meshIds.length(); ++i) {
        if (meshIds[i] == mesh) {
            return i;
        }
    }
    return n2io::kInvalidSlot;
}

}  // namespace

std::uint32_t meshBlendShapeChannelTally(const dna3::Fragment& fragment,
                                         n2io::PersistentId mesh,
                                         const impl::PidIndexMap* unnumbered) {
    std::uint32_t tally = 0;
    const std::uint32_t span = fragment.unitIdSpan();
    for (std::uint32_t unit = 0; unit < span; ++unit) {
        const auto mappings = fragment.meshBlendShapeChannelMappings(unit).mappings();
        for (n2io::LengthType i = 0; i < mappings.length(); ++i) {
            const bool numbered = unnumbered == nullptr || unnumbered->count(mappings[i].blendShapeChannelId) == 0u;
            tally += mappings[i].meshId == mesh && numbered ? 1u : 0u;
        }
    }
    return tally;
}

std::uint32_t numRDFMeshBlendShapeChannels(const dna3::Fragment& fragment,
                                           n2io::PersistentId mesh,
                                           const impl::PidIndexMap* unnumbered) {
    const auto entry = entryOf(fragment, mesh);
    const auto numBlendShapeChannelsPerMesh = countsOf(fragment);
    return entry < numBlendShapeChannelsPerMesh.length() ? numBlendShapeChannelsPerMesh[entry]
                                                         : meshBlendShapeChannelTally(fragment, mesh, unnumbered);
}

bool recordNumRDFMeshBlendShapeChannels(dna3::Fragment& fragment, n2io::PersistentId mesh, std::uint32_t numBlendShapeChannels) {
    const dna3::Fragment& cfrag = fragment;
    const auto entry = entryOf(cfrag, mesh);
    if (numBlendShapeChannels == meshBlendShapeChannelTally(cfrag, mesh)) {
        return entry == n2io::kInvalidSlot || meshIdsOf(fragment).remove(entry, 1u);
    }
    if (entry != n2io::kInvalidSlot) {
        countsOf(fragment)[entry] = numBlendShapeChannels;
        return true;
    }
    // Ascending by ordinal, so the entries read the same whatever order the
    // meshes were recorded in.
    n2io::LengthType at = 0;
    {
        auto meshIds = meshIdsOf(fragment);
        if (!meshIds) {
            return false;
        }
        while (at < meshIds.length() && meshIds[at].ordinal() < mesh.ordinal()) {
            ++at;
        }
        if (!meshIds.insert(at, 1u)) {
            return false;
        }
    }
    meshIdsOf(fragment)[at] = mesh;
    countsOf(fragment)[at] = numBlendShapeChannels;
    return true;
}

bool pruneNumRDFMeshBlendShapeChannels(dna3::Fragment& fragment) {
    const dna3::Fragment& cfrag = fragment;
    for (n2io::LengthType i = meshIdsOf(cfrag).length(); i > 0u; --i) {
        const n2io::LengthType entry = i - 1u;
        const auto numBlendShapeChannelsPerMesh = countsOf(cfrag);
        const bool tallied = entry < numBlendShapeChannelsPerMesh.length() &&
                             numBlendShapeChannelsPerMesh[entry] == meshBlendShapeChannelTally(cfrag, meshIdsOf(cfrag)[entry]);
        if (tallied && !meshIdsOf(fragment).remove(entry, 1u)) {
            return false;
        }
    }
    return meshIdsOf(cfrag).length() != 0u || evictEmptied<RDFMeshUnit>(fragment);
}

}  // namespace dna3tools
