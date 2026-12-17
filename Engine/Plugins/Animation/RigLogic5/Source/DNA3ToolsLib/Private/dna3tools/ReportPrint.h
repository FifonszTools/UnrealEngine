// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3tools/Report.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdio>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// How the command-line tools print a report; tool glue, not library API.

namespace dna3tools {

// One "<prefix>: <TYPE> <where>" line per entry.
inline void print(const Report& report, const char* prefix, std::FILE* out) {
    for (std::size_t i = 0; i < report.length(); ++i) {
        std::fprintf(out, "%s: %s %s\n", prefix, toString(report.type(i)), report.where(i).data());
    }
}

// Per-type tally in enum order, "N CONTENT, N ORDER-ONLY, ..., N REWRITE",
// without a line end. Invalid is left out: the round trip it tallies
// withdraws its entries where an export refuses.
inline void printTally(const Report& report, std::FILE* out) {
    const Report::Type types[] = {Report::Type::Content,
                                  Report::Type::Order,
                                  Report::Type::Repr,
                                  Report::Type::Reencoded,
                                  Report::Type::Coverage,
                                  Report::Type::Repair,
                                  Report::Type::Loss,
                                  Report::Type::Contradiction,
                                  Report::Type::Rewrite};
    const char* separator = "";
    for (const auto type : types) {
        std::fprintf(out, "%s%zu %s", separator, report.numEntries(type), toString(type));
        separator = ", ";
    }
}

}  // namespace dna3tools
