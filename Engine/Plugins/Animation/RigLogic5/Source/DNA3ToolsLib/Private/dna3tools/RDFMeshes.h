// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/Containers.h"

#include <dna3/Fragment.h>

#include <n2io/PersistentId.h>

#include <cstdint>

namespace dna3tools {

// The blend shape channels of `mesh` by the fragment's own data: its
// MeshBlendShapeChannelMapping entries naming the mesh, over every unit,
// but for an entry naming a channel of `unnumbered` (unnumberedObjects: a
// channel a format's list does not number, so no entry of its file).
std::uint32_t meshBlendShapeChannelTally(const dna3::Fragment& fragment,
                                         n2io::PersistentId mesh,
                                         const impl::PidIndexMap* unnumbered = nullptr);

// The blend shape channel count RDF states for `mesh`: its RDFMeshUnit
// entry, else the tally.
std::uint32_t numRDFMeshBlendShapeChannels(const dna3::Fragment& fragment,
                                           n2io::PersistentId mesh,
                                           const impl::PidIndexMap* unnumbered = nullptr);

// Holds RDF's stated `numBlendShapeChannels` of `mesh`: an entry where it is not the tally,
// none where it is, whatever the mesh held before. `fragment` is one its
// import captured, so Mutable, and gated (conversionGated), so the count
// column is of its anchor's length. False when the engine refuses the
// write.
bool recordNumRDFMeshBlendShapeChannels(dna3::Fragment& fragment, n2io::PersistentId mesh, std::uint32_t numBlendShapeChannels);

// Drops every entry equal to its mesh's tally and the unit left with none,
// so the unit reads the same whichever format's import came last. False
// when the engine refuses.
bool pruneNumRDFMeshBlendShapeChannels(dna3::Fragment& fragment);

}  // namespace dna3tools
