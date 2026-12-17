// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "dna3tools/ConversionFragment.h"
#include "dna3tools/FileBytes.h"
#include "dna3tools/ReportPrint.h"
#include "dna3tools/ToolCommandLine.h"
#include <dna3tools/Convert.h>
#include <dna3tools/Report.h>

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <dna3/types/Aliases.h>

#include <arrayview/ArrayView.h>

#include <pma/MemoryResource.h>
#include <pma/ScopedPtr.h>

#include <trio/streams/MemoryStream.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// The import tools - dna-to-dna3, rdf-to-dna3 and raf-to-dna3 - over the
// command line of ToolCommandLine.h: the options of dna3tools::ImportConfig,
// each with its negation as a caller composing a command line states either
// side (the last of a pair wins), and --merge. Without --merge the output is
// a fresh fragment holding the input alone, written into its path as
// writeFileFromStream writes. With it an existing output is loaded, the
// input imported into its fragment and the result written back; with no
// such file the output is the fresh fragment. Under --merge the result goes
// through a PartFile made ahead of the read of the output, so of two --merge
// runs on one output one goes on; a run without --merge on that output is
// outside the exclusion and writes into the output whatever a --merge run
// holds. --merge replaces what the output's name names: a symbolic link
// there becomes a regular file holding the result, and the file the link
// named keeps its bytes.

namespace dna3tools {

struct ImportTool {
    const char* name;
    const char* input;
    bool (*importer)(av::ConstArrayView<char>, dna3::Fragment*, Report*, const ImportConfig*, pma::MemoryResource*);
    // Whether the format states a rig: one that does not (RAF, an overlay)
    // imports only onto a file holding the rig, so only under --merge.
    bool statesRig;
};

namespace impl {

const char* const kHalfRotationsFlag = "--half-rotations-as-twists";
const char* const kNoHalfRotationsFlag = "--no-half-rotations-as-twists";
const char* const kPruneDeltasFlag = "--prune-deltas";
const char* const kNoPruneDeltasFlag = "--no-prune-deltas";
const char* const kMergeFlag = "--merge";

struct ImportOptions {
    ImportConfig config;
    bool merge = false;
    std::vector<std::string> paths;
};

inline void printImportUsage(const ImportTool& tool) {
    std::fprintf(stderr,
                 "usage: %s [%s[=TOLERANCE] | %s] [%s | %s] %s%s%s [--] %s <output.dna3>\n"
                 "  %s imports the input into the fragment <output.dna3> holds and writes the result back, a refused\n"
                 "  run leaving the file as it was; %s;\n"
                 "  under the option the result is written to <output.dna3>.part and moved onto the output, and a run\n"
                 "  finding that file refuses\n"
                 "  %s rewrites each RBF solver that encodes a half rotation into a CounterRotation twist\n"
                 "  entry - a lossy, one-way rewrite: the solver, its poses and pose controls and the delta-group columns\n"
                 "  they fed are removed, dna3-to-rdf writes the twist and not the solver, and dna3-to-dna refuses the\n"
                 "  output where a twist's weights differ by sign; off unless given; of the files of a rig, ask for it on\n"
                 "  the last import alone; TOLERANCE bounds the rows a pose may drive besides the output's twist (default\n"
                 "  %g, in the rig's own units); %s erases from every delta block, each judged by itself, the columns\n"
                 "  and rows with no non-zero cell and from every blend shape target record the entries whose delta is\n"
                 "  zero (the legacy export is then semantically equal to the input, not necessarily byte-identical),\n"
                 "  off unless given; the last of a pair of options wins\n",
                 tool.name,
                 kHalfRotationsFlag,
                 kNoHalfRotationsFlag,
                 kPruneDeltasFlag,
                 kNoPruneDeltasFlag,
                 tool.statesRig ? "[" : "",
                 kMergeFlag,
                 tool.statesRig ? "]" : "",
                 tool.input,
                 kMergeFlag,
                 tool.statesRig
                     ? "with no such file, and without the option, the output is a fresh fragment holding the input alone"
                     : "the input states no rig, so without the option, and with no such file, the tool refuses",
                 kHalfRotationsFlag,
                 static_cast<double>(kDefaultHalfRotationTolerance),
                 kPruneDeltasFlag);
}

inline bool takeHalfRotations(const char* tool, const char* value, ImportOptions* options) {
    options->config.rewriteHalfRotationsAsTwists = true;
    if (value == nullptr) {
        return true;
    }
    char* end = nullptr;
    float& tolerance = options->config.halfRotationTolerance;
    tolerance = std::strtof(value, &end);
    if (end == value || *end != '\0' || !(std::isfinite(tolerance) && tolerance >= 0.0f)) {
        std::fprintf(stderr, "%s: %s needs a finite, non-negative number\n", tool, kHalfRotationsFlag);
        return false;
    }
    return true;
}

inline bool takeNoHalfRotations(const char*, const char*, ImportOptions* options) {
    options->config.rewriteHalfRotationsAsTwists = false;
    return true;
}

inline bool takePruneDeltas(const char*, const char*, ImportOptions* options) {
    options->config.pruneDeltas = true;
    return true;
}

inline bool takeNoPruneDeltas(const char*, const char*, ImportOptions* options) {
    options->config.pruneDeltas = false;
    return true;
}

inline bool takeMerge(const char*, const char*, ImportOptions* options) {
    options->merge = true;
    return true;
}

const ToolOption<ImportOptions> kImportOptions[] = {
    {kHalfRotationsFlag, ToolOption<ImportOptions>::Form::FlagOrValue, takeHalfRotations},
    {kNoHalfRotationsFlag, ToolOption<ImportOptions>::Form::Flag, takeNoHalfRotations},
    {kPruneDeltasFlag, ToolOption<ImportOptions>::Form::Flag, takePruneDeltas},
    {kNoPruneDeltasFlag, ToolOption<ImportOptions>::Form::Flag, takeNoPruneDeltas},
    {kMergeFlag, ToolOption<ImportOptions>::Form::Flag, takeMerge},
};

// The refusal of a --merge run whose output file `path` the load answering
// `verdict` handed out no fragment of.
inline void printMergeRefusal(const ImportTool& tool, const std::string& path, const LoadVerdict& verdict) {
    if (noteNewerFileVersion(tool.name, path.c_str(), verdict.result, NewerImage::Refused)) {
        return;
    }
    std::fprintf(stderr,
                 "%s: cannot merge onto %s: it %s (%s)\n",
                 tool.name,
                 path.c_str(),
                 verdict.gate == LoadVerdict::Gate::Load ? "does not load as one fragment" : "fails the structural gate",
                 dna3::statusName(verdict.result.status));
}

// The fragment the input is imported into: the one `path` holds, under
// --merge and where the path names anything, else a fresh one where the
// format states a rig. No fragment, with the reason on stderr, for a path
// naming what cannot be read whole, for a file that is not one loadable
// fragment passing the structural gate, and for an input stating no rig with
// no file to import onto.
inline ConversionFragment importTarget(const ImportTool& tool, const ImportOptions& options, const std::string& path) {
    ConversionFragment target;
    if (!options.merge || namesNothing(path)) {
        if (!tool.statesRig) {
            std::fprintf(stderr,
                         "%s: %s\n",
                         tool.name,
                         options.merge ? "the input states no rig and there is no output file to merge onto"
                                       : "the input states no rig: it imports only onto an existing file, under --merge");
            return target;
        }
        return makeEmptyConversionFragment(nullptr);
    }
    std::vector<char> held;
    if (!readFileBytes(path, &held)) {
        std::fprintf(stderr, "%s: cannot merge onto %s: it exists and cannot be read\n", tool.name, path.c_str());
        return target;
    }
    LoadVerdict verdict;
    target = loadDNA3Fragment(av::ConstArrayView<char>{held.data(), held.size()}, &verdict, nullptr);
    if (!target.fragment) {
        printMergeRefusal(tool, path, verdict);
    }
    return target;
}

// The refusal of a run whose part file create() did not make.
inline void printPartRefusal(const ImportTool& tool,
                             PartFile::Created created,
                             const std::string& part,
                             const std::string& output) {
    const char* reason = "";
    switch (created) {
    case PartFile::Created::Made:
        return;
    case PartFile::Created::Standing:
        std::fprintf(stderr,
                     "%s: %s exists: another run is writing %s, or one ended without removing it; if no run is writing, "
                     "remove %s and run again\n",
                     tool.name,
                     part.c_str(),
                     output.c_str(),
                     part.c_str());
        return;
    case PartFile::Created::Name:
        reason = ": its name is too long, or one the system does not take";
        break;
    case PartFile::Created::Directory:
        reason = ": its directory does not exist, or is no directory";
        break;
    case PartFile::Created::Permission:
        reason = ": no permission";
        break;
    case PartFile::Created::Mode:
        std::fprintf(stderr,
                     "%s: cannot read the permission bits of %s, or cannot give them to %s\n",
                     tool.name,
                     output.c_str(),
                     part.c_str());
        return;
    case PartFile::Created::Refused:
        break;
    }
    std::fprintf(stderr, "%s: cannot create %s%s\n", tool.name, part.c_str(), reason);
}

inline int runImport(const ImportTool& tool, const ImportOptions& options) {
    const std::string& inputPath = options.paths[0];
    const std::string& outputPath = options.paths[1];
    std::vector<char> inputBytes;
    if (!readFileBytes(inputPath, &inputBytes)) {
        std::fprintf(stderr, "%s: cannot read %s\n", tool.name, inputPath.c_str());
        return 1;
    }

    PartFile part{outputPath};
    if (options.merge) {
        const PartFile::Created created = part.create();
        if (created != PartFile::Created::Made) {
            printPartRefusal(tool, created, part.name(), outputPath);
            return 1;
        }
    }
    const ConversionFragment target = importTarget(tool, options, outputPath);
    if (!target.fragment) {
        return 1;
    }

    Report report;
    const bool imported = tool.importer(av::ConstArrayView<char>{inputBytes.data(), inputBytes.size()},
                                        target.fragment.get(),
                                        &report,
                                        &options.config,
                                        nullptr);
    const auto output = pma::makeScoped<trio::MemoryStream>();
    if (!imported || !target.fragment->save(output.get())) {
        std::fprintf(stderr, "%s: conversion failed\n", tool.name);
        return 1;
    }
    const ValidationVerdict verdict = validationVerdictOf(*target.fragment, &report, nullptr);
    if (!(options.merge ? part.moveOnto(output.get()) : writeFileFromStream(outputPath, output.get()))) {
        std::fprintf(stderr, "%s: cannot write %s\n", tool.name, outputPath.c_str());
        return 1;
    }
    print(report, tool.name, stderr);
    if (!verdict.validated()) {
        std::fprintf(stderr,
                     "%s: dna3algo::validate reports %u Error(s) of %s, the first %s; it is written as imported and no "
                     "export reads it until a merge completes it\n",
                     tool.name,
                     verdict.errors,
                     outputPath.c_str(),
                     verdict.firstError != nullptr ? verdict.firstError : "none (no verdict)");
    }

    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::size_t written = static_cast<std::size_t>(output->size());
    N2IO_IGNORE_USELESS_CAST_POP
    // The tally names the Loss, Repair, Contradiction and Rewrite entries; a Coverage entry is printed and not
    // tallied.
    std::fprintf(stdout,
                 "%s: wrote %s (%zu bytes, %zu LOSS, %zu REPAIR, %zu CONTRADICTION, %zu REWRITE)\n",
                 tool.name,
                 outputPath.c_str(),
                 written,
                 report.numEntries(Report::Type::Loss),
                 report.numEntries(Report::Type::Repair),
                 report.numEntries(Report::Type::Contradiction),
                 report.numEntries(Report::Type::Rewrite));
    return 0;
}

}  // namespace impl

inline int runImportTool(const ImportTool& tool, int argc, char** argv) {
    impl::ImportOptions options;
    const av::ConstArrayView<impl::ToolOption<impl::ImportOptions>> table{impl::kImportOptions,
                                                                          sizeof(impl::kImportOptions) /
                                                                              sizeof(impl::kImportOptions[0])};
    if (!impl::parseToolOptions(tool.name, table, argc, argv, &options)) {
        impl::printImportUsage(tool);
        return 1;
    }
    return impl::runImport(tool, options);
}

}  // namespace dna3tools
