// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3tools/Compose.h"

#include <dna3algo/Validation.h>

#include <dna3/DNA.h>
#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/Views.h>

#include <arrayview/ArrayView.h>

#include <n2io/Buffer.h>
#include <n2io/TypeDefs.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

namespace {

N2IO_IGNORE_USELESS_CAST_PUSH
bool reads(n2io::Buffer<const char> stored, av::ConstArrayView<char> name) {
    return static_cast<std::size_t>(stored.length()) == name.size() &&
           (name.size() == 0u || std::memcmp(stored.data(), name.data(), name.size()) == 0);
}
N2IO_IGNORE_USELESS_CAST_POP

// No scope keeps a whole-set code out, so the funnel drops them here; the
// scope lets the composition asked alone through.
bool keptByVerify(const dna3algo::Issue& issue) {
    if (issue.code == dna3algo::IssueCode::StructuralInvalid || issue.code == dna3algo::IssueCode::DuplicatePartition) {
        return true;
    }
    if (issue.code == dna3algo::IssueCode::DescriptorMismatch && issue.object.objectType() == dna3::objects::Composition) {
        return true;
    }
    return dna3algo::issueExtent(issue.code) != dna3algo::ValidationExtent::Whole;
}

dna3algo::UnitTypeScope compositionsUnitScope(pma::MemoryResource* memRes) {
    const n2io::UnitType types[] = {dna3::units::compositionIdTable};
    return dna3algo::UnitTypeScope{av::ArrayView<const n2io::UnitType>{types, 1u}, memRes};
}

// What verify judges: the compositions unit and, of its objects, the
// composition asked alone, so no other composition's finding passes the
// funnel; the null id is admitted, the unit's ownerless findings standing.
// Keeps no listing.
class CompositionScope final : public dna3algo::ValidationScope {
public:
    CompositionScope(n2io::PersistentId composition_, pma::MemoryResource* memRes) :
        units{compositionsUnitScope(memRes)},
        composition{composition_} {
    }

    bool isUnitNeeded(const n2io::UnitQuery& unit, const n2io::FilterContext* context) const override {
        return units.isUnitNeeded(unit, context);
    }

    bool isUnitRangeNeeded(const n2io::UnitRangeQuery& range, const n2io::FilterContext* context) const override {
        return units.isUnitRangeNeeded(range, context);
    }

    bool isObjectNeeded(n2io::PersistentId id) const override {
        return id == n2io::PersistentId{} || id == composition;
    }

    dna3algo::Result enumerateObjects(dna3algo::ObjectEnumerator*) const override {
        return dna3algo::Result{dna3algo::Status::Incomplete, 0u};
    }

private:
    dna3algo::UnitTypeScope units;
    n2io::PersistentId composition;
};

// Tallies the kept findings by severity and forwards each to the caller's
// sink; notes whether any Error, kept or not, was handed.
class TallySink : public dna3algo::IssueSink {
public:
    explicit TallySink(dna3algo::IssueSink* forward_) :
        forward{forward_},
        errors{0u},
        warnings{0u},
        errorHanded{false} {
    }

    bool report(const dna3algo::Issue& issue) override {
        errorHanded = errorHanded || issue.severity == dna3algo::Severity::Error;
        if (!keptByVerify(issue)) {
            return true;
        }
        if (issue.severity == dna3algo::Severity::Error) {
            ++errors;
        } else {
            ++warnings;
        }
        return forward == nullptr || forward->report(issue);
    }

    dna3algo::IssueSink* forward;
    std::uint32_t errors;
    std::uint32_t warnings;
    bool errorHanded;
};

// Every Writers code is Whole-extent, dropped by the tally: the kind is
// off to spare its scans.
dna3algo::ValidationConfig withoutWriters() {
    dna3algo::ValidationConfig config;
    config.writers = false;
    return config;
}

// The enumerator of a caller that asks for no binding.
struct NoBindings final : dna3algo::BindingEnumerator {
    bool visit(const dna3algo::Attachment&) override {
        return true;
    }

    bool visit(const dna3algo::Following&) override {
        return true;
    }
};

}  // namespace

n2io::PersistentId findComposition(const dna3::DNA& database, av::ConstArrayView<char> name) {
    n2io::PersistentId found;
    for (const dna3::Fragment* fragment : database.fragments()) {
        const auto compositions = fragment->compositions();
        const auto ids = compositions.ids();
        const auto names = compositions.names();
        const auto numEntries = ids.length() < names.length() ? ids.length() : names.length();
        for (n2io::LengthType i = 0; i < numEntries; ++i) {
            if (ids[i] == n2io::PersistentId{} || !reads(names[i], name)) {
                continue;
            }
            if (!(found == n2io::PersistentId{})) {
                return n2io::PersistentId{};
            }
            found = ids[i];
        }
    }
    return found;
}

ComposeReport resolveComposition(const dna3::DNA& database,
                                 n2io::PersistentId composition,
                                 dna3algo::BindingEnumerator* enumerator,
                                 pma::MemoryResource* memRes) {
    ComposeReport report;
    report.composition = composition;
    report.completeness = dna3algo::compositionComplete(database, composition);
    NoBindings none;
    report.bindings = dna3algo::bindingsOf(database, composition, enumerator != nullptr ? enumerator : &none, memRes);
    return report;
}

ComposeReport verifyComposition(const dna3::DNA& database,
                                n2io::PersistentId composition,
                                dna3algo::IssueSink* sink,
                                dna3algo::BindingEnumerator* enumerator,
                                pma::MemoryResource* memRes) {
    TallySink tally{sink};
    const CompositionScope scope{composition, memRes};
    const dna3algo::ValidationConfig config = withoutWriters();
    const dna3algo::Result validated = dna3algo::validate(database, &config, &scope, &tally, memRes);
    ComposeReport report = resolveComposition(database, composition, enumerator, memRes);
    report.errors = tally.errors;
    report.warnings = tally.warnings;
    report.judged = impl::validateJudged(validated, tally.errorHanded);
    return report;
}

namespace {

// Decimal digits from `at` up to `limit`; false past the limit or on no digit.
bool readDecimal(const char*& at, const char* end, std::uint64_t limit, std::uint64_t& value) {
    const char* start = at;
    value = 0u;
    while (at != end && *at >= '0' && *at <= '9') {
        value = value * 10u + static_cast<std::uint64_t>(*at - '0');
        if (value > limit) {
            return false;
        }
        ++at;
    }
    return at != start;
}

}  // namespace

n2io::PersistentId parseCompositionId(const dna3::DNA& database, av::ConstArrayView<char> text) {
    const std::uint64_t kAssetLimit = (std::uint64_t{1} << 24u) - 1u;
    const std::uint64_t kFragmentLimit = (std::uint64_t{1} << 24u) - 1u;
    const std::uint64_t kOrdinalLimit = n2io::kMaxOrdinal;
    const char* at = text.data();
    const char* const end = text.data() + text.size();
    std::uint64_t asset = 0u;
    std::uint64_t fragment = 0u;
    std::uint64_t ordinal = 0u;
    const bool parsed = readDecimal(at, end, kAssetLimit, asset) && at != end && *at++ == ':' &&
                        readDecimal(at, end, kFragmentLimit, fragment) && at != end && *at++ == '/' &&
                        readDecimal(at, end, kOrdinalLimit, ordinal) && at == end;
    if (!parsed || database.fragments().size() == 0u) {
        return n2io::PersistentId{};
    }
    return n2io::PersistentId::make(database.fragments()[0]->databaseId(),
                                    static_cast<n2io::AssetId>(asset),
                                    static_cast<n2io::FragmentId>(fragment),
                                    dna3::objects::Composition,
                                    static_cast<std::uint32_t>(ordinal));
}

}  // namespace dna3tools
