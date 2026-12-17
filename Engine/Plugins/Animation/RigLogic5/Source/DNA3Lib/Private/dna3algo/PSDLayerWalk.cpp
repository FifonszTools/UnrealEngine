// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/PSDLayerWalk.h"

#include <n2io/Macros.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace dna3algo {
namespace impl {

N2IO_IGNORE_USELESS_CAST_PUSH

PSDLayerWalk::PSDLayerWalk(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc_) :
    graph{fragment, alloc_},
    baseInputs{alloc_},
    byLength{alloc_},
    rarest{alloc_},
    contained{makeVec<n2io::LengthType>(alloc_)},
    containedStarts{makeVec<std::size_t>(alloc_)},
    positions{makeVec<n2io::LengthType>(alloc_)},
    candidates{makeVec<n2io::LengthType>(alloc_)},
    pending{makeVec<n2io::LengthType>(alloc_)},
    numContainmentSteps_{0u},
    marks{makeVec<n2io::LengthType>(alloc_)},
    layers{makeVec<std::uint32_t>(alloc_)},
    states{makeVec<State>(alloc_)},
    below{makeVec<n2io::LengthType>(alloc_)},
    path{makeVec<Frame>(alloc_)} {
    const auto numPhases = static_cast<std::size_t>(graph.phases().length());
    collectRarest(collectBases(alloc_));
    containedStarts.reserve(byLength.values().size() + 1u);
    containedStarts.push_back(0u);
    positions.assign(numPhases, n2io::kInvalidSlot);
    marks.assign(numPhases, n2io::kInvalidSlot);
    layers.assign(numPhases, 0u);
    states.assign(numPhases, State::Open);
}

// A complex phase named by several triplets, and a base input listed
// several times, is added once: the lists stay one entry per distinct base
// input of each complex phase. Lays byLength out too; returns the number
// of complex phases holding each base input.
pma::Vector<n2io::LengthType> PSDLayerWalk::collectBases(const pma::PolyAllocator<char>& alloc) {
    const auto numPhases = static_cast<std::size_t>(graph.phases().length());
    auto numHolders = makeVec<n2io::LengthType>(alloc);
    numHolders.assign(numPhases, 0u);
    auto collected = makeVec<std::uint8_t>(alloc);
    collected.assign(numPhases, 0u);
    // taken[s] == c: base input s already added for complex phase c.
    auto taken = makeVec<n2io::LengthType>(alloc);
    taken.assign(numPhases, n2io::kInvalidSlot);
    n2io::LengthType maxLength = 0u;
    N2IO_UNUSED(graph.forEachTriplet([&](const Triplet& triplet) {
        const n2io::LengthType complex = keyedSlot(graph.phases(), triplet.complex);
        if (complex == n2io::kInvalidSlot || collected[static_cast<std::size_t>(complex)] != 0u) {
            return true;
        }
        collected[static_cast<std::size_t>(complex)] = 1u;
        const IdColumn inputs = graph.inputsOf(complex);
        n2io::LengthType length = 0u;
        for (n2io::LengthType i = 0; i < inputs.length(); ++i) {
            const n2io::LengthType slot = keyedSlot(graph.phases(), inputs[i]);
            if (slot != n2io::kInvalidSlot && taken[static_cast<std::size_t>(slot)] != complex &&
                graph.definitionThrough(slot).definition == n2io::kInvalidSlot) {
                taken[static_cast<std::size_t>(slot)] = complex;
                ++numHolders[static_cast<std::size_t>(slot)];
                baseInputs.add(complex, slot);
                ++length;
            }
        }
        if (length >= 2u) {
            byLength.add(length, complex);
            maxLength = length > maxLength ? length : maxLength;
        }
        return true;
    }));
    baseInputs.settle(graph.phases().length());
    byLength.settle(maxLength + 1u);
    return numHolders;
}

void PSDLayerWalk::collectRarest(const pma::Vector<n2io::LengthType>& numHolders) {
    const auto order = byLength.values();
    for (std::size_t p = 0; p < order.size(); ++p) {
        const auto own = baseInputs.of(order[p]);
        n2io::LengthType pick = own[0];
        for (const n2io::LengthType base : own) {
            pick = numHolders[static_cast<std::size_t>(base)] < numHolders[static_cast<std::size_t>(pick)] ? base : pick;
        }
        rarest.add(pick, static_cast<n2io::LengthType>(p));
    }
    rarest.settle(graph.phases().length());
}

// Indexes `complex` after the complex phases inside it not yet indexed,
// met shortest first among its candidates: what each takes is shorter
// still, so indexed ahead of it.
void PSDLayerWalk::indexContainment(n2io::LengthType complex) {
    const std::size_t offset = collectCandidates(complex);
    const std::size_t end = candidates.size();
    for (std::size_t c = offset; c < end; ++c) {
        const n2io::LengthType candidate = complexAt(candidates[c]);
        if (!indexed(candidate) && holdsAll(complex, candidate)) {
            collectContained(candidate, collectCandidates(candidate));
        }
    }
    collectContained(complex, offset);
}

// Appends to `candidates` the positions, ascending, of the complex phases
// fewer base inputs long than `complex` whose rarest base input it holds;
// the offset of the first.
std::size_t PSDLayerWalk::collectCandidates(n2io::LengthType complex) {
    const std::size_t offset = candidates.size();
    const auto own = baseInputs.of(complex);
    for (const n2io::LengthType base : own) {
        const auto held = rarest.of(base);
        std::size_t i = 0u;
        while (i < held.size() && sizeOf(complexAt(held[i])) < own.size()) {
            candidates.push_back(held[i++]);
        }
        numContainmentSteps_ += i < held.size() ? i + 1u : i;
    }
    std::sort(candidates.begin() + static_cast<std::ptrdiff_t>(offset), candidates.end());
    return offset;
}

// Indexes `complex` from its candidates, those from `offset` on, tried
// longest first, one inside a candidate already taken passed by untested;
// drops them.
void PSDLayerWalk::collectContained(n2io::LengthType complex, std::size_t offset) {
    for (std::size_t c = candidates.size(); c > offset; --c) {
        const n2io::LengthType candidate = complexAt(candidates[c - 1u]);
        if (marks[static_cast<std::size_t>(candidate)] != complex && holdsAll(complex, candidate)) {
            contained.push_back(candidate);
            cover(complex, candidate);
        }
    }
    candidates.resize(offset);
    positions[static_cast<std::size_t>(complex)] = static_cast<n2io::LengthType>(containedStarts.size() - 1u);
    containedStarts.push_back(contained.size());
}

// Each base input list is ascending: one binary search a base input of
// `candidate`.
bool PSDLayerWalk::holdsAll(n2io::LengthType complex, n2io::LengthType candidate) {
    const auto own = baseInputs.of(complex);
    const auto theirs = baseInputs.of(candidate);
    numContainmentSteps_ += theirs.size();
    return std::all_of(theirs.begin(), theirs.end(), [&own](n2io::LengthType base) {
        return std::binary_search(own.begin(), own.end(), base);
    });
}

// Marks `inside` and every complex phase below it through the contained
// lists as lying inside one taken for `complex`; leaves `pending` empty.
void PSDLayerWalk::cover(n2io::LengthType complex, n2io::LengthType inside) {
    marks[static_cast<std::size_t>(inside)] = complex;
    pending.push_back(inside);
    while (!pending.empty()) {
        const n2io::LengthType next = pending.back();
        pending.pop_back();
        for (const n2io::LengthType lower : containedIn(next)) {
            if (marks[static_cast<std::size_t>(lower)] != complex) {
                marks[static_cast<std::size_t>(lower)] = complex;
                pending.push_back(lower);
            }
        }
    }
}

bool PSDLayerWalk::settle(n2io::LengthType complex) {
    return complex != n2io::kInvalidSlot && settleComplex(complex);
}

bool PSDLayerWalk::settleComplex(n2io::LengthType complex) {
    if (states[static_cast<std::size_t>(complex)] == State::Settled) {
        return true;
    }
    if (!enter(complex)) {
        return false;
    }
    while (!path.empty()) {
        Frame& frame = path.back();
        if (frame.next < frame.end) {
            const n2io::LengthType next = below[frame.next++];
            const State state = states[static_cast<std::size_t>(next)];
            if (state == State::OnPath) {
                return false;
            }
            if (state == State::Settled) {
                raise(frame.complex, layers[static_cast<std::size_t>(next)]);
            } else if (!enter(next)) {
                return false;
            }
            continue;
        }
        const Frame done = frame;
        states[static_cast<std::size_t>(done.complex)] = State::Settled;
        below.resize(done.offset);
        path.pop_back();
        if (!path.empty()) {
            raise(path.back().complex, layers[static_cast<std::size_t>(done.complex)]);
        }
    }
    return true;
}

// Puts `complex` on the path at layer 1 with its definitions below
// stacked, those it contains first, each marked again: an indexing since
// its own may have marked it for another; a listed one still marked inside
// one of them lies below it already. False when a triplet whose corrective
// it lists names no complex phase the fragment keys.
bool PSDLayerWalk::enter(n2io::LengthType complex) {
    states[static_cast<std::size_t>(complex)] = State::OnPath;
    layers[static_cast<std::size_t>(complex)] = 1u;
    const std::size_t offset = below.size();
    if (!indexed(complex)) {
        indexContainment(complex);
    }
    for (const n2io::LengthType inside : containedIn(complex)) {
        marks[static_cast<std::size_t>(inside)] = complex;
        below.push_back(inside);
    }
    if (!stackListedBelow(complex)) {
        return false;
    }
    path.push_back(Frame{complex, offset, offset, below.size()});
    return true;
}

// The complex phases of the triplets whose correctives `complex` lists,
// each read through its Split chain.
bool PSDLayerWalk::stackListedBelow(n2io::LengthType complex) {
    const IdColumn inputs = graph.inputsOf(complex);
    for (n2io::LengthType i = 0; i < inputs.length(); ++i) {
        const TripletKey triplet = definitionOfInput(inputs[i]);
        if (triplet.definition == n2io::kInvalidSlot) {
            continue;
        }
        const n2io::LengthType listed = graph.complexOf(triplet);
        if (listed == n2io::kInvalidSlot) {
            return false;
        }
        stackBelow(listed, complex);
    }
    return true;
}

void PSDLayerWalk::stackBelow(n2io::LengthType belowComplex, n2io::LengthType complex) {
    if (marks[static_cast<std::size_t>(belowComplex)] != complex) {
        marks[static_cast<std::size_t>(belowComplex)] = complex;
        below.push_back(belowComplex);
    }
}

// The triplet whose corrective `input` stands for, through its Split
// chain; kInvalidSlot also for an id the fragment does not key.
TripletKey PSDLayerWalk::definitionOfInput(n2io::PersistentId input) {
    return graph.definitionThrough(keyedSlot(graph.phases(), input));
}

void PSDLayerWalk::raise(n2io::LengthType complex, std::uint32_t belowLayer) {
    if (layers[static_cast<std::size_t>(complex)] < belowLayer + 1u) {
        layers[static_cast<std::size_t>(complex)] = belowLayer + 1u;
    }
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
