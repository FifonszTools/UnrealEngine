// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Common.h>

#if defined(USE_FMT_FORMAT)
    #include <fmt/format.h>
#else
    #include <cctype>
    #include <functional>
    #include <iomanip>
    #include <limits>
    #include <sstream>
    #include <vector>
#endif

/**
 * Extremely basic implementation of c++20/libfmt formatting. Only supports placeholders as {}.
 * The purpose of this implementation is to minimize 3rd party dependencies.
 * If we can use libfmt, or if c++20 format support is available, then i would recommend using that.
 */

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::fmt)

// ! Trivial to_string implementation. Compared to std::to_string this prints out floating point in full precision.
template<typename T>
inline std::string to_string(const T& value) {
    std::ostringstream s;
    if constexpr (std::is_floating_point<T>::value) {
        // set maximum precision for floating point so that subsequent parsing gives the exact same result
        s << std::setprecision(std::numeric_limits<T>::max_digits10) << std::noshowpoint;
        s << value;
    } else if constexpr (std::is_enum<T>::value) {
        s << int(value);
    } else {
        s << value;
    }
    return s.str();
}

// ! Specialization for bool type
template<> inline std::string to_string<bool>(const bool& value) {
    return value ? "true" : "false";
}

#if defined(USE_FMT_FORMAT)  // use fmt implementation of format() and print()

    template<typename ... Types>
    std::string format(Types&& ... args) {
        return ::fmt::format(args ...);
    }

    template<typename ... Types>
    void print(Types&& ... args) {
        ::fmt::print(args ...);
    }

#else // use internal basic implementation of format() and print()
      // [supports {} and {:spec} placeholders, e.g. {:.4f}, {:.1f}, {:d}, {:x}]

    // ! Format a single argument with a libfmt-style spec (everything after the colon).
    //   Supported: optional precision ".N" plus an optional type char (f/F/e/E/x/X/o).
    //   Unknown specs are tolerated and fall back to default streaming.
    template<typename T>
    inline std::string FormatArg(const T& value, const std::string& spec) {
        if (spec.empty()) { return to_string(value); }

        std::ostringstream s;
        size_t i = 0;

        if (i < spec.size() && spec[i] == '.') {
            ++i;
            int precision = 0;
            while (i < spec.size() && std::isdigit(static_cast<unsigned char>(spec[i]))) {
                precision = precision * 10 + (spec[i] - '0');
                ++i;
            }
            s << std::setprecision(precision);
        }

        char type = (i < spec.size()) ? spec[i] : '\0';
        switch (type) {
            case 'f':           s << std::fixed; break;
            case 'F':           s << std::fixed << std::uppercase; break;
            case 'e':           s << std::scientific; break;
            case 'E':           s << std::scientific << std::uppercase; break;
            case 'x':           s << std::hex; break;
            case 'X':           s << std::hex << std::uppercase; break;
            case 'o':           s << std::oct; break;
            case '\0':
                // No explicit type: if a precision was given, default to fixed for floats.
                if (spec.find('.') != std::string::npos) { s << std::fixed; }
                break;
            default: break; // unsupported spec char -> default streaming
        }

        if constexpr (std::is_enum<T>::value) {
            s << static_cast<int>(value);
        } else {
            s << value;
        }
        return s.str();
    }

    template<typename ... Types>
    std::string BasicFormat(const std::string& str, Types&& ... args) {
        std::vector<std::function<std::string(const std::string&)>> formatters{
            [&args](const std::string& spec) -> std::string { return FormatArg(args, spec); }...
        };

        std::string output;
        output.reserve(str.size());

        // Append a literal substring [start, end) of @p s to `output`, collapsing any
        // '}}' pairs into a single '}' so brace-escape behaviour matches fmt
        // (mirroring the '{{' -> '{' handling below).
        auto appendLiteral = [&output](const std::string& s, size_t start, size_t end) {
            for (size_t k = start; k < end; ++k) {
                if (s[k] == '}' && k + 1 < end && s[k + 1] == '}') {
                    output.push_back('}');
                    ++k;
                } else {
                    output.push_back(s[k]);
                }
            }
        };
        size_t pos = 0;
        size_t itemIndex = 0;
        while (pos < str.size()) {
            size_t open = str.find('{', pos);
            if (open == std::string::npos) {
                appendLiteral(str, pos, str.size());
                break;
            }
            // {{ -> literal '{'
            if (open + 1 < str.size() && str[open + 1] == '{') {
                appendLiteral(str, pos, open);
                output.push_back('{');
                pos = open + 2;
                continue;
            }
            size_t close = str.find('}', open + 1);
            if (close == std::string::npos) {
                throw std::logic_error("BasicFormat: unmatched '{'");
            }
            appendLiteral(str, pos, open);

            std::string spec;
            if (close > open + 1) {
                // contents are either empty, "name", or ":spec" (we ignore positional/named refs)
                size_t colon = str.find(':', open + 1);
                if (colon != std::string::npos && colon < close) {
                    spec.assign(str, colon + 1, close - colon - 1);
                }
            }

            if (itemIndex >= formatters.size()) {
                throw std::logic_error("BasicFormat: missing argument");
            }
            output.append(formatters[itemIndex](spec));
            ++itemIndex;
            pos = close + 1;
        }

        if (itemIndex != formatters.size()) {
            throw std::logic_error("BasicFormat: too many arguments");
        }
        return output;
    }

    inline std::string format() { return {}; }

    template<typename ... Types>
    std::string format(Types&& ... args) {
        return BasicFormat(args ...);
    }

    template<typename ... Types>
    void print(Types&& ... args) {
        printf("%s", format(args ...).c_str());
    }

#endif

CARBON_NAMESPACE_END(TITAN_NAMESPACE::fmt)
