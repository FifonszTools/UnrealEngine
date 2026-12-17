// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "dna3tools/DriverActivity.h"

#include "dna3tools/Activity.h"
#include "dna3tools/Containers.h"
#include "dna3tools/DNAConversion.h"
#include "dna3tools/FormatOrder.h"
#include "dna3tools/Ids.h"
#include "dna3tools/Objects.h"
#include "dna3tools/ReportAccess.h"
#include <dna3/DNA.h>
#include <dna3/Views.h>

#include <n2io/Macros.h>
#include <pma/ScopedPtr.h>
#include <trio/streams/MemoryStream.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

namespace {

using LodSet = pma::Vector<n2io::UnitId>;
using LodSetMap = pma::UnorderedMap<n2io::PersistentId, LodSet>;

struct EntryAt {
    std::uint16_t chunk;
    std::uint32_t slot;
};

using impl::isNull;

// Sorted-unique insertion; true when `set` grew.
bool insertLods(LodSet& set, const n2io::UnitId* lods, n2io::LengthType length) {
    bool grew = false;
    for (n2io::LengthType k = 0; k < length; ++k) {
        const auto at = std::lower_bound(set.begin(), set.end(), lods[k]);
        if (at == set.end() || *at != lods[k]) {
            set.insert(at, lods[k]);
            grew = true;
        }
    }
    return grew;
}

bool insertLods(LodSet& set, const LodSet& lods) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    return insertLods(set, lods.data(), static_cast<n2io::LengthType>(lods.size()));
    N2IO_IGNORE_USELESS_CAST_POP
}

// Inserts the LODs of `lods` that the sorted `listing` holds.
void insertListedLods(LodSet& set, const LodSet& lods, const LodSet& listing) {
    for (const n2io::UnitId lod : lods) {
        if (std::binary_search(listing.begin(), listing.end(), lod)) {
            insertLods(set, &lod, 1u);
        }
    }
}

LodSet& requiredOf(LodSetMap& required, const n2io::PersistentId& joint, const pma::PolyAllocator<char>& alloc) {
    auto it = required.find(joint);
    if (it == required.end()) {
        const auto fresh = impl::makeVec<n2io::UnitId>(alloc);
        it = required.emplace(joint, fresh).first;
    }
    return it->second;
}

// The joint `cell` names is active at the LODs in `activity`.
void requireCell(LodSetMap& required,
                 const n2io::PersistentId& cell,
                 const LodSet& activity,
                 const pma::PolyAllocator<char>& alloc) {
    if (activity.empty()) {
        return;
    }
    if (isNull(cell)) {
        return;
    }
    insertLods(requiredOf(required, cell, alloc), activity);
}

// Every joint named by `targets` is active at the LODs in `activity`.
void require(LodSetMap& required,
             const n2io::Buffer<const n2io::PersistentId>& targets,
             const LodSet& activity,
             const pma::PolyAllocator<char>& alloc) {
    for (n2io::LengthType k = 0; k < targets.length(); ++k) {
        requireCell(required, targets[k], activity, alloc);
    }
}

// Entries of one table whose cell lists joints (`jointsOf(view)`, a column
// of lists parallel to the keys) are active at the LODs their unit of
// `table` is; a null id slot is no entry.
template<class ViewFn, class JointsFn>
void requireLists(const dna3::Fragment& fragment,
                  LodSetMap& required,
                  n2io::UnitType table,
                  std::uint32_t span,
                  std::uint16_t numLODs,
                  ViewFn viewFn,
                  JointsFn jointsOf,
                  const pma::PolyAllocator<char>& alloc) {
    for (std::uint32_t L = 0; L < span; ++L) {
        const auto view = viewFn(L);
        const auto ids = view.ids();
        const auto lists = jointsOf(view);
        const auto n = ids.length() < lists.length() ? ids.length() : lists.length();
        if (n == 0u) {
            continue;
        }
        const auto activity = activityOf(fragment, table, L, numLODs, alloc);
        for (n2io::LengthType s = 0; s < n; ++s) {
            if (!isNull(ids[s])) {
                require(required, lists[s], activity, alloc);
            }
        }
    }
}

// Entries of one table whose cell names a joint (`jointOf(view)`, a column
// parallel to the keys) are active at the LODs their unit of `table` is;
// a null id slot is no entry.
template<class ViewFn, class JointFn>
void requireCells(const dna3::Fragment& fragment,
                  LodSetMap& required,
                  n2io::UnitType table,
                  std::uint32_t span,
                  std::uint16_t numLODs,
                  ViewFn viewFn,
                  JointFn jointOf,
                  const pma::PolyAllocator<char>& alloc) {
    for (std::uint32_t L = 0; L < span; ++L) {
        const auto view = viewFn(L);
        const auto ids = view.ids();
        const auto cells = jointOf(view);
        const auto n = ids.length() < cells.length() ? ids.length() : cells.length();
        if (n == 0u) {
            continue;
        }
        const auto activity = activityOf(fragment, table, L, numLODs, alloc);
        for (n2io::LengthType s = 0; s < n; ++s) {
            if (!isNull(ids[s])) {
                requireCell(required, cells[s], activity, alloc);
            }
        }
    }
}

// A joint's auxiliary row (visual metadata, symmetry) is the row AT the
// joint's slot - the RDF export reads both tables slot-parallel, so the
// owner cell is a record, not the pairing. The rows at the `numElements` slots
// from `slot` follow their joints from `fromChunk` to `toChunk` and land
// from `toRow`, the slots the joints take there, so both tables stay
// parallel: the source loses the rows where it lost the joints (a table
// shorter than a slot has no row behind it to misalign); the destination
// grows (null owners) to a slot past its end, and a joint without a row
// gets a null row inserted at its slot of a destination that has rows,
// rows behind the slot shifting behind it. The joints with a row head the
// span (a table ends once) and move as one; the joints without follow as
// one insertion. `constView(chunk)` reads the source, `view(chunk)` binds
// the mutable table (it creates the chunk's unit), the destination before
// the source. False only when a write refused; `joint` is the span's first,
// the one a refusal names.
template<class ViewFn, class ConstViewFn>
bool moveAuxiliaryRows(ViewFn view,
                       ConstViewFn constView,
                       const n2io::PersistentId& joint,
                       std::uint32_t fromChunk,
                       n2io::LengthType slot,
                       std::uint32_t toChunk,
                       n2io::LengthType toRow,
                       n2io::LengthType numElements) {
    const n2io::LengthType sourceRows = constView(fromChunk).jointIds().length();
    const n2io::LengthType withRow = slot < sourceRows ? std::min(numElements, sourceRows - slot) : 0u;
    const n2io::LengthType withoutRow = numElements - withRow;
    if (withRow == 0u && constView(toChunk).jointIds().length() == 0u) {
        return true;
    }
    if (withRow != 0u) {
        auto dst = view(toChunk).jointIds();
        const auto held = dst.length();
        if (held < toRow && !dst.resize(toRow)) {
            std::fprintf(stderr,
                         "REHOME joints: an auxiliary table at LOD %u refused to grow for ordinal %u\n",
                         toChunk,
                         joint.ordinal());
            return false;
        }
        auto src = view(fromChunk).jointIds();
        if (!src.move(slot, &dst, toRow, withRow)) {
            std::fprintf(stderr,
                         "REHOME joints: %u auxiliary row(s) from ordinal %u refused to leave LOD %u\n",
                         static_cast<unsigned>(withRow),
                         joint.ordinal(),
                         fromChunk);
            return false;
        }
    }
    if (withoutRow != 0u) {
        auto dst = view(toChunk).jointIds();
        const auto held = dst.length();
        const n2io::LengthType at = toRow + withRow;
        if (!dst.resize((held > at ? held : at) + withoutRow)) {
            std::fprintf(stderr,
                         "REHOME joints: an auxiliary table at LOD %u refused to grow for ordinal %u\n",
                         toChunk,
                         joint.ordinal());
            return false;
        }
        if (held > at && !dst.move(held, at, withoutRow)) {
            std::fprintf(stderr,
                         "REHOME joints: an auxiliary table at LOD %u refused a null row for ordinal %u\n",
                         toChunk,
                         joint.ordinal());
            return false;
        }
    }
    return true;
}

enum class MovedKind : std::uint8_t {
    Joint,
    AnimatedMap
};

// What a kind of moved object is placed in and reported under: the id
// table, the Report entry, its subject and noun, and what reads the object
// at the LOD it moves to.
struct MoveTraits {
    n2io::UnitType table;
    Report::Code code;
    const char* subject;
    const char* noun;
    const char* reader;
};

MoveTraits moveTraitsOf(MovedKind kind) {
    if (kind == MovedKind::Joint) {
        return {dna3::units::jointIdTable, Report::Code::JointsRehomedToDriverLOD, "joints", "joint(s)", "a driver"};
    }
    return {dna3::units::animatedMapIdTable,
            Report::Code::AnimatedMapsRehomedToMappingLOD,
            "animatedMaps",
            "animated map(s)",
            "a mapping row"};
}

// An object required at a LOD its placement does not reach, at `at`, in the
// chunk of LOD `from` (the fragment's LOD count: of no LOD): it moves to
// `to`, the chunk whose set is every LOD up to `needed`, the greatest it is
// required at - the one placement that reaches them all - a joint's
// auxiliary entries with it. `depth` is a joint's in the hierarchy (a
// map's 0); `replaced` is the activity the move retires.
struct Pending {
    n2io::PersistentId object;
    MovedKind kind;
    EntryAt at;
    n2io::UnitId from;
    std::size_t depth;
    std::uint16_t needed;
    n2io::UnitId to;
    LodSet replaced;
};

// The formats the pass judges: `length` tags, whether each authored the
// fragment, the LOD sets each that did records, and the index of the
// importer among them (`length` when it is none of them).
struct AuthoringFormats {
    const Format* tags;
    const bool* authoring;
    const LodSetMap* lodSets;
    std::size_t length;
    std::size_t importer;
};

// The LODs each animated map is required at: those the importer's LOD set
// lists it at (the importer paired it onto a placement another format's
// import made, and lists it elsewhere) and a mapping row reads it at; a
// placer is an authoring format other than the importer.
LodSetMap requiredMapLods(const dna3::Fragment& cfrag,
                          const AuthoringFormats& formats,
                          std::uint16_t numLODs,
                          const pma::PolyAllocator<char>& alloc) {
    auto required = impl::makeHashed<LodSetMap>(alloc);
    const n2io::ObjectType mapType[] = {dna3::objects::AnimatedMap};
    if (formats.importer == formats.length) {
        return required;
    }
    const Format importer = formats.tags[formats.importer];
    auto placers = impl::makeVec<PidIndexMap>(alloc);
    for (std::size_t t = 0; t < formats.length; ++t) {
        if (formats.authoring[t] && t != formats.importer) {
            placers.push_back(unnumberedObjects(cfrag, formats.tags[t], mapType, alloc));
        }
    }
    const LodSetMap& listed = formats.lodSets[formats.importer];
    if (placers.empty() || listed.empty()) {
        return required;
    }
    const auto unnumbered = unnumberedObjects(cfrag, importer, mapType, alloc);
    const auto importPlaced = [&placers](const n2io::PersistentId& map) {
        for (const PidIndexMap& unnumberedByPlacer : placers) {
            if (unnumberedByPlacer.count(map) == 0u) {
                return true;
            }
        }
        return false;
    };
    const std::uint32_t span = cfrag.unitIdSpan();
    for (std::uint32_t L = 0; L < span; ++L) {
        const auto rows = cfrag.animatedMapMappings(L).mappings();
        if (rows.length() == 0u) {
            continue;
        }
        const auto active = activityOf(cfrag, dna3::units::animatedMapMapping, L, numLODs, alloc);
        for (n2io::LengthType i = 0; i < rows.length(); ++i) {
            const n2io::PersistentId map = rows[i].animatedMapId;
            const auto listing = listed.find(map);
            if (listing != listed.end() && unnumbered.count(map) == 0u && importPlaced(map)) {
                insertListedLods(requiredOf(required, map, alloc), active, listing->second);
            }
        }
    }
    return required;
}

// Appends to `pending` each placed map `required` holds at a LOD its
// placement does not reach; false, reported, where no chunk states the LODs
// up to a row's.
bool appendMapMoves(const dna3::Fragment& cfrag,
                    const LodSetMap& required,
                    std::uint16_t numLODs,
                    pma::Vector<Pending>* pending,
                    const pma::PolyAllocator<char>& alloc) {
    if (required.empty()) {
        return true;
    }
    const auto slots = objectSlots(cfrag, dna3::objects::AnimatedMap, alloc);
    const ChunkLODs chunks{cfrag, dna3::units::animatedMapIdTable, alloc};
    for (auto it = required.begin(); it != required.end(); ++it) {
        const auto slot = slots.find(it->first);
        if (slot == slots.end()) {
            continue;
        }
        const dna3algo::ObjectSlot& at = slot->second;
        auto placed = activityOf(cfrag, dna3::units::animatedMapIdTable, at.unit, numLODs, alloc);
        auto lods = placed;
        if (!insertLods(lods, it->second)) {
            continue;
        }
        const n2io::UnitId to = lods.back() < numLODs ? chunks.ownerChunkOf(lods.back()) : ChunkLODs::kNoChunk;
        if (to == ChunkLODs::kNoChunk) {
            std::fprintf(stderr,
                         "authorDriverActivity: animated map ordinal %u is read up to LOD %u and no chunk states the "
                         "LODs up to it; the pass refuses\n",
                         it->first.ordinal(),
                         lods.back());
            return false;
        }
        const Pending move{it->first,
                           MovedKind::AnimatedMap,
                           EntryAt{static_cast<std::uint16_t>(at.unit), static_cast<std::uint32_t>(at.slot)},
                           chunks.ownerOf(at.unit),
                           0u,
                           static_cast<std::uint16_t>(lods.back()),
                           to,
                           std::move(placed)};
        pending->push_back(move);
    }
    return true;
}

// Where `p`'s object sits in its chunk now; kInvalidSlot when it is gone.
n2io::LengthType slotOf(const dna3::Fragment& cfrag, const Pending& p) {
    if (p.kind == MovedKind::Joint) {
        return cfrag.joints(p.at.chunk).ids().slot(p.object);
    }
    return cfrag.animatedMaps(p.at.chunk).ids().slot(p.object);
}

// The number of pending moves from `first`, at `slot`, that move as one:
// each of its kind, in its chunk, at the next slot, bound for its LOD.
std::size_t spanLengthAt(const dna3::Fragment& cfrag,
                         const pma::Vector<Pending>& pending,
                         std::size_t first,
                         n2io::LengthType slot) {
    const Pending& p = pending[first];
    std::size_t spanLength = 1u;
    while (first + spanLength < pending.size()) {
        const Pending& next = pending[first + spanLength];
        if (next.kind != p.kind || next.at.chunk != p.at.chunk || next.needed != p.needed ||
            slotOf(cfrag, next) != slot + spanLength) {
            break;
        }
        ++spanLength;
    }
    return spanLength;
}

// `p`'s chunk as a report names it.
void fromText(const Pending& p, std::uint16_t numLODs, char (&text)[24]) {
    if (p.from == numLODs) {
        std::snprintf(text, sizeof(text), "no LOD");
    } else {
        std::snprintf(text, sizeof(text), "LOD %u", static_cast<unsigned>(p.from));
    }
}

// Moves the `spanLength` objects from `slot` that `p` heads to the end of
// its destination, a joint's auxiliary entries with them; false, reported,
// when a write refused.
bool moveSpan(dna3::Fragment& fragment, const Pending& p, n2io::LengthType slot, std::size_t spanLength) {
    const dna3::Fragment& cfrag = fragment;
    const auto to = static_cast<std::uint16_t>(p.to);
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto length = static_cast<n2io::LengthType>(spanLength);
    N2IO_IGNORE_USELESS_CAST_POP
    if (p.kind == MovedKind::AnimatedMap) {
        if (moveToLod([&](std::uint16_t L) { return fragment.animatedMaps(L); }, p.at.chunk, slot, length, to)) {
            return true;
        }
    } else {
        const n2io::LengthType toRow = cfrag.joints(to).ids().length();
        if (moveToLod([&](std::uint16_t L) { return fragment.joints(L); }, p.at.chunk, slot, length, to)) {
            return moveAuxiliaryRows([&](std::uint32_t L) { return fragment.jointVisualMetadata(L); },
                                     [&](std::uint32_t L) { return cfrag.jointVisualMetadata(L); },
                                     p.object,
                                     p.at.chunk,
                                     slot,
                                     to,
                                     toRow,
                                     length) &&
                   moveAuxiliaryRows([&](std::uint32_t L) { return fragment.jointSymmetries(L); },
                                     [&](std::uint32_t L) { return cfrag.jointSymmetries(L); },
                                     p.object,
                                     p.at.chunk,
                                     slot,
                                     to,
                                     toRow,
                                     length);
        }
    }
    std::fprintf(stderr,
                 "REHOME %s: move refused for ordinal %u (chunk %u -> %u; %s active at LOD %u); the pass refuses and "
                 "the fragment is restored\n",
                 moveTraitsOf(p.kind).subject,
                 p.object.ordinal(),
                 static_cast<unsigned>(p.at.chunk),
                 p.to,
                 moveTraitsOf(p.kind).reader,
                 static_cast<unsigned>(p.needed));
    return false;
}

// One entry on `report` for each kind of object `pending` moved, naming
// every one of that kind in the order moved, with its two LODs.
void noteMoves(Report& report,
               const pma::Vector<Pending>& pending,
               std::uint16_t numLODs,
               const pma::PolyAllocator<char>& alloc) {
    const MovedKind kinds[] = {MovedKind::Joint, MovedKind::AnimatedMap};
    for (const MovedKind kind : kinds) {
        const MoveTraits named = moveTraitsOf(kind);
        auto moved = impl::makeString(alloc);
        std::size_t movedLength = 0;
        for (const Pending& p : pending) {
            if (p.kind != kind) {
                continue;
            }
            char from[24];
            fromText(p, numLODs, from);
            char line[160];
            std::snprintf(line,
                          sizeof(line),
                          "%sordinal %u: %s -> %u (%s active at LOD %u)",
                          movedLength == 0u ? "" : "; ",
                          p.object.ordinal(),
                          from,
                          static_cast<unsigned>(p.needed),
                          named.reader,
                          static_cast<unsigned>(p.needed));
            moved += line;
            ++movedLength;
        }
        if (movedLength == 0u) {
            continue;
        }
        char head[128];
        std::snprintf(head,
                      sizeof(head),
                      "%s: %zu %s rehomed, each to the LOD of %s that reads it - ",
                      named.subject,
                      movedLength,
                      named.noun,
                      named.reader);
        auto note = impl::makeString(head, std::strlen(head), alloc);
        note += moved;
        addNote(report, named.code, note.c_str());
    }
}

}  // namespace

DriverVerdict authorDriverActivity(dna3::Fragment& fragment,
                                   const Format* importer,
                                   Report& report,
                                   const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    const std::uint32_t span = cfrag.unitIdSpan();
    if (!unitSpanGate("authorDriverActivity", "pass", cfrag)) {
        return DriverVerdict::Refused;
    }
    const auto numLODs = resolveNumLODs(cfrag);
    const auto formatExtension = attachFormatExtension(fragment, alloc.getMemoryResource());

    auto rowOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, EntryAt>>(alloc);
    bool definedTwice = false;
    forEachDefinedObject(cfrag, dna3::objects::Joint, [&](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        const EntryAt row{static_cast<std::uint16_t>(at.unit), static_cast<std::uint32_t>(at.slot)};
        const auto placed = rowOf.emplace(id, row);
        if (!placed.second) {
            // A joint defined in two units is a defect of the image the
            // pass cannot reason over (which entry is the joint?); it
            // refuses before any write.
            std::fprintf(stderr,
                         "authorDriverActivity: joint ordinal %u is defined at chunk %u and again at chunk %u; the pass "
                         "refuses\n",
                         id.ordinal(),
                         static_cast<unsigned>(placed.first->second.chunk),
                         static_cast<unsigned>(at.unit));
            definedTwice = true;
        }
        return !definedTwice;
    });
    if (definedTwice) {
        return DriverVerdict::Refused;
    }

    const Format tags[] = {Format::DNA, Format::RDF};
    const std::size_t kTags = sizeof(tags) / sizeof(tags[0]);
    bool authoring[kTags] = {};
    for (std::size_t t = 0; t < kTags; ++t) {
        authoring[t] = formatAuthored(cfrag, tags[t]);
    }
    // The authoring formats' LOD sets.
    auto lodSets = impl::makeVec<LodSetMap>(alloc);
    lodSets.reserve(kTags);
    std::size_t importerTag = kTags;
    for (std::size_t t = 0; t < kTags; ++t) {
        auto recorded = impl::makeHashed<LodSetMap>(alloc);
        if (authoring[t]) {
            recorded = readFormatLODSets(cfrag, tags[t], alloc);
        }
        lodSets.push_back(recorded);
        if (importer != nullptr && tags[t] == *importer) {
            importerTag = t;
        }
    }
    const AuthoringFormats formats{tags, authoring, lodSets.data(), kTags, importerTag};
    auto pending = impl::makeVec<Pending>(alloc);
    if (!appendMapMoves(cfrag, requiredMapLods(cfrag, formats, numLODs, alloc), numLODs, &pending, alloc)) {
        return DriverVerdict::Refused;
    }
    if (rowOf.empty() && pending.empty()) {
        return DriverVerdict::Applied;
    }

    auto required = impl::makeHashed<LodSetMap>(alloc);
    {
        // Skin bindings: a mesh's skin is active at the mesh's LODs.
        auto meshActivity = impl::makeHashed<LodSetMap>(alloc);
        for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
            const auto ids = cfrag.meshes(chunk).ids();
            for (n2io::LengthType s = 0; s < ids.length(); ++s) {
                if (isNull(ids[s])) {
                    continue;
                }
                const auto fresh = impl::makeVec<n2io::UnitId>(alloc);
                const auto placed = meshActivity.emplace(ids[s], fresh);
                if (!placed.second) {
                    std::fprintf(stderr,
                                 "authorDriverActivity: mesh ordinal %u is defined at chunk %u and again; the pass refuses\n",
                                 ids[s].ordinal(),
                                 chunk);
                    return DriverVerdict::Refused;
                }
                placed.first->second = activityOf(cfrag, dna3::units::meshIdTable, chunk, numLODs, alloc);
            }
        }
        for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
            const auto skins = cfrag.meshSkins(chunk).skins();
            for (n2io::LengthType s = 0; s < skins.length(); ++s) {
                const auto skin = skins[s];
                if (isNull(skin.meshId())) {
                    continue;
                }
                const auto mesh = meshActivity.find(skin.meshId());
                if (mesh == meshActivity.end() || mesh->second.empty()) {
                    continue;
                }
                // The mesh's LODs are read once: the compiler cannot prove an
                // insertion into `required` leaves them be, and re-reads
                // their length per joint otherwise.
                const n2io::UnitId* meshLods = mesh->second.data();
                N2IO_IGNORE_USELESS_CAST_PUSH
                const auto meshLength = static_cast<n2io::LengthType>(mesh->second.size());
                N2IO_IGNORE_USELESS_CAST_POP
                const auto joints = skin.jointIds();
                for (n2io::LengthType k = 0; k < joints.length(); ++k) {
                    if (!isNull(joints[k])) {
                        insertLods(requiredOf(required, joints[k], alloc), meshLods, meshLength);
                    }
                }
            }
        }
        // Skin transfers: a transfer's mapping joints are active at the LODs of the
        // mesh it deforms, its unit's where it names no stored mesh.
        for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
            const auto transfers = cfrag.skinTransfers(chunk).transfers();
            if (transfers.length() == 0u) {
                continue;
            }
            const auto placed = activityOf(cfrag, dna3::units::skinTransfer, chunk, numLODs, alloc);
            for (n2io::LengthType s = 0; s < transfers.length(); ++s) {
                const auto transfer = transfers[s];
                const auto mesh = meshActivity.find(transfer.meshId());
                const LodSet& activity = mesh != meshActivity.end() ? mesh->second : placed;
                const auto mappings = transfer.mappings();
                for (n2io::LengthType m = 0; m < mappings.length(); ++m) {
                    requireCell(required, mappings[m].targetJointId(), activity, alloc);
                    require(required, mappings[m].sourceJointIds(), activity, alloc);
                }
            }
        }
    }
    requireLists(
        cfrag,
        required,
        dna3::units::twistIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.twists(L); },
        [](const dna3::Twists<dna3::ReadOnly>& v) { return v.inputJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::twistIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.twists(L); },
        [](const dna3::Twists<dna3::ReadOnly>& v) { return v.outputJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::swingIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.swings(L); },
        [](const dna3::Swings<dna3::ReadOnly>& v) { return v.inputJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::swingIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.swings(L); },
        [](const dna3::Swings<dna3::ReadOnly>& v) { return v.outputJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::rbfSolverIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.rbfSolvers(L); },
        [](const dna3::RBFSolvers<dna3::ReadOnly>& v) { return v.jointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::mixRegionIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.mixRegions(L); },
        [](const dna3::MixRegions<dna3::ReadOnly>& v) { return v.jointIds(); },
        alloc);
    // A TransformScatter entry's joints are active at the LODs the op it names is
    // active at.
    {
        auto opChunkOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::uint32_t>>(alloc);
        for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
            const auto ids = cfrag.mlOperations(chunk).ids();
            for (n2io::LengthType s = 0; s < ids.length(); ++s) {
                opChunkOf.emplace(ids[s], chunk);
            }
        }
        for (n2io::UnitId chunk = 0u; chunk < span; ++chunk) {
            const auto rows = cfrag.mlTransformScatters(chunk).transformScatters();
            for (n2io::LengthType s = 0; s < rows.length(); ++s) {
                if (isNull(rows[s].mlOperationId())) {
                    continue;
                }
                const auto op = opChunkOf.find(rows[s].mlOperationId());
                if (op == opChunkOf.end()) {
                    continue;
                }
                require(required,
                        rows[s].outputJointIds(),
                        activityOf(cfrag, dna3::units::mlOperationIdTable, op->second, numLODs, alloc),
                        alloc);
            }
        }
    }
    requireCells(
        cfrag,
        required,
        dna3::units::transformConstraintIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.transformConstraints(L); },
        [](const dna3::TransformConstraints<dna3::ReadOnly>& v) { return v.constrainedJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::transformConstraintIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.transformConstraints(L); },
        [](const dna3::TransformConstraints<dna3::ReadOnly>& v) { return v.targetJointIds(); },
        alloc);
    requireCells(
        cfrag,
        required,
        dna3::units::directionConstraintIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.directionConstraints(L); },
        [](const dna3::DirectionConstraints<dna3::ReadOnly>& v) { return v.constrainedJointIds(); },
        alloc);
    requireLists(
        cfrag,
        required,
        dna3::units::directionConstraintIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.directionConstraints(L); },
        [](const dna3::DirectionConstraints<dna3::ReadOnly>& v) { return v.targetJointIds(); },
        alloc);
    requireCells(
        cfrag,
        required,
        dna3::units::directionConstraintIdTable,
        span,
        numLODs,
        [&](std::uint32_t L) { return cfrag.directionConstraints(L); },
        [](const dna3::DirectionConstraints<dna3::ReadOnly>& v) { return v.upObjectJointIds(); },
        alloc);

    // Every listing in an authoring format's LOD set is a requirement.
    for (std::size_t t = 0; t < kTags; ++t) {
        for (auto it = lodSets[t].begin(); it != lodSets[t].end(); ++it) {
            if (!it->second.empty() && rowOf.count(it->first) != 0u) {
                insertLods(requiredOf(required, it->first, alloc), it->second);
            }
        }
    }

    // The LODs a joint is active at: its placement's, widened by its
    // requirements. A parent is active at its children's LODs and a mirror the
    // LODs of the joint whose symmetry entry names it, transitively: a pass
    // adds each child's widened activity to its parent and each joint's to
    // its mirror until nothing grows.
    auto parentOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, n2io::PersistentId>>(alloc);
    {
        auto widened = impl::makeHashed<LodSetMap>(alloc);
        for (std::uint32_t L = 0; L < span; ++L) {
            const auto joints = cfrag.joints(L);
            const auto ids = joints.ids();
            const auto parents = joints.parentIds();
            for (n2io::LengthType s = 0; s < ids.length(); ++s) {
                if (isNull(ids[s])) {
                    continue;
                }
                if (s < parents.length() && !isNull(parents[s]) && !(parents[s] == ids[s])) {
                    parentOf.emplace(ids[s], parents[s]);
                }
                auto set = activityOf(cfrag, dna3::units::jointIdTable, L, numLODs, alloc);
                const auto more = required.find(ids[s]);
                if (more != required.end()) {
                    insertLods(set, more->second);
                }
                const auto fresh = impl::makeVec<n2io::UnitId>(alloc);
                const auto placed = widened.emplace(ids[s], fresh);
                if (placed.second) {
                    placed.first->second = std::move(set);
                }
            }
        }
        bool grew = true;
        while (grew) {
            grew = false;
            for (std::uint32_t L = 0; L < span; ++L) {
                const auto joints = cfrag.joints(L);
                const auto ids = joints.ids();
                const auto parents = joints.parentIds();
                const auto n = ids.length() < parents.length() ? ids.length() : parents.length();
                for (n2io::LengthType s = 0; s < n; ++s) {
                    const auto parent = parents[s];
                    if (isNull(parent) || parent == ids[s]) {
                        continue;
                    }
                    const auto child = widened.find(ids[s]);
                    const auto target = widened.find(parent);
                    if (child == widened.end() || target == widened.end() || child->second.empty()) {
                        continue;
                    }
                    if (insertLods(target->second, child->second)) {
                        insertLods(requiredOf(required, parent, alloc), child->second);
                        grew = true;
                    }
                }
                const auto symmetries = cfrag.jointSymmetries(L);
                const auto owners = symmetries.jointIds();
                const auto mirrors = symmetries.mirrorJointIds();
                const auto m = owners.length() < mirrors.length() ? owners.length() : mirrors.length();
                for (n2io::LengthType s = 0; s < m; ++s) {
                    const auto mirror = mirrors[s];
                    if (isNull(mirror) || mirror == owners[s]) {
                        continue;
                    }
                    const auto owner = widened.find(owners[s]);
                    const auto target = widened.find(mirror);
                    if (owner == widened.end() || target == widened.end() || owner->second.empty()) {
                        continue;
                    }
                    if (insertLods(target->second, owner->second)) {
                        insertLods(requiredOf(required, mirror, alloc), owner->second);
                        grew = true;
                    }
                }
            }
        }
    }

    const ChunkLODs chunks{cfrag, dna3::units::jointIdTable, alloc};
    const auto depthOf = [&parentOf, &rowOf](const n2io::PersistentId& joint) {
        std::size_t depth = 0;
        auto at = parentOf.find(joint);
        while (at != parentOf.end() && depth < rowOf.size()) {
            ++depth;
            at = parentOf.find(at->second);
        }
        return depth;
    };
    const n2io::ObjectType jointType[] = {dna3::objects::Joint};
    const auto unnumbered =
        importer != nullptr ? unnumberedObjects(cfrag, *importer, jointType, alloc) : impl::makeHashed<PidIndexMap>(alloc);
    for (auto it = required.begin(); it != required.end(); ++it) {
        const auto row = rowOf.find(it->first);
        if (row == rowOf.end() || unnumbered.count(it->first) != 0u) {
            continue;
        }
        auto placed = activityOf(cfrag, dna3::units::jointIdTable, row->second.chunk, numLODs, alloc);
        auto lods = placed;
        if (!insertLods(lods, it->second)) {
            continue;
        }
        if (lods.back() >= numLODs) {
            // A listing the structural gate would refuse; the pass trusts
            // no ungated unit id.
            std::fprintf(stderr,
                         "authorDriverActivity: a referrer of joint ordinal %u lists LOD %u beyond the fragment's %u LODs; "
                         "the pass refuses\n",
                         it->first.ordinal(),
                         lods.back(),
                         static_cast<unsigned>(numLODs));
            return DriverVerdict::Refused;
        }
        const n2io::UnitId to = chunks.ownerChunkOf(lods.back());
        if (to == ChunkLODs::kNoChunk) {
            std::fprintf(stderr,
                         "authorDriverActivity: joint ordinal %u is required up to LOD %u and no chunk states the LODs up to "
                         "it; the pass refuses\n",
                         it->first.ordinal(),
                         lods.back());
            return DriverVerdict::Refused;
        }
        const Pending move{it->first,
                           MovedKind::Joint,
                           row->second,
                           chunks.ownerOf(row->second.chunk),
                           depthOf(it->first),
                           static_cast<std::uint16_t>(lods.back()),
                           to,
                           std::move(placed)};
        pending.push_back(move);
    }

    // Each authoring format's LOD sets as the pass leaves them, judged against
    // the placement as the pass leaves it; a table already in that form is
    // not rewritten.
    auto pendingOf = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, std::size_t>>(alloc);
    for (std::size_t i = 0; i < pending.size(); ++i) {
        pendingOf.emplace(pending[i].object, i);
    }
    const auto equalsPlacement = [&](const n2io::PersistentId& object, const LodSet& set) {
        const auto p = pendingOf.find(object);
        if (p != pendingOf.end()) {
            const Pending& move = pending[p->second];
            return sameActivity(cfrag, moveTraitsOf(move.kind).table, move.to, numLODs, set);
        }
        const auto row = rowOf.find(object);
        return row != rowOf.end() && sameActivity(cfrag, dna3::units::jointIdTable, row->second.chunk, numLODs, set);
    };
    auto canonical = impl::makeVec<pma::Vector<FormatLODSet>>(alloc);
    canonical.reserve(kTags);
    bool rewrite[kTags] = {};
    bool rewriting = false;
    for (std::size_t t = 0; t < kTags; ++t) {
        auto entries = impl::makeVec<FormatLODSet>(alloc);
        if (authoring[t]) {
            for (auto it = lodSets[t].begin(); it != lodSets[t].end(); ++it) {
                if (equalsPlacement(it->first, it->second)) {
                    rewrite[t] = true;
                    continue;
                }
                const FormatLODSet kept{it->first, it->second};
                entries.push_back(kept);
            }
            for (const Pending& p : pending) {
                if (lodSets[t].count(p.object) == 0u) {
                    const FormatLODSet replaced{p.object, p.replaced};
                    entries.push_back(replaced);
                    rewrite[t] = true;
                }
            }
            std::sort(entries.begin(), entries.end(), [](const FormatLODSet& a, const FormatLODSet& b) {
                return impl::pidBefore(a.pid, b.pid);
            });
            const FormatLODSets<dna3::ReadOnly> recorded{&cfrag};
            const auto lodSetTags = recorded.formatTags();
            const auto pids = recorded.objectIds();
            const auto n = lodSetTags.length() < pids.length() ? lodSetTags.length() : pids.length();
            n2io::LengthType previous = n2io::kInvalidSlot;
            for (n2io::LengthType i = 0; !rewrite[t] && i < n; ++i) {
                if (lodSetTags[i] != tags[t]) {
                    continue;
                }
                rewrite[t] = previous != n2io::kInvalidSlot && !impl::pidBefore(pids[previous], pids[i]);
                previous = i;
            }
        }
        rewriting = rewriting || rewrite[t];
        canonical.push_back(std::move(entries));
    }
    if (pending.empty() && !rewriting) {
        return DriverVerdict::Applied;
    }
    // A moved entry is appended to its destination: the destination's own
    // entries stay ahead (a child already there precedes a parent moved in
    // after it - no reader orders a chunk's entries by hierarchy; the
    // exports rank by format order), and moved entries land in this order:
    // the joints, then the maps; hierarchy depth first (a moved parent
    // before its moved children, wherever each came from), then source
    // chunk and slot (entries of one depth keep their source order). A move
    // shifts the slots behind it, in the chunk it leaves as much as the one
    // it joins, so every entry's slot is resolved when it is moved; entries
    // adjacent in this order that sit at adjacent slots of one chunk and go
    // to one chunk move as one. The report names the moves once the pass
    // commits: a refusal restores every move and reports that instead.
    std::sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) {
        if (a.kind != b.kind) {
            return a.kind < b.kind;
        }
        if (a.depth != b.depth) {
            return a.depth < b.depth;
        }
        return a.at.chunk != b.at.chunk ? a.at.chunk < b.at.chunk : a.at.slot < b.at.slot;
    });
    // One transaction over every pending entry and LOD set: captured before
    // the first write, restored when any move or write refuses.
    auto snapshot = pma::makeScoped<trio::MemoryStream>(alloc.getMemoryResource());
    if (fragment.save(snapshot.get()).status != dna3::Status::Ok) {
        std::fprintf(stderr, "authorDriverActivity: capturing the fragment refused; the pass refuses\n");
        return DriverVerdict::Refused;
    }
    const auto restore = [&fragment, &snapshot]() {
        snapshot->seek(0);
        if (!fragment.load(snapshot.get()).supported()) {
            std::fprintf(stderr,
                         "authorDriverActivity: reloading the capture refused after a move did; the fragment is unusable and "
                         "must be discarded\n");
            return DriverVerdict::Unrestored;
        }
        return DriverVerdict::Refused;
    };
    for (std::size_t i = 0; i < pending.size();) {
        const Pending& p = pending[i];
        const n2io::LengthType slot = slotOf(cfrag, p);
        if (slot == n2io::kInvalidSlot) {
            std::fprintf(stderr,
                         "authorDriverActivity: %s ordinal %u is no longer at chunk %u; the pass refuses and the fragment "
                         "is restored\n",
                         moveTraitsOf(p.kind).subject,
                         p.object.ordinal(),
                         static_cast<unsigned>(p.at.chunk));
            return restore();
        }
        const std::size_t spanLength = spanLengthAt(cfrag, pending, i, slot);
        if (!moveSpan(fragment, p, slot, spanLength)) {
            return restore();
        }
        i += spanLength;
    }
    for (std::size_t t = 0; t < kTags; ++t) {
        if (rewrite[t] && !recordFormatLODSet(fragment, tags[t], canonical[t])) {
            std::fprintf(stderr,
                         "authorDriverActivity: rewriting format %u's LOD sets refused; the pass refuses and the "
                         "fragment is restored\n",
                         static_cast<unsigned>(tags[t]));
            return restore();
        }
    }
    noteMoves(report, pending, numLODs, alloc);
    return DriverVerdict::Applied;
}

}  // namespace impl
}  // namespace dna3tools
