// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
//
// High-level one-call byte-blob transcoders, composing the per-format
// importers and exports with fragment save/load. The heavy per-layer helpers
// stay confined to the per-format TUs.

#include <dna3tools/Convert.h>

#include "dna3tools/Activity.h"
#include "dna3tools/ConversionFragment.h"
#include "dna3tools/FileBytes.h"
#include "dna3tools/FormatGate.h"
#include "dna3tools/FormatSchema.h"
#include "dna3tools/OutputStream.h"
#include "dna3tools/ReportAccess.h"
#include "dna3tools/ValidatedFirst.h"

#include <dna3tools/FormatExtension.h>
#include <dna3tools/Report.h>

#include <dna3/DNA.h>
#include <dna3/FiltersImpl.h>
#include <dna3/Fragment.h>
#include <dna3/Introspect.h>
#include <dna3/IntrospectImpl.h>
#include <dna3/Schema.h>
#include <dna3/Types.h>
#include <dna3/Views.h>
#include <dna3/types/Aliases.h>
#include <dna3algo/LODs.h>

#include <arrayview/ArrayView.h>

#include <n2io/Filter.h>
#include <n2io/Image.h>
#include <n2io/Introspect.h>
#include <n2io/Macros.h>
#include <n2io/Manifest.h>
#include <n2io/PersistentId.h>
#include <n2io/Schema.h>
#include <n2io/TypeDefs.h>
#include <n2io/Utils.h>

#include <pma/MemoryResource.h>
#include <pma/PolyAllocator.h>
#include <pma/ScopedPtr.h>
#include <pma/TypeDefs.h>

#include <trio/streams/MemoryStream.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

bool impl::TallySink::report(const dna3algo::Issue& issue) {
    errorHanded = errorHanded || issue.severity == dna3algo::Severity::Error;
    if (kept != nullptr && !kept(issue)) {
        return true;
    }
    if (issue.severity == dna3algo::Severity::Error) {
        firstError = errors == 0u ? dna3algo::issueCodeName(issue.code) : firstError;
        ++errors;
    } else {
        ++warnings;
    }
    return forward == nullptr || forward->report(issue);
}

bool impl::ErrorEntrySink::report(const dna3algo::Issue& issue) {
    if (issue.severity == dna3algo::Severity::Error) {
        out->add(Report::Code::ValidationError, FormattedIssue{issue}.view());
    }
    return true;
}

namespace {

using AlignedImage = pma::Vector<char, dna3::format::ImageAllocator>;

// The payload `exported` writes of the fragment reading `image` in place;
// null on any refusal. The conversion extension stays attached through the
// gate: validationVerdictOf judges what its declarations require, as
// dna3-validate does.
Payload payloadOf(const FragmentExport& exported,
                  av::ConstArrayView<char> image,
                  Report* report,
                  const ExportConfig* config,
                  pma::MemoryResource* memRes) {
    LoadVerdict verdict;
    const ConversionFragment held = loadDNA3FragmentInPlace(image, &verdict, memRes);
    if (!held.fragment) {
        return Payload{};
    }
    return gatedPayload(exported, *held.fragment, report, config, memRes);
}

using Importer = bool (*)(av::ConstArrayView<char>, dna3::Fragment*, Report*, const ImportConfig*, pma::MemoryResource*);

// An empty fragment, `importer` over `legacyBytes`, the save into `output`
// and, for a non-null `report`, validationVerdictOf of what was saved, its
// Errors entries behind the import's: the save of a fragment this call authored is one write, behind
// every refusal it has, and an Error refuses nothing. A save that refuses
// withdraws the import's entries.
bool convertToDNA3Stream(Importer importer,
                         av::ConstArrayView<char> legacyBytes,
                         dna3::BoundedIOStream* output,
                         Report* report,
                         const ImportConfig* config,
                         pma::MemoryResource* memRes) {
    const ConversionFragment held = makeEmptyConversionFragment(memRes);
    if (!held.fragment) {
        return false;
    }
    const std::size_t recorded = report != nullptr ? report->length() : 0u;
    if (!importer(legacyBytes, held.fragment.get(), report, config, memRes)) {
        return false;
    }
    if (!held.fragment->save(output)) {
        if (report != nullptr) {
            ReportAccess::withdrawFrom(*report, recorded);
        }
        return false;
    }
    if (report != nullptr) {
        static_cast<void>(validationVerdictOf(*held.fragment, report, memRes));
    }
    return true;
}

// The conversion `function`: `dna3Bytes` read in place by a fragment on
// `memRes` and `exported` of it into `output`. The fragment, and the copy
// bytes at an unaligned address cost, are released ahead of the one write:
// beside `output` the call then holds the payload alone.
bool convertFromDNA3Stream(const char* function,
                           const FragmentExport& exported,
                           av::ConstArrayView<char> dna3Bytes,
                           dna3::BoundedIOStream* output,
                           Report* report,
                           const ExportConfig* config,
                           pma::MemoryResource* memRes) {
    return exportPayload(function,
                         "conversion",
                         exported.function,
                         output,
                         report,
                         [&exported, dna3Bytes, report, config, memRes]() {
                             if (reinterpret_cast<std::uintptr_t>(dna3Bytes.data()) % alignof(n2io::ImageHeader) == 0u) {
                                 return payloadOf(exported, dna3Bytes, report, config, memRes);
                             }
                             // Held past the fragment payloadOf opens over it.
                             const AlignedImage copy{dna3Bytes.begin(), dna3Bytes.end(), dna3::format::ImageAllocator{memRes}};
                             const av::ConstArrayView<char> image{copy.data(), copy.size()};
                             return payloadOf(exported, image, report, config, memRes);
                         });
}

// The label the schema declares a unit type under.
struct UnitLabel {
    const char* label;

    template<class TUnit>
    void operator()() {
        label = TUnit::unitLabel();
    }
};

// recordUnitsUnheld's walk. A column is a field of the unit, or a field of
// a record array's elements where the export's held list names one of
// them. It skips a carried column, reads the leaves of a restored one
// record by record - an element of its array, a text of a text column,
// the field where it is no array - and skips every array's elements of
// any other but a text array's, whose texts it counts.
class UnitsUnheld final : public n2io::FieldVisitor {
public:
    UnitsUnheld(const dna3::Fragment& fragment_, const FragmentExport& exported, const ExportChoices& choices_, Report* report_) :
        fragment{fragment_},
        held{exported.held, exported.numHeld},
        format{exported.format()},
        choices{choices_},
        report{report_},
        chunkSpan{chunkSpanOf(fragment_)},
        unheld{pma::PolyAllocator<char>{ReportAccess::memoryResource(*report_)}} {
    }

    void onUnitBegin(n2io::UnitKey unit) override {
        if (!typeOpen || unit.type != type) {
            closeType();
            typeOpen = true;
            type = unit.type;
            numColumns = 0u;
            nextColumn = 0u;
            numUnread = 0u;
            spanListed();
        }
        version = unit.version;
        key = unit;
        fielded = false;
    }

    void onUnitEnd() override {
        if (!fielded) {
            unreadUnit();
        }
    }

    n2io::Control onFieldBegin(const char* name, n2io::TypeTag leafType, n2io::FieldSemantic, n2io::RefFlags) override {
        fielded = true;
        enterPath(name);
        if (counted != nullptr) {
            return n2io::Control::Continue;
        }
        Column* column = columnAt();
        if (column == nullptr || (column->carried && key.id < chunkSpan)) {
            return n2io::Control::SkipChildren;
        }
        if (!column->beneath) {
            counted = column;
            countedDepth = depth;
            countedLeaf = leafType;
            arrayDepth = 0u;
            taken = false;
            countedRestored = key.id < chunkSpan ? column->restored : nullptr;
            if (countedRestored != nullptr) {
                openRecord(0u);
            }
        }
        return n2io::Control::Continue;
    }

    void onFieldEnd() override {
        if (counted != nullptr && depth == countedDepth) {
            if (countedRestored != nullptr) {
                closeRecord();
            } else if (!taken) {
                ++counted->numRecords;
            }
            counted = nullptr;
        }
        leavePath();
    }

    n2io::Control onArrayBegin(n2io::LengthType length) override {
        if (counted == nullptr) {
            return n2io::Control::Continue;
        }
        ++arrayDepth;
        if (countedRestored != nullptr) {
            return restoredArrayBegin(length);
        }
        if (countedLeaf == n2io::TypeTag::Char) {
            return textArrayBegin(length);
        }
        if (!taken) {
            counted->numRecords += length;
            taken = true;
        }
        return n2io::Control::SkipChildren;
    }

    void onArrayIndex(n2io::LengthType index) override {
        if (counted == nullptr || countedRestored == nullptr || arrayDepth != 1u) {
            return;
        }
        slot = index;
        if (countedLeaf != n2io::TypeTag::Char) {
            closeRecord();
            openRecord(index);
        }
    }

    void onArrayEnd() override {
        if (counted == nullptr) {
            return;
        }
        if (countedRestored != nullptr) {
            if (arrayDepth == (countedLeaf == n2io::TypeTag::Char ? 2u : 1u)) {
                closeRecord();
            }
        } else {
            if (countedLeaf == n2io::TypeTag::Char && arrayDepth == 1u && !taken) {
                counted->numRecords += outerLength != 0u ? 1u : 0u;
            }
            if (arrayDepth == 1u) {
                taken = true;
            }
        }
        --arrayDepth;
    }

    void onFloat(float v) override {
        feed(&v, sizeof(v));
    }

    void onU8(std::uint8_t v) override {
        feed(&v, sizeof(v));
    }

    void onU16(std::uint16_t v) override {
        feed(&v, sizeof(v));
    }

    void onU32(std::uint32_t v) override {
        feed(&v, sizeof(v));
    }

    void onU64(std::uint64_t v) override {
        feed(&v, sizeof(v));
    }

    void onPersistentId(n2io::PersistentId v) override {
        feed(&v, sizeof(v));
    }

    void onObjectType(n2io::ObjectType v) override {
        feed(&v, sizeof(v));
    }

    void onScalarBytes(const void* bytes, std::size_t size) override {
        feed(bytes, size);
    }

    // The one UnitsUnheld entry, where the walk met anything unheld.
    void close() {
        closeType();
        if (!unheld.empty()) {
            addNote(*report, Report::Code::UnitsUnheld, unheld);
        }
    }

private:
    static constexpr std::uint32_t kMaxColumns = 64u;
    static constexpr std::uint32_t kMaxDepth = 8u;
    static constexpr std::size_t kPathLength = 64u;

    struct Column {
        char path[kPathLength];
        std::uint64_t numRecords;
        bool carried;
        // The held list names a field beneath it: its elements' fields are
        // the columns.
        bool beneath;
        const Restored* restored;
    };

    // The field stands as one record until an array of records begins: a
    // text column's texts, any other column's elements. An empty array
    // holds no record.
    n2io::Control restoredArrayBegin(n2io::LengthType length) {
        if (arrayDepth == 1u && (countedLeaf != n2io::TypeTag::Char || length == 0u)) {
            recordOpen = false;
        }
        if (countedLeaf == n2io::TypeTag::Char && arrayDepth == 2u) {
            recordOpen = false;
            openRecord(slot);
        }
        return n2io::Control::Continue;
    }

    void openRecord(n2io::LengthType recordSlot) {
        recordOpen = true;
        differs = false;
        offset = 0u;
        openSlot = recordSlot;
    }

    void feed(const void* bytes, std::size_t size) {
        if (counted == nullptr || !recordOpen) {
            return;
        }
        const Restored& restored = *countedRestored;
        const unsigned char* leaf = static_cast<const unsigned char*>(bytes);
        if (restored.restores != nullptr) {
            for (std::size_t i = 0u; i < size && offset + i < kRestoredRecordCapacity; ++i) {
                recordBytes[offset + i] = static_cast<char>(leaf[i]);
            }
            offset += size;
            return;
        }
        if (restored.record == nullptr) {
            for (std::size_t i = 0u; i < size; ++i) {
                differs = differs || leaf[i] != 0u;
            }
        } else {
            const std::size_t at = offset % restored.size;
            differs = differs || at + size > restored.size ||
                      std::memcmp(static_cast<const unsigned char*>(restored.record) + at, leaf, size) != 0;
        }
        offset += size;
    }

    // Counts the open record where it is not what the import restores.
    void closeRecord() {
        if (!recordOpen) {
            return;
        }
        recordOpen = false;
        const Restored& restored = *countedRestored;
        bool same = false;
        if (restored.restores != nullptr) {
            const char* bytes = offset <= kRestoredRecordCapacity ? recordBytes : nullptr;
            same = restored.restores(choices, fragment, key, openSlot, av::ConstArrayView<char>{bytes, offset});
        } else {
            const bool tiled = restored.record == nullptr ||
                               (countedLeaf == n2io::TypeTag::Char ? offset == restored.size : offset % restored.size == 0u);
            same = !differs && tiled;
        }
        if (!same) {
            ++counted->numRecords;
        }
    }

    // A text column counts its non-empty texts, one text that is no array
    // of texts once where it is non-empty.
    n2io::Control textArrayBegin(n2io::LengthType length) {
        if (arrayDepth == 1u) {
            outerLength = length;
            return n2io::Control::Continue;
        }
        if (arrayDepth == 2u) {
            counted->numRecords += length != 0u ? 1u : 0u;
            taken = true;
        }
        return n2io::Control::SkipChildren;
    }

    void enterPath(const char* name) {
        assert(depth < kMaxDepth);
        pathEnds[depth] = pathLength;
        if (depth != 0u && pathLength < kPathLength - 1u) {
            path[pathLength++] = '.';
        }
        const std::size_t length = std::min(std::strlen(name), kPathLength - 1u - pathLength);
        std::memcpy(path + pathLength, name, length);
        pathLength += length;
        path[pathLength] = '\0';
        ++depth;
    }

    void leavePath() {
        --depth;
        pathLength = pathEnds[depth];
        path[pathLength] = '\0';
    }

    // The held list's entry of the column the walk stands in, or of one
    // beneath it.
    const HeldColumn* listed(bool beneath) const {
        for (std::size_t i = listedBegin; i < listedEnd; ++i) {
            const HeldColumn& column = held[i];
            if (column.type != type || column.path == nullptr || std::strncmp(column.path, path, pathLength) != 0) {
                continue;
            }
            const char next = column.path[pathLength];
            if (beneath ? next == '.' : next == '\0') {
                return &column;
            }
        }
        return nullptr;
    }

    // The span of the held list from its first entry of the open type to
    // past its last, and whether it lists the type whole.
    void spanListed() {
        listedBegin = held.size();
        listedEnd = 0u;
        whole = false;
        for (std::size_t i = 0u; i < held.size(); ++i) {
            if (held[i].type == type) {
                listedBegin = std::min(listedBegin, i);
                listedEnd = i + 1u;
                whole = whole || held[i].path == nullptr;
            }
        }
    }

    // The column the walk stands in, entered on first sight; null past
    // kMaxColumns, a bound no unit of the schemas reaches, and null where a
    // type listed by its columns does not list it (guards). Every unit of a
    // type walks its fields in one order, so the search starts at the column
    // after the one last met.
    Column* columnAt() {
        for (std::uint32_t n = 0u; n < numColumns; ++n) {
            const std::uint32_t i = (nextColumn + n) % numColumns;
            if (std::strcmp(columns[i].path, path) == 0) {
                nextColumn = i + 1u;
                return &columns[i];
            }
        }
        const HeldColumn* entry = listed(false);
        const bool beneath = listed(true) != nullptr;
        assert(whole || entry != nullptr || beneath);
        assert(numColumns < kMaxColumns);
        if ((!whole && entry == nullptr && !beneath) || numColumns == kMaxColumns) {
            return nullptr;
        }
        nextColumn = numColumns + 1u;
        Column& column = columns[numColumns++];
        std::memcpy(column.path, path, pathLength + 1u);
        column.numRecords = 0u;
        column.carried = entry != nullptr && entry->restored == nullptr;
        column.beneath = beneath;
        column.restored = entry == nullptr || entry->restored == &kUnheld ? nullptr : entry->restored;
        return &column;
    }

    dna3::UnitDeclarations declarationsOf() const {
        dna3::UnitDeclarations declarations{type, version, fragment.fileVersion()};
        N2IO_UNUSED(dna3::introspect(fragment, &declarations));
        N2IO_UNUSED(dna3::ext::introspect<FormatUnitsSchema>(&declarations));
        return declarations;
    }

    // A unit the walk read no field of: of a fragment above
    // FileVersion::latest one this build does not declare is UnitUndeclared,
    // once per type and version; any other - an extension's - is unheld
    // whole, counted by its units.
    void unreadUnit() {
        if (fragment.fileVersion() > dna3::FileVersion::latest) {
            const bool listed = folded && foldedType == type && foldedVersion == version;
            if (listed) {
                return;
            }
            const dna3::UnitDeclarations declarations = declarationsOf();
            if (!declarations.declared) {
                folded = true;
                foldedType = type;
                foldedVersion = version;
                recordUndeclared(declarations);
                return;
            }
        }
        ++numUnread;
    }

    void recordUndeclared(const dna3::UnitDeclarations& declarations) const {
        char text[192];
        const unsigned high = n2io::high16(version);
        const unsigned low = n2io::low16(version);
        if (declarations.typeDeclared) {
            std::snprintf(text,
                          sizeof(text),
                          "unit %s (type %u) at version %u.%u: this build declares no such version of it; nothing of it is "
                          "written",
                          declarations.declaration.unitLabel != nullptr ? declarations.declaration.unitLabel : "unlabeled",
                          type,
                          high,
                          low);
        } else {
            std::snprintf(text,
                          sizeof(text),
                          "unit type %u at version %u.%u: this build declares no such unit; nothing of it is written",
                          type,
                          high,
                          low);
        }
        addNote(*report, Report::Code::UnitUndeclared, text);
    }

    void append(const char* label, const char* column, std::uint64_t numRecords, const char* unit) {
        if (unheld.empty()) {
            unheld.append("not written to ");
            unheld.append(format);
            if (resolveNumLODs(fragment) == 0u) {
                unheld.append(", the fragment stating no LOD set");
            }
            unheld.append(", records per unit type or column: ");
        } else {
            unheld.append(", ");
        }
        char item[160];
        std::snprintf(item,
                      sizeof(item),
                      "%s%s%s %llu%s",
                      label,
                      column[0] != '\0' ? "." : "",
                      column,
                      static_cast<unsigned long long>(numRecords),
                      unit);
        unheld.append(item);
    }

    // The type's unheld part: of a type listed whole its greatest column's
    // numRecords, else each unheld column's.
    void closeType() {
        if (!typeOpen) {
            return;
        }
        typeOpen = false;
        std::uint64_t greatest = 0u;
        bool unheldAny = false;
        for (std::uint32_t i = 0u; i < numColumns; ++i) {
            unheldAny = unheldAny || (!columns[i].beneath && columns[i].numRecords != 0u);
            greatest = std::max(greatest, columns[i].numRecords);
        }
        if (numUnread == 0u && !unheldAny) {
            return;
        }
        // The walked schema's label by dispatch; only a type it does not
        // declare, an attached extension's, costs a walk of the schemas.
        UnitLabel walked{nullptr};
        const char* label = FormatSchema::forUnit(type, version, walked) ? walked.label : declarationsOf().declaration.unitLabel;
        char unlabeled[32];
        if (label == nullptr) {
            std::snprintf(unlabeled, sizeof(unlabeled), "unit type %u", type);
            label = unlabeled;
        }
        if (numUnread != 0u) {
            append(label, "", numUnread, " units unread");
        }
        if (whole) {
            if (greatest != 0u) {
                append(label, "", greatest, "");
            }
            return;
        }
        for (std::uint32_t i = 0u; i < numColumns; ++i) {
            const Column& column = columns[i];
            if (!column.beneath && column.numRecords != 0u) {
                append(label, column.path, column.numRecords, "");
            }
        }
    }

    const dna3::Fragment& fragment;
    av::ConstArrayView<HeldColumn> held;
    const char* format;
    const ExportChoices& choices;
    Report* report;
    const std::uint32_t chunkSpan;
    pma::String<char> unheld;
    Column columns[kMaxColumns]{};
    std::uint32_t numColumns = 0u;
    std::uint32_t nextColumn = 0u;
    std::size_t listedBegin = 0u;
    std::size_t listedEnd = 0u;
    bool whole = false;
    std::uint64_t numUnread = 0u;
    char path[kPathLength]{};
    std::size_t pathEnds[kMaxDepth]{};
    std::size_t pathLength = 0u;
    std::uint32_t depth = 0u;
    Column* counted = nullptr;
    // What the counted column's records are checked against: none past
    // chunkSpan, where no export reads.
    const Restored* countedRestored = nullptr;
    std::uint32_t countedDepth = 0u;
    n2io::TypeTag countedLeaf = n2io::TypeTag::Struct;
    std::uint32_t arrayDepth = 0u;
    n2io::LengthType outerLength = 0u;
    bool taken = false;
    n2io::LengthType slot = 0u;
    bool recordOpen = false;
    n2io::LengthType openSlot = 0u;
    bool differs = false;
    std::size_t offset = 0u;
    char recordBytes[kRestoredRecordCapacity]{};
    n2io::UnitKey key{};
    bool typeOpen = false;
    bool fielded = false;
    n2io::UnitType type{};
    n2io::VersionType version{};
    bool folded = false;
    n2io::UnitType foldedType{};
    n2io::VersionType foldedVersion{};
};

// The units recordUnitsUnheld's walk visits: all but those below
// `chunkSpan_` of a type `held` carries whole - lists, by carried columns
// alone, or by those and columns carried at the written units at a unit id
// below `choices`' span - at a version FormatSchema declares; a unit at
// another version is UnitUndeclared's. The index table is sorted by type
// and version, so the last answer is kept.
class UnheldUnits final : public n2io::ImageFilter {
public:
    UnheldUnits(av::ConstArrayView<HeldColumn> held_, const ExportChoices& choices_, std::uint32_t chunkSpan_) :
        held{held_},
        choices{choices_},
        chunkSpan{chunkSpan_} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return isUnitRangeNeeded(n2io::UnitRangeQuery{unit}, context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext*) const override {
        if (!asked || range.type != askedType || range.version != askedVersion) {
            asked = true;
            askedType = range.type;
            askedVersion = range.version;
            UnitLabel declared{nullptr};
            carried = FormatSchema::forUnit(range.type, range.version, declared) ? carriedSpan(range.type) : Carried::None;
        }
        return carried == Carried::None || range.last >= chunkSpan ||
               (carried == Carried::BelowSpan && range.last >= choices.writtenUnitIdSpan);
    }

private:
    enum class Carried {
        None,
        BelowSpan,
        Whole
    };

    Carried carriedSpan(n2io::UnitType type) const {
        Carried listed = Carried::None;
        for (const HeldColumn& column : held) {
            if (column.type == type) {
                const bool belowSpan = column.restored == &kCarriedAtWrittenUnits;
                if (column.path == nullptr || (column.restored != nullptr && !belowSpan)) {
                    return Carried::None;
                }
                listed = belowSpan || listed == Carried::BelowSpan ? Carried::BelowSpan : Carried::Whole;
            }
        }
        return listed;
    }

    av::ConstArrayView<HeldColumn> held;
    const ExportChoices& choices;
    std::uint32_t chunkSpan;
    mutable bool asked = false;
    mutable n2io::UnitType askedType{};
    mutable n2io::VersionType askedVersion{};
    mutable Carried carried = Carried::None;
};

}  // namespace

// One walk over the units of `fragment`, the conversion's own included,
// recording two facts into `report`. Of a fragment above
// FileVersion::latest, one UnitUndeclared entry per span of units of one
// type and version this build does not declare - a type neither the DNA
// schema nor the conversion's declares, or one stored at a unit version
// neither does: no export reads such a unit, so nothing of it is written.
// The index table is sorted by type and version, so a partition yields one
// entry per undeclared (type, version). And one UnitsUnheld entry naming,
// in the index table's type order, each unit type `held` lists whole with
// its greatest column's numRecords, and each column of the other types
// `held` lists as unwritten with its numRecords: what the
// export writes nothing of and the target format's import does not
// restore. A column's numRecords sums its entries over the type's units - a
// text column's non-empty texts, a column that is no array one per unit or
// element; a restored column's the records that differ from what is
// restored; a unit the walk reads no field of - an attached extension's -
// counts its units. Every record of a unit at or past chunkSpanOf, which no
// export reads, counts whatever its column. Nothing with no record is
// named; a type carried whole is not visited below chunkSpanOf.
void recordUnitsUnheld(const dna3::Fragment& fragment,
                       const FragmentExport& exported,
                       const ExportConfig* config,
                       Report* report) {
    if (report == nullptr) {
        return;
    }
    const ExportConfig settings = config != nullptr ? *config : ExportConfig{};
    const ExportChoices choices = exported.choices != nullptr
                                      ? exported.choices(fragment, settings, ReportAccess::memoryResource(*report))
                                      : ExportChoices{};
    UnitsUnheld walk{fragment, exported, choices, report};
    const UnheldUnits visited{av::ConstArrayView<HeldColumn>{exported.held, exported.numHeld}, choices, chunkSpanOf(fragment)};
    N2IO_UNUSED(dna3::ext::introspect<FormatSchema>(fragment, &walk, &visited));
    walk.close();
}

const Restored kNeverWritten{nullptr, 0u, nullptr};
const Restored kUnheld{&kUnheld, 0u, nullptr};
namespace {

bool isWrittenUnitRecord(const ExportChoices& choices,
                         const dna3::Fragment&,
                         n2io::UnitKey unit,
                         n2io::LengthType,
                         av::ConstArrayView<char>) {
    return unit.id < choices.writtenUnitIdSpan;
}

bool isImportedLODSetsRecord(const ExportChoices& choices,
                             const dna3::Fragment&,
                             n2io::UnitKey,
                             n2io::LengthType,
                             av::ConstArrayView<char>) {
    return choices.importedLODSets;
}

bool sameEntry(std::uint32_t a, std::uint32_t b) {
    return a == b;
}

bool sameEntry(const dna3::LODRange& a, const dna3::LODRange& b) {
    return a.first == b.first && a.last == b.last;
}

template<class TColumn>
bool sameColumn(const TColumn& a, const TColumn& b) {
    if (a.length() != b.length()) {
        return false;
    }
    for (n2io::LengthType i = 0u; i < a.length(); ++i) {
        if (!sameEntry(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace

const Restored kCarriedAtWrittenUnits{nullptr, 0u, isWrittenUnitRecord};
const Restored kImportedLODSetsRestored{nullptr, 0u, isImportedLODSetsRecord};

bool statesImportedLODSets(const dna3::Fragment& fragment, pma::MemoryResource* memRes) {
    const auto stated = fragment.descriptor();
    auto scratch = dna3::makeScoped<dna3::Fragment>(memRes);
    if (dna3algo::setLODRanges(scratch.get(), stated.numLODs()).status != dna3algo::Status::Ok) {
        return false;
    }
    const dna3::Fragment& written = *scratch;
    const auto imported = written.descriptor();
    return sameColumn(stated.lodSpans(), imported.lodSpans()) && sameColumn(stated.lodGapOffsets(), imported.lodGapOffsets()) &&
           sameColumn(stated.lodGapLengths(), imported.lodGapLengths()) && sameColumn(stated.lodGaps(), imported.lodGaps());
}

ValidationVerdict validationVerdictOf(const dna3::Fragment& fragment, Report* report, pma::MemoryResource* memRes) {
    impl::ErrorEntrySink entries{report};
    return validatedFirst(fragment, nullptr, nullptr, nullptr, report != nullptr ? &entries : nullptr, memRes);
}

Payload gatedPayload(const FragmentExport& exported,
                     const dna3::Fragment& fragment,
                     Report* report,
                     const ExportConfig* config,
                     pma::MemoryResource* memRes) {
    if (fragment.fileVersion() > dna3::FileVersion::latest) {
        noteNewerFileVersion(exported.function,
                             "the fragment",
                             static_cast<n2io::VersionType>(fragment.fileVersion()),
                             NewerImage::Refused);
        return Payload{};
    }
    if (!conversionGated(fragment, exported.function, "export")) {
        return Payload{};
    }
    const ValidationVerdict verdict = validationVerdictOf(fragment, report, memRes);
    if (!verdict.validated()) {
        std::fprintf(stderr,
                     "%s: dna3algo::validate reports %u Error(s) of the fragment, the first %s; the export refuses\n",
                     exported.function,
                     verdict.errors,
                     verdict.firstError != nullptr ? verdict.firstError : "none (no verdict)");
        return Payload{};
    }
    const std::size_t recorded = report != nullptr ? report->length() : 0u;
    recordUnitsUnheld(fragment, exported, config, report);
    Payload payload = exported.write(fragment, report, config, memRes);
    if (!payload && report != nullptr) {
        ReportAccess::withdrawFrom(*report, recorded);
    }
    return payload;
}

bool convertDNAToDNA3Stream(av::ConstArrayView<char> dnaBytes,
                            dna3::BoundedIOStream* output,
                            Report* report,
                            const ImportConfig* config,
                            pma::MemoryResource* memRes) {
    return outputGate("convertDNAToDNA3Stream", "conversion", output) &&
           convertToDNA3Stream(importDNABytes, dnaBytes, output, report, config, memRes);
}

bool convertRDFToDNA3Stream(av::ConstArrayView<char> rdfBytes,
                            dna3::BoundedIOStream* output,
                            Report* report,
                            const ImportConfig* config,
                            pma::MemoryResource* memRes) {
    return outputGate("convertRDFToDNA3Stream", "conversion", output) &&
           convertToDNA3Stream(importRDFBytes, rdfBytes, output, report, config, memRes);
}

bool convertDNA3ToDNAStream(av::ConstArrayView<char> dna3Bytes,
                            dna3::BoundedIOStream* output,
                            Report* report,
                            const ExportConfig* config,
                            pma::MemoryResource* memRes) {
    return convertFromDNA3Stream("convertDNA3ToDNAStream", kDNAExport, dna3Bytes, output, report, config, memRes);
}

bool convertDNA3ToRDFStream(av::ConstArrayView<char> dna3Bytes,
                            dna3::BoundedIOStream* output,
                            Report* report,
                            const ExportConfig* config,
                            pma::MemoryResource* memRes) {
    return convertFromDNA3Stream("convertDNA3ToRDFStream", kRDFExport, dna3Bytes, output, report, config, memRes);
}

bool convertDNA3ToRAFStream(av::ConstArrayView<char> dna3Bytes,
                            dna3::BoundedIOStream* output,
                            Report* report,
                            const ExportConfig* config,
                            pma::MemoryResource* memRes) {
    return convertFromDNA3Stream("convertDNA3ToRAFStream", kRAFExport, dna3Bytes, output, report, config, memRes);
}

}  // namespace dna3tools
