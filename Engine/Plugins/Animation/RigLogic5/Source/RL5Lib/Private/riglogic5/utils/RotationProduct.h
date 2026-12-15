// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/utils/Dual.h"
#include "riglogic5/utils/Macros.h"

#include <tdm/Quat.h>

#include <cstddef>

namespace rl5 {

// A quaternion of four values, x y z w, as constants over N inputs.
template<typename T, std::size_t N>
FORCE_INLINE tdm::quat<Dual<T, N>> held(const typename Dual<T, N>::Value* q) {
    using Element = Dual<T, N>;
    return tdm::quat<Element>{Element{q[0]}, Element{q[1]}, Element{q[2]}, Element{q[3]}};
}

// `q` at its values alone, a constant no input moves.
template<typename T, std::size_t N>
FORCE_INLINE tdm::quat<Dual<T, N>> held(const tdm::quat<Dual<T, N>>& q) {
    const typename Dual<T, N>::Value values[4] = {q.x.value, q.y.value, q.z.value, q.w.value};
    return held<T, N>(values);
}

// `q` at its values alone over the element its Dual runs over, tdm's product over which is that element's own.
template<typename T, std::size_t N>
FORCE_INLINE tdm::quat<T> valueOf(const tdm::quat<Dual<T, N>>& q) {
    return tdm::quat<T>{T{q.x.value}, T{q.y.value}, T{q.z.value}, T{q.w.value}};
}

// The product of the rotations multiplied into a quaternion slot one after another, each on the left of those before
// it, r[K - 1] * ... * r[0], every factor carrying its slopes over its own inputs, as many as it has: over one
// factor's inputs it is the later factors' product times that factor times the earlier factors' product, tdm's product
// over the three. Two walks of the factors give it: `multiplyIn` from the first to the last, which leaves the whole
// product's value, then `productOver` from the last to the first.

// `factor` multiplied into `product`, the product of the factors before it, which `earlier` keeps as x y z w.
template<typename T, std::size_t N>
FORCE_INLINE void multiplyIn(const tdm::quat<Dual<T, N>>& factor, tdm::quat<T>* product, typename Dual<T, N>::Value* earlier) {
    earlier[0] = tdm::element<T>::value(product->x);
    earlier[1] = tdm::element<T>::value(product->y);
    earlier[2] = tdm::element<T>::value(product->z);
    earlier[3] = tdm::element<T>::value(product->w);
    *product = valueOf(factor) * *product;
}

// The whole product with its slopes over `factor`'s inputs: `later`, the product of the factors after it, the
// identity at the last, times the factor times `earlier`, what multiplyIn kept at it; `later` then takes the factor.
template<typename T, std::size_t N>
FORCE_INLINE tdm::quat<Dual<T, N>> productOver(const tdm::quat<Dual<T, N>>& factor,
                                               const typename Dual<T, N>::Value* earlier,
                                               tdm::quat<T>* later) {
    const typename Dual<T, N>::Value after[4] = {tdm::element<T>::value(later->x),
                                                 tdm::element<T>::value(later->y),
                                                 tdm::element<T>::value(later->z),
                                                 tdm::element<T>::value(later->w)};
    const tdm::quat<Dual<T, N>> over = held<T, N>(after) * factor * held<T, N>(earlier);
    *later = *later * valueOf(factor);
    return over;
}

}  // namespace rl5
