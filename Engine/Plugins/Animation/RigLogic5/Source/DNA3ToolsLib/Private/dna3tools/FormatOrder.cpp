// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/FormatOrder.h"

#include "dna3tools/Containers.h"
#include "dna3tools/FormatLODSetUnit.h"
#include "dna3tools/FormatNameUnit.h"
#include "dna3tools/FormatOrderUnit.h"
#include "dna3tools/FormatSchema.h"
#include "dna3tools/FormatSourceUnit.h"
#include "dna3tools/Objects.h"
#include "dna3tools/RDFMeshes.h"
#include "dna3tools/ReportAccess.h"

#include <dna3tools/Format.h>
#include <dna3tools/FormatExtension.h>
#include <dna3tools/FormatLODSets.h>
#include <dna3tools/FormatNames.h>
#include <dna3tools/FormatOrders.h>
#include <dna3tools/FormatSources.h>

#include <dna3/Access.h>
#include <dna3/Backing.h>
#include <dna3/Fragment.h>
#include <dna3/types/Objects.h>

#include <dna3algo/Objects.h>

#include <arrayview/ArrayView.h>

#include <n2io/Buffer.h>
#include <n2io/Image.h>
#include <n2io/ImageImpl.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>

#include <pma/MemoryResource.h>
#include <pma/PolyAllocator.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

using format::FormatLODSetUnit;
using format::FormatNameUnit;
using format::FormatOrderUnit;
using format::FormatSourceUnit;

// The entry recorded under (format, list), or n2io::kInvalidSlot.
n2io::LengthType entryOf(const FormatOrders<dna3::ReadOnly>& view, Format format, n2io::ObjectType list) {
    const auto tags = view.formatTags();
    const auto types = view.objectTypes();
    const auto n = tags.length() < types.length() ? tags.length() : types.length();
    for (n2io::LengthType i = 0; i < n; ++i) {
        if (tags[i] == format && types[i] == list) {
            return i;
        }
    }
    return n2io::kInvalidSlot;
}

// The slot a new entry of `format` takes: behind the last of its format.
template<class TTags>
n2io::LengthType blockEnd(const TTags& tags, Format format) {
    for (n2io::LengthType i = 0; i < tags.length(); ++i) {
        if (tags[i] > format) {
            return i;
        }
    }
    return tags.length();
}

// The slot a new entry of (format, list) takes: behind the format's entries
// whose list is not greater, so an order unit's bytes do not depend on which
// pass recorded first.
template<class TTags, class TLists>
n2io::LengthType entrySlot(const TTags& tags, const TLists& lists, Format format, n2io::ObjectType list) {
    for (n2io::LengthType i = 0; i < tags.length() && i < lists.length(); ++i) {
        if (tags[i] > format || (tags[i] == format && static_cast<n2io::ObjectType>(lists[i]).value > list.value)) {
            return i;
        }
    }
    return tags.length();
}

// The entry of (format, pid) in an object-keyed unit's columns, or n2io::kInvalidSlot.
template<class TPids, class TTags>
n2io::LengthType entryOf(const TPids& pids, const TTags& tags, Format format, const n2io::PersistentId& pid) {
    const auto n = tags.length() < pids.length() ? tags.length() : pids.length();
    for (n2io::LengthType i = 0; i < n; ++i) {
        if (tags[i] == format && pids[i] == pid) {
            return i;
        }
    }
    return n2io::kInvalidSlot;
}

// The LOD-set unit's entries: `sets[i]` is of format `formats[i]`.
struct LODSetTable {
    pma::Vector<Format> formats;
    pma::Vector<FormatLODSet> sets;
};

// The whole LOD-set unit as `table`: the anchor sized first, then every
// set before any is bound (a later set's growth relocates an earlier one's
// payload), then the cells.
bool writeLODSets(dna3::Fragment& fragment, const LODSetTable& table) {
    const pma::Vector<FormatLODSet>& entries = table.sets;
    FormatLODSets<dna3::ReadWrite> view{&fragment};
    N2IO_IGNORE_USELESS_CAST_PUSH
    const auto n = static_cast<n2io::LengthType>(entries.size());
    N2IO_IGNORE_USELESS_CAST_POP
    auto pids = view.objectIds();
    if (!pids || !pids.resize(n) || !view.formatTags().resize(n) || !view.lodSets().resize(n)) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto length = static_cast<n2io::LengthType>(entries[i].lods.size());
        N2IO_IGNORE_USELESS_CAST_POP
        if (!view.lodSets()[i].resize(length)) {
            return false;
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        view.formatTags()[i] = table.formats[i];
        view.objectIds()[i] = entries[i].pid;
        auto set = view.lodSets()[i];
        for (std::size_t k = 0; k < entries[i].lods.size(); ++k) {
            set[static_cast<std::uint32_t>(k)] = entries[i].lods[k];
        }
    }
    return true;
}

LODSetTable readLODSets(const dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    LODSetTable out{impl::makeVec<Format>(alloc), impl::makeVec<FormatLODSet>(alloc)};
    const FormatLODSets<dna3::ReadOnly> view{&fragment};
    const auto tags = view.formatTags();
    const auto pids = view.objectIds();
    const auto sets = view.lodSets();
    auto n = tags.length() < pids.length() ? tags.length() : pids.length();
    n = n < sets.length() ? n : sets.length();
    N2IO_IGNORE_USELESS_CAST_PUSH
    out.formats.reserve(static_cast<std::size_t>(n));
    out.sets.reserve(static_cast<std::size_t>(n));
    N2IO_IGNORE_USELESS_CAST_POP
    for (n2io::LengthType i = 0; i < n; ++i) {
        const auto set = sets[i];
        FormatLODSet entry{pids[i], impl::makeVec<n2io::UnitId>(alloc)};
        entry.lods.assign(set.begin(), set.end());
        out.formats.push_back(tags[i]);
        out.sets.push_back(entry);
    }
    return out;
}

template<class TFragment>
auto imageOf(TFragment* fragment) -> decltype(dna3::ext::image(fragment)) {
    assert(fragment != nullptr && "a format view: a null fragment");
    return dna3::ext::image(fragment);
}

template<class TCell>
bool writeString(TCell cell, av::ConstArrayView<char> text) {
    if (!cell.resize(text.size())) {
        return false;
    }
    for (std::size_t c = 0; c < text.size(); ++c) {
        cell[static_cast<std::uint32_t>(c)] = text[c];
    }
    return true;
}

// The names of `entry`'s slots as `slotNames` gives them, an empty name
// for a slot past its end: a names list parallel to the order where a name
// is non-empty, none otherwise. A refused name leaves the entry without a
// names list - one shorter than its order would name the wrong slots - and
// answers false.
bool recordSlotNames(dna3::Fragment& fragment, n2io::LengthType entry, av::ConstArrayView<av::ConstArrayView<char>> slotNames) {
    FormatOrders<dna3::ReadWrite> view{&fragment};
    if (entry >= view.orders().length()) {
        return false;
    }
    const auto slots = view.orders()[entry].length();
    bool named = false;
    for (std::size_t k = 0; k < slots && k < slotNames.size(); ++k) {
        named = named || slotNames[k].size() != 0u;
    }
    if (!named) {
        return entry >= view.slotNames().length() || view.slotNames()[entry].length() == 0u || view.slotNames()[entry].resize(0u);
    }
    // The names column is optional beside the anchor: absent behind the
    // prune, it is sized here so every entry has its cell.
    const auto length = view.formatTags().length();
    const bool sized = view.slotNames().length() != length;
    if (sized && !view.slotNames().resize(length)) {
        return false;
    }
    // Emptied first: a slot left unnamed holds no earlier name.
    bool written =
        (view.slotNames()[entry].length() == 0u || view.slotNames()[entry].resize(0u)) && view.slotNames()[entry].resize(slots);
    for (std::size_t k = 0; written && k < slots && k < slotNames.size(); ++k) {
        written = slotNames[k].size() == 0u || writeString(view.slotNames()[entry][static_cast<std::uint32_t>(k)], slotNames[k]);
    }
    // The column goes with them where this call sized it: no entry held a
    // name ahead of it.
    if (!written && ((view.slotNames()[entry].length() != 0u && !view.slotNames()[entry].resize(0u)) ||
                     (sized && !view.slotNames().resize(0u, n2io::Propagation::Off)))) {
        std::fprintf(stderr,
                     "recordSlotNames: the names of entry %u could not be taken back out after one refused\n",
                     static_cast<unsigned>(entry));
    }
    return written;
}

struct IndexLists {
    const n2io::ObjectType* lists;
    std::size_t length;
};

IndexLists indexListsOf(Format format) {
    static const n2io::ObjectType dna[] = {dna3::objects::Joint,
                                           dna3::objects::Mesh,
                                           dna3::objects::AnimatedMap,
                                           dna3::objects::GUIControl,
                                           dna3::objects::RawControl,
                                           dna3::objects::PSDControl,
                                           dna3::objects::MLControl,
                                           dna3::objects::RBFControl,
                                           dna3::objects::RBFPose,
                                           dna3::objects::RBFSolver,
                                           dna3::objects::DeltaGroup};
    static const n2io::ObjectType rdf[] = {dna3::objects::Joint,
                                           dna3::objects::Mesh,
                                           dna3::objects::GUIControl,
                                           dna3::objects::RawControl,
                                           dna3::objects::PSDControl,
                                           dna3::objects::MLControl,
                                           dna3::objects::RBFControl,
                                           dna3::objects::RBFPose,
                                           dna3::objects::RBFSolver};
    switch (format) {
    case Format::DNA:
        return {dna, sizeof(dna) / sizeof(dna[0])};
    case Format::RDF:
        return {rdf, sizeof(rdf) / sizeof(rdf[0])};
    }
    return {nullptr, 0u};
}

}  // namespace

template<class TAccess>
FormatSources<TAccess>::FormatSources(Fragment* fragment) :
    image_{imageOf(fragment)} {
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<Format, TAccess>> FormatSources<TAccess>::formatTags() const {
    return columnOf<FormatSourceUnit, Format, offsetof(FormatSourceUnit, formatTags)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<std::uint16_t, TAccess>> FormatSources<TAccess>::fileGenerations() const {
    return columnOf<FormatSourceUnit, std::uint16_t, offsetof(FormatSourceUnit, fileGenerations)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<std::uint16_t, TAccess>> FormatSources<TAccess>::fileVersions() const {
    return columnOf<FormatSourceUnit, std::uint16_t, offsetof(FormatSourceUnit, fileVersions)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<std::uint16_t, TAccess>> FormatSources<TAccess>::databaseMaxLODs() const {
    return columnOf<FormatSourceUnit, std::uint16_t, offsetof(FormatSourceUnit, databaseMaxLODs)>(image_);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<dna3::AccessAs<char, TAccess>>> FormatSources<TAccess>::databaseComplexities() const {
    return columnOf<FormatSourceUnit, n2io::Buffer<char>, offsetof(FormatSourceUnit, databaseComplexities)>(image_);
}

template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatSources<dna3::ReadWrite>;
template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatSources<dna3::ReadOnly>;

template<class TAccess>
FormatOrders<TAccess>::FormatOrders(Fragment* fragment) :
    image_{imageOf(fragment)} {
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<Format, TAccess>> FormatOrders<TAccess>::formatTags() const {
    return columnOf<FormatOrderUnit, Format, offsetof(FormatOrderUnit, formatTags)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<n2io::ObjectType, TAccess>> FormatOrders<TAccess>::objectTypes() const {
    return columnOf<FormatOrderUnit, n2io::ObjectType, offsetof(FormatOrderUnit, objectTypes)>(image_);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<dna3::AccessAs<n2io::PersistentId, TAccess>>> FormatOrders<TAccess>::orders() const {
    return columnOf<FormatOrderUnit, n2io::Buffer<n2io::PersistentId>, offsetof(FormatOrderUnit, orders)>(image_);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<n2io::Buffer<dna3::AccessAs<char, TAccess>>>> FormatOrders<TAccess>::slotNames() const {
    return columnOf<FormatOrderUnit, n2io::Buffer<n2io::Buffer<char>>, offsetof(FormatOrderUnit, slotNames)>(image_);
}

template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatOrders<dna3::ReadWrite>;
template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatOrders<dna3::ReadOnly>;

template<class TAccess>
FormatNames<TAccess>::FormatNames(Fragment* fragment) :
    image_{imageOf(fragment)} {
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<n2io::PersistentId, TAccess>> FormatNames<TAccess>::objectIds() const {
    return columnOf<FormatNameUnit, n2io::PersistentId, offsetof(FormatNameUnit, objectIds)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<Format, TAccess>> FormatNames<TAccess>::formatTags() const {
    return columnOf<FormatNameUnit, Format, offsetof(FormatNameUnit, formatTags)>(image_);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<dna3::AccessAs<char, TAccess>>> FormatNames<TAccess>::names() const {
    return columnOf<FormatNameUnit, n2io::Buffer<char>, offsetof(FormatNameUnit, names)>(image_);
}

template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatNames<dna3::ReadWrite>;
template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatNames<dna3::ReadOnly>;

template<class TAccess>
FormatLODSets<TAccess>::FormatLODSets(Fragment* fragment) :
    image_{imageOf(fragment)} {
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<n2io::PersistentId, TAccess>> FormatLODSets<TAccess>::objectIds() const {
    return columnOf<FormatLODSetUnit, n2io::PersistentId, offsetof(FormatLODSetUnit, objectIds)>(image_);
}

template<class TAccess>
n2io::Buffer<dna3::AccessAs<Format, TAccess>> FormatLODSets<TAccess>::formatTags() const {
    return columnOf<FormatLODSetUnit, Format, offsetof(FormatLODSetUnit, formatTags)>(image_);
}

template<class TAccess>
n2io::Buffer<n2io::Buffer<dna3::AccessAs<n2io::UnitId, TAccess>>> FormatLODSets<TAccess>::lodSets() const {
    return columnOf<FormatLODSetUnit, n2io::Buffer<n2io::UnitId>, offsetof(FormatLODSetUnit, lodSets)>(image_);
}

template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatLODSets<dna3::ReadWrite>;
template class DNA3TOOLS_API_TEMPLATE_CLASS_DEFN FormatLODSets<dna3::ReadOnly>;

bool formatOrder(const dna3::Fragment& fragment,
                 Format format,
                 n2io::ObjectType list,
                 dna3algo::ObjectEnumerator* enumerator,
                 pma::MemoryResource* memRes) {
    if (enumerator == nullptr) {
        return false;
    }
    if (!formatUnitsGated(fragment)) {
        std::fprintf(stderr, "formatOrder: the conversion units fail their gate; the walk refuses\n");
        return false;
    }
    const pma::PolyAllocator<char> alloc{memRes};
    const auto order = formatListOrder(fragment, format, list, alloc);
    const auto slots = objectSlots(fragment, list, alloc);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto slot = slots.find(order[i]);
        const dna3algo::ObjectSlot at =
            slot != slots.end() ? slot->second : dna3algo::ObjectSlot{n2io::UnitId{0u}, n2io::kInvalidSlot};
        if (!enumerator->visit(order[i], at)) {
            return false;
        }
    }
    return true;
}

FormatExtensionPtr attachFormatExtension(dna3::Fragment& fragment, pma::MemoryResource* memRes) {
    if (FormatExtension::attached(fragment)) {
        return {};
    }
    return FormatExtensionPtr{FormatExtension::create(&fragment, memRes)};
}

bool formatAuthored(const dna3::Fragment& fragment, Format format) {
    const auto tags = FormatSources<dna3::ReadOnly>{&fragment}.formatTags();
    for (n2io::LengthType i = 0; i < tags.length(); ++i) {
        if (tags[i] == format) {
            return true;
        }
    }
    return false;
}

bool formatEntryOf(const dna3::Fragment& fragment, n2io::UnitType type, n2io::LengthType slot, Format tag) {
    n2io::Buffer<const Format> tags;
    if (type == format::FormatSourceUnit::type()) {
        tags = FormatSources<dna3::ReadOnly>{&fragment}.formatTags();
    } else if (type == format::FormatOrderUnit::type()) {
        tags = FormatOrders<dna3::ReadOnly>{&fragment}.formatTags();
    } else if (type == format::FormatNameUnit::type()) {
        tags = FormatNames<dna3::ReadOnly>{&fragment}.formatTags();
    } else if (type == format::FormatLODSetUnit::type()) {
        tags = FormatLODSets<dna3::ReadOnly>{&fragment}.formatTags();
    }
    return slot < tags.length() && tags[slot] == tag;
}

bool recordFormatSource(dna3::Fragment& fragment, Format format, const FormatSource& source) {
    const dna3::Fragment& cfrag = fragment;
    const auto ctags = FormatSources<dna3::ReadOnly>{&cfrag}.formatTags();
    n2io::LengthType entry = n2io::kInvalidSlot;
    for (n2io::LengthType i = 0; i < ctags.length() && entry == n2io::kInvalidSlot; ++i) {
        if (ctags[i] == format) {
            entry = i;
        }
    }
    FormatSources<dna3::ReadWrite> view{&fragment};
    const bool found = entry != n2io::kInvalidSlot;
    if (!found) {
        entry = blockEnd(ctags, format);
        auto tags = view.formatTags();
        if (!tags || !tags.insert(entry, 1u)) {
            return false;
        }
        view.formatTags()[entry] = format;
    }
    const av::ConstArrayView<char> complexity{source.databaseComplexity.data(), source.databaseComplexity.size()};
    if (!writeString(view.databaseComplexities()[entry], complexity)) {
        if (!found && !view.formatTags().remove(entry, 1u)) {
            std::fprintf(stderr,
                         "recordFormatSource: the entry of format %u could not be taken back out after its complexity "
                         "refused\n",
                         static_cast<unsigned>(format));
        }
        return false;
    }
    view.fileGenerations()[entry] = source.fileGeneration;
    view.fileVersions()[entry] = source.fileVersion;
    view.databaseMaxLODs()[entry] = source.databaseMaxLOD;
    return true;
}

bool readFormatSource(const dna3::Fragment& fragment, Format format, FormatSource& out) {
    const FormatSources<dna3::ReadOnly> view{&fragment};
    const auto tags = view.formatTags();
    const auto generations = view.fileGenerations();
    const auto versions = view.fileVersions();
    const auto maxLODs = view.databaseMaxLODs();
    const auto complexities = view.databaseComplexities();
    for (n2io::LengthType i = 0; i < tags.length(); ++i) {
        if (tags[i] != format) {
            continue;
        }
        out.fileGeneration = entryAt(generations, i, std::uint16_t{0});
        out.fileVersion = entryAt(versions, i, std::uint16_t{0});
        out.databaseMaxLOD = entryAt(maxLODs, i, std::uint16_t{0});
        out.databaseComplexity.clear();
        if (i < complexities.length()) {
            const auto text = complexities[i];
            N2IO_IGNORE_USELESS_CAST_PUSH
            out.databaseComplexity.assign(text.data(), static_cast<std::size_t>(text.length()));
            N2IO_IGNORE_USELESS_CAST_POP
        }
        return true;
    }
    return false;
}

bool isIndexList(Format format, n2io::ObjectType list) {
    const auto lists = indexListsOf(format);
    for (std::size_t i = 0; i < lists.length; ++i) {
        if (lists.lists[i] == list) {
            return true;
        }
    }
    return false;
}

bool materializeIndexOrders(dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    auto authored = impl::makeVec<Format>(alloc);
    {
        const auto tags = FormatSources<dna3::ReadOnly>{&cfrag}.formatTags();
        authored.assign(tags.begin(), tags.end());
    }
    for (std::size_t f = 0; f < authored.size(); ++f) {
        const auto lists = indexListsOf(authored[f]);
        for (std::size_t i = 0; i < lists.length; ++i) {
            if (entryOf(FormatOrders<dna3::ReadOnly>{&cfrag}, authored[f], lists.lists[i]) != n2io::kInvalidSlot) {
                continue;
            }
            const auto order = numberedPids(cfrag, authored[f], lists.lists[i], alloc);
            if (recordFormatOrder(fragment,
                                  authored[f],
                                  lists.lists[i],
                                  av::ConstArrayView<n2io::PersistentId>{order.data(), order.size()}) == n2io::kInvalidSlot) {
                return false;
            }
        }
    }
    return true;
}

namespace {

// Drops every index list's entry equal to numberedPids and the names
// column where no entry is left with a name. False when a removal refused.
bool pruneIndexOrders(dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    const FormatOrders<dna3::ReadOnly> cview{&cfrag};
    for (n2io::LengthType i = cview.formatTags().length(); i-- > 0u;) {
        const Format format = cview.formatTags()[i];
        const n2io::ObjectType list = cview.objectTypes()[i];
        if (!isIndexList(format, list)) {
            continue;
        }
        const auto ordinal = numberedPids(cfrag, format, list, alloc);
        const auto order = cview.orders()[i];
        bool same = order.length() == ordinal.size();
        for (std::size_t k = 0; same && k < ordinal.size(); ++k) {
            same = order[k] == ordinal[k];
        }
        if (same && !FormatOrders<dna3::ReadWrite>{&fragment}.formatTags().remove(i, 1u)) {
            return false;
        }
    }
    bool named = false;
    for (n2io::LengthType i = 0; i < cview.slotNames().length() && !named; ++i) {
        named = cview.slotNames()[i].length() != 0u;
    }
    // Off: the column alone goes; an edit of a present parallel column is
    // the whole group's.
    return cview.formatTags().length() == 0u || named || cview.slotNames().length() == 0u ||
           FormatOrders<dna3::ReadWrite>{&fragment}.slotNames().resize(0u, n2io::Propagation::Off);
}

}  // namespace

bool pruneFormatUnits(dna3::Fragment& fragment, const pma::PolyAllocator<char>& alloc) {
    if (!pruneIndexOrders(fragment, alloc) || !pruneNumRDFMeshBlendShapeChannels(fragment)) {
        return false;
    }
    const dna3::Fragment& cfrag = fragment;
    const bool orders = FormatOrders<dna3::ReadOnly>{&cfrag}.formatTags().length() != 0u;
    const bool names = FormatNames<dna3::ReadOnly>{&cfrag}.objectIds().length() != 0u;
    const bool lodSets = FormatLODSets<dna3::ReadOnly>{&cfrag}.objectIds().length() != 0u;
    return (orders || evictEmptied<FormatOrderUnit>(fragment)) && (names || evictEmptied<FormatNameUnit>(fragment)) &&
           (lodSets || evictEmptied<FormatLODSetUnit>(fragment));
}

void reportMeshesOutsideRecordedList(const dna3::Fragment& fragment,
                                     Format format,
                                     const char* label,
                                     Report& report,
                                     const pma::PolyAllocator<char>& alloc) {
    const auto listed = pidToFormatIdx(meshOrderOf(fragment, format, alloc), alloc);
    std::size_t outside = 0u;
    auto names = impl::makeString("", 0u, alloc);
    const n2io::UnitId unitIdSpan = numberedUnitIdSpan(fragment, format, dna3::objects::Mesh);
    forEachDefinedObject(fragment, dna3::objects::Mesh, [&](const n2io::PersistentId& id, const dna3algo::ObjectSlot& at) {
        if (at.unit >= unitIdSpan || listed.find(id) != listed.end()) {
            return true;
        }
        const auto meshNames = fragment.meshes(at.unit).names();
        names.append(outside == 0u ? "" : ", ");
        if (at.slot < meshNames.length()) {
            const auto name = meshNames[at.slot];
            N2IO_IGNORE_USELESS_CAST_PUSH
            names.append(name.data(), static_cast<std::size_t>(name.length()));
            N2IO_IGNORE_USELESS_CAST_POP
        }
        ++outside;
        return true;
    });
    if (outside == 0u) {
        return;
    }
    char head[128];
    std::snprintf(head,
                  sizeof(head),
                  "meshes: %zu the fragment holds outside the recorded %s mesh list, not exported: ",
                  outside,
                  label);
    auto note = impl::makeString(head, std::strlen(head), alloc);
    note.append(names);
    addNote(report, Report::Code::MeshesOutsideRecordedIndexList, note);
}

namespace {

struct RecordedOrder {
    n2io::LengthType entry;  // n2io::kInvalidSlot: nothing recorded
    bool fresh;              // the record made the entry
};

RecordedOrder recordOrderEntry(dna3::Fragment& fragment,
                               Format format,
                               n2io::ObjectType objectType,
                               av::ConstArrayView<n2io::PersistentId> ordered) {
    if (isIndexList(format, objectType) && !indexListSpanGate(ordered.size(), "recordFormatOrder: the list")) {
        return RecordedOrder{n2io::kInvalidSlot, false};
    }
    const dna3::Fragment& cfrag = fragment;
    auto at = entryOf(FormatOrders<dna3::ReadOnly>{&cfrag}, format, objectType);
    const bool found = at != n2io::kInvalidSlot;
    FormatOrders<dna3::ReadWrite> view{&fragment};
    {
        // Unbound when no attached extension could create the unit: the
        // engine's mutation guard, not a refusal, answers an edit through it.
        auto tags = view.formatTags();
        if (!tags) {
            return RecordedOrder{n2io::kInvalidSlot, false};
        }
        if (!found) {
            at = entrySlot(tags, view.objectTypes(), format, objectType);
            if (!tags.insert(at, 1u)) {
                return RecordedOrder{n2io::kInvalidSlot, false};
            }
            view.formatTags()[at] = format;
            view.objectTypes()[at] = objectType;
        }
    }
    // Sized ahead of any other write, so a refused growth leaves an entry
    // held as it was; a fresh one is taken back out.
    if (!view.orders()[at].resize(ordered.size())) {
        if (!found && !view.formatTags().remove(at, 1u)) {
            std::fprintf(stderr,
                         "recordFormatOrder: the entry of format %u could not be taken back out after its order refused\n",
                         static_cast<unsigned>(format));
        }
        return RecordedOrder{n2io::kInvalidSlot, false};
    }
    // The names of the order an entry held name no slot of this one.
    if (found && at < view.slotNames().length() && view.slotNames()[at].length() != 0u && !view.slotNames()[at].resize(0u)) {
        return RecordedOrder{n2io::kInvalidSlot, false};
    }
    auto entry = view.orders()[at];
    for (std::size_t k = 0; k < ordered.size(); ++k) {
        entry[static_cast<std::uint32_t>(k)] = ordered[k];
    }
    return RecordedOrder{at, !found};
}

}  // namespace

n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   av::ConstArrayView<n2io::PersistentId> ordered) {
    return recordOrderEntry(fragment, format, objectType, ordered).entry;
}

n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   av::ConstArrayView<n2io::PersistentId> ordered,
                                   av::ConstArrayView<av::ConstArrayView<char>> slotNames) {
    const RecordedOrder recorded = recordOrderEntry(fragment, format, objectType, ordered);
    if (recorded.entry == n2io::kInvalidSlot || recordSlotNames(fragment, recorded.entry, slotNames)) {
        return recorded.entry;
    }
    if (recorded.fresh && !FormatOrders<dna3::ReadWrite>{&fragment}.formatTags().remove(recorded.entry, 1u)) {
        std::fprintf(stderr,
                     "recordFormatOrder: the entry of format %u could not be taken back out after its names refused\n",
                     static_cast<unsigned>(format));
    }
    return n2io::kInvalidSlot;
}

bool recordFormatOrderNames(dna3::Fragment& fragment,
                            Format format,
                            n2io::ObjectType objectType,
                            av::ConstArrayView<av::ConstArrayView<char>> slotNames) {
    const dna3::Fragment& cfrag = fragment;
    const auto entry = entryOf(FormatOrders<dna3::ReadOnly>{&cfrag}, format, objectType);
    return entry != n2io::kInvalidSlot && recordSlotNames(fragment, entry, slotNames);
}

n2io::LengthType recordFormatOrder(dna3::Fragment& fragment,
                                   Format format,
                                   n2io::ObjectType objectType,
                                   const PidVec& ordered,
                                   const pma::Vector<impl::String>& slotNames) {
    auto views = impl::makeVec<av::ConstArrayView<char>>(pma::PolyAllocator<char>{slotNames.get_allocator()});
    views.reserve(slotNames.size());
    for (std::size_t k = 0; k < slotNames.size(); ++k) {
        views.push_back(av::ConstArrayView<char>{slotNames[k].data(), slotNames[k].size()});
    }
    return recordFormatOrder(fragment, format, objectType, ordered, views);
}

void eraseNullFormatOrderSlots(dna3::Fragment& fragment,
                               Format format,
                               n2io::ObjectType objectType,
                               const pma::PolyAllocator<char>& alloc) {
    const dna3::Fragment& cfrag = fragment;
    const FormatOrders<dna3::ReadOnly> cview{&cfrag};
    const auto entry = entryOf(cview, format, objectType);
    if (entry == n2io::kInvalidSlot || entry >= cview.orders().length()) {
        return;
    }
    n2io::LengthType kept = 0;
    {
        const auto row = cview.orders()[entry];
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            kept += (row[k] == n2io::PersistentId{}) ? 0u : 1u;
        }
        if (kept == row.length()) {
            return;
        }
    }
    FormatOrders<dna3::ReadWrite> view{&fragment};
    if (!view.orders()) {
        return;
    }
    N2IO_IGNORE_USELESS_CAST_PUSH
    auto keptNames = impl::makeVec<impl::String>(alloc);
    bool anyName = false;
    {
        const auto names = cview.slotNames();
        const auto row = cview.orders()[entry];
        const auto nameRow = entryAt(names, entry, n2io::Buffer<n2io::Buffer<const char>>{});
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            if (row[k] == n2io::PersistentId{}) {
                continue;
            }
            const auto nm = entryAt(nameRow, k, n2io::Buffer<const char>{});
            N2IO_IGNORE_USELESS_CAST_PUSH
            keptNames.push_back(impl::makeString(nm.data(), static_cast<std::size_t>(nm.length()), alloc));
            N2IO_IGNORE_USELESS_CAST_POP
            anyName = anyName || nm.length() != 0u;
        }
    }
    {
        auto row = view.orders()[entry];
        n2io::LengthType w = 0;
        for (n2io::LengthType k = 0; k < row.length(); ++k) {
            const n2io::PersistentId pid = row[k];
            if (pid == n2io::PersistentId{}) {
                continue;
            }
            row[w] = pid;
            ++w;
        }
        row.resize(w);
    }
    if (entry >= cview.slotNames().length() || cview.slotNames()[entry].length() == 0u) {
        return;
    }
    if (!anyName) {
        view.slotNames()[entry].resize(0u);
        return;
    }
    if (!view.slotNames()[entry].resize(static_cast<n2io::LengthType>(keptNames.size()))) {
        return;
    }
    for (std::size_t k = 0; k < keptNames.size(); ++k) {
        if (!writeString(view.slotNames()[entry][static_cast<std::uint32_t>(k)],
                         av::ConstArrayView<char>{keptNames[k].data(), keptNames[k].size()})) {
            return;
        }
    }
    N2IO_IGNORE_USELESS_CAST_POP
}

bool tryReadFormatOrder(const dna3::Fragment& fragment, Format format, n2io::ObjectType objectType, PidVec& out) {
    out.clear();
    const FormatOrders<dna3::ReadOnly> view{&fragment};
    const auto entry = entryOf(view, format, objectType);
    const auto orders = view.orders();
    if (entry == n2io::kInvalidSlot || entry >= orders.length()) {
        return false;
    }
    const auto row = orders[entry];
    N2IO_IGNORE_USELESS_CAST_PUSH
    out.reserve(static_cast<std::size_t>(row.length()));
    N2IO_IGNORE_USELESS_CAST_POP
    for (std::uint32_t k = 0; k < row.length(); ++k) {
        out.push_back(row[k]);
    }
    return true;
}

pma::Vector<LODDomainEntry> inRecordOrder(const pma::Vector<LODDomainEntry>& stored,
                                          const PidVec& recorded,
                                          const pma::PolyAllocator<char>& alloc) {
    const std::uint32_t kNone = 0xFFFFFFFFu;
    auto firstOf = impl::makeHashed<impl::PidIndexMap>(alloc);
    pma::Vector<std::uint32_t> nextOf(stored.size(), kNone, alloc);
    for (std::size_t i = stored.size(); i-- > 0u;) {
        const auto first = firstOf.find(stored[i].pid);
        if (first == firstOf.end()) {
            const std::uint32_t index = static_cast<std::uint32_t>(i);
            firstOf.emplace(stored[i].pid, index);
        } else {
            nextOf[i] = first->second;
            first->second = static_cast<std::uint32_t>(i);
        }
    }
    pma::Vector<std::uint8_t> taken(stored.size(), std::uint8_t{0}, alloc);
    auto ordered = impl::makeVec<LODDomainEntry>(alloc);
    ordered.reserve(stored.size());
    for (std::size_t r = 0; r < recorded.size(); ++r) {
        const auto first = firstOf.find(recorded[r]);
        if (first == firstOf.end() || first->second == kNone) {
            continue;
        }
        const std::uint32_t i = first->second;
        first->second = nextOf[i];
        taken[i] = 1u;
        ordered.push_back(stored[i]);
    }
    for (std::size_t i = 0; i < stored.size(); ++i) {
        if (taken[i] == 0u) {
            ordered.push_back(stored[i]);
        }
    }
    return ordered;
}

bool tryReadFormatOrderNames(const dna3::Fragment& fragment,
                             Format format,
                             n2io::ObjectType objectType,
                             pma::Vector<impl::String>& out,
                             const pma::PolyAllocator<char>& alloc) {
    out.clear();
    const FormatOrders<dna3::ReadOnly> view{&fragment};
    const auto entry = entryOf(view, format, objectType);
    if (entry == n2io::kInvalidSlot) {
        return false;
    }
    const auto names = view.slotNames();
    if (entry < names.length()) {
        const auto row = names[entry];
        for (std::uint32_t k = 0; k < row.length(); ++k) {
            const auto nm = row[k];
            N2IO_IGNORE_USELESS_CAST_PUSH
            out.push_back(impl::makeString(nm.data(), static_cast<std::size_t>(nm.length()), alloc));
            N2IO_IGNORE_USELESS_CAST_POP
        }
    }
    return true;
}

bool recordFormatName(dna3::Fragment& fragment, Format format, n2io::PersistentId pid, const impl::String& name) {
    const dna3::Fragment& cfrag = fragment;
    const FormatNames<dna3::ReadOnly> cview{&cfrag};
    auto entry = entryOf(cview.objectIds(), cview.formatTags(), format, pid);
    const bool found = entry != n2io::kInvalidSlot;
    FormatNames<dna3::ReadWrite> view{&fragment};
    if (!found) {
        entry = blockEnd(cview.formatTags(), format);
        auto pids = view.objectIds();
        if (!pids || !pids.insert(entry, 1u)) {
            return false;
        }
        view.objectIds()[entry] = pid;
        view.formatTags()[entry] = format;
    }
    if (!writeString(view.names()[entry], av::ConstArrayView<char>{name.data(), name.size()})) {
        // A fresh entry is taken back out: a pid mapped to an empty spelling
        // would export the object nameless.
        if (!found && !view.objectIds().remove(entry, 1u)) {
            std::fprintf(stderr,
                         "recordFormatName: the entry of ordinal %u could not be taken back out after its spelling refused\n",
                         pid.ordinal());
        }
        return false;
    }
    return true;
}

pma::UnorderedMap<n2io::PersistentId, impl::String> readFormatNames(const dna3::Fragment& fragment,
                                                                    Format format,
                                                                    const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, impl::String>>(alloc);
    const FormatNames<dna3::ReadOnly> view{&fragment};
    const auto tags = view.formatTags();
    const auto pids = view.objectIds();
    const auto names = view.names();
    auto n = tags.length() < pids.length() ? tags.length() : pids.length();
    n = n < names.length() ? n : names.length();
    for (std::uint32_t i = 0; i < n; ++i) {
        if (tags[i] != format) {
            continue;
        }
        const auto nm = names[i];
        N2IO_IGNORE_USELESS_CAST_PUSH
        const auto name = impl::makeString(nm.data(), static_cast<std::size_t>(nm.length()), alloc);
        const auto held = out.find(pids[i]);
        if (held == out.end()) {
            out.emplace(pids[i], name);
        } else {
            held->second = name;
        }
        N2IO_IGNORE_USELESS_CAST_POP
    }
    return out;
}

bool recordFormatLODSet(dna3::Fragment& fragment, Format format, n2io::PersistentId pid, const pma::Vector<n2io::UnitId>& lods) {
    const dna3::Fragment& cfrag = fragment;
    const FormatLODSets<dna3::ReadOnly> cview{&cfrag};
    auto entry = entryOf(cview.objectIds(), cview.formatTags(), format, pid);
    const bool found = entry != n2io::kInvalidSlot;
    FormatLODSets<dna3::ReadWrite> view{&fragment};
    if (!found) {
        entry = blockEnd(cview.formatTags(), format);
        auto pids = view.objectIds();
        if (!pids || !pids.insert(entry, 1u)) {
            return false;
        }
        view.objectIds()[entry] = pid;
        view.formatTags()[entry] = format;
    }
    if (!view.lodSets()[entry].resize(lods.size())) {
        // A fresh entry is taken back out, so a refusal leaves the unit as
        // it was (a pid mapped to an empty set would export the object at
        // no LOD).
        if (!found && !view.objectIds().remove(entry, 1u)) {
            std::fprintf(stderr,
                         "recordFormatLODSet: the entry of ordinal %u could not be taken back out after its set refused; "
                         "the unit holds it with an empty set\n",
                         pid.ordinal());
        }
        return false;
    }
    auto set = view.lodSets()[entry];
    for (std::size_t k = 0; k < lods.size(); ++k) {
        set[static_cast<std::uint32_t>(k)] = lods[k];
    }
    return true;
}

bool eraseFormatLODSet(dna3::Fragment& fragment, Format format, n2io::PersistentId pid) {
    const dna3::Fragment& cfrag = fragment;
    const FormatLODSets<dna3::ReadOnly> cview{&cfrag};
    const auto entry = entryOf(cview.objectIds(), cview.formatTags(), format, pid);
    if (entry == n2io::kInvalidSlot) {
        return true;
    }
    FormatLODSets<dna3::ReadWrite> view{&fragment};
    return view.objectIds().remove(entry, 1u);
}

bool recordFormatLODSet(dna3::Fragment& fragment, Format format, const pma::Vector<FormatLODSet>& entries) {
    const pma::PolyAllocator<char> alloc{entries.get_allocator()};
    auto named = impl::makeHashed<impl::PidIndexMap>(alloc);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::uint32_t index = static_cast<std::uint32_t>(i);
        if (!named.emplace(entries[i].pid, index).second) {
            std::fprintf(stderr,
                         "recordFormatLODSet: format %u's LOD sets name ordinal %u twice; nothing is written\n",
                         static_cast<unsigned>(format),
                         entries[i].pid.ordinal());
            return false;
        }
    }
    const auto before = readLODSets(fragment, alloc);
    LODSetTable after{impl::makeVec<Format>(alloc), impl::makeVec<FormatLODSet>(alloc)};
    after.formats.reserve(before.sets.size() + entries.size());
    after.sets.reserve(before.sets.size() + entries.size());
    for (std::size_t i = 0; i < before.sets.size(); ++i) {
        if (before.formats[i] < format) {
            after.formats.push_back(before.formats[i]);
            after.sets.push_back(before.sets[i]);
        }
    }
    after.formats.insert(after.formats.end(), entries.size(), format);
    after.sets.insert(after.sets.end(), entries.begin(), entries.end());
    for (std::size_t i = 0; i < before.sets.size(); ++i) {
        if (before.formats[i] > format) {
            after.formats.push_back(before.formats[i]);
            after.sets.push_back(before.sets[i]);
        }
    }
    if (writeLODSets(fragment, after)) {
        return true;
    }
    // A refused set takes the unit back to what it was: a half-written
    // table pairs stale pids with other entries' sets.
    if (!writeLODSets(fragment, before)) {
        std::fprintf(stderr,
                     "recordFormatLODSet: format %u's LOD sets could not be taken back after a set refused; the unit is "
                     "partially written\n",
                     static_cast<unsigned>(format));
    }
    return false;
}

pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>> readFormatLODSets(const dna3::Fragment& fragment,
                                                                                   Format format,
                                                                                   const pma::PolyAllocator<char>& alloc) {
    auto out = impl::makeHashed<pma::UnorderedMap<n2io::PersistentId, pma::Vector<n2io::UnitId>>>(alloc);
    const FormatLODSets<dna3::ReadOnly> view{&fragment};
    const auto tags = view.formatTags();
    const auto pids = view.objectIds();
    const auto sets = view.lodSets();
    auto n = tags.length() < pids.length() ? tags.length() : pids.length();
    n = n < sets.length() ? n : sets.length();
    for (std::uint32_t i = 0; i < n; ++i) {
        if (tags[i] != format) {
            continue;
        }
        const auto row = sets[i];
        auto set = impl::makeVec<n2io::UnitId>(alloc);
        N2IO_IGNORE_USELESS_CAST_PUSH
        set.reserve(static_cast<std::size_t>(row.length()));
        N2IO_IGNORE_USELESS_CAST_POP
        for (std::uint32_t k = 0; k < row.length(); ++k) {
            set.push_back(row[k]);
        }
        out[pids[i]] = set;
    }
    return out;
}

}  // namespace dna3tools
