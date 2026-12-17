// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3/Access.h"
#include "dna3/Defs.h"

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/PersistentId.h>

#include <cstdint>

namespace dna3 {

// One linear band of the GUI configuration `guiId` names: while the
// value of `guiControlId` is inside the closed band from fromValue to
// toValue, the entry adds slope * input + cut to
// `rawControlId`. A configuration reads its own entries of a unit in
// stored order, the other configurations' entries not among them:
// consecutive entries of one (guiControlId, rawControlId) pair are a run,
// and of a run only the first entry whose band holds the input adds - at
// an input two of its bands share, the one stored first. What the runs add
// to one raw control sums, two runs of one pair included, and the consumer
// clamps the sum to [0, 1]. The order of a unit's entries is therefore
// data: moving an entry, or erasing one that stands between two runs of a
// pair, can change a value.
struct GUIToRawMapping {
    n2io::PersistentId guiId;
    n2io::PersistentId guiControlId;
    n2io::PersistentId rawControlId;
    float fromValue;
    float toValue;
    float slope;
    float cut;
};

// Per-unit-id view of the GUIToRawMapping unit.
template<class TAccess>
class GUIToRawMappings {
public:
    template<class TOther, EnableAccessNarrowing<TOther, TAccess> = 0>
    GUIToRawMappings(const GUIToRawMappings<TOther>& other) :
        image_{other.image_},
        unitId_{other.unitId_} {
    }

    DNA3API_TEMPLATE_MEMBER n2io::Buffer<AccessAs<GUIToRawMapping, TAccess>> mappings() const;

private:
    template<class>
    friend class GUIToRawMappings;
    friend class Fragment;

    DNA3API_TEMPLATE_MEMBER GUIToRawMappings(n2io::ResidentImage* image, std::uint32_t unitId);

    n2io::ResidentImage* image_;
    std::uint32_t unitId_;
};

extern template class DNA3API_TEMPLATE_DECL GUIToRawMappings<ReadWrite>;
extern template class DNA3API_TEMPLATE_DECL GUIToRawMappings<ReadOnly>;

}  // namespace dna3
