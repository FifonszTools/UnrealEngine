// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/utils/Macros.h"

#include <tdm/Types.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace rl5 {

// A value with its derivatives over N inputs, every operation on it carrying the chain rule: a function written over
// its element type and run over a Dual answers its Jacobian beside its value, row `tangents` of each result, of the
// arm every selection in it took at that value. TDM's rotation conversions are such functions (tdm::element below), so
// a conversion's Jacobian is the conversion's own code run once more and no formula of it is written a second time.
// T is the element the function runs over and `Value`, its arithmetic type, what the value and the slopes are held in:
// an arithmetic type is its own, and under a lane vector's one-lane form every symbol over the Dual carries that
// lane's floating point model, so each arm's kernel TU compiles its own.
// A tangent is plain arithmetic: where the function is not differentiable (a root or an arcsine at the end of its
// domain) or its slope is past Value's range it is the infinity or the NaN the arithmetic yields, never a value chosen
// for it, and `isFinite` tells it, by which no module stores one; and it is as accurate as arithmetic over Value, so
// over float it loses digits where the function cancels. Measured on tdm::pow near the identity:
// its partial over w alone, off the unit sphere, is off by 6.3e-04 at a swing of 1.2 degrees; the tangents along a unit
// quaternion's motion are not affected.
template<typename T, std::size_t N>
struct Dual {
    using Value = typename tdm::element<T>::type;

    Value value;
    Value tangents[N];  // per input: d(value) / d(input)  [0.5 0 -2 0]

    Dual() :
        value{} {
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] = Value{};
        }
    }

    // A constant: no input moves it.
    explicit Dual(Value value_) :
        value{value_} {
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] = Value{};
        }
    }

    // Input `index` of the N, at `value_`.
    static Dual input(Value value_, std::size_t index) {
        Dual result{value_};
        result.tangents[index] = static_cast<Value>(1);
        return result;
    }

    // `value_`, a function of this value alone whose derivative over it is `slope`.
    Dual chained(Value value_, Value slope) const {
        Dual result{value_};
        for (std::size_t i = 0ul; i < N; ++i) {
            result.tangents[i] = slope * tangents[i];
        }
        return result;
    }

    Dual operator-() const {
        return chained(-value, static_cast<Value>(-1));
    }

    Dual& operator+=(const Dual& rhs) {
        value += rhs.value;
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] += rhs.tangents[i];
        }
        return *this;
    }

    Dual& operator-=(const Dual& rhs) {
        value -= rhs.value;
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] -= rhs.tangents[i];
        }
        return *this;
    }

    // `rhs` may be this value itself: the tangents are formed from the values as they stand before the product's.
    Dual& operator*=(const Dual& rhs) {
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] = tangents[i] * rhs.value + value * rhs.tangents[i];
        }
        value *= rhs.value;
        return *this;
    }

    // Over itself the quotient is one and its tangents zero, whichever value the divisor is read at.
    Dual& operator/=(const Dual& rhs) {
        value /= rhs.value;
        for (std::size_t i = 0ul; i < N; ++i) {
            tangents[i] = (tangents[i] - value * rhs.tangents[i]) / rhs.value;
        }
        return *this;
    }
};

template<typename T, std::size_t N>
Dual<T, N> operator+(Dual<T, N> lhs, const Dual<T, N>& rhs) {
    lhs += rhs;
    return lhs;
}

template<typename T, std::size_t N>
Dual<T, N> operator-(Dual<T, N> lhs, const Dual<T, N>& rhs) {
    lhs -= rhs;
    return lhs;
}

template<typename T, std::size_t N>
Dual<T, N> operator*(Dual<T, N> lhs, const Dual<T, N>& rhs) {
    lhs *= rhs;
    return lhs;
}

template<typename T, std::size_t N>
Dual<T, N> operator/(Dual<T, N> lhs, const Dual<T, N>& rhs) {
    lhs /= rhs;
    return lhs;
}

// A comparison decides on the values, as the function run over the element type decides.
template<typename T, std::size_t N>
bool operator<(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value < rhs.value;
}

template<typename T, std::size_t N>
bool operator<=(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value <= rhs.value;
}

template<typename T, std::size_t N>
bool operator>(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value > rhs.value;
}

template<typename T, std::size_t N>
bool operator>=(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value >= rhs.value;
}

template<typename T, std::size_t N>
bool operator==(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value == rhs.value;
}

template<typename T, std::size_t N>
bool operator!=(const Dual<T, N>& lhs, const Dual<T, N>& rhs) {
    return lhs.value != rhs.value;
}

// Whether a squared length is one a rotation can be normalized or divided by with slopes: a positive normal number,
// which one under the least normal, zero included, one past the largest and no number are not. Judged on the bits,
// as isFinite is: a fast floating point model answers a comparison with no number as it likes, and drops it as finite.
// The three are forced inline, as every bit helper the kernels of every set call: a copy one TU emitted would be one
// symbol for every set, the linker keeping any set's.
FORCE_INLINE bool hasLength(float length2) {
    std::uint32_t bits;
    std::memcpy(&bits, &length2, sizeof(bits));
    return (bits - 0x00800000u) < 0x7F000000u;
}

FORCE_INLINE bool isFinite(float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7FFFFFFFu) < 0x7F800000u;
}

FORCE_INLINE bool isNoNumber(float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7FFFFFFFu) > 0x7F800000u;
}

// Whether the value and every slope of it are finite numbers. Counted, with no way out at the first that is not: one
// pass a compiler takes several slopes at a time.
template<typename T, std::size_t N>
bool isFinite(const Dual<T, N>& dual) {
    std::size_t finite = isFinite(dual.value) ? 1ul : 0ul;
    for (std::size_t i = 0ul; i < N; ++i) {
        finite += isFinite(dual.tangents[i]) ? 1ul : 0ul;
    }
    return finite == N + 1ul;
}

}  // namespace rl5

namespace tdm {

// A Dual as a TDM element over T's arithmetic type. Wide, though it holds one value: the forms TDM keeps for an
// element that is not wide compute on `value` alone and rebuild the element from it (tdm::pow), which would drop the
// tangents, where the selecting forms run every arm over the element and keep the one the mask names, tangents and
// all.
template<typename T, std::size_t N>
struct element<rl5::Dual<T, N>, void> {
    using type = typename element<T>::type;
    using mask = bool;
    static constexpr bool wide = true;

    static type value(const rl5::Dual<T, N>& v) {
        return v.value;
    }

    static rl5::Dual<T, N> select(mask m, const rl5::Dual<T, N>& a, const rl5::Dual<T, N>& b) {
        return m ? a : b;
    }

    // A zero of either sign is on the positive side, here and where `copysign` reads a sign: TDM's polynomial forms
    // take a magnitude and give its sign back - fastasin by a comparison with zero, fastatan2 by `copysign` for y and
    // by `copysign` of one for x - and under this one reading each keeps its slope through a zero of either sign.
    static rl5::Dual<T, N> abs(const rl5::Dual<T, N>& v) {
        return v.chained(std::abs(v.value), (v.value < type{}) ? static_cast<type>(-1) : static_cast<type>(1));
    }

    static rl5::Dual<T, N> sqrt(const rl5::Dual<T, N>& v) {
        const type root = std::sqrt(v.value);
        return v.chained(root, static_cast<type>(0.5) / root);
    }

    // The magnitude's absolute value under a sign on the positive side of zero, its negative under one on the other;
    // the sign's own value moves nothing. The value is std::copysign's but for a sign of negative zero, read as
    // positive: the arctangent of a y of negative zero behind a negative x is then the positive half turn, the same
    // rotation.
    static rl5::Dual<T, N> copysign(const rl5::Dual<T, N>& magnitude, const rl5::Dual<T, N>& sign) {
        const rl5::Dual<T, N> positive = abs(magnitude);
        return (sign.value < type{}) ? -positive : positive;
    }

    static rl5::Dual<T, N> sin(const rl5::Dual<T, N>& v) {
        return v.chained(std::sin(v.value), std::cos(v.value));
    }

    static rl5::Dual<T, N> cos(const rl5::Dual<T, N>& v) {
        return v.chained(std::cos(v.value), -std::sin(v.value));
    }

    static rl5::Dual<T, N> asin(const rl5::Dual<T, N>& v) {
        return v.chained(std::asin(v.value), static_cast<type>(1) / std::sqrt(static_cast<type>(1) - v.value * v.value));
    }

    static rl5::Dual<T, N> acos(const rl5::Dual<T, N>& v) {
        return v.chained(std::acos(v.value), static_cast<type>(-1) / std::sqrt(static_cast<type>(1) - v.value * v.value));
    }

    static rl5::Dual<T, N> atan2(const rl5::Dual<T, N>& y, const rl5::Dual<T, N>& x) {
        const type length2 = x.value * x.value + y.value * y.value;
        rl5::Dual<T, N> result{std::atan2(y.value, x.value)};
        for (std::size_t i = 0ul; i < N; ++i) {
            result.tangents[i] = (x.value * y.tangents[i] - y.value * x.tangents[i]) / length2;
        }
        return result;
    }
};

}  // namespace tdm
