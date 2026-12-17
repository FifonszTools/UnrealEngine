// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/riglogic/LinkedChunks.h"
#include "riglogic5/riglogic/Plan.h"
#include "riglogic5/riglogic/StepLists.h"

#include <cstdint>

namespace rl5 {

// One LOD's candidates placed around the Prepare chunks whose reads close a cycle (`orderSteps`): `before` the steps each
// follows as placed and `declared` as the ports declared them; a Prepare chunk `split` follows none of the writers of its
// reads as placed, and is dispatched again wherever a chunk following it reads a slot both read that a writer placed
// behind its latest dispatch writes. `order` and `position` are the order found and each candidate's place in it.
struct SplitPlacement {
    const Vector<PublishedUnit>& units;
    const LinkedChunks& linkedChunks;
    Vector<Candidate>* candidates;
    StepLists<std::uint32_t>* before;
    Vector<std::uint32_t>* order;
    Vector<std::uint32_t>* position;
    StepLists<std::uint32_t> declared;
    Vector<std::uint8_t> split;
};

namespace impl {

// Places in `order` the candidates `before` relates, each once nothing it follows is unplaced, the lowest first of
// those free at once, and each one's place in `position`; a candidate on or behind a cycle keeps `position`'s length.
void placeCandidates(const StepLists<std::uint32_t>& before, Vector<std::uint32_t>* order, Vector<std::uint32_t>* position);

std::uint32_t lowestUnplaced(const Vector<std::uint32_t>& position);

// Every unplaced candidate follows an unplaced one, so following those from one of them revisits
// a candidate: that one is on a cycle, not merely downstream of it.
std::uint32_t cycleMember(const StepLists<std::uint32_t>& before, const Vector<std::uint32_t>& position, std::uint32_t start);

// Places `placing`'s candidates, from a placing that left the cycle through `blocked`, a Prepare chunk declaring
// reads on each cycle met split in turn: placed following its unit's Prepare chunks alone. Whether every candidate
// is placed: false where a cycle holds no Prepare chunk left to split, which no split breaks.
bool placeAroundPrepares(SplitPlacement* placing, std::uint32_t blocked);

// Splices `placing`'s split Prepare chunks into its order where `splicesOf` finds them, each dispatch again a
// candidate of its own behind the others, and lists what every candidate follows (`linkedOf`).
void spliceDispatches(SplitPlacement* placing);

}  // namespace impl

}  // namespace rl5
