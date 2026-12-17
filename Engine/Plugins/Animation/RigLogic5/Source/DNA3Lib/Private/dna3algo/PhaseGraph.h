// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/PhaseChains.h"
#include "dna3algo/PhaseIndex.h"
#include "dna3algo/SlotLists.h"

#include <dna3algo/Objects.h>

#include <dna3/Fragment.h>
#include <dna3/Types.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>
#include <pma/PolyAllocator.h>

#include <cstddef>

namespace dna3algo {
namespace impl {

N2IO_IGNORE_USELESS_CAST_PUSH

// One fragment's phase graph as the PSD layer and affected-joint walks read
// it: a phase's inputs, the triplets, and the triplet a phase stands for as
// corrective, through its Split chain, the chain ends memoised per phase
// slot. No triplet is held: a phase's roles by position are read from the
// definitions stating a phase of each list of two phases or more holding
// it, so the scratch is two entries per phase slot, a few per entry of
// such a list, one per definition stating a phase of such a list, and one
// per role of a definition that has triplets by position, whatever their
// number.
class PhaseGraph {
public:
    PhaseGraph(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);

    const IdColumn& phases() const {
        return phaseIds_;
    }

    const DefinitionRoles& definitions() const {
        return roles_;
    }

    bool isSplit(n2io::LengthType slot) const {
        return slot < functionTypes_.length() && functionTypes_[slot] == dna3::ExpressionFunctionType::Split;
    }

    IdColumn inputsOf(n2io::LengthType slot) const {
        return slot < inputLists_.length() ? inputLists_[slot] : IdColumn{};
    }

    // The complex phase slot of triplet `key`; kInvalidSlot when the
    // fragment does not key it or it names none.
    n2io::LengthType complexOf(const TripletKey& key) const {
        const n2io::LengthType place = index_.clampedComplexPlaceOf(key.definition, key.offset);
        if (place == n2io::kInvalidSlot) {
            return keyedSlot(phaseIds_, DefinitionRoles::cell(roles_.complexes, key.definition));
        }
        return index_.slotAt(place);
    }

    template<class TVisit>
    bool forEachTriplet(TVisit&& visit) const {
        return impl::forEachTriplet(DefinitionRoleLists<PhaseIndex>{roles_, lists_, index_}, visit);
    }

    // Steps through the complex phase slot of every triplet by position
    // holding the phase at `slot` as its complex, target or corrective - a
    // complex phase slot more than once where several places or roles reach
    // it - holding only its place in that order, so a walk that resumes it
    // keeps no copy of what it gives.
    class RoleByPositionCursor {
    public:
        // A cursor that steps to nothing.
        RoleByPositionCursor() :
            graph_{nullptr},
            slot_{n2io::kInvalidSlot},
            places_{},
            place_{0u},
            role_{DefinitionRole::Complex},
            stater_{0u},
            ordinal_{0u},
            offset_{0u},
            complex_{n2io::kInvalidSlot},
            statedTarget_{false},
            statedCorrective_{false} {
        }

        RoleByPositionCursor(const PhaseGraph& graph, n2io::LengthType slot) :
            graph_{&graph},
            slot_{slot},
            places_{graph.byPosition_ ? graph.index_.entriesOf(slot) : av::ConstArrayView<PhaseIndex::Entry>{}},
            place_{0u},
            role_{DefinitionRole::Complex},
            stater_{0u},
            ordinal_{0u},
            offset_{0u},
            complex_{n2io::kInvalidSlot},
            statedTarget_{false},
            statedCorrective_{false} {
            if (places_.size() != 0u) {
                statedTarget_ = graph.index_.statesTargetAt(places_[0].place);
                statedCorrective_ = graph.index_.statesCorrectiveAt(places_[0].place);
                enterPlace();
            }
        }

        // Steps to the next complex phase slot; false past the last.
        bool next() {
            while (place_ < places_.size()) {
                if (nextInRole()) {
                    return true;
                }
                stater_ = 0u;
                role_ = nextRole(role_);
                if (role_ != DefinitionRole::Count) {
                    continue;
                }
                role_ = DefinitionRole::Complex;
                ++place_;
                if (place_ < places_.size()) {
                    enterPlace();
                }
            }
            return false;
        }

        // The complex phase slot the last next() stepped to; kInvalidSlot
        // when the fragment does not key it.
        n2io::LengthType complex() const {
            return complex_;
        }

    private:
        void enterPlace() {
            const n2io::LengthType place = places_[place_].place;
            ordinal_ = graph_->index_.ordinalOf(place);
            offset_ = place - graph_->index_.start(ordinal_);
        }

        av::ConstArrayView<n2io::LengthType> statersOfRole() const {
            if (role_ == DefinitionRole::Complex) {
                return graph_->complexStaters_.of(ordinal_);
            }
            const bool target = role_ == DefinitionRole::Target;
            const bool stated = target ? statedTarget_ : statedCorrective_;
            return stated ? av::ConstArrayView<n2io::LengthType>{}
                          : (target ? graph_->targetStaters_ : graph_->correctiveStaters_).of(ordinal_);
        }

        bool nextInRole() {
            const auto staters = statersOfRole();
            while (stater_ < staters.size()) {
                if (takeRoleOf(staters[stater_++])) {
                    return true;
                }
            }
            return false;
        }

        // Whether definition `d`'s triplet at this place holds the phase in
        // the cursor's role; its complex phase slot is then the cursor's. A
        // stater of the role at this list states a phase it places.
        bool takeRoleOf(n2io::LengthType d) {
            const n2io::LengthType p = graph_->index_.statedPlaceOf(role_, d) - graph_->index_.start(ordinal_);
            if (role_ == DefinitionRole::Complex) {
                const bool last = offset_ + 1u == graph_->index_.width(ordinal_);
                complex_ = slot_;
                return p <= offset_ && graph_->reachesComplex(d, offset_ - p, last);
            }
            if (p >= offset_) {
                return false;
            }
            complex_ = graph_->complexOf(TripletKey{d, offset_ - p});
            return true;
        }

        const PhaseGraph* graph_;
        n2io::LengthType slot_;
        av::ConstArrayView<PhaseIndex::Entry> places_;
        std::size_t place_;
        DefinitionRole role_;
        std::size_t stater_;
        n2io::LengthType ordinal_;
        n2io::LengthType offset_;
        n2io::LengthType complex_;
        bool statedTarget_;
        bool statedCorrective_;
    };

    template<class TVisit>
    bool forEachRoleByPositionOf(n2io::LengthType slot, TVisit&& visit) const {
        RoleByPositionCursor cursor{*this, slot};
        while (cursor.next()) {
            if (!visit(cursor.complex())) {
                return false;
            }
        }
        return true;
    }

    bool takesRoleByPosition(n2io::LengthType slot) const {
        return !forEachRoleByPositionOf(slot, [](n2io::LengthType) { return false; });
    }

    // The first triplet holding the phase at `slot` as its corrective; its
    // `definition` kInvalidSlot for kInvalidSlot and a phase none holds.
    TripletKey tripletOfSlot(n2io::LengthType slot) const {
        return slot == n2io::kInvalidSlot ? TripletKey{n2io::kInvalidSlot, 0u} : tripletOfSlot_[static_cast<std::size_t>(slot)];
    }

    // The triplet whose corrective the phase at `slot` stands for through
    // its Split chain; its `definition` kInvalidSlot for kInvalidSlot, a
    // phase no triplet holds as corrective, and a chain that breaks or
    // returns on itself. A slot that is no Split skips the call into the
    // chain walk: measured, the PSD layer queries cost 3 to 6 percent fewer
    // instructions on a PSD rig.
    TripletKey definitionThrough(n2io::LengthType slot) {
        const n2io::LengthType end =
            isSplit(slot) ? splitChainEnd(phaseIds_, functionTypes_, inputLists_, slot, &chainEnds_) : slot;
        return tripletOfSlot(end);
    }

private:
    RoleList roleListOf(DefinitionRole role, n2io::LengthType definition) const {
        return DefinitionRoleLists<PhaseIndex>{roles_, lists_, index_}.listOf(role, definition);
    }

    RoleLists roleListsOf(n2io::LengthType definition) const {
        return DefinitionRoleLists<PhaseIndex>{roles_, lists_, index_}.of(definition);
    }

    // Whether definition `definition`'s triplet `offset` places on, offset
    // 1 or more, holds a target or a corrective.
    bool holdsRole(n2io::LengthType definition, n2io::LengthType offset) const {
        const n2io::PersistentId t = roleListOf(DefinitionRole::Target, definition).at(offset);
        const n2io::PersistentId r = roleListOf(DefinitionRole::Corrective, definition).at(offset);
        return (!isNull(t) && !index_.statesTargetAt(index_.statedPlaceOf(DefinitionRole::Target, definition) + offset)) ||
               (!isNull(r) && !index_.statesCorrectiveAt(index_.statedPlaceOf(DefinitionRole::Corrective, definition) + offset));
    }

    // Whether a triplet by position of `definition` holds as complex the
    // phase `offset` places past its stated complex; at its list's last
    // place, when `last`, every later offset reads it too.
    bool reachesComplex(n2io::LengthType definition, n2io::LengthType offset, bool last) const {
        if (!last) {
            return offset != 0u && holdsRole(definition, offset);
        }
        const n2io::LengthType numOffsets = roleListsOf(definition).numOffsets();
        for (n2io::LengthType j = offset != 0u ? offset : 1u; j < numOffsets; ++j) {
            if (holdsRole(definition, j)) {
                return true;
            }
        }
        return false;
    }

    void indexStated();
    void indexPlaces(const pma::PolyAllocator<char>& alloc);
    void indexPlacesOf(n2io::LengthType o, pma::Vector<n2io::LengthType>* firstAt);

    IdColumn phaseIds_;
    FunctionTypeColumn functionTypes_;
    IdListColumn inputLists_;
    IdListColumn lists_;
    DefinitionRoles roles_;
    PhaseIndex index_;
    // By list ordinal of index_: the definitions with triplets by position
    // stating, in each role, a phase it places.
    SlotLists complexStaters_;
    SlotLists targetStaters_;
    SlotLists correctiveStaters_;
    pma::Vector<TripletKey> tripletOfSlot_;
    pma::Vector<n2io::LengthType> chainEnds_;
    // Whether some definition has triplets by position: the places are laid
    // out only then.
    bool byPosition_;
};

inline PhaseGraph::PhaseGraph(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) :
    phaseIds_{fragment.expressionPhases().ids()},
    functionTypes_{fragment.expressionPhases().functionTypes()},
    inputLists_{fragment.expressionPhases().inputPhaseIds()},
    lists_{fragment.expressions().expressionPhaseIds()},
    roles_{fragment.psdDefinitions()},
    index_{fragment, multiPhaseListsOf(lists_, alloc), alloc},
    complexStaters_{alloc},
    targetStaters_{alloc},
    correctiveStaters_{alloc},
    tripletOfSlot_{makeVec<TripletKey>(alloc)},
    chainEnds_{makeVec<n2io::LengthType>(alloc)},
    byPosition_{false} {
    const auto numPhases = static_cast<std::size_t>(phaseIds_.length());
    tripletOfSlot_.assign(numPhases, TripletKey{n2io::kInvalidSlot, 0u});
    chainEnds_.assign(numPhases, kUnwalked);
    indexStated();
    if (byPosition_) {
        indexPlaces(alloc);
    }
}

inline void PhaseGraph::indexStated() {
    SlotLists* const staters[kNumDefinitionRoles] = {&complexStaters_, &targetStaters_, &correctiveStaters_};
    for (n2io::LengthType d = 0; d < roles_.ids.length(); ++d) {
        if (isNull(roles_.ids[d])) {
            continue;
        }
        const bool byPosition = roleListsOf(d).numOffsets() >= 2u;
        byPosition_ = byPosition_ || byPosition;
        for (DefinitionRole role = DefinitionRole::Complex; role != DefinitionRole::Count && byPosition; role = nextRole(role)) {
            const n2io::LengthType place = index_.statedPlaceOf(role, d);
            if (place != n2io::kInvalidSlot) {
                staters[static_cast<std::size_t>(role)]->add(index_.ordinalOf(place), d);
            }
        }
        const n2io::LengthType corrective = keyedSlot(phaseIds_, DefinitionRoles::cell(roles_.correctives, d));
        if (corrective != n2io::kInvalidSlot &&
            tripletOfSlot_[static_cast<std::size_t>(corrective)].definition == n2io::kInvalidSlot) {
            tripletOfSlot_[static_cast<std::size_t>(corrective)] = TripletKey{d, 0u};
        }
    }
    for (SlotLists* const list : staters) {
        if (byPosition_) {
            list->settle(index_.numLists());
        }
    }
}

// Gives each corrective phase no definition states the first triplet
// holding it by position, list by list.
inline void PhaseGraph::indexPlaces(const pma::PolyAllocator<char>& alloc) {
    auto firstAt = makeVec<n2io::LengthType>(alloc);
    for (n2io::LengthType o = 0; o < index_.numLists(); ++o) {
        indexPlacesOf(o, &firstAt);
    }
}

// At each place of list ordinal `o`, the first definition in table order
// stating a corrective ahead of it in the list, read from the place it
// states; `firstAt` is the scratch of the places' first staters.
inline void PhaseGraph::indexPlacesOf(n2io::LengthType o, pma::Vector<n2io::LengthType>* firstAt) {
    const auto staters = correctiveStaters_.of(o);
    if (staters.size() == 0u) {
        return;
    }
    const n2io::LengthType start = index_.start(o);
    const n2io::LengthType width = index_.width(o);
    firstAt->assign(static_cast<std::size_t>(width), n2io::kInvalidSlot);
    for (const n2io::LengthType d : staters) {
        const n2io::LengthType position = index_.statedPlaceOf(DefinitionRole::Corrective, d) - start;
        n2io::LengthType& first = (*firstAt)[static_cast<std::size_t>(position)];
        first = d < first ? d : first;
    }
    TripletKey running{n2io::kInvalidSlot, 0u};
    for (n2io::LengthType k = 0; k < width; ++k) {
        const n2io::LengthType slot = index_.slotAt(start + k);
        if (slot != n2io::kInvalidSlot && running.definition != n2io::kInvalidSlot && !index_.statesCorrectiveAt(start + k)) {
            keepEarlier(&tripletOfSlot_[static_cast<std::size_t>(slot)], TripletKey{running.definition, k - running.offset});
        }
        if ((*firstAt)[static_cast<std::size_t>(k)] < running.definition) {
            running = TripletKey{(*firstAt)[static_cast<std::size_t>(k)], k};
        }
    }
}

N2IO_IGNORE_USELESS_CAST_POP

// psdDefinitions' delivery past its checks. A unit of its own: in the unit
// of psdLayers, the graph's chain reads it inlines leave keyedSlot out of
// line in psdLayers' walk, about 1 percent more instructions there.
Result deliverControlDefinitions(const dna3::Fragment& fragment,
                                 PSDDefinitionEnumerator* enumerator,
                                 const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3algo
