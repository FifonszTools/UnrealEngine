// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/PhaseChains.h"

#include <dna3/Fragment.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>
#include <pma/PolyAllocator.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace dna3algo {
namespace impl {

N2IO_IGNORE_USELESS_CAST_PUSH

// forEachTriplet's phases: the lists of two phases or more, given by
// expression slot ascending and laid end to end - list ordinal o's entries
// take the flat places [start(o), start(o) + width(o)) - each keyed entry
// by its phase slot, and each definition's stated phases by the flat place
// of their first entry. A fragment holding no such list holds nothing
// more. The stated target and corrective marks are held for listed phases
// alone, the ones forEachTripletByPosition asks of.
class PhaseIndex {
public:
    struct Entry {
        n2io::LengthType slot;
        n2io::LengthType place;
        std::uint8_t marks;
    };

    // A definition stating a target or corrective some list of two phases
    // or more holds - one that may have triplets by position: by role, the
    // flat place of that phase's first entry, kInvalidSlot for a role phase
    // no such list holds. Any other definition's complex is read by id.
    struct StatedPlaces {
        n2io::LengthType definition;
        n2io::LengthType places[kNumDefinitionRoles];

        n2io::LengthType of(DefinitionRole role) const {
            return places[static_cast<std::size_t>(role)];
        }
    };

    // `multiPhaseLists`: the expression slots of `fragment`'s lists of two
    // phases or more, ascending.
    PhaseIndex(const dna3::Fragment& fragment,
               pma::Vector<n2io::LengthType> multiPhaseLists,
               const pma::PolyAllocator<char>& alloc) :
        phaseIds_{fragment.expressionPhases().ids()},
        lists_{std::move(multiPhaseLists)},
        starts_{makeVec<n2io::LengthType>(alloc)},
        entries_{makeVec<Entry>(alloc)},
        firstOfSlot_{makeVec<n2io::LengthType>(alloc)},
        slotOfPlace_{makeVec<n2io::LengthType>(alloc)},
        statedPlaces_{makeVec<StatedPlaces>(alloc)} {
        if (lists_.empty()) {
            return;
        }
        const IdListColumn lists = fragment.expressions().expressionPhaseIds();
        starts_.push_back(0u);
        for (const n2io::LengthType e : lists_) {
            addList(lists[e]);
        }
        std::sort(entries_.begin(), entries_.end(), [](const Entry& lhs, const Entry& rhs) {
            return lhs.slot < rhs.slot || (lhs.slot == rhs.slot && lhs.place < rhs.place);
        });
        indexFirstEntries();
        holdStatedPlaces(DefinitionRoles{fragment.psdDefinitions()});
        mark(DefinitionRole::Target, kTargetMark);
        mark(DefinitionRole::Corrective, kCorrectiveMark);
    }

    // The flat place of definition `definition`'s stated phase in `role`;
    // kInvalidSlot where no list of two phases or more holds it.
    n2io::LengthType statedPlaceOf(DefinitionRole role, n2io::LengthType definition) const {
        const auto held = std::lower_bound(statedPlaces_.begin(),
                                           statedPlaces_.end(),
                                           definition,
                                           [](const StatedPlaces& lhs, n2io::LengthType d) { return lhs.definition < d; });
        if (held == statedPlaces_.end() || held->definition != definition) {
            return n2io::kInvalidSlot;
        }
        return held->of(role);
    }

    Placement placementOf(DefinitionRole role, n2io::LengthType definition) const {
        const n2io::LengthType place = statedPlaceOf(role, definition);
        if (place == n2io::kInvalidSlot) {
            return Placement{n2io::kInvalidSlot, 0u};
        }
        const n2io::LengthType o = ordinalOf(place);
        return Placement{lists_[static_cast<std::size_t>(o)], place - start(o)};
    }

    // The flat place `offset` places past definition `definition`'s stated
    // complex, its list's last past the list's end; kInvalidSlot where no
    // list of two phases or more holds that complex.
    n2io::LengthType clampedComplexPlaceOf(n2io::LengthType definition, n2io::LengthType offset) const {
        const n2io::LengthType place = statedPlaceOf(DefinitionRole::Complex, definition);
        if (place == n2io::kInvalidSlot) {
            return place;
        }
        const n2io::LengthType last = starts_[static_cast<std::size_t>(ordinalOf(place)) + 1u] - 1u;
        return offset < last - place ? place + offset : last;
    }

    // The phase slot at flat place `place`; kInvalidSlot where the table
    // keys no phase there.
    n2io::LengthType slotAt(n2io::LengthType place) const {
        return slotOfPlace_[static_cast<std::size_t>(place)];
    }

    bool statesTargetAt(n2io::LengthType place) const {
        return markedAt(place, kTargetMark);
    }

    bool statesCorrectiveAt(n2io::LengthType place) const {
        return markedAt(place, kCorrectiveMark);
    }

    // The entries keying phase slot `slot`, place ascending.
    av::ConstArrayView<Entry> entriesOf(n2io::LengthType slot) const {
        const std::size_t first = firstOfSlotAt(slot);
        std::size_t last = first;
        while (last < entries_.size() && entries_[last].slot == slot) {
            ++last;
        }
        return {entries_.data() + first, last - first};
    }

    n2io::LengthType numLists() const {
        return static_cast<n2io::LengthType>(lists_.size());
    }

    // The expression slot of list ordinal `o`.
    n2io::LengthType listOf(n2io::LengthType o) const {
        return lists_[static_cast<std::size_t>(o)];
    }

    // The ordinal of the list holding flat place `place`.
    n2io::LengthType ordinalOf(n2io::LengthType place) const {
        return static_cast<n2io::LengthType>(std::upper_bound(starts_.begin(), starts_.end(), place) - starts_.begin()) - 1u;
    }

    n2io::LengthType start(n2io::LengthType o) const {
        return starts_[static_cast<std::size_t>(o)];
    }

    n2io::LengthType width(n2io::LengthType o) const {
        return starts_[static_cast<std::size_t>(o) + 1u] - starts_[static_cast<std::size_t>(o)];
    }

private:
    static constexpr std::uint8_t kTargetMark = 1u;
    static constexpr std::uint8_t kCorrectiveMark = 2u;

    void indexFirstEntries() {
        firstOfSlot_.assign(static_cast<std::size_t>(phaseIds_.length()), n2io::kInvalidSlot);
        for (std::size_t at = entries_.size(); at-- != 0u;) {
            const auto slot = static_cast<std::size_t>(entries_[at].slot);
            if (slot < firstOfSlot_.size()) {
                firstOfSlot_[slot] = static_cast<n2io::LengthType>(at);
            }
        }
    }

    // starts_ holds one start more than lists_, the end of the last list.
    void addList(const IdColumn& list) {
        const n2io::LengthType first = starts_.back();
        starts_.push_back(first + list.length());
        for (n2io::LengthType k = 0; k < list.length(); ++k) {
            const n2io::LengthType slot = keyedSlot(phaseIds_, list[k]);
            slotOfPlace_.push_back(slot);
            if (slot != n2io::kInvalidSlot) {
                entries_.push_back(Entry{slot, first + k, 0u});
            }
        }
    }

    // The position in entries_ of `phase`'s first entry; entries_.size()
    // when it has none.
    std::size_t firstEntryOf(n2io::PersistentId phase) const {
        return firstOfSlotAt(entries_.empty() ? n2io::kInvalidSlot : keyedSlot(phaseIds_, phase));
    }

    // The position in entries_ of the first entry keying phase slot `slot`;
    // entries_.size() for kInvalidSlot and a slot no entry keys.
    std::size_t firstOfSlotAt(n2io::LengthType slot) const {
        const n2io::LengthType at = static_cast<std::size_t>(slot) < firstOfSlot_.size()
                                        ? firstOfSlot_[static_cast<std::size_t>(slot)]
                                        : n2io::kInvalidSlot;
        return at == n2io::kInvalidSlot ? entries_.size() : static_cast<std::size_t>(at);
    }

    bool markedAt(n2io::LengthType place, std::uint8_t bit) const {
        const std::size_t at = firstOfSlotAt(slotAt(place));
        return at != entries_.size() && (entries_[at].marks & bit) != 0u;
    }

    // The one lookup by id of each role phase a definition holding an id
    // states: every later read of it is by flat place.
    void holdStatedPlaces(const DefinitionRoles& roles) {
        for (n2io::LengthType d = 0; d < roles.ids.length(); ++d) {
            if (isNull(roles.ids[d])) {
                continue;
            }
            const StatedPlaces held = statedPlacesOf(roles, d);
            if (held.of(DefinitionRole::Target) != n2io::kInvalidSlot ||
                held.of(DefinitionRole::Corrective) != n2io::kInvalidSlot) {
                statedPlaces_.push_back(held);
            }
        }
    }

    StatedPlaces statedPlacesOf(const DefinitionRoles& roles, n2io::LengthType definition) const {
        StatedPlaces held{definition, {}};
        for (DefinitionRole role = DefinitionRole::Complex; role != DefinitionRole::Count; role = nextRole(role)) {
            const std::size_t at = firstEntryOf(DefinitionRoles::cell(roles.columnOf(role), definition));
            held.places[static_cast<std::size_t>(role)] = at != entries_.size() ? entries_[at].place : n2io::kInvalidSlot;
        }
        return held;
    }

    void mark(DefinitionRole role, std::uint8_t bit) {
        for (const StatedPlaces& held : statedPlaces_) {
            const n2io::LengthType place = held.of(role);
            const std::size_t at = place == n2io::kInvalidSlot ? entries_.size() : firstOfSlotAt(slotAt(place));
            if (at != entries_.size()) {
                entries_[at].marks = static_cast<std::uint8_t>(entries_[at].marks | bit);
            }
        }
    }

    IdColumn phaseIds_;
    pma::Vector<n2io::LengthType> lists_;
    pma::Vector<n2io::LengthType> starts_;
    pma::Vector<Entry> entries_;
    // By phase slot, the position in entries_ of its first entry; held
    // only where entries_ is, so a fragment with no list of two phases or
    // more holds nothing per phase slot.
    pma::Vector<n2io::LengthType> firstOfSlot_;
    // By flat place, the phase slot keyed there: one per entry of the lists
    // of two phases or more.
    pma::Vector<n2io::LengthType> slotOfPlace_;
    // Definition ascending: one per definition stating a target or
    // corrective such a list holds, at most the definitions.
    pma::Vector<StatedPlaces> statedPlaces_;
};

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
