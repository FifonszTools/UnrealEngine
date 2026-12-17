// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// GUI-to-raw mapping entries between the legacy list and the per-LOD units.
//
// A legacy format states one mapping as ONE ordered list; the fragment
// stores its entries per LOD unit, each in the unit of the two controls it
// names, and no order across units. The legacy evaluators read three
// things off the list's order, and a round trip keeps exactly those: the
// order of the entries of one raw control (the sum they form), the order
// of the entries of one GUI control (the reverse mapping solves the first
// valid one), and which consecutive entries of one (GUI, raw) pair form a
// run (a run is one interval group: its first interval holding the input
// fires and the rest is skipped). A GUI control and every raw control it
// drives share a unit, so the entries of one COMPONENT - the controls
// joined through the entries naming them - sit in one unit in list order;
// how the components' entries interleave along the legacy list is not
// kept.

#include "dna3tools/Containers.h"
#include "dna3tools/DNAConversion.h"
#include "dna3tools/Ids.h"
#include "dna3tools/OutputStream.h"

#include <dna3tools/Format.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>
#include <dna3/views/GUIToRawMappings.h>

#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <pma/PolyAllocator.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace impl {

using GUIToRawEntries = pma::Vector<dna3::GUIToRawMapping>;

// The control whose unit states a list: the entry's raw control, its GUI
// control where it names no raw control.
inline n2io::PersistentId statedControlOf(const dna3::GUIToRawMapping& entry) {
    return isNull(entry.rawControlId) ? entry.guiControlId : entry.rawControlId;
}

// The positions [0, numEntries) ordered by `key(i)`, the positions of one key
// in list order: two lists holding the same entries per key in the same
// order, the keys' runs interleaved in any way, read equal position by
// position through their orders.
template<class KeyFn>
pma::Vector<std::uint32_t> orderByKey(std::size_t numEntries, KeyFn key, const pma::PolyAllocator<char>& alloc) {
    N2IO_IGNORE_USELESS_CAST_PUSH
    auto order = makeVec<std::uint32_t>(alloc);
    order.reserve(numEntries);
    for (std::size_t i = 0; i < numEntries; ++i) {
        order.push_back(static_cast<std::uint32_t>(i));
    }
    std::stable_sort(order.begin(), order.end(), [&key](std::uint32_t a, std::uint32_t b) { return key(a) < key(b); });
    return order;
    N2IO_IGNORE_USELESS_CAST_POP
}

// The entries of the mapping `mapping` in the order both legacy exports
// list them: the chunks in ChunkLODs::visitChunks's order, each chunk's in
// stored order.
GUIToRawEntries guiToRawEntriesOf(const dna3::Fragment& fragment,
                                  n2io::PersistentId mapping,
                                  const pma::PolyAllocator<char>& alloc);

// Whether `entry` names a control of `unnumbered` (unnumberedObjects): an
// entry the importing format's list does not hold.
inline bool namesUnnumberedControl(const dna3::GUIToRawMapping& entry, const PidIndexMap& unnumbered) {
    return unnumbered.count(entry.guiControlId) != 0u || unnumbered.count(entry.rawControlId) != 0u;
}

// guiToRawEntriesOf's entries but those naming a control of `unnumbered`:
// the list an import of the format compares its own against.
GUIToRawEntries numberedGUIToRawEntriesOf(const dna3::Fragment& fragment,
                                          n2io::PersistentId mapping,
                                          const PidIndexMap& unnumbered,
                                          const pma::PolyAllocator<char>& alloc);

// Whether the two lists hold the same entries (controls and the four
// values by their bits; `guiId` is not compared), each component's in
// the same order and forming the same runs.
bool sameGUIToRawEntries(const GUIToRawEntries& a, const GUIToRawEntries& b, const pma::PolyAllocator<char>& alloc);

// Replaces the entries of `mapping` at the chunks guiToRawEntriesOf reads
// with `stated`, in order, in ONE unit
// (the one holding the first entry's stated control, unit 0 where none
// does): the list as its format states it, for the placement-convergence
// pass to distribute. The pass keeps the order it reads, so each unit ends
// holding the mapping's entries in the order of the format that stated
// them last - a merge of two formats listing them alike stores the same
// order whichever was imported first. An entry naming a control of
// `unnumbered` stays where it is. False when an edit refuses, the
// mapping's entries then partly removed: the caller restores the fragment.
bool stateGUIToRawEntries(dna3::Fragment& fragment,
                          n2io::PersistentId mapping,
                          const GUIToRawEntries& stated,
                          const PidIndexMap& unnumbered,
                          const pma::PolyAllocator<char>& alloc);

// One mapping as a legacy format lists it: parallel columns, one position
// per entry. A legacy DNA's animated map entries, the same conditional table,
// take the same columns.
struct LegacyGUIToRawList {
    pma::Vector<std::uint16_t> inputs;
    pma::Vector<std::uint16_t> outputs;
    pma::Vector<float> froms;
    pma::Vector<float> tos;
    pma::Vector<float> slopes;
    pma::Vector<float> cuts;

    explicit LegacyGUIToRawList(const pma::PolyAllocator<char>& alloc) :
        inputs{alloc},
        outputs{alloc},
        froms{alloc},
        tos{alloc},
        slopes{alloc},
        cuts{alloc} {
    }

    void add(std::uint16_t input, std::uint16_t output, float from, float to, float slope, float cut) {
        inputs.push_back(input);
        outputs.push_back(output);
        froms.push_back(from);
        tos.push_back(to);
        slopes.push_back(slope);
        cuts.push_back(cut);
    }

    std::size_t size() const {
        return inputs.size();
    }
};

// The list a legacy DNA reader states; a column shorter than the input
// indices reads 0 past its end, as the import reads it.
template<class TReader>
LegacyGUIToRawList dnaGUIToRawList(const TReader& reader, const pma::PolyAllocator<char>& alloc) {
    LegacyGUIToRawList list{alloc};
    const auto inputs = reader.getGUIToRawInputIndices();
    const auto outputs = reader.getGUIToRawOutputIndices();
    const auto froms = reader.getGUIToRawFromValues();
    const auto tos = reader.getGUIToRawToValues();
    const auto slopes = reader.getGUIToRawSlopeValues();
    const auto cuts = reader.getGUIToRawCutValues();
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        list.add(inputs[k],
                 k < outputs.size() ? outputs[k] : std::uint16_t{0},
                 k < froms.size() ? froms[k] : 0.0f,
                 k < tos.size() ? tos[k] : 0.0f,
                 k < slopes.size() ? slopes[k] : 0.0f,
                 k < cuts.size() ? cuts[k] : 0.0f);
    }
    return list;
}

// The list an RDF reader states.
template<class TReader>
LegacyGUIToRawList rdfGUIToRawList(const TReader& reader, const pma::PolyAllocator<char>& alloc) {
    LegacyGUIToRawList list{alloc};
    const std::uint16_t numMappings = reader.getGUIToRawCount();
    for (std::uint16_t i = 0; i < numMappings; ++i) {
        list.add(reader.getGUIToRawInputIndex(i),
                 reader.getGUIToRawOutputIndex(i),
                 reader.getGUIToRawFromValue(i),
                 reader.getGUIToRawToValue(i),
                 reader.getGUIToRawSlopeValue(i),
                 reader.getGUIToRawCutValue(i));
    }
    return list;
}

// `list` with each component's entries together, the components by their
// lowest input index and each one's entries in list order: the one order
// two lists that compare Reordered share.
LegacyGUIToRawList groupedByComponent(const LegacyGUIToRawList& list, const pma::PolyAllocator<char>& alloc);

template<class TWriter>
void setDNAGUIToRawList(TWriter& writer, const LegacyGUIToRawList& list) {
    const auto length = static_cast<std::uint16_t>(list.size());
    writer.setGUIToRawInputIndices(list.inputs.data(), length);
    writer.setGUIToRawOutputIndices(list.outputs.data(), length);
    writer.setGUIToRawFromValues(list.froms.data(), length);
    writer.setGUIToRawToValues(list.tos.data(), length);
    writer.setGUIToRawSlopeValues(list.slopes.data(), length);
    writer.setGUIToRawCutValues(list.cuts.data(), length);
}

template<class TWriter>
void setRDFGUIToRawList(TWriter& writer, const LegacyGUIToRawList& list) {
    writer.clearGUIToRaw();
    sizeLegacyTable<std::uint16_t>(list.size(), [&](std::uint16_t last) { writer.setGUIToRawInputIndex(last, 0u); });
    for (std::size_t k = 0; k < list.size(); ++k) {
        const auto i = static_cast<std::uint16_t>(k);
        writer.setGUIToRawInputIndex(i, list.inputs[k]);
        writer.setGUIToRawOutputIndex(i, list.outputs[k]);
        writer.setGUIToRawFromValue(i, list.froms[k]);
        writer.setGUIToRawToValue(i, list.tos[k]);
        writer.setGUIToRawSlopeValue(i, list.slopes[k]);
        writer.setGUIToRawCutValue(i, list.cuts[k]);
    }
}

// The GUI whose mapping the export of `format` writes: the one that format
// recorded, the first where it recorded none; null where the fragment
// holds none.
n2io::PersistentId legacyGUIToRawMappingOf(const dna3::Fragment& fragment, Format format, const pma::PolyAllocator<char>& alloc);

// A guiToRawMappings entry a legacy export writes and its import restores:
// one of the GUI `choices` names, none where it names none.
extern const Restored kGUIToRawEntryRestored;

// The list the export of `format` writes for legacyGUIToRawMappingOf's
// mapping (an empty list where the fragment holds none), indices in the
// format's control orders; an entry naming a control outside them is no
// entry of the list, its position tallied in `unnumbered` where given.
LegacyGUIToRawList legacyGUIToRawListOf(const dna3::Fragment& fragment,
                                        Format format,
                                        const pma::PolyAllocator<char>& alloc,
                                        DroppedIndices* unnumbered = nullptr);

// legacyGUIToRawListOf's list as an export of `format` writes it, the
// entries it leaves out named under one ReferencesNameNoExportedObject
// entry of `report`.
LegacyGUIToRawList exportedGUIToRawListOf(const dna3::Fragment& fragment,
                                          Format format,
                                          Report& report,
                                          const pma::PolyAllocator<char>& alloc);

enum class GUIToRawListVerdict {
    // The same entries at the same positions.
    Same,
    // The same entries, each component's in the same order and forming
    // the same runs, the components interleaved differently: every
    // evaluation agrees.
    Reordered,
    // As Reordered but for the runs: entries of one (GUI, raw) pair
    // consecutive in one list and apart in the other, which evaluate
    // differently where two of their intervals hold the input.
    Regrouped,
    Different
};

// The verdicts' "same entries" compare values by their bits, a band
// stated with from past to as its swap: the entries the evaluators read
// alike, whichever way round each list spells a band.
GUIToRawListVerdict compareLegacyGUIToRawLists(const LegacyGUIToRawList& a,
                                               const LegacyGUIToRawList& b,
                                               const pma::PolyAllocator<char>& alloc);

// Of the entries of two lists that compare Same or Reordered, the number
// whose band `a` states with from past to and `b` with the two swapped.
std::size_t numBandsReversedApart(const LegacyGUIToRawList& a,
                                  const LegacyGUIToRawList& b,
                                  const pma::PolyAllocator<char>& alloc);

// Whether some (input, output) pair both lists hold forms another number
// of runs in one than in the other - judged whatever else the lists
// differ in.
bool guiToRawRunsDiffer(const LegacyGUIToRawList& a, const LegacyGUIToRawList& b, const pma::PolyAllocator<char>& alloc);

// Judges the list an import's fragment exports (`exported`) against the
// one the file states (`stated`): false when their runs differ - the
// per-LOD units joined entries the file keeps apart, which the caller
// refuses; else true, with the one Coverage entry of a Reordered verdict
// recorded (the fragment holds no order across units). `format` names the
// legacy format.
bool reportGUIToRawOrder(Report& report,
                         const char* format,
                         const LegacyGUIToRawList& stated,
                         const LegacyGUIToRawList& exported,
                         const pma::PolyAllocator<char>& alloc);

}  // namespace impl
}  // namespace dna3tools
