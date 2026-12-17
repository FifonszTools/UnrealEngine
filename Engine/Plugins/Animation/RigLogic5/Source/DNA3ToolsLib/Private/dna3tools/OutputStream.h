// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/ReportAccess.h"

#include <dna3tools/Convert.h>
#include <dna3tools/Format.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>
#include <dna3/types/Aliases.h>

#include <pma/MemoryResource.h>
#include <pma/ScopedPtr.h>

#include <trio/streams/MemoryStream.h>
#include <trio/types/Status.h>

#include <arrayview/ArrayView.h>

#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

using Payload = pma::ScopedPtr<trio::MemoryStream>;

// False, reported as the refusal of `function` - an "export" or a
// "conversion", as `call` names it - where the call was handed no output
// stream.
inline bool outputGate(const char* function, const char* call, const dna3::BoundedIOStream* output) {
    if (output == nullptr) {
        std::fprintf(stderr, "%s: no output stream; the %s refuses\n", function, call);
        return false;
    }
    return true;
}

// Writes the whole of `payload`, a stream a legacy writer wrote, into
// `output` at its position. A legacy writer cannot write there itself: it
// opens the stream it is handed, which puts a memory stream's position at
// its start, counts its section offsets from that start and closes the
// stream behind it. False, reported as the refusal of `function`, where
// `output` takes less than the payload.
inline bool writePayload(const char* function, trio::MemoryStream& payload, dna3::BoundedIOStream* output) {
    const std::size_t size = payload.mappedSize();
    if (size == 0u) {
        return true;
    }
    const trio::Result written = output->write(payload.mappedData(), size);
    if (!written || bytesOf(written) != size) {
        std::fprintf(stderr, "%s: the output stream took less than the payload; the export refuses\n", function);
        return false;
    }
    return true;
}

// The export `exporter` through a legacy writer: `write` hands back the
// payload, null where it refuses, and writePayload puts it into `output`.
// False where `output` is null - the one output gate of the call, reported
// under `function` and `call` - and where `write` refuses, as it records;
// an `output` taking less than the payload withdraws what `write` recorded
// into `report`.
template<typename TWrite>
bool exportPayload(const char* function,
                   const char* call,
                   const char* exporter,
                   dna3::BoundedIOStream* output,
                   Report* report,
                   TWrite write) {
    if (!outputGate(function, call, output)) {
        return false;
    }
    const std::size_t recorded = report != nullptr ? report->length() : 0u;
    const Payload payload = write();
    if (!payload) {
        return false;
    }
    if (writePayload(exporter, *payload, output)) {
        return true;
    }
    if (report != nullptr) {
        ReportAccess::withdrawFrom(*report, recorded);
    }
    return false;
}

// What an export decides of the fragment, computed once a walk and read by
// its columns' `restores`: the GUI whose guiToRawMappings entries it
// writes, null where it writes none; the slot of the one mix region set
// the RAF export writes, no other set being its subject; the unit ids,
// from 0, it writes of a LOD-partitioned type it does not write whole;
// whether the target format's import writes the LOD sets the descriptor
// states (statesImportedLODSets).
struct ExportChoices {
    n2io::PersistentId writtenGUI;
    std::uint16_t writtenSet;
    n2io::UnitId writtenUnitIdSpan;
    bool importedLODSets;
};

// The leaf bytes of a record `restores` is handed at most; a longer record
// is handed with a null `bytes` of its length, which a predicate judging
// the bytes counts as differing and one judging the slot alone ignores.
constexpr std::size_t kRestoredRecordCapacity = 256u;

// What the target format's import writes into a column its format does not
// hold, record by record: leaf bytes tiling `record`'s `size`, as many
// tiles as the record holds, none in an empty record, a text exactly the
// one `record` holds; every leaf byte zero, as many as there are, where
// `record` is null - the cell the import writes zero or never writes; or,
// where `restores` is set, whatever it accepts of record `slot` of `unit`
// by its leaf `bytes`, its slot, or both, a record the export carries
// among them.
struct Restored {
    const void* record;
    std::size_t size;
    bool (*restores)(const ExportChoices& choices,
                     const dna3::Fragment& fragment,
                     n2io::UnitKey unit,
                     n2io::LengthType slot,
                     av::ConstArrayView<char> bytes);
};

extern const Restored kNeverWritten;
// A column the export writes nothing of and the target format's import
// restores nothing into: every record of it counts. Its own record, never a
// cell's: no two Restored fold into one.
extern const Restored kUnheld;
// A column an export carries below ExportChoices::writtenUnitIdSpan alone.
extern const Restored kCarriedAtWrittenUnits;
// A column an import writes as ExportChoices::importedLODSets states.
extern const Restored kImportedLODSetsRestored;

// Whether the descriptor states, column for column, the LOD sets an import
// writes of its LOD count (dna3algo::setLODRanges): a scratch fragment
// takes them, through `memRes`.
bool statesImportedLODSets(const dna3::Fragment& fragment, pma::MemoryResource* memRes);

// A column an export lists: with a null `restored` one it carries into its
// format, or whose every value it judges and reports under a code of its
// own where the format drops it; else one it writes nothing of, or of some
// records alone, a record of which UnitsUnheld counts only where `restored`
// does not accept it.
// `path` names a field of the unit, or a field of the elements of a record
// array as "entries.meshId"; a null one, with a null `restored`, lists the
// whole type as one the export writes nothing of. An export lists every
// type FormatSchema declares once, whole or by every column of it; a type
// whose every entry carries a column is carried whole, its units unvisited
// by UnitsUnheld.
struct HeldColumn {
    n2io::UnitType type;
    const char* path;
    const Restored* restored;
};

// The label Format's reflection gives `format`.
template<Format format>
const char* formatLabel() {
    std::uint32_t length = 0u;
    const n2io::EnumEntry* entries = n2io::EnumOf<Format>::entries(length);
    for (std::uint32_t i = 0u; i < length; ++i) {
        if (entries[i].value == n2io::reflect::enumValue(format)) {
            return entries[i].label;
        }
    }
    return nullptr;
}

// An export of a fragment as exportPayload takes one: the name its
// refusals carry, the format its UnitsUnheld entry names, the writer of its
// payload, every column it lists and the choices its columns' predicates
// read, null where none reads any.
struct FragmentExport {
    const char* function;
    const char* (*format)();
    Payload (*write)(const dna3::Fragment& fragment, Report* report, const ExportConfig* config, pma::MemoryResource* memRes);
    // A pointer and a length, not a view: the exports are constant-initialized.
    const HeldColumn* held;
    std::size_t numHeld;
    ExportChoices (*choices)(const dna3::Fragment& fragment, const ExportConfig& config, pma::MemoryResource* memRes);
};

extern const FragmentExport kDNAExport;
extern const FragmentExport kRDFExport;
extern const FragmentExport kRAFExport;

// What `exported` writes nothing of, listed into `report`: the fragment's
// undeclared units, and every unit type and column `exported.held` does not
// carry. A null `report` records nothing and walks nothing.
void recordUnitsUnheld(const dna3::Fragment& fragment,
                       const FragmentExport& exported,
                       const ExportConfig* config,
                       Report* report);

// The payload `exported` writes of `fragment`, every export's one body:
// conversionGated, its refusal reported under `exported.function`, then
// validationVerdictOf, its refusal keeping its entries, then
// recordUnitsUnheld, then the writer, a refusal of which withdraws what the
// two recorded. Null on any refusal.
Payload gatedPayload(const FragmentExport& exported,
                     const dna3::Fragment& fragment,
                     Report* report,
                     const ExportConfig* config,
                     pma::MemoryResource* memRes);

// `exported` of the caller's `fragment` into `output`.
inline bool exportFragment(const FragmentExport& exported,
                           const dna3::Fragment& fragment,
                           dna3::BoundedIOStream* output,
                           Report* report,
                           const ExportConfig* config,
                           pma::MemoryResource* memRes) {
    return exportPayload(
        exported.function,
        "export",
        exported.function,
        output,
        report,
        [&exported, &fragment, report, config, memRes]() { return gatedPayload(exported, fragment, report, config, memRes); });
}

}  // namespace dna3tools
