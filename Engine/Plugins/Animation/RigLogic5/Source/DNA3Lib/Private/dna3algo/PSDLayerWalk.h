// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Common.h"
#include "dna3algo/PhaseChains.h"
#include "dna3algo/PhaseGraph.h"
#include "dna3algo/SlotLists.h"

#include <dna3/Fragment.h>

#include <arrayview/ArrayView.h>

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

    // What the containment search has charged: each rarest-list entry it
    // read, the one ending a read included, and all the base inputs of
    // each candidate it tested, however soon the test failed.
    std::size_t numContainmentSteps() const {
        return numContainmentSteps_;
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

    pma::Vector<n2io::LengthType> collectBases(const pma::PolyAllocator<char>& alloc);
    void collectRarest(const pma::Vector<n2io::LengthType>& numHolders);
    void indexContainment(n2io::LengthType complex);
    std::size_t collectCandidates(n2io::LengthType complex);
    void collectContained(n2io::LengthType complex, std::size_t offset);
    bool holdsAll(n2io::LengthType complex, n2io::LengthType candidate);
    void cover(n2io::LengthType complex, n2io::LengthType inside);
    bool settleComplex(n2io::LengthType complex);
    bool enter(n2io::LengthType complex);
    bool stackListedBelow(n2io::LengthType complex);
    void stackBelow(n2io::LengthType belowComplex, n2io::LengthType complex);
    TripletKey definitionOfInput(n2io::PersistentId input);
    void raise(n2io::LengthType complex, std::uint32_t belowLayer);

    std::size_t sizeOf(n2io::LengthType complex) const {
        return baseInputs.of(complex).size();
    }

    n2io::LengthType complexAt(n2io::LengthType position) const {
        return byLength.values()[static_cast<std::size_t>(position)];
    }

    bool indexed(n2io::LengthType complex) const {
        return positions[static_cast<std::size_t>(complex)] != n2io::kInvalidSlot;
    }

    av::ConstArrayView<n2io::LengthType> containedIn(n2io::LengthType complex) const {
        const auto position = static_cast<std::size_t>(positions[static_cast<std::size_t>(complex)]);
        const std::size_t first = containedStarts[position];
        return {contained.data() + first, containedStarts[position + 1u] - first};
    }

    PhaseGraph graph;
    // The base inputs of each complex phase a triplet names, by phase slot.
    SlotLists baseInputs;
    // The complex phases of two base inputs or more by the length of their
    // base inputs: laid out, ascending in length, then in slot, the order
    // whose positions `rarest` and `candidates` hold. By base input, the
    // positions, ascending, of those whose rarest base input it is: the one
    // the fewest complex phases hold, the lowest slot of those. A complex
    // phase lies among the candidates of every complex phase containing it.
    SlotLists byLength;
    SlotLists rarest;
    // The complex phases strictly inside each indexed complex phase's base
    // inputs, two or more, inside no other complex phase it contains: the
    // rest of what it contains lies below those, so its layer and the
    // cycles it reaches are the same. Indexed are the complex phases the
    // walk enters and those inside them, each after those inside it:
    // complex phase c's entries are [containedStarts[p], containedStarts[p
    // + 1]), p = positions[c], kInvalidSlot until c is indexed. Laid out as
    // collectContained finds them and read while it runs, which SlotLists,
    // read once settled, does not allow.
    pma::Vector<n2io::LengthType> contained;
    pma::Vector<std::size_t> containedStarts;
    pma::Vector<n2io::LengthType> positions;
    // Positions in byLength's order: the candidates of the complex phase
    // being indexed, those of one inside it above them.
    pma::Vector<n2io::LengthType> candidates;
    pma::Vector<n2io::LengthType> pending;
    std::size_t numContainmentSteps_;
    // marks[s] == c: complex phase s stacked below complex phase c, or
    // marked inside one taken for c when c was indexed, by no indexing
    // since.
    pma::Vector<n2io::LengthType> marks;
    pma::Vector<std::uint32_t> layers;
    pma::Vector<State> states;
    pma::Vector<n2io::LengthType> below;
    pma::Vector<Frame> path;
};

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
