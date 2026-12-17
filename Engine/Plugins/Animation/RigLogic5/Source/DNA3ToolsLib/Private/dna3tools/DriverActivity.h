// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// A joint is active at the union of every source format's listing and of the
// LODs its CoActive referrers - a child, a joint it mirrors, a skin
// binding, a skin transfer mapping, a twist / swing input or output, an
// RBF solver input, a mix region, a transform scatter output, a
// constraint's constrained joint, target or up object - are active at. The
// legacy formats list only the joints they animate and may list one joint
// at different LODs, so a joint listed short by the importing format (its
// deviating listing arrives as its LOD set) or left unlisted by a
// referrer's format gains those LODs here, once every table is authored: a
// joint placed in a chunk that does not state a LOD it is active at moves to
// the chunk of the greatest such LOD together with its slot-parallel auxiliary rows (visual
// metadata, symmetry); identity is preserved. A move keeps the view of
// every format that authored the fragment - one with an entry of the
// source unit: such a format without a LOD set for the joint has the
// activity the move retires recorded as one. A format with no source
// entry has no view to keep and gets none. A joint no format and no
// referrer lists stays in the chunk that states no LOD, which no LOD
// selection loads. An animated map a merge's second importer pairs stays
// where the first placed it while its rows go where the second lists it:
// a map a mapping row names at a LOD its placement misses moves to the
// chunk of the greatest such LOD, each format's view kept as for a joint,
// where the list of a format other than the importer numbers it (the
// placement is an import's). A placement no format recorded stays: the
// rows contradict it, and validation reports that. The
// pass is one transaction: the fragment is captured before the
// first write and restored if any move or write refuses, so a refusal
// never leaves a child above its parent.

#include <dna3tools/Format.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>

#include <n2io/Macros.h>
#include <pma/PolyAllocator.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

// Applied: every pending row written. Refused: the pass refused (a move or
// a write refused, the capture refused, a joint defined twice, a unit span
// beyond the chunk index) and the fragment is as it was. Unrestored: a
// move had been made and reloading the capture refused - a defect; the
// fragment is unusable and must be discarded.
enum class DriverVerdict : std::uint8_t {
    Applied,
    Refused,
    Unrestored
};

// An Applied pass that moved joints or animated maps records each kind on
// `report` (Report::Code::JointsRehomedToDriverLOD,
// Report::Code::AnimatedMapsRehomedToMappingLOD). `importer` is the format
// whose import runs the pass: a joint or a map its list does not number
// (unnumberedObjects) is no object of its file and stays, and a map moves
// only to a LOD its LOD set lists it at; null, a pass importing no such
// list, moves every joint its activity places elsewhere and no map.
DriverVerdict authorDriverActivity(dna3::Fragment& fragment,
                                   const Format* importer,
                                   Report& report,
                                   const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3tools
