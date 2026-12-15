// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/system/simd/SIMD.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Types.h>

#include <cstddef>
#include <type_traits>

namespace rl5 {

// The trimd vector types rl5 instantiates tdm over.
template<typename T>
struct IsLaneVector : std::false_type {};

template<typename T, trimd::FPModel Mode, typename TMeta>
struct IsLaneVector<trimd::scalar::T32<T, Mode, TMeta>> : std::true_type {};

template<typename T, trimd::FPModel Mode, typename TMeta>
struct IsLaneVector<trimd::scalar::T128<T, Mode, TMeta>> : std::true_type {};

template<typename T128>
struct IsLaneVector<trimd::fallback::T256<T128>> : std::true_type {};

template<typename T256>
struct IsLaneVector<trimd::fallback::T512<T256>> : std::true_type {};

#ifdef TRIMD_ENABLE_SSE
template<trimd::FPModel Mode, std::size_t Lanes, typename TMeta>
struct IsLaneVector<trimd::sse::TF128<Mode, Lanes, TMeta>> : std::true_type {};
#endif  // TRIMD_ENABLE_SSE

#ifdef TRIMD_ENABLE_AVX
template<trimd::FPModel Mode, typename TMeta>
struct IsLaneVector<trimd::avx::TF256<Mode, TMeta>> : std::true_type {};
#endif  // TRIMD_ENABLE_AVX

#ifdef TRIMD_ENABLE_AVX512
template<trimd::FPModel Mode, typename TMeta>
struct IsLaneVector<trimd::avx512::TF512<Mode, TMeta>> : std::true_type {};
#endif  // TRIMD_ENABLE_AVX512

#ifdef TRIMD_ENABLE_NEON
template<trimd::FPModel Mode, std::size_t Lanes, typename TMeta>
struct IsLaneVector<trimd::neon::TF128<Mode, Lanes, TMeta>> : std::true_type {};
#endif  // TRIMD_ENABLE_NEON

}  // namespace rl5

namespace tdm {

// A trimd lane vector as a tdm element: a comparison of two yields the vector itself as the mask, a form holding one
// value (scalar::T32 and every Lanes 1 form) is not wide and `value` reads it. The math is the vector's own, called
// qualified at namespace trimd and directly: a forwarder level in between changed MSVC's register allocation inside
// the kernels' per-order conversion bodies (RBF, twist and swing).
template<typename T>
struct element<T, typename std::enable_if<rl5::IsLaneVector<T>::value>::type> {
    using vector = T;
    using type = typename T::value_type;
    using mask = T;
    static constexpr bool wide = (T::size() > 1ul);

    static FORCE_INLINE type value(const vector& v) {
        return v.value();
    }

    static FORCE_INLINE vector select(const vector& m, const vector& a, const vector& b) {
        return trimd::select(m, a, b);
    }

    static FORCE_INLINE vector abs(const vector& v) {
        return trimd::abs(v);
    }

    static FORCE_INLINE vector sqrt(const vector& v) {
        return trimd::sqrt(v);
    }

    static FORCE_INLINE vector sin(const vector& v) {
        return trimd::sin(v);
    }

    static FORCE_INLINE vector cos(const vector& v) {
        return trimd::cos(v);
    }

    static FORCE_INLINE vector asin(const vector& v) {
        return trimd::asin(v);
    }

    static FORCE_INLINE vector acos(const vector& v) {
        return trimd::acos(v);
    }

    static FORCE_INLINE vector copysign(const vector& magnitude, const vector& sign) {
        return trimd::copysign(magnitude, sign);
    }

    static FORCE_INLINE vector atan2(const vector& y, const vector& x) {
        return trimd::atan2(y, x);
    }
};

}  // namespace tdm
