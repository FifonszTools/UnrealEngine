// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Common.h"
#include "dna3algo/PhaseChains.h"
#include "dna3algo/PhaseGraph.h"
#include "dna3algo/SlotLists.h"

#include <dna3/Fragment.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <cstddef>
#include <cstdint>

namespace dna3algo {
namespace impl {

N2IO_IGNORE_USELESS_CAST_PUSH

// The layers of the complex phases of one fragment's PSD triplets,
// settled on demand by a depth-first walk over the triplets below each: a
// triplet's layer is its complex phase's, so a complex phase is settled
// once however many triplets name it, and a Split chain is walked once.
class PSDLayerWalk {
public:
    PSDLayerWalk(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc_);

    const PhaseGraph& phaseGraph() const {
        return graph;
    }

    // Settles the complex phase at slot `complex` and every complex phase
    // below it; false for kInvalidSlot, and when a triplet the walk reaches
    // names a complex phase the fragment does not key, or names none, or
    // the walk returns to a complex phase on its path.
    bool settle(n2io::LengthType complex);

    // The layer of a complex phase `settle` returned true for.
    std::uint32_t layerOf(n2io::LengthType complex) const {
        return layers[static_cast<std::size_t>(complex)];
    }

private:
    enum class State : std::uint8_t {
        Open,
        OnPath,
        Settled
    };

    // A complex phase on the path; its definitions below are the stack
    // entries [offset, end), `next` the one to visit.
    struct Frame {
        n2io::LengthType complex;
        std::size_t offset;
        std::size_t next;
        std::size_t end;
    };

    void collectBases(const pma::PolyAllocator<char>& alloc);
    bool settleComplex(n2io::LengthType complex);
    bool enter(n2io::LengthType complex);
    bool stackListedBelow(n2io::LengthType complex);
    void stackContainedBelow(n2io::LengthType complex);
    void stackBelow(n2io::LengthType belowComplex, n2io::LengthType complex);
    TripletKey definitionOfInput(n2io::PersistentId input);
    void raise(n2io::LengthType complex, std::uint32_t belowLayer);

    PhaseGraph graph;
    // The base inputs of each complex phase a triplet names, and the complex phases holding each base input, by phase slot.
    SlotLists baseInputs;
    SlotLists holders;
    // marks[s] == c: complex phase s already stacked below complex phase c.
    pma::Vector<n2io::LengthType> marks;
    // While stackContainedBelow runs for one complex phase: shared[h], the
    // base inputs holder h has in common with it, nonzero at the holders
    // `touched` lists; all zero and empty otherwise.
    pma::Vector<n2io::LengthType> shared;
    pma::Vector<n2io::LengthType> touched;
    pma::Vector<std::uint32_t> layers;
    pma::Vector<State> states;
    pma::Vector<n2io::LengthType> below;
    pma::Vector<Frame> path;
};

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
