// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "dna3algo/Analysis.h"
#include "dna3algo/Common.h"
#include "dna3algo/DeltaRows.h"
#include "dna3algo/Selection.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <dna3/types/Objects.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <pma/PolyAllocator.h>
#include <pma/TypeDefs.h>

#include <cstdint>

namespace dna3algo {
namespace impl {

// The ML operations of the units read and the chains their
// dependencyOperationIds form, checked for a removal: whether every
// unselected operation can still be evaluated with the selected ones gone
// and each element naming one nulled in place. The check reads no
// configuration width.
class MLDependencyChains {
public:
    // What the removal leaves of a unit's lists: no element names a selected
    // operation; a gather alone names one; a weighted sum, with or without a
    // gather, names one; an unselected operation of another type names one.
    // Ordered: of two units' losses the later stands for both.
    enum class Loss : std::uint8_t {
        None,
        GatherNulled,
        SumNulled,
        Unevaluable,
    };

    static Loss lossOf(const dna3::Fragment& fragment, std::uint32_t chunk, const Selection& selection) {
        const auto unit = fragment.mlOperations(chunk);
        const auto ids = unit.ids();
        const auto types = unit.types();
        const auto lists = unit.dependencyOperationIds();
        const auto length = ids.length();
        Loss loss = Loss::None;
        for (n2io::LengthType s = 0; s < length; ++s) {
            if (isNull(ids[s]) || selection.contains(ids[s]) || !namesSelected(rowOf(lists, s), selection)) {
                continue;
            }
            const auto type = typeAt(types, s);
            if (type == dna3::MLOperationType::Gather) {
                loss = loss == Loss::None ? Loss::GatherNulled : loss;
                continue;
            }
            if (type != dna3::MLOperationType::WeightedSum) {
                return Loss::Unevaluable;
            }
            loss = Loss::SumNulled;
        }
        return loss;
    }

    MLDependencyChains(const Selection& selection_, const pma::PolyAllocator<char>& alloc_) :
        selection{selection_},
        alloc{alloc_},
        sites{},
        operations{makeHashed<OperationMap>(alloc_)},
        listers{makeHashed<EdgeMap>(alloc_)},
        readers{makeHashed<EdgeMap>(alloc_)},
        reads{makeVec<ControlEntry>(alloc_)},
        writes{makeVec<ControlEntry>(alloc_)},
        pending{makeVec<n2io::PersistentId>(alloc_)},
        emptied{makeHashed<PidSet>(alloc_)},
        behind{makeHashed<PidSet>(alloc_)},
        keptReaching{makeHashed<PidSet>(alloc_)},
        declaredReaching{makeHashed<PidSet>(alloc_)},
        reported{makeHashed<PidSet>(alloc_)} {
    }

    void read(const dna3::Fragment& fragment, std::uint32_t chunk) {
        readOperations(fragment.mlOperations(chunk));
        readControlEntries(fragment.mlControlScatters(chunk).controlScatters(), writes);
        readControlEntries(fragment.mlGathers(chunk).gathers(), reads);
        ++sites;
    }

    // False where the removal would leave an unselected operation that
    // cannot be evaluated, no unit's lossOf being Unevaluable. Run once,
    // after the last read.
    bool check() {
        return emptiedSumsUnread();
    }

    // Calls `report(gather, scatter)` once per gather reading an ML control
    // that a control scatter of its unit writes which reached that scatter
    // through operations of the unit and, the selected ones gone, no longer
    // does: the gather is left to run in list order, ahead of the write it
    // was behind. `scatter` = the first such writer walked. A writer of
    // another unit or fragment orders no gather through the lists. Only a
    // writer of a control read by a gather of its unit behind a selected
    // operation is walked. Run once, after check().
    template<class TReport>
    void visitCutGathers(TReport report) {
        if (reads.empty() || writes.empty()) {
            return;
        }
        collectBehind();
        collectReaders();
        n2io::PersistentId walked{};
        for (const ControlEntry& writing : writes) {
            const auto reading = readers.find(writing.control);
            const Operation* scatter = kept(writing.operation);
            const bool writer = scatter != nullptr && scatter->type == dna3::MLOperationType::ControlScatter;
            if (reading == readers.end() || !writer || !anyOfUnit(reading->second, scatter->site)) {
                continue;
            }
            if (!(walked == writing.operation)) {
                collectReaching(Walk{writing.operation, scatter->site, Through::Kept}, keptReaching);
                collectReaching(Walk{writing.operation, scatter->site, Through::Every}, declaredReaching);
                walked = writing.operation;
            }
            for (const n2io::PersistentId gather : reading->second) {
                if (cutFrom(gather) && reported.insert(gather).second) {
                    report(gather, writing.operation);
                }
            }
        }
    }

private:
    // `named` = the elements that stay named: neither null nor selected nor
    // a weighted sum left without a named term. `site` = the unit read.
    struct Operation {
        dna3::MLOperationType type;
        n2io::LengthType named;
        std::uint32_t site;
    };

    // An ML control that stays, in an entry - a control scatter's output or a
    // gather's input - with the operation the entry names.
    struct ControlEntry {
        n2io::PersistentId operation;
        n2io::PersistentId control;
    };

    // Whether a walk along the lists passes a selected operation.
    enum class Through : std::uint8_t {
        Kept,
        Every,
    };

    // A walk from a control scatter of unit `site` over the operations of
    // that unit naming it.
    struct Walk {
        n2io::PersistentId scatter;
        std::uint32_t site;
        Through through;
    };

    using OperationMap = pma::UnorderedMap<n2io::PersistentId, Operation>;

    // An operation past a types column shorter than the ids is of no kind.
    static dna3::MLOperationType typeAt(n2io::Buffer<const dna3::MLOperationType> types, n2io::LengthType slot) {
        return slot < types.length() ? types[slot] : dna3::MLOperationType::Invalid;
    }

    static bool namesSelected(n2io::Buffer<const n2io::PersistentId> list, const Selection& selection) {
        const auto length = list.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (!isNull(list[k]) && selection.contains(list[k])) {
                return true;
            }
        }
        return false;
    }

    template<class TOperations>
    void readOperations(const TOperations& unit) {
        const auto ids = unit.ids();
        const auto types = unit.types();
        const auto lists = unit.dependencyOperationIds();
        const auto length = ids.length();
        for (n2io::LengthType s = 0; s < length; ++s) {
            // An id's first slot is its operation.
            if (!isNull(ids[s]) && operations.count(ids[s]) == 0u) {
                readOperation(ids[s], typeAt(types, s), rowOf(lists, s));
            }
        }
    }

    void readOperation(n2io::PersistentId id, dna3::MLOperationType type, n2io::Buffer<const n2io::PersistentId> list) {
        Operation operation{type, 0u, sites};
        bool loses = false;
        const auto length = list.length();
        for (n2io::LengthType k = 0; k < length; ++k) {
            if (isNull(list[k])) {
                continue;
            }
            link(listers, list[k], id, alloc);
            const bool selected = selection.contains(list[k]);
            loses = loses || selected;
            operation.named += selected ? 0u : 1u;
        }
        N2IO_UNUSED(operations.emplace(id, operation));
        if (loses && operation.named == 0u && type == dna3::MLOperationType::WeightedSum && !selection.contains(id)) {
            pending.push_back(id);
        }
    }

    template<class TEntries>
    void readControlEntries(const TEntries& entries, pma::Vector<ControlEntry>& into) {
        const auto length = entries.length();
        for (n2io::LengthType s = 0; s < length; ++s) {
            const auto controls = controlsOf(entries[s]);
            const auto controlLength = controls.length();
            for (n2io::LengthType k = 0; k < controlLength; ++k) {
                if (controls[k].objectType() == dna3::objects::MLControl && !selection.contains(controls[k])) {
                    const ControlEntry entry{entries[s].mlOperationId(), controls[k]};
                    into.push_back(entry);
                }
            }
        }
    }

    static n2io::Buffer<const n2io::PersistentId> controlsOf(n2io::Proxy<const dna3::MLControlScatter> entry) {
        return entry.outputMLControlIds();
    }

    static n2io::Buffer<const n2io::PersistentId> controlsOf(n2io::Proxy<const dna3::MLGather> entry) {
        return entry.inputControlIds();
    }

    // The unselected operation `id` names; null for a selected one and for
    // an id no unit read stores.
    Operation* kept(n2io::PersistentId id) {
        const auto at = operations.find(id);
        return at == operations.end() || selection.contains(id) ? nullptr : &at->second;
    }

    bool keptAs(n2io::PersistentId id, dna3::MLOperationType type) {
        const Operation* operation = kept(id);
        return operation != nullptr && operation->type == type;
    }

    // False where a weighted sum left without a named term is listed by an
    // unselected operation that reads its width.
    bool emptiedSumsUnread() {
        while (!pending.empty()) {
            const n2io::PersistentId sum = pending.back();
            pending.pop_back();
            if (emptied.insert(sum).second && !dropFromListers(sum)) {
                return false;
            }
        }
        for (const n2io::PersistentId sum : emptied) {
            if (listedBesideANamedTerm(sum)) {
                return false;
            }
        }
        return true;
    }

    // `sum`, left without a named term, drops out of every weighted sum
    // listing it; false where an unselected operation other than a gather
    // or a weighted sum lists it.
    bool dropFromListers(n2io::PersistentId sum) {
        const auto dependents = listers.find(sum);
        if (dependents == listers.end()) {
            return true;
        }
        for (const n2io::PersistentId dependent : dependents->second) {
            Operation* reader = kept(dependent);
            if (reader == nullptr || reader->type == dna3::MLOperationType::Gather) {
                continue;
            }
            if (reader->type != dna3::MLOperationType::WeightedSum) {
                return false;
            }
            if (--reader->named == 0u) {
                pending.push_back(dependent);
            }
        }
        return true;
    }

    bool listedBesideANamedTerm(n2io::PersistentId sum) {
        const auto dependents = listers.find(sum);
        if (dependents == listers.end()) {
            return false;
        }
        for (const n2io::PersistentId dependent : dependents->second) {
            if (keptAs(dependent, dna3::MLOperationType::WeightedSum) && emptied.count(dependent) == 0u) {
                return true;
            }
        }
        return false;
    }

    bool anyOfUnit(const pma::Vector<n2io::PersistentId>& gathers, std::uint32_t site) {
        for (const n2io::PersistentId gather : gathers) {
            const Operation* reader = kept(gather);
            if (reader != nullptr && reader->site == site) {
                return true;
            }
        }
        return false;
    }

    // Of the walked scatter: whether `gather` reached it through a selected
    // operation alone. The walks hold operations of the scatter's unit
    // alone.
    bool cutFrom(n2io::PersistentId gather) const {
        return keptReaching.count(gather) == 0u && declaredReaching.count(gather) != 0u;
    }

    // `behind` = the operations reaching a selected one along the lists.
    void collectBehind() {
        for (const auto& named : listers) {
            if (selection.contains(named.first)) {
                pending.insert(pending.end(), named.second.begin(), named.second.end());
            }
        }
        while (!pending.empty()) {
            const n2io::PersistentId id = pending.back();
            pending.pop_back();
            const auto dependents = listers.find(id);
            if (behind.insert(id).second && dependents != listers.end()) {
                pending.insert(pending.end(), dependents->second.begin(), dependents->second.end());
            }
        }
    }

    // `readers` = per ML control, the gathers behind a selected operation
    // whose entries read it.
    void collectReaders() {
        for (const ControlEntry& reading : reads) {
            if (behind.count(reading.operation) != 0u && keptAs(reading.operation, dna3::MLOperationType::Gather)) {
                link(readers, reading.control, reading.operation, alloc);
            }
        }
    }

    // `reached` = the operations of the scatter's unit reaching it along
    // the lists through operations of that unit.
    void collectReaching(const Walk& walk, PidSet& reached) {
        reached.clear();
        pending.push_back(walk.scatter);
        while (!pending.empty()) {
            const auto namers = listers.find(pending.back());
            pending.pop_back();
            if (namers == listers.end()) {
                continue;
            }
            for (const n2io::PersistentId namer : namers->second) {
                if (passes(namer, walk) && reached.insert(namer).second) {
                    pending.push_back(namer);
                }
            }
        }
    }

    bool passes(n2io::PersistentId namer, const Walk& walk) const {
        const auto at = operations.find(namer);
        const bool ofTheUnit = at != operations.end() && at->second.site == walk.site;
        return ofTheUnit && (walk.through == Through::Every || !selection.contains(namer));
    }

    const Selection& selection;
    pma::PolyAllocator<char> alloc;
    std::uint32_t sites;
    OperationMap operations;
    // Per operation, the operations naming it, once per element.
    EdgeMap listers;
    EdgeMap readers;
    pma::Vector<ControlEntry> reads;
    pma::Vector<ControlEntry> writes;
    pma::Vector<n2io::PersistentId> pending;
    PidSet emptied;
    PidSet behind;
    PidSet keptReaching;
    PidSet declaredReaching;
    PidSet reported;
};

}  // namespace impl
}  // namespace dna3algo
