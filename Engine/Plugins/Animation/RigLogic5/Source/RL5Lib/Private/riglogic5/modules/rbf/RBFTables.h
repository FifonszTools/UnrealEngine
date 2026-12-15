// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "riglogic5/TypeDefs.h"
#include "riglogic5/modules/rbf/RBFComputeUnit.h"
#include "riglogic5/modules/rbf/RBFKernels.h"
#include "riglogic5/modules/rbf/RBFMetric.h"
#include "riglogic5/modules/rbf/RBFSolve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rl5 {

namespace rbf {

// LU decomposition with implicit pivoting of the n x n row-major `a` in place, `permute` the row
// swaps; false, with `a` untouched, when a row is all zero. Numerical Recipes' ludcmp, as
// RigLogic 4's.
template<typename TF>
inline bool decompose(float* a, std::size_t n, std::size_t* permute, float* scale) {
    constexpr float absmin = 1.0e-20f;
    for (std::size_t i = 0ul; i < n; ++i) {
        float rowMax = 0.0f;
        for (std::size_t j = 0ul; j < n; ++j) {
            rowMax = std::max(rowMax, std::abs(a[i * n + j]));
        }
        if (rowMax == 0.0f) {
            return false;
        }
        scale[i] = 1.0f / rowMax;
    }
    for (std::size_t j = 0ul; j < n; ++j) {
        for (std::size_t i = 0ul; i < j; ++i) {
            float sum = a[i * n + j];
            for (std::size_t k = 0ul; k < i; ++k) {
                sum -= a[i * n + k] * a[k * n + j];
            }
            a[i * n + j] = sum;
        }
        std::size_t iMax = 0ul;
        float colMax = 0.0f;
        for (std::size_t i = j; i < n; ++i) {
            float sum = a[i * n + j];
            for (std::size_t k = 0ul; k < j; ++k) {
                sum -= a[i * n + k] * a[k * n + j];
            }
            a[i * n + j] = sum;
            const float temp = scale[i] * std::abs(sum);
            if (temp >= colMax) {
                colMax = temp;
                iMax = i;
            }
        }
        if (j != iMax) {
            for (std::size_t k = 0ul; k < n; ++k) {
                std::swap(a[iMax * n + k], a[j * n + k]);
            }
            scale[iMax] = scale[j];
        }
        permute[j] = iMax;
        if (a[j * n + j] == 0.0f) {
            a[j * n + j] = absmin;
        }
        if (j != (n - 1ul)) {
            const float temp = 1.0f / a[j * n + j];
            for (std::size_t i = j + 1ul; i < n; ++i) {
                a[i * n + j] *= temp;
            }
        }
    }
    return true;
}

// Solves the decomposed system for the right-hand side `b` in place; Numerical Recipes' lubksb.
template<typename TF>
inline void substitute(const float* a, std::size_t n, const std::size_t* permute, float* b) {
    std::size_t ii = 0ul;
    for (std::size_t i = 0ul; i < n; ++i) {
        const std::size_t ip = permute[i];
        float sum = b[ip];
        b[ip] = b[i];
        if (ii != 0ul) {
            for (std::size_t j = ii - 1ul; j < i; ++j) {
                sum -= a[i * n + j] * b[j];
            }
        } else if (sum != 0.0f) {
            ii = i + 1ul;
        }
        b[i] = sum;
    }
    for (std::size_t ipo = n; ipo > 0ul; --ipo) {
        const std::size_t i = ipo - 1ul;
        float sum = b[i];
        for (std::size_t j = i + 1ul; j < n; ++j) {
            sum -= a[i * n + j] * b[j];
        }
        b[i] = sum / a[i * n + i];
    }
}

// The inverse of the n x n row-major `matrix` (decomposed in place), transposed into the
// coefficient table: row j of the table is column j of the inverse. A singular matrix (a zero row)
// goes in uninverted, as RigLogic 4 leaves it.
template<typename TF>
inline void invertInto(float* matrix, std::size_t n, std::size_t poseStride, float* coefficients, RBFTableScratch* scratch) {
    scratch->permute.resize(n);
    scratch->scale.resize(n);
    if (!decompose<TF>(matrix, n, scratch->permute.data(), scratch->scale.data())) {
        for (std::size_t i = 0ul; i < n; ++i) {
            for (std::size_t j = 0ul; j < n; ++j) {
                coefficients[j * poseStride + i] = matrix[i * n + j];
            }
        }
        return;
    }
    scratch->column.resize(n);
    float* column = scratch->column.data();
    for (std::size_t j = 0ul; j < n; ++j) {
        std::fill(column, column + n, 0.0f);
        column[j] = 1.0f;
        substitute<TF>(matrix, n, scratch->permute.data(), column);
        std::copy(column, column + n, coefficients + j * poseStride);
    }
}

// Fills the solver's tables in `values` from `targets` (its poses, pose-major, `numPoses` rows of
// `numInputs` authored deltas) and `scales` (one per pose): the targets as the metric's vector in
// the metric's form, the scales, an automatic radius as the mean distance between pairs of targets
// (the authored one unread, as RigLogic 4) and, Interpolative, the inverted interpolation matrix:
// the kernel weights between every pair of targets (the diagonal computed, not assumed one),
// inverted. `layoutTables` ran and `values` is zero over the tables before the call; `scratch` is
// reused across calls.
template<typename TF>
inline void buildTables(RBFSolver* solver,
                        const RBFCompiledTables& tables,
                        const EulerConvention& convention,
                        ConstArrayView<float> targets,
                        ConstArrayView<float> scales,
                        bool automaticRadius,
                        float* values,
                        RBFTableScratch* scratch) {
    using Form = PoseForm<TF>;
    const std::uint16_t* metricRows = tables.metricRowsOf(*solver).data();
    const ConstArrayView<RBFEulerRotation> eulerRotations = tables.eulerRotationsOf(*solver);
    const std::size_t numInputs = solver->numInputs;
    const std::size_t numMetrics = solver->numMetrics;
    const std::size_t numPoses = solver->numPoses;
    const std::size_t poseStride = solver->poseStride;
    scratch->rows.resize(numPoses * numMetrics);
    scratch->distances.resize(poseStride);
    scratch->chords.resize(poseStride);
    float* rows = scratch->rows.data();
    float* distances = scratch->distances.data();
    float* chords = scratch->chords.data();
    float* table = values + solver->targetOffset;
    for (std::size_t p = 0ul; p < numPoses; ++p) {
        const float* authored = targets.data() + p * numInputs;
        float* row = rows + p * numMetrics;
        if (metricIsInput(*solver)) {
            std::copy(authored, authored + numInputs, row);
        } else {
            toMetricVector<TF>(*solver, metricRows, authored, row, 1ul);
            for (const RBFEulerRotation& rotation : eulerRotations) {
                float angles[3];
                for (std::size_t c = 0ul; c < 3ul; ++c) {
                    angles[c] = (rotation.rows[c] == kNoRow) ? 0.0f : authored[rotation.rows[c]];
                }
                const tdm::quat<TF> q = quaternionOf<TF>(angles, convention);
                float* quaternion = row + static_cast<std::size_t>(rotation.metricQuaternion) * 4ul;
                quaternion[0] = firstElement(q.x);
                quaternion[1] = firstElement(q.y);
                quaternion[2] = firstElement(q.z);
                quaternion[3] = firstElement(q.w);
            }
        }
        toMetricForm<TF>(solver->distanceMethod, solver->twistAxis, row, numMetrics, 1ul);
        for (std::size_t r = 0ul; r < numMetrics; ++r) {
            table[r * poseStride + p] = row[r];
        }
    }
    std::copy(scales.begin(), scales.end(), values + solver->scaleOffset);
    if (automaticRadius) {
        float sumDistance = 0.0f;
        for (std::size_t i = 0ul; i < numPoses; ++i) {
            computeDistances<TF, Form>(*solver, table, rows + i * numMetrics, distances, chords);
            for (std::size_t j = i + 1ul; j < numPoses; ++j) {
                sumDistance += distances[j];
            }
        }
        const float numPairs = static_cast<float>(numPoses) * static_cast<float>(numPoses - 1ul) / 2.0f;
        solver->radius = sumDistance / numPairs;
    }
    solver->radiusSquared = solver->radius * solver->radius;
    if (solver->solverType != RBFSolverType::Interpolative) {
        return;
    }
    scratch->matrix.resize(numPoses * numPoses);
    float* matrix = scratch->matrix.data();
    for (std::size_t i = 0ul; i < numPoses; ++i) {
        computeDistances<TF, Form>(*solver, table, rows + i * numMetrics, distances, chords);
        applyWeights<TF>(*solver, distances, poseStride, numPoses);
        std::copy(distances, distances + numPoses, matrix + i * numPoses);
    }
    invertInto<TF>(matrix, numPoses, poseStride, values + solver->coefficientOffset, scratch);
}

template<typename TFNarrow, typename TFWide>
inline void buildTables(RBFSolver* solver,
                        const RBFCompiledTables& tables,
                        const EulerConvention& convention,
                        ConstArrayView<float> targets,
                        ConstArrayView<float> scales,
                        bool automaticRadius,
                        float* values,
                        RBFTableScratch* scratch) {
    if (solver->poseStride == kNarrowPoseWidth) {
        buildTables<TFNarrow>(solver, tables, convention, targets, scales, automaticRadius, values, scratch);
        return;
    }
    buildTables<TFWide>(solver, tables, convention, targets, scales, automaticRadius, values, scratch);
}

}  // namespace rbf

}  // namespace rl5
