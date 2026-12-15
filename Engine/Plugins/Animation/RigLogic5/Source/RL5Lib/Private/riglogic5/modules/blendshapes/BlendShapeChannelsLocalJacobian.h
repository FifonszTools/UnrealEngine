// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/blendshapes/BlendShapeChannelsComputeUnit.h"
#include "riglogic5/riglogic/Modules.h"

#include <cstdint>

namespace rl5 {

// Where each row of a unit stands in the lists its chunks declared: a port lists its column's distinct objects in
// first-appearance order, so a row's index is the count of distinct slots ahead of the first row holding its slot.
// Kept beside the sink's own `row` / `column`, which answer the same places: asked of the sink a unit's row at a
// time, a request's call here runs 2.3 times the instructions (measured over 782 rows: 92 thousand against 40
// thousand, 5.6% of the whole request), where these are laid out once for 42 thousand.
class BlendShapeChannelsLocalJacobian : public LocalJacobian {
public:
    BlendShapeChannelsLocalJacobian(const BlendShapeChannelsUnit& unit, MemoryResource* memRes);
    ~BlendShapeChannelsLocalJacobian() override;

    Vector<std::uint16_t> reads;   // per row, its control's index in the read list: {0, 1, 0}
    Vector<std::uint16_t> writes;  // per row, its channel's index in the write list: {0, 1, 2}
};

}  // namespace rl5
