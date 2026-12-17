// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <dna3tools/Defs.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstdint>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3 {
class Fragment;
}  // namespace dna3

namespace pma {
class MemoryResource;
}  // namespace pma

namespace dna3tools {

class Report;

// The verdict of the dna3algo::validate a consumer of a stored fragment's
// meaning runs ahead of its first read of that meaning: the findings it
// kept, tallied by severity, the IssueCode name of the first Error kept
// (null: none), and whether the walk reached a verdict.
struct ValidationVerdict {
    std::uint32_t errors;
    std::uint32_t warnings;
    const char* firstError;
    bool judged;

    ValidationVerdict() :
        errors{0u},
        warnings{0u},
        firstError{nullptr},
        judged{true} {
    }

    // The validation reached a verdict and kept no Error: the consumer reads on.
    bool validated() const {
        return errors == 0u && judged;
    }
};

// The one gate of the DNA3Tools entries that read a stored fragment:
// dna3algo::validate over the whole of `fragment` under the default
// ValidationConfig, its allocations on `memRes`, each Error one
// Report::Code::ValidationError entry of `report` (null: recorded nowhere)
// opening with the finding's IssueCode name. Every export, and every
// DNA3-to-legacy transcoder over the fragment it loads, runs it behind the
// conversion gate and ahead of its first read of the fragment's meaning,
// and refuses a fragment the verdict is not validated() of, its entries the
// only ones the refusal records, naming the count and the first finding on
// stderr. An import tool and a legacy-to-DNA3 transcoder run it over the
// fragment they imported, written whatever the verdict: an incomplete rig
// stays writable and completable by a merge; a merge's target passes the
// structural gate alone.
DNA3TOOLS_API ValidationVerdict validationVerdictOf(const dna3::Fragment& fragment,
                                                    Report* report,
                                                    pma::MemoryResource* memRes = nullptr);

}  // namespace dna3tools
