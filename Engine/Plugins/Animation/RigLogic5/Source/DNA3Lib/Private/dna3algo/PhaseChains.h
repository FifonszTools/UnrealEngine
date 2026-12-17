// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/views/ExpressionPhases.h>
#include <dna3/views/Expressions.h>
#include <dna3/views/PSDDefinitions.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <arrayview/ArrayView.h>

#include <cstddef>
#include <cstdint>

namespace dna3algo {
namespace impl {

using IdColumn = n2io::Buffer<const n2io::PersistentId>;
using FunctionTypeColumn = n2io::Buffer<const dna3::ExpressionFunctionType>;
using IdListColumn = n2io::Buffer<n2io::Buffer<const n2io::PersistentId>>;

// A Split slot of a chain memo not walked yet; no phase slot reaches it.
constexpr n2io::LengthType kUnwalked = n2io::kInvalidSlot - 1u;

N2IO_IGNORE_USELESS_CAST_PUSH

// The phase slot ending the Split source chain from `slot`: `slot` itself
// for a phase that is no Split (one without a function type included);
// kInvalidSlot when the chain breaks - a Split with no input, a source the
// table does not key - or returns on itself: a chain cannot be longer than
// the phase table. `ends`, when given, holds one entry per phase slot,
// kUnwalked at first, and memoises the end of each Split slot walked: a
// slot is marked as ending nowhere when met, so a chain returning to it
// ends there, and takes the end the walk found behind it. Every caller
// gives `ends`; the null branches stay: dropped, psdLayers and psdLayerOf,
// which inline this walk into their base collection, measured 0.2 to 0.4
// percent more instructions under gcc 11.
inline n2io::LengthType splitChainEnd(const IdColumn& ids,
                                      const FunctionTypeColumn& functionTypes,
                                      const IdListColumn& inputLists,
                                      n2io::LengthType slot,
                                      pma::Vector<n2io::LengthType>* ends = nullptr) {
    n2io::LengthType end = n2io::kInvalidSlot;
    n2io::LengthType at = slot;
    for (n2io::LengthType step = 0; step < ids.length() && at != n2io::kInvalidSlot; ++step) {
        if (at >= functionTypes.length() || functionTypes[at] != dna3::ExpressionFunctionType::Split) {
            end = at;
            break;
        }
        if (ends != nullptr) {
            n2io::LengthType& memo = (*ends)[static_cast<std::size_t>(at)];
            if (memo != kUnwalked) {
                end = memo;
                break;
            }
            memo = n2io::kInvalidSlot;
        }
        at = at < inputLists.length() && inputLists[at].length() != 0u ? keyedSlot(ids, inputLists[at][0]) : n2io::kInvalidSlot;
    }
    if (ends != nullptr && end != n2io::kInvalidSlot) {
        for (at = slot; at != end && (*ends)[static_cast<std::size_t>(at)] == n2io::kInvalidSlot;
             at = keyedSlot(ids, inputLists[at][0])) {
            (*ends)[static_cast<std::size_t>(at)] = end;
        }
    }
    return end;
}

// A definition's roles, in the order of its role columns.
enum class DefinitionRole : std::uint8_t {
    Complex,
    Target,
    Corrective,
    Count  // sentinel - keep last
};

constexpr std::size_t kNumDefinitionRoles = static_cast<std::size_t>(DefinitionRole::Count);

// The role after `role` in column order; Count after the last.
constexpr DefinitionRole nextRole(DefinitionRole role) {
    return static_cast<DefinitionRole>(static_cast<std::uint8_t>(role) + 1u);
}

// The role columns of one fragment's PSD definitions; a cell past its
// column's length is null.
struct DefinitionRoles {
    IdColumn ids;
    IdColumn complexes;
    IdColumn targets;
    IdColumn correctives;

    explicit DefinitionRoles(const dna3::PSDDefinitions<dna3::ReadOnly>& definitions) :
        ids{definitions.ids()},
        complexes{definitions.complexExpressionPhaseIds()},
        targets{definitions.targetExpressionPhaseIds()},
        correctives{definitions.correctiveExpressionPhaseIds()} {
    }

    static n2io::PersistentId cell(const IdColumn& column, n2io::LengthType definition) {
        return definition < column.length() ? column[definition] : n2io::PersistentId{};
    }

    const IdColumn& columnOf(DefinitionRole role) const {
        return role == DefinitionRole::Complex ? complexes : (role == DefinitionRole::Target ? targets : correctives);
    }
};

// One definition's complex, target and corrective phase `offset` places
// past its stated ones; a null target or corrective takes no role there.
struct Triplet {
    n2io::LengthType definition;
    n2io::LengthType offset;
    n2io::PersistentId complex;
    n2io::PersistentId target;
    n2io::PersistentId corrective;
};

// Where a phase stands: the first expression list of two phases or more
// holding it, in table order, and its position there; `list` kInvalidSlot
// where none holds it (a phase alone in its list has no later phase).
struct Placement {
    n2io::LengthType list;
    n2io::LengthType position;
};

// A stated role phase read along its expression list.
class RoleList {
public:
    RoleList(const IdListColumn& lists, const Placement& placement, n2io::PersistentId stated) :
        list_{placement.list == n2io::kInvalidSlot ? IdColumn{} : lists[placement.list]},
        position_{placement.position},
        stated_{stated} {
    }

    // The offsets the list holds a phase at, the stated one included.
    n2io::LengthType span() const {
        return list_.length() == 0u ? 1u : list_.length() - position_;
    }

    // The phase at `offset`; null past the list's end.
    n2io::PersistentId at(n2io::LengthType offset) const {
        return list_.length() != 0u && offset < span() ? list_[position_ + offset] : n2io::PersistentId{};
    }

    // The phase at `offset`, the list's last past its end.
    n2io::PersistentId clampedAt(n2io::LengthType offset) const {
        if (list_.length() == 0u) {
            return stated_;
        }
        return offset < span() ? list_[position_ + offset] : list_[list_.length() - 1u];
    }

private:
    IdColumn list_;
    n2io::LengthType position_;
    n2io::PersistentId stated_;
};

// Visits the stated triplet of every definition holding an id, in table
// order; false when `visit` stops the walk.
template<class TVisit>
bool forEachStatedTriplet(const DefinitionRoles& roles, TVisit&& visit) {
    for (n2io::LengthType d = 0; d < roles.ids.length(); ++d) {
        if (!isNull(roles.ids[d]) && !visit(Triplet{d,
                                                    0u,
                                                    DefinitionRoles::cell(roles.complexes, d),
                                                    DefinitionRoles::cell(roles.targets, d),
                                                    DefinitionRoles::cell(roles.correctives, d)})) {
            return false;
        }
    }
    return true;
}

// A definition's stated target and corrective read along their lists;
// forEachTripletByPosition steps over offsets 1 up to numOffsets().
struct RoleLists {
    RoleList target;
    RoleList corrective;

    n2io::LengthType numOffsets() const {
        return target.span() > corrective.span() ? target.span() : corrective.span();
    }
};

// The role lists of each definition, read through `phases` as
// forEachTripletByPosition reads them.
template<class TPhases>
class DefinitionRoleLists {
public:
    DefinitionRoleLists(const DefinitionRoles& roles, const IdListColumn& lists, const TPhases& phases) :
        roles_{roles},
        lists_{lists},
        phases_{phases} {
    }

    RoleLists of(n2io::LengthType definition) const {
        return RoleLists{listOf(DefinitionRole::Target, definition), listOf(DefinitionRole::Corrective, definition)};
    }

    RoleList listOf(DefinitionRole role, n2io::LengthType definition) const {
        return RoleList{lists_, phases_.placementOf(role, definition), DefinitionRoles::cell(roles_.columnOf(role), definition)};
    }

    const DefinitionRoles& roles() const {
        return roles_;
    }

    const TPhases& phases() const {
        return phases_;
    }

private:
    const DefinitionRoles& roles_;
    const IdListColumn& lists_;
    const TPhases& phases_;
};

// Visits the triplets by position of every definition holding an id, by
// definition in table order, offset ascending, each holding a target or a
// corrective; false when `visit` stops the walk. The phases answer a
// definition's placementOf and statedPlaceOf in a role, and whether a
// definition holding an id states the phase at a flat place as its target
// (statesTargetAt) or its corrective (statesCorrectiveAt).
template<class TPhases, class TVisit>
bool forEachTripletByPosition(const DefinitionRoleLists<TPhases>& roleLists, TVisit&& visit) {
    const DefinitionRoles& roles = roleLists.roles();
    const TPhases& phases = roleLists.phases();
    for (n2io::LengthType d = 0; d < roles.ids.length(); ++d) {
        if (isNull(roles.ids[d])) {
            continue;
        }
        const RoleLists stated = roleLists.of(d);
        const n2io::LengthType numOffsets = stated.numOffsets();
        if (numOffsets < 2u) {
            continue;
        }
        const RoleList complex = roleLists.listOf(DefinitionRole::Complex, d);
        // A phase the list holds at an offset lies at the flat place that
        // offset past its stated one.
        const n2io::LengthType targetPlace = phases.statedPlaceOf(DefinitionRole::Target, d);
        const n2io::LengthType correctivePlace = phases.statedPlaceOf(DefinitionRole::Corrective, d);
        for (n2io::LengthType j = 1; j < numOffsets; ++j) {
            const n2io::PersistentId t = stated.target.at(j);
            const n2io::PersistentId r = stated.corrective.at(j);
            const n2io::PersistentId roleTarget = isNull(t) || phases.statesTargetAt(targetPlace + j) ? n2io::PersistentId{} : t;
            const n2io::PersistentId roleCorrective =
                isNull(r) || phases.statesCorrectiveAt(correctivePlace + j) ? n2io::PersistentId{} : r;
            if ((!isNull(roleTarget) || !isNull(roleCorrective)) &&
                !visit(Triplet{d, j, complex.clampedAt(j), roleTarget, roleCorrective})) {
                return false;
            }
        }
    }
    return true;
}

// The steps forEachTripletByPosition makes - one an offset past a
// definition's stated phases, whether the offset gives a role or not - in
// one pass over the definitions; at most definitions x the longest list.
template<class TPhases>
std::uint64_t numStepsByPosition(const DefinitionRoleLists<TPhases>& roleLists) {
    const DefinitionRoles& roles = roleLists.roles();
    std::uint64_t num = 0u;
    for (n2io::LengthType d = 0; d < roles.ids.length(); ++d) {
        num += isNull(roles.ids[d]) ? 0u : roleLists.of(d).numOffsets() - 1u;
    }
    return num;
}

// Every triplet: the stated ones, then the ones by position.
template<class TPhases, class TVisit>
bool forEachTriplet(const DefinitionRoleLists<TPhases>& roleLists, TVisit&& visit) {
    return forEachStatedTriplet(roleLists.roles(), visit) && forEachTripletByPosition(roleLists, visit);
}

// The first `end` definition ids of `ids`, every one where it holds fewer.
inline av::ConstArrayView<n2io::PersistentId> idsBelow(const IdColumn& ids, n2io::LengthType end) {
    return {ids.data(), static_cast<std::size_t>(end < ids.length() ? end : ids.length())};
}

// The first definition slot of `ids` holding an id whose cell of `column`
// is `phase`; kInvalidSlot when none.
inline n2io::LengthType statingSlot(av::ConstArrayView<n2io::PersistentId> ids,
                                    const IdColumn& column,
                                    n2io::PersistentId phase) {
    const auto numIds = static_cast<n2io::LengthType>(ids.size());
    const n2io::LengthType listed = numIds < column.length() ? numIds : column.length();
    for (n2io::LengthType d = 0; d < listed; ++d) {
        if (column[d] == phase && !isNull(ids[static_cast<std::size_t>(d)])) {
            return d;
        }
    }
    return n2io::kInvalidSlot;
}

// Whether `list` gives its phases roles by position: a phase alone in its
// list has no later phase.
inline bool isMultiPhaseList(const IdColumn& list) {
    return list.length() >= 2u;
}

// Visits each expression list of two phases or more with its slot, in
// table order; false when `visit` stops the walk. The lists are read
// through the column's iterator, which binds the outer header once.
template<class TVisit>
bool forEachMultiPhaseList(const IdListColumn& lists, TVisit&& visit) {
    n2io::LengthType e = 0u;
    for (const IdColumn list : lists) {
        if (isMultiPhaseList(list) && !visit(e, list)) {
            return false;
        }
        ++e;
    }
    return true;
}

// The expression slots of the lists of two phases or more, ascending.
inline pma::Vector<n2io::LengthType> multiPhaseListsOf(const IdListColumn& lists, const pma::PolyAllocator<char>& alloc) {
    auto found = makeVec<n2io::LengthType>(alloc);
    N2IO_UNUSED(forEachMultiPhaseList(lists, [&found](n2io::LengthType e, const IdColumn&) {
        found.push_back(e);
        return true;
    }));
    return found;
}

// The first position at or past `from` where `list` holds `phase`; the
// list's length where none does.
inline n2io::LengthType positionFrom(const IdColumn& list, n2io::LengthType from, n2io::PersistentId phase) {
    for (n2io::LengthType k = from; k < list.length(); ++k) {
        if (list[k] == phase) {
            return k;
        }
    }
    return list.length();
}

// Where `phase` stands, read by scanning, allocation-free; no placement for
// a phase the fragment does not key.
inline Placement scannedPlacementOf(const IdColumn& phaseIds, const IdListColumn& lists, n2io::PersistentId phase) {
    Placement found{n2io::kInvalidSlot, 0u};
    if (keyedSlot(phaseIds, phase) == n2io::kInvalidSlot) {
        return found;
    }
    N2IO_UNUSED(forEachMultiPhaseList(lists, [&found, phase](n2io::LengthType e, const IdColumn& list) {
        const n2io::LengthType k = positionFrom(list, 0u, phase);
        if (k != list.length()) {
            found = Placement{e, k};
        }
        return k == list.length();
    }));
    return found;
}

// A triplet named by its definition slot and its offset.
struct TripletKey {
    n2io::LengthType definition;
    n2io::LengthType offset;
};

// `*held` becomes `candidate` where it is earlier: by definition, then
// offset.
inline void keepEarlier(TripletKey* held, const TripletKey& candidate) {
    if (candidate.definition < held->definition ||
        (candidate.definition == held->definition && candidate.offset < held->offset)) {
        *held = candidate;
    }
}

// The triplets by position holding `phase` as corrective, searched from
// the places of the lists of two phases or more: a definition's triplet
// is read at a place only where its stated corrective is first placed
// there, so the search makes one pass over the lists, a scan of the
// definitions for each place ahead of `phase` in a list holding it, and a
// pass more only for a place a definition states.
class CorrectiveByPositionSearch {
public:
    CorrectiveByPositionSearch(const dna3::Fragment& fragment, const DefinitionRoles& roles, n2io::PersistentId phase) :
        phaseIds_{fragment.expressionPhases().ids()},
        lists_{fragment.expressions().expressionPhaseIds()},
        roles_{roles},
        phase_{phase} {
    }

    const IdColumn& phaseIds() const {
        return phaseIds_;
    }

    const IdListColumn& lists() const {
        return lists_;
    }

    // The first triplet by definition, then offset; its `definition`
    // kInvalidSlot when none holds the phase.
    // A triplet of the first definition ends the search: no other is
    // earlier.
    TripletKey first() const {
        TripletKey found{n2io::kInvalidSlot, 0u};
        N2IO_UNUSED(forEachMultiPhaseList(lists_, [this, &found](n2io::LengthType e, const IdColumn& list) {
            const n2io::LengthType last = lastPositionOf(list);
            for (n2io::LengthType j = 0; j < last && found.definition != 0u; ++j) {
                keepEarlier(&found, statedAt(Placement{e, j}, list, found.definition));
            }
            return found.definition != 0u;
        }));
        return found;
    }

private:
    // The last position of `list` holding the searched phase; 0 where none
    // does, as where only its first does: no place is ahead of it.
    n2io::LengthType lastPositionOf(const IdColumn& list) const {
        n2io::LengthType k = list.length();
        while (k != 0u && list[k - 1u] != phase_) {
            --k;
        }
        return k == 0u ? 0u : k - 1u;
    }

    // The triplet of the first definition below `end` stating the phase at
    // `at` as its corrective, that phase first placed there, holding the
    // searched phase past it; its `definition` kInvalidSlot otherwise. A
    // definition states one corrective, first placed at one place, so no
    // definition at or past the earliest found yet can be earlier.
    TripletKey statedAt(const Placement& at, const IdColumn& list, n2io::LengthType end) const {
        const TripletKey none{n2io::kInvalidSlot, 0u};
        const n2io::PersistentId stated = list[at.position];
        const n2io::LengthType d =
            isNull(stated) ? n2io::kInvalidSlot : statingSlot(idsBelow(roles_.ids, end), roles_.correctives, stated);
        const n2io::LengthType k = d == n2io::kInvalidSlot ? list.length() : positionFrom(list, at.position + 1u, phase_);
        if (k == list.length()) {
            return none;
        }
        const Placement placement = scannedPlacementOf(phaseIds_, lists_, stated);
        return placement.list == at.list && placement.position == at.position ? TripletKey{d, k - at.position} : none;
    }

    IdColumn phaseIds_;
    IdListColumn lists_;
    const DefinitionRoles& roles_;
    n2io::PersistentId phase_;
};

// The first triplet by position holding `phase` as its corrective, read
// allocation-free; its `definition` kInvalidSlot when none does.
inline Triplet tripletByPositionOfCorrective(const dna3::Fragment& fragment,
                                             const DefinitionRoles& roles,
                                             n2io::PersistentId phase) {
    const CorrectiveByPositionSearch search{fragment, roles, phase};
    const TripletKey key = search.first();
    Triplet found{key.definition, key.offset, n2io::PersistentId{}, n2io::PersistentId{}, n2io::PersistentId{}};
    const IdColumn& phaseIds = search.phaseIds();
    const IdListColumn& lists = search.lists();
    if (found.definition != n2io::kInvalidSlot) {
        const n2io::PersistentId complex = DefinitionRoles::cell(roles.complexes, found.definition);
        const n2io::PersistentId target = DefinitionRoles::cell(roles.targets, found.definition);
        const n2io::PersistentId t = RoleList{lists, scannedPlacementOf(phaseIds, lists, target), target}.at(found.offset);
        found.complex = RoleList{lists, scannedPlacementOf(phaseIds, lists, complex), complex}.clampedAt(found.offset);
        found.target = isNull(t) || statingSlot(idsBelow(roles.ids, roles.ids.length()), roles.targets, t) != n2io::kInvalidSlot
                           ? n2io::PersistentId{}
                           : t;
        found.corrective = phase;
    }
    return found;
}

// The first triplet holding `phase` as its corrective, read
// allocation-free; its `definition` kInvalidSlot when none does. A phase
// holds it by its places in the lists, whether or not the phase table keys
// it, as the triplets forEachTriplet visits do. A stated corrective costs a
// scan of the definitions' ids and correctives, and reads no other column;
// any other phase one pass over the lists more, as
// CorrectiveByPositionSearch makes it.
inline Triplet tripletOfCorrective(const dna3::Fragment& fragment, n2io::PersistentId phase) {
    if (isNull(phase)) {
        return Triplet{n2io::kInvalidSlot, 0u, n2io::PersistentId{}, n2io::PersistentId{}, n2io::PersistentId{}};
    }
    const auto definitions = fragment.psdDefinitions();
    const DefinitionRoles roles{definitions};
    const n2io::LengthType d = statingSlot(idsBelow(roles.ids, roles.ids.length()), roles.correctives, phase);
    if (d != n2io::kInvalidSlot) {
        return Triplet{d, 0u, DefinitionRoles::cell(roles.complexes, d), DefinitionRoles::cell(roles.targets, d), phase};
    }
    return tripletByPositionOfCorrective(fragment, roles, phase);
}

// Whether a scratch of one entry per entry of `column` is addressable: a
// stated length past std::size_t (a 32-bit build) is not.
template<class TColumn>
bool scratchHolds(const TColumn& column) {
    return static_cast<n2io::LengthType>(static_cast<std::size_t>(column.length())) == column.length();
}

N2IO_IGNORE_USELESS_CAST_POP

}  // namespace impl
}  // namespace dna3algo
