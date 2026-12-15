// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/Modules.h"
#include "riglogic5/system/simd/LaneWidths.h"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace rl5 {

// The state of a unit whose module keeps in it nothing but the unit's lane lists and what `compatible` compares a unit
// by: the instance's number of lanes, and the unit's tiling in a `TiledLaneListsState`. Where the lists are constant it
// would hold nothing, and the unit has none (`createLaneListsState`).
class LaneListsState : public ComputeState {
public:
    LaneListsState(std::size_t numLODs, Lane lanes_, const LaneTiling& tiling, MemoryResource* memRes);
    ~LaneListsState() override;

    ChunkLaneLists laneLists;  // per LOD of the rig, one evaluate's lanes split into whole vectors and listed lanes
    Lane lanes;                // the instance's number of lanes  [8]
};

class TiledLaneListsState : public LaneListsState {
public:
    TiledLaneListsState(std::size_t numLODs, Lane lanes_, const LaneTiling& tiling_, MemoryResource* memRes);
    ~TiledLaneListsState() override;

    LaneTiling tiling;  // the unit's at creation  [{8, 4}]
};

// The one place a module's state is left out for its lane lists: a `TState` made of `args` on `memRes`, none where the
// lists of `numLanes` lanes under `tiling` are constant. A `TState` declares no member of its own, so nothing it keeps
// is lost with it. The size comparison refuses an added member on MSVC (x64 and Win32) alone: gcc and clang place a
// member of up to 4 bytes in the base's tail padding.
template<typename TState, typename... TArgs>
ComputeState* createLaneListsState(Lane numLanes, const LaneTiling& tiling, MemoryResource* memRes, TArgs&&... args) {
    using Kept =
        typename std::conditional<std::is_base_of<TiledLaneListsState, TState>::value, TiledLaneListsState, LaneListsState>::type;
    static_assert(std::is_base_of<LaneListsState, TState>::value && (sizeof(TState) == sizeof(Kept)),
                  "A state left out for its lane lists keeps nothing else.");
    if (ChunkLaneLists::constantFor(numLanes, tiling)) {
        return nullptr;
    }
    return PolyAllocator<TState>{memRes}.newObject(std::forward<TArgs>(args)...);
}

// The lane lists of a state `createLaneListsState` made: null, constant lists, where it made none.
inline ChunkLaneLists* laneListsOf(ComputeState* state) {
    return (state == nullptr) ? nullptr : &static_cast<LaneListsState*>(state)->laneLists;
}

}  // namespace rl5
