// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <arrayview/ArrayView.h>

#include <n2io/Macros.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdio>
#include <cstring>
N2IO_IGNORE_STDLIB_WARNINGS_POP

// What the conversion tools share - the import tools of ImportTool.h and the
// export tools of ExportTool.h: a command line of options and two paths, the
// input and the output, and the print rule - a run prints its report's
// entries once its output stands, and a refused run prints the refusal
// alone.

namespace dna3tools {

namespace impl {

// One option of a tool, over the options struct `TOptions` it is taken into.
template<typename TOptions>
struct ToolOption {
    // How an argument states the option: Flag by its name alone, Value by
    // its name - spelled with the '=' it ends in - and a value, FlagOrValue
    // by its name alone or by its name, '=' and a value.
    enum class Form {
        Flag,
        Value,
        FlagOrValue
    };

    // Begins with "--".
    const char* name;
    Form form;
    // Takes the option into `options`, `value` null where the argument
    // states none. False, by a sentence under `tool`, for a value the
    // option does not take.
    bool (*take)(const char* tool, const char* value, TOptions* options);
};

// The arguments of `argv` behind its first taken into `options` over
// `table`: each that begins with "--" is the option of the table it states,
// "--" alone ends the options, and every other one, and each behind that
// end, is appended to `options->paths`. False for an argument stating no
// option of the table and for one whose value its option refuses, each by a
// sentence under `tool`, for other than two paths, and for a null `options`.
template<typename TOptions>
bool
parseToolOptions(const char* tool, av::ConstArrayView<ToolOption<TOptions>> table, int argc, char** argv, TOptions* options) {
    using Form = typename ToolOption<TOptions>::Form;
    if (options == nullptr) {
        return false;
    }
    bool optionsEnded = false;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (!optionsEnded && std::strcmp(arg, "--") == 0) {
            optionsEnded = true;
            continue;
        }
        if (optionsEnded || std::strncmp(arg, "--", 2u) != 0) {
            options->paths.push_back(arg);
            continue;
        }
        const ToolOption<TOptions>* stated = nullptr;
        const char* value = nullptr;
        for (const ToolOption<TOptions>& option : table) {
            const std::size_t length = std::strlen(option.name);
            if (std::strncmp(arg, option.name, length) != 0) {
                continue;
            }
            const char* rest = arg + length;
            if (option.form == Form::Value) {
                stated = &option;
                value = rest;
            } else if (*rest == '\0') {
                stated = &option;
            } else if ((option.form == Form::FlagOrValue) && (*rest == '=')) {
                stated = &option;
                value = rest + 1u;
            }
            if (stated != nullptr) {
                break;
            }
        }
        if (stated == nullptr) {
            std::fprintf(stderr, "%s: unknown option %s\n", tool, arg);
            return false;
        }
        if (!stated->take(tool, value, options)) {
            return false;
        }
    }
    return options->paths.size() == 2u;
}

}  // namespace impl

}  // namespace dna3tools
