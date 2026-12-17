// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// The export tools - dna3-to-dna, dna3-to-rdf and dna3-to-raf - over the
// command line of ToolCommandLine.h: the input fragment, the output file,
// and --set-index for the format that writes one of the fragment's mix
// region sets. A run writes the transcoder's bytes into its output as
// writeFileFromStream writes.

namespace dna3tools {

struct ExportTool {
    const char* name;
    const char* output;
    bool (*transcoder)(av::ConstArrayView<char>, dna3::BoundedIOStream*, Report*, const ExportConfig*, pma::MemoryResource*);
    // Whether the format holds one mix region set, the one --set-index
    // picks; the tool of a format that does not takes no such option.
    bool picksSet;
};

namespace impl {

const char* const kSetIndexFlag = "--set-index=";

struct ExportOptions {
    ExportConfig config;
    std::vector<std::string> paths;
};

inline void printExportUsage(const ExportTool& tool) {
    if (!tool.picksSet) {
        std::fprintf(stderr, "usage: %s [--] <input.dna3> %s\n", tool.name, tool.output);
        return;
    }
    std::fprintf(stderr,
                 "usage: %s [%sN] [--] <input.dna3> %s\n"
                 "  %sN writes the fragment's mix region set at position N, 0 the first authored (default 0); given\n"
                 "  more than once, the last wins\n",
                 tool.name,
                 kSetIndexFlag,
                 tool.output,
                 kSetIndexFlag);
}

inline bool takeSetIndex(const char* tool, const char* value, ExportOptions* options) {
    char* end = nullptr;
    const unsigned long index = std::strtoul(value, &end, 10);
    if (*value < '0' || *value > '9' || *end != '\0' || index > 0xFFFFul) {
        std::fprintf(stderr, "%s: %s needs a number from 0 to 65535\n", tool, kSetIndexFlag);
        return false;
    }
    options->config.setIndex = static_cast<std::uint16_t>(index);
    return true;
}

const ToolOption<ExportOptions> kSetIndexOption{kSetIndexFlag, ToolOption<ExportOptions>::Form::Value, takeSetIndex};

inline int runExport(const ExportTool& tool, const ExportOptions& options) {
    const std::string& inputPath = options.paths[0];
    const std::string& outputPath = options.paths[1];
    std::vector<char> dna3Bytes;
    if (!readFileBytes(inputPath, &dna3Bytes)) {
        std::fprintf(stderr, "%s: cannot read %s\n", tool.name, inputPath.c_str());
        return 1;
    }

    Report loss;
    const auto output = pma::makeScoped<trio::MemoryStream>();
    if (!tool.transcoder(av::ConstArrayView<char>{dna3Bytes.data(), dna3Bytes.size()},
                         output.get(),
                         &loss,
                         &options.config,
                         nullptr)) {
        print(loss, tool.name, stderr);
        std::fprintf(stderr, "%s: conversion failed\n", tool.name);
        return 1;
    }
    if (!writeFileFromStream(outputPath, output.get())) {
        std::fprintf(stderr, "%s: cannot write %s\n", tool.name, outputPath.c_str());
        return 1;
    }
    print(loss, tool.name, stderr);

    N2IO_IGNORE_USELESS_CAST_PUSH
    const std::size_t written = static_cast<std::size_t>(output->size());
    N2IO_IGNORE_USELESS_CAST_POP
    std::fprintf(stdout,
                 "%s: wrote %s (%zu bytes, %zu LOSS)\n",
                 tool.name,
                 outputPath.c_str(),
                 written,
                 loss.numEntries(Report::Type::Loss));
    return 0;
}

}  // namespace impl

inline int runExportTool(const ExportTool& tool, int argc, char** argv) {
    impl::ExportOptions options;
    const av::ConstArrayView<impl::ToolOption<impl::ExportOptions>> table{&impl::kSetIndexOption, tool.picksSet ? 1u : 0u};
    if (!impl::parseToolOptions(tool.name, table, argc, argv, &options)) {
        impl::printExportUsage(tool);
        return 1;
    }
    return impl::runExport(tool, options);
}

}  // namespace dna3tools
