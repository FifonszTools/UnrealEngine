// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/Activity.h"
#include "dna3tools/Containers.h"
#include "dna3tools/FormatGate.h"
#include "dna3tools/Objects.h"
#include "dna3tools/PSDInputs.h"

#include <dna3tools/Format.h>
#include <dna3tools/FormatExtension.h>
#include <dna3tools/FormatLODSets.h>
#include <dna3tools/FormatNames.h>
#include <dna3tools/FormatOrders.h>
#include <dna3tools/FormatSources.h>
#include <dna3tools/Report.h>

#include <dna3/Access.h>
#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Objects.h>

#include <arrayview/ArrayView.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <pma/MemoryResource.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

using PidVec = pma::Vector<n2io::PersistentId>;

// The extension attached for one entry point's duration, after
// conversionGated has passed: null when an attached extension declares the
// units already, so a caller's own wrapper stays the one. An entry point
// that only reads (the exporters, over a const fragment) attaches none.
FormatExtensionPtr attachFormatExtension(dna3::Fragment& fragment, pma::MemoryResource* memRes);

// What a format's file states of itself and its database.
struct FormatSource {
    std::uint16_t fileGeneration;
    std::uint16_t fileVersion;
    std::uint16_t databaseMaxLOD;
    impl::String databaseComplexity;
};

// Whether `format` authored the fragment: its entry of the source unit,
// which an import writes first.
bool formatAuthored(const dna3::Fragment& fragment, Format format);
// Whether entry `slot` of the conversion's unit of type `type` - its
// sources, orders, names or LOD sets - is `tag`'s; false for any other
// type and past the unit's entries.
bool formatEntryOf(const dna3::Fragment& fragment, n2io::UnitType type, n2io::LengthType slot, Format tag);
// Record (or update) `format`'s entry; false when the engine refused it,
// nothing recorded.
bool recordFormatSource(dna3::Fragment& fragment, Format format, const FormatSource& source);
// True with `out` filled when `format` authored the fragment.
bool readFormatSource(const dna3::Fragment& fragment, Format format, FormatSource& out);

// Whether `list` is an INDEX list of `format`: the format's numbering of
// the objects of one dna3 type, recorded only where it is not the type's
// defined objects in ordinal order. Every other list - a membership list, a
// record order - is recorded as stated. An index list with no entry is the
// ordinal order of the objects defined when it is read: an object added or
// removed behind an import renumbers the ones behind it, where a recorded
// list keeps a removed object's slot, null, and has no slot for an added
// one.
bool isIndexList(Format format, n2io::ObjectType list);
// Record, for every format that authored the fragment, each of its index
// lists with no entry as the ordinal order it stands for: run before a
// pass adds or removes objects, so the formats that authored keep their
// numbering - a removal nulls the slot - and every pass resolves an index
// through a recorded list. A recorded list names no object past the units
// it numbers (numberedPids): a pass that can move one into them (the
// rehome and the driver pass of an import whose own lists do not leave it,
// the half-rotation rewrite's driver pass) runs after pruneFormatUnits, or
// the list misses it. False when a record refused.
bool materializeIndexOrders(dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);
// The form a fragment is left in: each of the conversion's units without
// the entries its derivation gives back - an index list's equal to the
// ordinal order, the names column where no entry is left with a name, an
// RDF mesh count equal to the tally - and the order, name, LOD-set and RDF
// mesh unit left with no entry evicted. False when a removal refused.
bool pruneFormatUnits(dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc);
// A mesh outside `format`'s recorded index list of meshes - a mesh of the
// other format of a merged rig, one authored after the list was recorded -
// has no index in `format`, whose label `label` is: one
// MeshesOutsideRecordedIndexList entry into `report` names every such mesh
// below listedUnitIdSpan; one past it is the UnitsUnheld entry's.
void reportMeshesOutsideRecordedList(const dna3::Fragment& fragment,
                                     Format format,
                                     const char* label,
                                     Report& report,
                                     const pma::PolyAllocator<char>& alloc);

// The slots an index list holds at most: a legacy file states a list's
// length in a 16-bit count, so a longer list has no file.
constexpr std::uint32_t kIndexListSpan = 0xFFFFu;

// Judges that `slots` - an index list's, or those of the lists a format
// states end to end under one count - are no more than kIndexListSpan;
// more would wrap the count and every index past it. False, reported under
// `subject`, which names who refuses and the list.
inline bool indexListSpanGate(std::size_t slots, const char* subject) {
    if (slots <= kIndexListSpan) {
        return true;
    }
    std::fprintf(stderr,
                 "%s holds %llu slots, more than the %u a format's count states; refused\n",
                 subject,
                 static_cast<unsigned long long>(slots),
                 static_cast<unsigned>(kIndexListSpan));
    return false;
}

// pid -> format index over a recorded (or fallback) enumeration order.
inline pma::UnorderedMap<n2io::PersistentId, std::uint16_t> pidToFormatIdx(const PidVec& ordered,
                                                                           const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint16_t>>(alloc);
    out.reserve(ordered.size());
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (!(ordered[i] == n2io::PersistentId{})) {
            const std::uint16_t index = static_cast<std::uint16_t>(i);
            out.emplace(ordered[i], index);
        }
    }
    return out;
}

// Record one (format, list, ordered) entry, a format's entries ascending
// by list; an entry the (format, list) holds is replaced, its names with
// its order. `slotNames`, parallel to `ordered`, names its slots: the names
// list is recorded when a name is non-empty, a shorter list leaves the
// slots past its end unnamed. Returns the entry's index, or
// n2io::kInvalidSlot when an index list has more slots than kIndexListSpan
// or the engine refused (no attached extension to create the unit
// through, a growth past its byte domain): nothing recorded where it
// refused the entry or its order, an entry held staying as it was; where
// it refused a name a fresh entry is taken back out and one held is left
// with the order given and no names. An order unit the refused record made
// stays held with no entry, the prune's to evict.
n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   av::ConstArrayView<n2io::PersistentId> ordered);
n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   av::ConstArrayView<n2io::PersistentId> ordered,
                                   av::ConstArrayView<av::ConstArrayView<char>> slotNames);
// The converters' spelling of `slotNames`: the strings they gather, viewed.
n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   const PidVec& ordered,
                                   const pma::Vector<impl::String>& slotNames);
// `slotNames` as the names of the entry tryReadFormatOrder reads, in
// place of any it has. False, the entry left without names, when no such
// entry is recorded or the engine refused a name.
bool recordFormatOrderNames(dna3::Fragment& fragment,
                            Format format,
                            n2io::ObjectType objectType,
                            av::ConstArrayView<av::ConstArrayView<char>> slotNames);

// Erase the null slots of `format`'s recorded `objectType` entry (the entry
// tryReadFormatOrder reads), their `slotNames` cells with them, so the
// slots after each close up, a names row left with empty cells alone
// dropped: for a format that does not enumerate the object the slot stood
// for. No-op without such an entry or a null slot.
void eraseNullFormatOrderSlots(dna3::Fragment& fragment,
                               Format format,
                               n2io::ObjectType objectType,
                               const pma::PolyAllocator<char>& alloc);

// The stored object of each of a format's RBF poses and solvers, at its
// index - the enumerations its import records: as rbfPairingGate paired
// them on a merge onto a rig holding an RBF pose or solver, as the import
// assigned them otherwise.
struct StoredRBFObjects {
    PidVec poses;
    PidVec solvers;
};

// True (with `out` filled, possibly empty) when an entry for `objectType` is
// recorded under `format`.
bool tryReadFormatOrder(const dna3::Fragment& fragment, Format format, n2io::ObjectType objectType, PidVec& out);
// The recorded entry's `slotNames` (empty when the entry carries none).
bool tryReadFormatOrderNames(const dna3::Fragment& fragment,
                             Format format,
                             n2io::ObjectType objectType,
                             pma::Vector<impl::String>& out,
                             const pma::PolyAllocator<char>& alloc);

// A domain object's PID with its placement (chunk, slot).
struct LODDomainEntry {
    n2io::PersistentId pid;
    std::uint16_t chunk;
    std::uint32_t slot;
};

// The stored entries of a per-chunk table (`stored`, in chunk and stored
// order, each with the object it is stored with) in a format's record
// order: slot i of `recorded` takes the first entry of that object not yet
// taken; the entries no slot takes follow as stored - all of them when the
// import recorded no order, the chunks read in order giving it back.
pma::Vector<LODDomainEntry> inRecordOrder(const pma::Vector<LODDomainEntry>& stored,
                                          const PidVec& recorded,
                                          const pma::PolyAllocator<char>& alloc);

// The recorded enumeration order for `objectType`, or empty when unrecorded.
inline PidVec readFormatOrder(const dna3::Fragment& fragment,
                              Format format,
                              n2io::ObjectType objectType,
                              const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeVec<n2io::PersistentId>(alloc);
    tryReadFormatOrder(fragment, format, objectType, out);
    return out;
}

// The units below which `format`'s index lists number the objects the
// fragment holds: every chunk (chunkSpanOf) for a format listing its
// objects flat; for DNA, whose file states the objects active at each LOD
// and no chunk past them, every chunk the descriptor states a set for below
// chunkIndexSpanOf and, where it states fewer, the LOD axis and the unit
// past it - all the legacy library's LOD constraint keeps.
inline n2io::UnitId listedUnitIdSpan(const dna3::Fragment& fragment, Format format) {
    if (format != Format::DNA) {
        return chunkSpanOf(fragment);
    }
    const n2io::LengthType stated = fragment.descriptor().lodSpans().length();
    const n2io::UnitId axis = n2io::UnitId{resolveNumLODs(fragment)} + 1u;
    return stated > axis ? static_cast<n2io::UnitId>(std::min<n2io::LengthType>(stated, chunkIndexSpanOf(fragment))) : axis;
}

// Every object of `objectType` the fragment defines at a unit below
// `unitIdSpan`, ordinal-sorted: what an index list with no entry stands for.
inline PidVec ordinalPids(const dna3::Fragment& fragment,
                          n2io::ObjectType objectType,
                          n2io::UnitId unitIdSpan,
                          const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeVec<n2io::PersistentId>(alloc);
    forEachDefinedObject(fragment, objectType, [&out, unitIdSpan](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        if (at.unit < unitIdSpan) {
            out.push_back(id);
        }
        return true;
    });
    std::sort(out.begin(), out.end(), [](const n2io::PersistentId& a, const n2io::PersistentId& b) {
        return a.ordinal() < b.ordinal();
    });
    return out;
}
inline PidVec ordinalPids(const dna3::Fragment& fragment, n2io::ObjectType objectType, const pma::PolyAllocator<char>& alloc) {
    return ordinalPids(fragment, objectType, chunkSpanOf(fragment), alloc);
}

// The units whose objects `format`'s list of `objectType` numbers: below
// listedUnitIdSpan for an index list and for DNA's blend shape channels
// (an ordinal list no entry records), every chunk otherwise. Every reader
// of a list, export and import alike, numbers by it; an import pairs with
// no object past it, which stays as it was.
inline n2io::UnitId numberedUnitIdSpan(const dna3::Fragment& fragment, Format format, n2io::ObjectType objectType) {
    const bool listed =
        isIndexList(format, objectType) || (format == Format::DNA && objectType == dna3::objects::BlendShapeChannel);
    return listed ? listedUnitIdSpan(fragment, format) : chunkSpanOf(fragment);
}

// The objects that list numbers, ordinal-sorted: what it stands for with
// no entry.
inline PidVec numberedPids(const dna3::Fragment& fragment,
                           Format format,
                           n2io::ObjectType objectType,
                           const pma::PolyAllocator<char>& alloc) {
    return ordinalPids(fragment, objectType, numberedUnitIdSpan(fragment, format, objectType), alloc);
}

// The controls a GUI-to-raw entry names, and those a PSD input or an RBF
// pose control names: the runtime control buffer's.
constexpr n2io::ObjectType kGUIToRawControlTypes[] = {dna3::objects::GUIControl, dna3::objects::RawControl};
constexpr n2io::ObjectType kBufferControlTypes[] = {dna3::objects::RawControl,
                                                    dna3::objects::PSDControl,
                                                    dna3::objects::MLControl,
                                                    dna3::objects::RBFControl};

// The objects of `types` the fragment holds past the units `format`'s lists
// of them number, each with its unit: a member naming one is no member of
// that format's file - its export leaves it out and its import neither
// compares nor restates it, leaving it as it is.
template<std::size_t N>
inline impl::PidIndexMap unnumberedObjects(const dna3::Fragment& fragment,
                                           Format format,
                                           const n2io::ObjectType (&types)[N],
                                           const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<impl::PidIndexMap>(alloc);
    for (const n2io::ObjectType type : types) {
        const n2io::UnitId unitIdSpan = numberedUnitIdSpan(fragment, format, type);
        forEachDefinedObject(fragment, type, [&out, unitIdSpan](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
            if (at.unit >= unitIdSpan) {
                out.emplace(id, at.unit);
            }
            return true;
        });
    }
    return out;
}

// A list's order in `format`: the recorded entry (recorded-empty counts as
// recorded), else numberedPids. An index list numbers what numberedPids
// holds, as the legacy library's LOD constraint numbers what it keeps: a
// slot of its entry naming any other object - one a filtered load left
// out, one past DNA's axis - closes up, so the list reads alike whether or
// not it is recorded and wherever such an object ranks; a null slot, a
// format index with no object, stays.
// `slotNames`, where asked for (null: not asked), takes the names of the
// slots returned, parallel to them, empty when the entry carries none.
inline PidVec formatListOrder(const dna3::Fragment& fragment,
                              Format format,
                              n2io::ObjectType objectType,
                              const pma::PolyAllocator<char>& alloc,
                              pma::Vector<impl::String>* slotNames = nullptr) {
    if (slotNames != nullptr) {
        slotNames->clear();
    }
    const bool indexList = isIndexList(format, objectType);
    const n2io::UnitId unitIdSpan = numberedUnitIdSpan(fragment, format, objectType);
    auto order = impl::makeVec<n2io::PersistentId>(alloc);
    if (!tryReadFormatOrder(fragment, format, objectType, order)) {
        return ordinalPids(fragment, objectType, unitIdSpan, alloc);
    }
    if (slotNames != nullptr) {
        tryReadFormatOrderNames(fragment, format, objectType, *slotNames, alloc);
    }
    if (!indexList) {
        return order;
    }
    const bool named = slotNames != nullptr && !slotNames->empty();
    if (named) {
        slotNames->resize(order.size(), impl::makeString("", 0u, alloc));
    }
    const auto held = objectChunks(fragment, objectType, alloc);
    std::size_t kept = 0u;
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto at = held.find(order[i]);
        if (!(order[i] == n2io::PersistentId{}) && (at == held.end() || at->second >= unitIdSpan)) {
            continue;
        }
        if (kept != i) {
            order[kept] = order[i];
            if (named) {
                (*slotNames)[kept] = (*slotNames)[i];
            }
        }
        ++kept;
    }
    order.resize(kept);
    if (named) {
        slotNames->resize(kept, impl::makeString("", 0u, alloc));
    }
    return order;
}

// Remap flat ORDINAL-rank indices (the activity-derived per-LOD lists) to
// FORMAT ranks. `formatOrder` is the list's order (formatListOrder): its
// recorded entry, which names every ordinal pid and whose null slots take
// a format rank, as the name export ranks them; or, with no entry, the
// ordinal order itself and the remap is a no-op.
// Each list comes out ascending in format ranks (the format's LOD sets are
// applied before the remap, on the ordinal-ranked lists).
// False, reported, with the lists untouched (still ordinal ranks, which the
// format must not read) when the recorded order misses an ordinal pid, has
// more slots than kIndexListSpan, or a list holds a rank beyond the ordinal
// order.
inline bool remapOrdinalToFormatRank(pma::Vector<pma::Vector<std::uint16_t>>& perLod,
                                     const PidVec& ordinalOrder,
                                     const PidVec& formatOrder) {
    if (!indexListSpanGate(formatOrder.size(), "dna3tools: the format order")) {
        return false;
    }
    for (std::size_t L = 0; L < perLod.size(); ++L) {
        for (std::size_t k = 0; k < perLod[L].size(); ++k) {
            if (perLod[L][k] >= ordinalOrder.size()) {
                std::fprintf(stderr,
                             "dna3tools: a per-LOD list ranks entry %u of a table of %u; the per-LOD lists keep their ordinal "
                             "ranks\n",
                             static_cast<unsigned>(perLod[L][k]),
                             static_cast<unsigned>(ordinalOrder.size()));
                return false;
            }
        }
    }
    bool same = ordinalOrder.size() == formatOrder.size();
    for (std::size_t i = 0; i < ordinalOrder.size() && same; ++i) {
        same = ordinalOrder[i] == formatOrder[i];
    }
    if (same) {
        return true;
    }
    const pma::PolyAllocator<char> alloc{ordinalOrder.get_allocator()};
    const auto toIdx = pidToFormatIdx(formatOrder, alloc);
    auto ordinalToFormat = impl::makeVec<std::uint16_t>(alloc);
    ordinalToFormat.assign(ordinalOrder.size(), 0u);
    for (std::size_t i = 0; i < ordinalOrder.size(); ++i) {
        const auto it = toIdx.find(ordinalOrder[i]);
        if (it == toIdx.end()) {
            N2IO_IGNORE_USELESS_CAST_PUSH
            std::fprintf(stderr,
                         "dna3tools: the recorded format order names no entry for ordinal %u; the per-LOD lists keep "
                         "their ordinal ranks\n",
                         static_cast<unsigned>(ordinalOrder[i].ordinal()));
            N2IO_IGNORE_USELESS_CAST_POP
            return false;
        }
        ordinalToFormat[i] = it->second;
    }
    for (std::size_t L = 0; L < perLod.size(); ++L) {
        for (std::size_t k = 0; k < perLod[L].size(); ++k) {
            perLod[L][k] = ordinalToFormat[perLod[L][k]];
        }
        std::sort(perLod[L].begin(), perLod[L].end());
    }
    return true;
}

// Per-type orders (safe in reverse paths).
inline PidVec jointOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::Joint, alloc);
}
inline PidVec rbfPoseOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::RBFPose, alloc);
}
inline PidVec rbfSolverOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::RBFSolver, alloc);
}
inline PidVec animatedMapOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::AnimatedMap, alloc);
}
inline PidVec meshOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::Mesh, alloc);
}
inline PidVec guiControlOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::GUIControl, alloc);
}
inline PidVec rawControlOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::RawControl, alloc);
}
inline PidVec psdControlOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::PSDControl, alloc);
}
inline PidVec mlControlOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::MLControl, alloc);
}
inline PidVec rbfControlOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    return formatListOrder(f, format, dna3::objects::RBFControl, alloc);
}

// The nets `format` states, each its PSD control: the recorded
// objects::PSDNet entry (recorded-empty counts), else every PSD control
// carrying inputs that `format`'s list of PSD controls numbers,
// ordinal-sorted.
inline PidVec psdNetOrderOf(const dna3::Fragment& f, Format format, const pma::PolyAllocator<char>& alloc) {
    auto recorded = impl::makeVec<n2io::PersistentId>(alloc);
    if (tryReadFormatOrder(f, format, objects::PSDNet, recorded)) {
        return recorded;
    }
    auto out = impl::makeVec<n2io::PersistentId>(alloc);
    const n2io::UnitId unitIdSpan = numberedUnitIdSpan(f, format, dna3::objects::PSDControl);
    forEachDefinedObject(f, dna3::objects::PSDControl, [&](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        if (at.unit < unitIdSpan && psdInputControlsOf(f.psdControls(at.unit), at.slot).length() != 0u) {
            out.push_back(id);
        }
        return true;
    });
    std::sort(out.begin(), out.end(), [](const n2io::PersistentId& a, const n2io::PersistentId& b) {
        return a.ordinal() < b.ordinal();
    });
    return out;
}

// When the two source formats name the same paired object differently, the
// stored name is the FIRST importer's spelling and the second format's
// spelling is recorded as its format name. Exporters prefer it; an object
// without one exports its stored name.

// Record (or update) `format`'s spelling for `pid`; false when the engine
// refused the entry, nothing recorded.
bool recordFormatName(dna3::Fragment& fragment, Format format, n2io::PersistentId pid, const impl::String& name);

// pid -> `format`'s spelling; empty map when none is recorded.
pma::UnorderedMap<n2io::PersistentId, impl::String> readFormatNames(const dna3::Fragment& fragment,
                                                                    Format format,
                                                                    const pma::PolyAllocator<char>& alloc);

// A format's own active-LOD set for an object the format lists at other
// LODs than its placement is active at (dna3algo::activeAt), recorded per PID
// and applied by that format's exporter onto the derived lists; a format's
// view of an object is its LOD set, else its placement. An importer
// records its listing where it deviates from the placement of the object
// it pairs with or assigns, the control pass RDF's listing of a PSD
// control it stores coarser; the driver pass keeps the sets of every
// format that authored the fragment in canonical form: pid-ascending,
// without a set equal to the placement.

// Record (or update) `format`'s active-LOD set for `pid` (sorted
// ascending); false when a column write refused.
bool recordFormatLODSet(dna3::Fragment& fragment, Format format, n2io::PersistentId pid, const pma::Vector<n2io::UnitId>& lods);

// Take `format`'s active-LOD set for `pid` out; false when the entry
// could not be removed, nothing changed. No entry is nothing to do.
bool eraseFormatLODSet(dna3::Fragment& fragment, Format format, n2io::PersistentId pid);

// Keep `format`'s listing of `pid`, the object at `unit` of `table`, where it
// is not the set the placement states, else keep none; false when the
// record or the removal refused.
inline bool recordListing(dna3::Fragment& fragment,
                          Format format,
                          n2io::UnitType table,
                          n2io::UnitId unit,
                          std::uint16_t numLODs,
                          n2io::PersistentId pid,
                          const pma::Vector<n2io::UnitId>& listing) {
    return sameActivity(fragment, table, unit, numLODs, listing) ? eraseFormatLODSet(fragment, format, pid)
                                                                 : recordFormatLODSet(fragment, format, pid, listing);
}

struct FormatLODSet {
    n2io::PersistentId pid;
    pma::Vector<n2io::UnitId> lods;
};

// Rewrite `format`'s LOD sets as `entries`, in the order given, one entry
// per pid (the entry the per-pid record, erase and read address); false,
// nothing written, when `entries` names a pid twice, and false when a
// column write refused, the sets then taken back to what they were
// (reported when that refuses too).
bool recordFormatLODSet(dna3::Fragment& fragment, Format format, const pma::Vector<FormatLODSet>& entries);

// pid -> `format`'s active-LOD set; empty map when none recorded.
pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>> readFormatLODSets(const dna3::Fragment& fragment,
                                                                                   Format format,
                                                                                   const pma::PolyAllocator<char>& alloc);

// Apply a format's LOD sets onto flat-rank per-LOD index lists:
// `rankOrder[r]` is the pid at flat rank r (the lists' numbering). Each
// pid with a set is removed from every list and re-inserted (rank-sorted)
// into the LODs its recorded set names.
inline void applyFormatLODSets(pma::Vector<pma::Vector<std::uint16_t>>& perLod,
                               const PidVec& rankOrder,
                               const pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>>& sets) {
    if (sets.empty()) {
        return;
    }
    const auto rankOf = pidToFormatIdx(rankOrder, pma::PolyAllocator<char>{rankOrder.get_allocator()});
    for (auto it = sets.begin(); it != sets.end(); ++it) {
        const auto rIt = rankOf.find(it->first);
        if (rIt == rankOf.end()) {
            continue;
        }
        const std::uint16_t rank = rIt->second;
        for (std::size_t L = 0; L < perLod.size(); ++L) {
            auto& list = perLod[L];
            list.erase(std::remove(list.begin(), list.end(), rank), list.end());
        }
        for (std::size_t k = 0; k < it->second.size(); ++k) {
            const auto m = it->second[k];
            if (m < perLod.size()) {
                auto& list = perLod[m];
                list.insert(std::lower_bound(list.begin(), list.end(), rank), rank);
            }
        }
    }
}

// Names reordered to a format enumeration: `order[k]`'s canonical name
// (via the view of each chunk `chunks` walks), the empty string for unknown
// pids.
template<class ViewFn>
inline pma::Vector<impl::String> namesInOrder(ViewFn viewFn,
                                              const ChunkLODs& chunks,
                                              const PidVec& order,
                                              const pma::PolyAllocator<char>& alloc) {
    auto nameOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, impl::String>>(alloc);
    chunks.visitChunks([&](n2io::UnitId chunk) {
        const auto v = viewFn(chunk);
        const auto ids = v.ids();
        const auto names = v.names();
        const auto n = ids.length() < names.length() ? ids.length() : names.length();
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto nm = names[i];
            N2IO_IGNORE_USELESS_CAST_PUSH
            nameOf[ids[i]] = impl::makeString(nm.data(), static_cast<std::size_t>(nm.length()), alloc);
            N2IO_IGNORE_USELESS_CAST_POP
        }
        return true;
    });
    auto out = impl::makeVec<impl::String>(alloc);
    out.resize(order.size());
    for (std::size_t k = 0; k < order.size(); ++k) {
        const auto it = nameOf.find(order[k]);
        if (it != nameOf.end()) {
            out[k] = it->second;
        }
    }
    return out;
}

// name -> PID over the first `span` chunks of one id-table view (first
// wins).
template<class ViewFn>
inline impl::Map<impl::String, n2io::PersistentId, impl::StringHash>
gatherNameToPidAcrossLods(ViewFn viewFn, n2io::UnitId span, const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<impl::Map<impl::String, n2io::PersistentId, impl::StringHash>>(alloc);
    auto name = impl::makeString(alloc);
    for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
        const auto v = viewFn(chunk);
        const auto ids = v.ids();
        const auto names = v.names();
        const auto n = ids.length() < names.length() ? ids.length() : names.length();
        for (std::uint32_t i = 0; i < n; ++i) {
            const auto nm = names[i];
            N2IO_IGNORE_USELESS_CAST_PUSH
            name.assign(nm.data(), static_cast<std::size_t>(nm.length()));
            N2IO_IGNORE_USELESS_CAST_POP
            out.emplace(name, ids[i]);
        }
    }
    return out;
}

// `format`'s enumeration (index -> name) resolved against the stored
// objects of `objectType` its list numbers (numberedPids), both pairings
// over the same chunks: name matches first, then the leftover indices pair
// with the leftover objects in ordinal order (stable for objects the
// formats name differently - the merge guard already enforces equal anchor
// counts). Every import pass pairs the joints through it and the format's
// joint order records it; on a fresh import it is the identity ordinal
// walk.
template<class ViewFn, class GetName>
inline PidVec resolveExistingPids(const dna3::Fragment& fragment,
                                  Format format,
                                  n2io::ObjectType objectType,
                                  ViewFn viewFn,
                                  std::uint16_t numObjects,
                                  GetName getName,
                                  const pma::PolyAllocator<char>& alloc) {
    const n2io::UnitId unitIdSpan = numberedUnitIdSpan(fragment, format, objectType);
    const auto byName = gatherNameToPidAcrossLods(viewFn, unitIdSpan, alloc);
    const auto allByOrdinal = ordinalPids(fragment, objectType, unitIdSpan, alloc);
    auto out = impl::makeVec<n2io::PersistentId>(alloc);
    out.resize(numObjects);
    auto resolved = impl::makeVec<bool>(alloc);
    resolved.assign(numObjects, false);
    // pid.lo is unique per fragment.
    auto usedLo = impl::makeHashed<impl::KeyIndexMap>(alloc);
    for (std::uint16_t i = 0; i < numObjects; ++i) {
        const auto nm = getName(i);
        const auto it = byName.find(impl::makeString(nm.data(), nm.size(), alloc));
        if (it != byName.end()) {
            out[i] = it->second;
            resolved[i] = true;
            const std::uint32_t index = static_cast<std::uint32_t>(i);
            usedLo.emplace(it->second.lo, index);
        }
    }
    std::size_t cursor = 0;
    for (std::uint16_t i = 0; i < numObjects; ++i) {
        if (resolved[i]) {
            continue;
        }
        while (cursor < allByOrdinal.size() && usedLo.count(allByOrdinal[cursor].lo) != 0u) {
            ++cursor;
        }
        if (cursor < allByOrdinal.size()) {
            out[i] = allByOrdinal[cursor++];
        }
    }
    return out;
}

}  // namespace dna3tools
