// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3tools/ValidationVerdict.h>

#include <dna3algo/Validation.h>

#include <pma/MemoryResource.h>

#include <arrayview/ArrayView.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {

class Report;

// The text of a finding, the one every DNA3Tools surface states it by: the
// IssueCode name, then each field of `issue` by name. Held in place, cut to
// its capacity.
struct FormattedIssue {
    explicit FormattedIssue(const dna3algo::Issue& issue) :
        length{0u} {
        const int written = std::snprintf(text,
                                          sizeof(text),
                                          "%s lod=%u unitId=%u unit=%s field=%s object=(type=%u ord=%u) "
                                          "reference=(type=%u ord=%u) index=%u subIndex=%u measure=%g",
                                          dna3algo::issueCodeName(issue.code),
                                          issue.lod,
                                          issue.unitId,
                                          issue.unit != nullptr ? issue.unit : "-",
                                          issue.field != nullptr ? issue.field : "-",
                                          issue.object.objectType().value,
                                          issue.object.ordinal(),
                                          issue.reference.objectType().value,
                                          issue.reference.ordinal(),
                                          static_cast<std::uint32_t>(issue.index),
                                          static_cast<std::uint32_t>(issue.subIndex),
                                          static_cast<double>(issue.measure));
        const std::size_t whole = written < 0 ? 0u : static_cast<std::size_t>(written);
        length = whole < sizeof(text) ? whole : sizeof(text) - 1u;
    }

    av::ConstArrayView<char> view() const {
        return av::ConstArrayView<char>{text, length};
    }

    char text[512];
    std::size_t length;
};

// One "  [<severity>] <finding text>" line on `out`.
inline void print(const dna3algo::Issue& issue, std::FILE* out) {
    std::fprintf(out,
                 "  [%s] %s\n",
                 issue.severity == dna3algo::Severity::Error ? "Error" : "Warning",
                 FormattedIssue{issue}.text);
}

namespace impl {

// Ok, or ValidationFailed on an Error the sink was handed, kept or dropped.
inline bool validateJudged(const dna3algo::Result& validated, bool errorHanded) {
    return validated.status == dna3algo::Status::Ok || (validated.status == dna3algo::Status::ValidationFailed && errorHanded);
}

// Tallies the findings `kept` keeps (null: every one) by severity, the
// first kept Error's code named, and forwards each to `forward`, which may
// be null; notes whether any Error, kept or not, was handed.
class TallySink final : public dna3algo::IssueSink {
public:
    TallySink(bool (*kept_)(const dna3algo::Issue&), dna3algo::IssueSink* forward_) :
        kept{kept_},
        forward{forward_},
        errors{0u},
        warnings{0u},
        firstError{nullptr},
        errorHanded{false} {
    }

    // Out of line, so one translation unit alone emits the vtable
    // (-Wweak-vtables).
    bool report(const dna3algo::Issue& issue) override;

    bool (*kept)(const dna3algo::Issue&);
    dna3algo::IssueSink* forward;
    std::uint32_t errors;
    std::uint32_t warnings;
    const char* firstError;
    bool errorHanded;
};

// Each Error it is handed, as one Report::Code::ValidationError entry of
// `out` whose text is the finding's FormattedIssue.
class ErrorEntrySink final : public dna3algo::IssueSink {
public:
    explicit ErrorEntrySink(Report* out_) :
        out{out_} {
    }

    bool report(const dna3algo::Issue& issue) override;

private:
    Report* out;
};

}  // namespace impl

// The one gate every consumer of a stored fragment's meaning passes ahead
// of its first read of that meaning: dna3algo::validate over `subject` (a
// dna3::Fragment or a dna3::DNA) under `config` and `scope`, the findings
// `kept` keeps (null: every one) delivered to `sink` (null: to no one), the
// walk's allocations on `memRes`. The consumer reads on only where the
// verdict is validated().
template<typename TSubject>
ValidationVerdict validatedFirst(const TSubject& subject,
                                 const dna3algo::ValidationConfig* config,
                                 const dna3algo::ValidationScope* scope,
                                 bool (*kept)(const dna3algo::Issue&),
                                 dna3algo::IssueSink* sink,
                                 pma::MemoryResource* memRes) {
    impl::TallySink tally{kept, sink};
    const dna3algo::Result validated = dna3algo::validate(subject, config, scope, &tally, memRes);
    ValidationVerdict verdict;
    verdict.errors = tally.errors;
    verdict.warnings = tally.warnings;
    verdict.firstError = tally.firstError;
    verdict.judged = impl::validateJudged(validated, tally.errorHanded);
    return verdict;
}

}  // namespace dna3tools
