// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/GUIToRaw.h"
#include "dna3tools/ReportAccess.h"

#include "dna3tools/Activity.h"
#include "dna3tools/FormatOrder.h"
#include "dna3tools/ReaderCompareCommon.h"

#include <dna3tools/Report.h>

#include <dna3algo/Objects.h>

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Views.h>
#include <dna3/types/Objects.h>
#include <dna3/views/GUIToRawMappings.h>
#include <dna3/views/GUIs.h>

#include <n2io/Buffer.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

namespace {

using detail::sameBits;

void appendEntriesOf(const dna3::Fragment& fragment, std::uint32_t unit, n2io::PersistentId mapping, GUIToRawEntries& out) {
    const auto entries = fragment.guiToRawMappings(unit).mappings();
    for (n2io::LengthType i = 0; i < entries.length(); ++i) {
        const dna3::GUIToRawMapping entry = entries[i];
        if (entry.guiId == mapping) {
            out.push_back(entry);
        }
    }
}

// Entry `i`'s band as the evaluators read it.
dna3::GUIToRawMapping bandAt(const LegacyGUIToRawList& list, std::size_t i) {
    dna3::GUIToRawMapping band{};
    setBand(&band, list.froms[i], list.tos[i]);
    return band;
}

bool sameAt(const LegacyGUIToRawList& a, std::size_t i, const LegacyGUIToRawList& b, std::size_t j) {
    const dna3::GUIToRawMapping bandA = bandAt(a, i);
    const dna3::GUIToRawMapping bandB = bandAt(b, j);
    return a.inputs[i] == b.inputs[j] && a.outputs[i] == b.outputs[j] && sameBits(bandA.fromValue, bandB.fromValue) &&
           sameBits(bandA.toValue, bandB.toValue) && sameBits(a.slopes[i], b.slopes[j]) && sameBits(a.cuts[i], b.cuts[j]);
}

}  // namespace

GUIToRawEntries guiToRawEntriesOf(const dna3::Fragment& fragment,
                                  n2io::PersistentId mapping,
                                  const pma::PolyAllocator<char>& alloc) {
    auto out = makeVec<dna3::GUIToRawMapping>(alloc);
    ChunkLODs{fragment, dna3::units::guiToRawMapping, alloc}.visitChunks([&](n2io::UnitId chunk) {
        appendEntriesOf(fragment, chunk, mapping, out);
        return true;
    });
    return out;
}

GUIToRawEntries numberedGUIToRawEntriesOf(const dna3::Fragment& fragment,
                                          n2io::PersistentId mapping,
                                          const PidIndexMap& unnumbered,
                                          const pma::PolyAllocator<char>& alloc) {
    auto out = guiToRawEntriesOf(fragment, mapping, alloc);
    out.erase(
        std::remove_if(out.begin(),
                       out.end(),
                       [&unnumbered](const dna3::GUIToRawMapping& entry) { return namesUnnumberedControl(entry, unnumbered); }),
        out.end());
    return out;
}

bool sameGUIToRawEntries(const GUIToRawEntries& a, const GUIToRawEntries& b, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    if (a.size() != b.size()) {
        return false;
    }
    // The GUI and the raw controls take indices in the order the two lists
    // first name them, an input and an output space as the legacy lists
    // hold, each shared by both lists; a list naming more controls of one
    // kind than a legacy index spans matches nothing.
    using IndexMap = pma::UnorderedMap<n2io::PersistentId, std::uint16_t>;
    auto inputOf = makeHashed<IndexMap>(alloc);
    auto outputOf = makeHashed<IndexMap>(alloc);
    bool spanned = true;
    const auto index = [&spanned](IndexMap& indexOf, const n2io::PersistentId& id) {
        const std::uint16_t next = static_cast<std::uint16_t>(indexOf.size());
        const auto at = indexOf.emplace(id, next);
        spanned = spanned && indexOf.size() <= 0x10000u;
        return at.first->second;
    };
    const auto listOf = [&index, &inputOf, &outputOf, &alloc](const GUIToRawEntries& entries) {
        LegacyGUIToRawList list{alloc};
        for (const dna3::GUIToRawMapping& entry : entries) {
            const std::uint16_t input = index(inputOf, entry.guiControlId);
            list.add(input, index(outputOf, entry.rawControlId), entry.fromValue, entry.toValue, entry.slope, entry.cut);
        }
        return list;
    };
    const auto listA = listOf(a);
    const auto listB = listOf(b);
    if (!spanned) {
        return false;
    }
    const auto verdict = compareLegacyGUIToRawLists(listA, listB, alloc);
    return verdict == GUIToRawListVerdict::Same || verdict == GUIToRawListVerdict::Reordered;
    N2IO_IGNORE_USELESS_CAST_POP
}

bool stateGUIToRawEntries(dna3::Fragment& fragment,
                          n2io::PersistentId mapping,
                          const GUIToRawEntries& stated,
                          const PidIndexMap& unnumbered,
                          const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const dna3::Fragment& cfrag = fragment;
    const auto replaced = [mapping, &unnumbered](const dna3::GUIToRawMapping& entry) {
        return entry.guiId == mapping && !namesUnnumberedControl(entry, unnumbered);
    };
    const bool removed = ChunkLODs{cfrag, dna3::units::guiToRawMapping, alloc}.visitChunks([&](n2io::UnitId unit) {
        const auto stored = cfrag.guiToRawMappings(unit).mappings();
        n2io::LengthType kept = 0;
        for (n2io::LengthType i = 0; i < stored.length(); ++i) {
            kept += replaced(stored[i]) ? 0u : 1u;
        }
        if (kept == stored.length()) {
            return true;
        }
        auto entries = fragment.guiToRawMappings(unit).mappings();
        n2io::LengthType next = 0;
        for (n2io::LengthType i = 0; i < entries.length(); ++i) {
            const dna3::GUIToRawMapping entry = entries[i];
            if (!replaced(entry)) {
                entries[next++] = entry;
            }
        }
        return entries.resize(kept);
    });
    if (!removed) {
        return false;
    }
    if (stated.empty()) {
        return true;
    }
    const auto at = dna3algo::objectSlot(cfrag, statedControlOf(stated[0]));
    const std::uint32_t unit = at.slot == n2io::kInvalidSlot ? 0u : static_cast<std::uint32_t>(at.unit);
    auto entries = fragment.guiToRawMappings(unit).mappings();
    const n2io::LengthType first = entries.length();
    if (!entries.resize(first + static_cast<n2io::LengthType>(stated.size()))) {
        return false;
    }
    for (std::size_t i = 0; i < stated.size(); ++i) {
        dna3::GUIToRawMapping entry = stated[i];
        entry.guiId = mapping;
        entries[first + static_cast<n2io::LengthType>(i)] = entry;
    }
    return true;
    N2IO_IGNORE_USELESS_CAST_POP
}

n2io::PersistentId legacyGUIToRawMappingOf(const dna3::Fragment& fragment, Format format, const pma::PolyAllocator<char>& alloc) {
    const auto ids = fragment.guis().ids();
    if (ids.length() == 0u) {
        return n2io::PersistentId{};
    }
    const auto recorded = readFormatOrder(fragment, format, dna3::objects::GUI, alloc);
    return !recorded.empty() && ids.slot(recorded[0]) != n2io::kInvalidSlot ? recorded[0] : ids[0];
}

namespace {

bool isWrittenGUIToRawEntry(const ExportChoices& choices,
                            const dna3::Fragment& fragment,
                            n2io::UnitKey unit,
                            n2io::LengthType slot,
                            av::ConstArrayView<char>) {
    if (choices.writtenGUI == n2io::PersistentId{}) {
        return false;
    }
    const auto entries = fragment.guiToRawMappings(unit.id).mappings();
    return slot < entries.length() && entries[slot].guiId == choices.writtenGUI;
}

}  // namespace

const Restored kGUIToRawEntryRestored{nullptr, 0u, isWrittenGUIToRawEntry};

LegacyGUIToRawList legacyGUIToRawListOf(const dna3::Fragment& fragment,
                                        Format format,
                                        const pma::PolyAllocator<char>& alloc,
                                        DroppedIndices* unnumbered) {
    LegacyGUIToRawList list{alloc};
    const n2io::PersistentId mapping = legacyGUIToRawMappingOf(fragment, format, alloc);
    if (mapping == n2io::PersistentId{}) {
        return list;
    }
    const auto entries = guiToRawEntriesOf(fragment, mapping, alloc);
    const auto guiIndex = pidToFormatIdx(guiControlOrderOf(fragment, format, alloc), alloc);
    const auto rawIndex = pidToFormatIdx(rawControlOrderOf(fragment, format, alloc), alloc);
    for (std::size_t e = 0; e < entries.size(); ++e) {
        const dna3::GUIToRawMapping& entry = entries[e];
        const auto gui = guiIndex.find(entry.guiControlId);
        const auto raw = rawIndex.find(entry.rawControlId);
        if (gui == guiIndex.end() || raw == rawIndex.end()) {
            if (unnumbered != nullptr) {
                unnumbered->add(e);
            }
            continue;
        }
        list.add(gui->second, raw->second, entry.fromValue, entry.toValue, entry.slope, entry.cut);
    }
    return list;
}

LegacyGUIToRawList exportedGUIToRawListOf(const dna3::Fragment& fragment,
                                          Format format,
                                          Report& report,
                                          const pma::PolyAllocator<char>& alloc) {
    DroppedIndices unnumbered;
    auto list = legacyGUIToRawListOf(fragment, format, alloc, &unnumbered);
    reportUnresolvedMembers(report, "guiToRawMapping", "entries", unnumbered, "", Report::Code::ReferencesNameNoExportedObject);
    return list;
}

namespace {

// Per position, the lowest input index of its component: the positions
// joined through a shared input or output index.
pma::Vector<std::uint16_t> componentsOf(const LegacyGUIToRawList& list, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::size_t numEntries = list.size();
    pma::Vector<std::uint32_t> parent{numEntries, std::uint32_t{0}, alloc};
    for (std::size_t i = 0; i < numEntries; ++i) {
        parent[i] = static_cast<std::uint32_t>(i);
    }
    const auto rootOf = [&parent](std::uint32_t i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    auto firstOfInput = makeHashed<KeyIndexMap>(alloc);
    auto firstOfOutput = makeHashed<KeyIndexMap>(alloc);
    for (std::size_t i = 0; i < numEntries; ++i) {
        const auto position = static_cast<std::uint32_t>(i);
        const auto input = firstOfInput.emplace(list.inputs[i], position);
        const auto output = firstOfOutput.emplace(list.outputs[i], position);
        parent[rootOf(position)] = rootOf(input.first->second);
        parent[rootOf(position)] = rootOf(output.first->second);
    }
    pma::Vector<std::uint16_t> lowest{numEntries, std::uint16_t{0xFFFFu}, alloc};
    for (std::size_t i = 0; i < numEntries; ++i) {
        const std::uint32_t root = rootOf(static_cast<std::uint32_t>(i));
        lowest[root] = list.inputs[i] < lowest[root] ? list.inputs[i] : lowest[root];
    }
    pma::Vector<std::uint16_t> components{numEntries, std::uint16_t{0}, alloc};
    for (std::size_t i = 0; i < numEntries; ++i) {
        components[i] = lowest[rootOf(static_cast<std::uint32_t>(i))];
    }
    return components;
    N2IO_IGNORE_USELESS_CAST_POP
}

// The positions of `list`, each component's together in list order: the
// order two lists that compare Same or Reordered match their entries by.
pma::Vector<std::uint32_t> componentOrderOf(const LegacyGUIToRawList& list, const pma::PolyAllocator<char>& alloc) {
    const auto components = componentsOf(list, alloc);
    return orderByKey(list.size(), [&components](std::uint32_t i) { return components[i]; }, alloc);
}

// Whether position `i` continues the run of the position before it.
bool continuesRun(const LegacyGUIToRawList& list, std::size_t i) {
    return i != 0u && list.inputs[i] == list.inputs[i - 1u] && list.outputs[i] == list.outputs[i - 1u];
}

}  // namespace

LegacyGUIToRawList groupedByComponent(const LegacyGUIToRawList& list, const pma::PolyAllocator<char>& alloc) {
    LegacyGUIToRawList grouped{alloc};
    for (const std::uint32_t i : componentOrderOf(list, alloc)) {
        grouped.add(list.inputs[i], list.outputs[i], list.froms[i], list.tos[i], list.slopes[i], list.cuts[i]);
    }
    return grouped;
}

GUIToRawListVerdict compareLegacyGUIToRawLists(const LegacyGUIToRawList& a,
                                               const LegacyGUIToRawList& b,
                                               const pma::PolyAllocator<char>& alloc) {
    if (a.size() != b.size()) {
        return GUIToRawListVerdict::Different;
    }
    bool inPlace = true;
    for (std::size_t i = 0; i < a.size() && inPlace; ++i) {
        inPlace = sameAt(a, i, b, i);
    }
    if (inPlace) {
        return GUIToRawListVerdict::Same;
    }
    const auto orderA = componentOrderOf(a, alloc);
    const auto orderB = componentOrderOf(b, alloc);
    bool regrouped = false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!sameAt(a, orderA[i], b, orderB[i])) {
            return GUIToRawListVerdict::Different;
        }
        regrouped = regrouped || continuesRun(a, orderA[i]) != continuesRun(b, orderB[i]);
    }
    return regrouped ? GUIToRawListVerdict::Regrouped : GUIToRawListVerdict::Reordered;
}

std::size_t numBandsReversedApart(const LegacyGUIToRawList& a,
                                  const LegacyGUIToRawList& b,
                                  const pma::PolyAllocator<char>& alloc) {
    const auto orderA = componentOrderOf(a, alloc);
    const auto orderB = componentOrderOf(b, alloc);
    std::size_t numReversed = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        dna3::GUIToRawMapping band{};
        const bool reversedInA = setBand(&band, a.froms[orderA[i]], a.tos[orderA[i]]);
        const bool reversedInB = setBand(&band, b.froms[orderB[i]], b.tos[orderB[i]]);
        numReversed += (reversedInA && !reversedInB) ? 1u : 0u;
    }
    return numReversed;
}

bool guiToRawRunsDiffer(const LegacyGUIToRawList& a, const LegacyGUIToRawList& b, const pma::PolyAllocator<char>& alloc) {
    const auto runsOf = [&alloc](const LegacyGUIToRawList& list) {
        auto runs = makeHashed<KeyIndexMap>(alloc);
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (!continuesRun(list, i)) {
                const std::uint64_t run = (static_cast<std::uint64_t>(list.inputs[i]) << 16) | list.outputs[i];
                ++runs[run];
            }
        }
        return runs;
    };
    const auto runsA = runsOf(a);
    const auto runsB = runsOf(b);
    for (const auto& pair : runsA) {
        const auto other = runsB.find(pair.first);
        if (other != runsB.end() && other->second != pair.second) {
            return true;
        }
    }
    return false;
}

bool reportGUIToRawOrder(Report& report,
                         const char* format,
                         const LegacyGUIToRawList& stated,
                         const LegacyGUIToRawList& exported,
                         const pma::PolyAllocator<char>& alloc) {
    if (guiToRawRunsDiffer(stated, exported, alloc)) {
        return false;
    }
    if (compareLegacyGUIToRawLists(stated, exported, alloc) != GUIToRawListVerdict::Reordered) {
        return true;
    }
    std::size_t displaced = 0;
    for (std::size_t i = 0; i < stated.size(); ++i) {
        displaced += sameAt(stated, i, exported, i) ? 0u : 1u;
    }
    char note[288];
    std::snprintf(note,
                  sizeof(note),
                  "GUI-to-raw: the %zu entries are stored per LOD unit, which keeps no order across units; a %s export "
                  "lists them unit by unit, coarsest first, %zu at another position than the file states (the entries "
                  "of the controls one mapping joins keep their order)",
                  stated.size(),
                  format,
                  displaced);
    addNote(report, Report::Code::GUIToRawOrderAcrossUnits, note);
    return true;
}

}  // namespace impl
}  // namespace dna3tools
