// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <carbon/utils/TaskThreadPool.h>
#include <geo/Math.h>

#include <algorithm>
#include <cstdint>

CARBON_NAMESPACE_BEGIN(TITAN_NAMESPACE::geo)

//! out = A * x for a row-major sparse matrix, split over row blocks on the thread pool; each row is computed on its own, so the
//! result does not depend on the split (also TITAN_NAMESPACE::ParallelNoAliasGEMV).
template <class T>
void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>> out,
                         const Eigen::SparseMatrix<T, Eigen::RowMajor>& A,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& x,
                         TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(A.rows() == out.size(), "Number of rows of A ({}) does not match size of output ({})", A.rows(), out.size());
    CARBON_PRECONDITION(A.cols() == x.size(), "Number of columns of A ({}) does not match size of x ({}).", A.cols(), x.size());

    // About this many non-zeros per chunk keep each dispatch worth its cost, and split a small but dense matrix such
    // as a Gauss-Newton JtJ into enough chunks for the pool.
    constexpr int64_t nonZerosPerChunk = 16384;
    if (taskThreadPool && ((A.rows() > 1000) || (int64_t(A.nonZeros()) > nonZerosPerChunk)))
    {
        auto func = [&](int start, int end) {
                out.segment(start, end - start).noalias() = A.block(start, 0, end - start, A.cols()) * x;
            };
        // Every row is computed on its own, so the chunk boundaries do not change the result. Up to 4096 rows per
        // chunk (one chunk, on the calling thread, up to that size), fewer for dense rows.
        constexpr int maxRowsPerChunk = 4096;
        const int64_t nonZeros = std::max<int64_t>(int64_t(A.nonZeros()), 1);
        const int rowsPerChunk = int(std::clamp<int64_t>(int64_t(A.rows()) * nonZerosPerChunk / nonZeros, 16, maxRowsPerChunk));
        taskThreadPool->ParallelForRange((int)A.rows(), rowsPerChunk, func);
    }
    else
    {
        out.noalias() = A * x;
    }
}

//! out = A * x for a dense matrix, split over row blocks on the thread pool (also TITAN_NAMESPACE::ParallelNoAliasGEMV).
template <class T>
void ParallelNoAliasGEMV(Eigen::Ref<Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>> out,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, -1, Eigen::RowMajor>, 0, Eigen::OuterStride<-1>>& A,
                         const Eigen::Ref<const Eigen::Matrix<T, -1, 1>, 0, Eigen::InnerStride<1>>& x,
                         TaskThreadPool* taskThreadPool)
{
    CARBON_PRECONDITION(A.rows() == out.size(), "Number of rows of A ({}) does not match size of output ({})", A.rows(), out.size());
    CARBON_PRECONDITION(A.cols() == x.size(), "Number of columns of A ({}) does not match size of x ({}).", A.cols(), x.size());

#if defined(EIGEN_USE_BLAS)
    // use BLAS if available
    out.noalias() = A * x;
#else
    if (taskThreadPool && (A.rows() > 1000))
    {
        const int numAvailableThreads = std::max(int(taskThreadPool->NumThreads()), 1);
        const int blockSize = int(A.rows()) / numAvailableThreads;
        const int lastBlockSize = int(A.rows()) - (numAvailableThreads - 1) * blockSize;
        taskThreadPool->RunChunksAndWait(numAvailableThreads, [&](int r) {
                const int rb = (r == numAvailableThreads - 1) ? lastBlockSize : blockSize;
                out.segment(r * blockSize, rb).noalias() = A.block(r * blockSize, 0, rb, A.cols()) * x;
            });
    }
    else
    {
        out.noalias() = A * x;
    }
#endif
}

CARBON_NAMESPACE_END(TITAN_NAMESPACE::geo)

// nls/math/ParallelBLAS.h declares these names in TITAN_NAMESPACE (next to its other parallel BLAS helpers).
