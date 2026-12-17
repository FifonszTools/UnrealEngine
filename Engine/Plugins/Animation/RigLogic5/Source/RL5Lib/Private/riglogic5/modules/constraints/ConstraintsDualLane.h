// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Types.h>

#include <cstddef>

namespace rl5 {

namespace constraints {

constexpr std::size_t kSlopes = 14ul;

// The floats of a value with its slopes and its mark.
constexpr std::size_t kLaneFloats = kSlopes + 2ul;

// A value with its slopes over kSlopes inputs in the shape the lane kernel asks of a lane vector, so the kernel's
// own solve run over it answers the solve's Jacobian: sixteen floats, the value, its slopes and the mark of a root
// taken of no length. The kernel gathers a slot as `values[slot * stride + lane]`: over values that hold sixteen
// floats a slot, with a stride of sixteen and the lanes 0..15, its gather loads a slot's value with its slopes and
// its scatter stores them. A comparison yields the type itself as its mask, one for true and zero for false, as a
// lane vector's does.
template<typename TFLane>
struct DualLane {
    Dual<TFLane, kSlopes> dual;
    // Not zero where the root of a radicand that is no length entered the value: the roots the solve takes are
    // lengths (a quaternion's, the aim's, the up vector's, a chord's) and, under TDM's polynomial arcsine, the root
    // that ends its domain. Every arithmetic operation carries it, a comparison's mask does not, and a selection
    // keeps the selected side's.
    float lengthless;

    DualLane() :
        dual{},
        lengthless{} {
    }

    explicit DualLane(float value) :
        dual{value},
        lengthless{} {
    }

    DualLane(const Dual<TFLane, kSlopes>& dual_, float lengthless_) :
        dual{dual_},
        lengthless{lengthless_} {
    }

    static constexpr std::size_t size() {
        return kLaneFloats;
    }

    static constexpr std::size_t alignment() {
        return 16ul;
    }

    static DualLane mask(bool value) {
        return DualLane{value ? 1.0f : 0.0f};
    }

    bool holds() const {
        return dual.value != 0.0f;
    }

    static float carried(const DualLane& lhs, const DualLane& rhs) {
        return ((lhs.lengthless != 0.0f) || (rhs.lengthless != 0.0f)) ? 1.0f : 0.0f;
    }

    void alignedStore(float* at) const {
        at[0] = dual.value;
        for (std::size_t i = 0ul; i < kSlopes; ++i) {
            at[1ul + i] = dual.tangents[i];
        }
        at[1ul + kSlopes] = lengthless;
    }

    static DualLane fromAlignedSource(const float* at) {
        DualLane result;
        result.dual.value = at[0];
        for (std::size_t i = 0ul; i < kSlopes; ++i) {
            result.dual.tangents[i] = at[1ul + i];
        }
        result.lengthless = at[1ul + kSlopes];
        return result;
    }

    DualLane operator-() const {
        return DualLane{-dual, lengthless};
    }

    // The four compound operators are out of line: expanded at every use of the solve they cost a build 165 KiB of
    // code and a request 3 to 10 percent more instructions (measured, gcc-11, the regions off).
    RL5_NOINLINE DualLane& operator+=(const DualLane& rhs) {
        dual += rhs.dual;
        lengthless = carried(*this, rhs);
        return *this;
    }

    RL5_NOINLINE DualLane& operator-=(const DualLane& rhs) {
        dual -= rhs.dual;
        lengthless = carried(*this, rhs);
        return *this;
    }

    RL5_NOINLINE DualLane& operator*=(const DualLane& rhs) {
        dual *= rhs.dual;
        lengthless = carried(*this, rhs);
        return *this;
    }

    RL5_NOINLINE DualLane& operator/=(const DualLane& rhs) {
        dual /= rhs.dual;
        lengthless = carried(*this, rhs);
        return *this;
    }
};

template<typename TFLane>
DualLane<TFLane> operator+(DualLane<TFLane> lhs, const DualLane<TFLane>& rhs) {
    lhs += rhs;
    return lhs;
}

template<typename TFLane>
DualLane<TFLane> operator-(DualLane<TFLane> lhs, const DualLane<TFLane>& rhs) {
    lhs -= rhs;
    return lhs;
}

template<typename TFLane>
DualLane<TFLane> operator*(DualLane<TFLane> lhs, const DualLane<TFLane>& rhs) {
    lhs *= rhs;
    return lhs;
}

template<typename TFLane>
DualLane<TFLane> operator/(DualLane<TFLane> lhs, const DualLane<TFLane>& rhs) {
    lhs /= rhs;
    return lhs;
}

template<typename TFLane>
DualLane<TFLane> operator<(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual < rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator<=(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual <= rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator>(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual > rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator>=(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual >= rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator==(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual == rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator!=(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.dual != rhs.dual);
}

template<typename TFLane>
DualLane<TFLane> operator|(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.holds() || rhs.holds());
}

template<typename TFLane>
DualLane<TFLane> operator&(const DualLane<TFLane>& lhs, const DualLane<TFLane>& rhs) {
    return DualLane<TFLane>::mask(lhs.holds() && rhs.holds());
}

template<typename TFLane>
DualLane<TFLane> select(const DualLane<TFLane>& mask, const DualLane<TFLane>& a, const DualLane<TFLane>& b) {
    return mask.holds() ? a : b;
}

template<typename TFLane>
DualLane<TFLane> lanesOfNoNumber(const DualLane<TFLane>& v) {
    return DualLane<TFLane>::mask(isNoNumber(v.dual.value));
}

template<typename TFLane>
DualLane<TFLane> sqrt(const DualLane<TFLane>& v) {
    const bool none = !hasLength(v.dual.value);
    return DualLane<TFLane>{tdm::element<Dual<TFLane, kSlopes>>::sqrt(v.dual), (none || (v.lengthless != 0.0f)) ? 1.0f : 0.0f};
}

}  // namespace constraints

}  // namespace rl5

namespace tdm {

template<typename TFLane>
struct element<rl5::constraints::DualLane<TFLane>, void> {
    using lane = rl5::constraints::DualLane<TFLane>;
    using dual = element<rl5::Dual<TFLane, rl5::constraints::kSlopes>>;
    using type = float;
    using mask = lane;
    static constexpr bool wide = true;

    static type value(const lane& v) {
        return v.dual.value;
    }

    static lane select(const mask& m, const lane& a, const lane& b) {
        return rl5::constraints::select(m, a, b);
    }

    static lane abs(const lane& v) {
        return lane{dual::abs(v.dual), v.lengthless};
    }

    static lane sqrt(const lane& v) {
        return rl5::constraints::sqrt(v);
    }

    static lane copysign(const lane& magnitude, const lane& sign) {
        return lane{dual::copysign(magnitude.dual, sign.dual), lane::carried(magnitude, sign)};
    }

    static lane sin(const lane& v) {
        return lane{dual::sin(v.dual), v.lengthless};
    }

    static lane cos(const lane& v) {
        return lane{dual::cos(v.dual), v.lengthless};
    }

    static lane asin(const lane& v) {
        return lane{dual::asin(v.dual), v.lengthless};
    }

    static lane acos(const lane& v) {
        return lane{dual::acos(v.dual), v.lengthless};
    }

    static lane atan2(const lane& y, const lane& x) {
        return lane{dual::atan2(y.dual, x.dual), lane::carried(y, x)};
    }
};

}  // namespace tdm
