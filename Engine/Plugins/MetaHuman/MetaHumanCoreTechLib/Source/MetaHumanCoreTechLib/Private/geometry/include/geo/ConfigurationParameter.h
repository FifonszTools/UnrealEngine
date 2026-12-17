// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Configuration.h>

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <string>
#include <stdexcept>
#include <typeinfo>
#include <variant>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

namespace detail
{

typedef std::variant<bool, int, float, double, std::string, Configuration> ConfigurationParameterVariant;

// Whole-string number parsing that never throws. Not std::stoi/stof/stod: their exceptions are thrown inside the C++ library, and on
// Mac a catch in this module does not match them (the editor aborts); callers report a failure with CARBON_CRITICAL instead.
// Stricter than std::sto*: no leading whitespace and no trailing characters ("12abc" is rejected, not read as 12).
inline bool ParseWhole(const std::string& text, int& out)
{
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const char* const first = (begin != end && *begin == '+') ? begin + 1 : begin; // std::stoi accepted a leading '+'
    if (first != begin && first != end && *first == '-')
    {
        return false; // "+-3": std::stoi rejected it too
    }
    int value = 0;
    const std::from_chars_result result = std::from_chars(first, end, value);
    if (first == end || result.ec != std::errc() || result.ptr != end)
    {
        return false;
    }
    out = value;
    return true;
}

// std::strtof / std::strtod (floating-point std::from_chars is not available on every Apple deployment target); locale-dependent like std::stod
template <typename T>
inline bool ParseWholeFloatingPoint(const std::string& text, T& out)
{
    if (text.empty() || std::isspace(static_cast<unsigned char>(text.front())))
    {
        return false;
    }
    char* end = nullptr;
    errno = 0;
    T value{};
    if constexpr (std::is_same_v<T, float>)
    {
        value = std::strtof(text.c_str(), &end);
    }
    else
    {
        value = std::strtod(text.c_str(), &end);
    }
    if (end != text.c_str() + text.size() || errno == ERANGE)
    {
        return false;
    }
    out = value;
    return true;
}
inline bool ParseWhole(const std::string& text, float& out) { return ParseWholeFloatingPoint(text, out); }
inline bool ParseWhole(const std::string& text, double& out) { return ParseWholeFloatingPoint(text, out); }

template <typename T> inline bool IsType(const ConfigurationParameterVariant& value) { return std::holds_alternative<T>(value); }

template <typename T> inline T& Value(ConfigurationParameterVariant& value)
{
    if (std::holds_alternative<T>(value)) { return std::get<T>(value); }
#if defined(WITH_EDITOR)
    else { CARBON_CRITICAL("Not a valid config parameter type"); }
#else
    else { CARBON_CRITICAL("Not a config parameter of type {}", typeid(T).name()); }
#endif
}

template <typename T> inline const T& Value(const ConfigurationParameterVariant& value)
{
    if (std::holds_alternative<T>(value)) { return std::get<T>(value); }
#if defined(WITH_EDITOR)
    else { CARBON_CRITICAL("Not a valid config parameter type"); }
#else
    else { CARBON_CRITICAL("Not a config parameter of type {}", typeid(T).name()); }
#endif
}

inline std::string AsString(const ConfigurationParameterVariant& value)
{
    return std::visit([](auto&& arg) {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, int> )
                {
                    return std::to_string(arg);
                }
                else if constexpr (std::is_same_v<T, float> )
                {
                    return std::to_string(arg);
                }
                else if constexpr (std::is_same_v<T, double> )
                {
                    return std::to_string(arg);
                }
                else if constexpr (std::is_same_v<T, bool> )
                {
                    return std::string(arg ? "True" : "False");
                }
                else if constexpr (std::is_same_v<T, std::string> )
                {
                    return arg;
                }
                else if constexpr (std::is_same_v<T, Configuration> )
                {
                    static_assert("cannot retrieve sub configuration as string");
                    return std::string();
                }
                else
                {
                    static_assert(TITAN_NAMESPACE::always_false<T>::value, "non-exhaustive visitor!");
                    return std::string();
                }
            }, value);
}

} // namespace detail

class ConfigurationParameter
{
public:
#if defined(_MSC_VER) && defined(_M_ARM64EC)
#pragma warning(push)
#pragma warning(disable : 4702) // warning C4702: unreachable code
#endif
    ConfigurationParameter() : m_value(int(0)), m_rangeStart(int(0)), m_rangeEnd(int(0))
    {
        CARBON_CRITICAL("Creating config parameter of invalid type");
    }
#if defined(_MSC_VER) && defined(_M_ARM64EC)
#pragma warning(pop)
#endif

    explicit ConfigurationParameter(bool value) : m_value(value), m_rangeStart(int(0)), m_rangeEnd(int(0))
    {}

    explicit ConfigurationParameter(int value, int rangeStart = 0, int rangeEnd = 1) : m_value(value), m_rangeStart(rangeStart), m_rangeEnd(rangeEnd)
    {}

    explicit ConfigurationParameter(float value, float rangeStart = 0.0f, float rangeEnd = 1.0f) : m_value(value), m_rangeStart(rangeStart),
        m_rangeEnd(rangeEnd)
    {}

    explicit ConfigurationParameter(double value, double rangeStart = 0.0, double rangeEnd = 1.0) : m_value(value), m_rangeStart(rangeStart), m_rangeEnd(
            rangeEnd)
    {}

    explicit ConfigurationParameter(const std::string& value) : m_value(value), m_rangeStart(int(0)), m_rangeEnd(int(0))
    {}

    explicit ConfigurationParameter(const char* value) : ConfigurationParameter(std::string(value))
    {}

    explicit ConfigurationParameter(Configuration value) : m_value(value), m_rangeStart(int(0)), m_rangeEnd(int(0))
    {}

    void Set(const std::string& value)
    {
        if (std::holds_alternative<bool>(m_value))
        {
            if ((value == "True") || (value == "true") || (value == "Yes") || (value == "yes"))
            {
                m_value = true;
            }
            else if ((value == "False") || (value == "false") || (value == "No") || (value == "no"))
            {
                m_value = false;
            }
            else
            {
                CARBON_CRITICAL("config value \"{}\" cannot be converted to bool", value);
            }
        }
        else if (std::holds_alternative<int>(m_value))
        {
            SetNumber<int>(value, "an integer");
        }
        else if (std::holds_alternative<float>(m_value))
        {
            SetNumber<float>(value, "a float");
        }
        else if (std::holds_alternative<double>(m_value))
        {
            SetNumber<double>(value, "a double");
        }
        else if (std::holds_alternative<std::string>(m_value))
        {
            m_value = value;
        }
        else
        {
            LOG_WARNING("cannot set a config parameter of type \"Configuration\"");
        }
    }

    void Set(float value)
    {
        if (std::holds_alternative<float>(m_value)) { m_value = float(value); }
        else if (std::holds_alternative<double>(m_value)) { m_value = (double)value; }
        else { CARBON_CRITICAL("Not a config parameter of type float"); }
    }

    void Set(double value)
    {
        if (std::holds_alternative<double>(m_value)) { m_value = value; }
        else if (std::holds_alternative<float>(m_value)) { m_value = (float)value; }
        else { CARBON_CRITICAL("Not a config parameter of type double"); }
    }

    void Set(int value)
    {
        if (std::holds_alternative<int>(m_value)) { m_value = value; }
        else { CARBON_CRITICAL("Not a config parameter of type integer"); }
    }

    void Set(bool value)
    {
        if (std::holds_alternative<bool>(m_value)) { m_value = value; }
        else { CARBON_CRITICAL("Not a config parameter of type bool"); }
    }

    template <class T>
    const T& Value() const
    {
        using base_type = typename std::remove_cv<typename std::remove_reference<T>::type>::type;
        return detail::Value<base_type>(m_value);
    }

    template <class T> /* */T& Value() /* */
    {
        using base_type = typename std::remove_cv<typename std::remove_reference<T>::type>::type;
        if (!std::holds_alternative<T>(m_value))
        {
#if defined(WITH_EDITOR)
            CARBON_CRITICAL("parameter \"{}\" does not hold value of correct type", m_name);
#else
            CARBON_CRITICAL("parameter \"{}\" does not hold value {} (instead it has {})", m_name, typeid(T).name(), AsString());
#endif
        }
        return detail::Value<base_type>(m_value);
    }


    template <class T>
    ConfigurationParameter& operator=(const T& v) { Set(v); return *this; }

    //! @returns String representation of the underlying value. It does not support the Configuration type.
    std::string AsString() const { return detail::AsString(m_value); }

    template <class T>
    std::pair<T, T> Range() const { return std::pair<T, T>(std::get<T>(m_rangeStart), std::get<T>(m_rangeEnd)); }

    template <class T>
    bool IsType() const { return detail::IsType<T>(m_value); }

    ConfigurationParameter& operator[](const std::string& name)
    {
        if (std::holds_alternative<Configuration>(m_value)) { return std::get<Configuration>(m_value)[name]; }
        else { CARBON_CRITICAL("Not a config parameter of type Configuration - cannot access an element with name \"{}\".", name); }
    }

    const ConfigurationParameter& operator[](const std::string& name) const
    {
        if (std::holds_alternative<Configuration>(m_value)) { return std::get<Configuration>(m_value)[name]; }
        else { CARBON_CRITICAL("Not a config parameter of type Configuration - cannot access an element with name \"{}\".", name); }
    }

    ConfigurationParameter& operator[](const char* name)
    {
        if (std::holds_alternative<Configuration>(m_value)) { return std::get<Configuration>(m_value)[name]; }
        else { CARBON_CRITICAL("Not a config parameter of type Configuration - cannot access an element with name \"{}\".", name); }
    }

    const ConfigurationParameter& operator[](const char* name) const
    {
        if (std::holds_alternative<Configuration>(m_value)) { return std::get<Configuration>(m_value)[name]; }
        else { CARBON_CRITICAL("Not a config parameter of type Configuration - cannot access an element with name \"{}\".", name); }
    }

private:
    // a value that is not entirely a number fails with CARBON_CRITICAL (a std::runtime_error thrown in this module; see detail::ParseWhole)
    template <typename T>
    void SetNumber(const std::string& value, const char* typeName)
    {
        T number{};
        if (!detail::ParseWhole(value, number))
        {
            CARBON_CRITICAL("config value \"{}\" is not {}", value, typeName); // (no parameter name: m_name is not set in this module)
        }
        m_value = number;
    }

    //! the parameter name
    std::string m_name;

    //! the parameter value
    detail::ConfigurationParameterVariant m_value;

    //! the range of the parameter value in [m_rangeStart, m_rangeEnd]. Note that the end of the range is included.
    std::variant<int, float, double> m_rangeStart;
    std::variant<int, float, double> m_rangeEnd;
};

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)

// The nls copy of this header was removed; these keep the TITAN_NAMESPACE names working.
CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

using geo::ConfigurationParameter;

namespace detail
{

using geo::detail::ConfigurationParameterVariant;
using geo::detail::IsType;
using geo::detail::Value;
using geo::detail::AsString;

} // namespace detail

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
