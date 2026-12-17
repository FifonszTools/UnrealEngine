// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/common/Common.h>
#include <carbon/common/EigenDenseBackwardsCompatible.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

/**
 * NaN and finite checks that survive fast math.
 *
 * Carbon builds with fast math (CARBON_ENABLE_FAST): -ffast-math on clang and gcc, /fp:fast on MSVC. clang's and gcc's
 * -ffast-math imply -ffinite-math-only, which lets the compiler assume no value is NaN or infinite, so std::isnan,
 * std::isfinite, Eigen's allFinite() and hasNaN(), and comparisons such as !(w > 0) can all be folded to a constant.
 * Under MSVC's /fp:fast std::isfinite still classifies, but comparisons let NaN through.
 *
 * These functions read the IEEE 754 exponent bits instead. The compilers measured (clang 18, gcc, MSVC) don't fold
 * them; a future clang could in principle fold a bit test on a value that fast-math arithmetic computed in a register,
 * and FiniteChecksTest.ComputedNaNAndInfinity is the canary for that. Use them where a check guards against bad input
 * (a value read from a file, a caller's argument, a user setting). The cost is a copy into an integer and a mask, so
 * they also fit per-element loops.
 */

//! True if @p value is neither NaN nor infinite.
template <class T>
inline bool IsFinite(T value)
{
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>, "IsFinite takes float or double");
    if constexpr (std::is_same_v<T, float>)
    {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7F800000u) != 0x7F800000u;
    }
    else
    {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7FF0000000000000ull) != 0x7FF0000000000000ull;
    }
}

//! True if @p value is a NaN (quiet or signaling, either sign).
template <class T>
inline bool IsNaN(T value)
{
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>, "IsNaN takes float or double");
    if constexpr (std::is_same_v<T, float>)
    {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7FFFFFFFu) > 0x7F800000u;
    }
    else
    {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull;
    }
}

//! True if every value in [@p values, @p values + @p count) is finite.
template <class T>
inline bool AllFinite(const T* values, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!IsFinite(values[i]))
        {
            return false;
        }
    }
    return true;
}

/**
 * True if every coefficient of the dense Eigen expression @p m is finite: the fast-math-safe form of m.allFinite().
 * Takes any dense expression (matrix, vector, array, block, map). One Eigen evaluator reads it in storage order, so a
 * product inside the expression is computed once and each other coefficient as it is read.
 */
template <class Derived>
inline bool AllFinite(const Eigen::DenseBase<Derived>& m)
{
    using Scalar = typename Derived::Scalar;
    constexpr bool rowMajor = bool(Derived::IsRowMajor);
    const Eigen::internal::evaluator<Derived> evaluator(m.derived());
    const Eigen::Index outerSize = m.outerSize();
    const Eigen::Index innerSize = m.innerSize();
    for (Eigen::Index outer = 0; outer < outerSize; ++outer)
    {
        for (Eigen::Index inner = 0; inner < innerSize; ++inner)
        {
            const Scalar value = rowMajor ? evaluator.coeff(outer, inner) : evaluator.coeff(inner, outer);
            if (!IsFinite<Scalar>(value))
            {
                return false;
            }
        }
    }
    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
