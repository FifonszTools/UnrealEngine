// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/Common.h>
#include <geo/Math.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <type_traits>
#include <vector>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE)

namespace ConvexHull2DHelper
{

/**
 * Sign (-1, 0 or 1) of the exact determinant (ax - ox) (by - oy) - (ay - oy) (bx - ox) of float coordinates, in integer
 * arithmetic (so unaffected by the floating point model): each float is m 2^e with an integer m of at most 24 bits, the
 * determinant is the sum of six products (the ox oy terms cancel), and these are summed exactly in fixed point after shifting to
 * the smallest exponent (at most 2 x 24 bits + 2 x 276 bits of exponent range, so 640 bits suffice). Returns 0 (collinear) if any
 * coordinate is infinite or not a number.
 */
inline int ExactOrientationSign(float ox, float oy, float ax, float ay, float bx, float by)
{
    // tested on the bits, as fast math may assume that std::isfinite is always true
    constexpr std::uint32_t kExponentMask = 0x7F800000u;
    for (const float value : { ox, oy, ax, ay, bx, by })
    {
        if ((std::bit_cast<std::uint32_t>(value) & kExponentMask) == kExponentMask)
        {
            return 0;
        }
    }

    constexpr int kMantissaBits = 24;
    constexpr int kLimbBits = 64;
    constexpr size_t kNumLimbs = 10;
    using Accumulator = std::array<std::uint64_t, kNumLimbs>;

    struct Term
    {
        std::int64_t mantissa;
        int exponent;
    };
    auto decompose = [](float value, std::int64_t& mantissa, int& exponent) {
            int frexpExponent = 0;
            const float fraction = std::frexp(value, &frexpExponent);
            mantissa = static_cast<std::int64_t>(std::ldexp(fraction, kMantissaBits));
            exponent = frexpExponent - kMantissaBits;
        };
    auto product = [&decompose](float u, float v, int sign) {
            Term uTerm{};
            Term vTerm{};
            decompose(u, uTerm.mantissa, uTerm.exponent);
            decompose(v, vTerm.mantissa, vTerm.exponent);
            return Term{ sign * uTerm.mantissa * vTerm.mantissa, uTerm.exponent + vTerm.exponent };
        };
    const std::array<Term, 6> terms = {
        product(ax, by, 1), product(ax, oy, -1), product(ox, by, -1), product(ay, bx, -1), product(ay, ox, 1), product(oy, bx, 1),
    };
    int minExponent = std::numeric_limits<int>::max();
    for (const Term& term : terms)
    {
        if (term.mantissa != 0)
        {
            minExponent = std::min(minExponent, term.exponent);
        }
    }

    // the positive and the negative terms are summed separately, as magnitudes, and then compared
    Accumulator positive{};
    Accumulator negative{};
    auto add = [](Accumulator& accumulator, std::uint64_t magnitude, int shift) {
            const size_t limb = static_cast<size_t>(shift / kLimbBits);
            const int bit = shift % kLimbBits;
            const std::uint64_t low = magnitude << bit;
            const std::uint64_t high = (bit == 0) ? 0 : (magnitude >> (kLimbBits - bit));
            std::uint64_t carry = 0;
            for (size_t i = limb; i < kNumLimbs; ++i)
            {
                const std::uint64_t addend = (i == limb) ? low : ((i == limb + 1) ? high : 0);
                const std::uint64_t sum = accumulator.at(i) + addend;
                const std::uint64_t sumWithCarry = sum + carry;
                carry = ((sum < addend) ? 1 : 0) + ((sumWithCarry < sum) ? 1 : 0);
                accumulator.at(i) = sumWithCarry;
                if (carry == 0 && i > limb)
                {
                    break;
                }
            }
        };
    for (const Term& term : terms)
    {
        if (term.mantissa != 0)
        {
            const std::uint64_t magnitude = static_cast<std::uint64_t>((term.mantissa < 0) ? -term.mantissa : term.mantissa);
            add((term.mantissa < 0) ? negative : positive, magnitude, term.exponent - minExponent);
        }
    }
    for (size_t i = kNumLimbs; i > 0; --i)
    {
        if (positive.at(i - 1) != negative.at(i - 1))
        {
            return (positive.at(i - 1) > negative.at(i - 1)) ? 1 : -1;
        }
    }
    return 0;
}

/**
 * Compares the two products of the cross product (a - o) x (b - o), i.e. returns -1, 0 or 1 for a clockwise, collinear or
 * anticlockwise turn o -> a -> b.
 *
 * Exact for float points: evaluated in double, where each difference has a relative error of at most 2^-53 (it is exact unless
 * the exponents differ so much that there is no cancellation) and each product of at most about 3 x 2^-53, so the sign is
 * certain unless the products are within a (generous) 2^-48 of each other relative to their size; then it is computed exactly
 * in integer arithmetic (ExactOrientationSign). This also holds with fast math, which can only contract the comparison into a
 * fused multiply-add, which is more accurate. For double points it is subject to rounding.
 */
template <class T>
int Orientation(const Eigen::Vector2<T>& o, const Eigen::Vector2<T>& a, const Eigen::Vector2<T>& b)
{
    if constexpr (std::is_same_v<T, float>)
    {
        const double lhs = (double(a.x()) - double(o.x())) * (double(b.y()) - double(o.y()));
        const double rhs = (double(a.y()) - double(o.y())) * (double(b.x()) - double(o.x()));
        const double determinant = lhs - rhs;
        const double errorBound = std::ldexp(std::abs(lhs) + std::abs(rhs), -48);
        if (determinant > errorBound)
        {
            return 1;
        }
        if (determinant < -errorBound)
        {
            return -1;
        }
        return ExactOrientationSign(o.x(), o.y(), a.x(), a.y(), b.x(), b.y());
    }
    else
    {
        const T lhs = (a.x() - o.x()) * (b.y() - o.y());
        const T rhs = (a.y() - o.y()) * (b.x() - o.x());
        return (lhs > rhs) ? 1 : ((lhs < rhs) ? -1 : 0);
    }
}

} // namespace ConvexHull2DHelper

/**
 * Indices of the points of the convex hull of @p points, anticlockwise (for y pointing up), starting at the point with the
 * smallest x (smallest y on ties). Collinear points on the hull are not included. With fewer than 3 points all indices are
 * returned, in order.
 *
 * Andrew's monotone chain, as rlibv::convex_hull, which it replaces. The orientation tests are exact for float points (see
 * ConvexHull2DHelper::Orientation), so collinear and duplicate points are handled exactly; rlibv's float orientation was
 * subject to rounding (and to the compiler contracting it into a fused multiply-add), with which it could drop a hull vertex
 * or return one twice.
 */
template <class T>
std::vector<size_t> ConvexHull2D(const std::vector<Eigen::Vector2<T>>& points)
{
    const size_t numPoints = points.size();
    std::vector<size_t> hull;
    if (numPoints < 3)
    {
        hull.resize(numPoints);
        std::iota(hull.begin(), hull.end(), size_t(0));
        return hull;
    }

    std::vector<size_t> sortedIndices(numPoints);
    std::iota(sortedIndices.begin(), sortedIndices.end(), size_t(0));
    std::sort(sortedIndices.begin(), sortedIndices.end(), [&points](size_t a, size_t b) {
            return (points[a].x() == points[b].x()) ? (points[a].y() < points[b].y()) : (points[a].x() < points[b].x());
        });

    // true if o -> a -> b turns clockwise or is collinear
    auto isClockwiseOrCollinear = [](const Eigen::Vector2<T>& o, const Eigen::Vector2<T>& a, const Eigen::Vector2<T>& b) {
            return ConvexHull2DHelper::Orientation<T>(o, a, b) <= 0;
        };

    hull.resize(2 * numPoints);
    size_t hullSize = 0;

    // lower hull
    for (size_t i = 0; i < numPoints; ++i)
    {
        const Eigen::Vector2<T>& b = points[sortedIndices[i]];
        while (hullSize >= 2 && isClockwiseOrCollinear(points[hull[hullSize - 2]], points[hull[hullSize - 1]], b))
        {
            --hullSize;
        }
        hull[hullSize++] = sortedIndices[i];
    }

    // upper hull
    const size_t lowerHullEnd = hullSize + 1;
    for (size_t i = numPoints - 1; i > 0; --i)
    {
        const Eigen::Vector2<T>& b = points[sortedIndices[i - 1]];
        while (hullSize >= lowerHullEnd && isClockwiseOrCollinear(points[hull[hullSize - 2]], points[hull[hullSize - 1]], b))
        {
            --hullSize;
        }
        hull[hullSize++] = sortedIndices[i - 1];
    }

    // the last point is the first one again
    hull.resize(hullSize - 1);
    return hull;
}

/**
 * Whether @p point is inside the convex polygon @p convexHull (anticlockwise, e.g. the points of ConvexHull2D). Points on the
 * boundary count as inside. Exact for float points (see ConvexHull2DHelper::Orientation). Always false for fewer than 3 hull
 * points.
 *
 * Replaces rlibv::is_inside_convex_hull, whose float orientation was subject to rounding, so it could differ for points on or
 * very near the boundary (e.g. report a hull vertex as outside).
 */
template <class T>
bool IsInsideConvexHull2D(const std::vector<Eigen::Vector2<T>>& convexHull, const Eigen::Vector2<T>& point)
{
    const size_t n = convexHull.size();
    if (n < 3)
    {
        return false;
    }
    for (size_t i = 0; i < n; ++i)
    {
        const Eigen::Vector2<T>& p = convexHull[i];
        const Eigen::Vector2<T>& q = convexHull[(i + 1) % n];
        // the point is to the right of the edge p -> q (a clockwise turn p -> q -> point), i.e. outside
        if (ConvexHull2DHelper::Orientation<T>(p, q, point) < 0)
        {
            return false;
        }
    }
    return true;
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE)
