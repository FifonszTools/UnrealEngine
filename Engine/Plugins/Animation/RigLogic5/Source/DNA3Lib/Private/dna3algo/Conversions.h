// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Each conversion's verdict on one fragment, nothing written, with what the
// conversion then applies. `verdict` is Ok with data 1 where the conversion
// would rewrite the fragment, Ok with data 0 where it would rewrite nothing
// of it, else the conversion's refusal. The conversion of a
// fragment checks through it, a set conversion asks a fragment it cannot
// write with it, and a conversion pass its context ahead of its first
// edit.

#include "dna3algo/Common.h"
#include "dna3algo/Types.h"

#include <dna3/Fragment.h>

#include <tdm/BasisMap.h>
#include <tdm/CoordSys.h>
#include <tdm/Types.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

struct MeasureChange {
    Result verdict;
    float factor;
};

// `residentIds` are the chunks the preflight checked.
struct BasisChange {
    Result verdict;
    tdm::basis_map map;
    bool reverseFaces;
    dna3::FaceWinding winding;
    pma::Vector<std::uint32_t> residentIds;
};

// A check's verdicts, first to last: InvalidTarget; InvalidSource for the
// Descriptor; InvalidRotationSequence; the no-op success; InvalidSource for
// a transform scatter op; InvalidDeltaRow.
MeasureChange preflightTranslationMeasure(const dna3::Fragment& fragment,
                                          dna3::TranslationMeasure target,
                                          const pma::PolyAllocator<char>& alloc);

MeasureChange preflightRotationMeasure(const dna3::Fragment& fragment,
                                       dna3::RotationMeasure target,
                                       const pma::PolyAllocator<char>& alloc);

BasisChange preflightCoordinateSystem(const dna3::Fragment& fragment,
                                      const tdm::coord_sys& target,
                                      tdm::rot_seq targetSequence,
                                      const tdm::rot_sign& targetSigns,
                                      dna3::FaceWinding targetWinding,
                                      const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3algo
