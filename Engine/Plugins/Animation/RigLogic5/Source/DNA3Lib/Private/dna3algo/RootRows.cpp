// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "dna3algo/Common.h"
#include "dna3algo/RigMotion.h"

#include <n2io/Buffer.h>
#include <n2io/PersistentId.h>
#include <n2io/TypeDefs.h>

#include <tdm/Types.h>

#include <cmath>
#include <cstdint>

namespace dna3algo {
namespace impl {

namespace {

constexpr n2io::LengthType kNoRow = ~n2io::LengthType{0};

// A rotated component with no row to land in may be dropped when it is
// rounding: within this fraction of its vector's largest element, about
// eight float ulps of it.
constexpr float kRotationResidue = 1e-6f;

// The rows of one root's translation in one table, by component. A
// component held twice keeps its first row; `repeatedNonZero` says a row of
// a repeated component holds a non-zero cell - such rows have no single
// vector a rotation could rewrite.
struct RootRows {
    n2io::LengthType rows[3];
    bool repeated;
    bool repeatedNonZero;
};

using RootRowMap = pma::UnorderedMap<n2io::PersistentId, RootRows>;

template<typename TDeltas>
bool rowNonZero(TDeltas deltas, n2io::LengthType numColumns, n2io::LengthType row) {
    for (n2io::LengthType k = 0; k < numColumns; ++k) {
        if (deltas[row * numColumns + k] != 0.0f) {
            return true;
        }
    }
    return false;
}

bool isRootTranslationRow(const RowTable& table, n2io::LengthType row, const RigHierarchy& hierarchy) {
    return familyHolds(kTranslationFamily, table.attributes[row]) && isRoot(hierarchy, table.jointIds[row]);
}

template<typename TDeltas>
RootRowMap rootRowsOf(const RowTable& table,
                      TDeltas deltas,
                      const RigHierarchy& hierarchy,
                      const pma::PolyAllocator<char>& alloc) {
    auto roots = makeHashed<RootRowMap>(alloc);
    const auto numRows = table.attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (!isRootTranslationRow(table, row, hierarchy)) {
            continue;
        }
        auto root = roots.find(table.jointIds[row]);
        if (root == roots.end()) {
            const RootRows fresh{{kNoRow, kNoRow, kNoRow}, false, false};
            root = roots.emplace(table.jointIds[row], fresh).first;
        }
        RootRows& held = root->second;
        const auto c =
            static_cast<std::uint32_t>(table.attributes[row]) - static_cast<std::uint32_t>(dna3::JointAttribute::TranslationX);
        if (held.rows[c] == kNoRow) {
            held.rows[c] = row;
            continue;
        }
        held.repeated = true;
        held.repeatedNonZero = held.repeatedNonZero || rowNonZero(deltas, table.numColumns, row) ||
                               rowNonZero(deltas, table.numColumns, held.rows[c]);
    }
    return roots;
}

// Column `column` of the held rows, a component without a row zero.
template<typename TDeltas>
tdm::fvec3 columnVector(TDeltas deltas, const RootRows& held, n2io::LengthType numColumns, n2io::LengthType column) {
    tdm::fvec3 v{};
    for (tdm::dim_t c = 0; c < 3u; ++c) {
        if (held.rows[c] != kNoRow) {
            v[c] = deltas[held.rows[c] * numColumns + column];
        }
    }
    return v;
}

bool holdsEveryComponent(const RootRows& held) {
    return held.rows[0] != kNoRow && held.rows[1] != kNoRow && held.rows[2] != kNoRow;
}

// Whether every column's rotated vector lands in rows the table holds: a
// component without a row must come out as rounding.
bool landsInRows(n2io::Buffer<const float> deltas, const RootRows& held, n2io::LengthType numColumns, const RigMotion& motion) {
    if (holdsEveryComponent(held)) {
        return true;
    }
    for (n2io::LengthType k = 0; k < numColumns; ++k) {
        const auto v = columnVector(deltas, held, numColumns, k);
        const float largest = std::fmax(std::fabs(v[0]), std::fmax(std::fabs(v[1]), std::fabs(v[2])));
        const auto r = rotated(v, motion);
        for (tdm::dim_t c = 0; c < 3u; ++c) {
            if (held.rows[c] == kNoRow && std::fabs(r[c]) > kRotationResidue * largest) {
                return false;
            }
        }
    }
    return true;
}

// Whether the rotation maps the axes the rows hold onto themselves, so a
// reading through those rows alone is the reading rotated: no held axis
// leaks into a component without a row beyond rounding.
bool keepsHeldAxes(const RootRows& held, const RigMotion& motion) {
    if (holdsEveryComponent(held)) {
        return true;
    }
    for (tdm::dim_t h = 0; h < 3u; ++h) {
        if (held.rows[h] == kNoRow) {
            continue;
        }
        tdm::fvec3 axis{};
        axis[h] = 1.0f;
        const auto r = rotated(axis, motion);
        for (tdm::dim_t c = 0; c < 3u; ++c) {
            if (held.rows[c] == kNoRow && std::fabs(r[c]) > kRotationResidue) {
                return false;
            }
        }
    }
    return true;
}

// A block's cells alone are checked. A solver's rows are checked whatever
// their cells hold: a component it reads through two rows, or an axis the
// rotation does not keep, has no rows the rotated reading lands in.
bool representable(const RowTable& table, n2io::Buffer<const float> deltas, const RootRows& held, const RigMotion& motion) {
    if (held.repeatedNonZero || !landsInRows(deltas, held, table.numColumns, motion)) {
        return false;
    }
    return table.reading != RowReading::Drivers || (!held.repeated && keepsHeldAxes(held, motion));
}

bool namesOutsideTranslation(const RowTable& table, const RigHierarchy& hierarchy) {
    const auto numRows = table.attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (familyHolds(kTranslationFamily, table.attributes[row]) && isOutside(hierarchy, table.jointIds[row])) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool rotatesRootRow(const RowTable& table, const RigHierarchy& hierarchy) {
    const auto numRows = table.attributes.length();
    for (n2io::LengthType row = 0; row < numRows; ++row) {
        if (isRootTranslationRow(table, row, hierarchy)) {
            return true;
        }
    }
    return false;
}

Status checkRootRows(const RowTable& table,
                     n2io::Buffer<const float> deltas,
                     const RigPlan& plan,
                     const pma::PolyAllocator<char>& alloc) {
    if (namesOutsideTranslation(table, plan.hierarchy)) {
        return Status::InvalidSource;
    }
    const auto roots = rootRowsOf(table, deltas, plan.hierarchy, alloc);
    for (const auto& root : roots) {
        if (!representable(table, deltas, root.second, plan.motion)) {
            return Status::Unrepresentable;
        }
    }
    return Status::Ok;
}

void rotateRootRows(const RowTable& table,
                    n2io::Buffer<float> deltas,
                    const RigPlan& plan,
                    const pma::PolyAllocator<char>& alloc) {
    const auto roots = rootRowsOf(table, deltas, plan.hierarchy, alloc);
    for (const auto& root : roots) {
        const RootRows& held = root.second;
        for (n2io::LengthType k = 0; k < table.numColumns; ++k) {
            const auto r = rotated(columnVector(deltas, held, table.numColumns, k), plan.motion);
            for (tdm::dim_t c = 0; c < 3u; ++c) {
                if (held.rows[c] != kNoRow) {
                    deltas[held.rows[c] * table.numColumns + k] = r[c];
                }
            }
        }
    }
}

}  // namespace impl
}  // namespace dna3algo
