// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Shared mismatch-formatting and array-compare helpers for the reader-API
// round-trip verifiers (DNAReaderCompare.h / RDFReaderCompare.h).

#include <dna3tools/Report.h>

#include "dna3tools/Containers.h"
#include "dna3tools/ReportAccess.h"

#include <arrayview/ArrayView.h>

#include <pma/TypeDefs.h>

#include <n2io/Macros.h>
#include <tdm/Ang.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace dna3tools {
namespace detail {

// Format a mismatch as "<getter(args)>: <detail>". `where` names the exact
// reader-API call, with arguments.
inline pma::String<char> mkWhere(const char* where, const char* detail, const pma::PolyAllocator<char>& alloc) {
    pma::String<char> out{alloc};
    out.reserve(32 + std::strlen(where) + std::strlen(detail));
    out.append(where);
    out.append(": ");
    out.append(detail);
    return out;
}

// Bit-exact array compare (true when equal). Deliberately memcmp, not
// ArrayView's element-wise operator==: it flags -0.0/+0.0 flips and treats
// bit-identical NaN as equal.
template<class T>
inline bool memcmpEq(av::ConstArrayView<T> a, av::ConstArrayView<T> b) {
    if (a.size() != b.size()) {
        return false;
    }
    if (a.size() == 0u) {
        return true;
    }
    return std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

// Multiset-exact index compare, for lists whose order states nothing - a
// membership list the round-trip canonicalizes to ascending order, a list a
// reader derives in the order of rows that hold none: tolerate reordering but
// catch any missing / extra / duplicated index.
template<class T>
inline bool sameIndexSet(av::ConstArrayView<T> a, av::ConstArrayView<T> b, const pma::PolyAllocator<char>& alloc) {
    if (a.size() != b.size()) {
        return false;
    }
    pma::Vector<T> sa(a.begin(), a.end(), alloc);
    pma::Vector<T> sb(b.begin(), b.end(), alloc);
    std::sort(sa.begin(), sa.end());
    std::sort(sb.begin(), sb.end());
    return sa == sb;
}

// Zero-pad-tolerant compare for per-LOD count arrays: an absent array (size 0)
// and a canonical all-zero one both mean "nothing active at any LOD". Equal iff
// they agree treating absent tail entries as 0.
template<class T>
inline bool sameCountsZeroPadded(av::ConstArrayView<T> a, av::ConstArrayView<T> b) {
    const std::size_t n = a.size() > b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        const T av = i < a.size() ? a[i] : T{0};
        const T bv = i < b.size() ? b[i] : T{0};
        if (av != bv) {
            return false;
        }
    }
    return true;
}

// Format a scalar mismatch as "expected=42 got=43" into a stack buffer
// (no allocation; consumed by addEntry before it goes out of scope).
struct DetailBuf {
    char buf[96];
};

template<class T>
inline DetailBuf scalarDetail(T expected, T got) {
    DetailBuf d;
    std::snprintf(d.buf, sizeof(d.buf), "expected=%lld got=%lld", static_cast<long long>(expected), static_cast<long long>(got));
    return d;
}
template<>
inline DetailBuf scalarDetail<float>(float expected, float got) {
    DetailBuf d;
    std::snprintf(d.buf, sizeof(d.buf), "expected=%.9g got=%.9g", expected, got);
    return d;
}

// Record one categorized divergence; `where` is the reader getter, with args.
inline void addEntry(Report& report, Report::Code code, const char* where, const char* detail) {
    addNote(report, code, mkWhere(where, detail, pma::PolyAllocator<char>{ReportAccess::memoryResource(report)}));
}

inline void addEntry(Report& report, Report::Code code, const char* where, const DetailBuf& detail) {
    addEntry(report, code, where, detail.buf);
}

// Count compare that also bounds the following indexed loop: records a Content
// divergence when the counts differ and ALWAYS returns min(a, b), so callers
// never index the smaller reader out of range.
template<class T>
inline T cmpCount(Report& report, const char* where, T a, T b) {
    if (a != b) {
        addEntry(report, Report::Code::ScalarMismatch, where, scalarDetail<T>(a, b));
    }
    return a < b ? a : b;
}

// Byte-exact array compare: a differing payload is always a Content loss.
template<class T>
inline void cmpArray(Report& report, const char* where, av::ConstArrayView<T> a, av::ConstArrayView<T> b) {
    if (!memcmpEq(a, b)) {
        addEntry(report, Report::Code::ArrayMismatch, where, "array mismatch");
    }
}

// The rotation values of a joint whose legacy flag is Quaternion pass
// through float32 angle -> radians -> unit quaternion -> atan2 -> angle on
// import and again on export; each step costs a few ulps, so a faithful
// round trip agrees to far better than this bound while a genuine change
// does not. The bound is an angle in degrees, the angle a re-encoded
// rotation compare measures between the two sides. Every other value stays
// byte-exact.
constexpr float kReencodedRotationToleranceDegrees = 1e-3f;

inline bool sameBits(float a, float b) {
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

// Whether the angle between two rotations, in radians and so within a half
// turn, is inside the bound.
inline bool withinReencodedRotationTolerance(float angleRadians) {
    return tdm::degrees(angleRadians) <= kReencodedRotationToleranceDegrees;
}

// Compare of a list sameIndexSet judges: byte-exact is a match; same multiset
// reordered is Order-only; a genuine set difference is Content.
template<class T>
inline void cmpIndexSet(Report& report, const char* where, av::ConstArrayView<T> a, av::ConstArrayView<T> b) {
    if (memcmpEq(a, b)) {
        return;
    }
    if (sameIndexSet(a, b, pma::PolyAllocator<char>{ReportAccess::memoryResource(report)})) {
        addEntry(report, Report::Code::ListReordered, where, "same set, different order");
        return;
    }
    addEntry(report, Report::Code::IndexSetMismatch, where, "index set differs");
}

// Per-LOD count-array compare: absent-vs-all-zero means the same but returns
// different bytes, so it is surfaced as Repr, not a loss; any real nonzero
// difference is Content.
template<class T>
inline void cmpCountsZeroPadded(Report& report, const char* where, av::ConstArrayView<T> a, av::ConstArrayView<T> b) {
    if (memcmpEq(a, b)) {
        return;
    }
    if (sameCountsZeroPadded(a, b)) {
        addEntry(report,
                 Report::Code::LODPrefixTableZeroPaddingDiffers,
                 where,
                 "trailing-zero padding differs, same per-LOD counts");
        return;
    }
    addEntry(report, Report::Code::LODPrefixTableMismatch, where, "LOD counts differ");
}

}  // namespace detail
}  // namespace dna3tools
